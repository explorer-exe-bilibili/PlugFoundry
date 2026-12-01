#include "host/plugin_meta.h"

#include <algorithm>
#include <fstream>

#include <nlohmann/json.hpp>

#include "plugin_api.h"

using namespace Plugin;

// 只在文件尾部这一小段里找标记：元数据贴着文件尾，读整个 DLL（几 MB）没必要。
constexpr std::streamoff kTailWindow = 64 * 1024;

namespace {

/**
 * @brief 读一个字符串字段；字段缺失或类型不是字符串时返回空串。
 *
 * 不用 nlohmann 的 value()：它在"键存在但类型不对"时会抛异常，而 metadata 来自
 * 第三方 DLL，坏字段只应被安静忽略，不能让一次目录扫描把宿主带崩。
 * @param[in] object 所属 JSON 对象。
 * @param[in] key    字段名。
 * @return 字段值；类型不对/缺失时返回空串。
 */
std::string readStringField(const nlohmann::json& object, const char* key) {
    const auto it = object.find(key);
    if (it == object.end() || !it->is_string()) {
        return {};
    }
    return it->get<std::string>();
}

/**
 * @brief 读一个"字符串数组"字段；字段缺失或类型不对时返回空表，逐元素跳过非字符串。
 * @param[in] object 所属 JSON 对象。
 * @param[in] key    字段名。
 * @return 字符串数组；永远不会抛异常。
 */
std::vector<std::string> readStringArrayField(const nlohmann::json& object, const char* key) {
    std::vector<std::string> values;
    const auto it = object.find(key);
    if (it == object.end() || !it->is_array()) {
        return values;
    }
    for (const auto& value : *it) {
        if (value.is_string()) {
            values.push_back(value.get<std::string>());
        }
    }
    return values;
}

/**
 * @brief 读一个整数字段；字段缺失或类型不对时返回默认值。
 * @param[in] object       所属 JSON 对象。
 * @param[in] key          字段名。
 * @param[in] defaultValue 缺失/类型不对时的返回值。
 * @return 字段值或默认值。
 */
int readIntField(const nlohmann::json& object, const char* key, int defaultValue) {
    const auto it = object.find(key);
    if (it == object.end() || !it->is_number_integer()) {
        return defaultValue;
    }
    return it->get<int>();
}

}  // namespace

bool PluginPackageMeta::readFromFile(const std::string& dllPath, std::string& error) {
    schema = 0;
    abiMajor = 0;
    abiMinor = 0;
    datas.clear();
    error.clear();

    std::ifstream file(dllPath, std::ios::binary);
    if (!file) {
        error = "打不开文件";
        return false;
    }
    file.seekg(0, std::ios::end);
    const std::streamoff size = file.tellg();
    if (size <= 0) {
        error = "空文件";
        return false;
    }
    const std::streamoff window = std::min(size, kTailWindow);
    file.seekg(size - window, std::ios::beg);
    std::string tail(static_cast<std::size_t>(window), '\0');
    if (!file.read(tail.data(), static_cast<std::streamsize>(window))) {
        error = "读文件尾失败";
        return false;
    }
    const std::string startMarker = PLUGIN_META_START_MARKER;
    const std::string endMarker = PLUGIN_META_END_MARKER;

    const std::size_t endPos = tail.rfind(endMarker);
    if (endPos == std::string::npos) {
        error = "文件尾没有元数据标记";
        return false;
    }

    const std::size_t startPos = tail.rfind(startMarker, endPos);
    if (startPos == std::string::npos) {
        error = "元数据标记不成对";
        return false;
    }

    const std::size_t jsonBegin = startPos + startMarker.size();
    if (jsonBegin >= endPos) {
        error = "元数据区间为空";
        return false;
    }

    const std::string jsonText = tail.substr(jsonBegin, endPos - jsonBegin);
    nlohmann::json doc = nlohmann::json::parse(jsonText, nullptr, /*allow_exceptions=*/false);
    if (doc.is_discarded() || !doc.is_object()) {
        error = "元数据不是合法 JSON";
        return false;
    }
    schema = readIntField(doc, "schema", 0);
    if (const auto abiIt = doc.find("abi"); abiIt != doc.end() && abiIt->is_object()) {
        abiMajor = readIntField(*abiIt, "major", 0);
        abiMinor = readIntField(*abiIt, "minor", 0);
    }

    const auto pluginsIt = doc.find("plugins");
    if (pluginsIt == doc.end() || !pluginsIt->is_array()) {
        error = "元数据里没有 plugins 数组";
        return false;
    }

    for (const auto& item : *pluginsIt) {
        if (!item.is_object()) {
            continue;
        }
        PluginMetaEntry entry;
        entry.id = readStringField(item, "id");
        entry.name = readStringField(item, "name");
        entry.version = readStringField(item, "version");
        entry.description = readStringField(item, "description");
        // role / consumes 是 schema 1 的可选字段：旧 metadata 没有它们，读成空即可，
        // 不能因为缺字段就让整包被视为"无元数据"。
        entry.role = readStringField(item, "role");
        entry.interfaces = readStringArrayField(item, "interfaces");
        entry.consumes = readStringArrayField(item, "consumes");
        entry.provides = readStringArrayField(item, "provides");

        if (const auto it = item.find("requires"); it != item.end() && it->is_array()) {
            // requires 的取值要解析成 name[op version]，坏条目保留给 checkRequirements
            // 在加载期报"依赖语法不对"（构建期已拦一次），这里不做二次校验。
            for (const auto& value : *it) {
                if (value.is_string()) {
                    entry.requireList.push_back(PluginRequirement(value.get<std::string>()));
                }
            }
        }
        if (!entry.id.empty()) {
            datas.push_back(std::move(entry));
        }
    }

    if (datas.empty()) {
        error = "元数据里没有一个带 id 的插件";
        return false;
    }
    return true;
}
