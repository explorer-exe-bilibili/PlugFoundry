// settings_update —— 「常规」页顶部的「软件更新」状态区：读 update_status_list 快照、
// 渲染只读状态，并把按钮点击折成事件总线上的两个空负载事件。
//
// 数据来源（auto_update.main 用 lists.add 贡献，宿主给条目注入 owner）：
//   update_status_list = JSON 数组，条目形如
//   {"id":"status","state":"idle|checking|up_to_date|available|downloading|ready|
//    installing|error","current_version":"0.3.0","latest_version":"",
//    "last_checked_at":0,"action":"none|download|install","progress":0,"message":"..."}
//   本文件只读快照：优先 id == "status" 的对象，没有时退回第一个对象；字段缺失按默认值。
//
// 为什么独立成文件：状态区有自己的解析、时间格式化、文案映射与按钮交互，和配置表单/
// 提交状态机无关。只在 refresh() / lists.changed(update_status_list) 时重读一次（绝不在
// 渲染循环里解析 JSON），渲染只读 Impl::updateStatus 这份本地副本。
//
// 按钮只发布事件：update.check（检查更新）/ update.action（下载或重启安装，由快照的
// action 决定），空负载。不直接调用 auto_update，不发 lists.update/commit，也不碰配置
// 编辑缓冲与「应用」状态机；状态何时变化完全以 auto_update 随后更新的快照为准。
//
// 降级：列表读不到/空/非 JSON/非数组/没有合法对象 → 区块整块不显示（安静降级）；
// 格式错误最多记一次中文 WARN（解析恢复成功后复位）；无事件总线时点击无效并记 WARN。

#include <algorithm>
#include <cmath>
#include <ctime>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

#include "settings_panel_impl.h"
#include "shot_plugin_helpers.h"

namespace settings_ui {
namespace {

// last_checked_at 的合法上限：9999-12-31 23:59:59 UTC。先挡一层，避免把越界秒数直接
// 交给 localtime_s / localtime_r（MSVC 对约 3000 年之后的值会失败，部分平台还可能溢出）。
constexpr long long kMaxUnixSeconds = 253402300799LL;

/**
 * @brief 读一个字符串字段；缺失、null 或类型不对时返回空串（按默认值处理）。
 *
 * 快照来自别的插件、经过 JSON 边界：类型不对只影响这一个字段的显示，不该让整条状态
 * 消失或抛异常（nlohmann 的 get<std::string> 类型不匹配会抛）。
 */
std::string jsonStringField(const nlohmann::json& object, const char* field) {
    const auto it = object.find(field);
    if (it == object.end() || !it->is_string()) {
        return {};
    }
    return it->get<std::string>();
}

/**
 * @brief 读 last_checked_at（Unix 秒整数）；缺失/类型不对/非正数/越界统一返回 0。
 *
 * 0 是协议里的「从未检查」，调用方据此显示「从未检查」，不需要再区分坏数据和 0。
 */
long long jsonUnixSeconds(const nlohmann::json& object, const char* field) {
    const auto it = object.find(field);
    if (it == object.end()) {
        return 0;
    }
    if (it->is_number_unsigned()) {
        const unsigned long long value = it->get<unsigned long long>();
        if (value == 0 || value > static_cast<unsigned long long>(kMaxUnixSeconds)) {
            return 0;
        }
        return static_cast<long long>(value);
    }
    if (it->is_number_integer()) {
        const long long value = it->get<long long>();
        if (value <= 0 || value > kMaxUnixSeconds) {
            return 0;
        }
        return value;
    }
    return 0;
}

/**
 * @brief 读可选 progress（0..100）：缺失/非数字时 present=false；数字越界 clamp 到 [0,100]。
 *
 * 协议写的是整数，但这里按数字宽容读取并 clamp：坏数据最多显示成 0% 或 100%，
 * 不会让渲染层的整数格式化崩掉。
 *
 * @param[out] present 是否读到了合法数字（false = 快照没给进度，不显示百分比）。
 * @return clamp 后的整数进度；缺失时 0。
 */
int jsonClampedProgress(const nlohmann::json& object, const char* field, bool& present) {
    present = false;
    const auto it = object.find(field);
    if (it == object.end() || !it->is_number()) {
        return 0;
    }
    const double raw = it->get<double>();
    if (!std::isfinite(raw)) {
        return 0;  // 非有限值当作缺失；正常 JSON 不会有，防御扩展/手写数据
    }
    present = true;
    return static_cast<int>(std::lround(std::clamp(raw, 0.0, 100.0)));
}

/**
 * @brief 把 Unix 秒格式化成**本地时间** "YYYY-MM-DD HH:mm"；0/越界/转换失败返回空串。
 *
 * last_checked_at 是 UTC 秒数，界面上要按用户本地时区显示；localtime 族不是线程安全的，
 * Windows 用 localtime_s、POSIX 用 localtime_r。失败（例如 MSVC 对约 3000 年之后的值
 * 返回 EINVAL）返回空串，由调用方降级成「从未检查」，不让坏数据崩界面。
 */
std::string formatLocalCheckTime(long long unixSeconds) {
    if (unixSeconds <= 0 || unixSeconds > kMaxUnixSeconds) {
        return {};
    }
    const std::time_t seconds = static_cast<std::time_t>(unixSeconds);
    std::tm local{};
#ifdef _WIN32
    if (localtime_s(&local, &seconds) != 0) {
        return {};
    }
#else
    if (localtime_r(&seconds, &local) == nullptr) {
        return {};
    }
#endif
    // 正常年份范围（1970..9999）；防止极端值下 strftime 溢出缓冲。
    if (local.tm_year < 70 || local.tm_year > 8099) {
        return {};
    }
    char buffer[32] = {};
    const std::size_t written = std::strftime(buffer, sizeof(buffer), "%Y-%m-%d %H:%M", &local);
    if (written == 0) {
        return {};
    }
    return std::string(buffer, written);
}

/** @brief 该状态是否表示 auto_update 正忙（检查/下载/安装期间两个按钮都置灰）。 */
bool isBusyUpdateState(std::string_view state) {
    return state == "checking" || state == "downloading" || state == "installing";
}

}  // namespace

bool SettingsPanel::Impl::parseUpdateStatusJson(std::string_view text, UpdateStatus& out) {
    out = UpdateStatus{};
    if (text.empty()) {
        return true;  // 空串 = 没有快照：不是格式错误，调用方安静隐藏区块
    }
    const nlohmann::json document =
        nlohmann::json::parse(text.begin(), text.end(), nullptr, /*allow_exceptions=*/false);
    if (document.is_discarded() || !document.is_array()) {
        return false;
    }
    const nlohmann::json* chosen = nullptr;
    for (const nlohmann::json& entry : document) {
        if (!entry.is_object()) {
            continue;  // 非对象条目不是合法条目：跳过，继续找后面的对象
        }
        // 优先 id == "status"；没有时退回第一个对象（老版本/手写数据可能不带 id）。
        if (jsonStringField(entry, "id") == "status") {
            chosen = &entry;
            break;
        }
        if (chosen == nullptr) {
            chosen = &entry;
        }
    }
    if (chosen == nullptr) {
        return true;  // 数组里没有任何对象：按"没有合法条目"处理，安静隐藏区块
    }
    const nlohmann::json& entry = *chosen;
    out.available = true;
    out.state = jsonStringField(entry, "state");
    if (out.state.empty()) {
        out.state = "idle";  // 缺失或类型不对按 idle 兜底；未知的非空字符串原样留给渲染层兜底
    }
    out.currentVersion = jsonStringField(entry, "current_version");
    out.latestVersion = jsonStringField(entry, "latest_version");
    out.lastCheckedAt = jsonUnixSeconds(entry, "last_checked_at");
    out.action = jsonStringField(entry, "action");
    if (out.action.empty()) {
        out.action = "none";
    }
    out.progress = jsonClampedProgress(entry, "progress", out.hasProgress);
    out.message = jsonStringField(entry, "message");
    return true;
}

void SettingsPanel::Impl::refreshUpdateStatus() {
    updateStatus = UpdateStatus{};
    if (host == nullptr) {
        updateListWarned = false;
        return;
    }
    shot::PluginLists lists(host);
    if (!lists.available()) {
        updateListWarned = false;
        return;  // 老宿主没有列表服务：没有更新状态可显示，安静降级
    }
    const std::string text = lists.json(kUpdateStatusListId);
    if (text.empty()) {
        updateListWarned = false;
        return;  // 列表未贡献 / auto_update 被禁用或卸载后宿主清空：区块随之消失
    }
    if (!parseUpdateStatusJson(text, updateStatus)) {
        updateStatus = UpdateStatus{};
        // 列表格式错误只在连续失败期间记一次 WARN，避免反复到来的坏快照刷日志。
        if (!updateListWarned) {
            updateListWarned = true;
            shot::Logger(host).warn(
                "settings_ui：update_status_list 不是合法 JSON 数组，软件更新区块暂不显示");
        }
        return;
    }
    updateListWarned = false;
}

bool SettingsPanel::Impl::publishUpdateEvent(const char* topic) {
    if (topic == nullptr) {
        return false;
    }
    // 空负载：shot::EventBus::publish 对空 string_view 传 data=nullptr,len=0（协议的空负载）。
    if (!publishEvent(host, topic, std::string_view())) {
        shot::Logger(host).warn(std::string("settings_ui：发布 ") + topic +
                                " 失败（事件总线不可用或队列已满）");
        return false;
    }
    shot::Logger(host).info(std::string("settings_ui：已发布 ") + topic + "（空负载）");
    return true;
}

void SettingsPanel::Impl::renderUpdateSection() {
    if (!updateStatus.available) {
        return;  // 没有合法的 update_status_list 快照：区块整体不显示，也不占布局
    }
    const UpdateStatus& status = updateStatus;

    const std::string versionText = status.currentVersion.empty()
        ? std::string(tr("settings_ui.update_version_unknown", "未知"))
        : status.currentVersion;
    const std::string currentLine =
        trFormat("settings_ui.update_current", "当前版本 %s", versionText.c_str());
    const std::string checkedTime = formatLocalCheckTime(status.lastCheckedAt);
    const std::string checkedLine =
        checkedTime.empty()
            ? std::string(tr("settings_ui.update_never_checked", "从未检查"))
            : trFormat("settings_ui.update_last_checked", "上次检查：%s", checkedTime.c_str());

    // 状态文案与语气完全由快照的 state 决定；忙碌状态（checking/downloading/installing）
    // 同时控制两个按钮置灰，与状态文案分支解耦，避免某个分支漏设置。
    const bool busy = isBusyUpdateState(status.state);
    Tone tone = Tone::Normal;
    std::string stateLine;
    if (status.state == "idle") {
        stateLine = tr("settings_ui.update_idle", "可检查更新");
    } else if (status.state == "checking") {
        stateLine = tr("settings_ui.update_checking", "正在检查更新…");
    } else if (status.state == "up_to_date") {
        tone = Tone::Success;
        stateLine = tr("settings_ui.update_up_to_date", "已是最新版本");
    } else if (status.state == "available") {
        tone = Tone::Warning;
        stateLine = status.latestVersion.empty()
            ? std::string(tr("settings_ui.update_available_no_version", "发现新版本"))
            : trFormat("settings_ui.update_available", "发现新版本：%s",
                       status.latestVersion.c_str());
    } else if (status.state == "downloading") {
        stateLine = status.hasProgress
            ? trFormat("settings_ui.update_downloading_progress", "正在下载更新… %d%%",
                       status.progress)
            : std::string(tr("settings_ui.update_downloading", "正在下载更新…"));
    } else if (status.state == "ready") {
        tone = Tone::Warning;
        stateLine = status.latestVersion.empty()
            ? std::string(tr("settings_ui.update_ready_no_version", "更新已就绪，可以重启并安装"))
            : trFormat("settings_ui.update_ready", "更新已就绪：%s",
                       status.latestVersion.c_str());
    } else if (status.state == "installing") {
        stateLine = tr("settings_ui.update_installing", "正在安装更新…");
    } else if (status.state == "error") {
        tone = Tone::Error;
        stateLine = status.message.empty()
            ? std::string(tr("settings_ui.update_error_no_detail", "更新失败"))
            : trFormat("settings_ui.update_error", "更新失败：%s", status.message.c_str());
    } else {
        stateLine = tr("settings_ui.update_state_unknown", "未知的更新状态");
    }

    // PushID 把区块的标题/按钮与配置表、插件表的 ImGui id 隔开，避免和配置项串 id。
    ImGui::PushID("settings_update_section");
    ImGui::Spacing();
    ImGui::SeparatorText(tr("settings_ui.update_title", "软件更新"));
    ImGui::TextUnformatted(currentLine.c_str());
    ImGui::TextUnformatted(checkedLine.c_str());
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextColored(toneColor(tone), "%s", stateLine.c_str());
    if (!status.message.empty() && status.state != "error") {
        // message 是 auto_update 给的最终文本，直接显示、不二次翻译；错误状态已并入状态行，
        // 不再重复画一遍。TextUnformatted 在 PushTextWrapPos 下按窗口宽度换行。
        ImGui::TextUnformatted(status.message.c_str());
    }
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
    // 点击后不在本地改写状态、也不假定成功：只发布事件，等 auto_update 更新快照后由
    // lists.changed 重读，按钮的禁用/文案才会随新状态变化（重复点击由 auto_update 去重）。
    ImGui::BeginDisabled(busy);
    if (ImGui::Button(tr("settings_ui.update_check", "检查更新"))) {
        publishUpdateEvent(kUpdateCheckTopic);
    }
    if (status.action == "download" || status.action == "install") {
        ImGui::SameLine();
        const char* actionLabel = (status.action == "download")
            ? tr("settings_ui.update_action_download", "下载更新")
            : tr("settings_ui.update_action_install", "重启并安装更新");
        if (ImGui::Button(actionLabel)) {
            publishUpdateEvent(kUpdateActionTopic);
        }
    }
    ImGui::EndDisabled();
    ImGui::Spacing();
    ImGui::Separator();  // 与下面的配置节分开
    ImGui::PopID();
}

}  // namespace settings_ui
