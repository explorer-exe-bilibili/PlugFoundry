#pragma once

// ============================================================================
//  include/update_state_store.h —— 跨重启持久化的更新状态（state.json）
//
//  保存 last_checked_at、latest_version、staged_version、staged_sha256、
//  last_error 等。文件在 `<数据目录>\updates\state.json`，用
//  UpdatePaths::writeFileAtomic 原子替换；读取时容错：缺失按默认值，损坏只
//  记告警不阻塞插件加载（更新状态不是关键用户数据，不能让坏 JSON 卡死宿主）。
// ============================================================================

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>

namespace auto_update {

/** @brief state.json 的内存模型与 JSON 编解码（纯数据，无锁）。 */
struct PersistedState {
    std::int64_t lastCheckedAt = 0;         /**< 最近一次检查结束的 Unix 秒。 */
    std::string latestVersion;              /**< 已知可用的新版本号。 */
    std::string stagedVersion;              /**< 已校验并解包暂存的版本号。 */
    std::string stagedSha256;               /**< 已暂存压缩包的 SHA-256。 */
    std::uint64_t stagedSize = 0;           /**< 已暂存压缩包字节数。 */
    std::string lastError;                  /**< 最近一次错误文本（成功清空）。 */
    std::string lastErrorStage;             /**< 最近一次错误阶段。 */
    std::int64_t lastReportedResultAt = 0;  /**< 已处理过的更新助手结果 finished_at。 */

    /** @brief 序列化为 JSON 文本（稳定字段名，供排错/测试读取）。 */
    std::string toJson() const;

    /**
     * @brief 从 state.json 文本解析；字段缺失/类型错误时取默认值并保持成功。
     * @param[in]  text 文件文本。
     * @param[out] ok   false = 不是合法 JSON 对象（调用方按默认值处理并告警）。
     * @return 解析后的状态。
     */
    static PersistedState fromJson(const std::string& text, bool& ok);
};

/** @brief state.json 的线程安全读写器（内部互斥 + 原子写）。 */
class UpdateStateStore {
public:
    /**
     * @brief 绑定状态文件路径。
     * @param[in] filePath `<数据目录>\updates\state.json`。
     */
    explicit UpdateStateStore(std::filesystem::path filePath);

    /** @brief 禁止拷贝：内部持互斥量。 */
    UpdateStateStore(const UpdateStateStore&) = delete;
    /** @brief 禁止赋值。 */
    UpdateStateStore& operator=(const UpdateStateStore&) = delete;

    /**
     * @brief 读取状态文件；文件不存在/损坏时返回默认状态。
     * @param[out] warning 非空表示读取失败或损坏（中文说明）。
     * @return 状态；无文件时为默认构造值。
     */
    PersistedState load(std::string& warning) const;

    /**
     * @brief 原子写入状态文件。
     * @param[in]  state 状态。
     * @param[out] error 失败原因（中文）。
     * @return true = 已落盘。
     */
    bool save(const PersistedState& state, std::string& error) const;

private:
    std::filesystem::path m_filePath;  /**< 状态文件路径。 */
    mutable std::mutex m_mutex;        /**< 串行化 load/save（多个线程都可能写状态）。 */
};

}  // namespace auto_update
