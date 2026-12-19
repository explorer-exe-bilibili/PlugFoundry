// libcurl 文件下载实现：Range 续传、Content-Range/Content-Length 校验、逐跳
// 重定向策略与取消检查。文本请求实现在 update_http.cpp。

#include "update_http.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <system_error>
#include <vector>

#include <curl/curl.h>

#include "update_http_internal.h"
#include "update_url.h"

namespace auto_update {
namespace {

constexpr int kMaxRedirects = 10;
using namespace curl_detail;
/** @brief 解析 Content-Range: bytes start-end/total（total 可为 *）。 */
bool parseContentRange(const std::string& value, std::uint64_t& start, std::uint64_t& end,
                       bool& hasTotal, std::uint64_t& total) {
    std::string work = value;
    if (work.size() < 6) {
        return false;
    }
    std::string prefix = work.substr(0, 6);
    for (char& c : prefix) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    if (prefix != "bytes ") {
        return false;
    }
    work = TextCodec::trim(work.substr(6));
    const std::size_t dash = work.find('-');
    const std::size_t slash = work.find('/');
    if (dash == std::string::npos || slash == std::string::npos || slash < dash) {
        return false;
    }
    if (!parseUint64(work.substr(0, dash), start) ||
        !parseUint64(work.substr(dash + 1, slash - dash - 1), end)) {
        return false;
    }
    if (end < start) {
        return false;
    }
    const std::string totalText = TextCodec::trim(work.substr(slash + 1));
    if (totalText == "*") {
        hasTotal = false;
        total = 0;
    } else {
        if (!parseUint64(totalText, total)) {
            return false;
        }
        hasTotal = true;
    }
    return true;
}

/** @brief 取已存在普通文件大小；不存在/不是普通文件返回 false。 */
bool existingFileSize(const std::filesystem::path& path, std::uint64_t& size) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) {
        return false;
    }
    const std::uintmax_t value = std::filesystem::file_size(path, ec);
    if (ec) {
        return false;
    }
    size = static_cast<std::uint64_t>(value);
    return true;
}

/** @brief 一次下载尝试的写回调上下文。 */
struct DownloadContext {
    HeaderCapture headers;
    std::ofstream file;
    bool outputPrepared = false;
    bool failed = false;
    bool retryFresh = false;
    std::string error;
    std::filesystem::path partPath;
    std::uint64_t expectedTotal = 0;
    std::uint64_t resumeOffset = 0;
    std::uint64_t startOffset = 0;
    std::uint64_t totalWritten = 0;
    bool append = false;
    const std::atomic<bool>* cancel = nullptr;
    const std::function<void(std::uint64_t, std::uint64_t)>* onProgress = nullptr;
};

/** @brief 校验最终响应头并按 200/206 打开目标文件。 */
bool prepareDownloadOutput(DownloadContext& ctx) {
    const long status = ctx.headers.status;
    if (status == 206) {
        std::uint64_t rangeStart = 0;
        std::uint64_t rangeEnd = 0;
        std::uint64_t rangeTotal = 0;
        bool hasTotal = false;
        if (ctx.resumeOffset == 0 ||
            !parseContentRange(ctx.headers.value("content-range"), rangeStart, rangeEnd,
                               hasTotal, rangeTotal) ||
            rangeStart != ctx.resumeOffset ||
            (hasTotal && ctx.expectedTotal > 0 && rangeTotal != ctx.expectedTotal)) {
            ctx.failed = true;
            ctx.retryFresh = true;
            ctx.error = "HTTP 206 续传范围与本地 .part 不匹配";
            return false;
        }
        uint64_t existing = 0;
        if (!existingFileSize(ctx.partPath, existing) || existing != ctx.resumeOffset) {
            ctx.failed = true;
            ctx.retryFresh = true;
            ctx.error = "本地 .part 大小与续传偏移不一致";
            return false;
        }
        ctx.append = true;
        ctx.startOffset = ctx.resumeOffset;
    } else if (status == 200) {
        ctx.append = false;
        ctx.startOffset = 0;
    } else {
        ctx.failed = true;
        ctx.error = "下载失败：HTTP " + std::to_string(status);
        return false;
    }
    std::uint64_t contentLength = 0;
    if (parseUint64(ctx.headers.value("content-length"), contentLength) && ctx.expectedTotal > 0) {
        const std::uint64_t expectedBody =
            ctx.append ? ctx.expectedTotal - ctx.startOffset : ctx.expectedTotal;
        if (contentLength != expectedBody) {
            ctx.failed = true;
            if (ctx.append) {
                ctx.retryFresh = true;
                ctx.error = "HTTP 206 Content-Length 与续传预期不一致";
            } else {
                ctx.error = "下载大小与预期不一致：服务器 Content-Length=" +
                            std::to_string(contentLength) + "，预期 " +
                            std::to_string(expectedBody);
            }
            return false;
        }
    }
    const std::ios::openmode mode =
        ctx.append ? (std::ios::binary | std::ios::app) : (std::ios::binary | std::ios::trunc);
    ctx.file.open(ctx.partPath, mode);
    if (!ctx.file) {
        ctx.failed = true;
        ctx.error = "无法打开下载临时文件写入";
        return false;
    }
    ctx.totalWritten = ctx.startOffset;
    ctx.outputPrepared = true;
    return true;
}

/** @brief 下载写回调：重定向/错误响应丢弃 body，200/206 流式落盘并回报进度。 */
std::size_t onDownloadWrite(char* ptr, std::size_t size, std::size_t count, void* userData) {
    auto* ctx = static_cast<DownloadContext*>(userData);
    const std::size_t bytes = size * count;
    if (ctx->failed) {
        return 0;
    }
    if (ctx->cancel != nullptr && ctx->cancel->load(std::memory_order_relaxed)) {
        ctx->failed = true;
        ctx->error = "更新操作已取消";
        return 0;
    }
    const long status = ctx->headers.status;
    if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308 ||
        status == 416) {
        return bytes;  // 丢弃重定向/范围失败响应体，后续按状态处理
    }
    if (status != 200 && status != 206) {
        return bytes;  // 错误响应体不写进 .part，由调用方根据状态报错
    }
    if (!ctx->outputPrepared && !prepareDownloadOutput(*ctx)) {
        return 0;
    }
    if (ctx->expectedTotal > 0 && ctx->totalWritten + bytes > ctx->expectedTotal) {
        ctx->failed = true;
        ctx->error = "下载数据超过预期大小（" + std::to_string(ctx->expectedTotal) + " 字节）";
        return 0;
    }
    ctx->file.write(ptr, static_cast<std::streamsize>(bytes));
    if (!ctx->file) {
        ctx->failed = true;
        ctx->error = "写入下载文件失败（磁盘空间不足或权限不足）";
        return 0;
    }
    ctx->totalWritten += bytes;
    if (ctx->onProgress != nullptr && *ctx->onProgress) {
        (*ctx->onProgress)(ctx->totalWritten, ctx->expectedTotal);
    }
    return bytes;
}

/** @brief 执行一次下载尝试（单跳重定向循环）；需要整包重下时 retryFresh=true。 */
bool downloadOnce(const std::string& initialUrl, bool allowLoopbackHttp,
                  const std::filesystem::path& partPath, std::uint64_t expectedTotal,
                  std::uint64_t resumeOffset,
                  const std::atomic<bool>* cancel,
                  const std::function<void(std::uint64_t, std::uint64_t)>& onProgress,
                  bool& retryFresh, std::string& error) {
    error.clear();
    retryFresh = false;
    ParsedUrl current;
    if (!UrlPolicy::validateEndpoint(initialUrl, allowLoopbackHttp, current, error)) {
        return false;
    }
    ensureCurlGlobal();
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
        DownloadContext ctx;
        ctx.partPath = partPath;
        ctx.expectedTotal = expectedTotal;
        ctx.resumeOffset = resumeOffset;
        ctx.cancel = cancel;
        if (onProgress) {
            ctx.onProgress = &onProgress;
        }
        std::vector<char> errorBuffer(CURL_ERROR_SIZE, '\0');
        configureEasy(easy.handle, current.origin() + current.path, allowLoopbackHttp, cancel,
                      &ctx.headers, errorBuffer.data());
        curl_easy_setopt(easy.handle, CURLOPT_HTTPGET, 1L);
        curl_easy_setopt(easy.handle, CURLOPT_WRITEFUNCTION, &onDownloadWrite);
        curl_easy_setopt(easy.handle, CURLOPT_WRITEDATA, &ctx);
        CurlSlist headerList;
        headerList.append("Accept: */*");
        if (resumeOffset > 0) {
            headerList.append("Range: bytes=" + std::to_string(resumeOffset) + "-");
        }
        if (headerList.list != nullptr) {
            curl_easy_setopt(easy.handle, CURLOPT_HTTPHEADER, headerList.list);
        }
        const CURLcode result = curl_easy_perform(easy.handle);
        long responseCode = 0;
        curl_easy_getinfo(easy.handle, CURLINFO_RESPONSE_CODE, &responseCode);
        ctx.headers.status = responseCode;
        if (result != CURLE_OK) {
            if (ctx.failed) {
                error = ctx.error;
                retryFresh = ctx.retryFresh;
            } else if (cancel != nullptr && cancel->load(std::memory_order_relaxed)) {
                error = "更新操作已取消";
            } else {
                error = "下载请求失败：" + curlErrorText(result, errorBuffer.data());
            }
            return false;
        }
        const bool redirect = responseCode == 301 || responseCode == 302 ||
                              responseCode == 303 || responseCode == 307 || responseCode == 308;
        if (redirect) {
            if (hops == kMaxRedirects) {
                error = "HTTP 重定向次数超过上限（" + std::to_string(kMaxRedirects) + "）";
                return false;
            }
            const std::string location = ctx.headers.value("location");
            if (location.empty()) {
                error = "HTTP 重定向响应缺少 Location 头";
                return false;
            }
            ParsedUrl next;
            if (!UrlPolicy::resolveRedirect(current, location, allowLoopbackHttp, next, error)) {
                return false;
            }
            current = std::move(next);
            continue;
        }
        if (responseCode == 416) {
            retryFresh = true;
            error = "服务器拒绝 Range 续传（HTTP 416）";
            return false;
        }
        if (responseCode != 200 && responseCode != 206) {
            const std::string contentType = ctx.headers.value("content-type");
            error = "下载失败：HTTP " + std::to_string(responseCode);
            if (!contentType.empty()) {
                error += "（" + contentType + "）";
            }
            return false;
        }
        if (!ctx.outputPrepared) {
            if (!prepareDownloadOutput(ctx)) {
                error = ctx.error;
                retryFresh = ctx.retryFresh;
                return false;
            }
        }
        if (ctx.expectedTotal > 0 && ctx.totalWritten != ctx.expectedTotal) {
            error = "下载不完整：已收到 " + std::to_string(ctx.totalWritten) + " / " +
                    std::to_string(ctx.expectedTotal) + " 字节（保留 .part 便于续传）";
            return false;
        }
        ctx.file.flush();
        if (!ctx.file) {
            error = "刷新下载文件失败（磁盘空间不足？）";
            return false;
        }
        return true;
    }
    error = "HTTP 重定向处理异常";
    return false;
}

}  // namespace

bool HttpClient::download(const std::string& url, bool allowLoopbackHttp,
                          const std::filesystem::path& partPath, std::uint64_t expectedTotal,
                          const std::atomic<bool>* cancel,
                          const std::function<void(std::uint64_t, std::uint64_t)>& onProgress,
                          std::string& error) const {
    error.clear();
    if (expectedTotal == 0) {
        error = "下载预期大小非法";
        return false;
    }
    std::uint64_t existing = 0;
    bool hasPartial = existingFileSize(partPath, existing) && existing > 0;
    if (hasPartial && existing >= expectedTotal) {
        std::error_code ec;
        std::filesystem::remove(partPath, ec);
        hasPartial = false;
        existing = 0;
    }
    for (int attempt = 0; attempt < 2; ++attempt) {
        const std::uint64_t resumeOffset = (attempt == 0 && hasPartial) ? existing : 0;
        bool retryFresh = false;
        if (downloadOnce(url, allowLoopbackHttp, partPath, expectedTotal, resumeOffset, cancel,
                         onProgress, retryFresh, error)) {
            return true;
        }
        if (retryFresh && attempt == 0) {
            std::error_code ec;
            std::filesystem::remove(partPath, ec);
            continue;
        }
        if (retryFresh) {
            error = "下载失败：服务器范围响应与本地续传不兼容，整包重下仍失败";
        }
        return false;
    }
    return false;
}

}  // namespace auto_update
