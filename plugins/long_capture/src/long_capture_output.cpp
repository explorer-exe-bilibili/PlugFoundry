// 长截图的"产出侧"：最终画布提交、文案与托盘气泡。
//
// 为什么单独一个 TU：这些逻辑与"一次会话怎么跑"无关，放在 long_capture.cpp 里会让
// 生命周期/事件编排的文件超过 500 行（STYLE.md §6.8）。本文件只在会话线程或宿主
// main 线程上被调用，内部不持有线程与窗口。
//
// 关键约束：最终保存完全交给统一截图流水线的公共末端（shot.image_pipeline 的
// finalize）：调用时 options_json 传 nullptr = 默认选项，由流水线执行全部
// image_processor、调用首个 image_saver，并负责发布唯一一条 capture.done /
// capture.failed。本文件不编码图片、不读 image_saver 配置、不发布 capture.* 事件，
// 也不假设保存目录、格式或文件名。

#include "long_capture.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "shot_plugin_helpers.h"
#include "stitch_canvas.h"
#include "tray_hint.h"

namespace long_capture {
namespace {

/** @brief finalize 写回最终路径的缓冲大小：与流水线插件保存阶段使用的 1024 字节一致。 */
constexpr std::uint32_t kSavedPathSize = 1024;

}  // namespace

bool LongCapture::saveCanvas(const StitchCanvas& canvas, std::string& path, std::string& error) {
    error.clear();
    path.clear();
    if (canvas.empty() || canvas.data() == nullptr) {
        error = "画布是空的，没有可保存的内容";
        return false;
    }

    const shot::Logger log(m_host);
    const std::string unavailableText =
        localized("long.save.pipeline_unavailable", "截图流水线不可用，无法保存长图");

    // ---- 1) 经能力代理实时借第一个可用的 shot.image_pipeline 提供者（不缓存表/self）----
    const ShotHostCapabilitiesV1* broker = nullptr;
    if (m_host != nullptr && SHOT_HAS_FIELD(m_host, ShotHostServices, query_interface) &&
        m_host->query_interface != nullptr) {
        void* raw = m_host->query_interface(m_host->host_context, SHOT_HOST_IFACE_CAPABILITIES, 1);
        const auto* service = static_cast<const ShotHostCapabilitiesV1*>(raw);
        if (SHOT_HAS_FIELD(service, ShotHostCapabilitiesV1, count) &&
            SHOT_HAS_FIELD(service, ShotHostCapabilitiesV1, get) && service->count != nullptr &&
            service->get != nullptr) {
            broker = service;
        }
    }
    if (broker == nullptr) {
        log.warn("[long_capture] 保存失败：宿主未提供能力代理（shot.host.capabilities），"
                 "无法取得 shot.image_pipeline 提供者");
        error = unavailableText;
        return false;
    }

    const std::uint32_t providerCount =
        broker->count(m_host->host_context, SHOT_IFACE_IMAGE_PIPELINE, 1);
    void* pipelineSelf = nullptr;
    const ShotImagePipelineV1* pipelineOps = nullptr;
    std::string providerOwner;
    for (std::uint32_t index = 0; index < providerCount && pipelineOps == nullptr; ++index) {
        ShotHostCapabilityV1 borrowed{};
        borrowed.struct_size = sizeof(ShotHostCapabilityV1);
        borrowed.version = 1;
        const std::int32_t getRc =
            broker->get(m_host->host_context, SHOT_IFACE_IMAGE_PIPELINE, 1, index, &borrowed);
        if (getRc != 0 || borrowed.table == nullptr) {
            log.warn("[long_capture] 第 " + std::to_string(index) +
                     " 个 shot.image_pipeline 提供者取不到能力表（get=" +
                     std::to_string(getRc) + "），跳过");
            continue;
        }
        const auto* ops = static_cast<const ShotImagePipelineV1*>(borrowed.table);
        if (!SHOT_HAS_FIELD(ops, ShotImagePipelineV1, finalize) || ops->finalize == nullptr) {
            log.warn(std::string("[long_capture] shot.image_pipeline 提供者 ") +
                     ((borrowed.owner != nullptr) ? borrowed.owner : "(unknown)") +
                     " 的函数表缺 finalize，跳过");
            continue;
        }
        // owner 只保证到下一次 broker 调用前有效：这里立即拷走，日志只用拷贝后的字符串。
        providerOwner = (borrowed.owner != nullptr) ? borrowed.owner : "(unknown)";
        pipelineSelf = borrowed.self;
        pipelineOps = ops;
    }
    if (pipelineOps == nullptr) {
        log.warn("[long_capture] 保存失败：没有可用的 shot.image_pipeline 提供者（count=" +
                 std::to_string(providerCount) + "），请启用 capture.pipeline");
        error = unavailableText;
        return false;
    }

    // ---- 2) 画布内部是 RGBA8（抓帧时已把 GDI 的 BGRA 换成 RGBA），契约要求 BGRA8 ----
    // 逐像素交换 R/B 生成连续 BGRA8 缓冲；alpha 原样保留（屏幕采集恒为 255）。
    const std::int32_t width = static_cast<std::int32_t>(canvas.width());
    const std::int32_t height = static_cast<std::int32_t>(canvas.height());
    const std::size_t pixelCount =
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height);
    std::vector<std::uint8_t> bgra(pixelCount * 4U);
    const std::uint8_t* source = canvas.data();
    for (std::size_t index = 0; index < pixelCount; ++index) {
        const std::uint8_t* srcPixel = source + index * 4U;
        std::uint8_t* dstPixel = bgra.data() + index * 4U;
        dstPixel[0] = srcPixel[2];  // B
        dstPixel[1] = srcPixel[1];  // G
        dstPixel[2] = srcPixel[0];  // R
        dstPixel[3] = srcPixel[3];  // A
    }
    // bgra 是局部缓冲，活到 finalize 返回；返回后不再使用 image 里的任何指针。
    ShotImage image{};
    image.struct_size = sizeof(ShotImage);
    image.pixel_format = SHOT_PIXEL_FORMAT_BGRA8;
    image.data = bgra.data();
    image.width = width;
    image.height = height;
    image.stride = width * 4;
    image.channels = 4;

    // ---- 3) 交给流水线公共末端：目录/文件名传 NULL（完全用 image_saver 自己的配置）----
    // options_json 传 nullptr = 默认（运行全部 image_processor）；将来若要按来源传选项，
    // 可在这里改传 JSON 字符串（例如 {"skip_processors":true} 跳过处理器）。
    char savedPath[kSavedPathSize] = {};
    std::uint32_t processors = 0;
    const std::int32_t rc = pipelineOps->finalize(pipelineSelf, &image, nullptr, savedPath,
                                                  static_cast<std::uint32_t>(sizeof(savedPath)),
                                                  &processors);

    // finalize 已返回：从这里起不再读 image.data 或流水线持有的任何指针，只用本地拷贝。
    savedPath[sizeof(savedPath) - 1] = '\0';
    if (rc != 0) {
        const char* key = "long.save.failed";
        const char* fallback = "保存失败（详见日志）";
        if (rc == 1) {
            key = "long.save.invalid_image";
            fallback = "长图参数无效，保存失败";
        } else if (rc == 2) {
            key = "long.save.pipeline_unavailable";
            fallback = "截图流水线不可用，无法保存长图";
        }
        error = (rc == 2) ? unavailableText : localized(key, fallback);
        log.warn("[long_capture] 截图流水线保存失败：finalize 返回 " + std::to_string(rc) +
                 "（提供者 " + providerOwner + "，提交尺寸 " + std::to_string(width) + "x" +
                 std::to_string(height) + "）");
        return false;
    }

    path.assign(savedPath);
    if (path.empty()) {
        // 流水线已按成功发布 capture.done，这里只警告，不把已经成功的保存改判失败。
        log.warn("[long_capture] 截图流水线返回成功但没有写回路径（提供者 " + providerOwner +
                 "）");
    }
    log.info("[long_capture] 截图流水线保存成功：" + path + "（" + std::to_string(width) + "x" +
             std::to_string(height) + "，" + std::to_string(processors) + " 个处理器生效，提供者 " +
             providerOwner + "）");
    return true;
}

std::string LongCapture::localized(const char* key, const char* fallback) const {
    const char* text = (fallback != nullptr) ? fallback : "";
    if (key != nullptr && m_i18n) {
        text = m_i18n->tr(key, text);
    }
    return std::string(text);
}

void LongCapture::showTrayHint(const char* titleKey, const char* titleFallback,
                               const char* textKey, const char* textFallback) const {
    try {
        if (!m_trayHint) {
            m_trayHint = std::make_unique<TrayHint>();
        }
        const std::string title = localized(titleKey, titleFallback);
        const std::string text = (textKey != nullptr) ? localized(textKey, textFallback)
                                                      : std::string(textFallback ? textFallback : "");
        if (!m_trayHint->show(m_host, title, text)) {
            shot::Logger(m_host).debug("[long_capture] 托盘气泡显示失败（explorer 未运行？）");
        }
    } catch (...) {
        shot::Logger(m_host).warn("[long_capture] 托盘气泡创建异常，已忽略");
    }
}

}  // namespace long_capture
