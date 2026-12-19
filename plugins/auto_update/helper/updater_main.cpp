// PlugFoundryUpdater.exe 入口：只读取计划文件并执行文件事务；不联网、不弹 UI。
//
// 用法：PlugFoundryUpdater.exe <plan.json>
// 退出码：0 = 文件安装成功；1 = 安装/校验失败（已写 result.json/日志）；2 = 用法/计划文件错误。

#include <cstdio>
#include <string>

#include <windows.h>

#include "update_paths.h"
#include "updater_app.h"
#include "updater_plan.h"

int wmain(int argc, wchar_t** argv) {
    if (argc < 2) {
        std::fwprintf(stderr, L"用法: PlugFoundryUpdater.exe <plan.json>\n");
        return 2;
    }
    const std::filesystem::path planPath(argv[1]);
    auto_update::UpdaterPlan plan;
    std::string error;
    if (!auto_update::UpdaterPlanReader::loadFile(planPath, plan, error)) {
        std::fwprintf(stderr, L"读取更新计划失败: %hs\n", error.c_str());
        return 2;
    }
    auto_update::UpdaterApp app(std::move(plan));
    return app.run();
}
