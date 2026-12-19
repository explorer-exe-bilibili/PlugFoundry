#pragma once

// ============================================================================
//  helper/updater_plan.h —— 更新助手计划文件（JSON）读取
//
//  计划文件由插件（HelperLauncher）写到 %TEMP%\PlugFoundryUpdater-<pid>-...\
//  plan.json，助手启动后读取一次。字段：
//    schema=1, parent_pid, install_dir, stage_dir, backup_dir, log_path,
//    result_path, relaunch, wait_timeout_ms, version
//  路径在 JSON 里是 UTF-8；助手转换成宽字符路径以支持中文用户名。
// ============================================================================

#include <cstdint>
#include <filesystem>
#include <string>

namespace auto_update {

/** @brief 更新助手的一份安装计划（纯数据）。 */
struct UpdaterPlan {
    std::int64_t parentPid = 0;           /**< 需要等待退出的父进程 PID；0=跳过等待（测试）。 */
    std::filesystem::path installDir;     /**< 安装目录（宿主 exe 所在目录）。 */
    std::filesystem::path stageDir;       /**< 已校验的待安装 stage 目录。 */
    std::filesystem::path backupDir;      /**< 备份目录（不存在时助手创建）。 */
    std::filesystem::path logPath;        /**< 助手日志文件（追加写）。 */
    std::filesystem::path resultPath;     /**< 最近一次安装结果 JSON（原子替换）。 */
    bool relaunch = false;                /**< 安装成功后是否重启 PlugFoundry.exe。 */
    int waitTimeoutMs = 120000;           /**< 等待父进程退出超时毫秒数。 */
    std::string version;                  /**< 待安装版本号。 */
};

/** @brief 计划文件解析器。 */
class UpdaterPlanReader {
public:
    /**
     * @brief 读取并校验 JSON 计划文件。
     * @param[in]  planPath 计划文件路径。
     * @param[out] plan     解析后的计划。
     * @param[out] error    失败原因（中文）。
     * @return true = 计划合法。
     */
    static bool loadFile(const std::filesystem::path& planPath, UpdaterPlan& plan,
                         std::string& error);
};

}  // namespace auto_update
