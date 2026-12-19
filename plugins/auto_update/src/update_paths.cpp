// 更新目录/文件/时间辅助实现。只在 .cpp 里使用 Win32 宽字符与原子替换 API。

#include "update_paths.h"

#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <system_error>
#include <vector>

#include <windows.h>

#include "update_text.h"

namespace auto_update {
namespace {

/** @brief 读取环境变量为 UTF-8；不存在/为空时返回 false。 */
bool readEnvUtf8(const wchar_t* name, std::string& out) {
    out.clear();
    const DWORD needed = GetEnvironmentVariableW(name, nullptr, 0);
    if (needed == 0) {
        return false;
    }
    std::wstring buffer(static_cast<std::size_t>(needed), L'\0');
    const DWORD written = GetEnvironmentVariableW(name, buffer.data(), needed);
    if (written == 0 || written >= needed) {
        return false;
    }
    buffer.resize(static_cast<std::size_t>(written));
    if (!TextCodec::toUtf8(buffer, out)) {
        out.clear();
        return false;
    }
    out = TextCodec::trim(out);
    return !out.empty();
}

/** @brief 把 Win32 GetLastError 格式化成人类可读的 UTF-8 原因。 */
std::string win32ErrorText(DWORD code) {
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
        text = "Win32 错误 " + std::to_string(code);
    } else {
        text += "（Win32 错误 " + std::to_string(code) + "）";
    }
    return text;
}

/** @brief 把路径转成 UTF-8；仅供错误消息拼接，失败时给占位文本。 */
void pathToUtf8Fallback(const std::filesystem::path& path, std::string& out) {
    if (!TextCodec::toUtf8(path.wstring(), out)) {
        out = "<路径编码转换失败>";
    }
}

/** @brief 用 MoveFileExW 替换目标，失败时短暂重试（杀毒/索引器可能短暂持有句柄）。 */
bool replaceFileWithRetry(const std::filesystem::path& source, const std::filesystem::path& target,
                          std::string& error) {
    constexpr int kAttempts = 5;
    DWORD lastError = 0;
    for (int attempt = 0; attempt < kAttempts; ++attempt) {
        if (MoveFileExW(source.c_str(), target.c_str(),
                        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0) {
            return true;
        }
        lastError = GetLastError();
        if (attempt + 1 < kAttempts) {
            Sleep(40);
        }
    }
    std::string sourceUtf8;
    std::string targetUtf8;
    pathToUtf8Fallback(source, sourceUtf8);
    pathToUtf8Fallback(target, targetUtf8);
    error = "替换文件失败 " + targetUtf8 + "：" + win32ErrorText(lastError);
    return false;
}

}  // namespace

bool UpdatePaths::resolveDataDir(std::filesystem::path& out, std::string& error) {
    std::string envDir;
    if (readEnvUtf8(L"PLUGFOUNDRY_DATA_DIR", envDir)) {
        if (!utf8ToPath(envDir, out)) {
            error = "PLUGFOUNDRY_DATA_DIR 不是合法 UTF-8 路径";
            return false;
        }
        std::error_code normalizeEc;
        const std::filesystem::path absolute = std::filesystem::absolute(out, normalizeEc);
        if (!normalizeEc) {
            out = absolute.lexically_normal();
        }
        return true;
    }
    std::string localAppData;
    if (!readEnvUtf8(L"LOCALAPPDATA", localAppData)) {
        std::string profile;
        if (!readEnvUtf8(L"USERPROFILE", profile)) {
            error = "无法定位 %LOCALAPPDATA%：环境变量缺失";
            return false;
        }
        localAppData = profile + "\\AppData\\Local";
    }
    if (!utf8ToPath(localAppData + "\\PlugFoundry", out)) {
        error = "本地数据目录路径编码转换失败";
        return false;
    }
    return true;
}

bool UpdatePaths::ensureDirectory(const std::filesystem::path& dir, std::string& error) {
    if (dir.empty()) {
        error = "目录路径为空";
        return false;
    }
    std::error_code ec;
    if (std::filesystem::is_directory(dir, ec)) {
        return true;
    }
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        // 并发创建/已存在不算失败。
        std::error_code check;
        if (std::filesystem::is_directory(dir, check)) {
            return true;
        }
        std::string text;
        pathToUtf8(dir, text);
        error = "无法创建目录 " + text + "：" + ec.message();
        return false;
    }
    return true;
}

bool UpdatePaths::pathToUtf8(const std::filesystem::path& path, std::string& out) {
    out.clear();
    if (!TextCodec::toUtf8(path.wstring(), out)) {
        out.clear();
        return false;
    }
    return true;
}

bool UpdatePaths::utf8ToPath(std::string_view text, std::filesystem::path& out) {
    out.clear();
    std::wstring wide;
    if (!TextCodec::toWide(text, wide)) {
        return false;
    }
    out = std::filesystem::path(wide);
    return true;
}

bool UpdatePaths::readFileBytes(const std::filesystem::path& path, std::uint64_t maxBytes,
                                std::string& out, std::string& error) {
    out.clear();
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) {
        error = "文件不存在或不是普通文件";
        return false;
    }
    const std::uintmax_t size = std::filesystem::file_size(path, ec);
    if (ec) {
        error = "无法读取文件大小：" + ec.message();
        return false;
    }
    if (size > maxBytes) {
        error = "文件过大（" + std::to_string(size) + " 字节，上限 " + std::to_string(maxBytes) +
                " 字节）";
        return false;
    }
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        error = "无法打开文件读取";
        return false;
    }
    out.resize(static_cast<std::size_t>(size));
    if (size > 0 && !input.read(out.data(), static_cast<std::streamsize>(size))) {
        out.clear();
        error = "读取文件内容失败";
        return false;
    }
    return true;
}

bool UpdatePaths::writeFileAtomic(const std::filesystem::path& path, std::string_view text,
                                  std::string& error) {
    std::error_code ec;
    if (path.has_parent_path() && !ensureDirectory(path.parent_path(), error)) {
        return false;
    }
    std::string targetUtf8;
    pathToUtf8(path, targetUtf8);
    const std::filesystem::path temp =
        path.wstring() + L".tmp-" + std::to_wstring(GetCurrentProcessId());
    {
        std::ofstream output(temp, std::ios::binary | std::ios::trunc);
        if (!output) {
            error = "无法打开临时文件写入：" + targetUtf8;
            return false;
        }
        output.write(text.data(), static_cast<std::streamsize>(text.size()));
        output.flush();
        if (!output) {
            error = "写入临时文件失败：" + targetUtf8;
            output.close();
            DeleteFileW(temp.c_str());
            return false;
        }
    }
    if (!replaceFileWithRetry(temp, path, error)) {
        DeleteFileW(temp.c_str());
        return false;
    }
    return true;
}

bool UpdatePaths::removeDirectory(const std::filesystem::path& dir, std::string* error) {
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    if (ec) {
        if (error != nullptr) {
            std::string text;
            pathToUtf8(dir, text);
            *error = "删除目录失败 " + text + "：" + ec.message();
        }
        return false;
    }
    return true;
}

bool UpdatePaths::isRegularFile(const std::filesystem::path& path) {
    std::error_code ec;
    return std::filesystem::is_regular_file(path, ec);
}

bool UpdatePaths::isDirectory(const std::filesystem::path& path) {
    std::error_code ec;
    return std::filesystem::is_directory(path, ec);
}

bool UpdatePaths::isValidStage(const std::filesystem::path& stageDir) {
    if (!isDirectory(stageDir)) {
        return false;
    }
    if (!isRegularFile(stageDir / L"PlugFoundry.exe") ||
        !isRegularFile(stageDir / L"PlugFoundryUpdater.exe")) {
        return false;
    }
    const std::filesystem::path plugins = stageDir / L"plugins";
    return isDirectory(plugins);
}

std::int64_t UpdatePaths::unixNow() {
    return static_cast<std::int64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());
}

std::string UpdatePaths::compactTimestamp() {
    SYSTEMTIME local{};
    GetLocalTime(&local);
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%04u%02u%02u-%02u%02u%02u", local.wYear, local.wMonth,
                  local.wDay, local.wHour, local.wMinute, local.wSecond);
    return std::string(buffer);
}

std::string UpdatePaths::logTimestamp() {
    SYSTEMTIME local{};
    GetLocalTime(&local);
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer), "%04u-%02u-%02u %02u:%02u:%02u.%03u", local.wYear,
                  local.wMonth, local.wDay, local.wHour, local.wMinute, local.wSecond,
                  local.wMilliseconds);
    return std::string(buffer);
}

std::filesystem::path UpdatePaths::updatesDir(const std::filesystem::path& dataDir) {
    return dataDir / L"updates";
}

std::filesystem::path UpdatePaths::versionDir(const std::filesystem::path& dataDir,
                                              const std::string& version) {
    return updatesDir(dataDir) / std::filesystem::path(version);
}

std::filesystem::path UpdatePaths::stageDir(const std::filesystem::path& dataDir,
                                            const std::string& version) {
    return versionDir(dataDir, version) / L"stage";
}

std::filesystem::path UpdatePaths::stateFile(const std::filesystem::path& dataDir) {
    return updatesDir(dataDir) / L"state.json";
}

std::filesystem::path UpdatePaths::resultFile(const std::filesystem::path& dataDir) {
    return updatesDir(dataDir) / L"result.json";
}

std::filesystem::path UpdatePaths::updaterLogFile(const std::filesystem::path& dataDir) {
    return updatesDir(dataDir) / L"updater.log";
}

std::filesystem::path UpdatePaths::backupDir(const std::filesystem::path& dataDir,
                                             const std::string& version) {
    return updatesDir(dataDir) / L"backups" / (version + "-" + compactTimestamp());
}

}  // namespace auto_update
