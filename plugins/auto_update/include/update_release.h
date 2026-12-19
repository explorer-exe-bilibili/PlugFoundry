#pragma once

// ============================================================================
//  include/update_release.h —— 从更新源解析出的一个可更新版本
//
//  version 是规范 semver 字符串（"0.4.0"），directoryName 是更新源里的版本目录
//  原名（"v0.4.0" 或 "0.4.0"）。downloadUrl 已经通过 UrlPolicy 校验，sha256 为
//  小写 64 位 hex；size 是更新包字节数上限/预期值（<= 200 MiB）。
// ============================================================================

#include <cstdint>
#include <string>

namespace auto_update {

/** @brief 一个已解析、待下载的更新版本（纯数据）。 */
struct UpdateRelease {
    std::string version;        /**< 规范版本号（无 v 前缀），如 "0.4.0"。 */
    std::string directoryName;  /**< 更新源版本目录原名，如 "v0.4.0" / "0.4.0"。 */
    std::string downloadUrl;    /**< 已验证的下载 URL（由 fs/get raw_url 或清单 https URL 得到）。 */
    std::uint64_t size = 0;     /**< 预期压缩包大小（字节）。 */
    std::string sha256;         /**< 预期压缩包 SHA-256（小写 hex）。 */
    std::string filename;       /**< 本地安全文件名（无路径分隔符）。 */
    std::string notes;          /**< 清单 notes（可选，仅日志/展示）。 */
    std::string source;         /**< "manifest"（update.json）或 "fallback"（zip+.sha256）。 */
    bool allowLoopbackHttp = false; /**< 下载时是否沿用测试源的 loopback HTTP 许可。 */
};

}  // namespace auto_update
