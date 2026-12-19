// auto_update 引擎核心：生命周期、工作线程循环、状态/持久化与通知去重。
// 检查/下载/安装的具体动作分别在 update_engine_check.cpp /
// update_engine_download.cpp / update_engine_install.cpp 里。

#include "update_engine.h"

#include <cstring>
#include <utility>

#include <nlohmann/json.hpp>

#include "auto_update_config.h"
#include "shot_plugin_helpers.h"
#include "update_paths.h"
#include "update_publisher.h"
#include "update_text.h"
#include "update_version.h"

#ifndef PLUGFOUNDRY_VERSION
#define PLUGFOUNDRY_VERSION "0.3.0"
#endif

namespace auto_update {
namespace {

// 首次自动检查留出启动缓冲：避免和插件加载/托盘初始化抢时间，也避免每次启动
// 刚开始就产生网络请求（手动检查与测试事件不受这个延迟限制）。
constexpr auto kInitialCheckDelay = std::chrono::seconds(30);

/** @brief 安全读取 JSON 整数字段。 */
std::int64_t readIntField(const nlohmann::json& doc, const char* key, std::int64_t fallback) {
    const auto it = doc.find(key);
    if (it == doc.end() || !it->is_number_integer()) {
        return fallback;
    }
    return it->get<std::int64_t>();
}

}  // namespace

UpdateEngine::UpdateEngine(const ShotHostServices* host, const AutoUpdateConfig* config,
                           shot::I18n* i18n, UpdatePublisher* publisher,
                           std::filesystem::path dataDir)
    : m_host(host),
      m_config(config),
      m_i18n(i18n),
      m_publisher(publisher),
      m_dataDir(std::move(dataDir)),
      m_currentVersion(currentVersion()),
      m_stateStore(UpdatePaths::stateFile(m_dataDir)) {}

UpdateEngine::~UpdateEngine() { stop(); }

const char* UpdateEngine::currentVersion() { return PLUGFOUNDRY_VERSION; }

void UpdateEngine::logInfo(const std::string& message) const {
    shot::Logger(m_host).info("[auto_update] " + message);
}

void UpdateEngine::logWarn(const std::string& message) const {
    shot::Logger(m_host).warn("[auto_update] " + message);
}

std::string UpdateEngine::tr(const char* key, const char* fallback) const {
    if (m_i18n == nullptr) {
        return std::string(fallback);
    }
    return std::string(m_i18n->tr(key, fallback));
}

UpdateStatus UpdateEngine::statusSnapshot() const {
    std::lock_guard<std::mutex> lock(m_stateMutex);
    return m_status;
}

void UpdateEngine::persistState() {
    PersistedState copy;
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        copy = m_state;
    }
    std::string error;
    if (!m_stateStore.save(copy, error)) {
        logWarn("保存更新状态文件失败：" + error);
    }
}

void UpdateEngine::publishStatus(UpdatePhase phase, const std::string& latestVersion,
                                 const std::string& action, bool hasProgress, int progress,
                                 const std::string& message) {
    UpdateStatus snapshot;
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        m_status.phase = phase;
        m_status.currentVersion = m_currentVersion;
        m_status.latestVersion = latestVersion;
        m_status.action = action;
        m_status.hasProgress = hasProgress;
        m_status.progress = progress;
        m_status.message = message;
        m_status.lastCheckedAt = m_state.lastCheckedAt;
        snapshot = m_status;
    }
    m_publisher->publishStatus(snapshot);
    m_publisher->setTrayAction(snapshot.action);
}

void UpdateEngine::notifyAvailableOnce(const std::string& version) {
    if (version.empty() || m_notifiedAvailable.find(version) != m_notifiedAvailable.end()) {
        return;
    }
    m_notifiedAvailable.insert(version);
    const std::string title = tr("update.notify.available.title", "发现新版本");
    const std::string body = tr("update.notify.available.body_prefix", "新版本 ") + version +
                             tr("update.notify.available.body_suffix",
                                " 已可下载。下载完成后可在托盘或设置页选择「重启并安装更新」。");
    m_publisher->publishNotification("update.available", title, body);
    logInfo("已发送 available 通知：v" + version);
}

void UpdateEngine::notifyReadyOnce(const std::string& version) {
    if (version.empty() || m_notifiedReady.find(version) != m_notifiedReady.end()) {
        return;
    }
    m_notifiedReady.insert(version);
    const std::string title = tr("update.notify.ready.title", "更新已就绪");
    const std::string body = tr("update.notify.ready.body_prefix", "新版本 ") + version +
                             tr("update.notify.ready.body_suffix",
                                " 已下载并通过校验，点击托盘或设置页的「重启并安装更新」即可安装。");
    m_publisher->publishNotification("update.ready", title, body);
    logInfo("已发送 ready 通知：v" + version);
}

void UpdateEngine::notifyFailed(const std::string& reason) {
    std::string safe = TextCodec::sanitizeUtf8(reason);
    if (safe.size() > 1500) {
        safe.resize(1500);
        safe = TextCodec::sanitizeUtf8(safe);
        safe += "…";
    }
    const std::string title = tr("update.notify.failed.title", "更新失败");
    const std::string body = tr("update.notify.failed.body_prefix", "更新失败：") + safe;
    m_publisher->publishNotification("update.failed", title, body);
    logInfo("已发送 failed 通知：" + safe);
}

void UpdateEngine::consumeUpdaterResult(bool& startupFailure, std::string& startupReason,
                                        bool& changed) {
    startupFailure = false;
    startupReason.clear();
    const std::filesystem::path resultPath = UpdatePaths::resultFile(m_dataDir);
    std::error_code ec;
    if (!std::filesystem::is_regular_file(resultPath, ec)) {
        return;
    }
    std::string text;
    std::string readError;
    if (!UpdatePaths::readFileBytes(resultPath, 64 * 1024, text, readError)) {
        logWarn("读取更新助手结果失败：" + readError);
        return;
    }
    nlohmann::json doc = nlohmann::json::parse(text, nullptr, false);
    if (doc.is_discarded() || !doc.is_object()) {
        logWarn("更新助手结果文件不是合法 JSON，已忽略");
        return;
    }
    const auto okIt = doc.find("ok");
    if (okIt == doc.end() || !okIt->is_boolean()) {
        logWarn("更新助手结果文件缺少 ok 字段，已忽略");
        return;
    }
    const bool ok = okIt->get<bool>();
    const std::int64_t finishedAt = readIntField(doc, "finished_at", 0);
    const std::string version =
        doc.contains("version") && doc["version"].is_string() ? doc["version"].get<std::string>()
                                                               : std::string();
    const std::string stage =
        doc.contains("stage") && doc["stage"].is_string() ? doc["stage"].get<std::string>()
                                                           : std::string();
    const std::string reason =
        doc.contains("reason") && doc["reason"].is_string() ? doc["reason"].get<std::string>()
                                                             : std::string();
    const std::string warning =
        doc.contains("warning") && doc["warning"].is_string() ? doc["warning"].get<std::string>()
                                                               : std::string();
    std::lock_guard<std::mutex> lock(m_stateMutex);
    if (finishedAt <= m_state.lastReportedResultAt) {
        return;  // 已处理过的结果，不重复通知
    }
    m_state.lastReportedResultAt = finishedAt;
    changed = true;
    if (ok) {
        logInfo("上次更新安装成功" + (version.empty() ? "" : ("（v" + version + "）")) +
                (warning.empty() ? "" : ("；警告：" + warning)));
        if (m_state.lastErrorStage == "install") {
            m_state.lastError.clear();
            m_state.lastErrorStage.clear();
        }
    } else {
        const std::string detail =
            (stage.empty() ? std::string() : ("阶段 " + stage + "：")) +
            (reason.empty() ? std::string("未知错误") : reason);
        startupReason = detail;
        startupFailure = true;
        m_state.lastError = "上次安装更新失败：" + detail;
        m_state.lastErrorStage = "install";
        logWarn("上次更新安装失败：" + detail);
    }
}

void UpdateEngine::sanitizePersistedState(bool& changed) {
    SemVersion current;
    const bool currentValid = parseSemVersion(m_currentVersion, current);
    const auto isNewer = [&](const std::string& versionText, SemVersion& out) {
        if (!currentValid || !parseSemVersion(versionText, out)) {
            return false;
        }
        return compareSemVersion(out, current) > 0;
    };
    if (!m_state.stagedVersion.empty()) {
        SemVersion staged;
        const bool valid =
            isNewer(m_state.stagedVersion, staged) &&
            (m_state.latestVersion.empty() || m_state.latestVersion == m_state.stagedVersion) &&
            UpdatePaths::isValidStage(UpdatePaths::stageDir(m_dataDir, m_state.stagedVersion));
        if (!valid) {
            m_state.stagedVersion.clear();
            m_state.stagedSha256.clear();
            m_state.stagedSize = 0;
            changed = true;
        }
    }
    if (!m_state.latestVersion.empty()) {
        SemVersion latest;
        bool valid = isNewer(m_state.latestVersion, latest);
        if (!m_state.stagedVersion.empty() && m_state.stagedVersion == m_state.latestVersion) {
            valid = true;
        }
        if (!valid) {
            m_state.latestVersion.clear();
            changed = true;
        }
    }
    if (!m_state.stagedVersion.empty() && m_state.latestVersion != m_state.stagedVersion) {
        m_state.latestVersion = m_state.stagedVersion;
        changed = true;
    }
}

bool UpdateEngine::start() {
    if (m_started) {
        return true;
    }
    std::string warning;
    PersistedState loaded = m_stateStore.load(warning);
    if (!warning.empty()) {
        logWarn("读取更新状态文件：" + warning);
    }
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        m_state = std::move(loaded);
    }
    bool startupFailure = false;
    std::string startupReason;
    bool changed = false;
    consumeUpdaterResult(startupFailure, startupReason, changed);
    sanitizePersistedState(changed);
    if (changed) {
        persistState();
    }
    UpdateStatus initial;
    initial.currentVersion = m_currentVersion;
    initial.lastCheckedAt = m_state.lastCheckedAt;
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        if (!m_state.stagedVersion.empty()) {
            initial.phase = startupFailure ? UpdatePhase::Error : UpdatePhase::Ready;
            initial.latestVersion = m_state.stagedVersion;
            initial.action = "install";
            initial.hasProgress = true;
            initial.progress = 100;
            if (startupFailure) {
                initial.message = m_state.lastError;
            }
        } else if (!m_state.latestVersion.empty()) {
            initial.phase = UpdatePhase::Available;
            initial.latestVersion = m_state.latestVersion;
            initial.action = "download";
            if (!m_state.lastError.empty()) {
                initial.message = m_state.lastError;
            }
        } else if (!m_state.lastError.empty()) {
            initial.phase = UpdatePhase::Error;
            initial.action = "none";
            initial.message = m_state.lastError;
        } else {
            initial.phase = UpdatePhase::Idle;
            initial.action = "none";
        }
        m_status = initial;
    }
    m_publisher->publishStatus(initial);
    m_publisher->setTrayAction(initial.action);
    if (startupFailure) {
        notifyFailed(startupReason);
    }
    logInfo(std::string("状态机初始化完成：版本 ") + m_currentVersion + "，状态 " +
            updatePhaseName(initial.phase));
    m_lastAutoCheck = m_config->autoCheck();
    m_lastAutoDownload = m_config->autoDownload();
    m_autoCheckScheduled = false;
    m_autoDownloadPending = false;
    if (m_lastAutoCheck) {
        m_autoCheckScheduled = true;
        m_nextAutoCheck = std::chrono::steady_clock::now() + kInitialCheckDelay;
    } else if (m_lastAutoDownload && initial.action == "download") {
        m_autoDownloadPending = true;
    }
    m_stop.store(false);
    m_started = true;
    try {
        m_thread = std::thread(&UpdateEngine::workerMain, this);
    } catch (const std::exception& exception) {
        m_started = false;
        logWarn(std::string("启动更新工作线程失败：") + exception.what());
        return false;
    }
    return true;
}

void UpdateEngine::stop() {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_started) {
            return;
        }
        m_stop.store(true);
    }
    m_cv.notify_all();
    if (m_thread.joinable()) {
        m_thread.join();
    }
    m_started = false;
}

void UpdateEngine::requestCheck(bool manual) {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_stop.load(std::memory_order_relaxed)) {
            return;
        }
        m_commands.push_back(Command{CommandType::Check, manual});
    }
    m_cv.notify_all();
}

void UpdateEngine::requestAction() {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_stop.load(std::memory_order_relaxed)) {
            return;
        }
        m_commands.push_back(Command{CommandType::Action, true});
    }
    m_cv.notify_all();
}

void UpdateEngine::pokeConfig() {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_configPoke = true;
    }
    m_cv.notify_all();
}

void UpdateEngine::handleConfigTransitions() {
    const bool autoCheck = m_config->autoCheck();
    const bool autoDownload = m_config->autoDownload();
    const auto now = std::chrono::steady_clock::now();
    if (autoCheck && !m_lastAutoCheck) {
        if (!m_autoCheckScheduled ||
            m_nextAutoCheck > now + std::chrono::seconds(1)) {
            m_nextAutoCheck = now + std::chrono::seconds(1);
            m_autoCheckScheduled = true;
        }
    } else if (!autoCheck && m_lastAutoCheck) {
        m_autoCheckScheduled = false;
    }
    if (!m_lastAutoDownload && autoDownload && !m_busy && !m_installing.load()) {
        const UpdateStatus status = statusSnapshot();
        if (status.action == "download") {
            m_autoDownloadPending = true;
        }
    }
    m_lastAutoCheck = autoCheck;
    m_lastAutoDownload = autoDownload;
}

void UpdateEngine::executeCommand(const Command& command) {
    if (m_installing.load()) {
        return;
    }
    if (command.type == CommandType::Check) {
        runCheck(command.manual);
    } else {
        runAction();
    }
}

void UpdateEngine::runAction() {
    const UpdateStatus status = statusSnapshot();
    if (status.action == "download") {
        runDownload();
    } else if (status.action == "install") {
        runInstall(true);
    } else {
        logInfo("当前没有可执行的更新动作（状态 " + std::string(updatePhaseName(status.phase)) + "）");
    }
}

void UpdateEngine::workerMain() {
    for (;;) {
        if (m_stop.load(std::memory_order_relaxed)) {
            break;
        }
        const auto now = std::chrono::steady_clock::now();
        if (m_autoCheckScheduled && now >= m_nextAutoCheck) {
            m_autoCheckScheduled = false;
            if (!m_installing.load()) {
                runCheck(false);
            }
            continue;
        }
        if (m_autoDownloadPending) {
            m_autoDownloadPending = false;
            if (m_lastAutoDownload && !m_busy && !m_installing.load()) {
                const UpdateStatus status = statusSnapshot();
                if (status.action == "download") {
                    runDownload();
                }
            }
            continue;
        }
        Command command;
        bool hasCommand = false;
        bool poke = false;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            const auto ready = [this]() {
                return m_stop.load(std::memory_order_relaxed) || !m_commands.empty() ||
                       m_configPoke;
            };
            if (m_autoCheckScheduled) {
                m_cv.wait_until(lock, m_nextAutoCheck, ready);
            } else {
                m_cv.wait(lock, ready);
            }
            if (m_stop.load(std::memory_order_relaxed)) {
                break;
            }
            if (!m_commands.empty()) {
                command = m_commands.front();
                m_commands.pop_front();
                hasCommand = true;
            }
            if (m_configPoke) {
                m_configPoke = false;
                poke = true;
            }
        }
        if (poke) {
            handleConfigTransitions();
        }
        if (hasCommand) {
            executeCommand(command);
        }
    }
}

}  // namespace auto_update
