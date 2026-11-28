// settings_config_groups —— 配置页的两列表格外壳，以及脚本运行时（script_host）配置节的
// 「按脚本分组」渲染。
//
// 为什么需要分组：脚本运行时把每个脚本的配置项平铺在同一个 owner 下，配置键是
// `<脚本 id>/<配置键>`（见 plugins/script_host/src/script_host_config.cpp）；配置模型只按
// owner 分节，所以设置页原本会连续出现多个「启用 / 日志级别 / 马赛克块大小」，看不出属于
// 哪个脚本。本文件在**渲染时**按配置键第一个 '/' 前缀还原归属：每组前画一行
// 「脚本显示名（脚本 id）」标题 + 分隔线，组内条目仍走 settings_form.cpp 的
// renderConfigItem——控件、脏值标记、错误标红与「恢复默认」行为完全不变。
//
// 分组数据每帧从 ProviderSection 现算（不写回模型）：模型/应用流程仍只认 owner + 配置键，
// 不存在第二份归属表；脚本清单（Impl::scripts）只用来把脚本 id 翻译成显示名，运行时未加载 /
// 列表读不到时用 id 兜底（见 scriptDisplayNameForConfig 的注释）。
//
// 其它提供者（宿主 core / 普通插件）不走分组分支，仍是一节一张表，外观与行为不变。

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "imgui.h"
#include "settings_panel_impl.h"

namespace settings_ui {

bool SettingsPanel::Impl::isScriptHostConfigSection(const ProviderSection& section) const {
    // 1) 「插件」页分组树已经认定过脚本运行时本体行：直接用它的 id，避免两处各算一份。
    if (pluginTree.scriptHost != nullptr && pluginTree.scriptHost->status.id == section.id) {
        return true;
    }
    // 2) 树还没建好 / 以后有多个运行时宿主时：按插件清单的 metadata role 找同 id 的宿主行。
    //    判定只看 role、不写死插件 id，以后加 python/wasm 运行时宿主时不用改这里。
    for (const PluginRow& row : plugins) {
        if (row.role == kScriptHostRole && row.status.id == section.id) {
            return true;
        }
    }
    // 3) 兜底：plugin_list 读不到 / 老宿主的 role 字段缺失时退回固定 owner。这是脚本运行时
    //    贡献 config_list 的协议身份（plugins/script_host/README.md「对外列表/事件」），
    //    不是对某个插件实现的硬编码。
    return section.id == kScriptHostId;
}

std::string SettingsPanel::Impl::scriptDisplayNameForConfig(const std::string& scriptId) const {
    for (const ScriptRow& script : scripts) {
        if (script.id != scriptId) {
            continue;
        }
        // 解析层已经用 id 兜底过空名字，这里再兜一次：列表是运行时给的，坏数据不能变成空标题。
        return script.name.empty() ? scriptId : script.name;
    }
    // 脚本未加载 / 列表暂时读不到（运行时刚被禁用、plugin_children_list 还没回来）：
    // 返回 id，标题照常显示——分组只依赖配置键，不应该因为拿不到名字就丢组。
    return scriptId;
}

std::vector<ScriptConfigGroup> SettingsPanel::Impl::groupScriptConfigItems(
    ProviderSection& section) {
    std::vector<ScriptConfigGroup> groups;
    // 键里没有 '/' 的条目：运行时自身的全局配置，统一收进一组并固定放最前（脚本配置项
    // 都有 '<脚本 id>/' 前缀，所以这一组当前为空，只是给运行时以后的全局项留位置）。
    ScriptConfigGroup runtimeGroup;
    for (ConfigItem& item : section.items) {
        const std::string& key = item.desc.key;
        const std::size_t slash = key.find('/');
        if (slash == std::string::npos || slash == 0) {
            runtimeGroup.items.push_back(&item);
            continue;
        }
        const std::string scriptId = key.substr(0, slash);
        // 保持原顺序、连续同 id 归一组：运行时按脚本 id 发布配置项，正常每组是连续的；
        // 万一列表交错（同一脚本被拆成两段）就显示成两组同名标题，而不是把顺序打乱重排。
        if (groups.empty() || groups.back().scriptId != scriptId) {
            groups.push_back(ScriptConfigGroup{});
            groups.back().scriptId = scriptId;
        }
        groups.back().items.push_back(&item);
    }
    if (!runtimeGroup.items.empty()) {
        groups.insert(groups.begin(), std::move(runtimeGroup));
    }
    return groups;
}

void SettingsPanel::Impl::renderConfigItemsTable(const std::string& owner,
                                                 const std::vector<ConfigItem*>& items) {
    if (items.empty()) {
        return;
    }
    const ImGuiTableFlags tableFlags = ImGuiTableFlags_SizingStretchProp |
                                       ImGuiTableFlags_BordersInnerH |
                                       ImGuiTableFlags_PadOuterX;
    if (!ImGui::BeginTable("##items", 2, tableFlags)) {
        return;
    }
    ImGui::TableSetupColumn(tr("settings_ui.column_item", "配置项"),
                            ImGuiTableColumnFlags_WidthFixed, 200.0f);
    ImGui::TableSetupColumn(tr("settings_ui.column_value", "值"),
                            ImGuiTableColumnFlags_WidthStretch);
    for (ConfigItem* item : items) {
        renderConfigItem(*item, owner);
    }
    ImGui::EndTable();
}

void SettingsPanel::Impl::renderScriptHostConfigGroups(ProviderSection& section) {
    const std::vector<ScriptConfigGroup> groups = groupScriptConfigItems(section);
    for (std::size_t index = 0; index < groups.size(); ++index) {
        const ScriptConfigGroup& group = groups[index];
        // 组间空行：上一组最后一行和下一组标题贴在一起，会显得还是同一个脚本的配置。
        if (index > 0) {
            ImGui::Spacing();
        }
        // 标题行与组内表格用脚本 id + 组序号做 ImGui id 前缀：组标题不是控件，但表格与组内
        // 控件需要唯一 id（同一脚本理论上可能因列表交错出现两组，序号把两组分开）。
        ImGui::PushID(group.scriptId.empty() ? "##runtime" : group.scriptId.c_str());
        ImGui::PushID(static_cast<int>(index));
        if (group.scriptId.empty()) {
            ImGui::TextUnformatted(tr("settings_ui.script_config_runtime", "运行时"));
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", tr("settings_ui.script_config_runtime_tooltip",
                                           "脚本运行时自身的全局配置（不属于某个脚本）"));
            }
        } else {
            const std::string displayName = scriptDisplayNameForConfig(group.scriptId);
            const std::string tooltip =
                trFormat("settings_ui.script_config_group_tooltip", "以下配置项属于脚本：%s",
                         group.scriptId.c_str());
            ImGui::TextUnformatted(displayName.c_str());
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip("%s", tooltip.c_str());
            }
            // 灰字补脚本 id：脚本列表缺失时 displayName 就是 id，此时不必重复画一遍。
            if (displayName != group.scriptId) {
                ImGui::SameLine();
                ImGui::TextDisabled(
                    "%s", trFormat("settings_ui.script_config_script_id", "（%s）",
                                   group.scriptId.c_str())
                              .c_str());
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip("%s", tooltip.c_str());
                }
            }
        }
        // 分隔线把「属于哪个脚本」和下面这张表在视觉上绑成一组。每组重复一次表头，
        // 但列宽固定（配置项列 200px + 值列拉伸），多张表的列仍然对齐。
        ImGui::Separator();
        renderConfigItemsTable(section.id, group.items);
        ImGui::PopID();
        ImGui::PopID();
    }
}

}  // namespace settings_ui
