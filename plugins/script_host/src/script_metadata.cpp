// script_metadata.cpp —— 脚本 metadata.json 的读取与校验。
//
// 只做"文件 → ScriptMetadata"这一段，不碰 Lua/日志/宿主服务：坏数据通过
// error 返回，由管理器决定记 WARN 还是把脚本标 failed（错误隔离）。
//
// metadata 形状见 build/design/script-host-v1.md §2；未知字段一律安静忽略
// （前向兼容：将来加字段时老运行时不应该拒绝新脚本包）。

#include "script_metadata.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <fstream>
#include <limits>
#include <set>
#include <sstream>
#include <string>
#include <system_error>
#include <utility>

#include "plugin_api/configurable.h"
#include "script_paths.h"

namespace script_host {

namespace {

/** @brief metadata.json 的大小上限：脚本声明是配置，不该带几 MB 的注释。 */
constexpr std::uintmax_t kMaxMetadataBytes = 1024ull * 1024;

/** @brief 脚本 id / 配置键允许的字符（会进配置键、列表条目与 Lua 前缀）。 */
bool isSafeKeyChar(char c) {
    const bool alpha = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
    const bool digit = c >= '0' && c <= '9';
    return alpha || digit || c == '_' || c == '-' || c == '.';
}

/**
 * @brief 校验 key（脚本 id / 配置键）是否可以直接用作标识符。
 *
 * 不允许路径分隔符与空白：脚本 id 会出现在 `script.host/<脚本 id>/<配置键>` 这种
 * 配置键里，带 '/' 会破坏键的解析；配置键会出现在 Lua 表键与列表条目里。
 * @param[in] key 待校验文本。
 * @return true = 非空、只含 [A-Za-z0-9_.-]、长度不超过 64。
 */
bool isSafeKey(const std::string& key) {
    if (key.empty() || key.size() > 64) {
        return false;
    }
    return std::all_of(key.begin(), key.end(), isSafeKeyChar);
}

/** @brief 取 JSON 对象里的字符串字段；缺失/类型不对时返回 fallback。 */
std::string jsonString(const nlohmann::json& object, const char* key,
                       const std::string& fallback = {}) {
    const auto it = object.find(key);
    if (it == object.end() || !it->is_string()) {
        return fallback;
    }
    return it->get<std::string>();
}

/** @brief 取 JSON 数字字段；缺失/类型不对时返回 fallback。 */
double jsonNumber(const nlohmann::json& object, const char* key, double fallback = 0.0) {
    const auto it = object.find(key);
    if (it == object.end() || !it->is_number()) {
        return fallback;
    }
    return it->get<double>();
}

/**
 * @brief 把 JSON 标量转成配置值字符串（bool → "0"/"1"，数字 → 十进制）。
 * @return 是标量时 true；对象/数组返回 false。
 */
bool scalarToString(const nlohmann::json& value, std::string& out) {
    if (value.is_string()) {
        out = value.get<std::string>();
        return true;
    }
    if (value.is_boolean()) {
        out = value.get<bool>() ? "1" : "0";
        return true;
    }
    if (value.is_number_integer()) {
        out = std::to_string(value.get<std::int64_t>());
        return true;
    }
    if (value.is_number_unsigned()) {
        out = std::to_string(value.get<std::uint64_t>());
        return true;
    }
    if (value.is_number_float()) {
        std::ostringstream stream;
        stream.precision(17);
        stream << value.get<double>();
        out = stream.str();
        return true;
    }
    return false;
}

/**
 * @brief 读整个文件（受大小上限保护）。
 * @return true = 读到了内容。
 */
bool readWholeFile(const std::string& path, std::string& out, std::string& error) {
    std::error_code ec;
    const std::filesystem::path native = paths::toPath(path);
    const std::uintmax_t size = std::filesystem::file_size(native, ec);
    if (ec) {
        error = "无法读取文件大小: " + path + "（" + ec.message() + "）";
        return false;
    }
    if (size > kMaxMetadataBytes) {
        error = "文件太大（" + std::to_string(size) + " 字节，上限 " +
                std::to_string(kMaxMetadataBytes) + "）: " + path;
        return false;
    }
    std::ifstream stream(native, std::ios::binary);
    if (!stream) {
        error = "无法打开文件: " + path;
        return false;
    }
    out.assign(static_cast<std::size_t>(size), '\0');
    if (size > 0) {
        stream.read(out.data(), static_cast<std::streamsize>(size));
        if (stream.gcount() != static_cast<std::streamsize>(size)) {
            error = "读取文件不完整: " + path;
            return false;
        }
    }
    return true;
}

/**
 * @brief 解析一个配置项对象。
 * @param[in]  item    metadata.config 里的一项。
 * @param[in]  index   序号（错误信息用）。
 * @param[out] out     解析结果。
 * @param[out] error   失败原因；返回 false 时有效。
 * @return true = 该配置项可用。
 */
bool parseConfigItem(const nlohmann::json& item, std::size_t index, ScriptConfigItem& out,
                     std::string& error) {
    if (!item.is_object()) {
        error = "config[" + std::to_string(index) + "] 不是 JSON 对象";
        return false;
    }
    out.key = jsonString(item, "key");
    if (!isSafeKey(out.key)) {
        error = "config[" + std::to_string(index) + "] 的 key 为空或含非法字符（只允许 "
                "字母/数字/下划线/点/横线，长度 1..64）";
        return false;
    }
    const std::string typeText = jsonString(item, "type", "string");
    bool recognized = true;
    out.kind = configKindFromText(typeText, recognized);
    out.label = jsonString(item, "label", out.key);
    if (out.label.empty()) {
        out.label = out.key;
    }
    out.tooltip = jsonString(item, "tooltip");
    out.min = jsonNumber(item, "min", 0.0);
    out.max = jsonNumber(item, "max", 0.0);
    out.step = jsonNumber(item, "step", 0.0);

    // options：ENUM 用数组或 "a|b|c" 字符串；PATH 用 "directory"/"file"。
    const auto optionsIt = item.find("options");
    if (optionsIt != item.end()) {
        if (optionsIt->is_string()) {
            out.options = optionsIt->get<std::string>();
        } else if (optionsIt->is_array()) {
            for (const nlohmann::json& option : *optionsIt) {
                if (!option.is_string()) {
                    continue;
                }
                if (!out.options.empty()) {
                    out.options.push_back('|');
                }
                out.options += option.get<std::string>();
            }
        }
    }

    // default 缺省为空串：配置项声明了却读不出来最影响体验，宁可给空值也别丢整项。
    const auto defaultIt = item.find("default");
    if (defaultIt != item.end() && !scalarToString(*defaultIt, out.defaultValue)) {
        error = "config[" + std::to_string(index) + "]（" + out.key +
                "）的 default 不是字符串/数字/布尔";
        return false;
    }
    return true;
}

}  // namespace

ScriptConfigKind configKindFromText(const std::string& text, bool& recognized) {
    std::string lowered;
    lowered.reserve(text.size());
    for (const char c : text) {
        lowered.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    recognized = true;
    if (lowered == "bool" || lowered == "boolean") {
        return ScriptConfigKind::Bool;
    }
    if (lowered == "int" || lowered == "integer") {
        return ScriptConfigKind::Int;
    }
    if (lowered == "float" || lowered == "double" || lowered == "number") {
        return ScriptConfigKind::Float;
    }
    if (lowered == "string" || lowered == "text") {
        return ScriptConfigKind::String;
    }
    if (lowered == "enum") {
        return ScriptConfigKind::Enum;
    }
    if (lowered == "path" || lowered == "file" || lowered == "directory") {
        return ScriptConfigKind::Path;
    }
    recognized = false;
    return ScriptConfigKind::String;
}

std::uint32_t toContractKind(ScriptConfigKind kind) {
    switch (kind) {
        case ScriptConfigKind::Bool: return SHOT_CONFIG_KIND_BOOL;
        case ScriptConfigKind::Int: return SHOT_CONFIG_KIND_INT;
        case ScriptConfigKind::Float: return SHOT_CONFIG_KIND_FLOAT;
        case ScriptConfigKind::String: return SHOT_CONFIG_KIND_STRING;
        case ScriptConfigKind::Enum: return SHOT_CONFIG_KIND_ENUM;
        case ScriptConfigKind::Path: return SHOT_CONFIG_KIND_PATH;
    }
    return SHOT_CONFIG_KIND_STRING;
}

bool ScriptMetadata::providesInterface(const char* interfaceId) const {
    if (interfaceId == nullptr) {
        return false;
    }
    return std::any_of(provides.begin(), provides.end(),
                       [interfaceId](const std::string& id) { return id == interfaceId; });
}

bool ScriptMetadata::parseFromFile(const std::string& folderPath, const std::string& folderId,
                                   ScriptMetadata& out, std::string& error) {
    out = ScriptMetadata{};
    out.folderPath = folderPath;
    out.mainLuaPath = paths::absolutePath("main.lua", folderPath);

    const std::string metadataPath = paths::absolutePath("metadata.json", folderPath);
    std::string text;
    if (!readWholeFile(metadataPath, text, error)) {
        return false;
    }
    // 允许 UTF-8 BOM：Windows 记事本保存的 JSON 会带，nlohmann 在位置 0 能跳，但
    // 这里显式剥掉，避免以后换解析库/加空白前缀时整包坏掉。
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF) {
        text.erase(0, 3);
    }
    const nlohmann::json doc = nlohmann::json::parse(text, nullptr, false);
    if (doc.is_discarded()) {
        error = "metadata.json 不是合法 JSON: " + metadataPath;
        return false;
    }
    if (!doc.is_object()) {
        error = "metadata.json 顶层必须是 JSON 对象: " + metadataPath;
        return false;
    }

    out.schema = doc.contains("schema") && doc["schema"].is_number_integer()
                     ? doc["schema"].get<int>()
                     : 1;

    // id 缺省用目录名：脚本作者可以少写一个字段，但 id 必须能安全地进配置键。
    out.id = jsonString(doc, "id", folderId);
    if (!isSafeKey(out.id)) {
        error = "脚本 id 为空或含非法字符（只允许 字母/数字/下划线/点/横线，长度 1..64）: \"" +
                out.id + "\"";
        return false;
    }
    out.name = jsonString(doc, "name", out.id);
    if (out.name.empty()) {
        out.name = out.id;
    }
    out.description = jsonString(doc, "description");
    out.version = jsonString(doc, "version", "0.0.0");
    if (out.version.empty()) {
        out.version = "0.0.0";
    }
    out.scope = jsonString(doc, "scope");

    const auto providesIt = doc.find("provides");
    if (providesIt != doc.end()) {
        if (!providesIt->is_array()) {
            error = "metadata.provides 必须是字符串数组";
            return false;
        }
        for (const nlohmann::json& provided : *providesIt) {
            if (!provided.is_string()) {
                error = "metadata.provides 里有非字符串项";
                return false;
            }
            const std::string id = provided.get<std::string>();
            if (!id.empty()) {
                out.provides.push_back(id);
            }
        }
    }

    if (doc.contains("order")) {
        if (!doc["order"].is_number()) {
            error = "metadata.order 必须是数字";
            return false;
        }
        const double raw = doc["order"].get<double>();
        constexpr double kMinOrder = -1000000.0;
        constexpr double kMaxOrder = 1000000.0;
        out.order = static_cast<int>(std::clamp(raw, kMinOrder, kMaxOrder));
    }

    // config：enabled 由运行时统一处理（不放进 out.config，避免和自动项重复）；
    // 其余项按声明顺序保留，设置页的顺序就是这里的顺序。
    const auto configIt = doc.find("config");
    if (configIt != doc.end()) {
        if (!configIt->is_array()) {
            error = "metadata.config 必须是数组";
            return false;
        }
        std::set<std::string> seenKeys;
        std::size_t index = 0;
        for (const nlohmann::json& item : *configIt) {
            ScriptConfigItem parsed;
            std::string itemError;
            if (!parseConfigItem(item, index, parsed, itemError)) {
                error = itemError;
                return false;
            }
            ++index;
            if (parsed.key == "enabled") {
                // 类型强制 BOOL：enabled 是运行时开关，声明成 string 会让设置页画错控件。
                bool enabledValue = true;
                if (!parsed.defaultValue.empty()) {
                    enabledValue = !(parsed.defaultValue == "0" || parsed.defaultValue == "false" ||
                                     parsed.defaultValue == "FALSE" || parsed.defaultValue == "off");
                }
                out.enabledByDefault = enabledValue;
                out.enabledLabel = parsed.label;
                out.enabledTooltip = parsed.tooltip;
                continue;
            }
            if (!seenKeys.insert(parsed.key).second) {
                error = "config 里 key 重复: " + parsed.key;
                return false;
            }
            out.config.push_back(std::move(parsed));
        }
    }
    if (out.enabledLabel.empty()) {
        out.enabledLabel = "enabled";
    }

    // i18n：可选的 { "<tag>": { "<key>": "文本" } }；非法片段安静忽略（语言表坏了
    // 不该让脚本整体不可用，最多文案走 metadata 原文）。
    const auto i18nIt = doc.find("i18n");
    if (i18nIt != doc.end() && i18nIt->is_object()) {
        nlohmann::json cleaned = nlohmann::json::object();
        for (auto it = i18nIt->begin(); it != i18nIt->end(); ++it) {
            if (!it.value().is_object()) {
                continue;
            }
            nlohmann::json texts = nlohmann::json::object();
            for (auto textIt = it.value().begin(); textIt != it.value().end(); ++textIt) {
                if (textIt.value().is_string()) {
                    texts[textIt.key()] = textIt.value().get<std::string>();
                }
            }
            if (!texts.empty()) {
                cleaned[it.key()] = std::move(texts);
            }
        }
        if (!cleaned.empty()) {
            out.i18n = std::move(cleaned);
        }
    }
    return true;
}

}  // namespace script_host
