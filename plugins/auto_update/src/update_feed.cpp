// 更新源版本查询入口：列出根目录并选版本，再委托 FeedOperations 解析资产。

#include "update_feed.h"

#include <atomic>
#include <string>
#include <utility>
#include <vector>

#include "update_feed_internal.h"
#include "update_http.h"
#include "update_text.h"
#include "update_url.h"
#include "update_version.h"

namespace auto_update {
bool FeedClient::resolveLatest(const std::string& currentVersion, const std::atomic<bool>* cancel,
                               bool& hasUpdate, UpdateRelease& release, std::string& error) const {
    error.clear();
    hasUpdate = false;
    SemVersion current;
    if (!parseSemVersion(currentVersion, current)) {
        error = "当前宿主版本号非法（PLUGFOUNDRY_VERSION=\"" + currentVersion + "\"）";
        return false;
    }
    ParsedUrl feed;
    std::string basePath;
    bool allowLoopbackHttp = false;
    if (!UrlPolicy::resolveFeed(feed, basePath, allowLoopbackHttp, error)) {
        return false;
    }
    HttpClient http;
    std::vector<DirEntry> entries;
    if (!FeedOperations::listRoot(http, feed, basePath, allowLoopbackHttp, cancel, entries, error)) {
        return false;
    }
    const DirEntry* best = nullptr;
    SemVersion bestVersion;
    for (const DirEntry& entry : entries) {
        if (!entry.isDir) {
            continue;
        }
        SemVersion version;
        if (!parseVersionDirectoryName(entry.name, version)) {
            continue;  // 非 semver 目录忽略
        }
        if (compareSemVersion(version, current) <= 0) {
            continue;  // 旧版本/当前版本目录忽略
        }
        if (best == nullptr || compareSemVersion(version, bestVersion) > 0) {
            best = &entry;
            bestVersion = version;
        }
    }
    if (best == nullptr) {
        return true;
    }
    UpdateRelease parsed;
    if (!FeedOperations::resolveDirectoryRelease(http, feed, basePath, allowLoopbackHttp, *best, bestVersion,
                                 cancel, parsed, error)) {
        return false;
    }
    release = std::move(parsed);
    hasUpdate = true;
    return true;
}

bool FeedClient::resolveVersion(const std::string& targetVersion, const std::atomic<bool>* cancel,
                                UpdateRelease& release, std::string& error) const {
    error.clear();
    SemVersion target;
    if (!parseSemVersion(targetVersion, target)) {
        error = "目标更新版本号非法：" + targetVersion;
        return false;
    }
    ParsedUrl feed;
    std::string basePath;
    bool allowLoopbackHttp = false;
    if (!UrlPolicy::resolveFeed(feed, basePath, allowLoopbackHttp, error)) {
        return false;
    }
    HttpClient http;
    std::vector<DirEntry> entries;
    if (!FeedOperations::listRoot(http, feed, basePath, allowLoopbackHttp, cancel, entries, error)) {
        return false;
    }
    const DirEntry* match = nullptr;
    std::vector<DirEntry>::const_iterator found;
    for (auto it = entries.begin(); it != entries.end(); ++it) {
        if (!it->isDir) {
            continue;
        }
        SemVersion version;
        if (!parseVersionDirectoryName(it->name, version)) {
            continue;
        }
        if (compareSemVersion(version, target) == 0) {
            match = &(*it);
            found = it;
            break;
        }
    }
    if (match == nullptr) {
        error = "更新源中找不到版本 " + targetVersion + " 的目录";
        return false;
    }
    UpdateRelease parsed;
    if (!FeedOperations::resolveDirectoryRelease(http, feed, basePath, allowLoopbackHttp, *found, target, cancel,
                                 parsed, error)) {
        return false;
    }
    release = std::move(parsed);
    return true;
}

}  // namespace auto_update
