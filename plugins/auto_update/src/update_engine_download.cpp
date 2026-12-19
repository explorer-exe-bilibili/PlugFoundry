// 下载/校验/解包暂存动作：调用 UpdateDownloader，维护 downloading→ready/error 状态机。

#include "update_engine.h"

#include <string>

#include "shot_plugin_helpers.h"
#include "update_downloader.h"
#include "update_feed.h"
#include "update_paths.h"
#include "update_publisher.h"
#include "update_version.h"

namespace auto_update {

void UpdateEngine::handleDownloadFailure(const std::string& stage, const std::string& reason) {
    logWarn("下载/暂存更新失败（" + stage + "）：" + reason);
    // raw_url 可能带签名/会过期；清掉缓存，用户重试时重新向更新源解析资产。
    m_hasRelease = false;
    std::string latest;
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        m_state.lastError = reason;
        m_state.lastErrorStage = stage;
        m_state.stagedVersion.clear();
        m_state.stagedSha256.clear();
        m_state.stagedSize = 0;
        latest = m_state.latestVersion;
    }
    persistState();
    const std::string action = latest.empty() ? "none" : "download";
    publishStatus(UpdatePhase::Error, latest, action, false, 0, reason);
    m_publisher->publishUpdateFailed(stage, reason);
    notifyFailed(reason);
}

void UpdateEngine::runDownload() {
    if (m_stop.load(std::memory_order_relaxed) || m_installing.load()) {
        return;
    }
    const UpdateStatus status = statusSnapshot();
    if (status.action != "download") {
        logInfo("当前状态不可下载（" + std::string(updatePhaseName(status.phase)) + "）");
        return;
    }
    if (status.latestVersion.empty()) {
        logWarn("没有可下载的更新版本");
        return;
    }
    m_busy = true;
    UpdateRelease release;
    const bool cached = m_hasRelease && m_release.version == status.latestVersion;
    if (cached) {
        release = m_release;
    } else {
        logInfo("解析更新源资产：v" + status.latestVersion);
        FeedClient feed;
        std::string error;
        const bool resolved = feed.resolveVersion(status.latestVersion, &m_stop, release, error);
        if (m_stop.load(std::memory_order_relaxed)) {
            m_busy = false;
            logInfo("解析更新包已取消（宿主退出）");
            return;
        }
        if (!resolved) {
            m_busy = false;
            handleDownloadFailure("download", "解析更新包失败：" + error);
            return;
        }
        m_release = release;
        m_hasRelease = true;
    }
    if (m_stop.load(std::memory_order_relaxed)) {
        m_busy = false;
        return;
    }
    bool alreadyStaged = false;
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        if (m_state.stagedVersion == release.version &&
            UpdatePaths::isValidStage(UpdatePaths::stageDir(m_dataDir, release.version)) &&
            (m_state.stagedSha256.empty() || m_state.stagedSha256 == release.sha256)) {
            alreadyStaged = true;
        } else {
            m_state.stagedVersion.clear();
            m_state.stagedSha256.clear();
            m_state.stagedSize = 0;
        }
        m_state.latestVersion = release.version;
        m_state.lastError.clear();
        m_state.lastErrorStage.clear();
    }
    persistState();
    if (alreadyStaged) {
        m_busy = false;
        publishStatus(UpdatePhase::Ready, release.version, "install", true, 100, "");
        logInfo("更新 v" + release.version + " 已在暂存区就绪，无需重复下载");
        return;
    }
    publishStatus(UpdatePhase::Downloading, release.version, "none", true, 0, "");
    logInfo("开始下载更新 v" + release.version + "（预期 " + std::to_string(release.size) +
            " 字节，来源 " + release.source + "）");
    UpdateDownloader downloader;
    std::string failedStage;
    std::string error;
    int lastPercent = -1;
    const auto onProgress = [this, &release, &lastPercent](int percent) {
        if (percent < 0) {
            percent = 0;
        } else if (percent > 100) {
            percent = 100;
        }
        if (m_stop.load(std::memory_order_relaxed) || m_installing.load()) {
            return;
        }
        if (percent == lastPercent || percent >= 100) {
            return;  // 100 由 ready 状态统一发布，避免 downloading(100) 与 ready 竞争
        }
        lastPercent = percent;
        publishStatus(UpdatePhase::Downloading, release.version, "none", true, percent, "");
    };
    const bool ok =
        downloader.downloadAndStage(m_dataDir, release, &m_stop, onProgress, failedStage, error);
    m_busy = false;
    if (m_stop.load(std::memory_order_relaxed)) {
        logInfo("下载更新已取消（宿主退出）");
        return;
    }
    if (!ok) {
        if (failedStage.empty()) {
            failedStage = "download";
        }
        handleDownloadFailure(failedStage, error);
        return;
    }
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        m_state.latestVersion = release.version;
        m_state.stagedVersion = release.version;
        m_state.stagedSha256 = release.sha256;
        m_state.stagedSize = release.size;
        m_state.lastError.clear();
        m_state.lastErrorStage.clear();
    }
    persistState();
    publishStatus(UpdatePhase::Ready, release.version, "install", true, 100, "");
    notifyReadyOnce(release.version);
    logInfo("更新 v" + release.version + " 已下载、校验并暂存就绪");
}

}  // namespace auto_update
