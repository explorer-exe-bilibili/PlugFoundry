#pragma once

// ============================================================================
//  include/update_downloader.h —— 下载 + SHA-256 校验 + 严格解包到 stage
//
//  目录布局（<data>/updates/<version>/）：
//    · <zip 文件名>.part   下载中的文件（断点续传源；网络失败时保留）
//    · <zip 文件名>        校验通过的压缩包
//    · stage.tmp\          解包临时目录（成功后改名为 stage）
//    · stage\              最终暂存目录（helper 只读取这里）
//
//  只有大小与 SHA-256 都与已解析清单一致、ZIP 严格解包通过、顶层结构校验
//  通过后，本类才替换旧 stage 并返回 true；任何失败都报告 failedStage
//  （"download" 或 "extract"），供 update.failed 负载与错误状态使用。
// ============================================================================

#include <atomic>
#include <filesystem>
#include <functional>
#include <string>

#include "update_release.h"

namespace auto_update {

/** @brief 更新包下载、校验与暂存器（无状态，在工作线程调用）。 */
class UpdateDownloader {
public:
    UpdateDownloader() = default;

    /**
     * @brief 下载并暂存一个更新版本。
     * @param[in]  dataDir    更新数据目录（<data>，不是 updates 子目录）。
     * @param[in]  release    已解析的版本/资产（URL/大小/SHA-256 均已合法）。
     * @param[in]  cancel     可选取消标记；取消时保留 `.part` 供下次续传。
     * @param[in]  onProgress 进度回调（0..100）；可为空。
     * @param[out] failedStage 失败阶段："download" 或 "extract"；成功时为空。
     * @param[out] error      失败原因（中文）。
     * @return true = 下载校验通过且 stage 目录已就绪。
     */
    bool downloadAndStage(const std::filesystem::path& dataDir, const UpdateRelease& release,
                          const std::atomic<bool>* cancel,
                          const std::function<void(int)>& onProgress, std::string& failedStage,
                          std::string& error) const;
};

}  // namespace auto_update
