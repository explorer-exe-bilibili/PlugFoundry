// ============================================================================
//  script_host/include/script_metadata.h —— 脚本包 metadata.json 的解析结果
//
//  一个脚本 = scripts/<目录>/metadata.json + main.lua：
//    metadata.json 描述"这个脚本是谁、提供什么能力、归哪条流水线、有哪些配置项"，
//    main.lua      是 Lua 实现（可选 process(img) / on_load / on_unload + host.* API）。
//
//  解析只做"读文件 + 校验"，不碰 Lua、不碰事件总线：坏 metadata 由调用方决定
//  记 WARN 并把脚本标记 failed（错误隔离），解析函数本身不抛异常。
// ============================================================================

#pragma once

#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace script_host {

/**
 * @brief 脚本配置项的种类，与契约里的 SHOT_CONFIG_KIND_* 一一对应。
 */
enum class ScriptConfigKind {
    Bool,   /**< 布尔：值用 "0"/"1" 表达 */
    Int,    /**< 整数：十进制字符串 */
    Float,  /**< 浮点：十进制字符串 */
    String, /**< 任意文本 */
    Enum,   /**< 枚举：候选项在 options（"a|b|c"） */
    Path,   /**< 路径：options 为 "directory"/"file" */
};

/**
 * @brief 脚本 metadata 里声明的一个配置项。
 *
 * @note `enabled` 不在这里：它是运行时对每个脚本统一加的开关（见 ScriptMetadata 的
 *       enabled* 字段），避免脚本作者忘了声明或写成非 BOOL 类型。
 */
struct ScriptConfigItem {
    std::string key;          /**< 配置键，脚本内唯一；host.settings 用它读写 */
    std::string label;        /**< 界面显示名（metadata 原文；可被脚本 i18n 覆盖） */
    std::string defaultValue; /**< 默认值（一律字符串表达；空串是合法默认值） */
    std::string options;      /**< ENUM 的 "a|b|c" / PATH 的 "directory"/"file" */
    std::string tooltip;      /**< 悬停提示；空串 = 没有 */
    ScriptConfigKind kind = ScriptConfigKind::String; /**< 值种类 */
    double min = 0.0;         /**< INT/FLOAT 下界（其它种类忽略） */
    double max = 0.0;         /**< INT/FLOAT 上界（其它种类忽略） */
    double step = 0.0;        /**< INT/FLOAT 步长（其它种类忽略） */
};

/**
 * @brief 一个脚本包的完整声明（metadata.json 的解析结果）。
 */
struct ScriptMetadata {
    int schema = 1;                  /**< metadata 格式版本；v1 只认 1 */
    std::string id;                  /**< 脚本 id；命令行/配置键/列表条目的唯一标识 */
    std::string name;                /**< 显示名；缺省 = id */
    std::string description;         /**< 描述；可为空 */
    std::string version;             /**< 脚本版本；缺省 "0.0.0" */
    std::string scope;               /**< 归属的 pipeline id（UI 分组用）；空 = 公共脚本 */
    std::vector<std::string> provides; /**< 提供的能力接口 id；v1 只支持 shot.image_processor */
    int order = 1000;                /**< processor 链顺序：小的先跑 */
    bool enabledByDefault = true;    /**< metadata.config 里 enabled 的 default；缺省启用 */
    std::string enabledLabel;        /**< enabled 配置项的显示名（缺省 "enabled"） */
    std::string enabledTooltip;      /**< enabled 配置项的悬停提示（可为空） */
    std::vector<ScriptConfigItem> config; /**< 其它配置项（不含 enabled） */
    nlohmann::json i18n;             /**< 可选语言表：{ "<tag>": { "<key>": "文本" } } */
    std::string folderPath;          /**< 脚本目录的绝对路径 */
    std::string mainLuaPath;         /**< main.lua 的绝对路径 */

    /**
     * @brief 解析 scripts/<目录>/metadata.json。
     *
     * 只读文件、不碰 Lua；文件缺失/坏 JSON/字段非法都通过 error 返回，本函数不抛
     * 异常。`id` 缺失时退回目录名（方便"先写脚本后补 metadata"），但 id 含非法字符
     * 时视为失败——id 会进配置键、列表条目与 Lua 前缀，不能带分隔符。
     *
     * @param[in]  folderPath 脚本目录的绝对路径。
     * @param[in]  folderId   目录名（id 缺省值）。
     * @param[out] out        解析结果；成功时填好。
     * @param[out] error      失败时写入中文原因。
     * @return true = 解析成功；false = 文件缺失/坏 JSON/字段非法。
     */
    static bool parseFromFile(const std::string& folderPath, const std::string& folderId,
                              ScriptMetadata& out, std::string& error);

    /**
     * @brief 判断脚本是否声明提供某个能力接口。
     * @param[in] interfaceId 能力接口 id，如 "shot.image_processor"。
     * @return true = provides 数组里包含它。
     */
    bool providesInterface(const char* interfaceId) const;
};

/**
 * @brief 把配置种类转成契约里的 SHOT_CONFIG_KIND_* 数值。
 * @param[in] kind 脚本配置种类。
 * @return SHOT_CONFIG_KIND_* 之一（与 include/plugin_api/configurable.h 一致）。
 */
std::uint32_t toContractKind(ScriptConfigKind kind);

/**
 * @brief 把 metadata 里的 type 文本转成配置种类（"string"/"bool"/"int"/"float"…）。
 *
 * 不认识的类型返回 String 并置 recognized=false，调用方据此打 WARN。
 *
 * @param[in]  text       metadata 里的类型名（大小写不敏感）。
 * @param[out] recognized 是否认识这个类型。
 * @return 对应的配置种类；不认识时返回 String。
 */
ScriptConfigKind configKindFromText(const std::string& text, bool& recognized);

}  // namespace script_host
