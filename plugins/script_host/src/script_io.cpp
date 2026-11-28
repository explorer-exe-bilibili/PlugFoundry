// script_io.cpp —— 脚本受控文件操作 + 同步 HTTP 请求（实现）。
//
// 这一层的两条硬约束：
//   1. fs 只能碰白名单目录（数据/图片/scripts）。判断是"归一化后前缀比较"，
//      不解析符号链接：脚本作者放一个指向白名单外的符号链接仍可读写，v1 已知限制
//      （脚本本来就是用户自己写的代码，不是隔离沙箱，白名单防的是手滑）。
//   2. 任何失败都通过返回值 + error 表达，绝不抛异常：调用方是 Lua C 函数，
//      异常穿到 Lua 里会变成 "C++ exception" 错误而丢失上下文。

#include "script_io.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "script_paths.h"

#ifdef _WIN32
#include <windows.h>

#include <winhttp.h>
#endif

namespace script_host {

namespace {

namespace fs = std::filesystem;

/** @brief 单次 HTTP 响应体的上限：避免脚本一个 request 把宿主内存打爆。 */
constexpr std::size_t kMaxHttpBodyBytes = 16ull * 1024 * 1024;

/**
 * @brief 把白名单根列表拼成一个"允许的目录"字符串，用于错误提示。
 * @param[in] roots 白名单根目录。
 * @return 便于阅读的目录列表。
 */
std::string describeRoots(const SandboxPaths& roots) {
    std::string text;
    const auto append = [&text](const std::string& root) {
        if (root.empty()) {
            return;
        }
        if (!text.empty()) {
            text += "、";
        }
        text += root;
    };
    append(roots.data);
    append(roots.pictures);
    append(roots.scripts);
    return text;
}

}  // namespace

bool resolveSandboxPath(const SandboxPaths& roots, const std::string& path, std::string& out,
                        std::string& error) {
    out.clear();
    error.clear();
    if (path.empty()) {
        error = "路径为空";
        return false;
    }
    // 相对路径以数据目录为基准：脚本最常写"自己的数据文件"，用数据目录最符合直觉。
    const std::string base = roots.data.empty() ? roots.scripts : roots.data;
    const std::string absolute = paths::absolutePath(path, base);
    if (absolute.empty()) {
        error = "无法解析路径: " + path;
        return false;
    }
    if ((!roots.data.empty() && paths::isInside(roots.data, absolute)) ||
        (!roots.pictures.empty() && paths::isInside(roots.pictures, absolute)) ||
        (!roots.scripts.empty() && paths::isInside(roots.scripts, absolute))) {
        out = absolute;
        return true;
    }
    error = "路径越界（只允许在数据目录/图片目录/scripts 目录内）: " + absolute + "；允许的根: " +
            describeRoots(roots);
    return false;
}

bool readFile(const std::string& path, std::string& out, std::string& error) {
    out.clear();
    error.clear();
    std::error_code ec;
    const fs::path native = paths::toPath(path);
    const std::uintmax_t size = fs::file_size(native, ec);
    if (ec) {
        error = "无法读取文件大小（不存在或不是文件）: " + path + "（" + ec.message() + "）";
        return false;
    }
    if (size > kMaxReadBytes) {
        error = "文件太大（" + std::to_string(size) + " 字节，上限 " +
                std::to_string(kMaxReadBytes) + "）: " + path;
        return false;
    }
    std::ifstream stream(native, std::ios::binary);
    if (!stream) {
        error = "无法打开文件: " + path;
        return false;
    }
    out.assign(static_cast<std::size_t>(size), '\0');
    if (size > 0) {
        stream.read(out.data(), static_cast<std::streamsize>(size));
        if (stream.gcount() != static_cast<std::streamsize>(size)) {
            out.clear();
            error = "读取文件不完整: " + path;
            return false;
        }
    }
    return true;
}

bool writeFile(const std::string& path, const std::string& data, std::string& error) {
    error.clear();
    const fs::path native = paths::toPath(path);
    std::error_code ec;
    if (native.has_parent_path()) {
        fs::create_directories(native.parent_path(), ec);
        if (ec) {
            error = "无法创建目录 " + paths::fromPath(native.parent_path()) + "（" + ec.message() +
                    "）";
            return false;
        }
    }
    std::ofstream stream(native, std::ios::binary | std::ios::trunc);
    if (!stream) {
        error = "无法打开文件写入: " + path;
        return false;
    }
    if (!data.empty()) {
        stream.write(data.data(), static_cast<std::streamsize>(data.size()));
    }
    stream.flush();
    if (!stream) {
        error = "写入文件失败: " + path;
        return false;
    }
    return true;
}

bool pathExists(const std::string& path) {
    std::error_code ec;
    const bool exists = fs::exists(paths::toPath(path), ec);
    return !ec && exists;
}

bool movePath(const std::string& source, const std::string& target, std::string& error) {
    error.clear();
    std::error_code ec;
    const fs::path from = paths::toPath(source);
    const fs::path to = paths::toPath(target);
    // 目标目录不存在时先建出来：脚本常写 move("a.txt", "archive/a.txt")。
    if (to.has_parent_path()) {
        fs::create_directories(to.parent_path(), ec);
        if (ec) {
            error = "无法创建目标目录 " + paths::fromPath(to.parent_path()) + "（" + ec.message() +
                    "）";
            return false;
        }
    }
    ec.clear();
    fs::rename(from, to, ec);
    if (ec) {
        error = "移动失败: " + source + " -> " + target + "（" + ec.message() + "）";
        return false;
    }
    return true;
}

bool makeDirectory(const std::string& path, std::string& error) {
    error.clear();
    std::error_code ec;
    const fs::path native = paths::toPath(path);
    fs::create_directories(native, ec);
    if (ec && !fs::is_directory(native, ec)) {
        error = "创建目录失败: " + path + "（" + ec.message() + "）";
        return false;
    }
    return true;
}

bool listDirectory(const std::string& path, std::vector<DirectoryEntry>& entries,
                   std::string& error) {
    entries.clear();
    error.clear();
    std::error_code ec;
    const fs::path native = paths::toPath(path);
    if (!fs::is_directory(native, ec) || ec) {
        error = "不是目录或不存在: " + path;
        return false;
    }
    std::vector<DirectoryEntry> collected;
    for (fs::directory_iterator it(native, ec), end; it != end && !ec; it.increment(ec)) {
        const fs::path& item = it->path();
        std::error_code typeEc;
        const bool directory = it->is_directory(typeEc);
        DirectoryEntry entry;
        entry.name = paths::fromPath(item.filename());
        if (directory) {
            entry.name.push_back('/');
        }
        collected.push_back(std::move(entry));
    }
    if (ec) {
        error = "列举目录失败: " + path + "（" + ec.message() + "）";
        return false;
    }
    std::sort(collected.begin(), collected.end(),
              [](const DirectoryEntry& left, const DirectoryEntry& right) {
                  return left.name < right.name;
              });
    entries = std::move(collected);
    return true;
}

#ifdef _WIN32

namespace {

/** @brief WinHTTP 句柄的 RAII 包装：析构时 WinHttpCloseHandle，异常/提前返回都不漏。 */
class WinHttpHandle {
public:
    explicit WinHttpHandle(HINTERNET handle = nullptr) : m_handle(handle) {}
    ~WinHttpHandle() {
        if (m_handle != nullptr) {
            ::WinHttpCloseHandle(m_handle);
        }
    }
    WinHttpHandle(const WinHttpHandle&) = delete;
    WinHttpHandle& operator=(const WinHttpHandle&) = delete;
    HINTERNET get() const { return m_handle; }
    explicit operator bool() const { return m_handle != nullptr; }

private:
    HINTERNET m_handle = nullptr;
};

/** @brief 把 WinHTTP 错误码转成可读文本（中文前缀 + 系统消息）。 */
std::string winHttpErrorText(const char* stage) {
    const DWORD code = ::GetLastError();
    std::string text(stage);
    text += " 失败（WinHTTP 错误码 " + std::to_string(code) + "）";
    return text;
}

}  // namespace

bool httpRequest(const HttpRequest& request, HttpResponse& response, std::string& error) {
    response = HttpResponse{};
    error.clear();
    if (request.url.empty()) {
        error = "URL 为空";
        return false;
    }
    // URL 解析交给 WinHTTP：scheme/host/port/path 由它按 RFC 3986 拆，脚本不用关心。
    const std::wstring wideUrl = paths::widen(request.url);
    if (wideUrl.empty()) {
        error = "URL 不是合法 UTF-8: " + request.url;
        return false;
    }
    URL_COMPONENTS components{};
    components.dwStructSize = sizeof(components);
    components.dwSchemeLength = static_cast<DWORD>(-1);
    components.dwHostNameLength = static_cast<DWORD>(-1);
    components.dwUrlPathLength = static_cast<DWORD>(-1);
    components.dwExtraInfoLength = static_cast<DWORD>(-1);
    if (::WinHttpCrackUrl(wideUrl.c_str(), static_cast<DWORD>(wideUrl.size()), 0, &components) ==
        FALSE) {
        error = "URL 解析失败（需要 http:// 或 https:// 开头）: " + request.url;
        return false;
    }
    const std::wstring host(components.lpszHostName, components.dwHostNameLength);
    std::wstring resource(components.lpszUrlPath, components.dwUrlPathLength);
    if (components.dwExtraInfoLength > 0) {
        resource.append(components.lpszExtraInfo, components.dwExtraInfoLength);
    }
    if (resource.empty()) {
        resource = L"/";
    }

    int timeoutMs = request.timeoutMs;
    if (timeoutMs <= 0) {
        timeoutMs = 10000;
    }
    timeoutMs = std::min(timeoutMs, kMaxHttpTimeoutMs);

    WinHttpHandle session(::WinHttpOpen(L"PlugFoundry-script-host/1.0",
                                        WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session) {
        error = winHttpErrorText("WinHttpOpen");
        return false;
    }
    // 四个阶段用同一个超时值：脚本的 "timeoutMs" 是"整次请求"的粗略预算。
    ::WinHttpSetTimeouts(session.get(), timeoutMs, timeoutMs, timeoutMs, timeoutMs);

    WinHttpHandle connection(
        ::WinHttpConnect(session.get(), host.c_str(), static_cast<INTERNET_PORT>(components.nPort), 0));
    if (!connection) {
        error = winHttpErrorText("WinHttpConnect");
        return false;
    }

    std::string method = request.method.empty() ? "GET" : request.method;
    for (char& c : method) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    const std::wstring wideMethod = paths::widen(method);
    const bool secure = components.nScheme == INTERNET_SCHEME_HTTPS;
    WinHttpHandle handle(::WinHttpOpenRequest(connection.get(), wideMethod.c_str(),
                                              resource.c_str(), nullptr, WINHTTP_NO_REFERER,
                                              WINHTTP_DEFAULT_ACCEPT_TYPES,
                                              secure ? WINHTTP_FLAG_SECURE : 0));
    if (!handle) {
        error = winHttpErrorText("WinHttpOpenRequest");
        return false;
    }

    // 附加请求头拼成 "k: v\r\n..."；非法头（含 CR/LF）直接拒绝，避免请求头注入。
    std::wstring headerBlock;
    for (const auto& [name, value] : request.headers) {
        if (name.empty() || name.find_first_of("\r\n") != std::string::npos ||
            value.find_first_of("\r\n") != std::string::npos) {
            error = "请求头包含空名或换行符: " + name;
            return false;
        }
        headerBlock += paths::widen(name + ": " + value + "\r\n");
    }
    LPCWSTR headers = headerBlock.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headerBlock.c_str();
    const DWORD headersLength = headerBlock.empty() ? 0 : static_cast<DWORD>(headerBlock.size());

    const void* bodyData = request.body.empty() ? WINHTTP_NO_REQUEST_DATA : request.body.data();
    const DWORD bodyLength = static_cast<DWORD>(request.body.size());
    if (::WinHttpSendRequest(handle.get(), headers, headersLength, const_cast<void*>(bodyData),
                             bodyLength, bodyLength, 0) == FALSE) {
        error = winHttpErrorText("WinHttpSendRequest");
        return false;
    }
    if (::WinHttpReceiveResponse(handle.get(), nullptr) == FALSE) {
        error = winHttpErrorText("WinHttpReceiveResponse");
        return false;
    }

    DWORD status = 0;
    DWORD statusSize = sizeof(status);
    if (::WinHttpQueryHeaders(handle.get(),
                              WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                              WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize,
                              WINHTTP_NO_HEADER_INDEX) == FALSE) {
        error = winHttpErrorText("WinHttpQueryHeaders");
        return false;
    }
    response.status = static_cast<int>(status);

    std::string body;
    for (;;) {
        DWORD available = 0;
        if (::WinHttpQueryDataAvailable(handle.get(), &available) == FALSE) {
            error = winHttpErrorText("WinHttpQueryDataAvailable");
            return false;
        }
        if (available == 0) {
            break;  // 读完
        }
        if (body.size() + available > kMaxHttpBodyBytes) {
            error = "响应体超过上限（" + std::to_string(kMaxHttpBodyBytes) + " 字节）: " +
                    request.url;
            return false;
        }
        const std::size_t oldSize = body.size();
        body.resize(oldSize + available);
        DWORD read = 0;
        if (::WinHttpReadData(handle.get(), body.data() + oldSize, available, &read) == FALSE) {
            error = winHttpErrorText("WinHttpReadData");
            return false;
        }
        body.resize(oldSize + read);
        if (read == 0) {
            break;
        }
    }
    response.body = std::move(body);
    return true;
}

#else

bool httpRequest(const HttpRequest&, HttpResponse&, std::string& error) {
    // TODO: POSIX 上补 HTTP（用 libcurl 或手写 socket+TLS）。v1 先把 Windows 做通：
    //       Linux 构建要能过、脚本调用时得到明确错误而不是崩。
    error = "host.http.request 当前只在 Windows 上实现（Linux/macOS TODO）";
    return false;
}

#endif

}  // namespace script_host
