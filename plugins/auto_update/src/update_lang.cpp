// 语言表与 target=notify.main 文案条目。改 key 时必须同时更新两张表和
// UpdatePublisher 里的 notify_type_list 注册（以及 README §多语言）。

#include "update_lang.h"

#include <nlohmann/json.hpp>

namespace auto_update {
namespace {

// 每语言一张 JSON 对象；相邻 raw 字面量拼接成一行合法 JSON（与原 notify/clipboard
// 插件的写法一致）。注意 key 集在 zh-CN 与 en-US 两张表里必须完全一致。
const char* const kLangTables[] = {
    R"json({"@meta":"zh-CN",)json"
    R"json("plugin.name":"自动更新",)json"
    R"json("plugin.description":"从 Alist/OpenList 更新源检查并下载 Windows 便携包更新，校验 SHA-256 后由独立更新助手重启并增量安装",)json"
    R"json("config.auto_check.label":"自动检查更新",)json"
    R"json("config.auto_check.tooltip":"启动后及定期检查更新源是否有新版本；关闭后仍可通过托盘或设置页手动检查",)json"
    R"json("config.auto_download.label":"自动下载更新",)json"
    R"json("config.auto_download.tooltip":"发现新版本后自动下载、校验并暂存更新包；安装仍需点击「重启并安装更新」",)json"
    R"json("config.auto_install_on_exit.label":"退出时自动安装",)json"
    R"json("config.auto_install_on_exit.tooltip":"开启后，暂存的更新就绪时正常退出会由更新助手应用，不自动重启，下次启动生效；默认关闭",)json"
    R"json("update.tray.check":"检查更新",)json"
    R"json("update.tray.download":"下载更新",)json"
    R"json("update.tray.install":"重启并安装更新",)json"
    R"json("notify.auto_update.available.label":"发现更新",)json"
    R"json("notify.auto_update.available.tooltip":"检查到可用于当前 Windows 便携包的新版本时通知",)json"
    R"json("notify.auto_update.ready.label":"更新已就绪",)json"
    R"json("notify.auto_update.ready.tooltip":"更新包下载、校验并暂存完成后通知，可重启并安装",)json"
    R"json("notify.auto_update.failed.label":"更新失败",)json"
    R"json("notify.auto_update.failed.tooltip":"检查、下载或安装更新失败时通知；后台自动检查离线不弹通知",)json"
    R"json("update.notify.available.title":"发现新版本",)json"
    R"json("update.notify.available.body_prefix":"新版本 ",)json"
    R"json("update.notify.available.body_suffix":" 已可下载。下载完成后可在托盘或设置页选择「重启并安装更新」。",)json"
    R"json("update.notify.ready.title":"更新已就绪",)json"
    R"json("update.notify.ready.body_prefix":"新版本 ",)json"
    R"json("update.notify.ready.body_suffix":" 已下载并通过校验，点击托盘或设置页的「重启并安装更新」即可安装。",)json"
    R"json("update.notify.failed.title":"更新失败",)json"
    R"json("update.notify.failed.body_prefix":"更新失败：",)json"
    R"json("update.notify.failed.body_suffix":""})json",
    R"json({"@meta":"en-US",)json"
    R"json("plugin.name":"Auto Update",)json"
    R"json("plugin.description":"Checks an Alist/OpenList feed for Windows portable updates, downloads and verifies SHA-256, then installs incrementally on restart via the bundled updater",)json"
    R"json("config.auto_check.label":"Check for updates automatically",)json"
    R"json("config.auto_check.tooltip":"Check the update feed on startup and periodically; when off you can still check manually from the tray or settings",)json"
    R"json("config.auto_download.label":"Download updates automatically",)json"
    R"json("config.auto_download.tooltip":"Download, verify and stage a newer package automatically; installing still requires clicking Restart and install update",)json"
    R"json("config.auto_install_on_exit.label":"Install on exit",)json"
    R"json("config.auto_install_on_exit.tooltip":"When enabled, a staged update is applied by the updater on normal exit without relaunching; takes effect next launch. Off by default",)json"
    R"json("update.tray.check":"Check for updates",)json"
    R"json("update.tray.download":"Download update",)json"
    R"json("update.tray.install":"Restart and install update",)json"
    R"json("notify.auto_update.available.label":"Update available",)json"
    R"json("notify.auto_update.available.tooltip":"Notify when a newer Windows portable release is available",)json"
    R"json("notify.auto_update.ready.label":"Update ready",)json"
    R"json("notify.auto_update.ready.tooltip":"Notify when the update package has been downloaded, verified and staged for install",)json"
    R"json("notify.auto_update.failed.label":"Update failed",)json"
    R"json("notify.auto_update.failed.tooltip":"Notify when checking, downloading or installing an update fails; background offline checks stay silent",)json"
    R"json("update.notify.available.title":"Update available",)json"
    R"json("update.notify.available.body_prefix":"Version ",)json"
    R"json("update.notify.available.body_suffix":" is available. After it downloads, choose \"Restart and install update\" from the tray or settings.",)json"
    R"json("update.notify.ready.title":"Update ready",)json"
    R"json("update.notify.ready.body_prefix":"Version ",)json"
    R"json("update.notify.ready.body_suffix":" has been downloaded and verified. Choose \"Restart and install update\" from the tray or settings to install it.",)json"
    R"json("update.notify.failed.title":"Update failed",)json"
    R"json("update.notify.failed.body_prefix":"Update failed: ",)json"
    R"json("update.notify.failed.body_suffix":""})json",
};

// notify_type_list 的 label/tooltip key 列表（target=notify.main）。
struct NotifyTextKey {
    const char* key;
    const char* zhCn;
    const char* enUs;
};

const NotifyTextKey kNotifyTargetKeys[] = {
    {"notify.auto_update.available.label", "发现更新", "Update available"},
    {"notify.auto_update.available.tooltip", "检查到可用于当前 Windows 便携包的新版本时通知",
     "Notify when a newer Windows portable release is available"},
    {"notify.auto_update.ready.label", "更新已就绪", "Update ready"},
    {"notify.auto_update.ready.tooltip", "更新包下载、校验并暂存完成后通知，可重启并安装",
     "Notify when the update package has been downloaded, verified and staged for install"},
    {"notify.auto_update.failed.label", "更新失败", "Update failed"},
    {"notify.auto_update.failed.tooltip",
     "检查、下载或安装更新失败时通知；后台自动检查离线不弹通知",
     "Notify when checking, downloading or installing an update fails; background offline checks "
     "stay silent"},
};

}  // namespace

const char* const* UpdateLang::tables() { return kLangTables; }

std::size_t UpdateLang::tableCount() { return std::size(kLangTables); }

std::string UpdateLang::notifyTargetItemsJson() {
    nlohmann::json items = nlohmann::json::array();
    for (const NotifyTextKey& entry : kNotifyTargetKeys) {
        nlohmann::json item = {
            {"id", entry.key},
            {"target", "notify.main"},
            {"texts", {{"zh-CN", entry.zhCn}, {"en-US", entry.enUs}}},
        };
        items.push_back(std::move(item));
    }
    return items.dump();
}

}  // namespace auto_update
