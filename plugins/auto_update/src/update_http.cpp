// libcurl 文本请求实现（POST/GET）：TLS 校验与 schannel 由 curl 提供；
// 重定向逐跳经 UrlPolicy 校验。文件下载实现在 update_http_download.cpp。

#include "update_http.h"

#include <atomic>
#include <string>
#include <vector>

#include <curl/curl.h>

#include "update_http_internal.h"
#include "update_url.h"

namespace auto_update {
namespace {

constexpr int kMaxRedirects = 10;
using namespace curl_detail;
/** @brief 文本响应写回调。 */
struct TextSink {
    std::string body;
    std::size_t maxBytes = 0;
    bool overflow = false;
    bool canceled = false;
    const std::atomic<bool>* cancel = nullptr;
};

std::size_t onTextWrite(char* ptr, std::size_t size, std::size_t count, void* userData) {
    auto* sink = static_cast<TextSink*>(userData);
    const std::size_t bytes = size * count;
    if (sink->cancel != nullptr && sink->cancel->load(std::memory_order_relaxed)) {
        sink->canceled = true;
        return 0;
    }
    if (sink->body.size() + bytes > sink->maxBytes) {
        sink->overflow = true;
        return 0;
    }
    sink->body.append(ptr, bytes);
    return bytes;
}

/** @brief 文本请求公共实现（POST/GET），手动跟随经安全策略校验的重定向。 */
bool requestText(const char* method, const std::string& initialUrl, bool allowLoopbackHttp,
                 const std::string& requestBody,
                 std::size_t maxResponseBytes, std::string& responseBody, long& status,
                 std::string& finalUrl, std::string& error, const std::atomic<bool>* cancel) {
    error.clear();
    responseBody.clear();
    status = 0;
    finalUrl.clear();
    ParsedUrl current;
    if (!UrlPolicy::validateEndpoint(initialUrl, allowLoopbackHttp, current, error)) {
        return false;
    }
    ensureCurlGlobal();
    std::string currentMethod = method;
    std::string currentBody = requestBody;
    for (int hops = 0; hops <= kMaxRedirects; ++hops) {
        if (cancel != nullptr && cancel->load(std::memory_order_relaxed)) {
            error = "更新操作已取消";
            return false;
        }
        CurlEasy easy;
        if (!easy) {
            error = "初始化 libcurl 失败";
            return false;
        }
        HeaderCapture headers;
        TextSink sink;
        sink.maxBytes = maxResponseBytes;
        sink.cancel = cancel;
        std::vector<char> errorBuffer(CURL_ERROR_SIZE, '\0');
        configureEasy(easy.handle, current.origin() + current.path, allowLoopbackHttp, cancel,
                      &headers, errorBuffer.data());
        curl_easy_setopt(easy.handle, CURLOPT_WRITEFUNCTION, &onTextWrite);
        curl_easy_setopt(easy.handle, CURLOPT_WRITEDATA, &sink);
        CurlSlist headerList;
        headerList.append("Accept: application/json");
        if (currentMethod == "POST") {
            headerList.append("Content-Type: application/json; charset=utf-8");
            curl_easy_setopt(easy.handle, CURLOPT_POST, 1L);
            curl_easy_setopt(easy.handle, CURLOPT_POSTFIELDS, currentBody.data());
            curl_easy_setopt(easy.handle, CURLOPT_POSTFIELDSIZE_LARGE,
                             static_cast<curl_off_t>(currentBody.size()));
        } else {
            curl_easy_setopt(easy.handle, CURLOPT_HTTPGET, 1L);
        }
        if (headerList.list != nullptr) {
            curl_easy_setopt(easy.handle, CURLOPT_HTTPHEADER, headerList.list);
        }
        const CURLcode result = curl_easy_perform(easy.handle);
        long responseCode = 0;
        curl_easy_getinfo(easy.handle, CURLINFO_RESPONSE_CODE, &responseCode);
        if (result != CURLE_OK) {
            if (sink.canceled ||
                (cancel != nullptr && cancel->load(std::memory_order_relaxed))) {
                error = "更新操作已取消";
            } else if (sink.overflow) {
                error = "HTTP 响应体超过上限（" + std::to_string(maxResponseBytes) +
                        " 字节），拒绝继续读取";
            } else {
                error = "HTTP 请求失败：" + curlErrorText(result, errorBuffer.data());
            }
            return false;
        }
        headers.status = responseCode;
        const bool redirect = responseCode == 301 || responseCode == 302 ||
                              responseCode == 303 || responseCode == 307 || responseCode == 308;
        if (redirect) {
            if (hops == kMaxRedirects) {
                error = "HTTP 重定向次数超过上限（" + std::to_string(kMaxRedirects) + "）";
                return false;
            }
            const std::string location = headers.value("location");
            if (location.empty()) {
                error = "HTTP 重定向响应缺少 Location 头";
                return false;
            }
            ParsedUrl next;
            if (!UrlPolicy::resolveRedirect(current, location, allowLoopbackHttp, next, error)) {
                return false;
            }
            // HTTP 语义：303 或 301/302 的 POST 改用 GET 且丢弃 body。
            if (responseCode == 303 || ((responseCode == 301 || responseCode == 302) &&
                                        currentMethod == "POST")) {
                currentMethod = "GET";
                currentBody.clear();
            }
            current = std::move(next);
            continue;
        }
        status = responseCode;
        finalUrl = current.origin() + current.path;
        responseBody = std::move(sink.body);
        return true;
    }
    error = "HTTP 重定向处理异常";
    return false;
}

}  // namespace

bool HttpClient::postJson(const std::string& url, bool allowLoopbackHttp,
                          const std::string& jsonBody, std::size_t maxResponseBytes,
                          std::string& responseBody, long& status, std::string& finalUrl,
                          std::string& error, const std::atomic<bool>* cancel) const {
    return requestText("POST", url, allowLoopbackHttp, jsonBody,
                       maxResponseBytes, responseBody, status, finalUrl, error, cancel);
}

bool HttpClient::getText(const std::string& url, bool allowLoopbackHttp,
                         std::size_t maxResponseBytes, std::string& responseBody, long& status,
                         std::string& finalUrl, std::string& error,
                         const std::atomic<bool>* cancel) const {
    return requestText("GET", url, allowLoopbackHttp, std::string(), maxResponseBytes,
                       responseBody, status, finalUrl, error, cancel);
}

}  // namespace auto_update
