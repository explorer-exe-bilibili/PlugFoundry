// URL 解析与安全策略实现：语法解析/解码走 libcurl CURLU（curl_url API），
// 策略层只做 scheme/loopback/降级判断，不手写 URL 解析器。

#include "update_url.h"

#include <algorithm>
#include <cctype>
#include <memory>
#include <mutex>

#include <curl/curl.h>
#include <windows.h>

#include "update_text.h"

namespace auto_update {
namespace {

/** @brief ASCII 小写化。 */
std::string lowerAscii(std::string_view text) {
    std::string out(text);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return out;
}

/** @brief CURLU 的 RAII 删除器。 */
struct CurlUrlDeleter {
    void operator()(CURLU* url) const noexcept {
        if (url != nullptr) {
            curl_url_cleanup(url);
        }
    }
};
using CurlUrlPtr = std::unique_ptr<CURLU, CurlUrlDeleter>;

/** @brief 读取 URL 部件；不存在（CURLUE_NO_*）时返回 false 且 out 清空。 */
bool getPart(CURLU* url, CURLUPart part, unsigned flags, std::string& out) {
    out.clear();
    char* raw = nullptr;
    const CURLUcode code = curl_url_get(url, part, &raw, flags);
    if (code != CURLUE_OK || raw == nullptr) {
        return false;
    }
    out.assign(raw);
    curl_free(raw);
    return true;
}

/** @brief 读取 PLUGFOUNDRY_UPDATE_FEED（UTF-8，trim）；不存在/为空返回 false。 */
bool readFeedOverride(std::string& out) {
    out.clear();
    const DWORD needed = GetEnvironmentVariableW(L"PLUGFOUNDRY_UPDATE_FEED", nullptr, 0);
    if (needed == 0) {
        return false;
    }
    std::wstring wide(static_cast<std::size_t>(needed), L'\0');
    const DWORD written = GetEnvironmentVariableW(L"PLUGFOUNDRY_UPDATE_FEED", wide.data(), needed);
    if (written == 0 || written >= needed) {
        return false;
    }
    wide.resize(static_cast<std::size_t>(written));
    if (!TextCodec::toUtf8(wide, out)) {
        return false;
    }
    out = TextCodec::trim(out);
    return !out.empty();
}

/** @brief 缺省端口。 */
std::uint16_t defaultPortFor(const std::string& scheme) {
    return scheme == "https" ? 443u : 80u;
}

/** @brief 主机名/IPv4/域名与 IPv6 字面量的基本字符校验（语义由 CURLU 解析）。 */
bool validHostText(const std::string& host, bool ipv6) {
    if (host.empty()) {
        return false;
    }
    for (const char c : host) {
        if (ipv6) {
            const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
                            (c >= 'A' && c <= 'F') || c == ':' || c == '.';
            if (!ok) {
                return false;
            }
        } else {
            const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
                            (c >= 'A' && c <= 'Z') || c == '.' || c == '-' || c == '_';
            if (!ok) {
                return false;
            }
        }
    }
    return !ipv6 || host.find(':') != std::string::npos;
}

/** @brief 用 CURLU 解析并填充 ParsedUrl；error 返回中文原因。 */
bool parseWithCurl(const std::string& rawUrl, ParsedUrl& out, CURLU** keepHandle, std::string& error) {
    static std::once_flag curlOnce;
    std::call_once(curlOnce, []() { curl_global_init(CURL_GLOBAL_DEFAULT); });
    if (keepHandle != nullptr) {
        *keepHandle = nullptr;
    }
    const std::string url = TextCodec::trim(rawUrl);
    if (url.empty()) {
        error = "URL 为空";
        return false;
    }
    if (url.find('#') != std::string::npos) {
        error = "URL 不允许包含片段（#）";
        return false;
    }
    for (const unsigned char c : url) {
        if (c <= 0x20 || c == 0x7F) {
            error = "URL 包含空白或控制字符";
            return false;
        }
    }
    const std::string lowerPrefix = lowerAscii(std::string_view(url).substr(0, std::min<std::size_t>(8, url.size())));
    if (lowerPrefix.rfind("http://", 0) != 0 && lowerPrefix.rfind("https://", 0) != 0) {
        error = "URL 必须以 http:// 或 https:// 开头";
        return false;
    }
    CurlUrlPtr handle(curl_url());
    if (!handle) {
        error = "初始化 libcurl URL 解析器失败";
        return false;
    }
    const CURLUcode setCode = curl_url_set(handle.get(), CURLUPART_URL, url.c_str(), 0);
    if (setCode != CURLUE_OK) {
        error = std::string("URL 语法非法：") + curl_url_strerror(setCode);
        return false;
    }
    ParsedUrl parsed;
    std::string scheme;
    if (!getPart(handle.get(), CURLUPART_SCHEME, 0, scheme)) {
        error = "URL 缺少协议";
        return false;
    }
    parsed.scheme = lowerAscii(scheme);
    if (parsed.scheme != "http" && parsed.scheme != "https") {
        error = "不支持的 URL 协议：" + parsed.scheme + "（只允许 http/https）";
        return false;
    }
    // curl_url 的 userinfo：只要出现了用户名/密码就拒绝（避免把凭据带进日志）。
    std::string user;
    std::string password;
    if ((getPart(handle.get(), CURLUPART_USER, 0, user) && !user.empty()) ||
        (getPart(handle.get(), CURLUPART_PASSWORD, 0, password) && !password.empty())) {
        error = "URL 不允许包含用户信息（userinfo）";
        return false;
    }
    std::string host;
    if (!getPart(handle.get(), CURLUPART_HOST, 0, host) || host.empty()) {
        error = "URL 缺少主机名";
        return false;
    }
    if (host.size() >= 2 && host.front() == '[' && host.back() == ']') {
        host = host.substr(1, host.size() - 2);
        parsed.ipv6 = true;
    } else {
        parsed.ipv6 = host.find(':') != std::string::npos;
    }
    parsed.host = lowerAscii(host);
    if (!validHostText(parsed.host, parsed.ipv6)) {
        error = "URL 主机名含非法字符或为空";
        return false;
    }
    std::string portText;
    if (getPart(handle.get(), CURLUPART_PORT, 0, portText) && !portText.empty()) {
        if (portText.size() > 5) {
            error = "URL 端口非法";
            return false;
        }
        int port = 0;
        for (const char c : portText) {
            if (c < '0' || c > '9') {
                error = "URL 端口不是十进制数字";
                return false;
            }
            port = port * 10 + (c - '0');
        }
        if (port < 1 || port > 65535) {
            error = "URL 端口超出范围";
            return false;
        }
        parsed.port = static_cast<std::uint16_t>(port);
        parsed.explicitPort = true;
    } else {
        parsed.port = defaultPortFor(parsed.scheme);
        parsed.explicitPort = false;
    }
    std::string path;
    if (!getPart(handle.get(), CURLUPART_PATH, 0, path) || path.empty()) {
        path = "/";
    }
    if (path.front() != '/') {
        path.insert(path.begin(), '/');
    }
    if (path.find('\\') != std::string::npos) {
        error = "URL 路径包含非法反斜杠";
        return false;
    }
    std::string query;
    if (getPart(handle.get(), CURLUPART_QUERY, 0, query) && !query.empty()) {
        path += "?";
        path += query;
    }
    parsed.path = std::move(path);
    out = std::move(parsed);
    if (keepHandle != nullptr) {
        *keepHandle = handle.release();
    }
    return true;
}

}  // namespace

std::string ParsedUrl::origin() const {
    std::string result = scheme + "://";
    result += ipv6 ? ("[" + host + "]") : host;
    if (port != 0 && port != defaultPortFor(scheme)) {
        result += ":" + std::to_string(port);
    }
    return result;
}

std::string ParsedUrl::pathOnly() const {
    const std::size_t question = path.find('?');
    return question == std::string::npos ? path : path.substr(0, question);
}

const char* UrlPolicy::defaultFeedUrl() {
    return "https://alist.1class.top/PlugFoundry";
}

bool UrlPolicy::parse(const std::string& rawUrl, ParsedUrl& out, std::string& error) {
    error.clear();
    return parseWithCurl(rawUrl, out, nullptr, error);
}

bool UrlPolicy::isLoopbackHost(const std::string& host) {
    const std::string lower = lowerAscii(host);
    if (lower == "localhost" || lower == "::1" || lower == "localhost.") {
        return true;
    }
    std::size_t start = 0;
    int parts = 0;
    bool firstIs127 = false;
    for (;;) {
        if (parts >= 4) {
            return false;
        }
        const std::size_t dot = lower.find('.', start);
        const std::string piece =
            lower.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
        if (piece.empty() || piece.size() > 3) {
            return false;
        }
        int value = 0;
        for (const char c : piece) {
            if (c < '0' || c > '9') {
                return false;
            }
            value = value * 10 + (c - '0');
        }
        if (value > 255) {
            return false;
        }
        if (parts == 0) {
            firstIs127 = value == 127;
        }
        ++parts;
        if (dot == std::string::npos) {
            break;
        }
        start = dot + 1;
    }
    return parts == 4 && firstIs127;
}

bool UrlPolicy::validateEndpoint(const std::string& url, bool allowLoopbackHttp, ParsedUrl& out,
                                 std::string& error) {
    error.clear();
    ParsedUrl parsed;
    if (!parse(url, parsed, error)) {
        return false;
    }
    if (parsed.scheme == "https") {
        out = std::move(parsed);
        return true;
    }
    if (!allowLoopbackHttp) {
        error = "URL 必须使用 HTTPS（仅 PLUGFOUNDRY_UPDATE_FEED 指向 loopback 测试源时允许 HTTP）：" +
                url;
        return false;
    }
    if (!isLoopbackHost(parsed.host)) {
        error = "测试模式只允许 loopback HTTP 地址，拒绝：" + parsed.origin();
        return false;
    }
    out = std::move(parsed);
    return true;
}

bool UrlPolicy::resolveFeed(ParsedUrl& feed, std::string& basePath, bool& allowLoopbackHttp,
                            std::string& error) {
    error.clear();
    basePath.clear();
    allowLoopbackHttp = false;
    std::string raw;
    const bool fromEnv = readFeedOverride(raw);
    if (!fromEnv) {
        raw = defaultFeedUrl();
    }
    ParsedUrl parsed;
    CURLU* rawHandle = nullptr;
    if (!parseWithCurl(raw, parsed, &rawHandle, error)) {
        error = std::string("更新源 URL 非法：") + error;
        return false;
    }
    CurlUrlPtr handle(rawHandle);
    if (parsed.path.find('?') != std::string::npos) {
        error = "更新源 URL 不允许带查询参数";
        return false;
    }
    if (parsed.scheme == "http") {
        if (!fromEnv || !isLoopbackHost(parsed.host)) {
            error = "更新源必须使用 HTTPS（仅 PLUGFOUNDRY_UPDATE_FEED 指向 loopback 测试源时允许 HTTP）";
            return false;
        }
        allowLoopbackHttp = true;
    }
    std::string decoded;
    char* rawPath = nullptr;
    const CURLUcode pathCode = curl_url_get(handle.get(), CURLUPART_PATH, &rawPath, CURLU_URLDECODE);
    if (pathCode != CURLUE_OK) {
        error = "更新源 URL 路径解码失败";
        return false;
    }
    decoded.assign(rawPath == nullptr ? "" : rawPath);
    curl_free(rawPath);
    for (const unsigned char c : decoded) {
        if (c == 0 || c < 0x20 || c == 0x7F) {
            error = "更新源 URL 路径包含控制字符";
            return false;
        }
    }
    if (decoded.empty()) {
        decoded = "/";
    }
    while (decoded.size() > 1 && decoded.back() == '/') {
        decoded.pop_back();
    }
    if (decoded.front() != '/') {
        decoded.insert(decoded.begin(), '/');
    }
    basePath = decoded;
    feed = std::move(parsed);
    return true;
}

bool UrlPolicy::resolveRedirect(const ParsedUrl& current, const std::string& location,
                                bool allowLoopbackHttp, ParsedUrl& next, std::string& error) {
    error.clear();
    const std::string target = TextCodec::trim(location);
    if (target.empty()) {
        error = "重定向响应缺少 Location";
        return false;
    }
    std::string candidate;
    const std::string lower = lowerAscii(target);
    if (lower.rfind("http://", 0) == 0 || lower.rfind("https://", 0) == 0) {
        candidate = target;
    } else if (target.rfind("//", 0) == 0) {
        candidate = current.scheme + ":" + target;
    } else if (target.front() == '/') {
        candidate = current.origin() + target;
    } else if (target.front() == '?') {
        candidate = current.origin() + current.pathOnly() + target;
    } else {
        std::string basePath = current.pathOnly();
        const std::size_t slash = basePath.rfind('/');
        if (slash == std::string::npos) {
            basePath = "/";
        } else {
            basePath.resize(slash + 1);
        }
        candidate = current.origin() + basePath + target;
    }
    ParsedUrl parsed;
    if (!validateEndpoint(candidate, allowLoopbackHttp, parsed, error)) {
        return false;
    }
    if (current.scheme == "https" && parsed.scheme == "http") {
        error = "禁止 HTTPS→HTTP 重定向降级：" + candidate;
        return false;
    }
    next = std::move(parsed);
    return true;
}

std::string UrlPolicy::joinApiPath(const std::string& basePath, const std::string& child) {
    std::string base = basePath;
    if (base.empty()) {
        base = "/";
    }
    while (base.size() > 1 && base.back() == '/') {
        base.pop_back();
    }
    if (child.empty()) {
        return base;
    }
    if (base == "/") {
        return "/" + child;
    }
    return base + "/" + child;
}

}  // namespace auto_update
