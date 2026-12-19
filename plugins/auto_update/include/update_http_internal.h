#pragma once

// ============================================================================
//  include/update_http_internal.h —— update_http 两个实现文件共享的 curl 小工具
//
//  只在 update_http.cpp（文本请求）与 update_http_download.cpp（文件下载）内部
//  使用，不是插件公共接口。集中放置 easy handle RAII、响应头捕获、取消回调、
//  TLS/协议选项配置与错误文本格式化，保证两条传输路径使用同一套安全选项。
// ============================================================================

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include <curl/curl.h>

#include "update_text.h"

namespace auto_update {
namespace curl_detail {

/** @brief 进程内只初始化一次 libcurl 全局状态。 */
inline void ensureCurlGlobal() {
    static std::once_flag once;
    std::call_once(once, []() {
        curl_global_init(CURL_GLOBAL_DEFAULT);
    });
}

/** @brief CURL* 的 RAII 包装。 */
struct CurlEasy {
    CURL* handle = nullptr;
    CurlEasy() : handle(curl_easy_init()) {}
    ~CurlEasy() {
        if (handle != nullptr) {
            curl_easy_cleanup(handle);
        }
    }
    CurlEasy(const CurlEasy&) = delete;
    CurlEasy& operator=(const CurlEasy&) = delete;
    explicit operator bool() const noexcept { return handle != nullptr; }
};

/** @brief curl_slist 的 RAII 包装。 */
struct CurlSlist {
    curl_slist* list = nullptr;
    ~CurlSlist() {
        if (list != nullptr) {
            curl_slist_free_all(list);
        }
    }
    void append(const std::string& header) {
        curl_slist* next = curl_slist_append(list, header.c_str());
        if (next != nullptr) {
            list = next;
        }
    }
    CurlSlist() = default;
    CurlSlist(const CurlSlist&) = delete;
    CurlSlist& operator=(const CurlSlist&) = delete;
};

/** @brief 响应头捕获：状态行重置当前块，键名统一小写。 */
struct HeaderCapture {
    long status = 0;
    std::vector<std::pair<std::string, std::string>> headers;

    /** @brief 取第一个同名头（大小写不敏感）。 */
    std::string value(const char* name) const {
        for (const auto& entry : headers) {
            if (entry.first == name) {
                return entry.second;
            }
        }
        return {};
    }
};

/** @brief 响应头回调：解析状态行与键值对。 */
inline std::size_t onHeader(char* buffer, std::size_t size, std::size_t count, void* userData) {
    const std::size_t length = size * count;
    auto* capture = static_cast<HeaderCapture*>(userData);
    std::string line(buffer, length);
    while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
        line.pop_back();
    }
    if (line.rfind("HTTP/", 0) == 0) {
        // 状态行：可能是代理 CONNECT 或 100 Continue 的中间响应，重置当前块。
        const std::size_t space = line.find(' ');
        if (space != std::string::npos) {
            const std::string codeText = line.substr(space + 1, 3);
            char* end = nullptr;
            const long code = std::strtol(codeText.c_str(), &end, 10);
            capture->status = (end != codeText.c_str()) ? code : 0;
        } else {
            capture->status = 0;
        }
        capture->headers.clear();
        return length;
    }
    if (line.empty()) {
        return length;
    }
    const std::size_t colon = line.find(':');
    if (colon != std::string::npos) {
        std::string key = line.substr(0, colon);
        for (char& c : key) {
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        }
        capture->headers.emplace_back(std::move(key),
                                      TextCodec::trim(std::string_view(line).substr(colon + 1)));
    }
    return length;
}

/** @brief 取消检查回调（libcurl 约定返回非 0 中止传输）。 */
inline int onXfer(void* userData, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    const auto* cancel = static_cast<const std::atomic<bool>*>(userData);
    return (cancel != nullptr && cancel->load(std::memory_order_relaxed)) ? 1 : 0;
}

/** @brief 把 curl 错误转成中文可读原因。 */
inline std::string curlErrorText(CURLcode code, const char* errorBuffer) {
    if (errorBuffer != nullptr && errorBuffer[0] != '\0') {
        return std::string(errorBuffer) + "（curl：" + curl_easy_strerror(code) + "）";
    }
    return curl_easy_strerror(code);
}

/** @brief 非负十进制整数解析。 */
inline bool parseUint64(const std::string& text, std::uint64_t& value) {
    if (text.empty() || text.size() > 20) {
        return false;
    }
    std::uint64_t parsed = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') {
            return false;
        }
        const std::uint64_t digit = static_cast<std::uint64_t>(c - '0');
        if (parsed > (UINT64_MAX - digit) / 10) {
            return false;
        }
        parsed = parsed * 10 + digit;
    }
    value = parsed;
    return true;
}

/** @brief 配置单个 easy handle 的公共安全/传输选项。 */
inline void configureEasy(CURL* easy, const std::string& url, bool allowLoopbackHttp,
                   const std::atomic<bool>* cancel, HeaderCapture* headers, char* errorBuffer) {
    curl_easy_reset(easy);
    curl_easy_setopt(easy, CURLOPT_URL, url.c_str());
    curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);
    // 关闭自动重定向：由调用方逐跳校验 Location（防止 HTTPS→HTTP 降级/非法主机）。
    curl_easy_setopt(easy, CURLOPT_FOLLOWLOCATION, 0L);
    // TLS 对端与主机名校验保持开启（显式设置，避免依赖默认值变化）。
    curl_easy_setopt(easy, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(easy, CURLOPT_SSL_VERIFYHOST, 2L);
    curl_easy_setopt(easy, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(easy, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(easy, CURLOPT_LOW_SPEED_TIME, 30L);
    const char* protocols = allowLoopbackHttp ? "http,https" : "https";
    curl_easy_setopt(easy, CURLOPT_PROTOCOLS_STR, protocols);
    curl_easy_setopt(easy, CURLOPT_REDIR_PROTOCOLS_STR, protocols);
    curl_easy_setopt(easy, CURLOPT_USERAGENT, "PlugFoundry-AutoUpdate/0.3.0");
    curl_easy_setopt(easy, CURLOPT_HEADERFUNCTION, &onHeader);
    curl_easy_setopt(easy, CURLOPT_HEADERDATA, headers);
    curl_easy_setopt(easy, CURLOPT_ERRORBUFFER, errorBuffer);
    if (cancel != nullptr) {
        curl_easy_setopt(easy, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(easy, CURLOPT_XFERINFOFUNCTION, &onXfer);
        curl_easy_setopt(easy, CURLOPT_XFERINFODATA, const_cast<std::atomic<bool>*>(cancel));
    } else {
        curl_easy_setopt(easy, CURLOPT_NOPROGRESS, 1L);
    }
}

}  // namespace curl_detail
}  // namespace auto_update
