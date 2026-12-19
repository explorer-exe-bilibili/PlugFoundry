#pragma once

// ============================================================================
//  include/update_engine.h —— auto_update 工作线程与状态机
//
//  所有阻塞操作（Alist API 查询、libcurl 下载、picosha2 校验、miniz 解包）都在
//  本类拥有的单个工作线程里执行；宿主事件回调只入队/唤醒（见 auto_update_plugin）。
//  状态机（update_status_list 的 state/action）：
//
//    idle/up_to_date/checking
//        └─ 发现更高版本 → available（action=download）
//               └─ 下载校验解包成功 → ready（action=install）
//                      └─ 用户 update.action / auto_install_on_exit → installing
//   任意失败 → error（message=原因；可重试时 action=download 或 install）
//
//  自动策略：auto_check 默认开：启动 30 秒后自动检查一次，此后每 24 小时检查；
//  auto_download 开启时发现新版本立即继续下载暂存，否则等待用户 update.action；
//  auto_install_on_exit 默认关：开启时普通 app.quit 由主线程同步启动更新助手
//  （relaunch=false），否则始终需要用户点击「重启并安装更新」。
//
//  会话内通知去重：available 按版本一次、ready 按版本一次；后台自动检查离线失败
//  只更新状态/日志，不弹 failed 通知；下载/安装失败与手动检查失败会通知。
// ============================================================================

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <mutex>
#include <set>
#include <string>
#include <thread>

#include "plugin_api.h"
#include "update_release.h"
#include "update_state_store.h"
#include "update_status.h"

namespace shot {
class I18n;
}

namespace auto_update {

class AutoUpdateConfig;
class UpdatePublisher;

/** @brief auto_update 的状态机、持久化与工作线程（一个插件实例一个对象）。 */
class UpdateEngine {
public:
    /**
     * @brief 绑定宿主服务、配置与发布器（此时不启动线程、不读写文件）。
     * @param[in] host      宿主服务表。
     * @param[in] config    插件配置（工作线程读取 auto_check/auto_download）。
     * @param[in] i18n      已加载语言表的 shot::I18n（通知文本用，生命周期长于本对象）。
     * @param[in] publisher 协议发布器。
     * @param[in] dataDir   更新数据目录（<data>）。
     */
    UpdateEngine(const ShotHostServices* host, const AutoUpdateConfig* config, shot::I18n* i18n,
                 UpdatePublisher* publisher, std::filesystem::path dataDir);

    /** @brief 析构前兜底 stop()（正常路径由 AutoUpdatePlugin::stop 调）。 */
    ~UpdateEngine();

    /** @brief 禁止拷贝：拥有线程与队列。 */
    UpdateEngine(const UpdateEngine&) = delete;
    /** @brief 禁止赋值。 */
    UpdateEngine& operator=(const UpdateEngine&) = delete;

    /**
     * @brief 加载持久化状态/上次安装结果、发布初始状态并启动工作线程。
     * @return true = 工作线程已启动。
     */
    bool start();

    /** @brief 请求停止并 join 工作线程；重复调用是空操作。 */
    void stop();

    /**
     * @brief 入队一次检查命令（宿主事件线程调用；非阻塞）。
     * @param[in] manual true = 用户/事件手动触发（失败会通知），false = 自动检查。
     */
    void requestCheck(bool manual);

    /** @brief 入队 update.action 命令（按当前 action 下载或安装）。 */
    void requestAction();

    /** @brief 配置变化后唤醒工作线程重新评估自动检查/自动下载策略。 */
    void pokeConfig();

    /**
     * @brief 宿主 app.quit 回调里检查 auto_install_on_exit 并同步启动更新助手。
     * @return true = 已启动更新助手（宿主即将退出）。
     * @note 运行在宿主 main 线程；只做少量文件复制与 CreateProcessW，不阻塞等待父进程。
     */
    bool autoInstallOnQuit();

    /** @brief 当前状态快照（线程安全，供测试/回调读取）。 */
    UpdateStatus statusSnapshot() const;

    /** @brief 编译期注入的宿主版本（PLUGFOUNDRY_VERSION）。 */
    static const char* currentVersion();

private:
    /** @brief 工作线程命令类型。 */
    enum class CommandType { Check, Action };
    /** @brief 一条待处理命令。 */
    struct Command {
        CommandType type = CommandType::Check; /**< Check = 检查；Action = 按 action 执行。 */
        bool manual = true;                    /**< Check 是否手动触发。 */
    };

    /** @brief 工作线程主循环：处理命令、自动检查定时与配置变化。 */
    void workerMain();

    /** @brief 执行一条入队命令。 */
    void executeCommand(const Command& command);

    /** @brief 处理配置变化（开关自动检查/自动下载）。 */
    void handleConfigTransitions();

    /** @brief 按当前 status.action 执行下载或安装（update.action）。 */
    void runAction();

    /**
     * @brief 检查更新源并处理结果。
     * @param[in] manual true = 手动触发（失败发通知）。
     */
    void runCheck(bool manual);

    /** @brief 下载、校验并暂存当前可用版本（必要时先解析更新源资产）。 */
    void runDownload();

    /**
     * @brief 处理下载/解包失败：状态 error、update.failed、通知。
     * @param[in] stage  失败阶段（download/extract）。
     * @param[in] reason 失败原因。
     */
    void handleDownloadFailure(const std::string& stage, const std::string& reason);

    /**
     * @brief 启动更新助手（可重试地更新状态/通知）。
     * @param[in]  relaunch true = 安装后重启宿主；false = 退出时应用。
     * @param[in]  fromQuit true = 由 app.quit 回调调用（不再次发布 app.quit）。
     * @param[out] error    失败原因。
     * @param[out] pid      成功时助手 PID。
     * @return true = 助手已启动。
     */
    bool launchInstaller(bool relaunch, bool fromQuit, std::string& error, int& pid);

    /**
     * @brief 以 update.action 的安装语义启动助手；失败时更新状态、事件与通知。
     * @param[in] relaunch 是否重启。
     * @return true = 助手已启动。
     */
    bool runInstall(bool relaunch);

    /**
     * @brief 发布新状态快照并同步托盘动态动作项（线程安全）。
     * @param[in] phase         新阶段。
     * @param[in] latestVersion 可用/暂存的新版本（无则空串）。
     * @param[in] action        none/download/install。
     * @param[in] hasProgress   是否带 progress。
     * @param[in] progress      0..100。
     * @param[in] message       错误/详情（空则不带）。
     */
    void publishStatus(UpdatePhase phase, const std::string& latestVersion,
                       const std::string& action, bool hasProgress, int progress,
                       const std::string& message);

    /** @brief 把当前 m_state 原子写入 state.json；失败只记 WARN。 */
    void persistState();

    /** @brief 读取并处理更新助手 result.json（启动时调用一次）。 */
    void consumeUpdaterResult(bool& startupFailure, std::string& startupReason, bool& changed);

    /** @brief 清理相对当前版本已过期/不完整的持久化 state 字段。 */
    void sanitizePersistedState(bool& changed);

    /**
     * @brief 会话内按版本去重的 available 通知。
     * @param[in] version 新版本号。
     */
    void notifyAvailableOnce(const std::string& version);

    /**
     * @brief 会话内按版本去重的 ready 通知。
     * @param[in] version 已暂存版本号。
     */
    void notifyReadyOnce(const std::string& version);

    /**
     * @brief 发布 update.failed 通知（标题/正文按当前语言）。
     * @param[in] reason 失败原因。
     */
    void notifyFailed(const std::string& reason);

    /**
     * @brief 当前语言文本 helper（带中文 fallback）。
     * @param[in] key      i18n key。
     * @param[in] fallback 回退文本。
     * @return 当前语言的最终文本拷贝。
     */
    std::string tr(const char* key, const char* fallback) const;

    /** @brief 写一行插件日志（通过宿主 logger）。 */
    void logInfo(const std::string& message) const;
    /** @brief 写 WARN 日志。 */
    void logWarn(const std::string& message) const;

    const ShotHostServices* m_host = nullptr; /**< 宿主服务表。 */
    const AutoUpdateConfig* m_config = nullptr; /**< 插件配置。 */
    shot::I18n* m_i18n = nullptr;             /**< 语言表对象（非拥有）。 */
    UpdatePublisher* m_publisher = nullptr;    /**< 协议发布器（非拥有）。 */
    std::filesystem::path m_dataDir;           /**< 更新数据目录。 */
    std::string m_currentVersion;              /**< 当前宿主版本。 */
    UpdateStateStore m_stateStore;             /**< state.json 读写器。 */

    mutable std::mutex m_stateMutex;           /**< 保护 m_status 与 m_state。 */
    UpdateStatus m_status;                     /**< 最新状态快照。 */
    PersistedState m_state;                    /**< 持久化状态内存副本。 */

    std::mutex m_mutex;                        /**< 保护命令队列与 m_configPoke。 */
    std::condition_variable m_cv;              /**< 唤醒工作线程。 */
    std::deque<Command> m_commands;            /**< 待处理命令。 */
    bool m_configPoke = false;                 /**< 配置变化待处理。 */
    std::atomic<bool> m_stop{false};           /**< 停止/取消标记（传给网络/解压）。 */
    std::atomic<bool> m_installing{false};     /**< 已启动更新助手，状态机冻结。 */
    std::mutex m_launchMutex;                  /**< 串行化更新助手启动（worker/main）。 */
    std::thread m_thread;                      /**< 工作线程。 */
    bool m_started = false;                    /**< 工作线程是否已启动。 */

    // ---- 以下字段只由工作线程访问（start/stop 后不会再并发） ----
    bool m_busy = false;                       /**< 正在执行检查/下载（用于自动下载策略）。 */
    bool m_hasRelease = false;                 /**< m_release 是否有效。 */
    UpdateRelease m_release;                   /**< 已解析的待下载资产（运行期缓存）。 */
    std::set<std::string> m_notifiedAvailable; /**< 已通知 available 的版本。 */
    std::set<std::string> m_notifiedReady;     /**< 已通知 ready 的版本。 */
    bool m_autoCheckScheduled = false;         /**< 是否已安排下一次自动检查。 */
    std::chrono::steady_clock::time_point m_nextAutoCheck; /**< 下一次自动检查时间。 */
    bool m_autoDownloadPending = false;        /**< 配置刚打开自动下载时补触发一次。 */
    bool m_lastAutoCheck = true;               /**< 上次观察到的 auto_check。 */
    bool m_lastAutoDownload = true;            /**< 上次观察到的 auto_download。 */
};

}  // namespace auto_update
