#include "host/cliCommand.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <ostream>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include "host/hostListCatalog.h"
#include "host/hostRuntime.h"
#include "host/hostServices.h"

// ============================================================================
//  cliCommand.cpp —— 通用 CLI 的解析与执行
//
//  这个文件只做两件事：
//    1. 把 argv 解析成 CliOptions（纯文本，不初始化宿主）；
//    2. 在已经 init 的 HostRuntime 上执行一次 CliJob（订阅 → publish → 主循环等待）。
//
//  宿主零业务知识：--publish 只认"主题 + 负载 + 期望/失败主题 + 超时"，插件别名
//  只按 cli_command_list 的快照执行。新增流水线不需要改这里。
// ============================================================================

namespace {

using nlohmann::json;
// 本文件的辅助函数在全局匿名命名空间，用 using 让签名保持可读（与 pluginTest.cpp 同风格）。
using Host::CliJob;
using Host::CliMode;
using Host::CliOptions;

constexpr int kDefaultTimeoutMs = 60000;             /**< 别名条目的缺省等待超时（毫秒） */
constexpr int kMaxTimeoutMs = 24 * 60 * 60 * 1000;   /**< 超时上限 24h，防止手滑写天文数字 */
constexpr char kAliasListId[] = "cli_command_list";  /**< 插件贡献的命令别名列表 id */

/** @brief text 是否以 prefix 开头。 */
bool startsWith(const std::string& text, const char* prefix) {
    const std::size_t length = std::strlen(prefix);
    return text.size() >= length && text.compare(0, length, prefix) == 0;
}

/** @brief 取 "--opt=value" 里 '=' 之后的文本（调用方保证前缀匹配）。 */
std::string afterPrefix(const std::string& text, const char* prefix) {
    return text.substr(std::strlen(prefix));
}

/** @brief 去掉首尾空白；CLI 参数常被 shell 带进多余空白。 */
std::string trimCopy(const std::string& text) {
    std::size_t begin = 0;
    while (begin < text.size() && std::isspace(static_cast<unsigned char>(text[begin])) != 0) {
        ++begin;
    }
    std::size_t end = text.size();
    while (end > begin && std::isspace(static_cast<unsigned char>(text[end - 1])) != 0) {
        --end;
    }
    return text.substr(begin, end - begin);
}

/**
 * @brief 解析严格正整数（十进制、无符号、无多余字符）。
 * @param[in]  text  待解析文本。
 * @param[out] value 解析结果。
 * @return true = 合法正整数。
 */
bool parsePositiveInt(const std::string& text, int& value) {
    if (text.empty()) {
        return false;
    }
    int parsed = 0;
    const char* begin = text.data();
    const char* end = text.data() + text.size();
    const std::from_chars_result result = std::from_chars(begin, end, parsed);
    if (result.ec != std::errc() || result.ptr != end || parsed <= 0) {
        return false;
    }
    value = parsed;
    return true;
}

/** @brief 已选子命令的显示名，用于"不能同时使用 A 与 B"的报错。 */
std::string describeMode(const CliOptions& options) {
    switch (options.mode) {
        case CliMode::Settings: return "--settings";
        case CliMode::Quit: return "--quit";
        case CliMode::Publish: return "--publish";
        case CliMode::Alias: return "--" + options.aliasName;
        case CliMode::Help: return "--help";
        case CliMode::TestPlugin: return "--test-plugin";
        case CliMode::Error: return "参数错误";
        case CliMode::None: break;
    }
    return "常驻模式";
}

/**
 * @brief 选定一个子命令；与已选子命令冲突时把解析结果标成参数错误。
 * @return true = 已选定（或重复选同一个）；false = 冲突，调用方直接返回。
 */
bool selectMode(CliOptions& options, CliMode mode, const std::string& optionName) {
    if (options.mode != CliMode::None && options.mode != mode) {
        options.error = "不能同时使用 " + describeMode(options) + " 与 " + optionName;
        options.mode = CliMode::Error;
        return false;
    }
    options.mode = mode;
    return true;
}

/**
 * @brief 读 "--opt value" 形式的取值。
 *
 * 缺值、或下一个参数看起来是另一个选项（以 "--" 开头）时返回 false——否则
 * `--publish --data x` 会把 "--data" 当成主题，报错信息也会变得莫名其妙。
 * @param[in]     argc       原始 argc。
 * @param[in]     argv       原始 argv。
 * @param[in,out] index      当前参数下标；成功时前进到取值。
 * @param[in]     optionName 选项名（用于报错）。
 * @param[out]    value      取值。
 * @param[out]    error      失败原因。
 * @return true = 取到值。
 */
bool readOptionValue(int argc, char** argv, int& index, const std::string& optionName,
                     std::string& value, std::string& error) {
    if (index + 1 >= argc || startsWith(argv[index + 1], "--")) {
        error = optionName + " 缺少取值";
        return false;
    }
    value = argv[++index];
    return true;
}

/**
 * @brief 把逗号分隔的主题列表解析进 topics（逐项去空白、拒绝空项）。
 * @param[in]     text       原始文本，如 "some.topic,other.topic"。
 * @param[in]     optionName 选项名（用于报错）。
 * @param[in,out] topics     追加目标。
 * @param[out]    error      失败原因。
 * @return true = 解析成功。
 */
bool parseTopicList(const std::string& text, const std::string& optionName,
                    std::vector<std::string>& topics, std::string& error) {
    std::size_t begin = 0;
    while (true) {
        const std::size_t comma = text.find(',', begin);
        const std::string item =
            trimCopy(text.substr(begin, comma == std::string::npos ? std::string::npos : comma - begin));
        if (item.empty()) {
            error = optionName + " 的主题列表里有空项: " + text;
            return false;
        }
        topics.push_back(item);
        if (comma == std::string::npos) {
            return true;
        }
        begin = comma + 1;
    }
}

/**
 * @brief 解析 --timeout-ms 的取值（1..kMaxTimeoutMs 的整数）。
 * @param[in]  text       原始文本。
 * @param[in]  optionName 选项名（用于报错）。
 * @param[out] timeoutMs  解析结果。
 * @param[out] error      失败原因。
 * @return true = 合法。
 */
bool parseTimeoutMs(const std::string& text, const std::string& optionName, int& timeoutMs,
                    std::string& error) {
    int value = 0;
    if (!parsePositiveInt(text, value) || value > kMaxTimeoutMs) {
        error = optionName + " 需要 1.." + std::to_string(kMaxTimeoutMs) + " 的整数，收到: " + text;
        return false;
    }
    timeoutMs = value;
    return true;
}

/**
 * @brief 校验并规范化 --data 负载：空/全空白 = 无负载；否则必须是合法 JSON。
 *
 * 事件总线的负载是"不透明字节"，宿主本来不需要理解 JSON；但命令行上 `--data`
 * 是给人手输的，先校验一次能立刻发现漏引号之类的问题，而不是让订阅方解析失败。
 * @param[in,out] data  负载文本；空负载时清空。
 * @param[out]    error 失败原因。
 * @return true = 合法。
 */
bool normalizePayload(std::string& data, std::string& error) {
    const std::string trimmed = trimCopy(data);
    if (trimmed.empty()) {
        data.clear();
        return true;
    }
    const json parsed = json::parse(trimmed, nullptr, /*allow_exceptions=*/false);
    if (parsed.is_discarded()) {
        error = "--data 不是合法 JSON: " + trimmed;
        return false;
    }
    data = trimmed;
    return true;
}

/**
 * @brief 主题模式与具体主题是否匹配（与事件总线订阅语义一致：精确 / "prefix.*" / "*"）。
 *
 * 订阅侧已经按同样规则过滤过一次；这里再匹配是因为探针收到事件后要判断它属于
 * expect 还是 fail（两边都允许写通配）。
 * @param[in] pattern 主题模式。
 * @param[in] topic   具体主题。
 * @return true = 命中。
 */
bool topicMatchesPattern(const std::string& pattern, const std::string& topic) {
    if (pattern == "*") {
        return true;
    }
    if (pattern.size() >= 2 && pattern.compare(pattern.size() - 2, 2, ".*") == 0) {
        const std::string prefix = pattern.substr(0, pattern.size() - 1);  // 保留结尾的 '.'
        return topic.size() >= prefix.size() && topic.compare(0, prefix.size(), prefix) == 0;
    }
    return pattern == topic;
}

/** @brief 把字符串列表拼成 "a, b, c"（日志与报错共用）。 */
std::string joinText(const std::vector<std::string>& values) {
    std::string text;
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (i != 0) {
            text += ", ";
        }
        text += values[i];
    }
    return text;
}

/**
 * @brief 读别名条目的一个"字符串数组"字段（缺省合法，非数组/空项非法）。
 * @param[in]     item   条目 JSON 对象。
 * @param[in]     key    字段名（expect / fail）。
 * @param[in,out] topics 追加目标。
 * @param[out]    error  失败原因。
 * @return true = 字段缺省或全部合法。
 */
bool readTopicArray(const json& item, const char* key, std::vector<std::string>& topics,
                    std::string& error) {
    const auto it = item.find(key);
    if (it == item.end()) {
        return true;
    }
    if (!it->is_array()) {
        error = std::string("字段 ") + key + " 必须是字符串数组";
        return false;
    }
    for (const json& value : *it) {
        if (!value.is_string() || value.get<std::string>().empty()) {
            error = std::string("字段 ") + key + " 里有非字符串或空主题";
            return false;
        }
        topics.push_back(value.get<std::string>());
    }
    return true;
}

/**
 * @brief 把 cli_command_list 的一个条目换算成 CliJob。
 *
 * 条目 schema 见 document/LISTS.md：{id, event, data?, expect[]?, fail[]?,
 * timeout_ms?}。data 是插件作者写死的负载文本，按原样发布（宿主不解释业务 JSON）。
 * @param[in]  item  已匹配 id 的条目 JSON 对象。
 * @param[out] job   换算结果。
 * @param[out] error 失败原因。
 * @return true = 条目合法。
 */
bool fillJobFromAliasItem(const json& item, CliJob& job, std::string& error) {
    const auto eventIt = item.find("event");
    if (eventIt == item.end() || !eventIt->is_string() || eventIt->get<std::string>().empty()) {
        error = "cli_command_list 条目缺少非空字符串字段 event";
        return false;
    }
    job.event = eventIt->get<std::string>();

    const auto dataIt = item.find("data");
    if (dataIt != item.end()) {
        if (!dataIt->is_string()) {
            error = "cli_command_list 条目的 data 必须是字符串";
            return false;
        }
        job.data = dataIt->get<std::string>();
    }

    if (!readTopicArray(item, "expect", job.expect, error) ||
        !readTopicArray(item, "fail", job.fail, error)) {
        return false;
    }

    const auto timeoutIt = item.find("timeout_ms");
    if (timeoutIt != item.end()) {
        if (!timeoutIt->is_number_integer()) {
            error = "cli_command_list 条目的 timeout_ms 必须是正整数";
            return false;
        }
        const std::int64_t value = timeoutIt->get<std::int64_t>();
        if (value <= 0 || value > kMaxTimeoutMs) {
            error = "cli_command_list 条目的 timeout_ms 超出范围 1.." +
                    std::to_string(kMaxTimeoutMs);
            return false;
        }
        job.timeoutMs = static_cast<int>(value);
    } else {
        job.timeoutMs = kDefaultTimeoutMs;
    }
    return true;
}

/**
 * @brief CLI 作业的等待探针：订阅回调只写这里，runJob 主循环只读。
 *
 * 只服务 CliCommand::runJob 的一次调用、生命周期就是该函数的栈帧，所以不放进
 * cliCommand.h：头文件只暴露类的稳定契约（STYLE.md §6.7），实现细节留在本 TU。
 */
struct CliProbe {
    std::vector<std::string> expect; /**< 成功主题模式 */
    std::vector<std::string> fail;   /**< 失败主题模式 */
    bool matched = false;            /**< 是否已命中（成功或失败） */
    bool failed = false;             /**< 命中的是 fail 主题 */
    std::string topic;               /**< 命中的主题 */
    std::string payload;             /**< 命中事件的负载原文 */
};

}  // namespace

namespace Host {

CliOptions CliCommand::parse(int argc, char** argv) {
    CliOptions options;
    bool dataGiven = false;
    bool expectGiven = false;
    bool failGiven = false;
    bool timeoutGiven = false;
    // 参数错误统一走这里：设置 mode/error 后调用方直接 return。
    const auto fail = [&options](const std::string& message) {
        options.mode = CliMode::Error;
        options.error = message;
        return options;
    };

    for (int index = 1; index < argc; ++index) {
        const std::string arg = argv[index];

        // --help 优先：与其它选项同时出现时直接打印用法退出 0（沿用旧行为）。
        if (arg == "--help" || arg == "-h") {
            options.mode = CliMode::Help;
            return options;
        }
        if (arg == "--settings") {
            if (!selectMode(options, CliMode::Settings, arg)) {
                return options;
            }
            continue;
        }
        if (arg == "--quit") {
            if (!selectMode(options, CliMode::Quit, arg)) {
                return options;
            }
            continue;
        }
        if (arg == "--test-plugin" || startsWith(arg, "--test-plugin=")) {
            // 自检模式：其余参数由 runPluginTest 完整解析（--json/--json-out/--timeout-ms…），
            // 这里不能继续按普通模式扫描，否则会把自检参数当成未知参数或插件别名。
            options.mode = CliMode::TestPlugin;
            return options;
        }
        if (arg == "--publish" || startsWith(arg, "--publish=")) {
            std::string topic;
            if (arg == "--publish") {
                if (!readOptionValue(argc, argv, index, "--publish", topic, options.error)) {
                    options.mode = CliMode::Error;
                    return options;
                }
            } else {
                topic = afterPrefix(arg, "--publish=");
            }
            if (topic.empty()) {
                return fail("--publish 的事件主题为空");
            }
            if (!selectMode(options, CliMode::Publish, "--publish")) {
                return options;
            }
            options.job.event = std::move(topic);
            continue;
        }
        if (arg == "--data" || startsWith(arg, "--data=")) {
            std::string data;
            if (arg == "--data") {
                if (!readOptionValue(argc, argv, index, "--data", data, options.error)) {
                    options.mode = CliMode::Error;
                    return options;
                }
            } else {
                data = afterPrefix(arg, "--data=");
            }
            options.job.data = std::move(data);
            dataGiven = true;
            continue;
        }
        if (arg == "--expect" || startsWith(arg, "--expect=")) {
            std::string text;
            if (arg == "--expect") {
                if (!readOptionValue(argc, argv, index, "--expect", text, options.error)) {
                    options.mode = CliMode::Error;
                    return options;
                }
            } else {
                text = afterPrefix(arg, "--expect=");
            }
            if (!parseTopicList(text, "--expect", options.job.expect, options.error)) {
                options.mode = CliMode::Error;
                return options;
            }
            expectGiven = true;
            continue;
        }
        if (arg == "--fail" || startsWith(arg, "--fail=")) {
            std::string text;
            if (arg == "--fail") {
                if (!readOptionValue(argc, argv, index, "--fail", text, options.error)) {
                    options.mode = CliMode::Error;
                    return options;
                }
            } else {
                text = afterPrefix(arg, "--fail=");
            }
            if (!parseTopicList(text, "--fail", options.job.fail, options.error)) {
                options.mode = CliMode::Error;
                return options;
            }
            failGiven = true;
            continue;
        }
        if (arg == "--timeout-ms" || startsWith(arg, "--timeout-ms=")) {
            std::string text;
            if (arg == "--timeout-ms") {
                if (!readOptionValue(argc, argv, index, "--timeout-ms", text, options.error)) {
                    options.mode = CliMode::Error;
                    return options;
                }
            } else {
                text = afterPrefix(arg, "--timeout-ms=");
            }
            if (!parseTimeoutMs(text, "--timeout-ms", options.timeoutOverrideMs, options.error)) {
                options.mode = CliMode::Error;
                return options;
            }
            timeoutGiven = true;
            continue;
        }
        // 未知 --<name>：当作插件贡献的命令别名；是否真的存在要等宿主 init 后查
        // cli_command_list（宿主不在这里硬编码任何别名）。
        if (startsWith(arg, "--")) {
            const std::string name = arg.substr(2);
            if (name.empty()) {
                return fail("未知参数: " + arg);
            }
            if (options.mode == CliMode::Alias && options.aliasName != name) {
                return fail("不能同时执行多个命令别名: --" + options.aliasName + " 与 " + arg);
            }
            if (!selectMode(options, CliMode::Alias, arg)) {
                return options;
            }
            options.aliasName = name;
            continue;
        }
        return fail(startsWith(arg, "-") ? "未知参数: " + arg : "多余的参数: " + arg);
    }

    // ---- 组合校验：只有 --publish 能带负载/期望/失败主题；--timeout-ms 也服务别名 ----
    if (dataGiven && options.mode != CliMode::Publish) {
        return fail("--data 只能与 --publish 一起使用");
    }
    if (expectGiven && options.mode != CliMode::Publish) {
        return fail("--expect 只能与 --publish 一起使用");
    }
    if (failGiven && options.mode != CliMode::Publish) {
        return fail("--fail 只能与 --publish 一起使用");
    }
    if (timeoutGiven && options.mode != CliMode::Publish && options.mode != CliMode::Alias) {
        return fail("--timeout-ms 只能与 --publish 或命令别名一起使用");
    }
    if (options.mode == CliMode::Publish) {
        if (!normalizePayload(options.job.data, options.error)) {
            options.mode = CliMode::Error;
            return options;
        }
        if (timeoutGiven) {
            options.job.timeoutMs = options.timeoutOverrideMs;
        }
    }
    return options;
}

void CliCommand::printUsage(std::ostream& out) {
    out << "用法: PlugFoundry [选项]\n"
           "选项:\n"
           "  --settings              打开设置页并继续运行（调试入口）\n"
           "  --quit                  发布 app.quit 事件后正常退出\n"
           "  --publish <topic> [--data <json>] [--expect <topic[,topic]>]\n"
           "            [--fail <topic[,topic]>] [--timeout-ms <毫秒>]\n"
           "                          向事件总线发布一条事件并等待结果：命中 --expect 的\n"
           "                          主题时把该事件负载原样打印到 stdout 并退出 0；命中\n"
           "                          --fail 或超时退出 1；不带 --expect 时发布后直接退出 0。\n"
           "                          默认超时 60000 毫秒。\n"
           "  --<别名>                执行插件通过 cli_command_list 贡献的命令（如 capture\n"
           "                          由截图流水线插件提供）；没有插件提供该别名时退出 2。\n"
           "  --test-plugin <dll>     插件自检：用真实宿主加载路径离线检查指定插件并退出\n"
           "                          （详见 document/PLUGIN_TEST.md；--json 输出机器可读结果）\n"
           "  --help, -h              显示本用法并退出\n"
           "  不带参数                常驻运行（等事件；由托盘/设置页或 app.quit 驱动）\n";
}

CliAliasLookup CliCommand::resolveAlias(const std::string& name, CliJob& job, std::string& error) {
    error.clear();
    const ShotHostPluginListsV1* lists = HostListCatalog::service();
    if (lists == nullptr) {
        error = "宿主列表服务不可用（HostRuntime 还没初始化）";
        return CliAliasLookup::Error;
    }
    // 两段式读取：第一段 buf=NULL/size=0 只查所需字节数（不含结尾 NUL），第二段按
    // 长度 +1 分配缓冲再读一次；负数表示列表没注册（没有插件贡献）或缓冲不足。
    const std::int32_t required = lists->list_json(nullptr, kAliasListId, nullptr, 0);
    if (required < 0) {
        return CliAliasLookup::NotFound;
    }
    std::string snapshot(static_cast<std::size_t>(required) + 1, '\0');
    const std::int32_t written = lists->list_json(nullptr, kAliasListId, snapshot.data(),
                                                  static_cast<std::uint32_t>(snapshot.size()));
    if (written < 0) {
        error = "读取 cli_command_list 快照失败（缓冲不足或列表服务异常）";
        return CliAliasLookup::Error;
    }
    snapshot.resize(static_cast<std::size_t>(written));

    const json items = json::parse(snapshot, nullptr, /*allow_exceptions=*/false);
    if (items.is_discarded() || !items.is_array()) {
        error = "cli_command_list 快照不是合法 JSON 数组";
        return CliAliasLookup::Error;
    }
    for (const json& item : items) {
        if (!item.is_object()) {
            continue;
        }
        const auto idIt = item.find("id");
        if (idIt == item.end() || !idIt->is_string() || idIt->get<std::string>() != name) {
            continue;
        }
        CliJob resolved;
        if (!fillJobFromAliasItem(item, resolved, error)) {
            error = "命令别名 --" + name + " 的声明非法: " + error;
            return CliAliasLookup::Error;
        }
        job = std::move(resolved);
        // owner 由列表目录注入（贡献者插件 id），只用于日志与排错。
        std::string owner;
        if (const auto ownerIt = item.find("owner");
            ownerIt != item.end() && ownerIt->is_string()) {
            owner = ownerIt->get<std::string>();
        }
        spdlog::info("CLI: 别名 --{} 由插件 {} 提供 -> {}（expect {} 个 / fail {} 个，timeout {}ms）",
                     name, owner.empty() ? "<unknown>" : owner, job.event, job.expect.size(),
                     job.fail.size(), job.timeoutMs);
        return CliAliasLookup::Found;
    }
    return CliAliasLookup::NotFound;
}

int CliCommand::runJob(HostRuntime& runtime, const CliJob& job) {
    CliProbe probe;
    probe.expect = job.expect;
    probe.fail = job.fail;

    // 同一个 user 可以注册多条订阅；eventBusUnsubscribe(user) 会一次摘掉全部。
    int subscribedExpect = 0;
    for (const std::string& topic : job.expect) {
        if (HostServices::eventBusSubscribe(nullptr, topic.c_str(), &CliCommand::onProbeEvent,
                                           &probe) == 0) {
            ++subscribedExpect;
        } else {
            spdlog::warn("CLI: 订阅 --expect 主题 {} 失败（主题非法或事件总线异常）", topic);
        }
    }
    for (const std::string& topic : job.fail) {
        if (HostServices::eventBusSubscribe(nullptr, topic.c_str(), &CliCommand::onProbeEvent,
                                           &probe) != 0) {
            spdlog::warn("CLI: 订阅 --fail 主题 {} 失败（主题非法或事件总线异常）", topic);
        }
    }
    const auto unsubscribe = [&probe]() {
        if (!probe.expect.empty() || !probe.fail.empty()) {
            HostServices::eventBusUnsubscribe(nullptr, &probe);
        }
    };

    if (!job.expect.empty() && subscribedExpect == 0) {
        unsubscribe();
        std::cerr << "订阅 expect 主题失败: " << joinText(job.expect) << "\n";
        return 1;
    }

    // 发布：负载按原样交给事件总线（空串 = 空负载，data 传 nullptr 并保持 len=0）。
    const auto payloadSize = static_cast<std::uint32_t>(job.data.size());
    const std::int32_t published = HostServices::eventBusPublish(
        nullptr, job.event.c_str(), job.data.empty() ? nullptr : job.data.data(), payloadSize);
    if (published != 0) {
        unsubscribe();
        spdlog::error("CLI: 发布 {} 失败（负载 {} 字节，总线队列满或参数非法）", job.event,
                      payloadSize);
        std::cerr << "发布事件失败: " << job.event << "\n";
        return 1;
    }

    // 不带 --expect：fire-and-forget，publish 后派发一轮让已排队的订阅者跑完就退出。
    if (job.expect.empty()) {
        HostServices::dispatchEvents();
        unsubscribe();
        spdlog::info("CLI: 已发布 {}（未指定 --expect，fire-and-forget）", job.event);
        return 0;
    }

    // 主循环：dispatch → tick → 阻塞等待，直到命中或超时。waitForActivity 只接受
    // int32 毫秒，超时上限 kMaxTimeoutMs 保证不会溢出。
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(job.timeoutMs);
    while (!probe.matched) {
        HostServices::dispatchEvents();
        runtime.tick();
        if (probe.matched) {
            break;
        }
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now());
        if (remaining.count() <= 0) {
            break;
        }
        HostServices::waitForActivity(static_cast<std::int32_t>(remaining.count()));
    }
    unsubscribe();

    if (!probe.matched) {
        spdlog::warn("CLI: 等待 {} 超时（{}ms），expect=[{}]", job.event, job.timeoutMs,
                     joinText(job.expect));
        std::cerr << "等待事件超时（" << job.timeoutMs << "ms）：" << job.event
                  << " 没有等到 expect 主题 [" << joinText(job.expect) << "]\n";
        return 1;
    }
    if (probe.failed) {
        spdlog::warn("CLI: 命中失败主题 {}，payload={}", probe.topic, probe.payload);
        std::cerr << "事件 " << probe.topic << " 命中 --fail 主题";
        if (!probe.payload.empty()) {
            std::cerr << ": " << probe.payload;
        }
        std::cerr << "\n";
        return 1;
    }

    // 成功：payload 原样打到 stdout（只有这一行，脚本可以直接 JSON parse）；日志走 spdlog。
    std::cout << probe.payload << '\n';
    std::cout.flush();
    spdlog::info("CLI: 命中 {}，payload {} 字节（已原样打印到 stdout）", probe.topic,
                 probe.payload.size());
    return 0;
}

void CliCommand::onProbeEvent(void* user, const char* topic, const void* data, uint32_t len) {
    auto* probe = static_cast<CliProbe*>(user);
    if (probe == nullptr || topic == nullptr || probe->matched) {
        return;
    }
    const std::string topicText(topic);
    bool expectHit = false;
    for (const std::string& pattern : probe->expect) {
        if (topicMatchesPattern(pattern, topicText)) {
            expectHit = true;
            break;
        }
    }
    bool failHit = false;
    if (!expectHit) {
        for (const std::string& pattern : probe->fail) {
            if (topicMatchesPattern(pattern, topicText)) {
                failHit = true;
                break;
            }
        }
    }
    if (!expectHit && !failHit) {
        return;
    }
    probe->matched = true;
    probe->failed = failHit;
    probe->topic = topicText;
    if (data != nullptr && len != 0) {
        probe->payload.assign(static_cast<const char*>(data), len);
    }
    // 回调就在 dispatchEvents 的调用线程（宿主 main）上执行；显式唤醒只是让
    // waitForActivity 立刻返回，不依赖"publish 已经唤醒过"这个实现细节。
    HostServices::requestMainThreadWork();
}

}  // namespace Host
