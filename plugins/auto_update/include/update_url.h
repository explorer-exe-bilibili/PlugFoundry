#pragma once

// ============================================================================
//  include/update_url.h —— 更新源/下载地址校验（libcurl CURLU 解析）
//
//  安全策略（与用户方案一致）：
//    · 默认更新源 https://alist.1class.top/PlugFoundry；
//    · 只有环境变量 PLUGFOUNDRY_UPDATE_FEED 指向 loopback HTTP（127.0.0.1 /
//      localhost / [::1]）时才允许 HTTP（自动化测试用）；
//    · 任何 HTTPS 请求都不得重定向到 HTTP（显式拒绝，不依赖 libcurl 默认行为）；
//    · 拒绝 URL 里的 userinfo 与片段（避免凭据进日志/语义歧义）。
//
//  URL 语法解析与校验使用 libcurl 的 CURLU API；Alist/OpenList API 端点由更新源
//  的 origin 派生：<origin>/api/fs/list 与 <origin>/api/fs/get。
// ============================================================================

#include <cstdint>
#include <string>

namespace auto_update {

/** @brief 解析后的 HTTP(S) URL（host 不含 IPv6 方括号；path 含查询串）。 */
struct ParsedUrl {
    std::string scheme;        /**< 小写 "http" 或 "https"。 */
    std::string host;          /**< 小写主机名/IP（IPv6 不带方括号）。 */
    std::uint16_t port = 0;    /**< 实际端口（缺省 80/443）。 */
    bool explicitPort = false; /**< URL 是否显式写了端口。 */
    bool ipv6 = false;         /**< host 是否为 IPv6 字面量。 */
    std::string path = "/";    /**< 以 `/` 开头的原始路径与查询串（已编码）。 */

    /** @brief 规范化后的 origin（scheme://host[:port]，默认端口不写出）。 */
    std::string origin() const;
    /** @brief 不带查询串的路径部分（以 `/` 开头）。 */
    std::string pathOnly() const;
};

/** @brief URL 解析与安全策略（无状态静态函数，基于 libcurl CURLU）。 */
class UrlPolicy {
public:
    /** @brief 默认更新源根 URL。 */
    static const char* defaultFeedUrl();

    /**
     * @brief 解析一个绝对 http(s) URL（不做 HTTPS 策略校验）。
     * @param[in]  url   输入 URL。
     * @param[out] out   解析结果。
     * @param[out] error 失败原因（中文）。
     * @return true = 语法合法。
     */
    static bool parse(const std::string& url, ParsedUrl& out, std::string& error);

    /**
     * @brief 判断主机名/IP 是否是 loopback（localhost / 127.0.0.0/8 / ::1）。
     * @param[in] host 不带方括号的主机名。
     * @return true = 是 loopback。
     */
    static bool isLoopbackHost(const std::string& host);

    /**
     * @brief 校验一个可发起请求的绝对 URL 是否符合 HTTPS/测试 loopback 策略。
     * @param[in]  url                输入 URL。
     * @param[in]  allowLoopbackHttp  true = 允许 http 且仅限 loopback 主机。
     * @param[out] out                解析结果。
     * @param[out] error              失败原因（中文）。
     * @return true = 允许请求。
     */
    static bool validateEndpoint(const std::string& url, bool allowLoopbackHttp, ParsedUrl& out,
                                 std::string& error);

    /**
     * @brief 解析环境变量 PLUGFOUNDRY_UPDATE_FEED 或默认更新源。
     * @param[out] feed              更新源根 URL（不含查询串）。
     * @param[out] basePath          URL 解码后的基础路径（以 `/` 开头，无尾斜杠，根为 `/`）。
     * @param[out] allowLoopbackHttp 是否允许 loopback HTTP（仅 env 覆盖为 loopback http 时为真）。
     * @param[out] error             失败原因（中文）。
     * @return true = 更新源配置合法。
     */
    static bool resolveFeed(ParsedUrl& feed, std::string& basePath, bool& allowLoopbackHttp,
                            std::string& error);

    /**
     * @brief 解析重定向 Location 并校验目标符合安全策略。
     * @param[in]  current            当前 URL（用于解析相对地址）。
     * @param[in]  location           响应的 Location 头原文。
     * @param[in]  allowLoopbackHttp  是否允许 loopback HTTP。
     * @param[out] next               重定向目标。
     * @param[out] error              失败原因（中文）。
     * @return true = 允许跟随；false = 目标非法或发生 HTTPS→HTTP 降级。
     */
    static bool resolveRedirect(const ParsedUrl& current, const std::string& location,
                                bool allowLoopbackHttp, ParsedUrl& next, std::string& error);

    /**
     * @brief 拼接 Alist API 的 path 字段：basePath + "/" + child。
     * @param[in] basePath 基础路径（`/` 或 `/PlugFoundry`）。
     * @param[in] child    子目录名或相对路径（不带前导 `/`）。
     * @return 拼接后的 API 路径。
     */
    static std::string joinApiPath(const std::string& basePath, const std::string& child);
};

}  // namespace auto_update
