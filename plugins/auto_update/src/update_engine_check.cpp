// 更新检查动作：调用 Alist/OpenList 更新源、更新 last_checked_at/状态/通知，
// 发现更高版本且 auto_download 开启时立即继续下载暂存。

#include "update_engine.h"

#include <string>

#include "auto_update_config.h"
#include "shot_plugin_helpers.h"
#include "update_feed.h"
#include "update_paths.h"
#include "update_publisher.h"
#include "update_text.h"
#include "update_version.h"

namespace auto_update {
namespace {

constexpr auto kPeriodicCheckInterval = std::chrono::hours(24);

}  // namespace

void UpdateEngine::runCheck(bool manual) {
    if (m_stop.load(std::memory_order_relaxed) || m_installing.load()) {
        return;
    }
    m_busy = true;
    const char* modeText = manual ? "手动" : "自动";
    logInfo(std::string("开始") + modeText + "检查更新");
    const UpdateStatus before = statusSnapshot();
    // 检查期间状态为 checking；先保留已知的 latest_version 与 action=none，避免误触发动作。
    publishStatus(UpdatePhase::Checking, before.latestVersion, "none", false, 0, "");

    FeedClient feed;
    bool hasUpdate = false;
    UpdateRelease release;
    std::string error;
    const bool ok = feed.resolveLatest(m_currentVersion, &m_stop, hasUpdate, release, error);
    m_busy = false;
    if (m_stop.load(std::memory_order_relaxed)) {
        logInfo(std::string(modeText) + "检查更新已取消（宿主退出）");
        return;
    }
    const std::int64_t now = UpdatePaths::unixNow();

    // 自动检查失败时重排下一次周期检查；手动检查不重置自动节奏。
    const auto scheduleNextAutoCheck = [this]() {
        if (m_lastAutoCheck) {
            m_autoCheckScheduled = true;
            m_nextAutoCheck = std::chrono::steady_clock::now() + kPeriodicCheckInterval;
        }
    };

    if (!ok) {
        logWarn(std::string(modeText) + "检查更新失败：" + error);
        UpdatePhase phase = UpdatePhase::Error;
        std::string latest;
        std::string action = "none";
        bool hasProgress = false;
        int progress = 0;
        {
            std::lock_guard<std::mutex> lock(m_stateMutex);
            m_state.lastCheckedAt = now;
            m_state.lastError = error;
            m_state.lastErrorStage = "check";
            const bool stageValid =
                !m_state.stagedVersion.empty() &&
                UpdatePaths::isValidStage(UpdatePaths::stageDir(m_dataDir, m_state.stagedVersion));
            if (stageValid) {
                phase = UpdatePhase::Ready;
                latest = m_state.stagedVersion;
                action = "install";
                hasProgress = true;
                progress = 100;
            } else if (!m_state.latestVersion.empty()) {
                phase = UpdatePhase::Available;
                latest = m_state.latestVersion;
                action = "download";
            } else {
                phase = UpdatePhase::Error;
            }
        }
        persistState();
        publishStatus(phase, latest, action, hasProgress, progress, error);
        m_publisher->publishUpdateFailed("check", error);
        if (manual) {
            notifyFailed(error);
        }
        scheduleNextAutoCheck();
        return;
    }

    bool stagedReady = false;
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        m_state.lastCheckedAt = now;
        m_state.lastError.clear();
        m_state.lastErrorStage.clear();
        if (!hasUpdate) {
            m_state.latestVersion.clear();
            m_state.stagedVersion.clear();
            m_state.stagedSha256.clear();
            m_state.stagedSize = 0;
        } else {
            m_state.latestVersion = release.version;
            const bool stageMatches =
                m_state.stagedVersion == release.version &&
                UpdatePaths::isValidStage(UpdatePaths::stageDir(m_dataDir, release.version)) &&
                (m_state.stagedSha256.empty() || m_state.stagedSha256 == release.sha256);
            if (!stageMatches) {
                m_state.stagedVersion.clear();
                m_state.stagedSha256.clear();
                m_state.stagedSize = 0;
            } else {
                stagedReady = true;
            }
        }
    }
    persistState();

    if (!hasUpdate) {
        m_hasRelease = false;
        m_release = UpdateRelease{};
        publishStatus(UpdatePhase::UpToDate, "", "none", false, 0, "");
        m_publisher->publishUpdateChecked("up_to_date", m_currentVersion, "");
        logInfo("检查更新完成：已是最新版本");
        scheduleNextAutoCheck();
        return;
    }

    m_release = release;
    m_hasRelease = true;
    m_publisher->publishUpdateChecked("available", m_currentVersion, release.version);
    if (stagedReady) {
        publishStatus(UpdatePhase::Ready, release.version, "install", true, 100, "");
        logInfo("检查更新完成：发现新版本 v" + release.version + "（已暂存就绪，等待用户确认安装）");
        scheduleNextAutoCheck();
        return;
    }

    publishStatus(UpdatePhase::Available, release.version, "download", false, 0, "");
    logInfo("检查更新完成：发现新版本 v" + release.version + "（来源 " + release.source +
            "，大小 " + std::to_string(release.size) + " 字节）");
    notifyAvailableOnce(release.version);
    scheduleNextAutoCheck();
    if (m_config->autoDownload() && !m_stop.load() && !m_installing.load()) {
        runDownload();
    }
}

}  // namespace auto_update
