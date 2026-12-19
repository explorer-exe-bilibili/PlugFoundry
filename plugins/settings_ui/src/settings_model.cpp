// settings_model —— 设置页的数据模型：从宿主列表服务的 config_list JSON 与插件注册表
// 重建本地编辑缓冲，并用 plugin_list 的 metadata 投影构建「插件」页签的分组树；
// 同时读 script.host 的 plugin_children_list 构建「脚本插件」子组，并提供跨 .cpp 共用的
// 纯值工具（解析/格式化/颜色 hex/默认值）。
//
// 这里不碰 ImGui、不碰窗口/平台 API：模型只有字符串与脏标记，渲染在 settings_form.cpp，
// 提交在 settings_apply.cpp。
//
// config_list 的条目 schema（document/LISTS.md，宿主生成）：
//   {"owner","owner_name","id","label","kind","value","default",
//    "options","min","max","step","tooltip"}
// 宿主按 owner 分组、按它自己的顺序返回；本文件再把它们收成 ProviderSection 模型。
//
// plugin_children_list 的条目 schema（plugins/script_host/README.md，owner = script.host）：
//   {"id","name","version","state","enabled","order","description?","reason?",
//    "provides?","scope?"}
// 它是脚本运行时贡献的只读列表：脚本不是已安装插件，独立存成 ScriptRow（见 Impl::scripts）。

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "settings_panel_impl.h"
#include "shot_plugin_helpers.h"

namespace settings_ui {
namespace {

// 十六进制数字 -> 0..15；不是十六进制返回 -1。只服务 parseColorValue，所以留在
// 本 TU 的匿名命名空间，不占类的接口。

int hexDigit(char c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

// 下面三个 json* 小工具只服务 parseConfigListJson（把 config_list 条目读成本地副本），
// 与任何类的状态无关，所以放匿名命名空间（STYLE.md §6.7）。

/**
 * @brief 读一个"字符串语义"的 JSON 字段。
 *
 * schema 规定的 value/default/options/tooltip 都是字符串；但宿主序列化版本不同、
 * 或者手写测试数据时会出现数字/布尔，这里统一宽容地转成字符串，不让整个列表失败。
 */
std::string jsonText(const nlohmann::json& object, const char* field) {
    const auto it = object.find(field);
    if (it == object.end() || it->is_null()) {
        return {};
    }
    if (it->is_string()) {
        return it->get<std::string>();
    }
    if (it->is_boolean()) {
        return it->get<bool>() ? "1" : "0";
    }
    if (it->is_number()) {
        return it->dump();  // 交给 nlohmann 输出最短的十进制文本
    }
    return {};
}

/** @brief 读一个数值 JSON 字段；缺失或类型不是数字时返回 fallback。 */
double jsonNumber(const nlohmann::json& object, const char* field, double fallback) {
    const auto it = object.find(field);
    if (it == object.end() || !it->is_number()) {
        return fallback;
    }
    return it->get<double>();
}

/** @brief 读 kind 字段（SHOT_CONFIG_KIND_*）；兼容数字与数字字符串，非法时返回 0。 */
std::uint32_t jsonKind(const nlohmann::json& object) {
    const auto it = object.find("kind");
    if (it == object.end()) {
        return 0;
    }
    if (it->is_number_unsigned()) {
        return it->get<std::uint32_t>();
    }
    if (it->is_number_integer()) {
        const long long value = it->get<long long>();
        return (value > 0) ? static_cast<std::uint32_t>(value) : 0;
    }
    if (it->is_string()) {
        const std::string text = it->get<std::string>();
        char* end = nullptr;
        const long value = std::strtol(text.c_str(), &end, 10);
        if (end != nullptr && end != text.c_str() && *end == '\0' && value > 0) {
            return static_cast<std::uint32_t>(value);
        }
    }
    return 0;
}

/**
 * @brief 宽容地读一个布尔字段（plugin_children_list 的 enabled）。
 *
 * 协议规定是 JSON 布尔，但跨版本边界时数字/字符串也认（与 settings_apply.cpp 的
 * jsonBool 同一套宽容规则）：读错一个开关最多显示成另一种勾选状态，不该让整条脚本
 * 从子组里消失。缺失 / null / 类型不认识时返回 fallback。
 *
 * @param[in] object   一个 plugin_children_list 条目。
 * @param[in] field    字段名。
 * @param[in] fallback 字段缺失或不可解析时的回退值。
 * @return 解析出的布尔值。
 */
bool jsonBoolField(const nlohmann::json& object, const char* field, bool fallback) {
    const auto it = object.find(field);
    if (it == object.end() || it->is_null()) {
        return fallback;
    }
    if (it->is_boolean()) {
        return it->get<bool>();
    }
    if (it->is_number_integer()) {
        return it->get<long long>() != 0;
    }
    if (it->is_string()) {
        const std::string text = it->get<std::string>();
        return text == "1" || text == "true" || text == "TRUE";
    }
    return fallback;
}

/**
 * @brief 读一个字符串数组字段（plugin_list 的 dependents 等）。
 *
 * 老宿主没有这个字段、或者字段类型不对时安静返回空数组：依赖确认是增强体验，
 * 不能因为列表缺一列就让整个插件表解析失败。空串元素直接丢掉（插件 id 不可能为空）。
 *
 * @param[in] object 一个 plugin_list 条目。
 * @param[in] field  字段名。
 * @return 数组里的非空字符串；缺失 / 不是数组 / 元素不是字符串时返回空数组。
 */
std::vector<std::string> jsonStringArray(const nlohmann::json& object, const char* field) {
    std::vector<std::string> result;
    const auto it = object.find(field);
    if (it == object.end() || !it->is_array()) {
        return result;
    }
    for (const nlohmann::json& element : *it) {
        if (!element.is_string()) {
            continue;
        }
        std::string value = element.get<std::string>();
        if (!value.empty()) {
            result.push_back(std::move(value));
        }
    }
    return result;
}

/**
 * @brief 把 plugin_list 快照里注册表没有的字段合并进插件行（按插件 id 对齐）。
 *
 * 为什么只合并这些字段：状态/启停的权威仍是 shot.host.plugin_registry（含拒绝原因
 * 文本），plugin_list 只补 metadata 里才有、注册表结构体没有的字段——description
 * （表格里显示）、dependents（禁用被依赖插件前的确认弹窗要列依赖者）以及
 * role / interfaces / consumes（插件页分组树用它算展示位置，设计稿 §2）。列表缺失、
 * 老宿主没有这个 list id、JSON 坏掉时都安静降级：表格继续用注册表快照渲染
 * （id/name/version/state），只是少一行描述、没有分组树、禁用时不弹确认（老宿主
 * 本来也没有级联语义），不影响启停。
 *
 * @param[in]     host 宿主服务表（只用于坏 JSON 的 WARN 日志，可为 nullptr）。
 * @param[in]     text plugin_list 的 JSON 数组文本。
 * @param[in,out] rows 已经由注册表建好的行；命中 id 时写入 description / dependents /
 *                     role / interfaces / consumes。
 */
void mergePluginListFields(const ShotHostServices* host, std::string_view text,
                           std::vector<PluginRow>& rows) {
    if (text.empty() || rows.empty()) {
        return;
    }
    const nlohmann::json document =
        nlohmann::json::parse(text.begin(), text.end(), nullptr, /*allow_exceptions=*/false);
    if (document.is_discarded() || !document.is_array()) {
        shot::Logger(host).warn(
            "settings_ui：plugin_list 不是合法 JSON 数组，插件描述、依赖与分组信息暂不可用"
            "（表格按注册表快照降级）");
        return;
    }
    for (const nlohmann::json& entry : document) {
        if (!entry.is_object()) {
            continue;
        }
        const std::string id = jsonText(entry, "id");
        if (id.empty()) {
            continue;
        }
        const std::string description = jsonText(entry, "description");
        std::vector<std::string> dependents = jsonStringArray(entry, "dependents");
        std::string role = jsonText(entry, "role");
        std::vector<std::string> interfaces = jsonStringArray(entry, "interfaces");
        std::vector<std::string> consumes = jsonStringArray(entry, "consumes");
        for (PluginRow& row : rows) {
            if (row.status.id == id) {
                row.description = description;
                row.dependents = std::move(dependents);
                row.role = std::move(role);
                row.interfaces = std::move(interfaces);
                row.consumes = std::move(consumes);
                break;
            }
        }
    }
}

/**
 * @brief 字符串列表里是否已有某个值。
 *
 * 插件/接口数量很小（十几个），线性查找比引入额外容器更直观；只服务本 TU 的树构建，
 * 所以放匿名命名空间。
 */
bool hasString(const std::vector<std::string>& values, const std::string& value) {
    return std::find(values.begin(), values.end(), value) != values.end();
}

/** @brief 插件行是否声明实现了某个接口（按 plugin_list 的 interfaces 投影判定）。 */
bool providesInterface(const PluginRow& row, const std::string& interfaceId) {
    return hasString(row.interfaces, interfaceId);
}

// 分组树只认两个 metadata role 字面量（document/LISTS.md §5.6 / PIPELINE.md）：
//   · pipeline_host = 一级组（组头 + 能力小节）；
//   · script_host   = 脚本运行时宿主本体，固定在「公共插件」一行，不作为能力小节的提供者。
// 字面量在 settings_panel_impl.h（渲染层也要按 role 判断本体行），这里只留一句说明，
// 避免两处各写一份字符串。

}  // namespace

bool SettingsPanel::Impl::parseBoolValue(std::string_view text) {
    // 契约规定 BOOL 存 "1"/"0"；true/false 也认，宿主/插件手写配置时更宽容。
    return text == "1" || text == "true" || text == "TRUE" || text == "yes";
}

int SettingsPanel::Impl::parseIntValue(std::string_view text, int fallback) {
    const std::string buffer(text);
    if (buffer.empty()) {
        return fallback;
    }
    char* end = nullptr;
    const long value = std::strtol(buffer.c_str(), &end, 10);
    if (end == nullptr || end == buffer.c_str() || *end != '\0') {
        return fallback;
    }
    return static_cast<int>(value);
}

double SettingsPanel::Impl::parseDoubleValue(std::string_view text, double fallback) {
    const std::string buffer(text);
    if (buffer.empty()) {
        return fallback;
    }
    char* end = nullptr;
    const double value = std::strtod(buffer.c_str(), &end);
    if (end == nullptr || end == buffer.c_str() || *end != '\0') {
        return fallback;
    }
    return value;
}

std::string SettingsPanel::Impl::formatIntValue(int value) {
    return std::to_string(value);
}

std::string SettingsPanel::Impl::formatDoubleValue(double value) {
    // %.6g 兼顾精度和可读性：0.1 -> "0.1"，100 -> "100"，不会写成 "100.000000"。
    char buffer[32] = {};
    const int written = std::snprintf(buffer, sizeof(buffer), "%.6g", value);
    if (written <= 0) {
        return std::string();
    }
    return std::string(buffer, static_cast<std::size_t>(written));
}

/**
 * @brief 解析颜色字符串，统一转成 0..1 的 RGBA。
 *
 * 兼容两种存盘格式：#RRGGBBAA / #RRGGBB（alpha 补 FF）与 "R,G,B,A"（0..255）。
 * 解析失败返回 false，由调用方回退成黑色——不要让一个坏值把整页渲染拖崩。
 */
bool SettingsPanel::Impl::parseColorValue(std::string_view text, float out[4]) {
    out[0] = 0.0f;
    out[1] = 0.0f;
    out[2] = 0.0f;
    out[3] = 1.0f;
    if (text.empty()) {
        return false;
    }
    if (text.front() == '#') {
        const std::string_view hex = text.substr(1);
        if (hex.size() != 6 && hex.size() != 8) {
            return false;
        }
        std::uint32_t rgba = 0;
        for (const char c : hex) {
            const int digit = hexDigit(c);
            if (digit < 0) {
                return false;
            }
            rgba = (rgba << 4) | static_cast<std::uint32_t>(digit);
        }
        if (hex.size() == 6) {
            rgba = (rgba << 8) | 0xFFu;  // "#RRGGBB" 视为不透明
        }
        out[0] = static_cast<float>((rgba >> 24) & 0xFFu) / 255.0f;
        out[1] = static_cast<float>((rgba >> 16) & 0xFFu) / 255.0f;
        out[2] = static_cast<float>((rgba >> 8) & 0xFFu) / 255.0f;
        out[3] = static_cast<float>(rgba & 0xFFu) / 255.0f;
        return true;
    }
    // "R,G,B,A"：sscanf 的空白匹配会吃掉逗号两侧的空格；少写 alpha 时按不透明处理。
    const std::string buffer(text);
    double r = 0.0;
    double g = 0.0;
    double b = 0.0;
    double a = 255.0;
    const int count = std::sscanf(buffer.c_str(), "%lf , %lf , %lf , %lf", &r, &g, &b, &a);
    if (count < 3) {
        return false;
    }
    out[0] = static_cast<float>(std::clamp(r, 0.0, 255.0) / 255.0);
    out[1] = static_cast<float>(std::clamp(g, 0.0, 255.0) / 255.0);
    out[2] = static_cast<float>(std::clamp(b, 0.0, 255.0) / 255.0);
    out[3] = static_cast<float>(std::clamp(a, 0.0, 255.0) / 255.0);
    return true;
}

/** @brief 把 0..1 的 RGBA 统一写成 "#RRGGBBAA"（SETTINGS.md / LISTS.md 规定的存盘格式）。 */
std::string SettingsPanel::Impl::formatColorHex(const float color[4]) {
    const int r = static_cast<int>(std::lround(std::clamp(color[0], 0.0f, 1.0f) * 255.0f));
    const int g = static_cast<int>(std::lround(std::clamp(color[1], 0.0f, 1.0f) * 255.0f));
    const int b = static_cast<int>(std::lround(std::clamp(color[2], 0.0f, 1.0f) * 255.0f));
    const int a = static_cast<int>(std::lround(std::clamp(color[3], 0.0f, 1.0f) * 255.0f));
    char buffer[16] = {};
    std::snprintf(buffer, sizeof(buffer), "#%02X%02X%02X%02X", r, g, b, a);
    return buffer;
}

/**
 * @brief 解析 STRING 颜色控件的值：严格 `#RRGGBB`（大小写不敏感）→ 0..1 RGB。
 *
 * 与 COLOR kind 的 parseColorValue 分开：主题色这类配置只允许 6 位、不透明，
 * 宽进会让插件侧读出 `#RRGGBBAA` / `R,G,B,A` 多种写法，最终各自的颜色解析漂移。
 * 这里不接受 `#RGB` / `#RRGGBBAA` / 不带 `#`，与宿主 set_config 的校验保持一致。
 */
bool SettingsPanel::Impl::parseRgbColorValue(std::string_view text, float out[3]) {
    out[0] = 0.0f;
    out[1] = 0.0f;
    out[2] = 0.0f;
    if (text.size() != 7 || text.front() != '#') {
        return false;
    }
    std::uint32_t rgb = 0;
    for (std::size_t index = 1; index < text.size(); ++index) {
        const int digit = hexDigit(text[index]);
        if (digit < 0) {
            return false;
        }
        rgb = (rgb << 4) | static_cast<std::uint32_t>(digit);
    }
    out[0] = static_cast<float>((rgb >> 16) & 0xFFu) / 255.0f;
    out[1] = static_cast<float>((rgb >> 8) & 0xFFu) / 255.0f;
    out[2] = static_cast<float>(rgb & 0xFFu) / 255.0f;
    return true;
}

/** @brief 把 0..1 的 RGB 写成规范化的大写 "#RRGGBB"（与宿主 set_config 的存储形态一致）。 */
std::string SettingsPanel::Impl::formatRgbHex(const float color[3]) {
    const int r = static_cast<int>(std::lround(std::clamp(color[0], 0.0f, 1.0f) * 255.0f));
    const int g = static_cast<int>(std::lround(std::clamp(color[1], 0.0f, 1.0f) * 255.0f));
    const int b = static_cast<int>(std::lround(std::clamp(color[2], 0.0f, 1.0f) * 255.0f));
    char buffer[8] = {};
    std::snprintf(buffer, sizeof(buffer), "#%02X%02X%02X", r, g, b);
    return buffer;
}

/** @brief 按 '|' 切分 ENUM 的候选列表（契约规定 options 就是这个格式）。 */
std::vector<std::string> SettingsPanel::Impl::splitOptions(std::string_view options) {
    std::vector<std::string> result;
    std::size_t start = 0;
    for (;;) {
        const std::size_t end = options.find('|', start);
        const std::size_t length =
            (end == std::string_view::npos) ? options.size() - start : end - start;
        if (length > 0) {
            result.emplace_back(options.substr(start, length));
        }
        if (end == std::string_view::npos) {
            break;
        }
        start = end + 1;
    }
    return result;
}

/**
 * @brief 声明里没写 default 时给一个类型上合理的默认值。
 *
 * BOOL 给 "0"、INT/FLOAT 给下界，避免「恢复默认」把空串写进插件。
 */
std::string SettingsPanel::Impl::defaultValueFor(const ConfigDesc& desc) {
    if (!desc.defaultValue.empty()) {
        return desc.defaultValue;
    }
    switch (desc.kind) {
        case SHOT_CONFIG_KIND_BOOL:
            return "0";
        case SHOT_CONFIG_KIND_INT:
            return formatIntValue(static_cast<int>(desc.min));
        case SHOT_CONFIG_KIND_FLOAT:
            return formatDoubleValue(desc.min);
        default:
            return std::string();
    }
}

PathPicker SettingsPanel::Impl::pathPickerFor(const ConfigDesc& desc) {
    // options 对 ENUM 是候选列表（"png|jpeg"），对 PATH 借用来声明对话框类型：
    // ABI 里没有独立的"文件/目录"字段，而为它加一个可选字段不值得（数据形状不进 ABI）。
    // 这里只做大小写无关的关键词匹配，认不出就当没声明，交给调用方按当前值推断。
    std::string hint;
    hint.reserve(desc.options.size());
    for (const char c : desc.options) {
        hint.push_back(static_cast<char>((c >= 'A' && c <= 'Z') ? (c - 'A' + 'a') : c));
    }
    if (hint == "directory" || hint == "dir" || hint == "folder") {
        return PathPicker::Directory;
    }
    if (hint == "file") {
        return PathPicker::File;
    }
    return PathPicker::Auto;
}

/**
 * @brief 把颜色控件当前值同步进十六进制编辑缓冲；其它 kind 是空操作。
 *
 * 两类颜色控件共用 ConfigItem::colorHex：COLOR kind 统一成 `#RRGGBBAA`；
 * STRING + options 颜色控件统一成大写 `#RRGGBB`。值非法时原样放进缓冲，让用户
 * 看到旧配置里到底是什么（而不是被悄悄清成默认色），继续编辑即可改好。
 *
 * @param[in,out] item 配置项；只改 colorHex 的展示形态，不改语义。
 */
void SettingsPanel::Impl::syncColorHex(ConfigItem& item) {
    if (item.desc.kind == SHOT_CONFIG_KIND_COLOR) {
        float color[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        item.colorHex = parseColorValue(item.value, color) ? formatColorHex(color) : "#00000000";
        return;
    }
    if (!isColorStringDesc(item.desc)) {
        return;
    }
    float color[3] = {0.0f, 0.0f, 0.0f};
    item.colorHex = parseRgbColorValue(item.value, color) ? formatRgbHex(color) : item.value;
}

bool SettingsPanel::Impl::parseConfigListJson(std::string_view text,
                                              std::vector<ProviderSection>& out) {
    out.clear();
    if (text.empty()) {
        return false;
    }
    const nlohmann::json document =
        nlohmann::json::parse(text.begin(), text.end(), nullptr, /*allow_exceptions=*/false);
    if (document.is_discarded() || !document.is_array()) {
        return false;
    }
    for (const nlohmann::json& entry : document) {
        if (!entry.is_object()) {
            continue;
        }
        const std::string owner = jsonText(entry, "owner");
        const std::string id = jsonText(entry, "id");
        // owner/id 是事件与存盘键的两段身份，缺一个就没法提交；跳过这一项，别让整页失败。
        if (owner.empty() || id.empty()) {
            continue;
        }
        std::size_t sectionIndex = out.size();
        for (std::size_t index = 0; index < out.size(); ++index) {
            if (out[index].id == owner) {
                sectionIndex = index;
                break;
            }
        }
        if (sectionIndex == out.size()) {
            ProviderSection section;
            section.id = owner;
            section.name = jsonText(entry, "owner_name");
            if (section.name.empty()) {
                section.name = owner;
            }
            out.push_back(std::move(section));
        }
        ProviderSection& section = out[sectionIndex];

        ConfigItem item;
        item.desc.kind = jsonKind(entry);
        item.desc.key = id;
        item.desc.label = jsonText(entry, "label");
        if (item.desc.label.empty()) {
            item.desc.label = id;
        }
        item.desc.defaultValue = jsonText(entry, "default");
        item.desc.options = jsonText(entry, "options");
        item.desc.min = jsonNumber(entry, "min", 0.0);
        item.desc.max = jsonNumber(entry, "max", 0.0);
        item.desc.step = jsonNumber(entry, "step", 0.0);
        item.desc.tooltip = jsonText(entry, "tooltip");
        const auto valueIt = entry.find("value");
        item.value = (valueIt != entry.end() && !valueIt->is_null())
                         ? jsonText(entry, "value")
                         : item.desc.defaultValue;
        item.baseline = item.value;
        if (item.desc.kind == SHOT_CONFIG_KIND_ENUM) {
            item.enumOptions = splitOptions(item.desc.options);
        }
        syncColorHex(item);
        section.items.push_back(std::move(item));
    }
    return true;
}

void SettingsPanel::Impl::mergeDirtyValues(const std::vector<ProviderSection>& previous,
                                           std::vector<ProviderSection>& sections) {
    for (const ProviderSection& oldSection : previous) {
        if (oldSection.removed) {
            continue;  // 已卸载节的旧值只留给 removedSections 渲染，不参与新模型
        }
        for (const ConfigItem& oldItem : oldSection.items) {
            // 只有"用户改过没应用"或"上次被拒绝"的项才需要保住本地状态；干净的项用
            // 新读到的基线，否则刷新会把宿主的当前值覆盖回旧值。
            const bool hasLocalEdit = oldItem.value != oldItem.baseline;
            if (!hasLocalEdit && oldItem.error.empty() && oldItem.hint.empty()) {
                continue;
            }
            ConfigItem* target = nullptr;
            for (ProviderSection& section : sections) {
                if (section.id != oldSection.id) {
                    continue;
                }
                for (ConfigItem& item : section.items) {
                    if (item.desc.key == oldItem.desc.key) {
                        target = &item;
                        break;
                    }
                }
            }
            if (target == nullptr) {
                continue;  // 这一项在新列表里没了（插件删了声明）：本地修改只能丢弃
            }
            target->value = oldItem.value;
            target->error = oldItem.error;
            target->hint = oldItem.hint;
            target->colorHex = oldItem.colorHex;
        }
    }
}

void SettingsPanel::Impl::refresh() {
    refreshConfig();
    refreshPlugins();
    refreshUpdateStatus();
}

void SettingsPanel::Impl::refreshConfig() {
    // 先记下旧模型：刷新后消失的提供者多半是刚被热卸载，渲染成"已卸载"灰节；
    // 还在的提供者要把未应用的本地修改合并回去。
    std::vector<ProviderSection> previous = std::move(sections);
    sections.clear();
    removedSections.clear();
    configUnavailable = false;
    configUnavailableReason.clear();

    if (host == nullptr) {
        configUnavailable = true;
        configUnavailableReason =
            tr("settings_ui.config_no_host", "宿主服务表为空：当前读不到配置目录。");
        return;
    }
    // 列表服务是 ABI 2.0 才有的：老宿主没有它时安静降级，只剩插件管理。
    shot::PluginLists lists(host);
    if (!lists.available()) {
        configUnavailable = true;
        configUnavailableReason =
            tr("settings_ui.config_no_list_service",
               "宿主不支持列表服务（shot.host.plugin_lists）："
               "当前宿主不能读插件配置，设置页只剩插件管理。");
        return;
    }
    const std::string text = lists.json("config_list");
    if (text.empty()) {
        configUnavailable = true;
        configUnavailableReason =
            tr("settings_ui.config_no_list", "宿主暂未提供 config_list：当前没有可读的配置项。");
        return;
    }
    if (!parseConfigListJson(text, sections)) {
        configUnavailable = true;
        configUnavailableReason =
            tr("settings_ui.config_bad_json",
               "config_list 不是合法的 JSON 数组：配置区暂时不可用（详见宿主日志）。");
        shot::Logger(host).warn("settings_ui：config_list 解析失败（不是合法 JSON 数组）");
        return;
    }
    mergeDirtyValues(previous, sections);

    for (ProviderSection& oldSection : previous) {
        const bool stillThere = std::any_of(
            sections.begin(), sections.end(),
            [&oldSection](const ProviderSection& section) { return section.id == oldSection.id; });
        if (!stillThere) {
            oldSection.removed = true;
            removedSections.push_back(std::move(oldSection));
        }
    }
}

bool SettingsPanel::Impl::parseScriptListJson(std::string_view text,
                                              std::vector<ScriptRow>& out) {
    out.clear();
    if (text.empty()) {
        return false;
    }
    const nlohmann::json document =
        nlohmann::json::parse(text.begin(), text.end(), nullptr, /*allow_exceptions=*/false);
    if (document.is_discarded() || !document.is_array()) {
        return false;
    }
    for (const nlohmann::json& entry : document) {
        if (!entry.is_object()) {
            continue;
        }
        const std::string id = jsonText(entry, "id");
        // id 是脚本的身份（启停事件、子组去重、配置键都用它）：缺了就没法交互，跳过这一条，
        // 别让一条脏数据把整个脚本子组判成"读不到列表"。
        if (id.empty()) {
            continue;
        }
        ScriptRow script;
        script.id = id;
        script.name = jsonText(entry, "name");
        if (script.name.empty()) {
            script.name = id;
        }
        script.description = jsonText(entry, "description");
        script.version = jsonText(entry, "version");
        script.state = jsonText(entry, "state");
        script.reason = jsonText(entry, "reason");
        script.provides = jsonStringArray(entry, "provides");
        script.scope = jsonText(entry, "scope");
        script.order = static_cast<int>(jsonNumber(entry, "order", 1000.0));
        // enabled 缺失时按状态推断（loading 视为用户仍希望启用）：老运行时没有这个字段时，
        // 勾选框至少与状态一致，不会把"已运行"显示成未勾选。
        script.enabled =
            jsonBoolField(entry, "enabled", script.state == kScriptStateEnabled ||
                                               script.state == kScriptStateLoading);
        out.push_back(std::move(script));
    }
    return true;
}

void SettingsPanel::Impl::refreshScripts() {
    scripts.clear();
    if (host == nullptr) {
        return;  // 服务表都没有：脚本子组整体不可用（渲染时按"没有脚本运行时"降级）
    }
    shot::PluginLists lists(host);
    if (!lists.available()) {
        return;  // 老宿主没有列表服务：安静降级（树本身也回落平铺表）
    }
    const std::string text = lists.json(kScriptChildrenListId);
    if (text.empty()) {
        // 运行时未加载 / 还没有任何脚本（列表要等第一次 lists.add 才注册）/ 老运行时
        // 不贡献这个列表：都按"没有脚本数据"处理，由插件行状态决定是否显示占位行。
        return;
    }
    if (!parseScriptListJson(text, scripts)) {
        shot::Logger(host).warn(
            "settings_ui：plugin_children_list 不是合法 JSON 数组，脚本子组暂不可用"
            "（插件与配置管理不受影响）");
        scripts.clear();
    }
}

void SettingsPanel::Impl::refreshPlugins() {
    plugins.clear();
    scripts.clear();  // 脚本数据来自运行时贡献的列表，随插件清单一起重建（本体可能刚卸载）
    pluginTree = PluginTree{};  // 树里的指针指向 plugins/scripts，整表重建前先清掉，避免悬空
    registryUnavailable = false;
    if (host == nullptr) {
        registryUnavailable = true;
        return;
    }
    shot::PluginRegistry registry(host);
    if (!registry.available()) {
        registryUnavailable = true;
        return;
    }
    const std::uint32_t count = registry.installedCount();
    for (std::uint32_t index = 0; index < count; ++index) {
        shot::PluginStatus status;
        if (!registry.installedInfo(index, status)) {
            continue;
        }
        PluginRow row;
        row.status = std::move(status);
        // isEnabled 返回 -1 表示宿主不认识这个 id（理论上不发生在已安装列表里），
        // 那按"没加载"处理，别把一个未知状态显示成可勾选的真值。
        row.enabledNow = (registry.isEnabled(row.status.id.c_str()) == 1);
        row.enabledPending = row.enabledNow;
        plugins.push_back(std::move(row));
    }

    // 分组树的分组信息（role / consumes / interfaces）也来自同一个 plugin_list：
    // 读不到列表时这些字段为空 → 没有 pipeline_host 行 → 树不可用，渲染回落成
    // 原来的平铺表（老宿主行为不变）。
    shot::PluginLists lists(host);
    if (lists.available()) {
        mergePluginListFields(host, lists.json("plugin_list"), plugins);
    }

    // 禁用确认弹窗打开期间该行必须保持未勾选：弹窗打开后模型可能被 plugins.changed /
    // lists.changed 整表重建（enabledPending 会回到宿主当前状态），这里重新按上待确认
    // 的取消勾选。目标插件已从清单消失则结束会话——没有可确认/可回退的行了。
    if (dependentsDisableConfirm.active) {
        if (PluginRow* pending = findPluginRow(dependentsDisableConfirm.pendingDisableId)) {
            pending->enabledPending = false;
        } else {
            dependentsDisableConfirm = DependentsDisableConfirm{};
        }
    }

    // 脚本子项（plugin_children_list）是运行时贡献的另一份只读列表：插件清单变了
    // （例如 script.host 刚加载/卸载）也一并重读，保证脚本子组与运行时状态一致。
    refreshScripts();

    // 行都建好（含 plugin_list 合并 + 脚本列表）之后才能建树：树里存的是行/脚本指针。
    rebuildPluginTree();
}

void SettingsPanel::Impl::rebuildPluginTree() {
    pluginTree = PluginTree{};

    // 0) 脚本运行时本体：role == "script_host" 的插件行（v1 只有一个）。脚本子组能不能
    //    展开成真实脚本由它决定：本体被禁用/卸载时脚本列表不可信，渲染层显示「运行时未加载」。
    for (PluginRow& row : plugins) {
        if (row.role == kScriptHostRole) {
            pluginTree.scriptHost = &row;
            pluginTree.scriptRuntimeLoaded =
                row.enabledNow && row.status.state == SHOT_PLUGIN_STATE_LOADED;
            break;
        }
    }
    // 脚本只有运行时加载成功才可信：本体被禁用/卸载时它的列表已被宿主清空，渲染层用
    // 「运行时未加载」占位行；这里也不再往小节/分组里放脚本，避免翻出禁用前的残留行。
    const bool scriptsUsable = (pluginTree.scriptHost != nullptr) && pluginTree.scriptRuntimeLoaded;

    // 1) 一级组 = role == "pipeline_host" 的已安装行，保持插件加载顺序。
    std::vector<PluginRow*> pipelines;
    for (PluginRow& row : plugins) {
        if (row.role == kPipelineHostRole) {
            pipelines.push_back(&row);
        }
    }
    if (pipelines.empty()) {
        return;  // available 保持 false：渲染回落平铺表（老宿主 / 没有流水线插件的环境）
    }
    pluginTree.available = true;

    // 提供者/脚本被多少条 pipeline 命中：同一条 pipeline 里算一次（组内去重），
    // 跨 pipeline 才累加；≥2 就是「共享」（方案 B，设计稿 §2 规则 3/7）。
    std::map<std::string, int> pipelineHits;       // 原生提供者
    std::map<std::string, int> scriptPipelineHits;  // 脚本
    // 所有出现在任何能力小节里的提供者 id：公共插件 = 不在这个集合、也不是组头的行。
    std::vector<std::string> sectionProviderIds;

    for (PluginRow* pipelineRow : pipelines) {
        PluginPipelineGroup group;
        group.pipeline = pipelineRow;
        std::vector<std::string> placedIds;  // 本条 pipeline 组内已经出现过的提供者（组内去重）
        std::vector<std::string> sectionIds;  // 本条 pipeline 已建的小节接口（consumes 去重）
        for (const std::string& interfaceId : pipelineRow->consumes) {
            if (interfaceId.empty() || hasString(sectionIds, interfaceId)) {
                continue;  // 空接口 / consumes 里重复声明的接口：只保留第一个小节
            }
            sectionIds.push_back(interfaceId);
            PluginCapabilitySection section;
            section.interfaceId = interfaceId;
            for (PluginRow& row : plugins) {
                if (&row == pipelineRow) {
                    continue;  // "其它已安装行"：pipeline 自己不在自己的小节里
                }
                // 脚本运行时宿主本体固定在「公共插件」一行（设计稿 §2 规则 6）：它虽然
                // 声明提供某个接口（当前 script.host 声明 shot.image_processor），但不作为
                // 任何 pipeline 能力小节的提供者；脚本实例放在小节末尾的脚本子组里
                // （见下面第 2 段），不在这里伪装成原生提供者。
                // 只按 role 判定、不写死插件 id，以后加 python/wasm 运行时宿主可复用。
                if (row.role == kScriptHostRole) {
                    continue;
                }
                if (!providesInterface(row, interfaceId)) {
                    continue;
                }
                // 同一条 pipeline 组内只出现一次：接口命中多个小节时归第一个小节。
                if (hasString(placedIds, row.status.id)) {
                    continue;
                }
                placedIds.push_back(row.status.id);
                section.providers.push_back(&row);
            }
            for (const PluginRow* provider : section.providers) {
                sectionProviderIds.push_back(provider->status.id);
                ++pipelineHits[provider->status.id];
            }
            group.sections.push_back(std::move(section));
        }

        // 2) 脚本提供者：provides 命中哪个能力小节的接口，就放到该小节末尾的脚本子组。
        //    与原生提供者同一套组内去重（接口命中多个小节时归第一个小节）；被多条
        //    pipeline 同时消费的接口在每个 pipeline 的小节下都列一次（方案 B，§2 规则 6）。
        std::vector<std::string> placedScriptIds;  // 本条 pipeline 组内已经出现过的脚本
        if (scriptsUsable) {
            for (ScriptRow& script : scripts) {
                if (script.provides.empty() || hasString(placedScriptIds, script.id)) {
                    continue;
                }
                for (PluginCapabilitySection& section : group.sections) {
                    if (!hasString(script.provides, section.interfaceId)) {
                        continue;
                    }
                    section.scripts.push_back(&script);
                    placedScriptIds.push_back(script.id);
                    ++scriptPipelineHits[script.id];
                    break;
                }
            }
        }
        // 3) 纯动作脚本（provides 为空）且 scope == 本条 pipeline：组末尾的脚本子组。
        //    能力脚本已经在小节里，不会落到这里（provides 空/非空互斥）。
        if (scriptsUsable) {
            for (ScriptRow& script : scripts) {
                if (!script.provides.empty() || script.scope != pipelineRow->status.id) {
                    continue;
                }
                if (hasString(placedScriptIds, script.id)) {
                    continue;
                }
                group.actionScripts.push_back(&script);
                placedScriptIds.push_back(script.id);
                ++scriptPipelineHits[script.id];
            }
        }
        group.stagePluginCount = placedIds.size();
        pluginTree.pipelines.push_back(std::move(group));
    }

    for (const auto& entry : pipelineHits) {
        if (entry.second >= 2) {
            pluginTree.sharedPluginIds.push_back(entry.first);
        }
    }
    for (const auto& entry : scriptPipelineHits) {
        if (entry.second >= 2) {
            pluginTree.sharedScriptIds.push_back(entry.first);
        }
    }

    // 4) 公共插件：不是 pipeline 组头、也没有出现在任何能力小节里的已安装行，平铺在最后。
    //    role == "script_host" 的运行时宿主本体也从这里出现（它在上面被排除出所有小节，
    //    所以落在这里），且只在公共插件区显示一行。
    for (PluginRow& row : plugins) {
        if (row.role == kPipelineHostRole) {
            continue;  // pipeline 自己有组头位置，即使它也被别的 pipeline 当提供者展示
        }
        if (hasString(sectionProviderIds, row.status.id)) {
            continue;
        }
        pluginTree.publicPlugins.push_back(&row);
    }

    // 5) 公共脚本：没有进任何 pipeline 的脚本（无能力匹配 / 无 scope / scope 指向的
    //    pipeline 不存在）放到公共插件区末尾的脚本子组。scope 指向被卸载的 pipeline 时
    //    不会凭空多出一个组，安静落到公共区。运行时未加载时整体不放（渲染占位行）。
    if (scriptsUsable) {
        for (ScriptRow& script : scripts) {
            if (scriptPipelineHits.count(script.id) != 0) {
                continue;
            }
            pluginTree.publicScripts.push_back(&script);
        }
    }
}

bool SettingsPanel::Impl::isPipelineExpanded(const std::string& pluginId) const {
    const auto it = pipelineExpanded.find(pluginId);
    // 缺省展开：map 里只记用户折叠/展开过的组，模型刷新（plugins.changed）不会重置交互状态。
    return (it == pipelineExpanded.end()) ? true : it->second;
}

bool SettingsPanel::Impl::isSharedPlugin(const std::string& pluginId) const {
    return hasString(pluginTree.sharedPluginIds, pluginId);
}

bool SettingsPanel::Impl::isSharedScript(const std::string& scriptId) const {
    return hasString(pluginTree.sharedScriptIds, scriptId);
}

ScriptRow* SettingsPanel::Impl::findScriptRow(const std::string& scriptId) {
    for (ScriptRow& script : scripts) {
        if (script.id == scriptId) {
            return &script;
        }
    }
    return nullptr;
}

bool SettingsPanel::Impl::hasPendingConfigChanges() const {
    for (const ProviderSection& section : sections) {
        if (section.removed) {
            continue;
        }
        for (const ConfigItem& item : section.items) {
            // 被拒绝过的项也算"未收尾"：否则用户把值改回基线后，红色标记再也清不掉
            // （「应用」会变灰，而「取消」也跟着灰）。
            if (item.value != item.baseline || !item.error.empty()) {
                return true;
            }
        }
    }
    return false;
}

bool SettingsPanel::Impl::hasPendingPluginChanges() const {
    for (const PluginRow& row : plugins) {
        if (row.enabledPending != row.enabledNow) {
            return true;
        }
    }
    return false;
}

bool SettingsPanel::Impl::hasPendingChanges() const {
    return hasPendingConfigChanges() || hasPendingPluginChanges();
}

ConfigItem* SettingsPanel::Impl::findConfigItem(const std::string& owner,
                                                const std::string& key) {
    for (ProviderSection& section : sections) {
        if (section.id != owner) {
            continue;
        }
        for (ConfigItem& item : section.items) {
            if (item.desc.key == key) {
                return &item;
            }
        }
    }
    return nullptr;
}

const std::string* SettingsPanel::Impl::findPendingChangeValue(const std::string& owner,
                                                               const std::string& key) const {
    for (const PendingConfigChange& change : pendingChanges) {
        if (change.owner == owner && change.key == key) {
            return &change.value;
        }
    }
    return nullptr;
}

}  // namespace settings_ui
