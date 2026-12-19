// notify.request 负载校验：语法与字段规则见 notify_request.h 顶部说明。
//
// 不做任何显示/开关判断：调用方拿到 NotifyRequest 后再按 (owner,id) 查注册表、
// 检查通知开关。这样 Windows/Linux 两个后端共用同一套校验，错误日志也只写一处。

#include "notify_request.h"

#include <string>
#include <utility>

#include <nlohmann/json.hpp>

#include "shot_plugin_helpers.h"

namespace notify {
namespace {

void warn(const shot::Logger& log, const char* message) {
    log.warn(std::string("[notify] ") + message);
}

}  // namespace

bool parseNotifyRequest(const std::string& payload, NotifyRequest& out, const shot::Logger& log) {
    const nlohmann::json doc = nlohmann::json::parse(payload, nullptr, false);
    if (doc.is_discarded() || !doc.is_object()) {
        warn(log, "notify.request 负载不是合法 JSON 对象，已丢弃");
        return false;
    }
    const auto ownerIt = doc.find("owner");
    const auto idIt = doc.find("id");
    if (ownerIt == doc.end() || !ownerIt->is_string() || ownerIt->get<std::string>().empty() ||
        idIt == doc.end() || !idIt->is_string() || idIt->get<std::string>().empty()) {
        warn(log, "notify.request 缺少非空字符串 owner/id，已丢弃");
        return false;
    }
    const auto titleIt = doc.find("title");
    const auto bodyIt = doc.find("body");
    if (titleIt == doc.end() || !titleIt->is_string() || bodyIt == doc.end() ||
        !bodyIt->is_string()) {
        warn(log, "notify.request 的 title/body 必须是字符串（可为空串），已丢弃");
        return false;
    }
    NotifyRequest request;
    request.owner = ownerIt->get<std::string>();
    request.id = idIt->get<std::string>();
    request.title = titleIt->get<std::string>();
    request.body = bodyIt->get<std::string>();
    if (request.title.empty() && request.body.empty()) {
        warn(log, "notify.request 的 title 与 body 不能同时为空，已丢弃");
        return false;
    }
    out = std::move(request);
    return true;
}

}  // namespace notify
