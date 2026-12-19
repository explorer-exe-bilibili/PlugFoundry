#pragma once

// ============================================================================
//  helper/updater_app.h —— 独立更新助手的文件事务实现
//
//  只做文件事务：等待父进程退出 → 预检 stage/目标路径 → 备份将被覆盖的文件 →
//  增量覆盖安装目录（不整目录删除，保留用户额外文件）→ 任一步失败回滚已改文件
//  并删除新文件 → 可选重启宿主 → 写日志与 result.json。不联网、不弹 UI、不提权。
//
//  助手自身从 %TEMP% 运行，因此安装目录里的 PlugFoundryUpdater.exe 可被正常覆盖。
//  parent_pid=0 跳过等待（离线测试入口）。文件操作对共享冲突短暂重试；仍失败
//  则回滚并向调用方报告明确原因。
// ============================================================================

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

#include "updater_plan.h"

namespace auto_update {

/** @brief 更新助手主流程（一次运行只执行一次 run）。 */
class UpdaterApp {
public:
    /**
     * @brief 绑定一份已校验的计划。
     * @param[in] plan 计划。
     */
    explicit UpdaterApp(UpdaterPlan plan);

    /** @brief 析构：无额外资源（文件句柄均在局部 RAII 内）。 */
    ~UpdaterApp();

    /** @brief 禁止拷贝：持有计划并执行一次性事务。 */
    UpdaterApp(const UpdaterApp&) = delete;
    /** @brief 禁止赋值。 */
    UpdaterApp& operator=(const UpdaterApp&) = delete;

    /**
     * @brief 执行完整安装事务。
     * @return 退出码：0 = 文件安装成功（无论是否重启成功）；1 = 失败并已写结果/日志。
     */
    int run();

private:
    /** @brief stage 中待安装的一个普通文件。 */
    struct StageFile {
        std::wstring relative;         /**< 相对安装目录的宽字符路径（反斜杠分隔）。 */
        std::filesystem::path source;  /**< stage 中的源文件绝对路径。 */
    };
    /** @brief 已成功应用的文件，用于失败回滚。 */
    struct AppliedFile {
        std::wstring relative;         /**< 相对安装目录路径。 */
        bool existedBefore = false;    /**< 覆盖前是否存在（决定恢复还是删除）。 */
    };

    /** @brief 写一行 UTF-8 日志（追加到 plan.log_path；失败静默）。 */
    void writeLog(const std::string& message) const;

    /**
     * @brief 原子写 result.json。
     * @return true = 已写；false = 写失败（仅记日志）。
     */
    bool writeResult(bool ok, const std::string& stage, const std::string& reason, bool launched,
                     const std::string& warning, std::size_t appliedCount) const;

    /** @brief 等待父进程退出（parent_pid=0 跳过）。 */
    bool waitForParentExit(std::string& error);

    /** @brief 枚举 stage 普通文件并拒绝重解析点/符号链接/非常规文件。 */
    bool collectStageFiles(std::vector<StageFile>& files, std::string& error) const;

    /** @brief 应用前预检目标路径（目录/文件冲突、解析点等）。 */
    bool preflight(const std::vector<StageFile>& files, std::string& error) const;

    /** @brief 覆盖前把安装目录中已存在的目标文件备份到 backupDir。 */
    bool backupExisting(const std::vector<StageFile>& files, std::string& error) const;

    /** @brief 增量覆盖 stage 文件；失败时已成功的记录进 applied。 */
    bool applyFiles(const std::vector<StageFile>& files, std::vector<AppliedFile>& applied,
                    std::string& error);

    /** @brief 逆序恢复被覆盖文件、删除新增文件并尝试清理空目录。 */
    void rollback(const std::vector<AppliedFile>& applied);

    /** @brief 安装成功后启动 installDir\PlugFoundry.exe（失败只返回 warning）。 */
    bool launchHost(std::string& warning) const;

    UpdaterPlan m_plan;        /**< 计划。 */
};

}  // namespace auto_update
