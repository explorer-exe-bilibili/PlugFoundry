// 计划文件读取与严格字段校验；任何缺失/类型错误都返回明确中文原因。

#include "updater_plan.h"

#include <nlohmann/json.hpp>

#include "update_paths.h"
#include "update_text.h"

namespace auto_update {
namespace {

/** @brief 取非空字符串字段并转成宽字符路径。 */
bool readPath(const nlohmann::json& doc, const char* key, std::filesystem::path& out,
              std::string& error) {
    const auto it = doc.find(key);
    if (it == doc.end() || !it->is_string() || it->get<std::string>().empty()) {
        error = std::string("更新计划缺少字符串字段 ") + key;
        return false;
    }
    if (!UpdatePaths::utf8ToPath(it->get<std::string>(), out)) {
        error = std::string("更新计划路径字段 ") + key + " 不是合法 UTF-8";
        return false;
    }
    return true;
}

}  // namespace

bool UpdaterPlanReader::loadFile(const std::filesystem::path& planPath, UpdaterPlan& plan,
                                 std::string& error) {
    error.clear();
    std::string text;
    if (!UpdatePaths::readFileBytes(planPath, 256 * 1024, text, error)) {
        error = "读取更新计划文件失败：" + error;
        return false;
    }
    nlohmann::json doc = nlohmann::json::parse(text, nullptr, false);
    if (doc.is_discarded() || !doc.is_object()) {
        error = "更新计划文件不是合法 JSON 对象";
        return false;
    }
    const auto schemaIt = doc.find("schema");
    if (schemaIt == doc.end() || !schemaIt->is_number_integer() ||
        schemaIt->get<std::int64_t>() != 1) {
        error = "更新计划 schema 必须为 1";
        return false;
    }
    const auto pidIt = doc.find("parent_pid");
    if (pidIt == doc.end() || !pidIt->is_number_integer() || pidIt->get<std::int64_t>() < 0) {
        error = "更新计划 parent_pid 缺失或非法";
        return false;
    }
    UpdaterPlan parsed;
    parsed.parentPid = pidIt->get<std::int64_t>();
    if (!readPath(doc, "install_dir", parsed.installDir, error) ||
        !readPath(doc, "stage_dir", parsed.stageDir, error) ||
        !readPath(doc, "backup_dir", parsed.backupDir, error) ||
        !readPath(doc, "log_path", parsed.logPath, error) ||
        !readPath(doc, "result_path", parsed.resultPath, error)) {
        return false;
    }
    const auto relaunchIt = doc.find("relaunch");
    if (relaunchIt != doc.end()) {
        if (!relaunchIt->is_boolean()) {
            error = "更新计划 relaunch 必须是布尔值";
            return false;
        }
        parsed.relaunch = relaunchIt->get<bool>();
    }
    const auto timeoutIt = doc.find("wait_timeout_ms");
    if (timeoutIt != doc.end()) {
        if (!timeoutIt->is_number_integer()) {
            error = "更新计划 wait_timeout_ms 必须是整数";
            return false;
        }
        const std::int64_t value = timeoutIt->get<std::int64_t>();
        if (value < 0 || value > 600000) {
            error = "更新计划 wait_timeout_ms 超出范围（0..600000）";
            return false;
        }
        parsed.waitTimeoutMs = static_cast<int>(value);
    }
    const auto versionIt = doc.find("version");
    if (versionIt != doc.end()) {
        if (!versionIt->is_string()) {
            error = "更新计划 version 必须是字符串";
            return false;
        }
        parsed.version = versionIt->get<std::string>();
    }
    plan = std::move(parsed);
    return true;
}

}  // namespace auto_update
