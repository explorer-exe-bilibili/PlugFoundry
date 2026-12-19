// AutoUpdatePlugin 实现：生命周期、i18n 初始化、列表贡献、事件订阅与配置转发。

#include "auto_update_plugin.h"

#include <filesystem>
#include <string>
#include <system_error>

#include "shot_plugin_helpers.h"
#include "update_engine.h"
#include "update_lang.h"
#include "update_paths.h"
#include "update_publisher.h"

namespace auto_update {
namespace {

const char kOwnerId[] = "auto_update.main";

}  // namespace

AutoUpdatePlugin::AutoUpdatePlugin() = default;

AutoUpdatePlugin::~AutoUpdatePlugin() { stop(); }

bool AutoUpdatePlugin::start(const ShotHostServices* host) {
    m_host = host;
    shot::Logger logger(host);
    m_i18n = std::make_unique<shot::I18n>(host, kOwnerId);
    if (!m_i18n->loadTables(UpdateLang::tables(), UpdateLang::tableCount())) {
        logger.warn("[auto_update] 语言表加载失败，界面文案回退为 key 或中文");
    }
    m_publisher = std::make_unique<UpdatePublisher>(host);
    m_publisher->publishInitialContributions();

    std::filesystem::path dataDir;
    std::string dataError;
    if (!UpdatePaths::resolveDataDir(dataDir, dataError)) {
        // 极端环境（无 LOCALAPPDATA 等）兜底到系统临时目录，保证插件仍能加载并报状态。
        logger.warn("[auto_update] 解析更新数据目录失败：" + dataError + "；回退到临时目录");
        std::error_code ec;
        const std::filesystem::path tempRoot = std::filesystem::temp_directory_path(ec);
        dataDir = (ec ? std::filesystem::path(L".") : tempRoot) / L"PlugFoundry";
    }
    m_engine = std::make_unique<UpdateEngine>(host, &m_config, m_i18n.get(), m_publisher.get(),
                                              dataDir);
    const bool engineStarted = m_engine->start();
    if (!engineStarted) {
        logger.warn("[auto_update] 更新工作线程未能启动，自动更新不可用");
    }

    shot::EventBus bus(host);
    const bool checkSubscribed = bus.subscribe("update.check", &AutoUpdatePlugin::onCheckEvent, this);
    const bool actionSubscribed =
        bus.subscribe("update.action", &AutoUpdatePlugin::onActionEvent, this);
    const bool quitSubscribed = bus.subscribe("app.quit", &AutoUpdatePlugin::onAppQuitEvent, this);
    m_subscribed = checkSubscribed || actionSubscribed || quitSubscribed;
    if (!checkSubscribed || !actionSubscribed || !quitSubscribed) {
        logger.warn("[auto_update] 事件订阅不完整（宿主可能没有事件总线），部分自动更新功能不可用");
    }
    logger.info(std::string("[auto_update] 插件已启动，当前版本 ") + UpdateEngine::currentVersion());
    return engineStarted && checkSubscribed && actionSubscribed;
}

void AutoUpdatePlugin::stop() {
    if (m_subscribed && m_host != nullptr) {
        shot::EventBus bus(m_host);
        bus.unsubscribe(this);
    }
    m_subscribed = false;
    if (m_engine) {
        m_engine->stop();
        m_engine.reset();
    }
    m_publisher.reset();
    m_i18n.reset();
    m_host = nullptr;
}

std::uint32_t AutoUpdatePlugin::configCount() const noexcept { return m_config.configCount(); }

std::int32_t AutoUpdatePlugin::configDesc(std::uint32_t index, ShotConfigDesc* out) const {
    return m_config.configDesc(index, out);
}

std::int32_t AutoUpdatePlugin::getConfig(const char* key, char* buf, std::uint32_t bufSize) const {
    return m_config.getValue(key, buf, bufSize);
}

std::int32_t AutoUpdatePlugin::setConfig(const char* key, const char* value) {
    const std::int32_t result = m_config.setValue(key, value);
    if (result == 0 && m_engine) {
        m_engine->pokeConfig();
    }
    return result;
}

void AutoUpdatePlugin::onCheckEvent(void* user, const char* /*topic*/, const void* /*data*/,
                                    std::uint32_t /*len*/) {
    auto* plugin = static_cast<AutoUpdatePlugin*>(user);
    if (plugin != nullptr && plugin->m_engine) {
        plugin->m_engine->requestCheck(true);
    }
}

void AutoUpdatePlugin::onActionEvent(void* user, const char* /*topic*/, const void* /*data*/,
                                     std::uint32_t /*len*/) {
    auto* plugin = static_cast<AutoUpdatePlugin*>(user);
    if (plugin != nullptr && plugin->m_engine) {
        plugin->m_engine->requestAction();
    }
}

void AutoUpdatePlugin::onAppQuitEvent(void* user, const char* /*topic*/, const void* /*data*/,
                                      std::uint32_t /*len*/) {
    auto* plugin = static_cast<AutoUpdatePlugin*>(user);
    if (plugin != nullptr && plugin->m_engine) {
        plugin->m_engine->autoInstallOnQuit();
    }
}

}  // namespace auto_update
