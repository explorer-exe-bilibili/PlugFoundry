#pragma once

// ============================================================================
//  include/update_status.h —— 更新状态模型与 update_status_list 条目序列化
//
//  插件只向宿主贡献 `update_status_list` 的一条 `id:"status"` 条目（JSON 数组
//  由 lists.add 发布；owner 由宿主自动注入）。字段与用户方案契约一致：
//    id / state / current_version / latest_version / last_checked_at / action
//    以及可选的 progress (0..100) 与 message（错误/详情文本）。
//  状态一变即重新 upsert 整条；维护的是不可变快照，不依赖宿主来解释内部结构。
// ============================================================================

#include <cstdint>
#include <string>

namespace auto_update {

/** @brief 更新状态机的八个状态；字符串形式见 updatePhaseName()。 */
enum class UpdatePhase {
    Idle,        /**< 空闲，尚未检查或没有可用更新。 */
    Checking,    /**< 正在向更新源检查新版本。 */
    UpToDate,    /**< 已是最新版本。 */
    Available,   /**< 发现新版本，等待（自动或手动）下载。 */
    Downloading, /**< 正在下载更新包。 */
    Ready,       /**< 更新包已下载、校验、解包暂存，等待用户确认安装。 */
    Installing,  /**< 已启动更新助手，宿主正在退出/等待应用。 */
    Error,       /**< 最近一次操作失败；message 给出原因。 */
};

/**
 * @brief 状态枚举转契约字符串。
 * @param[in] phase 状态。
 * @return "idle"/"checking"/"up_to_date"/"available"/"downloading"/"ready"/"installing"/"error"。
 */
const char* updatePhaseName(UpdatePhase phase);

/** @brief update_status_list 单条 status 快照（纯数据）。 */
struct UpdateStatus {
    UpdatePhase phase = UpdatePhase::Idle;     /**< 当前状态。 */
    std::string currentVersion;                /**< 当前宿主版本（编译期注入）。 */
    std::string latestVersion;                 /**< 可用/已暂存的新版本；无则空串。 */
    std::string action = "none";               /**< none / download / install。 */
    std::string message;                       /**< 错误或详情文本；空串时不输出字段。 */
    bool hasProgress = false;                  /**< 是否输出 progress 字段。 */
    int progress = 0;                          /**< 0..100。 */
    std::int64_t lastCheckedAt = 0;            /**< 最近一次检查结束的 Unix 秒；0=从未。 */

    /**
     * @brief 序列化为 update_status_list 条目 JSON 对象文本。
     * @return 形如 {"id":"status","state":...,"progress":...,"message":...} 的 UTF-8 JSON。
     */
    std::string toEntryJson() const;
};

}  // namespace auto_update
