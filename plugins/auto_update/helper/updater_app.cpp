// 更新助手文件事务实现：等待父进程退出 → 预检 → 备份 → 增量覆盖 → 失败回滚 →
// 可选重启 → 写日志/结果。不联网、不弹 UI、不提权。

#include "updater_app.h"

#include <algorithm>
#include <cwctype>
#include <fstream>
#include <set>
#include <system_error>
#include <vector>

#include <nlohmann/json.hpp>
#include <windows.h>

#include "update_paths.h"
#include "updater_files.h"
#include "update_text.h"

namespace auto_update {
namespace {

constexpr std::size_t kMaxStageFiles = 50000;

}  // namespace

UpdaterApp::UpdaterApp(UpdaterPlan plan) : m_plan(std::move(plan)) {}

UpdaterApp::~UpdaterApp() = default;

void UpdaterApp::writeLog(const std::string& message) const {
    std::error_code ec;
    if (m_plan.logPath.has_parent_path()) {
        std::string dirError;
        UpdatePaths::ensureDirectory(m_plan.logPath.parent_path(), dirError);
    }
    std::ofstream out(m_plan.logPath, std::ios::binary | std::ios::app);
    if (!out) {
        return;
    }
    out << "[" << UpdatePaths::logTimestamp() << "] [PlugFoundryUpdater] " << message << "\r\n";
    out.flush();
}

bool UpdaterApp::writeResult(bool ok, const std::string& stage, const std::string& reason,
                             bool launched, const std::string& warning,
                             std::size_t appliedCount) const {
    nlohmann::json doc = {
        {"schema", 1},
        {"ok", ok},
        {"version", m_plan.version},
        {"finished_at", UpdatePaths::unixNow()},
        {"stage", stage},
        {"reason", reason},
        {"launched", launched},
        {"warning", warning},
        {"applied_files", appliedCount},
        {"backup_dir", UpdaterFiles::pathUtf8(m_plan.backupDir)},
    };
    std::string error;
    if (!UpdatePaths::writeFileAtomic(m_plan.resultPath, doc.dump(2) + "\n", error)) {
        writeLog("写入更新结果文件失败：" + error);
        return false;
    }
    return true;
}

bool UpdaterApp::waitForParentExit(std::string& error) {
    error.clear();
    if (m_plan.parentPid <= 0) {
        writeLog("parent_pid=0：跳过等待父进程（测试入口）");
        return true;
    }
    const DWORD pid = static_cast<DWORD>(m_plan.parentPid);
    HANDLE process = nullptr;
    for (int attempt = 0; attempt < 5; ++attempt) {
        process = OpenProcess(SYNCHRONIZE, FALSE, pid);
        if (process != nullptr) {
            break;
        }
        const DWORD openError = GetLastError();
        if (openError == ERROR_INVALID_PARAMETER) {
            writeLog("父进程已不存在（PID " + std::to_string(m_plan.parentPid) + "），继续安装");
            return true;
        }
        Sleep(100);
    }
    if (process == nullptr) {
        error = "无法打开父进程句柄：" + UpdaterFiles::win32ErrorText(GetLastError());
        return false;
    }
    const DWORD timeout = m_plan.waitTimeoutMs > 0 ? static_cast<DWORD>(m_plan.waitTimeoutMs)
                                                   : 120000u;
    writeLog("等待宿主进程退出（PID " + std::to_string(m_plan.parentPid) + "，超时 " +
             std::to_string(timeout) + " ms）");
    const DWORD waitResult = WaitForSingleObject(process, timeout);
    CloseHandle(process);
    if (waitResult == WAIT_OBJECT_0) {
        writeLog("宿主进程已退出");
        return true;
    }
    if (waitResult == WAIT_TIMEOUT) {
        error = "等待宿主退出超时（" + std::to_string(timeout) + " ms）";
        return false;
    }
    error = "等待宿主退出失败：" + UpdaterFiles::win32ErrorText(GetLastError());
    return false;
}

bool UpdaterApp::collectStageFiles(std::vector<StageFile>& files, std::string& error) const {
    error.clear();
    files.clear();
    if (!UpdatePaths::isDirectory(m_plan.stageDir)) {
        error = "暂存目录不存在：" + UpdaterFiles::pathUtf8(m_plan.stageDir);
        return false;
    }
    if (!UpdatePaths::isRegularFile(m_plan.stageDir / L"PlugFoundry.exe") ||
        !UpdatePaths::isRegularFile(m_plan.stageDir / L"PlugFoundryUpdater.exe") ||
        !UpdatePaths::isDirectory(m_plan.stageDir / L"plugins")) {
        error = "暂存目录结构不完整（需要顶层 PlugFoundry.exe、PlugFoundryUpdater.exe 与 plugins/）";
        return false;
    }
    std::error_code ec;
    std::filesystem::recursive_directory_iterator iterator(
        m_plan.stageDir, std::filesystem::directory_options::none, ec);
    if (ec) {
        error = "枚举暂存目录失败：" + ec.message();
        return false;
    }
    const std::filesystem::recursive_directory_iterator end;
    for (; iterator != end; iterator.increment(ec)) {
        if (ec) {
            error = "枚举暂存目录失败：" + ec.message();
            return false;
        }
        const std::filesystem::path& path = iterator->path();
        if (UpdaterFiles::isReparsePoint(path)) {
            error = "暂存目录包含符号链接或重解析点，拒绝安装：" + UpdaterFiles::pathUtf8(path);
            return false;
        }
        if (iterator->is_directory(ec)) {
            if (ec) {
                error = "读取暂存目录条目失败：" + ec.message();
                return false;
            }
            continue;
        }
        if (!iterator->is_regular_file(ec) || ec) {
            error = "暂存目录包含非常规文件，拒绝安装：" + UpdaterFiles::pathUtf8(path);
            return false;
        }
        const std::filesystem::path relative = path.lexically_relative(m_plan.stageDir);
        if (!UpdaterFiles::validateRelativePath(relative, error)) {
            error += "（" + UpdaterFiles::pathUtf8(path) + "）";
            return false;
        }
        StageFile entry;
        entry.relative = relative.wstring();
        entry.source = path;
        files.push_back(std::move(entry));
        if (files.size() > kMaxStageFiles) {
            error = "暂存目录文件数超过上限（" + std::to_string(kMaxStageFiles) + "）";
            return false;
        }
    }
    if (ec) {
        error = "枚举暂存目录失败：" + ec.message();
        return false;
    }
    if (files.empty()) {
        error = "暂存目录没有任何可安装文件";
        return false;
    }
    return true;
}

bool UpdaterApp::preflight(const std::vector<StageFile>& files, std::string& error) const {
    error.clear();
    if (!UpdatePaths::isDirectory(m_plan.installDir)) {
        error = "安装目录不存在：" + UpdaterFiles::pathUtf8(m_plan.installDir);
        return false;
    }
    if (!UpdatePaths::isRegularFile(m_plan.installDir / L"PlugFoundry.exe")) {
        error = "安装目录缺少 PlugFoundry.exe：" + UpdaterFiles::pathUtf8(m_plan.installDir);
        return false;
    }
    if (UpdaterFiles::samePath(m_plan.installDir, m_plan.stageDir)) {
        error = "安装目录与暂存目录不能相同";
        return false;
    }
    for (const StageFile& file : files) {
        const std::filesystem::path target = m_plan.installDir / std::filesystem::path(file.relative);
        const DWORD attrs = GetFileAttributesW(target.c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES) {
            if ((attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                error = "目标路径是目录，无法覆盖为文件：" + UpdaterFiles::pathUtf8(target);
                return false;
            }
            if ((attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                error = "目标路径是符号链接/重解析点，拒绝覆盖：" + UpdaterFiles::pathUtf8(target);
                return false;
            }
            if ((attrs & FILE_ATTRIBUTE_READONLY) != 0) {
                // 只读目标文件在 MoveFileEx 替换时会失败；提前给出明确原因（回滚无副作用）。
                error = "目标文件为只读，无法覆盖：" + UpdaterFiles::pathUtf8(target);
                return false;
            }
        }
        std::filesystem::path parent = target.parent_path();
        while (!parent.empty() && parent != m_plan.installDir) {
            const DWORD parentAttrs = GetFileAttributesW(parent.c_str());
            if (parentAttrs != INVALID_FILE_ATTRIBUTES) {
                if ((parentAttrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                    error = "目标父路径不是目录：" + UpdaterFiles::pathUtf8(parent);
                    return false;
                }
                if ((parentAttrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
                    error = "目标父路径是符号链接/重解析点，拒绝写入：" + UpdaterFiles::pathUtf8(parent);
                    return false;
                }
            }
            const std::filesystem::path next = parent.parent_path();
            if (next == parent) {
                break;
            }
            parent = next;
        }
    }
    return true;
}

bool UpdaterApp::backupExisting(const std::vector<StageFile>& files, std::string& error) const {
    error.clear();
    if (!UpdatePaths::ensureDirectory(m_plan.backupDir, error)) {
        error = "创建备份目录失败：" + error;
        return false;
    }
    for (const StageFile& file : files) {
        const std::filesystem::path target = m_plan.installDir / std::filesystem::path(file.relative);
        if (!UpdaterFiles::pathExists(target)) {
            continue;
        }
        const std::filesystem::path backup =
            m_plan.backupDir / std::filesystem::path(file.relative);
        if (!UpdatePaths::ensureDirectory(backup.parent_path(), error)) {
            error = "创建备份子目录失败：" + error;
            return false;
        }
        std::string copyError;
        if (!UpdaterFiles::copyFileRetry(target, backup, false, copyError)) {
            error = "备份文件失败 " + UpdaterFiles::pathUtf8(target) + "：" + copyError;
            return false;
        }
    }
    return true;
}

bool UpdaterApp::applyFiles(const std::vector<StageFile>& files,
                            std::vector<AppliedFile>& applied, std::string& error) {
    error.clear();
    applied.clear();
    const std::wstring pidText = std::to_wstring(GetCurrentProcessId());
    for (const StageFile& file : files) {
        const std::filesystem::path relative(file.relative);
        const std::filesystem::path target = m_plan.installDir / relative;
        const bool existedBefore = UpdaterFiles::pathExists(target);
        if (!UpdatePaths::ensureDirectory(target.parent_path(), error)) {
            error = "创建安装子目录失败：" + error;
            return false;
        }
        const std::filesystem::path temp =
            target.parent_path() /
            (target.filename().wstring() + L".pfnew-" + pidText + L".tmp");
        DeleteFileW(temp.c_str());
        std::string stepError;
        if (!UpdaterFiles::copyFileRetry(file.source, temp, false, stepError)) {
            DeleteFileW(temp.c_str());
            error = "复制新文件失败 " + UpdaterFiles::pathUtf8(target) + "：" + stepError;
            return false;
        }
        if (!UpdaterFiles::moveReplaceRetry(temp, target, stepError)) {
            DeleteFileW(temp.c_str());
            error = "覆盖目标文件失败 " + UpdaterFiles::pathUtf8(target) + "：" + stepError;
            return false;
        }
        AppliedFile record;
        record.relative = file.relative;
        record.existedBefore = existedBefore;
        applied.push_back(std::move(record));
    }
    return true;
}

void UpdaterApp::rollback(const std::vector<AppliedFile>& applied) {
    const std::wstring pidText = std::to_wstring(GetCurrentProcessId());
    std::vector<std::filesystem::path> createdParents;
    for (auto it = applied.rbegin(); it != applied.rend(); ++it) {
        const std::filesystem::path relative(it->relative);
        const std::filesystem::path target = m_plan.installDir / relative;
        if (it->existedBefore) {
            const std::filesystem::path backup = m_plan.backupDir / relative;
            const std::filesystem::path temp =
                target.parent_path() /
                (target.filename().wstring() + L".pfrb-" + pidText + L".tmp");
            DeleteFileW(temp.c_str());
            std::string stepError;
            if (UpdaterFiles::copyFileRetry(backup, temp, false, stepError) &&
                UpdaterFiles::moveReplaceRetry(temp, target, stepError)) {
                writeLog("回滚：已恢复 " + UpdaterFiles::pathUtf8(relative));
            } else {
                DeleteFileW(temp.c_str());
                writeLog("回滚：恢复失败 " + UpdaterFiles::pathUtf8(relative) + "：" + stepError);
            }
        } else {
            std::string stepError;
            if (UpdaterFiles::deleteFileRetry(target, stepError)) {
                writeLog("回滚：已删除新增文件 " + UpdaterFiles::pathUtf8(relative));
            } else {
                writeLog("回滚：删除新增文件失败 " + UpdaterFiles::pathUtf8(relative) + "：" + stepError);
            }
        }
        std::filesystem::path parent = target.parent_path();
        while (!parent.empty() && parent != m_plan.installDir) {
            createdParents.push_back(parent);
            const std::filesystem::path next = parent.parent_path();
            if (next == parent) {
                break;
            }
            parent = next;
        }
    }
    std::sort(createdParents.begin(), createdParents.end(),
              [](const std::filesystem::path& lhs, const std::filesystem::path& rhs) {
                  return lhs.wstring().size() > rhs.wstring().size();
              });
    createdParents.erase(std::unique(createdParents.begin(), createdParents.end()),
                         createdParents.end());
    for (const std::filesystem::path& dir : createdParents) {
        if (_wcsicmp(dir.c_str(), m_plan.installDir.c_str()) == 0) {
            continue;
        }
        RemoveDirectoryW(dir.c_str());  // 仅删除空目录；非空/原本存在则忽略失败
    }
}

bool UpdaterApp::launchHost(std::string& warning) const {
    warning.clear();
    const std::filesystem::path exePath = m_plan.installDir / L"PlugFoundry.exe";
    if (!UpdatePaths::isRegularFile(exePath)) {
        warning = "安装目录中找不到 PlugFoundry.exe，无法重启";
        return false;
    }
    std::wstring commandLine = UpdaterFiles::quoteArgument(exePath.wstring());
    std::vector<wchar_t> mutableCommand(commandLine.begin(), commandLine.end());
    mutableCommand.push_back(L'\0');
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    const BOOL created = CreateProcessW(
        exePath.c_str(), mutableCommand.data(), nullptr, nullptr, FALSE,
        CREATE_UNICODE_ENVIRONMENT, nullptr, m_plan.installDir.c_str(), &startup, &process);
    if (created == FALSE) {
        warning = "启动新宿主失败：" + UpdaterFiles::win32ErrorText(GetLastError());
        return false;
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
}

int UpdaterApp::run() {
    writeLog("开始更新安装：版本 " + m_plan.version + "，安装目录 " + UpdaterFiles::pathUtf8(m_plan.installDir) +
             "，暂存目录 " + UpdaterFiles::pathUtf8(m_plan.stageDir) +
             "，relaunch=" + (m_plan.relaunch ? "true" : "false"));
    std::string error;
    if (!waitForParentExit(error)) {
        writeLog("失败：" + error);
        writeResult(false, "wait", error, false, "", 0);
        return 1;
    }
    std::vector<StageFile> files;
    if (!collectStageFiles(files, error)) {
        writeLog("失败：" + error);
        writeResult(false, "validate", error, false, "", 0);
        return 1;
    }
    if (!preflight(files, error)) {
        writeLog("失败：" + error);
        writeResult(false, "validate", error, false, "", 0);
        return 1;
    }
    writeLog("预检通过：待安装文件 " + std::to_string(files.size()) + " 个");
    if (!backupExisting(files, error)) {
        writeLog("失败：" + error);
        writeResult(false, "backup", error, false, "", 0);
        return 1;
    }
    writeLog("备份完成：" + UpdaterFiles::pathUtf8(m_plan.backupDir));
    std::vector<AppliedFile> applied;
    if (!applyFiles(files, applied, error)) {
        writeLog("应用失败：" + error + "；已应用 " + std::to_string(applied.size()) +
                 " 个文件，开始回滚");
        rollback(applied);
        writeResult(false, "apply", error, false, "", 0);
        writeLog("回滚结束，更新未安装");
        return 1;
    }
    bool launched = false;
    std::string warning;
    if (m_plan.relaunch) {
        if (launchHost(warning)) {
            launched = true;
            writeLog("已启动新宿主 PlugFoundry.exe");
        } else {
            writeLog("警告：" + warning);
        }
    }
    writeLog("更新安装成功：版本 " + m_plan.version + "，应用文件 " +
             std::to_string(files.size()) + " 个" + (warning.empty() ? "" : ("；" + warning)));
    writeResult(true, "", "", launched, warning, files.size());
    return 0;
}

}  // namespace auto_update
