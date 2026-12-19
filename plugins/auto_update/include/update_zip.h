#pragma once

// ============================================================================
//  include/update_zip.h —— 严格 ZIP 解包（更新包专用）
//
//  由 vcpkg miniz 读取 ZIP/DEFLATE/CRC；适配层只允许更新包需要的普通条目：
//  stored(0) / deflate(8)、未加密、非符号链接/重解析点/特殊文件。
//  所有路径必须是合法的相对路径（`\` 统一视作 `/`，兼容 Windows .NET 打包）：
//  拒绝绝对路径、盘符/ADS（冒号）、`..`/`.`、空组件、Windows 保留名与控制字符；
//  大小写不敏感地拒绝重复条目与文件/目录冲突。
//
//  兼容两种顶层布局：打包脚本生成的单顶层目录（`PlugFoundry-<ver>-win64/`）
//  会被剥掉；平铺布局保持原样。解包完成后强制验证顶层存在
//  `PlugFoundry.exe`、`PlugFoundryUpdater.exe` 与 `plugins/` 目录。
//
//  大小上限：单条 256 MiB、总计 512 MiB、条目数 20000（流式解压时同时按声明
//  大小截断，zip 炸弹在达到上限时立即失败并清理未完成的目标目录）。
// ============================================================================

#include <atomic>
#include <filesystem>
#include <string>

namespace auto_update {

/** @brief 更新包 ZIP 严格解包器（无状态静态入口）。 */
class ZipExtractor {
public:
    /**
     * @brief 把更新包 ZIP 解到指定目录并校验顶层结构。
     *
     * 目标目录会被重建；任何失败（含取消、超限、CRC 错误、结构不完整）都会
     * 清理该目录后再返回 false，调用方不会留下半解包状态。
     *
     * @param[in]  zipPath       ZIP 文件路径。
     * @param[in]  destination   解包目标目录（应位于 <data>/updates/<version>/ 下）。
     * @param[out] error         失败原因（UTF-8，中文）。
     * @param[in]  cancel        可选取消标记。
     * @return true = 成功且目标目录已通过结构校验。
     */
    static bool extract(const std::filesystem::path& zipPath,
                        const std::filesystem::path& destination, std::string& error,
                        const std::atomic<bool>* cancel = nullptr);
};

}  // namespace auto_update
