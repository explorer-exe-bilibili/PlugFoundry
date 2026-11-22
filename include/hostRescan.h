#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <thread>

#include "hostRescanFingerprint.h"

namespace Host {

class HostListCatalog;
class HostPluginRegistry;

}  // namespace Host

namespace Plugin {

class PluginManager;
struct PluginRescanChange;

}  // namespace Plugin

namespace Host {

/**
 * @brief 手动触发一次插件目录重扫的事件主题。
 *
 * 负载为空，或 `{"force":false}`（v1 只实现普通重扫，force 保留给以后"目录没变也
 * 重新加载"的语义）。settings_ui 以后可以加一个"重新扫描插件"按钮来发布它；
 * 本轮只把事件与日志做好。
 */
inline constexpr char kPluginsRescanTopic[] = "plugins.rescan";

/**
 * @brief 插件状态变化通知主题；负载格式与 HostPluginRegistry 发出的完全一致
 *        （`{"plugin","enabled","state","reason"}`，见 document/SETTINGS.md §3.2）。
 */
inline constexpr char kPluginsChangedTopic[] = "plugins.changed";

/**
 * @brief 插件目录热重扫控制器：后台监视线程 + main 线程应用。
 *
 * 解决的问题：宿主常驻运行期间，用户往 `plugins/` 里新增/删除/替换插件包后，
 * 不必重启宿主。拆成两半，因为线程边界是这里唯一的安全边界：
 *
 *  - **监视线程**每 1.5 秒扫描 `plugins/*.dll` 的 (路径, 大小, mtime) 指纹，发现
 *    变化只置请求标志 + `HostServices::requestMainThreadWork()` 唤醒主循环。
 *    它**绝不碰 PluginManager / 列表目录 / 注册表**，也不加载任何 DLL。
 *  - **main 线程的 applyPending()** 在生命周期锁内调用 PluginManager::rescanPlugins，
 *    然后重建 config_list/plugin_list、刷新注册表、按变化发 `plugins.changed`。
 *    与 init/tick 的插件调用纪律完全一致（插件回调只发生在 main 线程）。
 *
 * 手动入口：订阅 `plugins.rescan` 事件（任意线程可 publish，回调在 main 线程跑，
 * 同样只置标志）。自动与手动共用 applyPending，所以两条路径的日志与通知一致。
 *
 * 生命周期：HostRuntime 在 init 成功后 start()，析构时**先 stop() 再 unloadAll()**，
 * 保证没有监视线程在插件卸载之后还发起重扫；stop() 会 join，不产生悬空回调。
 */
class HostRescanController {
public:
    /**
     * @brief 绑定运行期对象；不启动线程、不订阅事件。
     * @param[in] lifecycleMutex  HostRuntime 的生命周期锁（与列表目录/启停共用）。
     * @param[in] manager         插件管理器（只在 main 线程调用）。
     * @param[in] listCatalog     通用列表目录（main 线程持锁调用）。
     * @param[in] pluginRegistry  插件注册表（main 线程刷新快照）。
     */
    HostRescanController(std::mutex& lifecycleMutex, Plugin::PluginManager& manager,
                         HostListCatalog& listCatalog, HostPluginRegistry& pluginRegistry);
    /** @brief 停止监视线程并退订；等价于 stop()。 */
    ~HostRescanController();

    /** @brief 禁止拷贝：控制器持有唯一的监视线程与订阅。 */
    HostRescanController(const HostRescanController&) = delete;
    /** @brief 禁止赋值：控制器持有唯一的监视线程与订阅。 */
    HostRescanController& operator=(const HostRescanController&) = delete;

    /**
     * @brief 启动监视线程并订阅 `plugins.rescan`（只允许 main 线程调用，幂等）。
     * @param[in] pluginDir 插件目录；空串时只保留手动触发能力。
     * @return true = 监视线程已启动（或本来就在跑）；false = 目录不可读或线程起不来，
     *         此时手动 `plugins.rescan` 仍可用。
     */
    bool start(const std::string& pluginDir);

    /**
     * @brief 停止并 join 监视线程、退订 `plugins.rescan`（可重复调用）。
     *
     * @note HostRuntime 必须在 unloadAll() 之前调用，否则监视线程可能在卸载之后
     *       还发起一次重扫；虽然它不碰插件，但会留下无意义的日志与唤醒。
     */
    void stop();

    /**
     * @brief 请求一次重扫（任意线程可调）：只置标志并唤醒 main 循环。
     *
     * 典型调用方：`plugins.rescan` 事件回调、监视线程。
     */
    void requestRescan();

    /**
     * @brief 执行一次重扫（只允许 main 线程调用）。
     *
     * 整段持有生命周期锁：dropSnapshots（放掉列表目录里的实例引用）→
     * PluginManager::rescanPlugins → 清理被卸载插件的列表贡献 → 回灌新插件配置 →
     * 重建 config_list/plugin_list → 刷新注册表 → 逐条发布 `plugins.changed`。
     *
     * @return true = 有插件状态变化并已应用（调用方需要把宿主配置标记为脏，
     *         新插件的默认配置要落盘）。
     */
    bool applyPending();

    /** @brief 监视线程是否在跑（只允许 main 线程调用）。 */
    bool monitoring() const;

private:
    /** @brief 监视线程主体：轮询指纹，检测到变化只置标志 + 唤醒 main 线程。 */
    void monitorLoop();

    /**
     * @brief 事件总线回调：`plugins.rescan` → requestRescan（回调在 main 线程执行）。
     * @param[in] user  this 指针。
     * @param[in] topic 主题（恒为 kPluginsRescanTopic）。
     * @param[in] data  负载字节；可为 nullptr。
     * @param[in] len   负载字节数。
     */
    static void onRescanEvent(void* user, const char* topic, const void* data, uint32_t len);

    /**
     * @brief 发布一条 `plugins.changed`（负载格式与 HostPluginRegistry 一致）。
     * @param[in] change 变化；state 与 reason 原样投影。
     */
    static void publishChanged(const Plugin::PluginRescanChange& change);

    std::mutex& m_lifecycleMutex;              /**< 与 HostRuntime 共用的生命周期锁 */
    Plugin::PluginManager& m_manager;          /**< 只在 main 线程调用 */
    HostListCatalog& m_listCatalog;            /**< main 线程持锁调用 */
    HostPluginRegistry& m_pluginRegistry;      /**< main 线程刷新快照 */

    std::thread m_thread;                      /**< 监视线程；只在 start/stop 里动 */
    mutable std::mutex m_mutex;                /**< 保护 m_stopRequested 的等待与唤醒 */
    std::condition_variable m_wakeCv;          /**< stop() 可打断轮询等待，join 不等满周期 */
    std::string m_dir;                         /**< 监视目录；start 之后只读 */
    /** 监视线程自己的基线指纹；只有监视线程读写（start 在起线程前初始化）。 */
    std::map<std::string, PluginFileFingerprint> m_lastFingerprints;
    std::atomic<bool> m_rescanRequested{false};/**< 有重扫请求；main 线程 exchange 取走 */
    std::atomic<bool> m_stopRequested{false};  /**< 退出请求；stop() 置位并唤醒 */
    bool m_subscribed = false;                 /**< 是否已订阅 plugins.rescan */
};

}  // namespace Host
