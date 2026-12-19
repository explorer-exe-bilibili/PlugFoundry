#pragma once

// ============================================================================
//  include/update_http.h —— 基于 libcurl 的 HTTPS 客户端（系统 schannel 校验）
//
//  · 依赖 vcpkg curl（Windows 默认 schannel）：TLS 对端/主机名校验保持开启，
//    不关闭证书验证；代理沿用 libcurl 默认环境处理；
//  · 每跳重定向由本类关闭 curl 自动跳转后手动解析 Location，再交给
//    UrlPolicy::resolveRedirect 校验协议/loopback 策略，显式禁止 HTTPS→HTTP；
//  · Range 续传、Content-Length/Content-Range 校验与进度回调用 libcurl 传输回调；
//  · 取消通过 CURLOPT_XFERINFOFUNCTION + 读写回调检查，作为插件卸载 join 的上界。
// ============================================================================

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

namespace auto_update {

/** @brief libcurl HTTP 文本请求与文件下载（无状态，可在工作线程反复调用）。 */
class HttpClient {
public:
    HttpClient() = default;

    /**
     * @brief 发送 POST JSON 并读取响应体（不自动判 200；由调用方检查 status）。
     * @param[in]  url              请求地址（https；测试环境可为 loopback http）。
     * @param[in]  allowLoopbackHttp 是否允许 loopback http（来自 UrlPolicy::resolveFeed）。
     * @param[in]  jsonBody         UTF-8 JSON 请求体。
     * @param[in]  maxResponseBytes 响应体字节上限（超过即失败，不静默截断）。
     * @param[out] responseBody     响应体。
     * @param[out] status           最终 HTTP 状态码（重定向已跟随）。
     * @param[out] finalUrl         最终请求 URL。
     * @param[out] error            失败原因（中文）。
     * @param[in]  cancel           可选取消标记。
     * @return true = 收到最终响应并读完响应体（status 可能是 4xx/5xx）。
     */
    bool postJson(const std::string& url, bool allowLoopbackHttp, const std::string& jsonBody,
                  std::size_t maxResponseBytes, std::string& responseBody, long& status,
                  std::string& finalUrl, std::string& error,
                  const std::atomic<bool>* cancel = nullptr) const;

    /**
     * @brief 发送 GET 并读取文本响应体（上限保护）。
     * @param[in]  url              请求地址。
     * @param[in]  allowLoopbackHttp 是否允许 loopback http。
     * @param[in]  maxResponseBytes 响应体上限。
     * @param[out] responseBody     响应体。
     * @param[out] status           最终 HTTP 状态码。
     * @param[out] finalUrl         最终请求 URL。
     * @param[out] error            失败原因（中文）。
     * @param[in]  cancel           可选取消标记。
     * @return true = 收到最终响应并读完响应体。
     */
    bool getText(const std::string& url, bool allowLoopbackHttp, std::size_t maxResponseBytes,
                 std::string& responseBody, long& status, std::string& finalUrl,
                 std::string& error, const std::atomic<bool>* cancel = nullptr) const;

    /**
     * @brief 下载 URL 到 `.part` 文件，支持 Range 续传与断点重下。
     *
     * 行为：
     *   · `.part` 已存在且大小在 (0, expectedTotal) 时发送 `Range: bytes=<size>-`；
     *   · 服务端返回 206 且 Content-Range 起始匹配 → 追加写入；
     *   · 服务端忽略 Range 返回 200 → 截断文件从头下载；
     *   · 416 / Content-Range/Content-Length 与续传不匹配 → 删除 `.part` 整包重下一次；
     *   · 网络失败时保留已下载的 `.part` 供下次续传；每块检查取消标记。
     *
     * @param[in]  url              下载地址（已通过 UrlPolicy 校验）。
     * @param[in]  allowLoopbackHttp 是否允许 loopback http。
     * @param[in]  partPath         `.part` 目标文件路径。
     * @param[in]  expectedTotal    预期总字节数（>0；用于上限/Content-Length 校验）。
     * @param[in]  cancel           可选取消标记。
     * @param[in]  onProgress       进度回调（已写入总字节数, 预期总字节数）；可为空。
     * @param[out] error            失败原因（中文）。
     * @return true = 完整下载到 `.part` 且大小等于 expectedTotal。
     */
    bool download(const std::string& url, bool allowLoopbackHttp,
                  const std::filesystem::path& partPath, std::uint64_t expectedTotal,
                  const std::atomic<bool>* cancel,
                  const std::function<void(std::uint64_t, std::uint64_t)>& onProgress,
                  std::string& error) const;
};

}  // namespace auto_update
