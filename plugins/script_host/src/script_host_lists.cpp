// script_host_lists.cpp —— 脚本对外数据投影：子项列表、i18n 语言表、列表贡献。
//
// 三块职责：
//   1. plugin_children_list：把 m_scripts 全量投影成宿主只读列表（每次状态变化 upsert，
//      消失的脚本用 lists.remove 删掉条目）；
//   2. i18n_source_list：把脚本 metadata.i18n（{语言: {key: 文本}}）重新发布成
//      target="script.host" 的语言表，脚本名/描述/配置 label 按当前语言解析；
//   3. host.lists.add/remove 的实现：脚本贡献的托盘/热键/CLI/i18n 条目统一加
//      `<脚本 id>.` 前缀（owner 固定 script.host），脚本停用时整批撤回。
//
// 列表协议：写路径全部走 events（lists.add / lists.remove），宿主 main 线程处理；
// 这里发的 publish 只是入队，不阻塞脚本线程。数据形状不进 ABI（document/LISTS.md）。

#include "script_host.h"

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "lua_runtime.h"
#include "plugin_api.h"

namespace script_host {

namespace {

constexpr char kPluginChildrenListId[] = "plugin_children_list";
constexpr char kListsAddTopic[] = "lists.add";
constexpr char kListsRemoveTopic[] = "lists.remove";
constexpr char kListsUpdateTopic[] = "lists.update";
constexpr char kConfigListId[] = "config_list";
constexpr char kI18nSourceListId[] = "i18n_source_list";
constexpr char kI18nListId[] = "i18n_list";
constexpr char kPluginListId[] = "plugin_list";
constexpr char kScriptHostOwner[] = "script.host";

/** @brief 脚本贡献的条目 id 前缀分隔符（`<脚本 id>.<原 id>`）。 */
constexpr char kContributionPrefixSeparator = '.';

/** @brief 脚本不能贡献的宿主生成列表。 */
bool isGeneratedList(const std::string& list) {
    return list == kConfigListId || list == kI18nListId || list == kPluginListId ||
           list == kPluginChildrenListId;
}

/** @brief 取 JSON 对象里的字符串字段；缺失/类型不对返回空串。 */
std::string jsonFieldString(const nlohmann::json& object, const char* key) {
    const auto it = object.find(key);
    if (it == object.end() || !it->is_string()) {
        return {};
    }
    return it->get<std::string>();
}

/** @brief 序列化（非法 UTF-8 用替换字符兜底，绝不抛异常）。 */
std::string dumpJson(const nlohmann::json& value) {
    return value.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

/** @brief 发布一条事件；失败只 WARN，不影响脚本其它功能。 */
void publishEvent(const shot::EventBus& bus, const shot::Logger& log, const char* topic,
                  const nlohmann::json& payload) {
    if (!bus.publish(topic, dumpJson(payload))) {
        log.warn(std::string("[script.host] 发布 ") + topic + " 失败（总线不可用或队列满）");
    }
}

}  // namespace

// ============================================================================
//  host.lists.* 实现
// ============================================================================

bool ScriptHost::listsAddValue(const std::string& scriptId, const std::string& listId,
                               const std::string& itemsJson, std::string& error) {
    error.clear();
    const auto scriptIt = m_scripts.find(scriptId);
    if (scriptIt == m_scripts.end()) {
        error = "脚本不存在: " + scriptId;
        return false;
    }
    if (listId.empty()) {
        error = "list id 为空";
        return false;
    }
    if (isGeneratedList(listId)) {
        error = listId + " 是宿主生成的只读列表，脚本不能直接贡献";
        return false;
    }
    const nlohmann::json items = nlohmann::json::parse(itemsJson, nullptr, false);
    if (items.is_discarded() || !items.is_array()) {
        error = "host.lists.add 的第二个参数必须是 JSON 数组文本";
        return false;
    }

    nlohmann::json forwarded = nlohmann::json::array();
    std::size_t accepted = 0;
    for (const nlohmann::json& item : items) {
        if (!item.is_object()) {
            m_log.warn("[script.host] 脚本 " + scriptId + " 贡献的 " + listId +
                       " 条目不是 JSON 对象，已跳过");
            continue;
        }
        nlohmann::json copied = item;
        const std::string originalId = jsonFieldString(item, "id");
        if (originalId.empty()) {
            m_log.warn("[script.host] 脚本 " + scriptId + " 贡献的 " + listId +
                       " 条目缺少 id，已跳过");
            continue;
        }
        // 前缀脚本 id：owner 全是 script.host，不加前缀不同脚本的 "capture" 会互相覆盖。
        std::string prefixedId = scriptId;
        prefixedId.push_back(kContributionPrefixSeparator);
        prefixedId += originalId;
        copied["id"] = prefixedId;

        if (listId == kI18nSourceListId) {
            // 脚本的文本 key 统一落到 target=script.host，和 metadata.i18n 的投影一致；
            // Lua 里 host.i18n.text 也按同一个 target 查。
            const std::string target = jsonFieldString(item, "target");
            if (!target.empty() && target != kScriptHostOwner) {
                m_log.warn("[script.host] 脚本 " + scriptId + " 的 i18n 条目 target 被强制改为 "
                           "script.host（原值 " + target + "）");
            }
            copied["target"] = kScriptHostOwner;
            if (originalId == "@meta" || originalId.rfind("@language/", 0) == 0) {
                m_log.warn("[script.host] 脚本 " + scriptId +
                           " 不能贡献保留语言条目，已跳过: " + originalId);
                continue;
            }
        }
        forwarded.push_back(std::move(copied));
        scriptIt->second->contributions[listId].insert(prefixedId);
        ++accepted;
    }
    if (accepted == 0) {
        error = "没有可接受的条目（检查 items 是否对象数组、是否有非空 id）";
        return false;
    }
    nlohmann::json payload = {
        {"list", listId},
        {"owner", kScriptHostOwner},
        {"items", std::move(forwarded)},
    };
    publishEvent(m_bus, m_log, kListsAddTopic, payload);
    m_log.info("[script.host] 脚本 " + scriptId + " 贡献 " + listId + " " +
               std::to_string(accepted) + " 条");
    return true;
}

bool ScriptHost::listsRemoveValue(const std::string& scriptId, const std::string& listId,
                                  const std::string& idsJson, std::string& error) {
    error.clear();
    const auto scriptIt = m_scripts.find(scriptId);
    if (scriptIt == m_scripts.end()) {
        error = "脚本不存在: " + scriptId;
        return false;
    }
    if (listId.empty()) {
        error = "list id 为空";
        return false;
    }
    // idsJson 支持两种写法：JSON 数组 ["a","b"]（推荐）或单个 id 字符串 "a"。
    std::vector<std::string> rawIds;
    const nlohmann::json parsed = nlohmann::json::parse(idsJson, nullptr, false);
    if (parsed.is_array()) {
        for (const nlohmann::json& id : parsed) {
            if (id.is_string() && !id.get<std::string>().empty()) {
                rawIds.push_back(id.get<std::string>());
            }
        }
    } else if (parsed.is_string()) {
        rawIds.push_back(parsed.get<std::string>());
    } else if (!parsed.is_discarded() && idsJson.find('\0') == std::string::npos) {
        // 不是 JSON：按单个裸 id 处理（脚本里写 "my.command" 也可以）。
        rawIds.push_back(idsJson);
    } else {
        error = "host.lists.remove 的第二个参数必须是 JSON 数组文本或 id 字符串";
        return false;
    }
    if (rawIds.empty()) {
        error = "要撤回的 id 列表为空";
        return false;
    }
    nlohmann::json ids = nlohmann::json::array();
    auto& contributions = scriptIt->second->contributions[listId];
    for (const std::string& rawId : rawIds) {
        std::string prefixedId = scriptId;
        prefixedId.push_back(kContributionPrefixSeparator);
        prefixedId += rawId;
        ids.push_back(prefixedId);
        contributions.erase(prefixedId);
    }
    nlohmann::json payload = {
        {"list", listId},
        {"owner", kScriptHostOwner},
        {"ids", std::move(ids)},
    };
    publishEvent(m_bus, m_log, kListsRemoveTopic, payload);
    return true;
}

void ScriptHost::retractContributionsLocked(Script& script) {
    for (const auto& [listId, ids] : script.contributions) {
        if (ids.empty()) {
            continue;
        }
        nlohmann::json idsJson = nlohmann::json::array();
        for (const std::string& id : ids) {
            idsJson.push_back(id);
        }
        nlohmann::json payload = {
            {"list", listId},
            {"owner", kScriptHostOwner},
            {"ids", std::move(idsJson)},
        };
        publishEvent(m_bus, m_log, kListsRemoveTopic, payload);
    }
    script.contributions.clear();
}

// ============================================================================
//  plugin_children_list 投影
// ============================================================================

void ScriptHost::publishChildrenListLocked() {
    nlohmann::json items = nlohmann::json::array();
    std::set<std::string> currentIds;
    for (const auto& [id, script] : m_scripts) {
        const ScriptMetadata& metadata = script->metadata;
        nlohmann::json item = {
            {"id", id},
            {"name", resolveScriptTextLocked(id + ".name", metadata.name)},
            {"version", metadata.version},
            {"state", stateName(script->state)},
            // enabled 是"用户期望的开关"，failed 脚本仍可能被用户勾着（重启会重试）。
            {"enabled", script->desiredEnabled},
            {"order", metadata.order},
        };
        const std::string description =
            resolveScriptTextLocked(id + ".description", metadata.description);
        if (!description.empty()) {
            item["description"] = description;
        }
        if (!script->reason.empty()) {
            item["reason"] = script->reason;
        }
        if (!metadata.scope.empty()) {
            item["scope"] = metadata.scope;
        }
        if (!metadata.provides.empty()) {
            item["provides"] = metadata.provides;
        }
        items.push_back(std::move(item));
        currentIds.insert(id);
    }

    // 消失的脚本（删目录/改 id）必须从列表里删掉：lists.add 只 upsert，不删条目。
    nlohmann::json stale = nlohmann::json::array();
    for (const std::string& id : m_publishedChildIds) {
        if (currentIds.count(id) == 0) {
            stale.push_back(id);
        }
    }
    if (!stale.empty()) {
        nlohmann::json payload = {
            {"list", kPluginChildrenListId},
            {"owner", kScriptHostOwner},
            {"ids", std::move(stale)},
        };
        publishEvent(m_bus, m_log, kListsRemoveTopic, payload);
    }
    if (!items.empty()) {
        nlohmann::json payload = {
            {"list", kPluginChildrenListId},
            {"owner", kScriptHostOwner},
            {"items", std::move(items)},
        };
        publishEvent(m_bus, m_log, kListsAddTopic, payload);
    }
    m_publishedChildIds = std::move(currentIds);
    m_childrenDirty = false;
}

// ============================================================================
//  i18n_source_list 投影
// ============================================================================

void ScriptHost::rebuildI18nTablesLocked() {
    if (!m_i18n) {
        return;
    }
    // 合并各脚本的语言表：tag -> { "<脚本 id>.<key>": 文本 }。同名 key 由后加载脚本覆盖
    // （脚本 id 前缀保证正常不会撞；撞了说明两个脚本 id 相同，已在扫描阶段拒绝）。
    std::map<std::string, nlohmann::json> merged;
    std::set<std::string> publishedKeys;
    for (const auto& [id, script] : m_scripts) {
        if (!script->metadataValid || !script->metadata.i18n.is_object()) {
            continue;
        }
        for (auto tagIt = script->metadata.i18n.begin();
             tagIt != script->metadata.i18n.end(); ++tagIt) {
            if (!tagIt.value().is_object()) {
                continue;
            }
            nlohmann::json& table = merged[tagIt.key()];
            if (!table.is_object()) {
                table = nlohmann::json::object();
            }
            for (auto textIt = tagIt.value().begin(); textIt != tagIt.value().end(); ++textIt) {
                if (!textIt.value().is_string()) {
                    continue;
                }
                const std::string key = id + "." + textIt.key();
                table[key] = textIt.value().get<std::string>();
                publishedKeys.insert(key);
            }
        }
    }

    if (merged.empty()) {
        // 所有脚本都没有语言表：撤回上一次发布过的 key（I18n::loadTables 在空表时会
        // 保留旧表，所以这条路径必须自己清理，否则删掉脚本后旧文案永久残留）。
        if (!m_publishedI18nKeys.empty()) {
            nlohmann::json ids = nlohmann::json::array();
            for (const std::string& key : m_publishedI18nKeys) {
                ids.push_back(key);
            }
            nlohmann::json payload = {
                {"list", kI18nSourceListId},
                {"owner", kScriptHostOwner},
                {"ids", std::move(ids)},
            };
            publishEvent(m_bus, m_log, kListsRemoveTopic, payload);
            m_publishedI18nKeys.clear();
        }
        return;
    }

    // 每语言一张表（@meta + key → 文本），交给 shot::I18n 统一发布（它会先撤回旧 key）。
    std::vector<std::string> tables;
    tables.reserve(merged.size());
    for (const auto& [tag, texts] : merged) {
        nlohmann::json table = nlohmann::json::object();
        table["@meta"] = tag;
        for (auto it = texts.begin(); it != texts.end(); ++it) {
            table[it.key()] = it.value();
        }
        tables.push_back(dumpJson(table));
    }
    std::vector<const char*> pointers;
    pointers.reserve(tables.size());
    for (const std::string& table : tables) {
        pointers.push_back(table.c_str());
    }
    m_i18n->loadTables(pointers.data(), pointers.size());
    m_publishedI18nKeys.assign(publishedKeys.begin(), publishedKeys.end());
    // 留一条可核对的日志（自检/真机排错时不用去解析 i18n_list 快照）。
    std::string example;
    for (const auto& [id, script] : m_scripts) {
        if (script->metadataValid && script->metadata.i18n.is_object()) {
            example = id + ".name=" + resolveScriptTextLocked(id + ".name", script->metadata.name);
            break;
        }
    }
    m_log.info("[script.host] 已发布 i18n 语言表 " + std::to_string(merged.size()) + " 种语言 / " +
               std::to_string(publishedKeys.size()) + " 条 key" +
               (example.empty() ? std::string() : "，示例 " + example));
}

std::string ScriptHost::resolveScriptTextLocked(const std::string& key,
                                                const std::string& fallback) {
    if (!m_i18n) {
        return fallback;
    }
    // tr 返回内部表的 c_str；这里立刻拷成 std::string（下一次 refresh 会重建内部表）。
    const char* text = m_i18n->tr(key.c_str(), fallback.c_str());
    return (text != nullptr) ? std::string(text) : fallback;
}

// ============================================================================
//  config_list 重建触发
// ============================================================================

void ScriptHost::requestConfigListRebuildLocked() {
    // 宿主没有"请重建 config_list"的公开入口；lists.update 的处理尾巴恰好会
    // rebuildConfigListLocked()（见 src/host/hostListCatalog.cpp 的 handleUpdate），
    // 用空 changes 走这条路径即可让脚本集合/状态变化立刻反映到设置页。
    // TODO: 等宿主提供显式请求（或 lists.changed 触发规则）后删掉这个绕行。
    nlohmann::json payload = {
        {"list", kConfigListId},
        {"tag", "script-host-refresh"},
        {"changes", nlohmann::json::array()},
    };
    publishEvent(m_bus, m_log, kListsUpdateTopic, payload);
}

// ============================================================================
//  LuaRuntimeServices：脚本 host.* 回调绑定
// ============================================================================

LuaRuntimeServices ScriptHost::makeRuntimeServicesLocked(const std::string& scriptId) {
    LuaRuntimeServices services;
    services.log = [this](int32_t level, const std::string& message) {
        m_log.log(level, message);
    };
    services.emit = [this](const std::string& topic, const std::string& payload) {
        return m_bus.publish(topic.c_str(), payload);
    };
    services.configGet = [this](const std::string& key, bool& found) {
        const std::string value = m_config.getString(key.c_str(), "\x1Fmissing\x1F");
        if (value == "\x1Fmissing\x1F") {
            found = false;
            return std::string();
        }
        found = true;
        return value;
    };
    services.configSet = [this](const std::string& key, const std::string& value) {
        if (!m_config.setString(key.c_str(), value)) {
            return false;
        }
        m_config.save();  // 低频写入：每次都落盘，避免"改了配置但重启丢失"
        return true;
    };
    services.settingsGet = [this, scriptId](const std::string& key, bool& found, int& kind) {
        kind = SHOT_CONFIG_KIND_STRING;
        return settingsGetValue(scriptId, key, found, kind);
    };
    services.settingsSet = [this, scriptId](const std::string& key, const std::string& value,
                                            std::string& error) {
        return settingsSetValue(scriptId, key, value, error);
    };
    services.listsAdd = [this, scriptId](const std::string& listId, const std::string& itemsJson,
                                     std::string& error) {
        return listsAddValue(scriptId, listId, itemsJson, error);
    };
    services.listsRemove = [this, scriptId](const std::string& listId, const std::string& idsJson,
                                        std::string& error) {
        return listsRemoveValue(scriptId, listId, idsJson, error);
    };
    services.i18nText = [this, scriptId](const std::string& key, const std::string& fallback) {
        // 脚本习惯写相对 key（"name"）；先按 `<脚本 id>.<key>` 查，再试完整 key。
        const std::string prefixed = resolveScriptTextLocked(scriptId + "." + key, fallback);
        if (prefixed != fallback) {
            return prefixed;
        }
        return resolveScriptTextLocked(key, fallback);
    };
    return services;
}

}  // namespace script_host
