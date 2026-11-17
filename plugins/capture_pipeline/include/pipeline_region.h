#pragma once

// ============================================================================
//  plugins/capture_pipeline/include/pipeline_region.h —— capture.request 区域参数
//
//  区域截屏是"两段式"的：`{"mode":"region"}`（没有 region 对象）只是"请开始框选"的
//  占位请求，由 region_selector 插件消费；流水线必须完全忽略它，绝不能回退成整屏
//  采集（旧版宿主踩过：用户每次区域截屏都会额外多存一张全屏图）。
//
//  这里集中两件与 region 有关、且不依赖插件/线程状态的纯逻辑：
//    · parseRegionRequest —— 把负载分类成整屏 / 区域 / 忽略；
//    · cropImage          —— 按行从整屏图裁出一块新图。
//  拆成独立文件是因为它们只跟像素与 JSON 打交道，跟 worker 生命周期无关。
// ============================================================================

#include <cstdint>
#include <string>
#include <vector>

#include "plugin_api.h"
#include "shot_plugin_helpers/shot_logger.h"

namespace capture_pipeline {

/**
 * @brief 单张截图的上限：防止 describe 报出离谱尺寸时把内存吃光。
 *
 * 4K 屏约 33 MB，8K 约 132 MB；1 GiB 足够覆盖当前桌面，也留了误报的余量。
 * 采集分配缓冲与区域裁剪共用同一个上限。
 */
constexpr std::int64_t kMaxCaptureBytes = 1024LL * 1024 * 1024;

/** @brief capture.request 负载里解析出的区域参数（物理虚拟桌面像素）。 */
struct CaptureRegion {
    std::int32_t x = 0;       /**< 区域左上角 x，原点 = 虚拟桌面左上角；越界会被夹取 */
    std::int32_t y = 0;       /**< 区域左上角 y */
    std::int32_t width = 0;   /**< 区域宽（像素，必须 > 0） */
    std::int32_t height = 0;  /**< 区域高（像素，必须 > 0） */
};

/**
 * @brief capture.request 负载的分类结果。
 *
 * 区域截屏是"两段式"的：`{"mode":"region"}`（没有 region 对象）是**请求开始框选**，
 * 由 region_selector 插件处理；流水线必须忽略它，否则会多存一张全屏图。
 */
enum class RegionRequest {
    FullScreen, /**< 空负载 / 非 region 请求：按整屏采集 */
    Region,     /**< 带合法 region 对象：抓整屏后按区域裁剪 */
    Ignore,     /**< mode=region 但没有合法 region：交给 region_selector，流水线不采集 */
};

/**
 * @brief 从 capture.request 负载里解析 region。
 *
 * 约定（document/CAPTURE.md）：空负载 / 非 region 负载 = 整屏采集；
 * `{"mode":"region","region":{x,y,width,height}}` 时坐标是物理虚拟桌面像素；
 * `{"mode":"region"}` 且没有合法 region 对象时是"请开始框选"的占位请求，
 * 返回 Ignore 让流水线直接丢弃（region_selector 订阅同一事件负责框选），
 * 绝不回退成整屏采集。
 *
 * @param[in]  payload 负载 JSON 文本。
 * @param[out] region  Region 时写入区域参数。
 * @param[in]  log     宿主日志（诊断负载问题用；不参与返回语义）。
 * @return 请求分类；Ignore 时调用方不得采集/落盘。
 */
RegionRequest parseRegionRequest(const std::string& payload, CaptureRegion& region,
                                 const shot::Logger& log);

/**
 * @brief 按 region 从整屏图像里裁出一块新图像（按行拷贝，尊重 stride/channels）。
 *
 * 越界坐标夹取到图像范围内，宽高至少 1；源图像 stride 可以为负（自底向上）。
 *
 * @param[in]  source    整屏图像。
 * @param[in]  region    请求区域（物理像素）。
 * @param[out] outPixels 裁剪结果的像素缓冲（调用方持有，需活到处理/保存结束）。
 * @param[out] outImage  裁剪出的图像描述，data 指向 outPixels。
 * @param[in]  log       宿主日志（打印实际裁剪尺寸）。
 * @return true = 裁剪成功；false = 参数非法/裁剪后尺寸小于 1（调用方按全屏继续）。
 */
bool cropImage(const ShotImage& source, const CaptureRegion& region,
               std::vector<std::uint8_t>& outPixels, ShotImage& outImage, const shot::Logger& log);

}  // namespace capture_pipeline
