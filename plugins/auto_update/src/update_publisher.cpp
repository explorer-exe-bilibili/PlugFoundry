// 列表/事件协议 JSON 组装与发布。协议字段与用户方案/notify-dev 对齐文本保持一致。

#include "update_publisher.h"

#include <utility>

#include <nlohmann/json.hpp>

#include "shot_plugin_helpers.h"
#include "update_lang.h"

namespace auto_update {
namespace {

const char kOwner[] = "auto_update.main";

/** @brief 统一的 lists.add 负载。 */
nlohmann::json makeListAdd(const char* list, nlohmann::json items) {
    return nlohmann::json{
        {"list", list},
        {"owner", kOwner},
        {"items", std::move(items)},
    };
}

}  // namespace

UpdatePublisher::UpdatePublisher(const ShotHostServices* host) : m_host(host) {}

bool UpdatePublisher::publishJson(const char* topic, const std::string& payload) const {
    shot::EventBus bus(m_host);
    if (!bus.available()) {
        return false;
    }
    if (!bus.publish(topic, payload)) {
        shot::Logger(m_host).warn(std::string("[auto_update] 发布事件失败（队列满或负载非法）：") +
                                  topic);
        return false;
    }
    return true;
}

void UpdatePublisher::publishInitialContributions() {
    // 1) 托盘固定项：检查更新。动态动作项由 setTrayAction 按状态增删。
    const nlohmann::json trayItems = nlohmann::json::array({
        nlohmann::json{
            {"id", "update.check"},
            {"label", "update.tray.check"},
            {"event", "update.check"},
            {"data", ""},
            {"order", 900},
            {"separator", false},
        },
    });
    publishJson("lists.add", makeListAdd("tray_command_list", trayItems).dump());

    // 2) CLI 别名：--update-check 发布 update.check，等待 update.checked / update.failed。
    const nlohmann::json cliItems = nlohmann::json::array({
        nlohmann::json{
            {"id", "update-check"},
            {"event", "update.check"},
            {"data", ""},
            {"expect", nlohmann::json::array({"update.checked"})},
            {"fail", nlohmann::json::array({"update.failed"})},
            {"timeout_ms", 60000},
        },
    });
    publishJson("lists.add", makeListAdd("cli_command_list", cliItems).dump());

    // 3) 通知类型注册：label/tooltip 是 key，按 display("notify.main", key) 解析。
    const nlohmann::json notifyTypes = nlohmann::json::array({
        nlohmann::json{
            {"id", "update.available"},
            {"label", "notify.auto_update.available.label"},
            {"tooltip", "notify.auto_update.available.tooltip"},
            {"default_enabled", true},
            {"order", 100},
        },
        nlohmann::json{
            {"id", "update.ready"},
            {"label", "notify.auto_update.ready.label"},
            {"tooltip", "notify.auto_update.ready.tooltip"},
            {"default_enabled", true},
            {"order", 110},
        },
        nlohmann::json{
            {"id", "update.failed"},
            {"label", "notify.auto_update.failed.label"},
            {"tooltip", "notify.auto_update.failed.tooltip"},
            {"default_enabled", true},
            {"order", 120},
        },
    });
    publishJson("lists.add", makeListAdd("notify_type_list", notifyTypes).dump());

    // 4) notify.main 目标的 label/tooltip 文案：shot::I18n::loadTables 只发布到
    //    target=自己，通知插件的类型开关与设置页按 display("notify.main", key)
    //    解析，所以这里单独以 target="notify.main" 贡献。
    nlohmann::json items = nlohmann::json::parse(UpdateLang::notifyTargetItemsJson(), nullptr, false);
    if (!items.is_discarded() && items.is_array()) {
        publishJson("lists.add", makeListAdd("i18n_source_list", items).dump());
    } else {
        shot::Logger(m_host).warn("[auto_update] notify.main 文案条目 JSON 组装失败");
    }
}

void UpdatePublisher::publishStatus(const UpdateStatus& status) {
    nlohmann::json entry = nlohmann::json::parse(status.toEntryJson(), nullptr, false);
    if (entry.is_discarded() || !entry.is_object()) {
        shot::Logger(m_host).warn("[auto_update] 状态条目 JSON 组装失败，跳过本次状态发布");
        return;
    }
    nlohmann::json items = nlohmann::json::array({std::move(entry)});
    publishJson("lists.add", makeListAdd("update_status_list", std::move(items)).dump());
}

void UpdatePublisher::setTrayAction(const std::string& action) {
    std::lock_guard<std::mutex> lock(m_mutex);
    const std::string normalized =
        (action == "download" || action == "install") ? action : std::string("none");
    if (normalized == m_trayAction) {
        return;
    }
    m_trayAction = normalized;
    if (normalized == "none") {
        const nlohmann::json payload = {
            {"list", "tray_command_list"},
            {"owner", kOwner},
            {"ids", nlohmann::json::array({"update.action"})},
        };
        publishJson("lists.remove", payload.dump());
        return;
    }
    const char* label =
        normalized == "download" ? "update.tray.download" : "update.tray.install";
    const nlohmann::json items = nlohmann::json::array({
        nlohmann::json{
            {"id", "update.action"},
            {"label", label},
            {"event", "update.action"},
            {"data", ""},
            {"order", 910},
            {"separator", false},
        },
    });
    publishJson("lists.add", makeListAdd("tray_command_list", items).dump());
}

void UpdatePublisher::publishUpdateChecked(const std::string& status, const std::string& current,
                                           const std::string& latest) {
    const nlohmann::json payload = {
        {"status", status},
        {"current", current},
        {"latest", latest},
    };
    publishJson("update.checked", payload.dump());
}

void UpdatePublisher::publishUpdateFailed(const std::string& stage, const std::string& reason) {
    const nlohmann::json payload = {
        {"stage", stage},
        {"reason", reason},
    };
    const std::string text = payload.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    publishJson("update.failed", text);
}

void UpdatePublisher::publishNotification(const std::string& id, const std::string& title,
                                          const std::string& body) {
    nlohmann::json payload = {
        {"owner", kOwner},
        {"id", id},
        {"title", title},
        {"body", body},
    };
    const std::string text = payload.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    if (!publishJson("notify.request", text)) {
        shot::Logger(m_host).warn("[auto_update] notify.request 发布失败：" + id);
    }
}

}  // namespace auto_update
