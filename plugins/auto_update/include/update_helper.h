#pragma once

// ============================================================================
//  include/update_helper.h —— 启动独立更新助手 PlugFoundryUpdater.exe
//
//  为什么要把助手先复制到临时目录再启动：安装会覆盖安装目录里的
//  PlugFoundryUpdater.exe 自身；如果直接从安装目录运行，新版本助手文件会被
//  正在运行的旧助手锁住，MoveFileEx 必然失败。复制到 %TEMP% 后安装目录里的
//  助手只是一个普通待覆盖文件。
//
//  插件只负责：校验 stage 结构 → 复制助手到临时目录 → 写 plan.json（UTF-8）→
//  CreateProcessW(CREATE_NO_WINDOW) → 返回。助手自己等待父进程退出（计划里的
//  parent_pid）后才开始文件事务；插件拿到成功返回后再发布 app.quit。
// ============================================================================

#include <filesystem>
#include <string>

namespace auto_update {

/** @brief 更新助手启动器（无状态静态方法）。 */
class HelperLauncher {
public:
    /**
     * @brief 把更新助手复制到临时目录并以计划文件启动它。
     * @param[in]  dataDir    更新数据目录（结果/日志/备份路径的根）。
     * @param[in]  installDir 安装目录（宿主 exe 所在目录，PlugFoundryUpdater.exe 必须在这里）。
     * @param[in]  version    待安装版本号（写入计划与备份目录名）。
     * @param[in]  stageDir   已校验的待安装 stage 目录。
     * @param[in]  relaunch   true = 安装成功后重启宿主；false = 不重启（下次启动生效）。
     * @param[out] error      失败原因（中文）。
     * @param[out] launchedPid 可选：成功时写回助手进程 PID。
     * @return true = 助手进程已创建（它会在父进程退出后继续运行）。
     */
    static bool launch(const std::filesystem::path& dataDir,
                       const std::filesystem::path& installDir, const std::string& version,
                       const std::filesystem::path& stageDir, bool relaunch, std::string& error,
                       int* launchedPid = nullptr);
};

}  // namespace auto_update
