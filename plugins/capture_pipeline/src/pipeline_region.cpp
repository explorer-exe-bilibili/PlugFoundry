#include "pipeline_region.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

// ============================================================================
//  pipeline_region.cpp —— capture.request 三态解析 + 区域裁剪
//
//  逐条移植旧宿主 src/capturePipeline.cpp 的 parseRegion / cropImage：负载分类语义、
//  日志文案、越界夹取规则、stride 可为负（自底向上）都保持不变。这里不碰插件实例、
//  不碰线程，只处理 JSON 与像素。
// ============================================================================

namespace capture_pipeline {
namespace {

/**
 * @brief 把跨边界数字收进 int32（越界按边界截断）。
 * @param[in] value JSON 里的整数（int64）。
 * @return int32 范围内的值。
 */
std::int32_t clampToInt32(std::int64_t value) {
    if (value > std::numeric_limits<std::int32_t>::max()) {
        return std::numeric_limits<std::int32_t>::max();
    }
    if (value < std::numeric_limits<std::int32_t>::min()) {
        return std::numeric_limits<std::int32_t>::min();
    }
    return static_cast<std::int32_t>(value);
}

/**
 * @brief 从 JSON 对象里读一个整数坐标/尺寸字段。
 * @param[in]  object 已解析的 JSON 对象。
 * @param[in]  key    字段名。
 * @param[out] out    成功时写入（int32 截断）。
 * @return true = 字段存在且是整数字面量。
 */
bool readJsonInt(const nlohmann::json& object, const char* key, std::int32_t& out) {
    const auto it = object.find(key);
    if (it == object.end() || !it->is_number_integer()) {
        return false;
    }
    out = clampToInt32(it->get<std::int64_t>());
    return true;
}

}  // namespace

RegionRequest parseRegionRequest(const std::string& payload, CaptureRegion& region,
                                 const shot::Logger& log) {
    if (payload.empty()) {
        return RegionRequest::FullScreen;  // 空负载 = 整屏采集（托盘「截屏」/ CLI 别名）
    }
    nlohmann::json data = nlohmann::json::parse(payload, nullptr, /*allow_exceptions=*/false);
    if (data.is_discarded() || !data.is_object()) {
        log.warn("[capture.pipeline] capture.request 负载不是合法 JSON 对象，按全屏采集（payload=" +
                 payload + "）");
        return RegionRequest::FullScreen;
    }
    const auto modeIt = data.find("mode");
    const std::string mode =
        (modeIt != data.end() && modeIt->is_string()) ? modeIt->get<std::string>() : std::string();
    if (mode != "region") {
        if (!mode.empty()) {
            log.info("[capture.pipeline] capture.request 的 mode=" + mode + " 不认识，按全屏采集");
        }
        return RegionRequest::FullScreen;
    }

    // mode=region 是"区域截屏"的入口，走两段式约定（见 document/CAPTURE.md）：
    //   · 带合法 region 对象 → 归流水线：抓整屏后裁剪；
    //   · 没有合法 region   → 是"请开始框选"的占位请求，由 region_selector 消费。
    // 流水线必须把后者完全忽略：以前回退成整屏采集，用户每次区域截屏都会额外多存
    // 一张全屏图（用户可感知的 bug）。
    const auto regionIt = data.find("region");
    if (regionIt == data.end() || !regionIt->is_object()) {
        log.debug(
            "[capture.pipeline] capture.request 是区域框选请求（无 region 对象），交给 "
            "region_selector，流水线不采集");
        return RegionRequest::Ignore;
    }
    CaptureRegion parsed;
    const bool fieldsOk = readJsonInt(*regionIt, "x", parsed.x) &&
                          readJsonInt(*regionIt, "y", parsed.y) &&
                          readJsonInt(*regionIt, "width", parsed.width) &&
                          readJsonInt(*regionIt, "height", parsed.height);
    if (!fieldsOk) {
        log.warn(
            "[capture.pipeline] capture.request 的 region 字段非法（要求整数 x/y/width/height），"
            "本次区域请求交给 region_selector，流水线不采集（payload=" +
            payload + "）");
        return RegionRequest::Ignore;
    }
    if (parsed.width <= 0 || parsed.height <= 0) {
        log.warn("[capture.pipeline] capture.request 的 region 宽高必须 >= 1（实际 " +
                 std::to_string(parsed.width) + "x" + std::to_string(parsed.height) +
                 "），本次区域请求交给 region_selector，流水线不采集");
        return RegionRequest::Ignore;
    }
    region = parsed;
    log.info("[capture.pipeline] capture.request 指定区域：" + std::to_string(region.width) + "x" +
             std::to_string(region.height) + "+" + std::to_string(region.x) + "," +
             std::to_string(region.y) + "（物理虚拟桌面像素，越界将夹取）");
    return RegionRequest::Region;
}

bool cropImage(const ShotImage& source, const CaptureRegion& region,
               std::vector<std::uint8_t>& outPixels, ShotImage& outImage,
               const shot::Logger& log) {
    if (source.data == nullptr || source.width <= 0 || source.height <= 0 ||
        source.channels <= 0) {
        return false;
    }
    // 越界夹取：左上角夹进图像内，宽高不超过剩余范围（"宽高至少 1"由下面的 <=0 检查兜底）。
    const std::int32_t x0 = std::clamp(region.x, 0, source.width - 1);
    const std::int32_t y0 = std::clamp(region.y, 0, source.height - 1);
    const std::int32_t cropWidth = std::min(region.width, source.width - x0);
    const std::int32_t cropHeight = std::min(region.height, source.height - y0);
    if (cropWidth < 1 || cropHeight < 1) {
        return false;
    }
    const std::int64_t rowBytes = static_cast<std::int64_t>(cropWidth) * source.channels;
    const std::int64_t byteCount = rowBytes * static_cast<std::int64_t>(cropHeight);
    if (byteCount <= 0 || byteCount > kMaxCaptureBytes) {
        return false;
    }
    const std::size_t pixelBytes =
        static_cast<std::size_t>(cropWidth) * static_cast<std::size_t>(source.channels);
    outPixels.assign(static_cast<std::size_t>(byteCount), 0);
    for (std::int32_t row = 0; row < cropHeight; ++row) {
        // 行地址 = data + row*stride：stride 为负时 data 指向最后一行，公式依然成立。
        const std::int64_t srcOffset =
            static_cast<std::int64_t>(y0 + row) * source.stride +
            static_cast<std::int64_t>(x0) * source.channels;
        std::memcpy(outPixels.data() + static_cast<std::size_t>(row) * rowBytes,
                    source.data + srcOffset, pixelBytes);
    }
    outImage = ShotImage{
        .struct_size  = sizeof(ShotImage),
        .pixel_format = source.pixel_format,
        .data         = outPixels.data(),
        .width        = cropWidth,
        .height       = cropHeight,
        .stride       = static_cast<int32_t>(rowBytes),
        .channels     = source.channels,
    };
    log.info("[capture.pipeline] 区域裁剪 " + std::to_string(region.width) + "x" +
             std::to_string(region.height) + "+" + std::to_string(region.x) + "," +
             std::to_string(region.y) + " → 实际 " + std::to_string(cropWidth) + "x" +
             std::to_string(cropHeight) + "（源 " + std::to_string(source.width) + "x" +
             std::to_string(source.height) + "）");
    return true;
}

}  // namespace capture_pipeline
