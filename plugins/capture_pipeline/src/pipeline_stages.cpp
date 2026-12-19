#include "capture_pipeline.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "pipeline_i18n.h"
#include "plugin_api.h"
#include "shot_plugin_helpers.h"

// ============================================================================
//  pipeline_stages.cpp —— 采集流水线的阶段（采集 → 区域裁剪 → 公共末端：处理 → 保存）
//
//  逐条移植旧宿主 src/capturePipeline.cpp 的 runPipelineLocked：
//    · 采集：取第一个能用的 shot.screen_capture 提供者，describe 后自己分配整屏
//      BGRA8 缓冲，再让插件写像素（插件从不分配图像内存，没有跨 DLL 所有权问题）；
//    · 区域裁剪：带 region 的请求抓整屏后由这里按行裁（裁剪失败按全屏继续）；
//    · 公共末端 finalizeImage（阶段 2 + 3）：
//        - 处理：按宿主加载顺序调用**全部** shot.image_processor，单个失败只 WARN；
//          仅同步入口的 options_json 可要求 skip_processors=true：整步跳过（不枚举、
//          不调用任何处理器，也不产生处理器失败 WARN），processors 保持 0；
//        - 保存：取第一个能用的 shot.image_saver，directory/basename 传 NULL = 用
//          保存插件自己的配置。
//      普通 capture.request 在采集/裁剪后调用它；shot.image_pipeline 的同步 finalize
//      直接把调用方提交的整图交给它（不采集、不裁剪）。两条入口共用这一份实现，
//      处理器/保存器顺序、失败语义与事件负载不会漂移；跳过处理器时仍走同一保存器与
//      同一套结果生成/事件发布。
//
//  失败语义与旧实现一致：capture 阶段失败 stage="capture"，save 阶段失败
//  stage="save"；两者都会带一条本地化 reason 交给 publishResult。
// ============================================================================

namespace capture_pipeline {
namespace {

// 保存插件写最终路径的缓冲；契约建议 1024。
constexpr std::uint32_t kSavePathSize = 1024;

}  // namespace

CapturePipeline::PipelineResult CapturePipeline::runPipeline(const std::string& payload) {
    shot::Logger log(m_host);
    PipelineResult result;

    // ---- 阶段 0：解析 region（在插件调用之前；坏负载只影响取景范围，不算失败） ----
    // 注意 Ignore：{"mode":"region"} 是"请开始框选"的占位请求，由 region_selector
    // 消费；流水线必须直接返回，绝不能把它当成整屏采集（否则每次区域截屏都会多存
    // 一张全屏图）。空负载 / 非 region 负载仍然按整屏采集。
    CaptureRegion region;
    const RegionRequest regionRequest = parseRegionRequest(payload, region, log);
    if (regionRequest == RegionRequest::Ignore) {
        result.skipped = true;
        return result;
    }
    const bool wantRegion = regionRequest == RegionRequest::Region;

    // 旧宿主一定有 PluginManager；插件侧要先确认能力代理服务在（老宿主没有）。
    if (!m_broker.available()) {
        setFailure(result, "capture", "capture.error.capabilities_unavailable");
        return result;
    }

    // ---- 阶段 1：采集。取第一个采集提供者，本插件按 describe 的尺寸分配整屏缓冲 ----
    const std::uint32_t captureCount = m_broker.count(SHOT_IFACE_SCREEN_CAPTURE);
    CapabilityRef captureRef;
    const ShotScreenCaptureV1* captureOps = nullptr;
    for (std::uint32_t index = 0; index < captureCount && captureOps == nullptr; ++index) {
        CapabilityRef candidate;
        if (!m_broker.get(SHOT_IFACE_SCREEN_CAPTURE, index, candidate)) {
            continue;
        }
        const auto* ops = static_cast<const ShotScreenCaptureV1*>(candidate.table);
        if (!SHOT_HAS_FIELD(ops, ShotScreenCaptureV1, capture) || ops->describe == nullptr ||
            ops->capture == nullptr) {
            log.warn("[capture.pipeline] 采集提供者 " + candidate.owner +
                     " 的能力表不完整（缺 describe/capture），跳过");
            continue;
        }
        captureRef = std::move(candidate);
        captureOps = ops;
    }
    if (captureOps == nullptr) {
        setFailure(result, "capture", "capture.error.no_capture_plugin");
        return result;
    }
    ShotCaptureInfo info{};
    info.struct_size = sizeof(ShotCaptureInfo);
    const std::int32_t describeRc = captureOps->describe(captureRef.self, &info);
    if (describeRc != 0) {
        setFailure(result, "capture", "capture.error.describe_failed",
                   std::to_string(describeRc));
        return result;
    }
    if (info.width <= 0 || info.height <= 0) {
        setFailure(result, "capture", "capture.error.invalid_size", std::to_string(info.width),
                   std::to_string(info.height));
        return result;
    }
    if (info.pixel_format != SHOT_PIXEL_FORMAT_BGRA8) {
        setFailure(result, "capture", "capture.error.unsupported_pixel_format",
                   std::to_string(info.pixel_format));
        return result;
    }
    // BGRA8 = 4 字节/像素；本插件把 stride 填成 width*4，保持"一行有效像素紧邻"。
    // 用 int64 算尺寸：width/height 来自插件，先防溢出让 vector 分配出个负数大小。
    const std::int64_t rowBytes = static_cast<std::int64_t>(info.width) * 4;
    const std::int64_t byteCount = rowBytes * static_cast<std::int64_t>(info.height);
    if (byteCount <= 0 || byteCount > kMaxCaptureBytes) {
        setFailure(result, "capture", "capture.error.too_large", std::to_string(byteCount));
        return result;
    }
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(byteCount));
    ShotImage fullImage = {
        .struct_size  = sizeof(ShotImage),
        .pixel_format = SHOT_PIXEL_FORMAT_BGRA8,
        .data         = pixels.data(),
        .width        = info.width,
        .height       = info.height,
        .stride       = static_cast<int32_t>(rowBytes),
        .channels     = 4,
    };
    const std::int32_t captureRc = captureOps->capture(captureRef.self, &fullImage);
    if (captureRc != 0) {
        setFailure(result, "capture", "capture.error.capture_failed", std::to_string(captureRc));
        return result;
    }

    // ---- 阶段 1.5：区域裁剪。裁剪失败（越界到没有像素/参数非法）退回整屏 ----
    ShotImage image = fullImage;               // 后续处理/保存都针对这张图
    std::vector<std::uint8_t> croppedPixels;   // 裁剪结果缓冲，必须活到保存结束
    if (wantRegion) {
        ShotImage cropped{};
        if (cropImage(fullImage, region, croppedPixels, cropped, log)) {
            image = cropped;
        } else {
            log.warn("[capture.pipeline] region 裁剪后没有有效像素，按全屏继续");
        }
    }

    // ---- 阶段 2 + 3：公共末端（全部处理器 → 第一个保存器） ----
    // 同步 finalize 路径在 runSyncJob 里调用同一个 finalizeImage，事件与失败语义完全一致；
    // 普通 capture.request 没有选项，恒传 skipProcessors=false（运行全部处理器）。
    std::uint32_t processed = 0;
    return finalizeImage(image, processed, false);
}

CapturePipeline::PipelineResult CapturePipeline::finalizeImage(ShotImage& image,
                                                               std::uint32_t& processors,
                                                               bool skipProcessors) {
    shot::Logger log(m_host);
    PipelineResult result;
    processors = 0;  // 失败返回时也要让调用方看到"已成功处理了几个"

    // ---- 阶段 2：处理。单个处理器失败只警告：整条流水线不因一个插件而报废 ----
    if (skipProcessors) {
        // 选项 skip_processors=true：整步跳过。不 count/get、不调用任何 shot.image_processor，
        // 也不产生处理器失败 WARN；processors 保持 0，下面照常取保存器保存并生成结果。
        log.info("[capture.pipeline] 已按 skip_processors=true 跳过全部图像处理器，直接保存");
    } else {
        const std::uint32_t processorCount = m_broker.count(SHOT_IFACE_IMAGE_PROCESSOR);
        for (std::uint32_t index = 0; index < processorCount; ++index) {
            CapabilityRef processorRef;
            if (!m_broker.get(SHOT_IFACE_IMAGE_PROCESSOR, index, processorRef)) {
                log.warn("[capture.pipeline] 第 " + std::to_string(index) +
                         " 个图像处理器取不到能力表，跳过");
                continue;
            }
            const auto* ops = static_cast<const ShotImageProcessorV1*>(processorRef.table);
            if (!SHOT_HAS_FIELD(ops, ShotImageProcessorV1, process) || ops->process == nullptr) {
                log.warn("[capture.pipeline] 处理器 " + processorRef.owner + " 缺 process，跳过");
                continue;
            }
            if (ops->process(processorRef.self, &image) == 0) {
                ++processors;
            } else {
                log.warn("[capture.pipeline] 处理器 " + processorRef.owner +
                         " 失败，继续用当前图像保存");
            }
        }
    }

    // ---- 阶段 3：保存。directory/basename 传 NULL = 用保存插件自己的配置 ----
    CapabilityRef saverRef;
    const ShotImageSaverV1* saverOps = nullptr;
    const std::uint32_t saverCount = m_broker.count(SHOT_IFACE_IMAGE_SAVER);
    for (std::uint32_t index = 0; index < saverCount && saverOps == nullptr; ++index) {
        CapabilityRef candidate;
        if (!m_broker.get(SHOT_IFACE_IMAGE_SAVER, index, candidate)) {
            continue;
        }
        const auto* ops = static_cast<const ShotImageSaverV1*>(candidate.table);
        if (!SHOT_HAS_FIELD(ops, ShotImageSaverV1, save) || ops->save == nullptr) {
            log.warn("[capture.pipeline] 保存提供者 " + candidate.owner + " 缺 save，跳过");
            continue;
        }
        saverRef = std::move(candidate);
        saverOps = ops;
    }
    if (saverOps == nullptr) {
        setFailure(result, "save", "capture.error.no_saver_plugin");
        return result;
    }
    char path[kSavePathSize] = {0};
    const std::int32_t saveRc =
        saverOps->save(saverRef.self, &image, nullptr, nullptr, path, sizeof(path));
    if (saveRc != 0) {
        setFailure(result, "save", "capture.error.save_failed", std::to_string(saveRc));
        return result;
    }
    // 契约要求保存器写回 NUL 结尾的路径；这里再兜一次底，避免不守约的保存器让 std::string 越界读。
    path[kSavePathSize - 1] = '\0';
    const std::string savedFile(path);
    if (savedFile.empty()) {
        // 契约说成功时 path 里是最终路径；空路径信息量不够，但文件可能已经写成了，
        // 所以按"保存成功、路径未知"继续，只警告 —— 不把整次采集判失败。
        log.warn("[capture.pipeline] 保存插件返回成功但没有写回路径");
    }

    result.ok = true;
    result.savedPath = savedFile;
    result.width = image.width;
    result.height = image.height;
    result.processors = processors;
    return result;
}

}  // namespace capture_pipeline
