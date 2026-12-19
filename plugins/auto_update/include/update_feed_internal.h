#pragma once

// ============================================================================
//  include/update_feed_internal.h —— Alist/OpenList 更新源查询内部操作
//
//  由 update_feed.cpp（FeedClient 公共入口）与 update_feed_ops.cpp（协议细节）
//  共享；不是插件对外头文件。DirEntry 保留更新源目录条目协议字段。
// ============================================================================

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include "update_http.h"
#include "update_text.h"
#include "update_release.h"
#include "update_url.h"
#include "update_version.h"

namespace auto_update {

/** @brief 把字符串规范成小写 64 位 hex SHA-256；非法返回空串（清单/校验文件共用）。 */
inline std::string normalizeFeedSha256Hex(std::string_view text) {
    const std::string trimmed = TextCodec::trim(text);
    if (trimmed.size() != 64) {
        return {};
    }
    std::string out;
    out.reserve(64);
    for (const char c : trimmed) {
        if (c >= '0' && c <= '9') {
            out.push_back(c);
        } else if (c >= 'a' && c <= 'f') {
            out.push_back(c);
        } else if (c >= 'A' && c <= 'F') {
            out.push_back(static_cast<char>(c - 'A' + 'a'));
        } else {
            return {};
        }
    }
    return out;
}
/** @brief 更新源目录条目（只保留协议需要的字段）。 */
struct DirEntry {
    std::string name; /**< 目录条目名。 */
    bool isDir = false; /**< is_dir 字段。 */
    std::uint64_t size = 0; /**< size 字段（文件字节数；目录可能为 0）。 */
};

/** @brief 更新源 API 列表/详情/清单解析操作。 */
class FeedOperations {
public:
    /**
     * @brief 列出更新源 basePath 根目录。
     * @return true = 已取得目录条目。
     */
    static bool listRoot(const HttpClient& http, const ParsedUrl& feed,
                         const std::string& basePath, bool allowLoopbackHttp,
                         const std::atomic<bool>* cancel, std::vector<DirEntry>& entries,
                         std::string& error);

    /**
     * @brief 解析一个版本目录的资产（update.json 优先，回退 zip+.sha256）。
     * @return true = release 已填充且下载 URL 通过 UrlPolicy 校验。
     */
    static bool resolveDirectoryRelease(const HttpClient& http, const ParsedUrl& feed,
                                        const std::string& basePath, bool allowLoopbackHttp,
                                        const DirEntry& dirEntry, const SemVersion& dirVersion,
                                        const std::atomic<bool>* cancel, UpdateRelease& release,
                                        std::string& error);
};

}  // namespace auto_update
