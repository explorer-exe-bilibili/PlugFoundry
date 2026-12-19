#include "pipeline_i18n.h"

#include <array>
#include <cstddef>
#include <string>

#include <nlohmann/json.hpp>

#include "shot_plugin_helpers/shot_i18n.h"

// ============================================================================
//  pipeline_i18n.cpp —— 文案单一来源：语言表与日志中文都从 kMessages 生成
//
//  旧版宿主把失败原因放在 src/host/hostI18nText.cpp 的 capture.error.* 里；移植后这些
//  文案归插件自己所有（文案内容逐字保留，capture.failed.reason 与旧实现一致）。
//  日志一律用中文原文（全仓约定：日志不翻译，e2e 按中文日志断言），界面语言只影响
//  i18n_list / capture.failed.reason。
// ============================================================================

namespace capture_pipeline {
namespace {

using nlohmann::json;

/**
 * @brief 插件全部用户可见文案（key / 中文 / 英文）。
 *
 * 失败原因 key 延续旧宿主的 capture.error.* 命名，方便对照 document/CAPTURE.md；
 * 新增的 capture.error.capabilities_unavailable 是重构后的新失败模式（旧宿主不存在
 * "能力代理不可用"这个状态）。
 */
constexpr MessageText kMessages[] = {
    {"plugin.name", "截图流水线", "Capture Pipeline"},
    {"plugin.description",
     "截图流水线：订阅 capture.request 处理常规截图，并通过 shot.image_pipeline 同步接受"
     "已合成图像，在自建 worker 线程上串行调用处理 / 保存插件，发布 capture.done 或 "
     "capture.failed",
     "Screenshot pipeline: subscribes to capture.request, accepts ready-made images "
     "synchronously through shot.image_pipeline, drives the process / save plugins on its own "
     "worker thread, and publishes capture.done or capture.failed"},
    {"tray.capture.fullscreen", "截屏", "Capture screen"},
    {"tray.capture.region", "区域截屏", "Capture region"},
    {"capture.error.capabilities_unavailable", "宿主未提供能力代理服务（宿主版本过旧？）",
     "Host does not provide the capability broker (older host?)"},
    {"capture.error.no_capture_plugin", "没有可用的屏幕采集插件",
     "No screen capture plugin available"},
    {"capture.error.describe_failed", "describe 失败（返回 {0}）",
     "describe failed (returned {0})"},
    {"capture.error.invalid_size", "describe 返回的尺寸非法（{0}x{1}）",
     "describe returned an invalid size ({0}x{1})"},
    {"capture.error.unsupported_pixel_format", "不支持的像素格式（{0}）",
     "Unsupported pixel format ({0})"},
    {"capture.error.too_large", "采集尺寸过大（{0} 字节）", "Capture size too large ({0} bytes)"},
    {"capture.error.capture_failed", "capture 失败（返回 {0}）", "capture failed (returned {0})"},
    {"capture.error.no_saver_plugin", "没有可用的图像保存插件", "No image saver plugin available"},
    {"capture.error.save_failed", "save 失败（返回 {0}）", "save failed (returned {0})"},
};

/**
 * @brief 把 kMessages 拼成某语言的一张 JSON 语言表。
 * @param[in] chinese true = 取 zh 列，false = 取 en 列。
 * @param[in] tag     该表的 @meta 语言标签。
 * @return JSON 文本。
 */
std::string buildLanguageTable(bool chinese, const char* tag) {
    json table;
    table["@meta"] = tag;
    for (const MessageText& message : kMessages) {
        table[message.key] = chinese ? message.zh : message.en;
    }
    return table.dump();
}

}  // namespace

const char* const* languageTables(std::size_t& count) {
    // 语言表由代码生成一次并缓存：kMessages 是唯一事实来源，漏翻/拼错 key 编译期可见。
    static const std::array<std::string, 2> kTables = {
        buildLanguageTable(/*chinese=*/true, "zh-CN"),
        buildLanguageTable(/*chinese=*/false, "en-US"),
    };
    static const char* const kTablePointers[] = {kTables[0].c_str(), kTables[1].c_str(), nullptr};
    count = kTables.size();
    return kTablePointers;
}

const char* chineseText(const char* key) {
    if (key == nullptr) {
        return "";
    }
    for (const MessageText& message : kMessages) {
        if (message.key != nullptr && std::string(message.key) == key) {
            return message.zh;
        }
    }
    return key;  // 不认识的 key 原样返回：日志里一眼能看出漏了哪条文案
}

std::string formatText(const std::string& text, const std::string& arg0, const std::string& arg1) {
    // 与宿主 I18n 的 substitutePlaceholders 同一套语义：空参数跳过、缺失的占位符保留。
    const std::string* const args[] = {&arg0, &arg1};
    std::string out = text;
    for (std::size_t index = 0; index < 2; ++index) {
        if (args[index]->empty()) {
            continue;
        }
        const std::string placeholder = "{" + std::to_string(index) + "}";
        std::string::size_type position = 0;
        while ((position = out.find(placeholder, position)) != std::string::npos) {
            out.replace(position, placeholder.size(), *args[index]);
            position += args[index]->size();
        }
    }
    return out;
}

std::string formatLocalized(const shot::I18n* i18n, const char* key, const std::string& arg0,
                            const std::string& arg1) {
    if (key == nullptr) {
        return {};
    }
    const char* const chinese = chineseText(key);
    // tr 按当前界面语言 + 回退链查本地表；i18n 为空（老宿主/加载失败）时回落中文，
    // 与旧版 Message::localized() 在宿主没有 i18n 服务时的行为一致。
    const char* const text = (i18n != nullptr) ? i18n->tr(key, chinese) : chinese;
    return formatText(text, arg0, arg1);
}

std::string formatChinese(const char* key, const std::string& arg0, const std::string& arg1) {
    if (key == nullptr) {
        return {};
    }
    return formatText(chineseText(key), arg0, arg1);
}

}  // namespace capture_pipeline
