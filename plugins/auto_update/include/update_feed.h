#pragma once

// ============================================================================
//  include/update_feed.h —— Alist/OpenList 更新源客户端
//
//  协议（base URL 默认 https://alist.1class.top/PlugFoundry，可用
//  PLUGFOUNDRY_UPDATE_FEED 覆盖；仅 env 指向 loopback 时允许 HTTP）：
//    POST <origin>/api/fs/list {"path":"<basePath>","password":"","page":1,
//                               "per_page":100,"refresh":false}
//      → code==200, data.content[] {name,is_dir,size,...}
//    POST <origin>/api/fs/get  {"path":"<dir>/<file>","password":""}
//      → code==200, data.raw_url（必须 https；验证后 GET raw_url）
//
//  选版本：basePath 下 is_dir 且名称为 `vX.Y.Z` / `X.Y.Z` 的条目，严格大于当前
//  宿主版本，取最高版本；非 semver 目录（含旧版本）忽略。
//  清单：进入版本目录后优先读取 update.json（经 fs/get raw_url 抓取），验证
//  schema=1、version 与目录版本一致、assets.win64.{url,size,sha256}；没有
//  update.json 才回退到 `PlugFoundry-<ver>-win64.zip` + 同名 `.sha256`。
//  任何 HTML/非 JSON/非 200/code!=200/空 raw_url/越界大小都转成明确错误，不猜。
// ============================================================================

#include <atomic>
#include <string>

#include "update_release.h"

namespace auto_update {

/** @brief Alist/OpenList 更新源查询（无状态；每次调用重新解析 env/更新源）。 */
class FeedClient {
public:
    FeedClient() = default;

    /**
     * @brief 查询更新源上高于 currentVersion 的最高版本并解析其资产信息。
     * @param[in]  currentVersion 当前宿主版本（如 "0.3.0"）。
     * @param[in]  cancel         可选取消标记。
     * @param[out] hasUpdate      true = 找到更高版本并已填充 release。
     * @param[out] release        找到时的版本/资产信息。
     * @param[out] error          失败原因（中文）；成功时为空。
     * @return true = 查询完成（含没有更新）；false = 网络/协议/校验失败。
     */
    bool resolveLatest(const std::string& currentVersion, const std::atomic<bool>* cancel,
                       bool& hasUpdate, UpdateRelease& release, std::string& error) const;

    /**
     * @brief 在更新源里查找指定版本目录并解析资产信息（供重启后重试下载）。
     * @param[in]  targetVersion 目标版本（规范 "x.y.z"）。
     * @param[in]  cancel        可选取消标记。
     * @param[out] release       解析结果。
     * @param[out] error         失败原因（中文）。
     * @return true = 找到并解析成功。
     */
    bool resolveVersion(const std::string& targetVersion, const std::atomic<bool>* cancel,
                        UpdateRelease& release, std::string& error) const;
};

}  // namespace auto_update
