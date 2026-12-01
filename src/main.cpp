#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <string>
#include <system_error>

#ifdef _WIN32
#include <windows.h>
#endif

#include <spdlog/spdlog.h>

#include "host/base.h"
#include "host/cliCommand.h"
#include "host/config.h"
#include "host/hostLogging.h"
#include "host/hostRuntime.h"
#include "host/hostServices.h"
#include "host/pluginTest/pluginTest.h"

namespace {

#ifdef _WIN32
/**
 * @brief 显式声明进程 DPI 感知，返回实际生效模式的描述（供日志记录）。
 *
 * 为什么必须显式声明：屏幕采集插件用 GDI 的 GetSystemMetrics/BitBlt 取虚拟桌面，
 * DPI-unaware 进程拿到的是被 DWM 虚拟化的逻辑坐标（150% 缩放下 3584x1600 会变成
 * 2389x1066），截出来的图尺寸和像素都不对。settings_ui 插件初始化 GLFW 时 GLFW 会
 * 顺手把进程设成 DPI 感知，所以"有设置页就碰巧对、没有设置页就错"——`--publish`
 * 等一次性命令、托盘被禁用、或者以后换掉 UI 插件时都会踩到。宿主必须在任何
 * 窗口/采集之前声明。
 *
 * 三档回退，全部动态解析：静态导入 SetProcessDpiAwarenessContext 会让老 Windows 在
 * 加载期就找不到符号（整个 exe 起不来），所以宁可 GetProcAddress：
 *   1. user32!SetProcessDpiAwarenessContext(PER_MONITOR_AWARE_V2)（Win10 1703+）；
 *   2. shcore!SetProcessDpiAwareness(PROCESS_PER_MONITOR_DPI_AWARE)（Win8.1+）；
 *   3. user32!SetProcessDPIAware()（Vista+，system aware）。
 *
 * @return 生效模式的简短描述；全部失败时返回失败说明（调用方只 warn，不阻止启动）。
 * @note 必须在任何窗口创建、任何采集之前调用；此时日志系统还没初始化，所以这里
 *       不写日志，由 main 拿到返回值后再记录。
 */
std::string enableProcessDpiAwareness() {
    if (const HMODULE user32 = GetModuleHandleW(L"user32.dll"); user32 != nullptr) {
        using SetContextFn = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
        const auto setContext =
            reinterpret_cast<SetContextFn>(GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
        if (setContext != nullptr &&
            setContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) != FALSE) {
            return "per-monitor v2（SetProcessDpiAwarenessContext）";
        }
    }
    // shcore 不是所有老系统都有；动态加载到了才用，用完立刻放掉。
    if (const HMODULE shcore = LoadLibraryW(L"shcore.dll"); shcore != nullptr) {
        using SetAwarenessFn = HRESULT(WINAPI*)(int);
        const auto setAwareness =
            reinterpret_cast<SetAwarenessFn>(GetProcAddress(shcore, "SetProcessDpiAwareness"));
        // PROCESS_PER_MONITOR_DPI_AWARE = 2；用数值而不是枚举，避免老 SDK 缺头文件。
        const bool ok = setAwareness != nullptr && setAwareness(2) == S_OK;
        FreeLibrary(shcore);
        if (ok) {
            return "per-monitor（shcore!SetProcessDpiAwareness 回退）";
        }
    }
    if (SetProcessDPIAware() != FALSE) {
        return "system aware（SetProcessDPIAware 回退，多显示器 DPI 不同时仍可能不准）";
    }
    return "FAILED（多显示器/高 DPI 截图可能按逻辑坐标出图，尺寸与像素都会错）";
}
#endif

}  // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
#if defined(SHOT_GUI_SUBSYSTEM)
    // Release 构建是 Windows 子系统：双击常驻不会弹控制台窗口。
    // 从终端带参数调用（--publish / --test-plugin / --help）时附着父控制台，
    // 让命令行输出与日志照常可见；双击无参数则不附着，保持完全无窗口。
    //
    // 只在"没有现成 stdout 句柄"时附着：被 cmd 重定向（`> out.txt`）、被
    // Start-Process -RedirectStandardOutput 或管道捕获时，句柄已经有效，
    // 这时再 freopen 到 CONOUT$ 会把重定向目标顶掉，脚本拿不到输出。
    const HANDLE stdoutHandle = GetStdHandle(STD_OUTPUT_HANDLE);
    const bool hasStdout = (stdoutHandle != nullptr && stdoutHandle != INVALID_HANDLE_VALUE);
    if (argc > 1 && !hasStdout && AttachConsole(ATTACH_PARENT_PROCESS) != FALSE) {
        FILE* reopened = nullptr;
        freopen_s(&reopened, "CONOUT$", "w", stdout);
        freopen_s(&reopened, "CONOUT$", "w", stderr);
        freopen_s(&reopened, "CONIN$", "r", stdin);
    }
#endif
#endif
    // DPI 感知必须最先声明：任何窗口创建/屏幕采集之前，且日志系统初始化之前
    // （初始化本身不建窗口，但保持"最早"最稳妥；结果等日志就绪后再记）。
    std::string dpiAwareness;
#ifdef _WIN32
    dpiAwareness = enableProcessDpiAwareness();
    // Windows 控制台默认不是 UTF-8，中文路径会乱码（窗口子系统下聊胜于无：
    // 没有附着控制台时这两个调用只是失败，不影响后续逻辑）。
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleCP(CP_UTF8);
#endif

#ifdef _WIN32
    // 插件目录里可能有损坏/不是 PE 的第三方 DLL（宿主运行期还会重扫目录）。Windows
    // loader 对无效镜像默认弹 "Bad Image" 硬错误对话框并阻塞加载线程——常驻宿主把
    // 控制权交给系统弹窗，在无交互桌面的自动化环境里就是永久挂起。SEM_FAILCRITICALERRORS
    // 让 LoadLibrary 直接返回 NULL，交给重扫路径记 WARN 并跳过这个 DLL。
    SetErrorMode(SetErrorMode(0) | SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX);
#endif

    // 命令行解析：宿主只认通用原语（--publish / --quit / --settings / 插件别名），
    // 不硬编码任何业务主题；纯文本解析，不碰宿主。
    // 自检模式必须在 core::getAppPath()/getDataPath() 之前分流：runPluginTest 内部
    // 先把 PLUGFOUNDRY_DATA_DIR 指向临时目录再解析 dataPath，隔离才生效。
    const Host::CliOptions cli = Host::CliCommand::parse(argc, argv);
    if (cli.mode == Host::CliMode::Help) {
        Host::CliCommand::printUsage(std::cout);
        return 0;
    }
    if (cli.mode == Host::CliMode::Error) {
        std::cerr << cli.error << "\n";
        Host::CliCommand::printUsage(std::cerr);
        return 2;
    }
    if (cli.mode == Host::CliMode::TestPlugin) {
        return Host::runPluginTest(argc, argv);
    }

    // 路径要在一切之前定下来：日志、配置、插件目录都依赖它们。
    core::getAppPath();
    core::getDataPath();
    std::error_code ec;
    std::filesystem::create_directories(core::dataPath, ec);

    Host::Logging::init();
    // --publish 与插件别名是"机器可读"模式：stdout 只留事件 payload。spdlog 的控制台
    // sink 也写 stdout，所以日志系统一初始化就关掉它（否则插件加载日志会污染 JSON）；
    // 日志照常进 host.log，命令行错误另打 stderr。--settings/常驻/--test-plugin 不受
    // 影响（自检的 --json 有自己的控制台处理）。
    const bool machineReadable =
        cli.mode == Host::CliMode::Publish || cli.mode == Host::CliMode::Alias;
    if (machineReadable) {
        Host::Logging::setConsoleEnabled(false);
    }
    spdlog::info("Starting host application...");
    if (!dpiAwareness.empty()) {
        // 是否真的声明成功要能从日志里查：截图尺寸不对时第一眼就看这一行。
        spdlog::info("DPI awareness: {}", dpiAwareness);
    }
    if (ec) {
        spdlog::warn("Cannot create data directory {}: {}", core::dataPath, ec.message());
    }
    // 数据目录迁移/回退的提示：getDataPath() 早于日志初始化，只能等 logger 就绪后输出。
    if (!core::dataPathNotice.empty()) {
        if (core::dataPathNoticeIsWarning) {
            spdlog::warn("{}", core::dataPathNotice);
        } else {
            spdlog::info("{}", core::dataPathNotice);
        }
    }

    // 配置文件在插件加载之前读：插件加载阶段要读 plugins.disabled，配置目录
    // 在 init 里还会把已存值灌回插件。
    core::Config& config = core::Config::getInstance();
    config.init(core::dataPath + "/config.json");
    // 机器可读模式：stdout 只留事件 payload。只调 Logging::setConsoleEnabled(false) 不够：
    // HostRuntime::init 会把 core/debug.console 回灌给宿主（缺省 1）并重新打开控制台 sink。
    // 这里先把内存值压成 0，让回灌本身保持关闭；init 结束后再还原用户原值（不改变落盘配置）。
    bool consoleConfigPresent = false;
    std::string consoleConfigValue;
    if (machineReadable) {
        consoleConfigPresent = config.contains("core/debug.console");
        if (consoleConfigPresent) {
            consoleConfigValue = config.get("core/debug.console").getOriginalValue();
        }
        config.set("core/debug.console", core::ConfigItem("0"));
    }

    int exitCode = 0;
    {
        Host::HostRuntime runtime;
        const bool runtimeReady = runtime.init("./plugins");
        if (machineReadable) {
            // 还原用户原来的 core/debug.console（只改内存，落盘时仍是用户设置）。init 已
            // 按 0 把控制台 sink 关掉，这里改配置值不会重新打开它。
            config.set("core/debug.console",
                       core::ConfigItem(consoleConfigPresent ? consoleConfigValue
                                                            : std::string("1")));
        }
        if (!runtimeReady) {
            spdlog::critical("Failed to initialize host runtime from ./plugins");
            // 机器可读模式下控制台日志是关的：初始化失败必须额外打 stderr，否则用户
            // 只看到一个退出码。
            std::cerr << "宿主初始化失败：无法从 ./plugins 加载插件（详见 host.log）\n";
            exitCode = 1;
        } else if (cli.mode == Host::CliMode::Quit) {
            // --quit：publish app.quit + dispatch 一轮。HostRuntime 的订阅者据此置退出
            // 标志，插件的退出回调也在这轮分发里跑完；不需要进常驻主循环。
            Host::CliJob quitJob;
            quitJob.event = "app.quit";
            exitCode = Host::CliCommand::runJob(runtime, quitJob);
        } else if (cli.mode == Host::CliMode::Publish) {
            // 通用发布/等待：订阅 expect/fail → publish → 主循环，命中即打印负载退出。
            exitCode = Host::CliCommand::runJob(runtime, cli.job);
        } else if (cli.mode == Host::CliMode::Alias) {
            // 插件在 create() 里 publish 的 lists.add 还排在事件总线上：先派发一轮
            // （再 tick 让宿主 flush 列表变化），cli_command_list 快照才存在。
            Host::HostServices::dispatchEvents();
            runtime.tick();

            Host::CliJob job;
            std::string aliasError;
            const Host::CliAliasLookup lookup =
                Host::CliCommand::resolveAlias(cli.aliasName, job, aliasError);
            if (lookup == Host::CliAliasLookup::Found) {
                if (cli.timeoutOverrideMs > 0) {
                    job.timeoutMs = cli.timeoutOverrideMs;
                }
                exitCode = Host::CliCommand::runJob(runtime, job);
            } else if (lookup == Host::CliAliasLookup::Error) {
                spdlog::error("解析命令别名 --{} 失败: {}", cli.aliasName, aliasError);
                std::cerr << aliasError << "\n";
                Host::CliCommand::printUsage(std::cerr);
                exitCode = 2;
            } else {
                spdlog::warn("未知命令别名 --{}（cli_command_list 里没有该 id）", cli.aliasName);
                std::cerr << "未知参数/别名: --" << cli.aliasName
                          << "（宿主没有这个选项，cli_command_list 里也没有该命令）\n";
                Host::CliCommand::printUsage(std::cerr);
                exitCode = 2;
            }
        } else {
            // 常驻模式（不带参数 / --settings）：托盘是默认入口，但它允许被用户
            // 禁用/加载失败。那种情况下自动打开设置页，否则下次启动既没有托盘、
            // 也找不到设置页。
            bool trayFound = false;
            bool trayLoaded = false;
            uint32_t trayState = 0;
            for (const Plugin::InstalledPlugin& plugin : runtime.manager().getInstalledPlugins()) {
                if (plugin.id == "tray.main") {
                    trayFound = true;
                    trayLoaded = plugin.loaded;
                    trayState = plugin.state;
                    break;
                }
            }
            if (!trayLoaded) {
                spdlog::info("tray.main 未加载（{}），自动发布 settings.open 作为入口兜底",
                             trayFound ? ("state=" + std::to_string(trayState)) : "未安装");
            }
            // --settings 与"托盘兜底"都只需要一次 settings.open；托盘正常时 --settings
            // 仍然照旧生效。
            if (cli.mode == Host::CliMode::Settings || !trayLoaded) {
                if (Host::HostServices::eventBusPublish(nullptr, "settings.open", nullptr, 0) == 0) {
                    if (cli.mode == Host::CliMode::Settings && trayLoaded) {
                        spdlog::info("Published settings.open (--settings)");
                    } else {
                        spdlog::info("Published settings.open (tray fallback)");
                    }
                } else {
                    spdlog::warn("Failed to publish settings.open");
                }
            }

            // 常驻主循环：事件分发 → 异步插件启停/配置落盘 → 阻塞等待下一条事件。
            // 退出由 app.quit 事件驱动：HostRuntime 订阅它并置 quitRequested()。
            while (!runtime.quitRequested()) {
                // 每轮先把事件总线里排队的消息分发给订阅者；回调跑在 main 线程上。
                Host::HostServices::dispatchEvents();
                // 然后执行异步的插件启停、把脏配置落盘：两者都只允许在 main 线程做。
                runtime.tick();
                while (!Host::g_eventQueue.empty()) {
                    Host::g_eventQueue.pop();
                }
                // app.quit 在上一轮 dispatch 里可能已经置了退出标志：先检查再阻塞，
                // 否则要白等一次兜底超时才退出。
                if (runtime.quitRequested()) {
                    break;
                }
                // 没有工作就阻塞等待：publish / post_to_host / requestMainThreadWork
                // 都会唤醒；1s 只是防漏唤醒的兜底，正常路径不再空转轮询。
                Host::HostServices::waitForActivity(1000);
            }
            spdlog::info("Quit requested, shutting down");
        }
    }  // 先卸载插件（deinit 里还会经宿主服务写日志），再关日志系统

    spdlog::shutdown();
    return exitCode;
}
