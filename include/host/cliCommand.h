#pragma once

#include <cstdint>
#include <iosfwd>
#include <string>
#include <vector>

// ============================================================================
//  Host::CliCommand —— 宿主通用命令行（零业务知识）
//
//  0.2.0 起宿主不再内置截图流水线的命令行入口：`--publish <topic>` 是最小原语，
//  "截一张图"这类命令由插件通过 `cli_command_list` 贡献别名（id + event + data +
//  expect/fail + timeout_ms），宿主只读列表快照并执行，不解释任何事件语义。
//
//  生命周期：parse() 只做纯文本解析（不初始化宿主）；resolveAlias() 与 runJob()
//  必须在一个已经 init 成功的 HostRuntime 上、由宿主 main 线程调用。
// ============================================================================

namespace Host {

class HostRuntime;

/** @brief 命令行子命令。 */
enum class CliMode {
    None,       /**< 不带参数：常驻运行（托盘/设置页驱动） */
    Help,       /**< --help / -h：打印用法后退出 0 */
    Settings,   /**< --settings：打开设置页后常驻 */
    Quit,       /**< --quit：发布 app.quit 后退出 0 */
    Publish,    /**< --publish <topic> ...：发布一条事件并等待结果 */
    Alias,      /**< 未知 --<name>：按 cli_command_list 里的插件别名执行 */
    TestPlugin, /**< --test-plugin：宿主自检模式（交给 Host::runPluginTest 解析） */
    Error       /**< 参数错误：打印原因 + 用法后退出 2 */
};

/** @brief 一次 CLI 作业：发布什么、等什么、超时多久（--publish 与插件别名共用）。 */
struct CliJob {
    std::string event;               /**< 要发布的主题；不能为空 */
    std::string data;                /**< 负载原文；空 = 无负载（事件总线按空负载发布） */
    std::vector<std::string> expect; /**< 命中任一即成功，并把该事件负载原样打印到 stdout */
    std::vector<std::string> fail;   /**< 命中任一即失败（退出码 1） */
    int timeoutMs = 60000;           /**< 等待超时（毫秒）；默认 60000 */
};

/** @brief 命令行解析结果。 */
struct CliOptions {
    CliMode mode = CliMode::None;       /**< 子命令 */
    CliJob job;                         /**< mode == Publish 时有效 */
    std::string aliasName;              /**< mode == Alias 时的别名（不含 -- 前缀） */
    int timeoutOverrideMs = 0;          /**< --timeout-ms 的全局覆盖；0 = 未指定 */
    std::string error;                  /**< mode == Error 时的中文原因（可直接打印） */
};

/** @brief 插件别名的查找结果。 */
enum class CliAliasLookup {
    NotFound, /**< cli_command_list 里没有这个 id（或列表还没有插件注册） */
    Found,    /**< 找到并已填好 CliJob */
    Error     /**< 列表快照读不出来或条目字段非法；error 里是原因 */
};

/**
 * @brief 宿主通用命令行的解析与执行（无状态，全部静态函数）。
 *
 * 这一层刻意不包含任何业务主题：`--publish` 只按主题发布/等待，别名只按插件贡献的
 * 列表条目执行。宿主因此不需要随新增流水线（录屏/连拍/OCR）改命令行代码。
 */
class CliCommand {
public:
    /**
     * @brief 解析命令行（纯文本解析，不初始化宿主）。
     *
     * 支持的选项见 printUsage()；未知 `--<name>` 一律当作插件别名（是否真的存在
     * 要等宿主 init 后查 cli_command_list）。`--test-plugin` 命中后立即停止解析，
     * 其余参数原样交给 Host::runPluginTest（它自己会完整解析一遍）。
     *
     * @param[in] argc 原始 argc。
     * @param[in] argv 原始 argv。
     * @return 解析结果；mode == Error 时 error 是可直接打印的中文原因。
     */
    static CliOptions parse(int argc, char** argv);

    /** @brief 打印用法（help 与参数错误共用）。 */
    static void printUsage(std::ostream& out);

    /**
     * @brief 在已初始化的宿主上查插件别名并换算成一次 CliJob。
     *
     * 读 `cli_command_list` 快照（shot.host.plugin_lists 的 list_json 两段式），
     * 找 `item.id == name` 的条目，按 {event,data,expect[],fail[],timeout_ms} 填 job。
     * 宿主不硬编码任何主题：别名完全由插件声明。
     *
     * @param[in]  name  别名（不含 -- 前缀）。
     * @param[out] job   找到时填好的作业；timeout_ms 缺省 60000。
     * @param[out] error 失败原因（Error 时）。
     * @return NotFound / Found / Error。
     * @note 调用前必须至少 dispatch 过一轮事件：插件在 create() 里 publish 的
     *       lists.add 要先由宿主 main 线程处理，列表快照才存在。
     */
    static CliAliasLookup resolveAlias(const std::string& name, CliJob& job, std::string& error);

    /**
     * @brief 执行一次 CLI 作业：订阅 expect/fail → publish → 主循环等待。
     *
     * 循环每轮 dispatchEvents + runtime.tick + waitForActivity(剩余时间)；命中
     * expect 时把该事件负载原样打印到 stdout（一行）并返回 0；命中 fail 返回 1；
     * 超时返回 1。expect 为空时是 fire-and-forget：publish 后 dispatch 一轮返回 0。
     *
     * @param[in,out] runtime 已 init 成功的宿主运行期。
     * @param[in]     job     作业（event 不能为空）。
     * @return 0 = 成功；1 = 失败/超时/发布失败。
     * @note 只允许在宿主 main 线程调用（runtime.tick 与事件分发都只属于 main 线程）。
     */
    static int runJob(HostRuntime& runtime, const CliJob& job);

private:
    /**
     * @brief 事件总线回调：只记录命中的主题与负载，并唤醒 main 循环。
     *
     * 为什么只记录：回调在 dispatchEvents 里执行，业务判断（打印/退出码）全部留给
     * runJob 主循环，回调里不做 I/O、不 publish，避免重入事件总线。
     * @param[in] user  等待探针（runJob 栈上的对象）。
     * @param[in] topic 命中的主题。
     * @param[in] data  负载；可为 nullptr。
     * @param[in] len   负载字节数。
     */
    static void onProbeEvent(void* user, const char* topic, const void* data, uint32_t len);
};

}  // namespace Host
