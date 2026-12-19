// 安装动作：用户确认安装（重启并安装）与退出时自动安装（auto_install_on_exit）。
// 助手启动是同步的少量文件/进程操作；真正的覆盖安装由 PlugFoundryUpdater.exe
// 在宿主进程退出后完成（见 helper/updater_app.cpp）。

#include "update_engine.h"

#include <string>
#include <vector>

#include <windows.h>

#include "auto_update_config.h"
#include "shot_plugin_helpers.h"
#include "update_helper.h"
#include "update_paths.h"
#include "update_publisher.h"
#include "update_version.h"

namespace auto_update {
namespace {

/** @brief 取当前宿主 exe 所在目录（安装目录）；失败写 error。 */
bool resolveInstallDirectory(std::filesystem::path& installDir, std::string& error) {
    std::vector<wchar_t> buffer(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, buffer.data(),
                                            static_cast<DWORD>(buffer.size()));
    if (length == 0 || length >= buffer.size()) {
        error = "无法获取宿主可执行文件路径（GetModuleFileNameW 失败）";
        return false;
    }
    const std::filesystem::path exePath(std::wstring(buffer.data(), length));
    installDir = exePath.parent_path();
    if (installDir.empty() || !UpdatePaths::isDirectory(installDir)) {
        error = "无法定位宿主安装目录";
        return false;
    }
    return true;
}

}  // namespace

bool UpdateEngine::launchInstaller(bool relaunch, bool fromQuit, std::string& error, int& pid) {
    std::lock_guard<std::mutex> launchLock(m_launchMutex);
    pid = 0;
    error.clear();
    if (m_installing.load()) {
        error = "更新安装已经启动";
        return false;
    }
    if (m_stop.load(std::memory_order_relaxed) && !fromQuit) {
        error = "宿主正在退出";
        return false;
    }
    const UpdateStatus status = statusSnapshot();
    std::string stagedVersion;
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        stagedVersion = m_state.stagedVersion;
    }
    if (status.action != "install" || stagedVersion.empty() ||
        status.latestVersion != stagedVersion) {
        error = "没有已就绪的暂存更新可安装";
        return false;
    }
    SemVersion current;
    SemVersion staged;
    if (!parseSemVersion(m_currentVersion, current) || !parseSemVersion(stagedVersion, staged) ||
        compareSemVersion(staged, current) <= 0) {
        error = "暂存更新版本无效（" + stagedVersion + "）";
        return false;
    }
    const std::filesystem::path stageDir = UpdatePaths::stageDir(m_dataDir, stagedVersion);
    if (!UpdatePaths::isValidStage(stageDir)) {
        error = "暂存更新目录不完整，请重新下载更新";
        return false;
    }
    if (!fromQuit) {
        shot::EventBus bus(m_host);
        if (!bus.available()) {
            error = "宿主事件总线不可用，无法退出并安装更新";
            return false;
        }
    }
    std::filesystem::path installDir;
    if (!resolveInstallDirectory(installDir, error)) {
        return false;
    }
    int helperPid = 0;
    if (!HelperLauncher::launch(m_dataDir, installDir, stagedVersion, stageDir, relaunch, error,
                                &helperPid)) {
        return false;
    }
    m_installing.store(true);
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        m_state.lastError.clear();
        m_state.lastErrorStage.clear();
    }
    persistState();
    publishStatus(UpdatePhase::Installing, stagedVersion, "none", false, 0, "");
    logInfo("已启动更新助手（PID " + std::to_string(helperPid) + "），等待宿主退出后安装 v" +
            stagedVersion + (relaunch ? " 并重启" : "（退出时应用，不重启）"));
    pid = helperPid;
    if (!fromQuit) {
        shot::EventBus bus(m_host);
        if (!bus.publish("app.quit", "")) {
            logWarn("发布 app.quit 失败；更新助手将等待父进程退出直到超时");
        }
    }
    return true;
}

bool UpdateEngine::runInstall(bool relaunch) {
    if (m_stop.load(std::memory_order_relaxed) || m_installing.load()) {
        return false;
    }
    std::string error;
    int pid = 0;
    if (launchInstaller(relaunch, false, error, pid)) {
        return true;
    }
    if (error == "更新安装已经启动") {
        return false;
    }
    logWarn("启动更新安装失败：" + error);
    std::string latest;
    std::string action = "none";
    bool stageValid = false;
    bool hasProgress = false;
    int progress = 0;
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        m_state.lastError = error;
        m_state.lastErrorStage = "install";
        latest = m_state.stagedVersion.empty() ? m_state.latestVersion : m_state.stagedVersion;
        if (latest.empty()) {
            latest = m_state.latestVersion;
        }
        stageValid = !m_state.stagedVersion.empty() &&
                     UpdatePaths::isValidStage(UpdatePaths::stageDir(m_dataDir, m_state.stagedVersion));
    }
    persistState();
    if (stageValid) {
        action = "install";
        hasProgress = true;
        progress = 100;
    } else if (!latest.empty()) {
        action = "download";
    }
    publishStatus(UpdatePhase::Error, latest, action, hasProgress, progress, error);
    m_publisher->publishUpdateFailed("install", error);
    notifyFailed(error);
    return false;
}

bool UpdateEngine::autoInstallOnQuit() {
    if (m_config == nullptr || !m_config->autoInstallOnExit()) {
        return false;
    }
    if (m_installing.load()) {
        return false;
    }
    const UpdateStatus status = statusSnapshot();
    if (status.action != "install") {
        return false;
    }
    std::string error;
    int pid = 0;
    if (launchInstaller(false, true, error, pid)) {
        return true;
    }
    if (error == "更新安装已经启动") {
        return false;
    }
    logWarn("退出时自动安装更新失败：" + error);
    std::string latest;
    bool stageValid = false;
    {
        std::lock_guard<std::mutex> lock(m_stateMutex);
        m_state.lastError = error;
        m_state.lastErrorStage = "install";
        latest = m_state.stagedVersion.empty() ? m_state.latestVersion : m_state.stagedVersion;
        if (latest.empty()) {
            latest = m_state.latestVersion;
        }
        stageValid = !m_state.stagedVersion.empty() &&
                     UpdatePaths::isValidStage(UpdatePaths::stageDir(m_dataDir, m_state.stagedVersion));
    }
    persistState();
    publishStatus(UpdatePhase::Error, latest, stageValid ? "install" : "none", stageValid,
                  stageValid ? 100 : 0, error);
    m_publisher->publishUpdateFailed("install", error);
    notifyFailed(error);
    return false;
}

}  // namespace auto_update
