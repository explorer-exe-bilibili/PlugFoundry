// 更新助手 Win32 文件/路径/命令行小工具实现（重试策略集中在此，便于审计）。

#include "updater_files.h"

#include <string>
#include <system_error>

#include <windows.h>

#include "update_text.h"

namespace auto_update {
namespace {

constexpr int kFileRetryAttempts = 12;
constexpr DWORD kFileRetryDelayMs = 150;

}  // namespace
/** @brief 把 Win32 错误码格式化为可读中文。 */
std::string UpdaterFiles::win32ErrorText(std::uint32_t code) {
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

/** @brief 把宽字符路径转 UTF-8（日志/结果展示用）。 */
std::string UpdaterFiles::pathUtf8(const std::filesystem::path& path) {
    std::string out;
    if (!TextCodec::toUtf8(path.wstring(), out)) {
        return "<路径编码转换失败>";
    }
    return out;
}

/** @brief 文件/目录是否存在（不跟随失效链接）。 */
bool UpdaterFiles::pathExists(const std::filesystem::path& path) {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES;
}

/** @brief 是否带重解析点属性（符号链接/junction/挂载点）。 */
bool UpdaterFiles::isReparsePoint(const std::filesystem::path& path) {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

/** @brief 比较两个路径是否指向同一目录（尽量规范化；失败时按词法路径比较）。 */
bool UpdaterFiles::samePath(const std::filesystem::path& lhs, const std::filesystem::path& rhs) {
    std::error_code ec;
    std::filesystem::path left = std::filesystem::weakly_canonical(lhs, ec);
    if (ec) {
        left = lhs.lexically_normal();
    }
    ec.clear();
    std::filesystem::path right = std::filesystem::weakly_canonical(rhs, ec);
    if (ec) {
        right = rhs.lexically_normal();
    }
    return _wcsicmp(left.c_str(), right.c_str()) == 0;
}

/** @brief 复制文件并短暂重试共享冲突。 */
bool UpdaterFiles::copyFileRetry(const std::filesystem::path& source, const std::filesystem::path& target,
                   bool failIfExists, std::string& error) {
    DWORD lastError = 0;
    for (int attempt = 0; attempt < kFileRetryAttempts; ++attempt) {
        if (CopyFileW(source.c_str(), target.c_str(), failIfExists ? TRUE : FALSE) != 0) {
            return true;
        }
        lastError = GetLastError();
        if (lastError == ERROR_FILE_NOT_FOUND || lastError == ERROR_PATH_NOT_FOUND ||
            lastError == ERROR_DISK_FULL || lastError == ERROR_HANDLE_DISK_FULL) {
            break;
        }
        Sleep(kFileRetryDelayMs);
    }
    error = UpdaterFiles::win32ErrorText(lastError);
    return false;
}

/** @brief MoveFileEx 原子替换并短暂重试文件锁（杀毒/退出中的进程句柄）。 */
bool UpdaterFiles::moveReplaceRetry(const std::filesystem::path& source, const std::filesystem::path& target,
                      std::string& error) {
    DWORD lastError = 0;
    for (int attempt = 0; attempt < kFileRetryAttempts; ++attempt) {
        if (MoveFileExW(source.c_str(), target.c_str(),
                        MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0) {
            return true;
        }
        lastError = GetLastError();
        if (lastError == ERROR_FILE_NOT_FOUND || lastError == ERROR_PATH_NOT_FOUND ||
            lastError == ERROR_DISK_FULL || lastError == ERROR_HANDLE_DISK_FULL) {
            break;
        }
        Sleep(kFileRetryDelayMs);
    }
    error = UpdaterFiles::win32ErrorText(lastError);
    return false;
}

/** @brief 删除文件并短暂重试；文件原本不存在视为成功。 */
bool UpdaterFiles::deleteFileRetry(const std::filesystem::path& path, std::string& error) {
    DWORD lastError = 0;
    for (int attempt = 0; attempt < kFileRetryAttempts; ++attempt) {
        if (DeleteFileW(path.c_str()) != 0) {
            return true;
        }
        lastError = GetLastError();
        if (lastError == ERROR_FILE_NOT_FOUND || lastError == ERROR_PATH_NOT_FOUND) {
            return true;
        }
        if (lastError == ERROR_ACCESS_DENIED) {
            // 只读属性会阻止删除：清属性后重试一次。
            SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
        }
        Sleep(kFileRetryDelayMs);
    }
    error = UpdaterFiles::win32ErrorText(lastError);
    return false;
}

/** @brief 按 Windows 命令行规则给参数加引号。 */
std::wstring UpdaterFiles::quoteArgument(const std::wstring& arg) {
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

/** @brief 校验相对路径组件安全（无 ..、无盘符、无 Windows 非法字符）。 */
bool UpdaterFiles::validateRelativePath(const std::filesystem::path& relative, std::string& error) {
    if (relative.empty() || relative.is_absolute() || relative.has_root_name() ||
        relative.has_root_directory()) {
        error = "stage 文件相对路径非法";
        return false;
    }
    for (const std::filesystem::path& component : relative) {
        const std::wstring text = component.wstring();
        if (text.empty() || text == L"." || text == L"..") {
            error = "stage 文件路径包含非法组件";
            return false;
        }
        for (const wchar_t c : text) {
            if (c < 0x20 || c == 0x7F || c == L':' || c == L'<' || c == L'>' || c == L'"' ||
                c == L'|' || c == L'?' || c == L'*' || c == L'/' || c == L'\\') {
                error = "stage 文件路径含非法字符";
                return false;
            }
        }
        if (text.back() == L'.' || text.back() == L' ') {
            error = "stage 文件路径组件以点或空格结尾";
            return false;
        }
    }
    return true;
}

}  // namespace auto_update
