#include "capture_pipeline.h"

#include <string>

#include <nlohmann/json.hpp>

#include "plugin_entry.h"
#include "shot_plugin_helpers.h"

// ============================================================================
//  pipeline_lists.cpp —— 本插件对外的"数据贡献"
//
//  数据形状不进 ABI（STYLE §1 / document/LISTS.md）：托盘命令与 CLI 别名都是
//  新 list id + JSON schema，本插件只发 lists.add，宿主处理完快照后自己读。
//    · tray_command_list：截屏（整屏）+ 区域截屏（{"mode":"region"}），order 10/20；
//    · cli_command_list ：capture / capture-region / region / window 四条别名，
//      宿主按 event/data/expect/fail/timeout_ms 执行，完全不知道"截图"这件事。
//
//  label 一律写本插件 i18n 表里的 key（不是中文字面量）：托盘按
//  display(owner, label) 解析，切语言时菜单跟着变。
// ============================================================================

namespace capture_pipeline {
namespace {

constexpr char kListsAddTopic[] = "lists.add";
constexpr char kTrayCommandList[] = "tray_command_list";
constexpr char kCliCommandList[] = "cli_command_list";
constexpr char kCaptureRequestTopic[] = "capture.request";
constexpr char kCaptureDoneTopic[] = "capture.done";
constexpr char kCaptureFailedTopic[] = "capture.failed";

// 区域截屏只发占位请求：真正的框选由 region_selector 消费，选完再发带 region 的请求。
constexpr char kRegionRequestData[] = R"json({"mode":"region"})json";

// 托盘排序：截屏在前、区域截屏紧随其后（core 的打开设置/退出排在它们之后或之前由
// 各自 order 决定，插件不假设）。
constexpr int kTrayFullscreenOrder = 10;
constexpr int kTrayRegionOrder = 20;

// CLI 超时：整屏 60s；区域/窗口要走用户框选，给 120s（与宿主默认超时同量级）。
constexpr int kFullscreenTimeoutMs = 60000;
constexpr int kRegionTimeoutMs = 120000;

/**
 * @brief 拼一条 cli_command_list 条目。
 *
 * 纯数据拼装，与 CapturePipeline 的实例状态无关，所以放匿名命名空间（STYLE §6.7
 * 的合法例外）。
 * @param[in] id         别名（命令行 `--<id>`）。
 * @param[in] data       publish 的负载；空串表示无负载。
 * @param[in] timeoutMs  等 expect 的超时毫秒数。
 * @return 条目 JSON。
 */
nlohmann::json makeCliItem(const char* id, const char* data, int timeoutMs) {
    nlohmann::json item;
    item["id"] = id;
    item["event"] = kCaptureRequestTopic;
    item["data"] = data;
    item["expect"] = nlohmann::json::array({kCaptureDoneTopic});
    item["fail"] = nlohmann::json::array({kCaptureFailedTopic});
    item["timeout_ms"] = timeoutMs;
    return item;
}

}  // namespace

void CapturePipeline::publishLists() {
    shot::EventBus bus(m_host);
    shot::Logger log(m_host);
    if (!bus.available()) {
        // 老宿主没有事件总线：列表贡献无从谈起（start 已经就总线缺失 WARN 过了）。
        return;
    }

    nlohmann::json tray;
    tray["list"] = kTrayCommandList;
    tray["owner"] = kCapturePipeline.id;
    tray["items"] = nlohmann::json::array();
    tray["items"].push_back({{"id", "capture.screen"},
                             {"label", "tray.capture.fullscreen"},
                             {"event", kCaptureRequestTopic},
                             {"data", ""},
                             {"order", kTrayFullscreenOrder}});
    tray["items"].push_back({{"id", "capture.region"},
                             {"label", "tray.capture.region"},
                             {"event", kCaptureRequestTopic},
                             {"data", kRegionRequestData},
                             {"order", kTrayRegionOrder}});
    if (!bus.publish(kListsAddTopic, tray.dump())) {
        log.warn("[capture.pipeline] 发布 tray_command_list 失败（事件队列满或宿主太旧）");
    }

    nlohmann::json cli;
    cli["list"] = kCliCommandList;
    cli["owner"] = kCapturePipeline.id;
    cli["items"] = nlohmann::json::array();
    cli["items"].push_back(makeCliItem("capture", "", kFullscreenTimeoutMs));
    cli["items"].push_back(makeCliItem("capture-region", kRegionRequestData, kRegionTimeoutMs));
    cli["items"].push_back(makeCliItem("region", kRegionRequestData, kRegionTimeoutMs));
    cli["items"].push_back(makeCliItem("window", kRegionRequestData, kRegionTimeoutMs));
    if (!bus.publish(kListsAddTopic, cli.dump())) {
        log.warn("[capture.pipeline] 发布 cli_command_list 失败（事件队列满或宿主太旧）");
    }

    log.info("[capture.pipeline] 已贡献托盘命令（截屏 / 区域截屏）与 CLI 别名（capture 等 4 条）");
}

}  // namespace capture_pipeline
