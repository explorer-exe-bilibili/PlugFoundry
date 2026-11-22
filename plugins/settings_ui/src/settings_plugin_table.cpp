// settings_plugin_table —— 「插件」页签的渲染：启用复选框 / 插件名(id) + 描述 /
// 版本 / 状态；以及"禁用被依赖插件"的确认弹窗。
//
// 数据来自 settings_model.cpp 读出的注册表快照（PluginRow）。名字与描述先按
// i18n_list 的 plugin.name / plugin.description 解析（owner = 插件 id），解析
// 不到时分别退回 metadata 名与 plugin_list 的 description；两者都没有就只显示
// id / 不显示描述。勾选只改本地 enabledPending，真正 set_enabled 在
// settings_apply.cpp。入口插件（settings_ui.main 自己）的复选框在这里置灰：
// 禁用它会连设置页一起卸载。
//
// 禁用确认：勾掉一个 plugin_list 里 dependents 非空的插件时，宿主应用启停会级联
// 禁用它的全部子插件（它消费的能力提供者），所以不能直接生效。这里先把该行保持
// 未勾选、弹出模态确认框（列出子插件显示名），用户选「一并禁用」才保持未勾选、
// 选「回退」则恢复勾选且不发任何请求。真正的级联顺序由宿主负责，设置页只消费
// plugin_list 的 dependents 快照（数据形状不进 ABI）。

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include "imgui.h"

#include "plugin_entry.h"
#include "settings_panel_impl.h"
#include "shot_plugin_helpers.h"

namespace settings_ui {
namespace {

/** @brief 禁用确认弹窗的 ImGui id；弹窗是独立窗口，不继承表格行的 id 栈。 */
constexpr char kDependentsDisablePopup[] = "##dependents_disable";

/** @brief 确认弹窗正文最多列几个依赖者显示名（超出时用"等"收尾，正文另有总数）。 */
constexpr std::size_t kDependentsShown = 5;

}  // namespace

void SettingsPanel::Impl::renderPluginPage() {
    if (registryUnavailable) {
        ImGui::TextDisabled(
            "%s", tr("settings_ui.registry_unavailable",
                     "宿主未提供插件注册表服务（shot.host.plugin_registry）："
                     "当前宿主不能管理插件启停。"));
        return;
    }
    if (plugins.empty()) {
        ImGui::TextDisabled("%s", tr("settings_ui.no_plugins", "没有已安装的插件。"));
        return;
    }
    renderPluginTable();
}

void SettingsPanel::Impl::renderPluginTable() {
    // 页签本身已经叫「插件」，这里只留一句操作提示，不再套 CollapsingHeader：
    // 再套一层折叠标题会让表格默认折起来，用户要点两次才能看到内容。
    ImGui::TextUnformatted(tr(
        "settings_ui.plugin_table_title", "插件管理（勾选后要点「应用」才生效）"));
    const ImGuiTableFlags tableFlags =
        ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg;
    if (ImGui::BeginTable("##plugins", 4, tableFlags)) {
        // 固定列宽要同时放得下中文"启用"和英文"Enabled"（约 68px + padding）。
        ImGui::TableSetupColumn(tr("settings_ui.column_enabled", "启用"),
                                ImGuiTableColumnFlags_WidthFixed, 78.0f);
        ImGui::TableSetupColumn(tr("settings_ui.column_plugin", "插件"),
                                ImGuiTableColumnFlags_WidthStretch, 2.2f);
        ImGui::TableSetupColumn(tr("settings_ui.column_version", "版本"),
                                ImGuiTableColumnFlags_WidthFixed, 90.0f);
        ImGui::TableSetupColumn(tr("settings_ui.column_status", "状态"),
                                ImGuiTableColumnFlags_WidthStretch, 2.0f);
        ImGui::TableHeadersRow();
        for (PluginRow& row : plugins) {
            renderPluginRow(row);
        }
        ImGui::EndTable();
    }
}

void SettingsPanel::Impl::renderPluginRow(PluginRow& row) {
    ImGui::PushID(row.status.id.c_str());
    ImGui::TableNextRow();

    ImGui::TableNextColumn();
    // 入口插件不能禁用自己：设置页就活在这个插件里，禁用等于把正在用的入口卸载掉。
    // 宿主不为此加特判（SETTINGS.md §3.1），所以这里把复选框置灰。
    const bool isEntry = (row.status.id == kSettingsUi.id);
    bool checked = row.enabledPending;
    if (isEntry) {
        ImGui::BeginDisabled();
        ImGui::Checkbox("##enabled", &checked);
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip(
                "%s", tr("settings_ui.entry_disabled_tooltip",
                         "入口插件不能禁用自己（禁用会连设置页一起卸载）"));
        }
    } else if (ImGui::Checkbox("##enabled", &checked)) {
        if (!checked && !row.dependents.empty()) {
            // 勾掉一个有已加载依赖者的插件：宿主应用时会级联禁用这些依赖者，
            // 不能当普通勾选处理。先保持未勾选（视觉上就是"待应用"），再弹确认框；
            // 「回退」由 cancelDependentsDisable 把勾选恢复，全程不发启停请求。
            row.enabledPending = false;
            beginDependentsDisable(row.status.id);
        } else {
            row.enabledPending = checked;
        }
    }

    ImGui::TableNextColumn();
    // 名字的解析顺序：plugin.name 译文 → metadata name（注册表快照）→ id。
    // 解析逻辑抽成 pluginDisplayName：禁用确认弹窗里的插件名/依赖者名也要同一套。
    const std::string displayName = pluginDisplayName(row);
    const std::string label =
        (displayName == row.status.id)
            ? displayName
            : trFormat("settings_ui.name_with_id", "%s（%s）", displayName.c_str(),
                       row.status.id.c_str());
    ImGui::TextUnformatted(label.c_str());
    if (isEntry) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", tr("settings_ui.entry_marker", "（入口）"));
    }
    if (row.enabledPending != row.enabledNow) {
        ImGui::SameLine();
        ImGui::TextColored(kToneWarning, "%s",
                           tr("settings_ui.pending_marker", "（待应用）"));
    }

    // 描述：plugin.description 译文 → plugin_list.description（metadata 原文）→ 不显示。
    // TextWrapped 按插件列宽自动换行，ImGui 据此把行高撑到放得下名称 + 描述两行；
    // 这里不写死行高，否则长描述会被裁掉、短描述又留下大块空白。
    const char* const kPluginDescriptionKey = "plugin.description";
    const char* const localizedDescription =
        resolve(row.status.id.c_str(), kPluginDescriptionKey);
    const bool hasLocalizedDescription =
        (localizedDescription != nullptr) &&
        (std::string_view(localizedDescription) != kPluginDescriptionKey);
    const std::string description =
        hasLocalizedDescription ? std::string(localizedDescription) : row.description;
    if (!description.empty()) {
        // 描述是辅助信息：用禁用文字色压一级，避免和插件名抢注意力。
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
        ImGui::TextWrapped("%s", description.c_str());
        ImGui::PopStyleColor();
    }

    ImGui::TableNextColumn();
    ImGui::TextUnformatted(row.status.version.empty() ? "-" : row.status.version.c_str());

    ImGui::TableNextColumn();
    ImVec4 stateColor = kToneNormal;
    const char* stateText = tr("settings_ui.state_unknown", "未知状态");
    switch (row.status.state) {
        case SHOT_PLUGIN_STATE_LOADED:
            stateText = tr("settings_ui.state_loaded", "已加载");
            stateColor = kToneSuccess;
            break;
        case SHOT_PLUGIN_STATE_DISABLED:
            stateText = tr("settings_ui.state_disabled", "已禁用");
            stateColor = kToneWarning;
            break;
        case SHOT_PLUGIN_STATE_FAILED:
            stateText = tr("settings_ui.state_failed", "加载失败");
            stateColor = kToneError;
            break;
        default:
            break;
    }
    ImGui::TextColored(stateColor, "%s", stateText);
    // 拒绝/失败原因：plugins.changed 带回的优先，其次用注册表快照里的原因。
    const std::string& detail = row.message.empty() ? row.status.reason : row.message;
    if (!detail.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, kToneError);
        ImGui::TextWrapped("%s", detail.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::PopID();
}

// ---------------------------------------------------------------------------
// 被依赖插件的禁用确认（状态机 + 模态弹窗）
// ---------------------------------------------------------------------------
PluginRow* SettingsPanel::Impl::findPluginRow(const std::string& pluginId) {
    for (PluginRow& row : plugins) {
        if (row.status.id == pluginId) {
            return &row;
        }
    }
    return nullptr;
}

std::string SettingsPanel::Impl::pluginDisplayName(const PluginRow& row) const {
    // 名字的解析顺序：plugin.name 译文 → metadata name（注册表快照）→ id。
    // 另一个 agent 正在给各插件补 plugin.name 文案，不能假设它一定存在；
    // i18n 查不到时 resolve 原样返回 key，所以"结果 == key"就是没有译文。
    const char* const kPluginNameKey = "plugin.name";
    const char* const localizedName = resolve(row.status.id.c_str(), kPluginNameKey);
    if (localizedName != nullptr && std::string_view(localizedName) != kPluginNameKey) {
        return std::string(localizedName);
    }
    if (!row.status.name.empty()) {
        return row.status.name;
    }
    return row.status.id;  // metadata 名缺失时用 id 兜底（宿主已按此投影）
}

std::string SettingsPanel::Impl::displayNameForPluginId(const std::string& pluginId) const {
    for (const PluginRow& row : plugins) {
        if (row.status.id == pluginId) {
            return pluginDisplayName(row);
        }
    }
    // dependents 来自宿主快照，理论上每项都在已安装清单里；真遇到不在的快照
    // （插件刚被卸载）就用 id 兜底，至少让人知道是谁，而不是在正文里留空。
    return pluginId;
}

std::string SettingsPanel::Impl::describeDependents(
    const std::vector<std::string>& dependents) const {
    const char* const separator = tr("settings_ui.dependents_separator", "、");
    std::string text;
    const std::size_t shown = std::min(dependents.size(), kDependentsShown);
    for (std::size_t index = 0; index < shown; ++index) {
        if (index > 0) {
            text += separator;
        }
        text += displayNameForPluginId(dependents[index]);
    }
    if (dependents.size() > shown) {
        // 依赖者很多时只列前 5 个（modal 不能被撑爆）；总数已经在正文里给出，
        // 这里的"等"只表示省略，不再重复数量。
        text += tr("settings_ui.dependents_ellipsis", " 等");
    }
    return text;
}

void SettingsPanel::Impl::beginDependentsDisable(const std::string& pluginId) {
    if (dependentsDisableConfirm.active) {
        // 防御：模态弹窗正常不会让第二个复选框被点到；真出现时先按「回退」收尾旧会话。
        cancelDependentsDisable();
    }
    dependentsDisableConfirm.active = true;
    dependentsDisableConfirm.pendingDisableId = pluginId;
    shot::Logger(host).info("settings_ui：禁用被依赖插件 " + pluginId + " 需要用户确认");
}

void SettingsPanel::Impl::confirmDependentsDisable() {
    if (!dependentsDisableConfirm.active) {
        return;
    }
    const std::string pluginId = dependentsDisableConfirm.pendingDisableId;
    dependentsDisableConfirm = DependentsDisableConfirm{};
    // 保持未勾选：真正的禁用发生在用户点「应用」→ beginApplyPlugins → 宿主级联
    // （先禁用目标、再禁用它消费的子插件）。这里不发任何请求，也不改状态栏——该行
    // 本来就显示「（待应用）」。
    shot::Logger(host).info("settings_ui：确认一并禁用依赖 " + pluginId +
                            " 的插件（点「应用」后由宿主级联）");
}

void SettingsPanel::Impl::cancelDependentsDisable() {
    if (!dependentsDisableConfirm.active) {
        return;
    }
    const std::string pluginId = dependentsDisableConfirm.pendingDisableId;
    dependentsDisableConfirm = DependentsDisableConfirm{};
    // 恢复勾选 = 回到用户点复选框之前的状态（那一行本来就勾着，否则不会触发确认）。
    // 插件已被卸载 / 行已消失时没有可恢复的行，只结束会话。
    if (PluginRow* row = findPluginRow(pluginId)) {
        row->enabledPending = true;
    }
    setStatus(Tone::Normal,
              tr("settings_ui.dependents_disable_cancelled", "已取消，插件保持启用"));
    shot::Logger(host).info("settings_ui：已回退禁用被依赖插件 " + pluginId + "，插件保持启用");
}

bool SettingsPanel::Impl::isConfirmingDependentsDisable() const {
    return dependentsDisableConfirm.active;
}

void SettingsPanel::Impl::renderDependentsDisablePopup() {
    if (dependentsDisableConfirm.active) {
        if (!ImGui::IsPopupOpen(kDependentsDisablePopup)) {
            // 每帧检查：弹窗被 ImGui 意外关掉（例如 Esc 的默认弹窗行为）时也能恢复；
            // 真正的取消在下面的 Esc 分支里做，不会留下"行已勾掉、却没有弹窗"的状态。
            ImGui::OpenPopup(kDependentsDisablePopup);
        }
        // TextWrapped 在 auto-resize 窗口上没有其它控件撑宽时不会自己折行（imgui.h 的
        // TextWrapped 注释），所以按字号给一个固定宽度：DPI 放大后字体变大，窗口跟着
        // 变宽；同时不超过视口，窗口被拖得很窄时正文仍然完整可见。高度传 0 交给
        // ImGui 按内容自适应。
        const ImGuiIO& io = ImGui::GetIO();
        const float maxWidth = std::max(280.0f, io.DisplaySize.x - 48.0f);
        const float preferredWidth = std::min(maxWidth, ImGui::GetFontSize() * 30.0f);
        ImGui::SetNextWindowSize(ImVec2(preferredWidth, 0.0f), ImGuiCond_Always);
    }
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoSavedSettings;
    if (!ImGui::BeginPopupModal(kDependentsDisablePopup, nullptr, flags)) {
        return;
    }
    PluginRow* row = dependentsDisableConfirm.active
                         ? findPluginRow(dependentsDisableConfirm.pendingDisableId)
                         : nullptr;
    if (row == nullptr) {
        // 会话已结束（回退 / 一并禁用）或目标行被刷新掉：关掉残留的弹窗 id，
        // 否则它留在 ImGui 的 popup 栈里，下一次打开会复用旧会话。
        dependentsDisableConfirm = DependentsDisableConfirm{};
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }
    if (row->dependents.empty()) {
        // 刷新后宿主说"已经没有加载中的依赖者"：不再需要级联确认，按用户的普通
        // 未勾选处理（不恢复勾选，也不弹窗），等「应用」即可。
        dependentsDisableConfirm = DependentsDisableConfirm{};
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }

    ImGui::TextUnformatted(tr("settings_ui.dependents_disable_title", "禁用被依赖的插件？"));
    ImGui::Spacing();
    // 正文三段：插件显示名、依赖者数量、依赖者显示名列表；数量与列表都来自
    // plugin_list 的 dependents 快照（超过 5 个只列前 5 个 + "等"，总数仍给出）。
    const std::string body = trFormat(
        "settings_ui.dependents_disable_body",
        "禁用「%s」会同时禁用依赖它的 %d 个插件：%s。一并禁用依赖者，还是回退？",
        pluginDisplayName(*row).c_str(), static_cast<int>(row->dependents.size()),
        describeDependents(row->dependents).c_str());
    ImGui::TextWrapped("%s", body.c_str());
    ImGui::Spacing();
    ImGui::Separator();

    bool confirmed = false;
    bool reverted = false;
    if (ImGui::Button(tr("settings_ui.dependents_disable_confirm", "一并禁用"))) {
        confirmed = true;
    }
    ImGui::SameLine();
    if (ImGui::Button(tr("settings_ui.dependents_disable_cancel", "回退"))) {
        reverted = true;
    }
    // Esc 与「回退」等价：模态弹窗没有右上角 X，键盘退出路径要自己接住
    // （窗口层的 Esc 处理已经先让给本弹窗，见 SettingsWindow::Impl::onKey）。
    if (!confirmed && !reverted && ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        reverted = true;
    }
    if (confirmed) {
        confirmDependentsDisable();
        ImGui::CloseCurrentPopup();
    } else if (reverted) {
        cancelDependentsDisable();
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

}  // namespace settings_ui
