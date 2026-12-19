// notify_type_list 注册表：读取快照、校验条目、重建动态开关并请求宿主重建 config_list。
//
// 线程模型：reloadNotifyTypes / handleNotifyListsChanged 只在宿主 main 线程调用
// （start 与 lists.changed 事件回调；宿主的订阅回调本来就在 main 线程执行）。
// shot::PluginLists 的读取本身任意线程可调，NotifyConfig 内部另有互斥量保护动态
// 开关，因此这里不需要再加锁。

#include "notify_types.h"

#include <algorithm>
#include <cstddef>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "notify_topics.h"
#include "shot_plugin_helpers.h"

namespace notify {
namespace {

/** @brief owner / 类型 id 的最大长度：config id 最终会进 config_list 与事件负载。 */
constexpr std::size_t kMaxTokenLength = 128;

/**
 * @brief 标识符是否安全：只允许 [A-Za-z0-9_.-]。
 *
 * 不允许 '/' 是硬要求：config id 是 `<owner>/<id>`，也是宿主配置 `notify.main/<config id>`
 * 的路径；允许 '/' 会让 owner/id 的边界产生歧义。其它标点/空白/控制字符一并拒绝。
 */
bool isSafeToken(const std::string& text) {
    if (text.empty()) {
        return false;
    }
    return std::all_of(text.begin(), text.end(), [](char c) {
        const bool alpha = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        const bool digit = c >= '0' && c <= '9';
        return alpha || digit || c == '_' || c == '-' || c == '.';
    });
}

void warn(const shot::Logger& log, const std::string& message) {
    log.warn("[notify] " + message);
}

// 请求宿主重建 config_list（本插件没有公开 API 可调）。
//
// 宿主没有"请重建 config_list"的公开入口；lists.update 成功处理后的尾巴恰好会调用
// rebuildConfigListLocked()（见 src/host/hostListCatalog.cpp 的 handleUpdate），空
// changes 正好只触发重建、不写任何值。tag 用本插件独立前缀，避免与设置页/其它
// provider 的请求混淆。宿主随后会回一条 lists.updated（广播），本插件不订阅它。
// TODO: 等宿主提供显式的 config_list 重建请求（或让 notify_type_list 变化自动触发
//       重建）后删掉这条绕行。
void requestConfigListRebuild(const ShotHostServices* host, const shot::Logger& log) {
    const nlohmann::json payload = {
        {"list", "config_list"},
        {"tag", "notify-types-refresh"},
        {"changes", nlohmann::json::array()},
    };
    shot::EventBus bus(host);
    if (!bus.publish(kTopicListsUpdate, payload.dump())) {
        log.warn("[notify] 请求宿主重建 config_list 失败（事件总线不可用或队列满），"
                 "动态开关可能延后出现");
    }
}

}  // namespace

std::vector<NotifyType> parseNotifyTypeList(const std::string& snapshotJson,
                                            const shot::Logger& log) {
    std::vector<NotifyType> types;
    if (snapshotJson.empty()) {
        // 列表还没注册：老宿主没有 plugin_lists，或还没有插件贡献 notify_type_list。
        // 这是正常情况（内建截屏通知不依赖它），安静返回空表。
        return types;
    }
    const nlohmann::json doc = nlohmann::json::parse(snapshotJson, nullptr, false);
    if (doc.is_discarded() || !doc.is_array()) {
        warn(log, "notify_type_list 快照不是合法 JSON 数组，本次按空注册表处理");
        return types;
    }

    std::set<std::string> seen;
    for (const nlohmann::json& item : doc) {
        if (!item.is_object()) {
            warn(log, "notify_type_list 的条目不是 JSON 对象，已跳过");
            continue;
        }
        const auto ownerIt = item.find("owner");
        const auto idIt = item.find("id");
        if (ownerIt == item.end() || !ownerIt->is_string() || idIt == item.end() ||
            !idIt->is_string()) {
            warn(log, "notify_type_list 条目缺少字符串 owner/id，已跳过");
            continue;
        }
        const std::string owner = ownerIt->get<std::string>();
        const std::string id = idIt->get<std::string>();
        if (owner.empty() || owner == "core" || owner == "notify.main") {
            warn(log, "notify_type_list 条目的 owner 非法（空 / core / notify.main），已跳过: id=" +
                          id);
            continue;
        }
        if (owner.size() > kMaxTokenLength || !isSafeToken(owner)) {
            warn(log, "notify_type_list 条目的 owner 含非法字符或过长，已跳过: " + owner);
            continue;
        }
        if (id.size() > kMaxTokenLength || !isSafeToken(id)) {
            warn(log, "notify_type_list 条目的 id 为空/含非法字符/过长，已跳过: owner=" + owner);
            continue;
        }

        NotifyType type;
        type.owner = owner;
        type.id = id;

        const auto labelIt = item.find("label");
        if (labelIt != item.end()) {
            if (!labelIt->is_string()) {
                warn(log, "notify_type_list 条目 " + owner + "/" + id +
                              " 的 label 不是字符串，已跳过");
                continue;
            }
            type.label = labelIt->get<std::string>();
        }
        if (type.label.empty()) {
            // 设置页要求 label 非空：没给 label（或给了空串）时退回 id，而不是显示一片空白。
            type.label = id;
        }
        const auto tooltipIt = item.find("tooltip");
        if (tooltipIt != item.end()) {
            if (!tooltipIt->is_string()) {
                warn(log, "notify_type_list 条目 " + owner + "/" + id +
                              " 的 tooltip 不是字符串，已跳过");
                continue;
            }
            type.tooltip = tooltipIt->get<std::string>();
        }
        const auto defaultIt = item.find("default_enabled");
        if (defaultIt != item.end()) {
            if (!defaultIt->is_boolean()) {
                warn(log, "notify_type_list 条目 " + owner + "/" + id +
                              " 的 default_enabled 不是布尔值，已跳过");
                continue;
            }
            type.defaultEnabled = defaultIt->get<bool>();
        }

        const std::string configId = owner + "/" + id;
        if (!seen.insert(configId).second) {
            warn(log, "notify_type_list 有重复的通知类型 " + configId + "，只保留第一条");
            continue;
        }
        types.push_back(std::move(type));
    }
    return types;
}

bool reloadNotifyTypes(const ShotHostServices* host, NotifyConfig& config) {
    shot::Logger log(host);
    try {
        shot::PluginLists lists(host);
        std::string snapshot;
        if (lists.available()) {
            snapshot = lists.json(kNotifyTypeListId);
        }
        const std::vector<NotifyType> types = parseNotifyTypeList(snapshot, log);
        if (!config.replaceExternalTypes(types, host)) {
            return false;  // 描述符集合没变：不打扰宿主重建 config_list
        }
        requestConfigListRebuild(host, log);
        log.info("[notify] 通知类型注册表已更新：外部类型 " + std::to_string(types.size()) +
                 " 个（另含内建 capture.success / capture.failed）");
        return true;
    } catch (...) {
        // 分配失败等意外：保留上一份注册表，不把异常带过事件总线回调边界。
        log.warn("[notify] 重建通知类型注册表时异常，已保留上一份注册表");
        return false;
    }
}

bool handleNotifyListsChanged(const ShotHostServices* host, NotifyConfig& config,
                              const std::string& payload) {
    if (payload.empty()) {
        return false;
    }
    const nlohmann::json doc = nlohmann::json::parse(payload, nullptr, false);
    if (doc.is_discarded() || !doc.is_object()) {
        return false;
    }
    const auto listIt = doc.find("list");
    if (listIt == doc.end() || !listIt->is_string() ||
        listIt->get<std::string>() != kNotifyTypeListId) {
        return false;
    }
    reloadNotifyTypes(host, config);
    return true;
}

}  // namespace notify
