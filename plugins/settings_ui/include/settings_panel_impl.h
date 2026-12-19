#pragma once

// ============================================================================
//  settings_panel_impl.h —— 内部头：SettingsPanel 的 PIMPL 与设置页模型
//
//  **不是插件对外接口**：只有本插件的 .cpp 包含它。按 STYLE.md §6.8，设置页的模型
//  （ConfigDesc / ConfigItem / ProviderSection / PluginRow / ScriptRow）、内部状态（Impl）
//  和跨 .cpp 共用的纯值工具集中在这里；公共头 settings_panel.h 只留稳定的公开接口。
//
//  为什么模型类型不进公共头：它们是"声明副本 + 本地编辑缓冲 + 脏标记"的实现细节，
//  换一种渲染方式就会变；公共头只承诺 refresh / render / apply 这些行为。
//
//  数据来源（ABI 2.0 起，旧的 shot.host.plugin_config 已删除）：
//    · 配置项 = 宿主列表服务 shot.host.plugin_lists 的 config_list JSON 快照，
//      条目 schema 见 document/LISTS.md；本头的 ConfigDesc 是它的一份本地副本；
//    · 插件清单 = 同一个列表服务的 plugin_list（name/description/version/state/
//      provides/requires/interfaces/dependents/role/consumes），状态与启停仍以
//      shot.host.plugin_registry 为准；role/consumes/interfaces 用来构建「插件」页签的
//      分组树（pipeline → 能力小节 → 提供者），dependents 只用于"禁用被依赖插件"的
//      确认弹窗；
//    · 脚本子项 = script.host 贡献的 plugin_children_list（provides/scope/state/reason），
//      只用于脚本子组展示与即时启停（plugin_children.set_enabled / script_host.reload），
//      不是注册表里的插件、也不进「应用」事务；
//    · 软件更新状态 = auto_update.main 贡献的 update_status_list（state/current_version/
//      latest_version/last_checked_at/action/progress/message），只读快照；「检查更新」与
//      条件动作按钮只发布 update.check / update.action，不进「应用」事务、不碰配置编辑缓冲；
//    · 写值/提交 = 事件总线上的 lists.update / lists.commit（不再有同步写接口），
//      结果由 lists.updated / config.applied 回来。
//
//  定义按职责拆在八个 .cpp 里：
//    settings_model.cpp        —— config_list / plugin_list JSON 解析 / 模型刷新 / 值解析 / 纯值工具
//    settings_form.cpp         —— 操作条 + 配置节 + 7 种 kind 的控件
//    settings_config_groups.cpp —— 配置项两列表格外壳 + 脚本运行时的配置按脚本分组渲染
//    settings_hotkey.cpp       —— STRING + options="hotkey" 的"按组合键录入"控件
//    settings_color.cpp        —— STRING + options="#..." 的"预设色块 + 自定义取色"控件
//    settings_plugin_table.cpp —— 插件管理页签（pipeline 分组树 + 描述 + 禁用确认弹窗）
//    settings_update.cpp       —— 「常规」页顶部的「软件更新」状态区（解析 / 渲染 / 空负载事件）
//    settings_apply.cpp        —— 应用状态机 / 事件 / 等待超时
// ============================================================================

#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "imgui.h"

#include "plugin_api.h"
#include "settings_panel.h"
#include "shot_plugin_helpers/shot_plugin_lists.h"
#include "shot_plugin_helpers/shot_plugin_registry.h"

namespace shot {

class I18n;  // 前置声明：设置页只借只读解析器，完整定义由各 .cpp 自己 include

}  // namespace shot

namespace settings_ui {

// metadata role 字面量（document/LISTS.md §5.6 / PIPELINE.md。按 role 判定而不是插件 id：
// 以后接 python/wasm 运行时宿主或第二条 pipeline 时不用改树代码）：
//   · pipeline_host = 一级组（组头 + 能力小节）；
//   · script_host   = 脚本运行时宿主本体，固定在「公共插件」一行，不作为能力小节的提供者。
inline constexpr char kPipelineHostRole[] = "pipeline_host";
inline constexpr char kScriptHostRole[] = "script_host";

// 脚本运行时宿主对外的固定身份与协议（plugins/script_host/README.md「对外列表/事件」）：
//   · id/owner 固定 "script.host"；
//   · plugin_children_list 是它贡献的只读子项列表，脚本启停/失败/重载后更新；
//   · plugin_children.set_enabled 是托管子项的即时启停事件（不进宿主的「应用」事务）；
//   · script_host.reload 是手动热重载事件（空负载 = 全部脚本）。
inline constexpr char kScriptHostId[] = "script.host";
inline constexpr char kScriptChildrenListId[] = "plugin_children_list";
inline constexpr char kScriptSetEnabledTopic[] = "plugin_children.set_enabled";
inline constexpr char kScriptReloadTopic[] = "script_host.reload";

// plugin_children_list 的脚本状态字符串（script_host 的状态机 loading → enabled/disabled/
// failed）。设置页只做展示与"启停是否完成"的判断；字符串是对外 schema 的一部分，
// 集中在这里避免渲染/结算两处各写一份。
inline constexpr char kScriptStateLoading[] = "loading";
inline constexpr char kScriptStateEnabled[] = "enabled";
inline constexpr char kScriptStateDisabled[] = "disabled";
inline constexpr char kScriptStateFailed[] = "failed";

// 自动更新插件贡献的只读状态列表与设置页发出的两个操作事件（document/LISTS.md 登记）：
//   · update_status_list：auto_update.main 用 lists.add 贡献的 JSON 数组快照，宿主给条目注入
//     owner；首个合法对象（优先 id == "status"）描述当前更新状态，见 UpdateStatus；
//   · update.check：设置页「检查更新」只发布的空负载事件（不直接调用 auto_update）；
//   · update.action：条件动作按钮发布的空负载事件，具体动作由最新快照的 action 决定。
inline constexpr char kUpdateStatusListId[] = "update_status_list";
inline constexpr char kUpdateCheckTopic[] = "update.check";
inline constexpr char kUpdateActionTopic[] = "update.action";

/**
 * @brief 操作条状态文本的语气：只影响颜色，不参与逻辑。
 */
enum class Tone {
    Normal,   /**< 普通提示。 */
    Success,  /**< 操作成功。 */
    Warning,  /**< 有未应用的修改 / 等待中。 */
    Error,    /**< 失败或被拒绝。 */
};

/** @brief 普通提示的文字颜色。 */
inline constexpr ImVec4 kToneNormal(0.80f, 0.82f, 0.85f, 1.0f);

/** @brief 成功提示的文字颜色。 */
inline constexpr ImVec4 kToneSuccess(0.42f, 0.78f, 0.47f, 1.0f);

/** @brief 警告提示的文字颜色。 */
inline constexpr ImVec4 kToneWarning(0.94f, 0.74f, 0.32f, 1.0f);

/** @brief 错误提示的文字颜色。 */
inline constexpr ImVec4 kToneError(0.95f, 0.40f, 0.34f, 1.0f);

/**
 * @brief 把语气映射成文字颜色。
 * @param[in] tone 语气。
 * @return 对应的 ImGui 颜色。
 */
inline ImVec4 toneColor(Tone tone) {
    switch (tone) {
        case Tone::Success:
            return kToneSuccess;
        case Tone::Warning:
            return kToneWarning;
        case Tone::Error:
            return kToneError;
        case Tone::Normal:
        default:
            return kToneNormal;
    }
}

/**
 * @brief 判断一个字符是不是 printf 的 flag。
 *
 * 只认 C 标准与 MSVC 都支持的 `-` `+` 空格 `#` `0`；认不出来的字符会落到
 * "conversion" 位置按字面比较，所以不会漏判（只是比较得更严）。
 */
inline bool isPrintfFlag(char c) {
    return c == '-' || c == '+' || c == ' ' || c == '#' || c == '0';
}

/**
 * @brief 判断一个字符是不是 printf 的长度修饰符（`hh`/`ll` 由调用方先行处理）。
 */
inline bool isPrintfLength(char c) {
    return c == 'h' || c == 'l' || c == 'j' || c == 'z' || c == 't' || c == 'L';
}

/**
 * @brief 扫出格式串里的 printf 转换说明符序列（每个说明符不含 `%`）。
 *
 * 只做字符扫描，**绝不调用 printf 家族函数去"试一下"**：对用户可编辑的译文试跑本身
 * 就是 UB（`%n` 会往内存写、参数个数/类型不匹配会读错栈），必须先静态判断。
 *
 * 语法：`%[flags][width][.precision][length]conversion`
 *   flags      `-` `+` 空格 `#` `0`
 *   width      十进制数字或 `*`
 *   precision  `.` 后跟十进制数字或 `*`
 *   length     `hh` `h` `ll` `l` `j` `z` `t` `L`
 *   conversion 其余任意字符（与 fallback 逐字比较，认不出来的也照抄）
 * `%%` 是字面百分号，不消耗参数，不写进序列。
 *
 * @param[in]  format 格式串；nullptr 视为空串。
 * @param[out] specs  按出现顺序写入的转换说明符（如 `s`、`08d`、`*ld`）；先清空。
 * @return true = 扫到结尾；false = 无法安全比较的写法（结尾悬空 `%`、只有修饰符没有
 *         转换字符），调用方必须按"不可信"处理并退回 fallback。
 */
inline bool scanPrintfSpecs(const char* format, std::vector<std::string>& specs) {
    specs.clear();
    if (format == nullptr) {
        return true;
    }
    const std::string_view text(format);
    std::size_t index = 0;
    while (index < text.size()) {
        if (text[index] != '%') {
            ++index;
            continue;
        }
        ++index;  // 跳过 '%'
        if (index >= text.size()) {
            // 结尾一个孤零零的 '%'：printf 家族的行为未定义，按不可信处理。
            return false;
        }
        if (text[index] == '%') {
            ++index;  // 字面百分号，不消耗参数
            continue;
        }
        std::string spec;
        while (index < text.size() && isPrintfFlag(text[index])) {
            spec.push_back(text[index]);
            ++index;
        }
        if (index < text.size() && text[index] == '*') {
            spec.push_back('*');
            ++index;
        } else {
            while (index < text.size() && text[index] >= '0' && text[index] <= '9') {
                spec.push_back(text[index]);
                ++index;
            }
        }
        if (index < text.size() && text[index] == '.') {
            spec.push_back('.');
            ++index;
            if (index < text.size() && text[index] == '*') {
                spec.push_back('*');
                ++index;
            } else {
                while (index < text.size() && text[index] >= '0' && text[index] <= '9') {
                    spec.push_back(text[index]);
                    ++index;
                }
            }
        }
        // 长度修饰符：先看两字符的 hh / ll，再看单字符的 h/l/j/z/t/L。
        if (index + 1 < text.size() && ((text[index] == 'h' && text[index + 1] == 'h') ||
                                        (text[index] == 'l' && text[index + 1] == 'l'))) {
            spec.push_back(text[index]);
            spec.push_back(text[index + 1]);
            index += 2;
        } else if (index < text.size() && isPrintfLength(text[index])) {
            spec.push_back(text[index]);
            ++index;
        }
        if (index >= text.size()) {
            return false;  // 只有修饰符、没有转换字符
        }
        spec.push_back(text[index]);
        ++index;
        specs.push_back(std::move(spec));
    }
    return true;
}

/**
 * @brief 判断译文里的 printf 转换说明符序列是否与内置 fallback 完全一致。
 *
 * 只比较"参数怎么用"（个数、顺序、类型/长度/宽度），不比较文字——译文的职责就是改
 * 文字、调词序。`%n` 是写内存的转换，译文里出现一律拒绝（哪怕 fallback 也有：那是
 * 内置表自己的问题，不该被译文放大）。
 *
 * @param[in] translated 译文（来自 tr()，可能来自用户可编辑的语言包，不可信）。
 * @param[in] fallback   内置 fallback 格式串（可信，与调用点实参一一对应）。
 * @return true = 可以安全地把译文当格式串用；false = 必须退回 fallback。
 */
inline bool samePrintfFormat(const char* translated, const char* fallback) {
    if (translated == nullptr || fallback == nullptr) {
        return false;
    }
    if (std::strcmp(translated, fallback) == 0) {
        // 未翻译（tr 原样返回 fallback）是最常见的情况，直接放行。
        return true;
    }
    std::vector<std::string> translatedSpecs;
    std::vector<std::string> fallbackSpecs;
    if (!scanPrintfSpecs(translated, translatedSpecs) ||
        !scanPrintfSpecs(fallback, fallbackSpecs)) {
        return false;
    }
    for (const std::string& spec : translatedSpecs) {
        if (!spec.empty() && spec.back() == 'n') {
            return false;
        }
    }
    return translatedSpecs == fallbackSpecs;
}

/**
 * @brief 用**已经校验过**的格式串 + va_list 把文本拼出来（trFormat 的低层实现）。
 *
 * 调用方必须先拿到可信格式串（内置 fallback，或过了 samePrintfFormat 的译文）；
 * 本函数不再校验，因为参数已经按 va_list 展开，没法回头改。
 *
 * @param[in] format 可信的 printf 格式串；nullptr 时返回空串。
 * @param[in] args   与 format 的转换说明符一一对应的参数表（调用方负责 va_end）。
 * @return 拼好的文本；本插件的提示都很短，512 字节缓冲够用，截断时返回已写入的前缀，
 *         格式化失败（返回码 <= 0）时返回空串。
 */
inline std::string formatTextVa(const char* format, va_list args) {
    if (format == nullptr) {
        return std::string();
    }
    char buffer[512] = {};
    const int written = std::vsnprintf(buffer, sizeof(buffer), format, args);
    if (written <= 0) {
        return std::string();
    }
    return std::string(buffer);
}

/**
 * @brief 一项配置的声明副本：来自 config_list 条目，字符串已拷成本地副本。
 *
 * 宿主返回的是一段 JSON 文本（`shot::PluginLists::json` 的副本），解析后把每个字段
 * 拷成 std::string 留在模型里；之后宿主重建列表、插件被热卸载都不会让这里的字段悬空。
 */
struct ConfigDesc {
    std::uint32_t kind = 0;     /**< SHOT_CONFIG_KIND_*；0 / 未知值渲染成"不支持的配置类型"。 */
    std::string key;            /**< 配置 id（config_list 的 "id"）；存盘键是 <owner>/<id>。 */
    std::string label;          /**< 界面显示名；缺失时用 id 兜底。 */
    std::string defaultValue;   /**< 默认值（字符串形式），没有默认值时为空串。 */
    std::string options;        /**< ENUM 候选（"luma|average"）；PATH 用 "directory"/"file" 选对话框。 */
    double min = 0.0;           /**< INT / FLOAT 下界；其它类型忽略。 */
    double max = 0.0;           /**< INT / FLOAT 上界；其它类型忽略。 */
    double step = 0.0;          /**< INT / FLOAT 步长；其它类型忽略。 */
    std::string tooltip;        /**< 悬停提示，可为空串。 */
};

/** @brief 一个可配置项：声明副本 + 本地编辑缓冲 + 最近一次基线值。 */
struct ConfigItem {
    ConfigDesc desc;        /**< 声明副本（来自 config_list）。 */
    std::string value;      /**< 本地编辑缓冲（字符串形式），应用时才提交。 */
    std::string baseline;   /**< 最近一次被宿主确认/读到的值；value != baseline 即"脏"。 */
    std::string error;      /**< 写入失败（lists.updated 的 reason）时的原因；非空 = 该项标红。 */
    std::string hint;       /**< 控件级临时提示（如文件对话框不可用）；空 = 无。 */
    std::vector<std::string> enumOptions;  /**< ENUM 的候选列表（读取模型时切好）。 */
    std::string colorHex;   /**< COLOR 与 STRING 颜色控件的十六进制编辑缓冲，与 value 同步。 */
};

/**
 * @brief 脚本运行时配置节里的一个渲染分组：一个脚本 + 属于它的配置项。
 *
 * 脚本运行时（role == "script_host"，当前是 script.host）把每个脚本的配置项平铺在同一个
 * owner 下，配置键是 `<脚本 id>/<配置键>`；配置模型只按 owner 分节，不知道条目属于哪个
 * 脚本。渲染时按配置键第一个 '/' 前缀把**连续**的同脚本条目收成一组，这个结构就是那份
 * 临时视图——**每帧从 ProviderSection 现算、不写回模型**：配置读写、脏值合并、应用流程
 * 仍只认 ConfigItem（owner + 配置键），不存在第二份归属表。
 */
struct ScriptConfigGroup {
    std::string scriptId;            /**< 脚本 id；空 = 运行时自身的全局配置（键里没有 '/'）。 */
    std::vector<ConfigItem*> items;  /**< 组内配置项；指向 ProviderSection::items，不持有所有权。 */
};

/** @brief 一个配置提供者（宿主 core 或某个实现了 shot.configurable 的插件）。 */
struct ProviderSection {
    std::string id;                 /**< 提供者 id（config_list 的 owner）："core" 或插件 id。 */
    std::string name;               /**< 界面显示名（config_list 的 owner_name）。 */
    std::vector<ConfigItem> items;  /**< 配置项，顺序与宿主返回顺序一致。 */
    bool removed = false;           /**< 插件已卸载：整节灰掉、控件不可编辑。 */
};

/** @brief 插件管理表的一行：注册表快照 + 本地"想改成什么"。 */
struct PluginRow {
    shot::PluginStatus status;   /**< 注册表快照（字符串已拷成本地副本）。 */
    std::string description;     /**< plugin_list 的 metadata description；读不到列表时为空。 */
    std::string role;            /**< plugin_list 的 metadata role（如 "pipeline_host"）；空 = 普通插件。 */
    /** @brief plugin_list 的 metadata interfaces：本插件声明实现的能力接口 id（可空）。 */
    std::vector<std::string> interfaces;
    /** @brief plugin_list 的 metadata consumes：本插件（pipeline）消费的接口 id，顺序 = 声明顺序。 */
    std::vector<std::string> consumes;
    /**
     * @brief 当前加载中、作为这个插件子插件的插件 id（plugin_list 的 dependents）。
     *
     * 子插件 = 提供了这个插件 `consumes` 所需能力的已加载插件（`requires` 的通用库
     * 提供者不列入）。宿主在应用启停时会级联禁用它们，所以设置页勾掉这一行前必须
     * 先确认；老宿主没有这个字段时为空数组，按"没有子插件"处理（安静降级）。
     */
    std::vector<std::string> dependents;
    bool enabledNow = false;     /**< 宿主当前状态，用来判断这一行脏不脏。 */
    bool enabledPending = false; /**< 用户勾选后的目标状态，应用时才 set_enabled。 */
    std::string message;         /**< plugins.changed 带回的拒绝/失败原因；空 = 正常。 */
};

/**
 * @brief 一条脚本插件（script.host 托管的子项）：plugin_children_list 条目的本地副本。
 *
 * 脚本不是已安装插件（没有 DLL / 没有注册表行），状态与启停只来自运行时贡献的只读列表
 * （document/LISTS.md 的 plugin_children_list，owner = script.host），启停也走运行时自己的
 * 事件（plugin_children.set_enabled）——**即时生效、不进宿主的「应用」事务**。
 *
 * 字段与列表 schema 一一对应；解析时把字符串全部拷成本地副本，列表重建/运行时热卸载
 * 都不会让这里悬空。state 保留运行时给的原始字符串（enabled/disabled/loading/failed），
 * 渲染层再映射成当前语言的状态文本；以后运行时加新状态时会显示成"未知状态"而不是崩溃。
 */
struct ScriptRow {
    std::string id;                         /**< 脚本 id（plugin_children_list 的 id；owner 内唯一）。 */
    std::string name;                       /**< 显示名（运行时已按当前语言解析，缺省回退 id）。 */
    std::string description;                /**< 描述，可为空。 */
    std::string version;                    /**< 版本号，可为空。 */
    std::string state;                      /**< enabled / disabled / loading / failed（原始字符串）。 */
    std::string reason;                     /**< 加载失败原因（state == failed 时通常非空）。 */
    std::vector<std::string> provides;      /**< 提供的能力接口 id；空 = 纯事件/动作脚本。 */
    std::string scope;                      /**< 归属的 pipeline id（UI 分组用）；空 = 公共脚本。 */
    int order = 1000;                       /**< 处理器链顺序（只影响运行时，展示不用）。 */
    bool enabled = false;                   /**< 运行时里"用户期望的开关"（failed 脚本也可能为 true）。 */
};

/**
 * @brief 插件页树的一个能力小节：pipeline 声明的某个 consumed 接口 + 实现它的插件行。
 *
 * providers 指向 Impl::plugins 里的行而不是副本：同一个提供者被多条 pipeline 命中时，
 * 树里会出现多次，但始终是同一个 PluginRow，enabledPending 天然同步（设计稿 §2 规则 3/7）。
 * scripts 是同一个小节末尾的「脚本插件（script.host）」子组（设计稿 §2 规则 6）：脚本提供
 * 了本接口就列在这里，同样被多条 pipeline 命中时每条都列（方案 B）。
 * 空小节也保留在模型里，渲染时跳过——位置只在有内容时出现。
 */
struct PluginCapabilitySection {
    std::string interfaceId;            /**< 接口 id（pipeline 的 consumes 元素，如 shot.image_processor）。 */
    std::vector<PluginRow*> providers;  /**< 声明实现该接口的已安装行；顺序 = 插件加载顺序。 */
    std::vector<ScriptRow*> scripts;    /**< 该小节末尾的脚本子组（provides 命中本接口的脚本）。 */
};

/** @brief 插件页树的一级组：一条 role == "pipeline_host" 的插件 + 它的能力小节。 */
struct PluginPipelineGroup {
    PluginRow* pipeline = nullptr;                 /**< 组头行（指向 Impl::plugins）。 */
    std::vector<PluginCapabilitySection> sections; /**< consumes 去重后的接口，顺序 = 声明顺序。 */
    std::size_t stagePluginCount = 0;              /**< 组内去重后的原生提供者数（脚本不计入）。 */
    /** @brief 组末尾的脚本子组（纯动作脚本：provides 为空且 scope == 本 pipeline id）。 */
    std::vector<ScriptRow*> actionScripts;
};

/**
 * @brief 插件页的展示树（设计稿 build/design/plugin-tree-ui.md §2）。
 *
 * 只用于渲染：**不表达归属或权限**，也不改启停语义；节点关系全部由 metadata 的
 * role / consumes / interfaces 与脚本列表的 provides / scope 计算（数据形状不进 ABI）。
 * available == false（没有任何 pipeline_host 行 / 读不到 plugin_list）时渲染回落成
 * 原来的平铺插件表，老宿主行为不变。
 *
 * scriptHost / scriptRuntimeLoaded 描述脚本运行时本体的状态：本体行仍在「公共插件」平铺
 * （设计稿 §2 规则 6），但脚本子组只在运行时加载成功时才有内容；被禁用/卸载时公共区
 * 的脚本子组显示「运行时未加载」占位行（空数据无法再按 pipeline 分组）。
 */
struct PluginTree {
    std::vector<PluginPipelineGroup> pipelines; /**< 一级组，顺序 = 插件加载顺序。 */
    std::vector<PluginRow*> publicPlugins;      /**< 不属于任何组/小节的插件行，最后平铺。 */
    std::vector<std::string> sharedPluginIds;   /**< 被多条 pipeline 命中的提供者 id（显示「共享」）。 */
    std::vector<ScriptRow*> publicScripts;      /**< 公共插件区末尾脚本子组：无 scope / 无能力匹配的脚本。 */
    std::vector<std::string> sharedScriptIds;   /**< 出现在多条 pipeline 里的脚本 id（显示「共享」）。 */
    PluginRow* scriptHost = nullptr;            /**< role == "script_host" 的本体行；空 = 未安装。 */
    bool scriptRuntimeLoaded = false;           /**< 本体行已启用且状态为 loaded（脚本列表可信）。 */
    bool available = false;                     /**< false = 没有 pipeline 组，回落平铺表。 */
};

/**
 * @brief 一次"禁用被依赖插件"的确认会话（定义与实现在 settings_plugin_table.cpp）。
 *
 * 为什么不能直接生效：宿主在 `set_enabled(false)` 里会级联禁用目标插件的全部子插件
 * （它消费的能力提供者），用户勾掉一个子插件非空的插件时其实是"一次禁用一串"。
 * 设置页先把该行保持未勾选、弹出确认框，让用户在「一并禁用」与「回退」之间选择：
 * 回退不发任何请求。
 *
 * 目标只记插件 id 而不是 `PluginRow*`：弹窗打开期间模型可能被 `plugins.changed` /
 * `lists.changed` 整表重建，指针会失效，id 不会。
 */
struct DependentsDisableConfirm {
    bool active = false;          /**< 是否有进行中的确认会话（true 时每帧渲染模态弹窗）。 */
    std::string pendingDisableId; /**< 已被勾掉、等待用户确认的插件 id（pendingDisableId）。 */
};

/**
 * @brief 事件驱动提交的阶段：Idle 之外都算"应用中…"，操作条据此置灰并显示阶段文本。
 *
 * 旧实现是同步 set_value + save；ABI 2.0 起写值/提交都是事件，所以要有一个能跨
 * 多个事件回调存活的显式阶段（回调都在 UI 线程 drain，不需要锁）。
 */
enum class ApplyPhase {
    Idle,            /**< 没有进行中的提交。 */
    WaitingUpdate,   /**< 已发 lists.update，等 lists.updated（同 tag）。 */
    WaitingCommit,   /**< 已发 lists.commit，等 config.applied（失败时回落成 lists.updated）。 */
    WaitingPlugins,  /**< 已登记 set_enabled，等 plugins.changed。 */
};

/** @brief 一次 lists.update 提交的配置项快照：结果回来后按"提交值"更新基线。 */
struct PendingConfigChange {
    std::string owner;  /**< 提供者 id（core 或插件 id）。 */
    std::string key;    /**< 配置 id。 */
    std::string value;  /**< 提交的值；这是基线应该变成的值，不要用当前编辑缓冲代替。 */
};

/**
 * @brief 一次"按组合键录入"会话（定义与实现在 settings_hotkey.cpp）。
 *
 * 只在 UI 线程访问。目标配置项用 owner + key 两个字符串标识，而不是 `ConfigItem*`：
 * 录入期间宿主可能发 `lists.changed` / `plugins.changed` 重建模型，指针会失效，字符串不会。
 */
struct HotkeyCapture {
    bool active = false;   /**< 是否有进行中的录入会话（true 时每帧渲染模态弹窗）。 */
    std::string owner;     /**< 目标配置项的提供者 id（config_list 的 owner）。 */
    std::string key;       /**< 目标配置项的配置键（config_list 的 id）。 */
    std::string hint;      /**< 弹窗内的临时提示（例如按了不受支持的键）；空 = 显示默认说明。 */
};

/**
 * @brief 一次"自定义颜色"取色会话（定义与实现在 settings_color.cpp）。
 *
 * 与 HotkeyCapture 同理，目标项用 owner + key 标识而不是 `ConfigItem*`：取色期间
 * 宿主可能发 `lists.changed` 重建模型，指针会失效。值本身不放在这里——取色窗每次
 * 都从 `findConfigItem` 拿当前项并实时写回本地编辑缓冲，提交仍由 settings_apply 负责。
 */
struct ColorCustomEdit {
    bool active = false;           /**< 是否有进行中的取色会话。 */
    bool requestOpen = false;      /**< 下一帧要 OpenPopup（弹窗按 ImGui id 打开一次即可）。 */
    std::string owner;             /**< 目标配置项的提供者 id（config_list 的 owner）。 */
    std::string key;               /**< 目标配置项的配置键（config_list 的 id）。 */
    std::string originalValue;     /**< 打开弹窗时的值；「取消」用它回滚实时预览。 */
};

/**
 * @brief 「软件更新」状态区的本地快照：update_status_list 首个合法对象的字段副本。
 *
 * 全部字段都拷成插件自己的值，列表之后怎么变、auto_update 是否卸载都不影响这里的显示。
 * available == false 表示当前没有合法快照：区块整块不画（列表未贡献、被清空或格式不对）。
 * 字段缺失按默认值；state/action 保留原始字符串，渲染层再决定显示哪条状态文本与哪个
 * 动作按钮。未知 state 显示通用文本、未知 action 不显示动作按钮，都不崩溃。
 */
struct UpdateStatus {
    bool available = false;       /**< 是否有合法的 update_status_list 条目；false = 不显示区块。 */
    std::string state;            /**< idle/checking/up_to_date/available/downloading/ready/installing/error。 */
    std::string currentVersion;   /**< 当前版本（current_version）；缺失为空串。 */
    std::string latestVersion;    /**< 最新版本（latest_version）；可为空。 */
    long long lastCheckedAt = 0;  /**< 上次检查的 Unix 秒（last_checked_at）；0 或无效 = 从未检查。 */
    std::string action;           /**< none/download/install（action）；其它值不显示动作按钮。 */
    int progress = 0;             /**< 下载进度 0..100（progress，越界已 clamp）；仅 downloading 使用。 */
    bool hasProgress = false;     /**< 快照是否带了合法数字的 progress；false = 不显示百分比。 */
    std::string message;          /**< auto_update 给的最终提示文本；直接显示，不再翻译。 */
};

/**
 * @brief PATH 配置项的"浏览…"该弹哪种对话框。
 *
 * 描述符里没有独立的"文件/目录"字段（ABI 2.0 不再为数据形状加结构体），所以约定用
 * `ShotConfigDesc::options` 表达：`"directory"` = 选目录，`"file"` = 选文件，其它/空
 * = 按当前值推断（已存在目录就选目录，否则选文件）。见 document/SETTINGS.md 的 kind 表。
 */
enum class PathPicker {
    Auto,       /**< 描述符没声明：按当前值是否为已存在目录推断。 */
    File,       /**< 描述符声明 "file"：只弹文件对话框。 */
    Directory,  /**< 描述符声明 "directory"（或 dir/folder）：只弹目录对话框。 */
};

/**
 * @brief SettingsPanel 的实现：本地模型 + 内部状态 + 只在 UI 线程上用的操作。
 *
 * PIMPL，定义在内部头里：声明集中在这个结构里，定义按职责分散到多个 .cpp
 * （STYLE.md §6.7 要求类的每个具名函数都能在头文件里找到）。
 */
struct SettingsPanel::Impl {
    const ShotHostServices* host = nullptr;
    const shot::I18n* i18n = nullptr;  // 窗口层在 start() 绑定、stop() 解除；空 = 安静降级

    std::vector<ProviderSection> sections;         // 配置提供者，渲染时 core 固定在最前
    std::vector<ProviderSection> removedSections;  // 上次刷新后消失的提供者：灰掉显示一节
    std::vector<PluginRow> plugins;                // 插件管理页签的行（状态/启停的唯一来源）
    std::vector<ScriptRow> scripts;                // script.host 的 plugin_children_list 快照（脚本子项）
    PluginTree pluginTree;                         // 插件页展示树：pipeline → 能力小节 → 行
    std::map<std::string, bool> pipelineExpanded;  // pipeline 组展开状态（按插件 id 记，缺省展开）
    int pluginRowSerial = 0;                       // 本帧插件行的出现序号（ImGui id 去重用）
    HotkeyCapture hotkeyCapture;                   // 热键录入会话（settings_hotkey.cpp）
    ColorCustomEdit colorCustom;                   // 自定义颜色取色会话（settings_color.cpp）
    DependentsDisableConfirm dependentsDisableConfirm;  // 被依赖插件的禁用确认（settings_plugin_table.cpp）
    UpdateStatus updateStatus;                     // 软件更新状态区（settings_update.cpp）
    bool updateListWarned = false;                 // update_status_list 格式错误只记一次 WARN，恢复后复位

    // ---- 脚本即时启停 / 重新加载的等待状态（不走 ApplyPhase：脚本不进「应用」事务） ----
    // 同一时间只处理一个脚本操作（控件置灰）；脚本运行时处理完会更新 plugin_children_list，
    // 宿主随后发 lists.changed(list=plugin_children_list)，那时清等待并刷新。等不到时按
    // 5 秒超时兜底——运行时没加载 / 事件被丢 / 脚本列表没有变化都可能等不到通知。
    std::string scriptToggleId;   // 正在启停的脚本 id；空 = 没有进行中的启停
    bool scriptToggleTarget = false;  // 启停目标（true = 启用）
    bool scriptReloading = false;     // 正在等待全部脚本重新加载
    std::chrono::steady_clock::time_point scriptWaitDeadline;  // 脚本操作的超时时刻

    bool configUnavailable = false;    // 读不到 config_list（老宿主 / 列表服务缺失 / JSON 坏了）
    std::string configUnavailableReason;  // 降级原因文本，直接显示在配置区顶部
    bool registryUnavailable = false;  // 宿主没提供 shot.host.plugin_registry（老宿主）

    std::string statusText;  // 操作条右侧的状态文本
    Tone statusTone = Tone::Normal;

    // ---- 事件驱动提交的状态机（settings_apply.cpp） ----
    ApplyPhase applyPhase = ApplyPhase::Idle;
    std::chrono::steady_clock::time_point waitDeadline;
    std::string pendingTag;                       // 本次 lists.update/commit 的 tag（回显匹配）
    std::uint64_t nextTag = 0;                    // 自增序号：同一插件实例内唯一
    std::vector<PendingConfigChange> pendingChanges;  // 等 lists.updated 时用来回填基线
    int applyConfigTotal = 0;                     // 本次提交的配置项数
    int applyConfigApplied = 0;                   // 宿主确认成功的项数
    int applyConfigRejected = 0;                  // 被拒绝的项数
    bool applySaveFailed = false;                 // commit 失败/超时：值可能生效但没落盘
    int applyPluginChanged = 0;                   // 已登记的插件启停数
    int applyPluginRejected = 0;                  // 被注册表拒绝的启停数

    // ---- 模型刷新（settings_model.cpp） ----
    void refresh();
    void refreshConfig();
    void refreshPlugins();
    /** @brief 读 plugin_children_list 重建 Impl::scripts（只解析，不重建树；调用方随后重建）。 */
    void refreshScripts();
    /**
     * @brief 重读 update_status_list 并刷新 Impl::updateStatus（只解析，不碰配置/插件模型）。
     *
     * 只在 refresh() / onListsChanged(update_status_list) 时调用，绝不在渲染循环里读 JSON。
     * 列表读不到、被清空、不是合法 JSON 数组或没有合法条目时 available=false，区块随之
     * 消失；配置区与未应用的本地编辑完全不受影响。格式错误最多记一次中文 WARN，
     * 解析恢复成功后复位，避免坏快照反复到来时刷日志。
     *
     * @note 只允许 UI 线程调用。
     */
    void refreshUpdateStatus();
    bool hasPendingChanges() const;
    bool hasPendingConfigChanges() const;
    bool hasPendingPluginChanges() const;

    /**
     * @brief 把 config_list 的 JSON 文本解析成分组模型（纯函数，不做 I/O）。
     * @param[in]  text config_list 的 JSON 数组文本。
     * @param[out] out  解析结果；缺 owner/id 的条目跳过，未知 kind 保留给渲染层显示"不支持"。
     * @return true = 是合法 JSON 数组；false = 空串 / 语法错误 / 不是数组（out 已清空）。
     */
    static bool parseConfigListJson(std::string_view text, std::vector<ProviderSection>& out);

    /**
     * @brief 把上次模型里"用户改过 / 被拒绝过"的本地状态合并回新模型。
     *
     * 刷新时不能丢掉尚未应用的编辑（宿主在任意时刻可能发 lists.changed / config.applied）；
     * 基线用新模型从 config_list 读到的最新值，本地编辑缓冲与错误标记从旧模型搬过来。
     *
     * @param[in]     previous 刷新前的模型（可含 removed 节）。
     * @param[in,out] sections 刚由 config_list 重建的模型。
     */
    static void mergeDirtyValues(const std::vector<ProviderSection>& previous,
                                 std::vector<ProviderSection>& sections);

    /**
     * @brief 把 plugin_children_list 的 JSON 文本解析成 ScriptRow 模型（纯函数，不做 I/O）。
     *
     * 坏条目单独跳过（缺 id / 不是对象），不让一条脏数据毁掉整个脚本子组；列表本身不是
     * 合法 JSON 数组时返回 false 并清空 out（调用方按"暂时没有脚本数据"降级）。
     *
     * @param[in]  text plugin_children_list 的 JSON 数组文本。
     * @param[out] out  解析结果，保持列表顺序（运行时按脚本 id 升序发布）。
     * @return true = 是合法 JSON 数组；false = 空串 / 语法错误 / 不是数组。
     */
    static bool parseScriptListJson(std::string_view text, std::vector<ScriptRow>& out);

    /**
     * @brief 把 update_status_list 的 JSON 文本解析成 UpdateStatus（纯函数，不做 I/O）。
     *
     * 数组里优先取 id == "status" 的对象，没有时退回第一个对象；非对象条目跳过。
     * 字段缺失或类型不对按默认值（state 缺省 idle、action 缺省 none、数值缺省 0 等）；
     * 只有对象里一个合法条目都没有时 out.available 保持 false。
     *
     * @param[in]  text update_status_list 的 JSON 数组文本；空串 = 没有快照（不是错误）。
     * @param[out] out  解析结果；空串/合法数组但没有对象时 available=false。
     * @return true = 空串或合法 JSON 数组；false = 非空且语法错误 / 不是数组（out 已清空）。
     */
    static bool parseUpdateStatusJson(std::string_view text, UpdateStatus& out);

    /**
     * @brief 用当前 plugins + scripts 重建 pluginTree（pipeline → 能力小节/脚本子组 + 公共插件）。
     *
     * 原生插件规则（设计稿 §2，数据来自 plugin_list 的 role/consumes/interfaces）：
     *   1. 一级组 = role == "pipeline_host" 的行，顺序 = 插件加载顺序；
     *   2. 每组的 sections = consumes 去重保序，providers = 其它行里 interfaces 含该接口的；
     *   3. role == "script_host" 的行不作为任何小节的提供者，固定在「公共插件」一行；
     *   4. 同一插件在同一条 pipeline 组内只出现一次（第一个命中的小节）；
     *   5. 被多条 pipeline 命中的提供者记录到 sharedPluginIds（渲染加「共享」标记）；
     *   6. 公共插件 = 不是 pipeline 节点、也不在任何小节的其余行（含 script_host 本体）；
     *   7. 没有 pipeline_host 行时 available=false，渲染回落平铺表。
     *
     * 脚本子组规则（设计稿 §2 规则 6，数据来自 plugin_children_list 的 provides/scope）：
     *   1. provides 命中某 pipeline 的能力小节接口 → 该小节末尾的脚本子组；同一 pipeline
     *      组内只放第一个命中的小节（组内去重）；
     *   2. 纯动作脚本（provides 为空）且 scope == 某 pipeline id → 该 pipeline 组末尾子组；
     *   3. 其余（无 scope / 无匹配）→ 公共插件区末尾子组；
     *   4. 同一脚本出现在多条 pipeline 里 → sharedScriptIds（渲染「共享」）。
     *
     * 树里存的是 PluginRow* / ScriptRow*，刷新模型后必须整棵重建，不能跨刷新持有。
     */
    void rebuildPluginTree();

    /** @brief pipeline 组是否展开（缺省展开；用户折叠过的状态按插件 id 记在 Impl 里）。 */
    bool isPipelineExpanded(const std::string& pluginId) const;

    /** @brief 一个提供者是否被多条 pipeline 命中（渲染灰字「共享」标记）。 */
    bool isSharedPlugin(const std::string& pluginId) const;

    /** @brief 一个脚本是否出现在多条 pipeline 里（渲染灰字「共享」标记）。 */
    bool isSharedScript(const std::string& scriptId) const;

    /** @brief 按脚本 id 找 ScriptRow；找不到返回 nullptr（脚本被删除/重命名时可能发生）。 */
    ScriptRow* findScriptRow(const std::string& scriptId);

    /** @brief 是否有进行中的脚本启停/重新加载（期间脚本控件置灰并显示「处理中…」）。 */
    bool isScriptWaitActive() const;

    /** @brief 按 owner + id 找配置项；找不到返回 nullptr。 */
    ConfigItem* findConfigItem(const std::string& owner, const std::string& key);

    /** @brief 找本次提交里 (owner, id) 的提交值；结果匹配基线时用，找不到返回 nullptr。 */
    const std::string* findPendingChangeValue(const std::string& owner,
                                              const std::string& key) const;

    // ---- 多语言（settings_form.cpp 定义；i18n 为空时安静降级） ----
    /**
     * @brief 查设置页自己的文案。
     * @param[in] key      文案 key（settings_ui.*）。
     * @param[in] fallback 查不到时的中文原文；i18n 为空时直接返回它。
     * @return 当前语言文本；跨语言切换后失效，不要长期持有。
     */
    const char* tr(const char* key, const char* fallback) const;

    /**
     * @brief 把 config_list 里的 label/tooltip/ENUM 选项解析成当前语言文本。
     * @param[in] owner     贡献方 id（core 或插件 id）。
     * @param[in] textOrKey key 或字面量。
     * @return 当前语言文本；i18n 为空或查不到时原样返回 textOrKey。
     */
    const char* resolve(const char* owner, const char* textOrKey) const;

    /**
     * @brief 取译文并按 printf 格式化；译文与内置 fallback 的转换说明符不一致时退回 fallback。
     *
     * 为什么需要这一层：语言包是用户/第三方可编辑的，把 tr() 的结果直接交给 vsnprintf，
     * 只要译文多一个 `%s`、少一个 `%d` 或者写了 `%n`，就是 UB（`%n` 会往栈上写地址）。
     * 所以先按 samePrintfFormat 做纯字符校验，不一致就退回可信的中文 fallback 并记 WARN。
     *
     * @param[in] key            文案 key（settings_ui.*）。
     * @param[in] fallbackFormat 内置中文格式串，**必须与后面的实参一一对应**。
     * @param[in] ...            格式实参。
     * @return 拼好的文本；格式化失败时返回空串（调用方按空提示处理）。
     * @note 校验只能保证"译文与 fallback 一致"，纠正不了 fallback 本身的错误；新增调用点
     *       时请确认 fallbackFormat 的转换说明符与实参类型匹配。
     */
    std::string trFormat(const char* key, const char* fallbackFormat, ...) const;

    // ---- 渲染（settings_panel.cpp 的顶层框架 + settings_form.cpp / settings_plugin_table.cpp） ----
    void render();
    void renderActionBar();
    /**
     * @brief 画「常规」页签顶部的「软件更新」区块（标题 / 版本 / 上次检查 / 状态 / 按钮）。
     *
     * 只在 Impl::updateStatus.available 为 true 时绘制；否则直接返回，不占任何布局。
     * 按钮只发布空负载的 update.check / update.action，不直接调用 auto_update、不发
     * lists.update/commit、不碰配置编辑缓冲；事件总线不可用时点击只记 WARN，界面不崩。
     * 换行/格式化都只在渲染层做，不改变模型。
     */
    void renderUpdateSection();
    void renderConfigSections();
    void renderProviderSection(ProviderSection& section);
    void renderConfigItem(ConfigItem& item, const std::string& owner);
    bool renderItemControl(ConfigItem& item, const std::string& owner);
    /**
     * @brief 画一批配置项的两列表格（列头 + 逐项控件 + 「恢复默认」/脏值/错误标记）。
     *
     * 普通提供者节与脚本分组共用：列宽、按钮、脏值/错误标记的渲染只有一份，保证「按脚本
     * 分组」不改变任何配置项的编辑/提交行为（配置项仍按 owner + 配置键走原有读写逻辑）。
     *
     * @param[in] owner 提供者 id（config_list 的 owner，用于 label/tooltip 的 i18n 解析）。
     * @param[in] items 要画的配置项；空列表不画表（调用方已做空节提示）。
     */
    void renderConfigItemsTable(const std::string& owner,
                                const std::vector<ConfigItem*>& items);
    /**
     * @brief 判断一个配置节是否由脚本运行时宿主（metadata role == "script_host"）贡献。
     *
     * 按 **role** 取运行时宿主的 id、不写死 "script.host"：脚本运行时是通用角色，以后接
     * python / wasm 运行时宿主时同一套分组逻辑可直接复用。取 id 的优先级：
     *   1. 「插件」页分组树已认定的 `PluginTree::scriptHost` 本体行；
     *   2. 插件清单里 `role == "script_host"` 且 id 等于 section.id 的行（本体行可能因
     *      刷新顺序还没进树）；
     *   3. 兜底 `section.id == "script.host"`：这是脚本运行时贡献 config_list 的固定
     *      owner（协议身份，不是某个插件实现的硬编码），`plugin_list` 读不到 / `role`
     *      字段缺失（老宿主）时靠它仍然能把配置分组。
     *
     * @param[in] section 配置提供者节。
     * @return true = 该节的配置项应按脚本分组渲染。
     */
    bool isScriptHostConfigSection(const ProviderSection& section) const;
    /**
     * @brief 取配置项所属脚本的显示名：`Impl::scripts` 里的 name → 脚本 id。
     *
     * 脚本未加载 / plugin_children_list 暂时读不到（运行时被禁用/卸载、列表还没发回来）
     * 时安静回退成 id：分组标题必须照常显示，不能因为拿不到名字就丢组或崩溃。
     *
     * @param[in] scriptId 配置键第一个 '/' 前的脚本 id（非空）。
     * @return 显示名；脚本不在当前列表里时返回 scriptId 本身。
     */
    std::string scriptDisplayNameForConfig(const std::string& scriptId) const;
    /**
     * @brief 把脚本运行时的配置项按 `<脚本 id>/<配置键>` 的脚本 id 前缀分组。
     *
     * 保持 config_list 原有顺序：**连续**同 id 的条目归一组（运行时按脚本 id 发布配置项，
     * 正常每组连续）；键里没有 '/' 的条目（运行时自身的全局配置）统一收进最前面的
     * scriptId 为空的那一组。分组只产出指针视图，不复制/不改写任何配置值。
     *
     * @param[in] section 脚本运行时的配置节（items 非空，由调用方保证）。
     * @return 分组视图；items 指向 section.items，调用方保证 section 在本帧存活。
     */
    static std::vector<ScriptConfigGroup> groupScriptConfigItems(ProviderSection& section);
    /**
     * @brief 画脚本运行时的配置节：运行时全局组（如有）+ 每个脚本一组。
     *
     * 每组 = 标题行（脚本显示名 + 灰字脚本 id / 运行时兜底标题）+ 分隔线 + 现有两列配置表。
     * 标题行只做展示，不参与配置读写；组内条目仍走 renderConfigItem → 原有控件、脏值、
     * 错误标红与「恢复默认」逻辑完全不变。
     *
     * @param[in] section 脚本运行时的配置节（items 非空；removed 的置灰由调用方负责）。
     */
    void renderScriptHostConfigGroups(ProviderSection& section);
    /**
     * @brief 画「插件」页签：注册表不可用/没有插件时的降级文本 + 插件管理表。
     *
     * 拆成独立页签后，插件管理不再是配置流中的一节：可用性降级只影响本页，
     * 不会把「常规」页的配置区一起挤掉（反过来也一样）。
     */
    void renderPluginPage();
    /**
     * @brief 画插件管理表的外壳（标题 + 4 列表格 + 表头），内容按树可用性分派。
     *
     * 树可用（至少一条 pipeline_host）时画 pipeline → 能力小节 → 提供者 + 公共插件；
     * 否则保持老行为：平铺列表（老宿主 / 没有流水线插件时位置不变）。
     */
    void renderPluginTable();
    /** @brief 树内容：每组组头（可折叠）+ 非空能力小节 + 公共插件区。 */
    void renderPluginTreeContent();
    /** @brief 平铺内容：老宿主 / 没有 pipeline_host 时的兼容渲染。 */
    void renderFlatPluginContent();
    /** @brief 画一条 pipeline 组：组头行 + 展开时的能力小节与提供者。 */
    void renderPipelineGroup(PluginPipelineGroup& group);
    /** @brief 画 pipeline 组头行（勾选 / 展开箭头 + 名称(id) + N 个阶段插件 / 版本 / 状态）。 */
    void renderPipelineHeaderRow(PluginPipelineGroup& group);
    /** @brief 画能力小节标题行（缩进；标题 = 接口 id 的 i18n 显示名，未知接口显示 id）。 */
    void renderPluginSectionTitle(const PluginCapabilitySection& section);
    /** @brief 画「公共插件」区标题行（固定在一级组最后）。 */
    void renderPublicPluginsTitle();
    /** @brief 画「脚本插件（script.host）」子组标题行（能力小节 / pipeline 组 / 公共区共用）。 */
    void renderScriptGroupTitle(int indentLevel);
    /** @brief 画公共插件区末尾的脚本子组（运行时未加载时画「运行时未加载」占位行）。 */
    void renderPublicScriptSubgroup();
    /**
     * @brief 画一行脚本子项（缩进；勾选即时生效，不走「应用」）。
     * @param[in,out] script      脚本行；勾选只发布即时启停事件，不改模型（等列表刷新回填）。
     * @param[in]     indentLevel 缩进层级（能力小节子组 / pipeline 动作子组 / 公共子组）。
     * @param[in]     shared      true = 该脚本出现在多条 pipeline 里，名称后加「共享」。
     */
    void renderScriptRow(ScriptRow& script, int indentLevel, bool shared);
    /** @brief 脚本行第 1 列：即时启停勾选（等待/处理中置灰）。 */
    void renderScriptEnabledCell(ScriptRow& script);
    /** @brief 脚本行第 4 列：状态（已运行/已禁用/加载中/加载失败+reason tooltip）+「重新加载」。 */
    void renderScriptStatusCell(ScriptRow& script);
    /** @brief 占位行（没有可勾选的子项，如「运行时未加载」）：第 2 列缩进灰字。 */
    void renderScriptPlaceholderRow(int indentLevel, const char* text);
    /**
     * @brief 脚本运行时本体行第 4 列的附加信息：「N 个脚本（M 个加载失败）」/「运行时未加载」。
     *
     * 只在 role == "script_host" 的本体行调用；计数来自 Impl::scripts 快照。能不能用脚本
     * 子组由传进来的本体行状态决定（不依赖树是否可用），平铺回落模式下提示也准确。
     *
     * @param[in] row 脚本运行时本体的插件行（调用方保证 role == "script_host"）。
     */
    void renderScriptHostSummary(const PluginRow& row) const;
    /**
     * @brief 画一行普通插件（公共插件 / 能力小节下的提供者）。
     * @param[in,out] row         插件行；勾选只改这一行的 enabledPending。
     * @param[in]     indentLevel 缩进层级（0 = 一级行，2 = 能力小节下的提供者）。
     * @param[in]     shared      true = 该提供者被多条 pipeline 命中，名称后加「共享」。
     */
    void renderPluginRow(PluginRow& row, int indentLevel, bool shared);
    /** @brief 第 1 列：启用勾选（入口置灰；有 dependents 时先弹禁用确认）。 */
    void renderPluginEnabledCell(PluginRow& row);
    /** @brief 第 3 列：版本。 */
    void renderPluginVersionCell(PluginRow& row);
    /** @brief 第 4 列：状态 + 拒绝/失败原因。 */
    void renderPluginStatusCell(PluginRow& row);
    /**
     * @brief 接口 id 的显示名：settings_ui.iface.<接口 id> 译文 → 接口 id 原文。
     * @param[in] interfaceId 接口 id（如 shot.image_processor）。
     */
    std::string interfaceDisplayName(const std::string& interfaceId) const;

    // ---- 被依赖插件的禁用确认（settings_plugin_table.cpp） ----
    /**
     * @brief 画"禁用被依赖的插件"的确认弹窗；没有进行中的会话时只做一次空查询。
     *
     * 和热键 / 取色弹窗一样在 render() 里每帧调用：会话可能在插件行的渲染路径之外
     * 继续存在（表格刷新、窗口隐藏），弹窗必须始终能被画出来或关掉。
     */
    void renderDependentsDisablePopup();

    /**
     * @brief 开始一次禁用确认：记录刚被勾掉的插件 id，弹窗里列出它的依赖者。
     * @param[in] pluginId 被用户勾掉的插件 id（plugin_list 的 dependents 非空）。
     */
    void beginDependentsDisable(const std::string& pluginId);

    /**
     * @brief 「一并禁用」：关闭弹窗并保持该行未勾选。
     *
     * 真正禁用（先目标、再它消费的子插件）由宿主在「应用」时完成，设置页不在这里发请求。
     */
    void confirmDependentsDisable();

    /**
     * @brief 「回退」/ Esc：恢复该行勾选并关闭会话，不产生任何启停请求。
     *
     * 目标行已被刷新掉（插件被卸载）时没有可恢复的行，只结束会话。
     */
    void cancelDependentsDisable();

    /** @brief 是否有进行中的禁用确认（窗口层据此让 Esc 先回退确认而不是隐藏窗口）。 */
    bool isConfirmingDependentsDisable() const;

    /** @brief 按插件 id 找插件管理表的行；找不到返回 nullptr。 */
    PluginRow* findPluginRow(const std::string& pluginId);

    /**
     * @brief 解析一个插件行的显示名：plugin.name 译文 → metadata name → id。
     * @param[in] row 插件行。
     * @return 当前语言下的显示名；与表格的兜底顺序一致。
     */
    std::string pluginDisplayName(const PluginRow& row) const;

    /**
     * @brief 按插件 id 取显示名；该 id 不在当前表格里时原样返回 id。
     * @param[in] pluginId 插件 id（plugin_list 的 dependents 元素）。
     */
    std::string displayNameForPluginId(const std::string& pluginId) const;

    /**
     * @brief 把依赖者 id 列表拼成正文里的显示名列表（最多 5 个，超出时加"等"）。
     * @param[in] dependents 依赖者插件 id 列表。
     * @return 如 "A、B、C" / "A、B、C、D、E 等"；分隔符与"等"本身也走 i18n。
     */
    std::string describeDependents(const std::vector<std::string>& dependents) const;

    // ---- 热键录入控件（settings_hotkey.cpp） ----
    /**
     * @brief 画热键录入的模态弹窗；没有进行中的会话时只做一次空查询。
     *
     * 在 render() 里每帧调用一次：录入会话可能在配置行的渲染路径之外被刷新/取消，
     * 弹窗必须始终能被画出来、被取消。
     */
    void renderHotkeyCapturePopup();

    /**
     * @brief 画一行热键控件：当前组合键 + 「录入…」按钮（值由弹窗写回，本函数不改值）。
     * @param[in,out] item  配置项；只读 value，不写。
     * @param[in]     owner 该配置项的提供者 id（config_list 的 owner）。
     */
    void renderHotkeyControl(ConfigItem& item, const std::string& owner);

    /**
     * @brief 开始录入：记录目标项并发布 `hotkey.suspend`（让 hotkey 插件撤掉全局注册）。
     * @param[in] owner 目标配置项的提供者 id。
     * @param[in] key   目标配置项的配置键。
     */
    void beginHotkeyCapture(const std::string& owner, const std::string& key);

    /** @brief 结束录入并发布 `hotkey.resume`（重复调用是空操作）。 */
    void endHotkeyCapture();

    /**
     * @brief 判断一个描述符是不是"热键组合"（STRING + options == "hotkey"）。
     * @param[in] desc 配置项声明。
     * @return true = 应该渲染录入控件而不是普通文本框。
     */
    static bool isHotkeyDesc(const ConfigDesc& desc);

    /**
     * @brief 扫描本帧按下的键，凑一个可写进配置的组合键。
     *
     * 主键范围与 hotkey_binding.h 的语法一致：A-Z、0-9、F1..F12、PrintScreen（小键盘数字按数字算）；
     * 修饰键从 ImGuiIO 的当前状态取，规范化顺序固定为 Ctrl/Alt/Shift/Win。
     *
     * @param[out] label       成功时写入规范化文本（如 "Ctrl+Alt+S"）。
     * @param[out] hasModifier 成功时表示是否带修饰键（裸键允许，但需要提示会拦截输入）。
     * @param[out] unsupported 本帧按了不支持的键（不是修饰键、也不是可录入的主键）。
     * @return true = 得到一个可录入的组合；false = 本帧没有可用按键。
     */
    static bool scanHotkeyPress(std::string& label, bool& hasModifier, bool& unsupported);

    // ---- 颜色控件（settings_color.cpp） ----
    /**
     * @brief 画一行颜色控件：预设色块 + 「自定义…」+ `#RRGGBB` 输入框。
     *
     * 所有改动只写本地编辑缓冲（item.value / item.colorHex），提交仍归「应用」流程。
     *
     * @param[in,out] item  配置项；只读 desc，读写 value / colorHex。
     * @param[in]     owner 该配置项的提供者 id（给取色会话记录目标用）。
     * @return true = 这一帧改了值。
     */
    bool renderColorControl(ConfigItem& item, const std::string& owner);

    /**
     * @brief 画"自定义颜色"取色弹窗；没有进行中的会话时只做一次空查询。
     *
     * 和热键弹窗一样在 render() 里每帧调用：目标行可能因为滚动 / 列表刷新而不再
     * 渲染，但取色会话必须始终能关闭。
     */
    void renderColorCustomPopup();

    /**
     * @brief 开始一次自定义取色：记录目标项与打开时的值，下一帧弹取色窗。
     * @param[in] owner 目标配置项的提供者 id。
     * @param[in] key   目标配置项的配置键。
     */
    void beginColorCustom(const std::string& owner, const std::string& key);

    /**
     * @brief 结束取色会话；revert = true 时把值回滚到打开弹窗时。
     * @param[in] revert true = 取消（回滚实时预览）。
     */
    void endColorCustom(bool revert);

    /**
     * @brief 判断一个描述符是不是"预设色块 + 自定义取色"颜色控件（STRING + options 以 '#' 开头）。
     * @param[in] desc 配置项声明。
     * @return true = 应该渲染颜色控件而不是普通文本框。
     */
    static bool isColorStringDesc(const ConfigDesc& desc);

    /**
     * @brief 解析颜色控件的值：严格的 `#RRGGBB`（大小写不敏感）→ 0..1 RGB。
     * @param[in]  text 配置值。
     * @param[out] out  成功时写入 RGB，失败时写黑色。
     * @return true = 格式合法。
     */
    static bool parseRgbColorValue(std::string_view text, float out[3]);

    /**
     * @brief 把 0..1 RGB 写成规范化的大写 `#RRGGBB`。
     * @param[in] color RGB，越界分量会被 clamp。
     * @return `#RRGGBB` 文本。
     */
    static std::string formatRgbHex(const float color[3]);

    // ---- 提交与事件（settings_apply.cpp） ----
    void apply();
    void cancel();
    void restoreDefaults();
    void onConfigApplied();
    void onPluginsChanged(std::string_view payload);
    void onListsChanged(std::string_view payload);
    void onListsUpdated(std::string_view payload);
    void setStatus(Tone tone, std::string text);
    void checkWaitTimeout();

    // ---- 脚本即时启停 / 重新加载（settings_apply.cpp；不进 ApplyPhase，不占「应用」） ----
    /**
     * @brief 即时启用/禁用一个脚本：发布 plugin_children.set_enabled 并进入等待状态。
     *
     * 脚本是运行时托管的子项，不走宿主的 plugin_registry/「应用」事务：勾选立刻发事件，
     * 运行时处理完会更新 plugin_children_list，宿主随后发 lists.changed 回来。等待期间
     * 脚本控件置灰（同一时间只处理一个操作），操作条显示提示；失败只影响状态条与日志。
     *
     * @param[in] script  目标脚本（只读 id/name；不改脚本字段，等列表刷新回填状态）。
     * @param[in] enabled 目标状态（true = 启用）。
     */
    void setScriptEnabled(ScriptRow& script, bool enabled);

    /** @brief 请求全部脚本重新加载：发布 script_host.reload（空负载）并进入等待状态。 */
    void requestScriptReload();

    /**
     * @brief 收到 plugin_children_list 变化后清掉等待状态并更新操作条。
     *
     * 启停成功判据：目标脚本仍存在且 enabled == 目标值（列表是运行时的事实来源）；
     * 还没变就继续等（可能是别的脚本触发的列表变化），等不到由超时兜底。
     * 重新加载没有逐项结果：收到列表变化即视为完成（仍失败的脚本会继续显示失败原因）。
     */
    void finishScriptWait();

    /** @brief 每帧检查脚本等待超时（运行时没确认时别让脚本控件永远置灰）。 */
    void checkScriptWaitTimeout();

    /** @brief 脚本运行时被禁用/卸载：取消进行中的脚本操作并提示（等不来列表变化了）。 */
    void cancelScriptWaitForRuntimeGone();

    /** @brief 是否有进行中的提交（任一等待阶段）。 */
    bool isBusy() const;

    /** @brief 操作条在"应用中…"时显示的阶段文本。 */
    std::string busyText() const;

    // 状态机的分段（与 apply() 一起构成一次完整提交）。
    void beginApplyConfig();    // 收集脏项 → 发 lists.update → 等 lists.updated
    void beginApplyCommit();    // lists.updated 处理完 → 发 lists.commit → 等 config.applied
    void finishApplyConfig();   // 配置阶段收尾：刷新配置区 → 有启停要登记就继续，否则报告结果
    void beginApplyPlugins();   // 登记 set_enabled → 等 plugins.changed
    void resetApplyState();     // 回到 Idle（不动本次提交的计数器，报告还要用）
    void reportApplyResult();   // 按本次提交的计数器写操作条状态 + 记一条日志

    /**
     * @brief 用 shot::EventBus 发一条事件（老宿主没有总线时返回 false）。
     * @param[in] host    宿主服务表，可为 nullptr。
     * @param[in] topic   事件主题。
     * @param[in] payload JSON 文本负载。
     * @return true = 已入队；false = 总线不可用 / 队列满 / 负载超限。
     */
    static bool publishEvent(const ShotHostServices* host, const char* topic,
                             std::string_view payload);

    /**
     * @brief 用空负载发布一条更新事件（update.check / update.action）。
     *
     * 只依赖事件总线，不直接调用 auto_update，也不改本地 UpdateStatus：状态以 auto_update
     * 随后更新的快照（lists.changed → refreshUpdateStatus）为准，点击后不假定成功。
     *
     * @param[in] topic 事件主题（kUpdateCheckTopic / kUpdateActionTopic）。
     * @return true = 已入队；false = 宿主没有事件总线 / 队列满（已记中文 WARN）。
     */
    bool publishUpdateEvent(const char* topic);

    // ---- 跨 .cpp 共用的纯值小工具（无状态 → 静态成员；定义在 settings_model.cpp） ----
    static bool parseBoolValue(std::string_view text);
    static int parseIntValue(std::string_view text, int fallback);
    static double parseDoubleValue(std::string_view text, double fallback);
    static std::string formatIntValue(int value);
    static std::string formatDoubleValue(double value);
    static bool parseColorValue(std::string_view text, float out[4]);
    static std::string formatColorHex(const float color[4]);
    static std::vector<std::string> splitOptions(std::string_view options);
    static std::string defaultValueFor(const ConfigDesc& desc);
    static void syncColorHex(ConfigItem& item);

    /**
     * @brief 判断一个 PATH 配置项的"浏览…"该弹文件还是目录对话框。
     *
     * 先看描述符的 options 约定（"directory"/"dir"/"folder" 或 "file"）；没声明时返回
     * PathPicker::Auto，由调用方按当前值是否为已存在目录推断。
     * @param[in] desc 配置项声明。
     * @return 对话框类型；ENUM 的候选列表同样放在 options 里，但只有 PATH 会调用本函数。
     */
    static PathPicker pathPickerFor(const ConfigDesc& desc);
};

}  // namespace settings_ui
