// 更新助手启动：stage 校验、复制助手到临时目录、写 plan.json、CreateProcessW。

#include "update_helper.h"

#include <string>
#include <system_error>
#include <vector>

#include <nlohmann/json.hpp>
#include <windows.h>

#include "update_paths.h"
#include "update_text.h"

namespace auto_update {
namespace {

/** @brief 把 Win32 错误码转成可读中文。 */
std::string win32Error(DWORD code) {
    wchar_t* message = nullptr;
    const DWORD length = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), reinterpret_cast<wchar_t*>(&message),
        0, nullptr);
    std::string text;
    if (length > 0 && message != nullptr) {
        std::string utf8;
        if (TextCodec::toUtf8(std::wstring_view(message, length), utf8)) {
            text = TextCodec::trim(utf8);
        }
        LocalFree(message);
    }
    if (text.empty()) {
        return "Win32 错误 " + std::to_string(code);
    }
    return text + "（Win32 错误 " + std::to_string(code) + "）";
}

/** @brief 按 Windows 命令行规则给参数加引号。 */
std::wstring quoteArgument(const std::wstring& arg) {
    std::wstring out = L"\"";
    std::size_t backslashes = 0;
    for (const wchar_t c : arg) {
        if (c == L'\\') {
            ++backslashes;
            continue;
        }
        if (c == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out += L'"';
            backslashes = 0;
            continue;
        }
        out.append(backslashes, L'\\');
        backslashes = 0;
        out += c;
    }
    out.append(backslashes * 2, L'\\');
    out += L'"';
    return out;
}

/** @brief 取得 %TEMP% 下的唯一临时目录路径并创建。 */
bool createTempDirectory(std::filesystem::path& tempDir, std::string& error) {
    const DWORD needed = GetTempPathW(0, nullptr);
    if (needed == 0) {
        error = "无法获取临时目录路径：" + win32Error(GetLastError());
        return false;
    }
    std::wstring tempRoot(static_cast<std::size_t>(needed), L'\0');
    const DWORD written = GetTempPathW(needed, tempRoot.data());
    if (written == 0 || written >= needed) {
        error = "无法获取临时目录路径：" + win32Error(GetLastError());
        return false;
    }
    tempRoot.resize(static_cast<std::size_t>(written));
    const std::wstring base = tempRoot + L"PlugFoundryUpdater-" +
                              std::to_wstring(GetCurrentProcessId()) + L"-" +
                              std::to_wstring(GetTickCount64());
    for (int attempt = 0; attempt < 20; ++attempt) {
        std::filesystem::path candidate(base);
        if (attempt > 0) {
            candidate = std::filesystem::path(base + L"-" + std::to_wstring(attempt));
        }
        std::error_code ec;
        if (std::filesystem::create_directories(candidate, ec) && !ec) {
            tempDir = candidate;
            return true;
        }
        if (ec && std::filesystem::exists(candidate, ec)) {
            continue;
        }
        if (ec) {
            error = "无法创建更新助手临时目录：" + ec.message();
            return false;
        }
    }
    error = "无法创建唯一的更新助手临时目录";
    return false;
}

}  // namespace

bool HelperLauncher::launch(const std::filesystem::path& dataDir,
                            const std::filesystem::path& installDir, const std::string& version,
                            const std::filesystem::path& stageDir, bool relaunch,
                            std::string& error, int* launchedPid) {
    error.clear();
    if (launchedPid != nullptr) {
        *launchedPid = 0;
    }
    if (version.empty() || installDir.empty() || stageDir.empty() || dataDir.empty()) {
        error = "更新助手启动参数不完整";
        return false;
    }
    if (!UpdatePaths::isDirectory(installDir)) {
        error = "安装目录不存在";
        return false;
    }
    if (!UpdatePaths::isValidStage(stageDir)) {
        error = "暂存更新目录结构不完整（缺少 PlugFoundry.exe / PlugFoundryUpdater.exe / plugins）";
        return false;
    }
    const std::filesystem::path helperSource = installDir / L"PlugFoundryUpdater.exe";
    if (!UpdatePaths::isRegularFile(helperSource)) {
        error = "安装目录缺少 PlugFoundryUpdater.exe，无法安装更新（请确认便携包完整）";
        return false;
    }
    std::string updatesError;
    if (!UpdatePaths::ensureDirectory(UpdatePaths::updatesDir(dataDir), updatesError)) {
        error = "无法创建更新数据目录：" + updatesError;
        return false;
    }
    std::filesystem::path tempDir;
    if (!createTempDirectory(tempDir, error)) {
        return false;
    }
    const std::filesystem::path helperTemp = tempDir / L"PlugFoundryUpdater.exe";
    if (CopyFileW(helperSource.c_str(), helperTemp.c_str(), FALSE) == 0) {
        error = "复制更新助手到临时目录失败：" + win32Error(GetLastError());
        return false;
    }
    std::string installUtf8;
    std::string stageUtf8;
    std::string backupUtf8;
    std::string logUtf8;
    std::string resultUtf8;
    const std::filesystem::path backupDir =
        UpdatePaths::backupDir(dataDir, version).wstring() + L"-" +
        std::to_wstring(GetCurrentProcessId());
    if (!UpdatePaths::pathToUtf8(installDir, installUtf8) ||
        !UpdatePaths::pathToUtf8(stageDir, stageUtf8) ||
        !UpdatePaths::pathToUtf8(backupDir, backupUtf8) ||
        !UpdatePaths::pathToUtf8(UpdatePaths::updaterLogFile(dataDir), logUtf8) ||
        !UpdatePaths::pathToUtf8(UpdatePaths::resultFile(dataDir), resultUtf8)) {
        error = "更新助手计划路径编码转换失败";
        return false;
    }
    const nlohmann::json plan = {
        {"schema", 1},
        {"parent_pid", static_cast<std::int64_t>(GetCurrentProcessId())},
        {"install_dir", installUtf8},
        {"stage_dir", stageUtf8},
        {"backup_dir", backupUtf8},
        {"log_path", logUtf8},
        {"result_path", resultUtf8},
        {"relaunch", relaunch},
        {"wait_timeout_ms", 120000},
        {"version", version},
    };
    const std::filesystem::path planPath = tempDir / L"plan.json";
    std::string planError;
    if (!UpdatePaths::writeFileAtomic(planPath, plan.dump(2) + "\n", planError)) {
        error = "写入更新助手计划文件失败：" + planError;
        return false;
    }
    std::wstring commandLine = quoteArgument(helperTemp.wstring());
    commandLine += L" ";
    commandLine += quoteArgument(planPath.wstring());
    std::vector<wchar_t> mutableCommand(commandLine.begin(), commandLine.end());
    mutableCommand.push_back(L'\0');
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    const std::wstring workingDir = tempDir.wstring();
    const BOOL created = CreateProcessW(helperTemp.c_str(), mutableCommand.data(), nullptr, nullptr,
                                        FALSE, CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
                                        nullptr, workingDir.c_str(), &startup, &process);
    if (created == FALSE) {
        error = "启动更新助手失败：" + win32Error(GetLastError());
        return false;
    }
    if (launchedPid != nullptr) {
        *launchedPid = static_cast<int>(process.dwProcessId);
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
}

}  // namespace auto_update
