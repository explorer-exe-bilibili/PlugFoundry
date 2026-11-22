// settings_plugin_table —— 「插件」页签的渲染：按作用域分组的展示树 + 脚本子组 +
// "禁用被依赖插件"的确认弹窗。
//
// 展示树（设计稿 build/design/plugin-tree-ui.md §2）：
//   · 一级组 = role == "pipeline_host" 的插件（按加载顺序），组头可展开/折叠（默认展开，
//     展开状态按插件 id 记在 Impl::pipelineExpanded，刷新模型不会重置）；
//   · 组内按 pipeline 的 consumes 分能力小节（标题 = 接口 id 的 i18n 显示名，未知接口显示 id）；
//   · 每节的提供者 = 声明了该接口的其它已安装插件行（含已禁用的，位置稳定）；被多条
//     pipeline 命中的提供者在每条下都显示（方案 B），用灰字「共享」标记——因为树里存的是
//     同一个 PluginRow 对象，任意一处勾选只改这一行，所有显示位置天然同步；
//   · role == "script_host" 的脚本运行时宿主本体固定在「公共插件」一行（设计稿 §2 规则 6），
//     即使它声明提供某个能力也不进能力小节；
//   · 脚本子组（数据来自 script.host 的 plugin_children_list）：provides 命中能力小节的
//     脚本 → 该小节末尾；纯动作脚本且 scope 指向本 pipeline → 组末尾；其余 → 公共插件区
//     末尾。脚本勾选**即时生效**（发 plugin_children.set_enabled，不走「应用」事务），
//     失败行提供「重新加载」（script_host.reload）。运行时未加载时公共区子组显示
//     「运行时未加载」占位行，本体行右侧同样显示该提示；
//   · 公共插件 = 不在任何小节、也不是组头的行，平铺在最后；
//   · 没有任何 pipeline_host 行（老宿主 / 读不到 plugin_list）时回落成原来的平铺表，
//     位置与行为与改造前一致。
//
// 数据来自 settings_model.cpp 读出的注册表快照 + plugin_list 合并结果（PluginRow）与
// plugin_children_list 快照（ScriptRow）；原生插件名字与描述先按 i18n_list 的
// plugin.name / plugin.description 解析（owner = 插件 id），解析不到时分别退回 metadata
// 名与 plugin_list 的 description；脚本名字由运行时按当前语言解析好，直接显示。
// 勾选原生插件只改本地 enabledPending，真正 set_enabled 在 settings_apply.cpp；入口插件
// （settings_ui.main 自己）的复选框在这里置灰：禁用它会连设置页一起卸载。
//
// 禁用确认：勾掉一个 plugin_list 里 dependents 非空的插件时，宿主应用启停会级联
// 禁用它的全部子插件（它消费的能力提供者），所以不能直接生效。这里先把该行保持
// 未勾选、弹出模态确认框（列出子插件显示名），用户选「一并禁用」才保持未勾选、
// 选「回退」则恢复勾选且不发任何请求。真正的级联顺序由宿主负责，设置页只消费
// plugin_list 的 dependents 快照（数据形状不进 ABI）。共享提供者不会被级联禁用
// （宿主的 dependents 只含独占子插件），确认框因此保持现状、不额外提示。
//
// 窄窗口文本：表格按列宽裁剪单元格内容（ImGui 的 cell clip rect），整词/中文会被
// 硬切成半个字（真机 760x620@150% 下「状态」列的脚本计数与「插件」列的名称(id)
// 都撞到过）。所以名称(id)、状态、脚本计数、阶段数、描述与失败原因统一走本文件
// 匿名命名空间的 renderClippedText / renderWrappedTextCapped：放不下时省略号截断、
// 悬停显示全文；行内标记（入口/共享/待应用/错误）由名称截断前预留宽度，不会被
// 名称挤出列边界。宽窗口下列宽足够，不触发截断，观感与改造前一致。

#include <algorithm>
#include <cstddef>
#include <cstring>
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

/** @brief 能力小节标题行相对组头的缩进层级。 */
constexpr int kSectionIndentLevel = 1;

/** @brief 能力小节下的提供者行相对组头的缩进层级（组头 → 小节 → 提供者）。 */
constexpr int kProviderIndentLevel = 2;

// 脚本子组三层缩进：子组标题比它所属的层级再深一级，脚本行再深一级。
//   · 能力小节里的脚本子组：与提供者行对齐（小节 → 子组标题 = 2，脚本 = 3）；
//   · pipeline 组末尾的动作脚本子组：与小节标题对齐（组 → 子组标题 = 1，脚本 = 2）；
//   · 公共插件区末尾的脚本子组：公共标题 = 0 → 子组标题 = 1，脚本 = 2。
constexpr int kSectionScriptGroupIndentLevel = kProviderIndentLevel;
constexpr int kSectionScriptIndentLevel = kProviderIndentLevel + 1;
constexpr int kActionScriptGroupIndentLevel = kSectionIndentLevel;
constexpr int kActionScriptIndentLevel = kSectionIndentLevel + 1;
constexpr int kPublicScriptGroupIndentLevel = kSectionIndentLevel;
constexpr int kPublicScriptIndentLevel = kSectionIndentLevel + 1;

/**
 * @brief 把当前表格单元格里的光标向右缩进若干级（一级 = ImGuiStyle::IndentSpacing）。
 *
 * 表格的单元格不继承 ImGui::Indent（TableBeginCell 会把光标设回列起点），所以按
 * "当前光标 + 缩进量"直接挪 X：仅在名称/标题这类需要体现层级的内容前调用，
 * 版本/状态/复选框列保持对齐，方便扫读和点击。
 *
 * @param[in] indentLevel 缩进层级；<= 0 时不动光标。
 */
void indentTableCell(int indentLevel) {
    if (indentLevel <= 0) {
        return;
    }
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                         ImGui::GetStyle().IndentSpacing * static_cast<float>(indentLevel));
}

// ---------------------------------------------------------------------------
// 窄窗口文本：省略号截断 + 悬停全文
// ---------------------------------------------------------------------------

/**
 * @brief 省略号（U+2026），截断与测量共用一份，避免两处各写一个字符串。
 *
 * 字形区间里已显式包含 U+2000-U+206F（settings_graphics.cpp 的 kExtraGlyphRanges），
 * 中文主字体也有该字形，所以不会退化成三个点或方块。
 */
constexpr char kEllipsis[] = "…";

/**
 * @brief 描述最多显示的行数。
 *
 * 宽窗口（1500x1400）下现有插件的描述最多换到 3 行，取 3 意味着宽窗口完全不触发
 * 截断、观感不变；窄窗口（760x620@150%）下一条描述本来会换 5~8 行，把整张表撑得
 * 只剩两三行可见，限行后行高可控，完整描述放进 tooltip。
 */
constexpr int kDescriptionMaxLines = 3;

/**
 * @brief 状态列的失败/拒绝原因最多显示的行数。
 *
 * 原因可能很长（插件加载失败、宿主拒绝的原文），两行足够看清是哪类问题，完整内容
 * 放在悬停 tooltip 里；宽窗口下这类原因通常也只有一两行，观感不变。
 */
constexpr int kStatusDetailMaxLines = 2;

/**
 * @brief 收集 UTF-8 文本每个字符的起始字节偏移；末尾追加文本长度。
 *
 * 截断只能落在字符边界上：按字节硬切会把中文或全角括号切成半个 UTF-8 序列，ImGui
 * 解码时得到替换字形——界面上就是"半个字/半个括号"。这里不校验 UTF-8 合法性，只按
 * 首字节（非 10xxxxxx）判断字符起点，非法字节按单字节处理，不会越界。
 *
 * @param[in] text 文本（非空指针，允许空串）。
 * @return 升序偏移表：offsets[i] = 前 i 个字符的字节数，最后一项 = strlen(text)。
 */
std::vector<std::size_t> utf8CharacterOffsets(const char* text) {
    const std::size_t length = std::strlen(text);
    std::vector<std::size_t> offsets;
    offsets.reserve(length + 1);
    for (std::size_t index = 0; index < length; ++index) {
        if ((static_cast<unsigned char>(text[index]) & 0xC0) != 0x80) {
            offsets.push_back(index);
        }
    }
    offsets.push_back(length);
    return offsets;
}

/**
 * @brief 在给定像素宽度内能放下的最长 UTF-8 前缀的字节数。
 *
 * 宽度随字符数单调递增，所以按**字符数**二分（每测一次都用 CalcTextSize 的 text_end
 * 参数只量前缀）；比按字节二分再退回字符边界更直接，也不会量到半个字符。
 *
 * @param[in] text     文本（非空指针）。
 * @param[in] maxWidth 允许的最大显示宽度（像素）；<= 0 时返回 0。
 * @return 前缀字节数（一定落在字符边界上）。
 */
std::size_t utf8PrefixFittingWidth(const char* text, float maxWidth) {
    if (maxWidth <= 0.0f) {
        return 0;
    }
    const std::vector<std::size_t> offsets = utf8CharacterOffsets(text);
    std::size_t low = 0;
    std::size_t high = offsets.size() - 1;
    while (low < high) {
        const std::size_t mid = (low + high + 1) / 2;
        if (ImGui::CalcTextSize(text, text + offsets[mid]).x <= maxWidth) {
            low = mid;
        } else {
            high = mid - 1;
        }
    }
    return offsets[low];
}

/**
 * @brief 把文本截断到指定宽度并追加省略号。
 *
 * 先减掉省略号自身宽度再找最长前缀；前缀末尾的空格顺手去掉，避免出现"文字 …"的
 * 双间隙（西文名称被截断时常见）。
 *
 * @param[in] text     文本（非空指针）。
 * @param[in] maxWidth 允许的最大显示宽度（像素，含省略号）。
 * @return 截断后的 UTF-8 文本；maxWidth 连省略号都放不下时为空串。
 */
std::string ellipsizeToWidth(const char* text, float maxWidth) {
    const float ellipsisWidth = ImGui::CalcTextSize(kEllipsis).x;
    if (maxWidth < ellipsisWidth) {
        return std::string();
    }
    std::string clipped(text, utf8PrefixFittingWidth(text, maxWidth - ellipsisWidth));
    while (!clipped.empty() && clipped.back() == ' ') {
        clipped.pop_back();
    }
    clipped += kEllipsis;
    return clipped;
}

/**
 * @brief 单行文本：放得下就原样画，放不下就省略号截断，悬停显示全文。
 *
 * 表格单元格默认按列宽硬裁（ImGui 的 cell clip rect），中文/括号会被切成半个字形；
 * 行内名称(id)、状态、脚本计数、版本这类"不能丢信息"的文本统一走这里。只在真的
 * 截断时才显示 tooltip，短文本悬停不会弹出多余提示。
 *
 * @param[in] text     文本；nullptr/空串不画。
 * @param[in] maxWidth 允许的显示宽度（像素）。调用方传 GetContentRegionAvail().x 即
 *                     当前单元格剩余宽度（已扣掉单元格右 padding 与缩进）。
 * @param[in] tooltip  截断时悬停显示的全文；nullptr 时用 text 本身。
 */
void renderClippedText(const char* text, float maxWidth, const char* tooltip) {
    if (text == nullptr || text[0] == '\0') {
        return;
    }
    if (maxWidth > 0.0f && ImGui::CalcTextSize(text).x <= maxWidth) {
        ImGui::TextUnformatted(text);
        return;
    }
    const std::string clipped = ellipsizeToWidth(text, maxWidth);
    if (clipped.empty()) {
        return;  // 列窄到连省略号都放不下：宁可不画，也不让半个字撞到列边界
    }
    ImGui::TextUnformatted(clipped.c_str());
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", (tooltip != nullptr && tooltip[0] != '\0') ? tooltip : text);
    }
}

/**
 * @brief 多行文本：最多画 maxLines 行，超出行数时截断 + 省略号 + 悬停全文。
 *
 * 描述与失败原因都用 TextWrapped；窄窗口下列宽只够十几个字，一条长描述能换 7~8 行，
 * 表格被撑成"一屏两行"。这里保留 TextWrapped 的排版行为，只限制最多显示的行数：
 * 用 CalcTextSize 的 wrap_width 量出行高，再按字符数二分找"前缀 + …"仍不超过
 * maxLines 行的最长前缀。宽窗口下现有描述本来就不超过 kDescriptionMaxLines 行，
 * 所以不会触发截断、观感不变。
 *
 * @param[in] text     文本；nullptr/空串不画。
 * @param[in] maxLines 最多显示的行数；<= 0 时不画。
 */
void renderWrappedTextCapped(const char* text, int maxLines) {
    if (text == nullptr || text[0] == '\0' || maxLines <= 0) {
        return;
    }
    // TextWrapped 的折行宽度就是单元格剩余宽度（PushTextWrapPos(0.0f) 取 WorkRect），
    // 用同一个宽度量行高，限制出来的行数才和实际排版一致。
    const float wrapWidth = ImGui::GetContentRegionAvail().x;
    const float lineHeight = ImGui::GetTextLineHeight();
    if (wrapWidth <= 0.0f || lineHeight <= 0.0f) {
        return;
    }
    const float maxHeight = lineHeight * static_cast<float>(maxLines) + 0.5f;
    if (ImGui::CalcTextSize(text, nullptr, false, wrapWidth).y <= maxHeight) {
        ImGui::TextWrapped("%s", text);
        return;
    }
    const std::vector<std::size_t> offsets = utf8CharacterOffsets(text);
    std::string candidate;
    std::size_t low = 0;
    std::size_t high = offsets.size() - 1;
    while (low < high) {
        const std::size_t mid = (low + high + 1) / 2;
        candidate.assign(text, offsets[mid]);
        candidate += kEllipsis;
        if (ImGui::CalcTextSize(candidate.c_str(), nullptr, false, wrapWidth).y <= maxHeight) {
            low = mid;
        } else {
            high = mid - 1;
        }
    }
    candidate.assign(text, offsets[low]);
    candidate += kEllipsis;
    ImGui::TextWrapped("%s", candidate.c_str());
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", text);
    }
}

/**
 * @brief 计算同一行后续标记占用的宽度（SameLine 间距 + 文本宽度）。
 *
 * 名称(id) 截断前先减掉这些宽度：否则名称占满整列后，SameLine 标记（入口/共享/
 * 待应用/错误）会被推到列边界外硬裁掉——这类状态提示不能丢。
 *
 * @param[in] text 标记文本；nullptr/空串返回 0。
 * @return 需要预留的宽度（像素）。
 */
float inlineMarkerWidth(const char* text) {
    if (text == nullptr || text[0] == '\0') {
        return 0.0f;
    }
    return ImGui::GetStyle().ItemSpacing.x + ImGui::CalcTextSize(text).x;
}

/**
 * @brief 画同一行后续的标记（（入口）/（共享）/（待应用）/（错误））：SameLine + 文字色 + 截断。
 *
 * 名称列按"名称 + 标记"的总宽预留（见 inlineMarkerWidth），正常不会截到标记；这里再按
 * 剩余宽度兜一次底，异常窄的窗口里标记也只显示省略号，不会半个字撞到列边界。
 *
 * @param[in] text    标记文本；nullptr/空串不画。
 * @param[in] color   文字色（灰字用 TextDisabled，警告/错误用 tone 色）。
 * @param[in] tooltip 悬停提示（如「共享」的说明，沿用改造前的行为）；nullptr 时若标记
 *                    被截断则显示标记全文。
 */
void renderInlineMarker(const char* text, const ImVec4& color, const char* tooltip) {
    if (text == nullptr || text[0] == '\0') {
        return;
    }
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Text, color);
    renderClippedText(text, ImGui::GetContentRegionAvail().x, text);
    ImGui::PopStyleColor();
    if (tooltip != nullptr && ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", tooltip);
    }
}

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
    // 再套一层折叠标题会让内容默认折起来，用户要点两次才能看到。
    // 原生插件与脚本的生效方式不同：原生插件走「应用」事务，脚本子项即时生效。
    ImGui::TextUnformatted(tr("settings_ui.plugin_table_title",
                              "插件管理（原生插件勾选后要点「应用」；脚本子项即时生效）"));
    // 同一行可能在树里出现多次（共享提供者 / 组头也被当作提供者），每帧从 0 重新编号，
    // 渲染时叠加到行 id 里，保证 ImGui 控件 id 唯一（否则点一处会串到另一处）。
    pluginRowSerial = 0;
    const ImGuiTableFlags tableFlags =
        ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg;
    if (ImGui::BeginTable("##plugins", 4, tableFlags)) {
        // 固定列宽要同时放得下中文"启用"和英文"Enabled"（约 68px + padding）。
        ImGui::TableSetupColumn(tr("settings_ui.column_enabled", "启用"),
                                ImGuiTableColumnFlags_WidthFixed, 78.0f);
        // 名称(id) 是行的身份，给多一点拉伸权重；状态列内容通常很短（只有 Script Host
        // 本体行带「N 个脚本」后缀），权重略降。两列的绝对宽度在窄窗口下都不够，
        // 靠单元格内的省略号截断 + 悬停全文兜底（见本文件顶部的说明）。
        ImGui::TableSetupColumn(tr("settings_ui.column_plugin", "插件"),
                                ImGuiTableColumnFlags_WidthStretch, 2.3f);
        ImGui::TableSetupColumn(tr("settings_ui.column_version", "版本"),
                                ImGuiTableColumnFlags_WidthFixed, 90.0f);
        ImGui::TableSetupColumn(tr("settings_ui.column_status", "状态"),
                                ImGuiTableColumnFlags_WidthStretch, 1.9f);
        ImGui::TableHeadersRow();
        if (pluginTree.available) {
            renderPluginTreeContent();
        } else {
            renderFlatPluginContent();
        }
        ImGui::EndTable();
    }
}

void SettingsPanel::Impl::renderPluginTreeContent() {
    for (PluginPipelineGroup& group : pluginTree.pipelines) {
        renderPipelineGroup(group);
    }
    // 公共插件固定最后、平铺（用户确认：公共不细分）；脚本子组挂在公共区末尾。
    if (!pluginTree.publicPlugins.empty() || pluginTree.scriptHost != nullptr) {
        renderPublicPluginsTitle();
        for (PluginRow* row : pluginTree.publicPlugins) {
            renderPluginRow(*row, 0, false);
        }
        renderPublicScriptSubgroup();
    }
}

void SettingsPanel::Impl::renderFlatPluginContent() {
    // 兼容路径：老宿主没有 role/consumes，或当前没有任何 pipeline_host 插件时，
    // 保持改造前的平铺列表（不显示「公共插件」标题，位置/行为与旧版一致）。
    for (PluginRow& row : plugins) {
        renderPluginRow(row, 0, false);
    }
}

void SettingsPanel::Impl::renderPipelineGroup(PluginPipelineGroup& group) {
    if (group.pipeline == nullptr) {
        return;  // 防御：树由本地模型构建，正常不会有空组头
    }
    renderPipelineHeaderRow(group);
    if (!isPipelineExpanded(group.pipeline->status.id)) {
        return;
    }
    for (PluginCapabilitySection& section : group.sections) {
        // 空小节不占位置：位置只在有原生提供者或脚本时出现（设计稿 §2 规则 2/7）。
        if (section.providers.empty() && section.scripts.empty()) {
            continue;
        }
        renderPluginSectionTitle(section);
        for (PluginRow* provider : section.providers) {
            renderPluginRow(*provider, kProviderIndentLevel,
                            isSharedPlugin(provider->status.id));
        }
        // 脚本子组：提供了本小节接口的脚本（每条 pipeline 的对应小节都列，方案 B）。
        if (!section.scripts.empty()) {
            renderScriptGroupTitle(kSectionScriptGroupIndentLevel);
            for (ScriptRow* script : section.scripts) {
                renderScriptRow(*script, kSectionScriptIndentLevel,
                                isSharedScript(script->id));
            }
        }
    }
    // pipeline 组末尾的脚本子组：provides 为空、scope 指向本 pipeline 的纯动作脚本。
    if (!group.actionScripts.empty()) {
        renderScriptGroupTitle(kActionScriptGroupIndentLevel);
        for (ScriptRow* script : group.actionScripts) {
            renderScriptRow(*script, kActionScriptIndentLevel, false);
        }
    }
}

void SettingsPanel::Impl::renderPipelineHeaderRow(PluginPipelineGroup& group) {
    PluginRow& row = *group.pipeline;
    const bool expanded = isPipelineExpanded(row.status.id);
    ImGui::PushID(row.status.id.c_str());
    ImGui::PushID(pluginRowSerial++);
    ImGui::TableNextRow();

    ImGui::TableNextColumn();
    renderPluginEnabledCell(row);

    // 第 2 列：折叠箭头 + 名称(id) + 标记 + 「N 个阶段插件」。
    // 组头不重复显示描述（展开后提供者行已带描述），保持树紧凑。
    ImGui::TableNextColumn();
    if (ImGui::ArrowButton("##pipeline_expand", expanded ? ImGuiDir_Down : ImGuiDir_Right)) {
        // map 里只记用户改过的组：缺省（没有条目）就是展开，和设计稿一致。
        pipelineExpanded[row.status.id] = !expanded;
    }
    ImGui::SameLine();
    const std::string displayName = pluginDisplayName(row);
    const std::string label =
        (displayName == row.status.id)
            ? displayName
            : trFormat("settings_ui.name_with_id", "%s（%s）", displayName.c_str(),
                       row.status.id.c_str());
    const char* const pendingMarker =
        (row.enabledPending != row.enabledNow)
            ? tr("settings_ui.pending_marker", "（待应用）")
            : nullptr;
    // 先给「（待应用）」留宽度，名称放不下时省略号截断（宽窗口下不触发）。
    renderClippedText(label.c_str(),
                      std::max(ImGui::GetContentRegionAvail().x -
                                   inlineMarkerWidth(pendingMarker),
                               0.0f),
                      label.c_str());
    renderInlineMarker(pendingMarker, kToneWarning, nullptr);
    ImGui::SameLine();
    const std::string stageCount =
        trFormat("settings_ui.pipeline_stage_count", "%d 个阶段插件",
                 static_cast<int>(group.stagePluginCount));
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
    renderClippedText(stageCount.c_str(), ImGui::GetContentRegionAvail().x,
                      stageCount.c_str());
    ImGui::PopStyleColor();

    renderPluginVersionCell(row);
    renderPluginStatusCell(row);
    ImGui::PopID();
    ImGui::PopID();
}

void SettingsPanel::Impl::renderPluginSectionTitle(const PluginCapabilitySection& section) {
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(1);
    indentTableCell(kSectionIndentLevel);
    const std::string title = interfaceDisplayName(section.interfaceId);
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
    renderClippedText(title.c_str(), ImGui::GetContentRegionAvail().x, title.c_str());
    ImGui::PopStyleColor();
    // 小节标题是本地化显示名，悬停给出接口 id：排查/写插件时仍要看真实接口名。
    if (ImGui::IsItemHovered()) {
        const std::string tooltip =
            trFormat("settings_ui.iface_tooltip", "接口：%s", section.interfaceId.c_str());
        ImGui::SetTooltip("%s", tooltip.c_str());
    }
}

void SettingsPanel::Impl::renderPublicPluginsTitle() {
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(1);
    // 公共插件是最后一个一级分组：标题不加箭头（没有子分组），灰字与组头区分。
    const char* const title = tr("settings_ui.public_plugins", "公共插件");
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
    renderClippedText(title, ImGui::GetContentRegionAvail().x, title);
    ImGui::PopStyleColor();
}

// ---------------------------------------------------------------------------
// 脚本子组（plugin_children_list）：标题 / 普通脚本行 / 运行时未加载占位行
// ---------------------------------------------------------------------------
void SettingsPanel::Impl::renderScriptGroupTitle(int indentLevel) {
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(1);
    indentTableCell(indentLevel);
    const char* const title = tr("settings_ui.script_group", "脚本插件（script.host）");
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
    renderClippedText(title, ImGui::GetContentRegionAvail().x, title);
    ImGui::PopStyleColor();
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "%s", tr("settings_ui.script_group_tooltip",
                     "由 script.host 从 scripts/ 目录加载的 Lua 脚本：勾选即时启停，不走「应用」"));
    }
}

void SettingsPanel::Impl::renderPublicScriptSubgroup() {
    if (pluginTree.scriptHost == nullptr) {
        return;  // 没有脚本运行时（未安装 script.host）：不显示脚本子组
    }
    const bool loaded = pluginTree.scriptRuntimeLoaded;
    if (loaded && pluginTree.publicScripts.empty()) {
        return;  // 运行时正常且没有公共脚本：不占位置（脚本数显示在本体行右侧）
    }
    renderScriptGroupTitle(kPublicScriptGroupIndentLevel);
    if (!loaded) {
        // 运行时被禁用/卸载：脚本列表已被宿主清掉，无法再按 pipeline/能力分组；
        // 在公共区给出占位行，指向本体行（用户可以在公共插件里重新启用它）。
        renderScriptPlaceholderRow(kPublicScriptIndentLevel,
                                   tr("settings_ui.script_runtime_unloaded", "运行时未加载"));
        return;
    }
    for (ScriptRow* script : pluginTree.publicScripts) {
        renderScriptRow(*script, kPublicScriptIndentLevel, false);
    }
}

void SettingsPanel::Impl::renderScriptRow(ScriptRow& script, int indentLevel, bool shared) {
    ImGui::PushID(script.id.c_str());
    ImGui::PushID(pluginRowSerial++);
    ImGui::TableNextRow();

    ImGui::TableNextColumn();
    renderScriptEnabledCell(script);

    ImGui::TableNextColumn();
    indentTableCell(indentLevel);
    // 脚本名由运行时按当前语言解析好；id 只在与名字不同时用括号补出来（排错/写脚本时要用）。
    const std::string label =
        (script.name == script.id)
            ? script.id
            : trFormat("settings_ui.name_with_id", "%s（%s）", script.name.c_str(),
                       script.id.c_str());
    const char* const sharedMarker =
        shared ? tr("settings_ui.plugin_shared", "（共享）") : nullptr;
    const bool hasErrorMarker = (script.state == kScriptStateFailed && !script.reason.empty());
    const char* const errorMarker =
        hasErrorMarker ? tr("settings_ui.script_error_marker", "（错误）") : nullptr;
    // 名称(id) 按"列宽 - 行内标记宽度"截断：标记不能因名称占满列而被挤到列边界外。
    const float nameWidth =
        std::max(ImGui::GetContentRegionAvail().x - inlineMarkerWidth(sharedMarker) -
                     inlineMarkerWidth(errorMarker),
                 0.0f);
    renderClippedText(label.c_str(), nameWidth, label.c_str());
    const ImVec4 disabledText = ImGui::GetStyle().Colors[ImGuiCol_TextDisabled];
    if (sharedMarker != nullptr) {
        // 与原生共享提供者同一套语义：脚本同时出现在多条 pipeline 的小节里，
        // 勾选是同一个脚本的状态（即时生效，没有按 pipeline 拆的开关）。
        renderInlineMarker(
            sharedMarker, disabledText,
            tr("settings_ui.script_shared_tooltip",
               "出现在多条流水线里：勾选状态在所有显示位置同步"));
    }
    if (errorMarker != nullptr) {
        // 加载失败的行在名称后给一个可悬停的错误标记：状态列的 reason tooltip 只在
        // 悬停状态文字时出现，用户扫行时也能看到"这行有原因可看"。
        const std::string reasonTooltip =
            trFormat("settings_ui.script_reason", "原因：%s", script.reason.c_str());
        renderInlineMarker(errorMarker, kToneError, reasonTooltip.c_str());
    }
    if (!script.description.empty()) {
        // 与插件行一致：描述灰字换行，行高由 ImGui 按描述行数自动撑开；
        // 窄窗口下最多显示 kDescriptionMaxLines 行，完整描述放进 tooltip。
        indentTableCell(indentLevel);
        ImGui::PushStyleColor(ImGuiCol_Text, disabledText);
        renderWrappedTextCapped(script.description.c_str(), kDescriptionMaxLines);
        ImGui::PopStyleColor();
    }

    ImGui::TableNextColumn();
    const char* const version = script.version.empty() ? "-" : script.version.c_str();
    renderClippedText(version, ImGui::GetContentRegionAvail().x, version);

    renderScriptStatusCell(script);
    ImGui::PopID();
    ImGui::PopID();
}

void SettingsPanel::Impl::renderScriptEnabledCell(ScriptRow& script) {
    // 脚本启停即时生效：勾选立刻发 plugin_children.set_enabled，不进「应用」事务。
    // 等待运行时确认期间所有脚本控件置灰（避免一帧里连点多个脚本互相覆盖等待状态）。
    const bool waiting = isScriptWaitActive();
    bool checked = script.enabled;
    if (waiting) {
        ImGui::BeginDisabled();
    }
    if (ImGui::Checkbox("##script_enabled", &checked)) {
        setScriptEnabled(script, checked);
    }
    if (waiting) {
        ImGui::EndDisabled();
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        if (waiting) {
            ImGui::SetTooltip("%s", tr("settings_ui.script_processing", "处理中…"));
        } else {
            ImGui::SetTooltip("%s", tr("settings_ui.script_instant_tooltip",
                                       "即时生效：勾选/取消会立刻启停该脚本，不需要点「应用」"));
        }
    }
}

void SettingsPanel::Impl::renderScriptStatusCell(ScriptRow& script) {
    ImGui::TableNextColumn();
    // 本次操作的目标行显示「处理中…」而不是旧状态：等列表刷新回来再显示真实状态。
    if (!scriptToggleId.empty() && scriptToggleId == script.id) {
        const char* const processing = tr("settings_ui.script_processing", "处理中…");
        ImGui::PushStyleColor(ImGuiCol_Text, kToneWarning);
        renderClippedText(processing, ImGui::GetContentRegionAvail().x, processing);
        ImGui::PopStyleColor();
        return;
    }
    ImVec4 stateColor = kToneNormal;
    const char* stateText = tr("settings_ui.state_unknown", "未知状态");
    if (script.state == kScriptStateEnabled) {
        stateText = tr("settings_ui.script_state_enabled", "已运行");
        stateColor = kToneSuccess;
    } else if (script.state == kScriptStateDisabled) {
        stateText = tr("settings_ui.script_state_disabled", "已禁用");
        stateColor = kToneWarning;
    } else if (script.state == kScriptStateLoading) {
        stateText = tr("settings_ui.script_state_loading", "加载中");
    } else if (script.state == kScriptStateFailed) {
        stateText = tr("settings_ui.script_state_failed", "加载失败");
        stateColor = kToneError;
    }
    // 失败行后面的「重新加载」按钮必须留在列内：先给按钮（间距 + 文字 + FramePadding）
    // 预留宽度，状态文字再按剩余宽度截断——否则按钮会被状态文字顶到列边界外硬裁掉。
    const char* const reloadLabel = tr("settings_ui.script_reload", "重新加载");
    float trailingWidth = 0.0f;
    if (script.state == kScriptStateFailed) {
        trailingWidth = inlineMarkerWidth(reloadLabel) + ImGui::GetStyle().FramePadding.x * 2.0f;
    }
    ImGui::PushStyleColor(ImGuiCol_Text, stateColor);
    renderClippedText(stateText, std::max(ImGui::GetContentRegionAvail().x - trailingWidth, 0.0f),
                      stateText);
    ImGui::PopStyleColor();
    if (!script.reason.empty() && ImGui::IsItemHovered()) {
        // 失败原因可能很长（Lua 编译错误整段）：只放在 tooltip 里，不撑爆表格行。
        const std::string reasonTooltip =
            trFormat("settings_ui.script_reason", "原因：%s", script.reason.c_str());
        ImGui::SetTooltip("%s", reasonTooltip.c_str());
    }
    if (script.state == kScriptStateFailed) {
        // 语法错误/文件缺失只能改脚本后重载：按钮发 script_host.reload（空负载 = 全部）。
        ImGui::SameLine();
        const bool waiting = isScriptWaitActive();
        if (waiting) {
            ImGui::BeginDisabled();
        }
        if (ImGui::Button(reloadLabel)) {
            requestScriptReload();
        }
        if (waiting) {
            ImGui::EndDisabled();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("%s", tr("settings_ui.script_reload_tooltip",
                                       "重新加载全部脚本（script_host.reload）"));
        }
    }
}

void SettingsPanel::Impl::renderScriptPlaceholderRow(int indentLevel, const char* text) {
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(1);
    indentTableCell(indentLevel);
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyle().Colors[ImGuiCol_TextDisabled]);
    renderClippedText(text, ImGui::GetContentRegionAvail().x, text);
    ImGui::PopStyleColor();
}

void SettingsPanel::Impl::renderScriptHostSummary(const PluginRow& row) const {
    ImGui::SameLine();
    const ImVec4 disabledText = ImGui::GetStyle().Colors[ImGuiCol_TextDisabled];
    ImGui::PushStyleColor(ImGuiCol_Text, disabledText);
    // 能不能用脚本子组由本体行自己的状态决定（与树是否可用无关）：平铺回落模式下也给
    // 出准确提示。enabledNow 是宿主当前状态，status.state 是注册表快照里的加载结果。
    const bool runtimeLoaded =
        row.enabledNow && row.status.state == SHOT_PLUGIN_STATE_LOADED;
    if (!runtimeLoaded) {
        const char* const unloaded = tr("settings_ui.script_runtime_unloaded", "运行时未加载");
        renderClippedText(unloaded, ImGui::GetContentRegionAvail().x, unloaded);
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(
                "%s", tr("settings_ui.script_runtime_unloaded_tooltip",
                         "script.host 未加载：脚本子项不可用；在公共插件里重新启用它即可恢复"));
        }
        return;
    }
    int failed = 0;
    for (const ScriptRow& script : scripts) {
        if (script.state == kScriptStateFailed) {
            ++failed;
        }
    }
    const std::string summary =
        (failed > 0)
            ? trFormat("settings_ui.script_host_count_failed",
                       "%d 个脚本（%d 个加载失败）", static_cast<int>(scripts.size()), failed)
            : trFormat("settings_ui.script_host_count", "%d 个脚本",
                       static_cast<int>(scripts.size()));
    // 状态列通常只剩一两百像素：「3 个脚本（1 个加载失败）」会被列边界硬裁成
    // 「3 个脚本（1 个加载失」——截断后省略号收尾，悬停 tooltip 显示完整计数。
    renderClippedText(summary.c_str(), ImGui::GetContentRegionAvail().x, summary.c_str());
    ImGui::PopStyleColor();
}

void SettingsPanel::Impl::renderPluginRow(PluginRow& row, int indentLevel, bool shared) {
    ImGui::PushID(row.status.id.c_str());
    ImGui::PushID(pluginRowSerial++);
    ImGui::TableNextRow();

    ImGui::TableNextColumn();
    renderPluginEnabledCell(row);

    ImGui::TableNextColumn();
    indentTableCell(indentLevel);
    // 名字的解析顺序：plugin.name 译文 → metadata name（注册表快照）→ id。
    // 解析逻辑抽成 pluginDisplayName：禁用确认弹窗里的插件名/依赖者名也要同一套。
    const std::string displayName = pluginDisplayName(row);
    const std::string label =
        (displayName == row.status.id)
            ? displayName
            : trFormat("settings_ui.name_with_id", "%s（%s）", displayName.c_str(),
                       row.status.id.c_str());
    const bool isEntry = (row.status.id == kSettingsUi.id);
    const char* const entryMarker =
        isEntry ? tr("settings_ui.entry_marker", "（入口）") : nullptr;
    const char* const sharedMarker =
        shared ? tr("settings_ui.plugin_shared", "（共享）") : nullptr;
    const char* const pendingMarker =
        (row.enabledPending != row.enabledNow)
            ? tr("settings_ui.pending_marker", "（待应用）")
            : nullptr;
    // 名称(id) 按"列宽 - 行内标记宽度"截断：标记不能因名称占满列而被挤到列边界外。
    const float nameWidth =
        std::max(ImGui::GetContentRegionAvail().x - inlineMarkerWidth(entryMarker) -
                     inlineMarkerWidth(sharedMarker) -
                     inlineMarkerWidth(pendingMarker),
                 0.0f);
    renderClippedText(label.c_str(), nameWidth, label.c_str());
    const ImVec4 disabledText = ImGui::GetStyle().Colors[ImGuiCol_TextDisabled];
    // 入口标记没有额外说明（禁用提示在复选框的 tooltip 里），被截断时显示标记全文。
    renderInlineMarker(entryMarker, disabledText, nullptr);
    // 方案 B：被多条 pipeline 命中的提供者重复显示，但状态是同一份；灰字提醒用户
    // "勾一处会影响所有位置"，避免误以为能按 pipeline 单独禁用。
    renderInlineMarker(
        sharedMarker, disabledText,
        shared ? tr("settings_ui.plugin_shared_tooltip",
                    "被多条流水线共用：勾选状态在所有显示位置同步")
               : nullptr);
    renderInlineMarker(pendingMarker, kToneWarning, nullptr);

    // 描述：plugin.description 译文 → plugin_list.description（metadata 原文）→ 不显示。
    // TextWrapped 按插件列宽自动换行；窄窗口下列宽只够十几个字，描述会换 5~8 行把
    // 表格撑爆，所以最多显示 kDescriptionMaxLines 行、超出部分省略号收尾并放进 tooltip。
    const char* const kPluginDescriptionKey = "plugin.description";
    const char* const localizedDescription =
        resolve(row.status.id.c_str(), kPluginDescriptionKey);
    const bool hasLocalizedDescription =
        (localizedDescription != nullptr) &&
        (std::string_view(localizedDescription) != kPluginDescriptionKey);
    const std::string description =
        hasLocalizedDescription ? std::string(localizedDescription) : row.description;
    if (!description.empty()) {
        // 换行后光标回到单元格起点，缩进的提供者行要重新缩进，描述才和名称对齐。
        indentTableCell(indentLevel);
        // 描述是辅助信息：用禁用文字色压一级，避免和插件名抢注意力。
        ImGui::PushStyleColor(ImGuiCol_Text, disabledText);
        renderWrappedTextCapped(description.c_str(), kDescriptionMaxLines);
        ImGui::PopStyleColor();
    }

    renderPluginVersionCell(row);
    renderPluginStatusCell(row);
    ImGui::PopID();
    ImGui::PopID();
}

void SettingsPanel::Impl::renderPluginEnabledCell(PluginRow& row) {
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
}

void SettingsPanel::Impl::renderPluginVersionCell(PluginRow& row) {
    ImGui::TableNextColumn();
    const char* const version = row.status.version.empty() ? "-" : row.status.version.c_str();
    renderClippedText(version, ImGui::GetContentRegionAvail().x, version);
}

void SettingsPanel::Impl::renderPluginStatusCell(PluginRow& row) {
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
    ImGui::PushStyleColor(ImGuiCol_Text, stateColor);
    renderClippedText(stateText, ImGui::GetContentRegionAvail().x, stateText);
    ImGui::PopStyleColor();
    // 脚本运行时本体行右侧补一句脚本规模：「N 个脚本」/「运行时未加载」——脚本子组可能
    // 分散在好几条 pipeline 下，本体行是唯一能一眼看到总数的地方（设计稿 §2 规则 6）。
    if (row.role == kScriptHostRole) {
        renderScriptHostSummary(row);
    }
    // 拒绝/失败原因：plugins.changed 带回的优先，其次用注册表快照里的原因。
    // 原因可能很长（DLL 加载失败/宿主拒绝的原文），最多显示 kStatusDetailMaxLines 行，
    // 超出部分省略号收尾、悬停显示完整原因——不让一条失败原因把整张表撑高。
    const std::string& detail = row.message.empty() ? row.status.reason : row.message;
    if (!detail.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, kToneError);
        renderWrappedTextCapped(detail.c_str(), kStatusDetailMaxLines);
        ImGui::PopStyleColor();
    }
}

std::string SettingsPanel::Impl::interfaceDisplayName(const std::string& interfaceId) const {
    if (interfaceId.empty()) {
        return std::string();
    }
    // key 用完整接口 id（settings_ui.iface.shot.image_processor；i18n key 里允许点号）。
    // tr 查不到时回退成接口 id 原文：未知接口直接显示 id（设计稿 §2 规则 2）。
    const std::string key = "settings_ui.iface." + interfaceId;
    return std::string(tr(key.c_str(), interfaceId.c_str()));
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
