// 状态枚举命名与 update_status_list 条目 JSON 序列化。

#include "update_status.h"

#include <nlohmann/json.hpp>

namespace auto_update {

const char* updatePhaseName(UpdatePhase phase) {
    switch (phase) {
        case UpdatePhase::Idle:
            return "idle";
        case UpdatePhase::Checking:
            return "checking";
        case UpdatePhase::UpToDate:
            return "up_to_date";
        case UpdatePhase::Available:
            return "available";
        case UpdatePhase::Downloading:
            return "downloading";
        case UpdatePhase::Ready:
            return "ready";
        case UpdatePhase::Installing:
            return "installing";
        case UpdatePhase::Error:
            return "error";
    }
    return "idle";
}

std::string UpdateStatus::toEntryJson() const {
    nlohmann::json item = {
        {"id", "status"},
        {"state", updatePhaseName(phase)},
        {"current_version", currentVersion},
        {"latest_version", latestVersion},
        {"last_checked_at", lastCheckedAt},
        {"action", action.empty() ? "none" : action},
    };
    if (hasProgress) {
        int clamped = progress;
        if (clamped < 0) {
            clamped = 0;
        } else if (clamped > 100) {
            clamped = 100;
        }
        item["progress"] = clamped;
    }
    if (!message.empty()) {
        item["message"] = message;
    }
    return item.dump();
}

}  // namespace auto_update
