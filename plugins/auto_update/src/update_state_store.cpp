// state.json 编解码与原子落盘；字段缺失/类型不符按默认值容错。

#include "update_state_store.h"

#include <utility>

#include <nlohmann/json.hpp>

#include "update_paths.h"

namespace auto_update {
namespace {

/** @brief 读取整数字段；缺失/类型不符返回 fallback。 */
std::int64_t readInt64(const nlohmann::json& doc, const char* key, std::int64_t fallback) {
    const auto it = doc.find(key);
    if (it == doc.end() || !it->is_number_integer()) {
        return fallback;
    }
    return it->get<std::int64_t>();
}

/** @brief 读取非负大小字段；缺失/非法返回 0。 */
std::uint64_t readUint64(const nlohmann::json& doc, const char* key) {
    const auto it = doc.find(key);
    if (it == doc.end() || !it->is_number_integer()) {
        return 0;
    }
    const std::int64_t value = it->get<std::int64_t>();
    return value > 0 ? static_cast<std::uint64_t>(value) : 0;
}

/** @brief 读取字符串字段；缺失/不是字符串返回空串。 */
std::string readString(const nlohmann::json& doc, const char* key) {
    const auto it = doc.find(key);
    if (it == doc.end() || !it->is_string()) {
        return {};
    }
    return it->get<std::string>();
}

}  // namespace

std::string PersistedState::toJson() const {
    const nlohmann::json doc = {
        {"schema", 1},
        {"last_checked_at", lastCheckedAt},
        {"latest_version", latestVersion},
        {"staged_version", stagedVersion},
        {"staged_sha256", stagedSha256},
        {"staged_size", stagedSize},
        {"last_error", lastError},
        {"last_error_stage", lastErrorStage},
        {"last_reported_result_at", lastReportedResultAt},
    };
    return doc.dump(2);
}

PersistedState PersistedState::fromJson(const std::string& text, bool& ok) {
    PersistedState state;
    ok = false;
    nlohmann::json doc = nlohmann::json::parse(text, nullptr, false);
    if (doc.is_discarded() || !doc.is_object()) {
        return state;
    }
    state.lastCheckedAt = readInt64(doc, "last_checked_at", 0);
    if (state.lastCheckedAt < 0) {
        state.lastCheckedAt = 0;
    }
    state.latestVersion = readString(doc, "latest_version");
    state.stagedVersion = readString(doc, "staged_version");
    state.stagedSha256 = readString(doc, "staged_sha256");
    state.stagedSize = readUint64(doc, "staged_size");
    state.lastError = readString(doc, "last_error");
    state.lastErrorStage = readString(doc, "last_error_stage");
    state.lastReportedResultAt = readInt64(doc, "last_reported_result_at", 0);
    if (state.lastReportedResultAt < 0) {
        state.lastReportedResultAt = 0;
    }
    ok = true;
    return state;
}

UpdateStateStore::UpdateStateStore(std::filesystem::path filePath)
    : m_filePath(std::move(filePath)) {}

PersistedState UpdateStateStore::load(std::string& warning) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    warning.clear();
    std::error_code ec;
    if (!std::filesystem::exists(m_filePath, ec)) {
        return PersistedState{};
    }
    std::string text;
    std::string readError;
    if (!UpdatePaths::readFileBytes(m_filePath, 1024 * 1024, text, readError)) {
        warning = "读取更新状态文件失败：" + readError;
        return PersistedState{};
    }
    bool ok = false;
    PersistedState state = PersistedState::fromJson(text, ok);
    if (!ok) {
        warning = "更新状态文件损坏（不是合法 JSON），按默认值继续";
        return PersistedState{};
    }
    return state;
}

bool UpdateStateStore::save(const PersistedState& state, std::string& error) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    error.clear();
    return UpdatePaths::writeFileAtomic(m_filePath, state.toJson() + "\n", error);
}

}  // namespace auto_update
