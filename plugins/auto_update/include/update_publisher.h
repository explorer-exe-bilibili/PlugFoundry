#pragma once

// ============================================================================
//  include/update_publisher.h —— auto_update 的列表/事件贡献发布器
//
//  所有宿主可见协议都集中在这里，避免工作线程与插件入口各拼一份 JSON：
//    · 初始贡献：tray_command_list（固定 update.check）、cli_command_list
//      （别名 update-check）、notify_type_list（三类通知开关）、
//      i18n_source_list 中 target="notify.main" 的 label/tooltip 文本；
//    · 状态变化：update_status_list 的唯一条目 id="status"；托盘动态动作项
//      update.action（action=download/install 时 upsert，none 时 remove）；
//    · 结果：update.checked / update.failed；
//    · 通知请求：notify.request。
//  发布只是异步入队；返回 false（总线不可用/队列满）时只记 WARN，不阻塞更新状态机。
// ============================================================================

#include <mutex>
#include <string>

#include "plugin_api.h"
#include "update_status.h"

namespace auto_update {

/** @brief auto_update 列表与事件协议发布器（可跨线程调用）。 */
class UpdatePublisher {
public:
    /**
     * @brief 绑定宿主服务表。
     * @param[in] host 宿主传给 create() 的服务表；可为 nullptr（全部发布安静失败并记日志）。
     */
    explicit UpdatePublisher(const ShotHostServices* host);

    /** @brief 禁止拷贝：内部有托盘动作状态互斥量。 */
    UpdatePublisher(const UpdatePublisher&) = delete;
    /** @brief 禁止赋值。 */
    UpdatePublisher& operator=(const UpdatePublisher&) = delete;

    /**
     * @brief 发布全部初始静态贡献（托盘检查项、CLI 别名、通知类型、notify.main 文案）。
     * @note 应在语言表 loadTables 之后调用一次。
     */
    void publishInitialContributions();

    /**
     * @brief 发布 update_status_list 的 status 条目 upsert。
     * @param[in] status 当前状态快照（整条覆盖）。
     */
    void publishStatus(const UpdateStatus& status);

    /**
     * @brief 更新托盘的动态动作项（update.action）。
     * @param[in] action "none" / "download" / "install"。
     * @note 与上次相同则不发事件；none 时发 lists.remove（幂等）。
     */
    void setTrayAction(const std::string& action);

    /**
     * @brief 发布 update.checked（检查成功，供 CLI 别名打印/退出）。
     * @param[in] status  "up_to_date" 或 "available"。
     * @param[in] current 当前版本。
     * @param[in] latest  可用新版本（无则空串）。
     */
    void publishUpdateChecked(const std::string& status, const std::string& current,
                              const std::string& latest);

    /**
     * @brief 发布 update.failed（检查/下载/安装等阶段失败）。
     * @param[in] stage  阶段："check" / "download" / "extract" / "install" 等。
     * @param[in] reason 可读原因（中文）。
     */
    void publishUpdateFailed(const std::string& stage, const std::string& reason);

    /**
     * @brief 发布 notify.request 请求（标题/正文已是当前语言最终文本）。
     * @param[in] id    notify_type_list 注册的通知类型 id。
     * @param[in] title 最终标题文本。
     * @param[in] body  最终正文文本。
     */
    void publishNotification(const std::string& id, const std::string& title,
                             const std::string& body);

private:
    /**
     * @brief 向事件总线发布一条 JSON 文本；失败只记 WARN。
     * @param[in] topic   主题。
     * @param[in] payload JSON 文本。
     * @return true = 已入队。
     */
    bool publishJson(const char* topic, const std::string& payload) const;

    const ShotHostServices* m_host = nullptr; /**< 宿主服务表（事件总线查询用）。 */
    mutable std::mutex m_mutex;               /**< 保护 m_trayAction。 */
    std::string m_trayAction = "none";        /**< 最近一次托盘动作（none/download/install）。 */
};

}  // namespace auto_update
