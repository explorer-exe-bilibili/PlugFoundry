#include "host/hostRescan.h"

#include <chrono>
#include <cstdint>
#include <exception>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include "host/hostListCatalog.h"
#include "host/hostPluginRegistry.h"
#include "host/hostServices.h"
#include "host/pluginManager.h"

namespace {

/** @brief 监视线程的轮询间隔：1.5 秒，足够快又不至于频繁 stat 整个目录。 */
constexpr std::chrono::milliseconds kPollInterval{1500};
/** @brief 发现变化后的稳定窗口：等这么久再扫一次，两次一致才认为文件写完。 */
constexpr std::chrono::milliseconds kSettleDelay{250};

}  // namespace

namespace Host {

HostRescanController::HostRescanController(std::mutex& lifecycleMutex,
                                           Plugin::PluginManager& manager,
                                           HostListCatalog& listCatalog,
                                           HostPluginRegistry& pluginRegistry)
    : m_lifecycleMutex(lifecycleMutex),
      m_manager(manager),
      m_listCatalog(listCatalog),
      m_pluginRegistry(pluginRegistry) {}

HostRescanController::~HostRescanController() {
    // HostRuntime 析构里已经显式 stop 过一次；这里再 stop 是幂等的兜底，保证
    // "控制器析构 = 线程已 join、订阅已退"这条不变量不依赖调用顺序。
    stop();
}

bool HostRescanController::start(const std::string& pluginDir) {
    if (m_thread.joinable()) {
        return true;  // 幂等：重复 start 不重复起线程
    }
    m_stopRequested.store(false);
    m_rescanRequested.store(false);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_dir = pluginDir;
    }
    // 基线必须在起线程之前取：否则线程第一次轮询会把已有插件全当成"新增"。
    m_lastFingerprints.clear();
    if (!pluginDir.empty() && !scanPluginFiles(pluginDir, m_lastFingerprints)) {
        spdlog::warn("Plugin rescan monitor: 插件目录 {} 不可读，自动重扫不可用"
                     "（手动 {} 事件仍可触发）",
                     pluginDir, kPluginsRescanTopic);
    }
    m_subscribed = HostServices::eventBusSubscribe(nullptr, kPluginsRescanTopic,
                                                   &HostRescanController::onRescanEvent,
                                                   this) == 0;
    if (!m_subscribed) {
        spdlog::warn("HostRescan: 订阅 {} 失败，手动重扫不可用", kPluginsRescanTopic);
    }
    try {
        m_thread = std::thread(&HostRescanController::monitorLoop, this);
    } catch (const std::exception& e) {
        // 监视线程只是增强，起不来不应该影响宿主启动；手动事件路径仍然可用。
        spdlog::warn("HostRescan: 启动监视线程失败（{}），自动重扫不可用", e.what());
        return false;
    }
    spdlog::info("Plugin rescan monitor started: 目录 {}，轮询间隔 {} ms", pluginDir,
                 kPollInterval.count());
    return true;
}

void HostRescanController::stop() {
    if (m_subscribed) {
        HostServices::eventBusUnsubscribe(nullptr, this);
        m_subscribed = false;
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stopRequested.store(true);
    }
    m_wakeCv.notify_all();
    if (m_thread.joinable()) {
        m_thread.join();
    }
}

void HostRescanController::requestRescan() {
    m_rescanRequested.store(true);
    // 主循环没有工作可做时阻塞在 waitForActivity：重扫请求不走事件总线，
    // 必须显式唤醒 main 线程，否则要等 1 秒兜底超时才执行。
    HostServices::requestMainThreadWork();
}

bool HostRescanController::monitoring() const {
    return m_thread.joinable();
}

void HostRescanController::monitorLoop() {
    for (;;) {
        {
            // stop() 会置标志并 notify，所以退出时不用等满一个轮询周期。
            std::unique_lock<std::mutex> lock(m_mutex);
            if (m_wakeCv.wait_for(lock, kPollInterval,
                                  [this] { return m_stopRequested.load(); })) {
                return;
            }
        }
        const std::string dir = m_dir;
        if (dir.empty()) {
            continue;
        }
        std::map<std::string, PluginFileFingerprint> current;
        if (!scanPluginFiles(dir, current) || current == m_lastFingerprints) {
            continue;
        }
        // 稳定窗口：用户可能正在拷贝/替换 DLL，中途扫到的指纹不可信。等一小段
        // 再扫一次，两次一致才请求重扫；不一致说明写入还在继续，下一轮接着等。
        std::this_thread::sleep_for(kSettleDelay);
        std::map<std::string, PluginFileFingerprint> settled;
        if (!scanPluginFiles(dir, settled) || !(settled == current)) {
            continue;
        }
        m_lastFingerprints = std::move(settled);
        spdlog::info("Plugin rescan monitor: 检测到插件目录变化，请求主线程重扫");
        // 这里只登记请求 + 唤醒 main 线程：加载/卸载全部在 main 线程、生命周期锁内做。
        requestRescan();
    }
}

bool HostRescanController::applyPending() {
    if (!m_rescanRequested.exchange(false)) {
        return false;
    }
    // 整段持生命周期锁：与 init/tick 的插件调用纪律一致（插件回调只在这个线程、
    // 且目录服务不会并发调插件）。上面的 request 判断在锁外做，避免每轮 tick 抢锁。
    std::lock_guard<std::mutex> lock(m_lifecycleMutex);

    Plugin::PluginRescanReport report;
    // 卸载前先放掉列表目录的快照引用：快照里的 shared_ptr 会让被卸载实例活到下一次
    // 目录调用，导致 module->shutdown 早于实例 destroy（与 tick 启停路径同一条纪律）。
    m_listCatalog.dropSnapshots();
    const bool processed = m_manager.rescanPlugins(report);
    if (!processed || !report.hasChanges()) {
        return false;  // 目录没变，或全部被"消费者仍加载"挡住：不动列表与注册表
    }

    // 被卸载插件的列表贡献必须立刻清掉：否则托盘/设置页会留着死条目。
    // 替换后重新加载的插件会用自己的 create 重新贡献（lists.add 在下一轮分发生效）。
    for (const std::string& pluginId : report.unloadedIds) {
        m_listCatalog.removeOwner(pluginId);
    }
    // 新加载的插件先回灌已存配置，再重建清单（顺序反了设置页会先看到插件初值）。
    if (report.loadedAny()) {
        m_listCatalog.applyStoredLocked();
    }
    // rebuildConfigListLocked 结尾会顺带重建 plugin_list，设置页下一次刷新就能
    // 看到新增/删除/替换后的插件清单。
    m_listCatalog.rebuildConfigListLocked();
    m_pluginRegistry.refresh();
    for (const Plugin::PluginRescanChange& change : report.changes) {
        publishChanged(change);
    }
    spdlog::info("Plugin rescan: 已重建 config_list/plugin_list 并刷新注册表"
                 "（已安装记录 {} 条，发布 {} 条 {}）",
                 m_manager.getInstalledPlugins().size(), report.changes.size(),
                 kPluginsChangedTopic);
    return true;
}

void HostRescanController::onRescanEvent(void* user, const char* /*topic*/, const void* data,
                                         uint32_t len) {
    auto* controller = static_cast<HostRescanController*>(user);
    if (controller == nullptr) {
        return;
    }
    // v1 只认"请重扫"这一件事：空负载与 {"force":false} 都按普通重扫处理，未知字段
    // 忽略（以后加 force 时在这里解析）。回调在宿主 main 线程执行，日志安全。
    (void)data;
    spdlog::info("Plugin rescan: 收到 {} 事件（负载 {} 字节），请求重扫", kPluginsRescanTopic,
                 len);
    controller->requestRescan();
}

void HostRescanController::publishChanged(const Plugin::PluginRescanChange& change) {
    // 格式必须与 HostPluginRegistry::publishChanged 完全一致（SETTINGS.md §3.2）：
    // 设置页按同一套字段解析，删/增/替换与启停走同一条刷新路径。
    nlohmann::json payload;
    payload["plugin"] = change.id;
    payload["enabled"] = change.state == SHOT_PLUGIN_STATE_LOADED;
    payload["state"] = change.state;
    payload["reason"] = change.reason.localized();
    const std::string text = payload.dump();
    HostServices::eventBusPublish(nullptr, kPluginsChangedTopic, text.data(),
                                  static_cast<uint32_t>(text.size()));
}

}  // namespace Host
