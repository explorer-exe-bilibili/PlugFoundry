// script_host_config.cpp —— shot.configurable 实现与 host.settings 读写。
//
// 对宿主暴露的动态配置项（config_list 的投影）：
//   · 每个脚本一项 `enabled`（BOOL）；
//   · metadata.config 里声明的每一项，键为 `<脚本 id>/<配置键>`。
// 宿主按 `<提供者 id>/<键>` 落盘（=`script.host/<脚本 id>/<配置键>`），
// applyStored 时再通过 set_config 推回来，所以这里只维护内存值 + 解析/校验。
//
// 生命周期技巧：ShotConfigDesc 里的字符串指针由插件持有、宿主只读；宿主可能
// count/desc 分两次调用，所以我们把配置项字符串放进 std::deque（push_back 不
// 失效引用），旧代条目永不回收——重载脚本时新条目追加到队尾，返回的指针至少
// 活到进程结束（脚本数量少，内存可忽略）。

#include "script_host.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>

#include "lua_runtime.h"
#include "plugin_api.h"

namespace script_host {

namespace {

/** @brief 宿主配置里脚本配置项的键前缀（与 config_list 的 key 同源）。 */
constexpr char kScriptConfigPrefix[] = "script.host/";

/** @brief 两段式读取的公共拷贝逻辑（与宿主 copyOut 同一套语义）。 */
std::int32_t copyOut(const std::string& text, char* buf, std::uint32_t bufSize) {
    if (text.size() > static_cast<std::size_t>(0x7FFFFFFF)) {
        return -1;
    }
    const auto length = static_cast<std::int32_t>(text.size());
    if (buf == nullptr) {
        return length;
    }
    if (bufSize <= text.size()) {
        return -1;  // 必须给结尾 NUL 留位置（契约要求 buf_size > 长度）
    }
    std::memcpy(buf, text.data(), text.size());
    buf[text.size()] = '\0';
    return length;
}

/** @brief 解析十进制整数（整串都是数字才算成功）。 */
bool parseInteger(const std::string& text, long long& value) {
    if (text.empty()) {
        return false;
    }
    char* end = nullptr;
    const long long parsed = std::strtoll(text.c_str(), &end, 10);
    if (end == text.c_str() || end == nullptr || *end != '\0') {
        return false;
    }
    value = parsed;
    return true;
}

/** @brief 解析十进制浮点（整串都是数字才算成功）。 */
bool parseFloating(const std::string& text, double& value) {
    if (text.empty()) {
        return false;
    }
    char* end = nullptr;
    const double parsed = std::strtod(text.c_str(), &end);
    if (end == text.c_str() || end == nullptr || *end != '\0') {
        return false;
    }
    value = parsed;
    return true;
}

/** @brief options 串（"a|b|c"）里是否包含某个值。 */
bool optionsContain(const std::string& options, const std::string& value) {
    std::size_t start = 0;
    while (start <= options.size()) {
        const std::size_t separator = options.find('|', start);
        const std::size_t end = (separator == std::string::npos) ? options.size() : separator;
        if (options.compare(start, end - start, value) == 0) {
            return true;
        }
        if (separator == std::string::npos) {
            break;
        }
        start = separator + 1;
    }
    return false;
}

}  // namespace

// ============================================================================
//  config_list 投影
// ============================================================================

void ScriptHost::rebuildConfigDescriptorsLocked() {
    m_configIndex.clear();
    for (const auto& [id, script] : m_scripts) {
        const ScriptMetadata& metadata = script->metadata;
        // 每脚本固定一项 enabled：即使 metadata 没声明它，用户也要能单独启停脚本。
        ConfigEntry enabledEntry;
        enabledEntry.scriptId = id;
        enabledEntry.configKey = "enabled";
        enabledEntry.key = id + "/enabled";
        enabledEntry.kind = SHOT_CONFIG_KIND_BOOL;
        enabledEntry.defaultValue = metadata.enabledByDefault ? "1" : "0";
        enabledEntry.label = resolveScriptTextLocked(id + ".config.enabled.label",
                                                     metadata.enabledLabel);
        // metadata 解析失败时 enabledLabel 是空串：设置页要求 label 非空，给个兜底。
        if (enabledEntry.label.empty()) {
            enabledEntry.label = "enabled";
        }
        enabledEntry.tooltip = resolveScriptTextLocked(id + ".config.enabled.tooltip",
                                                       metadata.enabledTooltip);
        m_configStorage.push_back(std::move(enabledEntry));
        m_configIndex.push_back(&m_configStorage.back());

        for (const ScriptConfigItem& item : metadata.config) {
            ConfigEntry entry;
            entry.scriptId = id;
            entry.configKey = item.key;
            entry.key = id + "/" + item.key;
            entry.kind = toContractKind(item.kind);
            entry.defaultValue = item.defaultValue;
            entry.options = item.options;
            // label/tooltip 允许脚本 i18n 覆盖：key 约定 `<脚本 id>.config.<配置键>.label`。
            entry.label = resolveScriptTextLocked(id + ".config." + item.key + ".label",
                                                  item.label);
            if (entry.label.empty()) {
                entry.label = item.key;  // 契约要求 label 非空
            }
            entry.tooltip = resolveScriptTextLocked(id + ".config." + item.key + ".tooltip",
                                                    item.tooltip);
            entry.min = item.min;
            entry.max = item.max;
            entry.step = item.step;
            m_configStorage.push_back(std::move(entry));
            m_configIndex.push_back(&m_configStorage.back());
        }
    }
}

std::uint32_t ScriptHost::configCount() {
    std::lock_guard<std::recursive_mutex> lock(m_mutex);
    return static_cast<std::uint32_t>(
        std::min<std::size_t>(m_configIndex.size(), 0xFFFFFFFFu));
}

std::int32_t ScriptHost::configDesc(std::uint32_t index, ShotConfigDesc* out) {
    if (out == nullptr) {
        return 1;
    }
    if (out->struct_size < sizeof(ShotConfigDesc)) {
        return 2;  // 老宿主结构太短：不能安全写字段
    }
    std::lock_guard<std::recursive_mutex> lock(m_mutex);
    if (index >= m_configIndex.size()) {
        return 1;
    }
    const ConfigEntry& entry = *m_configIndex[index];
    out->kind = entry.kind;
    out->key = entry.key.c_str();
    out->label = entry.label.c_str();
    out->default_value = entry.defaultValue.c_str();
    out->options = entry.options.empty() ? "" : entry.options.c_str();
    out->min = entry.min;
    out->max = entry.max;
    out->step = entry.step;
    out->tooltip = entry.tooltip.empty() ? "" : entry.tooltip.c_str();
    return 0;
}

std::int32_t ScriptHost::configGet(const char* key, char* buf, std::uint32_t bufSize) {
    if (key == nullptr) {
        return -1;
    }
    std::string scriptId;
    std::string configKey;
    if (!parseConfigKey(key, scriptId, configKey)) {
        return -1;
    }
    std::lock_guard<std::recursive_mutex> lock(m_mutex);
    const auto scriptIt = m_scripts.find(scriptId);
    if (scriptIt == m_scripts.end()) {
        return -1;
    }
    const Script& script = *scriptIt->second;
    std::string value;
    if (configKey == "enabled") {
        value = script.desiredEnabled ? "1" : "0";
    } else {
        const auto valueIt = script.configValues.find(configKey);
        if (valueIt != script.configValues.end()) {
            value = valueIt->second;
        } else {
            const ScriptConfigItem* item = findConfigItem(script, configKey);
            if (item == nullptr) {
                return -1;  // 不认识的 key 必须返回负值（契约）
            }
            value = item->defaultValue;
        }
    }
    return copyOut(value, buf, bufSize);
}

std::int32_t ScriptHost::configSet(const char* key, const char* value) {
    if (key == nullptr || value == nullptr) {
        return -1;
    }
    std::string scriptId;
    std::string configKey;
    if (!parseConfigKey(key, scriptId, configKey)) {
        return -1;
    }
    std::lock_guard<std::recursive_mutex> lock(m_mutex);
    const auto scriptIt = m_scripts.find(scriptId);
    if (scriptIt == m_scripts.end()) {
        return -1;
    }
    Script& script = *scriptIt->second;
    if (configKey == "enabled") {
        bool enabled = false;
        if (!parseBoolText(value, enabled)) {
            return -1;
        }
        // 宿主处理 lists.update 后自己会重建 config_list，这里不要再请求一次。
        setScriptEnabledLocked(script, enabled, /*requestConfigRebuild=*/false);
        return 0;
    }
    const ScriptConfigItem* item = findConfigItem(script, configKey);
    if (item == nullptr) {
        return -1;
    }
    std::string error;
    if (!validateConfigValue(*item, value, error)) {
        m_log.warn("[script.host] 脚本 " + scriptId + " 的配置项 " + configKey +
                   " 拒绝非法值 \"" + value + "\": " + error);
        return -1;
    }
    script.configValues[configKey] = value;
    return 0;
}

// ============================================================================
//  host.settings.*（脚本 API 的读写）
// ============================================================================

std::string ScriptHost::settingsGetValue(const std::string& scriptId, const std::string& key,
                                         bool& found, int& kind) {
    found = false;
    kind = SHOT_CONFIG_KIND_STRING;
    std::lock_guard<std::recursive_mutex> lock(m_mutex);
    const auto scriptIt = m_scripts.find(scriptId);
    if (scriptIt == m_scripts.end()) {
        return {};
    }
    const Script& script = *scriptIt->second;
    if (key == "enabled") {
        found = true;
        kind = SHOT_CONFIG_KIND_BOOL;
        return script.desiredEnabled ? "1" : "0";
    }
    const ScriptConfigItem* item = findConfigItem(script, key);
    if (item == nullptr) {
        return {};
    }
    found = true;
    kind = static_cast<int>(toContractKind(item->kind));
    const auto valueIt = script.configValues.find(key);
    return (valueIt != script.configValues.end()) ? valueIt->second : item->defaultValue;
}

bool ScriptHost::settingsSetValue(const std::string& scriptId, const std::string& key,
                                  const std::string& value, std::string& error) {
    error.clear();
    std::lock_guard<std::recursive_mutex> lock(m_mutex);
    const auto scriptIt = m_scripts.find(scriptId);
    if (scriptIt == m_scripts.end()) {
        error = "脚本不存在: " + scriptId;
        return false;
    }
    Script& script = *scriptIt->second;
    if (key == "enabled") {
        bool enabled = false;
        if (!parseBoolText(value, enabled)) {
            error = "enabled 需要布尔值（true/false 或 1/0）";
            return false;
        }
        setScriptEnabledLocked(script, enabled);
        return true;
    }
    const ScriptConfigItem* item = findConfigItem(script, key);
    if (item == nullptr) {
        error = "脚本没有声明配置项: " + key;
        return false;
    }
    if (!validateConfigValue(*item, value, error)) {
        return false;
    }
    script.configValues[key] = value;
    // 脚本自己写配置：必须落盘（宿主不会替它存）；低频操作，直接 save。
    if (m_config.available()) {
        const std::string storageKey =
            std::string(kScriptConfigPrefix) + scriptId + "/" + key;
        if (!m_config.setString(storageKey.c_str(), value)) {
            error = "写入宿主配置失败（宿主配置服务拒绝）";
            return false;
        }
        m_config.save();
    }
    return true;
}

void ScriptHost::persistEnabledLocked(const Script& script, bool enabled) {
    if (!m_config.available()) {
        return;  // 老宿主没有配置服务：开关只在本次运行内生效
    }
    const std::string storageKey =
        std::string(kScriptConfigPrefix) + script.metadata.id + "/enabled";
    m_config.setString(storageKey.c_str(), enabled ? "1" : "0");
    m_config.save();
}

// ============================================================================
//  配置键解析与值校验
// ============================================================================

bool ScriptHost::parseConfigKey(const std::string& key, std::string& scriptId,
                                std::string& configKey) {
    const std::size_t separator = key.find('/');
    if (separator == std::string::npos || separator == 0 || separator + 1 >= key.size()) {
        return false;
    }
    scriptId = key.substr(0, separator);
    configKey = key.substr(separator + 1);
    return true;
}

const ScriptConfigItem* ScriptHost::findConfigItem(const Script& script,
                                                   const std::string& configKey) {
    for (const ScriptConfigItem& item : script.metadata.config) {
        if (item.key == configKey) {
            return &item;
        }
    }
    return nullptr;
}

bool ScriptHost::validateConfigValue(const ScriptConfigItem& item, const std::string& value,
                                     std::string& error) {
    error.clear();
    switch (item.kind) {
        case ScriptConfigKind::Bool: {
            bool parsed = false;
            if (!parseBoolText(value, parsed)) {
                error = "需要布尔值（true/false 或 1/0）";
                return false;
            }
            return true;
        }
        case ScriptConfigKind::Int: {
            long long parsed = 0;
            if (!parseInteger(value, parsed)) {
                error = "需要整数";
                return false;
            }
            // min/max 都是 0 视为"没声明范围"（metadata 里没写）；否则按 [min,max] 校验。
            if (!(item.min == 0.0 && item.max == 0.0) &&
                (static_cast<double>(parsed) < item.min || static_cast<double>(parsed) > item.max)) {
                error = "超出范围 [" + std::to_string(item.min) + ", " +
                        std::to_string(item.max) + "]";
                return false;
            }
            return true;
        }
        case ScriptConfigKind::Float: {
            double parsed = 0.0;
            if (!parseFloating(value, parsed)) {
                error = "需要数字";
                return false;
            }
            if (!(item.min == 0.0 && item.max == 0.0) &&
                (parsed < item.min || parsed > item.max)) {
                error = "超出范围 [" + std::to_string(item.min) + ", " +
                        std::to_string(item.max) + "]";
                return false;
            }
            return true;
        }
        case ScriptConfigKind::Enum:
            if (!item.options.empty() && !optionsContain(item.options, value)) {
                error = "必须是候选值之一（" + item.options + "）";
                return false;
            }
            return true;
        case ScriptConfigKind::String:
        case ScriptConfigKind::Path:
            return true;  // 任意文本
    }
    return true;
}

}  // namespace script_host
