// 「零能力插件」示例实现：只贡献数据（托盘/热键/CLI 别名）+ 订阅事件打日志。
//
// 结构上刻意保持最小：
//   · 不实现任何具名能力（metadata.interfaces 为空，query_interface 永远返回 nullptr）；
//   · 没有 worker 线程、不做文件 IO，事件回调只解析 + 记日志（ping 额外回一条 pong）；
//   · 托盘/全局热键的注册与渲染都由别的插件负责，本插件只发 lists.add 数据。
//
// 三张列表的 schema 见 docs/LISTS.md §5.5/§5.6/§5.7；用 nlohmann::json 拼负载而不是
// 手写 raw 字符串，避免 CLI 别名的 data 转义写错。

#include "tray_hotkey_plugin.h"

#include <iterator>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

#include "plugin_entry.h"

namespace action_tray_hotkey {
namespace {

// 自己的事件主题：全部带插件 id 命名空间，避免与宿主 capture.* 或其它插件冲突。
const char kPingTopic[] = "example.action_tray_hotkey.ping";
const char kPongTopic[] = "example.action_tray_hotkey.pong";
const char kAboutTopic[] = "example.action_tray_hotkey.about";

// 宿主主题：截图成功后发 capture.done；本插件只读 path 打日志。
const char kCaptureDoneTopic[] = "capture.done";

// 列表事件主题：托盘/热键/CLI 三张列表都是插件用 lists.add 贡献的数据。
const char kListsAddTopic[] = "lists.add";

// CLI 别名 id（不带 --）：宿主遇到 --examples-ping 时会发布 ping 并等待 pong。
const char kCliAlias[] = "examples-ping";

// 文案 key：托盘/热键 label 由消费方用 display(owner, key) 解析成当前语言。
const char kLabelTrayPing[] = "tray.ping";
const char kLabelTrayAbout[] = "tray.about";
const char kLabelHotkeyPing[] = "hotkey.ping";

// 语言表：每语言一张单行 JSON（@meta 必填）；整行会超过 120 列，所以用相邻
// raw 字面量拼接——拼出来仍然是一行合法 JSON。各语言的 key 集必须一致。
const char* const kLangTables[] = {
    R"json({"@meta":"zh-CN",)json"
    R"json("plugin.name":"托盘/热键数据示例",)json"
    R"json("plugin.description":"示例：零能力插件贡献托盘命令、热键与 CLI 别名，事件回调只打日志",)json"
    R"json("tray.ping":"发一条 ping（示例）",)json"
    R"json("tray.about":"关于本示例（日志）",)json"
    R"json("hotkey.ping":"示例：发 ping"})json",
    R"json({"@meta":"en-US",)json"
    R"json("plugin.name":"Tray/hotkey data example",)json"
    R"json("plugin.description":"Example: a zero-capability plugin contributing a tray command, )json"
    R"json(a hotkey and a CLI alias",)json"
    R"json("tray.ping":"Send a ping (example)",)json"
    R"json("tray.about":"About this example (log)",)json"
    R"json("hotkey.ping":"Example: send ping"})json",
};

/**
 * @brief 从 JSON 负载里读一个字符串字段；缺失/类型不对时返回空串。
 * @param[in] event 已解析的 JSON。
 * @param[in] key   字段名。
 * @return 字段值或空串。
 */
std::string stringField(const nlohmann::json& event, const char* key) {
    const auto it = event.find(key);
    if (it == event.end() || !it->is_string()) {
        return {};
    }
    return it->get<std::string>();
}

}  // namespace

TrayHotkeyPlugin::~TrayHotkeyPlugin() {
    stop();
}

bool TrayHotkeyPlugin::start(const ShotHostServices* host) {
    m_host = host;

    // 语言表要在宿主生成 tray_command_list / hotkey_list 快照之前发布；
    // create() 拿不到服务表，这里是第一个能拿到 host 的生命周期路径。
    m_i18n = std::make_unique<shot::I18n>(host, kTrayHotkey.id);
    if (!m_i18n->loadTables(kLangTables, std::size(kLangTables))) {
        shot::Logger(host).warn("[action_tray_hotkey] 语言表解析失败，列表文案回退为 key");
    }

    shot::EventBus bus(host);
    if (!bus.subscribe(kPingTopic, &TrayHotkeyPlugin::onEvent, this) ||
        !bus.subscribe(kAboutTopic, &TrayHotkeyPlugin::onEvent, this) ||
        !bus.subscribe(kCaptureDoneTopic, &TrayHotkeyPlugin::onEvent, this)) {
        // 老宿主没有事件总线：列表贡献没有意义（事件发不到任何人的订阅），
        // 安静降级为"只加载不做事"，不崩溃、不阻塞。
        shot::Logger(host).warn("[action_tray_hotkey] 订阅事件失败（宿主无事件总线），数据贡献不可用");
        return false;
    }
    m_subscribed = true;

    publishContributions();
    shot::Logger(host).info(
        "[action_tray_hotkey] 已贡献托盘 2 条 / 热键 Ctrl+Alt+F9 / CLI 别名 --examples-ping");
    return true;
}

void TrayHotkeyPlugin::stop() {
    if (m_subscribed) {
        // 退订句柄就是 this：一次摘掉本插件注册的全部主题。
        shot::EventBus bus(m_host);
        bus.unsubscribe(this);
        m_subscribed = false;
    }
    // I18n 析构会退订 lists.changed；放在退订业务主题之后，避免回调一个正在销毁的状态。
    m_i18n.reset();
}

void TrayHotkeyPlugin::onEvent(void* user, const char* topic, const void* data,
                               std::uint32_t len) {
    auto* self = static_cast<TrayHotkeyPlugin*>(user);
    if (self == nullptr || topic == nullptr) {
        return;
    }
    // 回调里不抛异常是硬要求（异常绝不跨越 DLL 边界）：解析失败只 WARN。
    try {
        if (std::string_view(topic) == kPingTopic) {
            self->handlePing(data, len);
        } else if (std::string_view(topic) == kAboutTopic) {
            self->handleAbout();
        } else if (std::string_view(topic) == kCaptureDoneTopic) {
            self->handleCaptureDone(data, len);
        }
    } catch (...) {
        shot::Logger(self->m_host).warn("[action_tray_hotkey] 处理事件时异常，已忽略本次事件");
    }
}

void TrayHotkeyPlugin::handlePing(const void* data, std::uint32_t len) {
    std::string via = "unknown";
    if (data != nullptr && len > 0) {
        const std::string payload(static_cast<const char*>(data), len);
        const nlohmann::json event = nlohmann::json::parse(payload, nullptr, false);
        if (!event.is_discarded() && event.is_object()) {
            const std::string from = stringField(event, "via");
            if (!from.empty()) {
                via = from;
            }
        }
    }
    shot::Logger(m_host).info("[action_tray_hotkey] 收到 ping（来源 " + via + "）");

    // 回一条 pong：CLI 别名用它做 --expect 的主题；其它订阅方也可以监听。
    // 事件负载保持一行 JSON、字段稳定，方便脚本解析。
    const nlohmann::json pong = {
        {"from", via},
        {"plugin", kTrayHotkey.id},
    };
    shot::EventBus bus(m_host);
    if (!bus.publish(kPongTopic, pong.dump())) {
        shot::Logger(m_host).warn("[action_tray_hotkey] 发布 pong 失败（事件队列满？）");
    }
}

void TrayHotkeyPlugin::handleAbout() {
    shot::Logger(m_host).info(
        "[action_tray_hotkey] 这是一个零能力插件示例：只有 metadata + 数据贡献 + 事件订阅；"
        "托盘/热键/CLI 的具体实现都不在本插件里");
}

void TrayHotkeyPlugin::handleCaptureDone(const void* data, std::uint32_t len) {
    std::string payload;
    if (data != nullptr && len > 0) {
        payload.assign(static_cast<const char*>(data), len);
    }
    const nlohmann::json event = nlohmann::json::parse(payload, nullptr, false);
    if (event.is_discarded() || !event.is_object()) {
        shot::Logger(m_host).warn("[action_tray_hotkey] capture.done 负载不是合法 JSON，忽略");
        return;
    }
    std::string path = stringField(event, "path");
    shot::Logger(m_host).info("[action_tray_hotkey] capture.done：path=" +
                              (path.empty() ? std::string("(空)") : path));
}

bool TrayHotkeyPlugin::publishList(const char* listId, const nlohmann::json& items) {
    const nlohmann::json payload = {
        {"list", listId},
        {"owner", kTrayHotkey.id},
        {"items", items},
    };
    shot::EventBus bus(m_host);
    if (!bus.publish(kListsAddTopic, payload.dump())) {
        shot::Logger(m_host).warn(std::string("[action_tray_hotkey] 发布 lists.add 失败：") + listId);
        return false;
    }
    return true;
}

void TrayHotkeyPlugin::publishContributions() {
    // ---- 1) 托盘菜单：两条命令，点击后宿主发布对应事件 ----
    // label 写文本 key，托盘按 display(owner, label) 用 i18n_list 解析成当前语言。
    // data 用 JSON 对象：宿主会把它序列化成文本再发布（docs/LISTS.md §5.6）。
    const nlohmann::json trayItems = nlohmann::json::array({
        {
            {"id", "example.action_tray_hotkey.ping"},
            {"label", kLabelTrayPing},
            {"event", kPingTopic},
            {"data", {{"via", "tray"}}},
            {"order", 70},
            {"default", true},
        },
        {
            {"id", "example.action_tray_hotkey.about"},
            {"label", kLabelTrayAbout},
            {"event", kAboutTopic},
            {"data", ""},
            {"order", 71},
        },
    });
    publishList("tray_command_list", trayItems);

    // ---- 2) 热键：只贡献数据，注册/改键都由 hotkey.main 插件负责 ----
    // id 同时是设置页配置键 hotkey.main/<id>，发布后不要改。
    const nlohmann::json hotkeyItems = nlohmann::json::array({
        {
            {"id", "example.action_tray_hotkey.hotkey.ping"},
            {"combo", "Ctrl+Alt+F9"},
            {"event", kPingTopic},
            {"data", {{"via", "hotkey"}}},
            {"label", kLabelHotkeyPing},
        },
    });
    publishList("hotkey_list", hotkeyItems);

    // ---- 3) CLI 别名：宿主把 --examples-ping 展开成"发布 ping + 等 pong" ----
    // data 必须是 JSON **文本**（字符串），不能是对象；expect 命中时打印负载并 exit 0。
    const nlohmann::json cliItems = nlohmann::json::array({
        {
            {"id", kCliAlias},
            {"event", kPingTopic},
            {"data", R"json({"via":"cli"})json"},
            {"expect", nlohmann::json::array({kPongTopic})},
            {"fail", nlohmann::json::array()},
            {"timeout_ms", 5000},
        },
    });
    publishList("cli_command_list", cliItems);
}

}  // namespace action_tray_hotkey
