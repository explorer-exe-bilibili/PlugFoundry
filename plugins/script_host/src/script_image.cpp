// ============================================================================
//  script_image.cpp —— ScriptImage 的像素原语与访问边界
//
//  本文件负责"一次像素访问"的全部安全规则；image_ops.cpp 负责需要解码/字体/
//  区域统计的算法（drawImage / drawText / mosaic / blur）：
//
//    · 这里：生命周期、宽高/stride 访问器、fill / drawRect / getPixel / setPixel，
//      以及格式（v1 只支持 BGRA8）、stride、越界的统一校验；
//    · 那边：算法只通过 getPixel / setPixel 读写像素，不碰原始字节——格式/stride/
//      越界规则只有这一份实现，算法里不会各写一套（两处各写一套是这类插件越界
//      踩坏宿主内存的典型来源）。
//
//  契约要点（include/script_image.h）：
//    · 只改像素，不改 width/height/stride/pixel_format（ShotImage 字段由宿主构造）；
//    · 对外颜色是 0xAARRGGBB（ARGB），内存里是 B、G、R、A 顺序，别搞混；
//    · 越界一律 false + error，绝不崩。
// ============================================================================

#include "script_image.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace script_host {
namespace {

/** @brief v1 只支持 BGRA8：4 通道。 */
constexpr int kBgraChannels = 4;

/** @brief 0xAARRGGBB 各通道的移位（对外 ARGB）。 */
constexpr int kShiftBlue = 0;
constexpr int kShiftGreen = 8;
constexpr int kShiftRed = 16;
constexpr int kShiftAlpha = 24;

/** @brief 一行的有效字节数（不含 stride 的行尾填充）。 */
std::int64_t rowBytes(const ShotImage& image) {
    return static_cast<std::int64_t>(image.width) * kBgraChannels;
}

/** @brief 报错用："图像 1920x1080"。 */
std::string imageSizeText(const ShotImage& image) {
    return "图像 " + std::to_string(image.width) + "x" + std::to_string(image.height);
}

/** @brief 报错用："像素 (x, y) 越界（图像 1920x1080）"。 */
std::string pixelRangeError(const ShotImage& image, int x, int y) {
    return "像素 (" + std::to_string(x) + ", " + std::to_string(y) + ") 越界（" +
           imageSizeText(image) + "）";
}

/**
 * @brief 校验宿主图像，保证后续可以安全按行寻址。
 *
 * 读宿主结构体字段前先看 struct_size：老宿主的 ShotImage 可能没有 pixel_format，
 * 那种情况按当年约定用 channels == 4 当成 BGRA8（降级路径，见 STYLE §6.5）。
 *
 * @param[in]  image 宿主传入的图像；可以为 nullptr。
 * @param[out] error 失败时写入中文原因（给脚本作者看）。
 * @return true = BGRA8 且尺寸/stride 合法；false = 不支持或数据不自洽。
 */
bool validateImage(const ShotImage* image, std::string& error) {
    if (image == nullptr) {
        error = "图像指针为空";
        return false;
    }
    if (image->struct_size < SHOT_REQUIRES(ShotImage, channels)) {
        error = "宿主图像结构过短（缺 channels 字段），无法安全读取";
        return false;
    }
    if (image->data == nullptr) {
        error = "图像像素缓冲为空";
        return false;
    }
    if (image->width <= 0 || image->height <= 0) {
        error = "图像尺寸非法（" + imageSizeText(*image) + "）";
        return false;
    }
    if (image->channels != kBgraChannels) {
        error = "只支持 BGRA8（channels=4），当前 channels=" +
                std::to_string(image->channels);
        return false;
    }
    // pixel_format 是后加的字段：先确认宿主结构里有它，再判具体值。
    if (SHOT_HAS_FIELD(image, ShotImage, pixel_format) &&
        image->pixel_format != SHOT_PIXEL_FORMAT_BGRA8) {
        error = "只支持 BGRA8（pixel_format=" +
                std::to_string(SHOT_PIXEL_FORMAT_BGRA8) + "），当前 pixel_format=" +
                std::to_string(image->pixel_format);
        return false;
    }
    // stride 可正可负、可带行尾填充，但绝对值必须装得下一行有效像素；
    // 把 data 当连续块、或按 width*channels 硬算行首，是处理器插件最常见的
    // 越界来源（见 image.h 的警告）。
    const std::int64_t stride = static_cast<std::int64_t>(image->stride);
    const std::int64_t minimum = rowBytes(*image);
    if (stride == 0 || (stride > 0 ? stride < minimum : -stride < minimum)) {
        error = "stride 非法（stride=" + std::to_string(image->stride) +
                "，一行至少需要 " + std::to_string(minimum) + " 字节）";
        return false;
    }
    return true;
}

/**
 * @brief 第 y 行第一个像素的地址；调用前必须先 validateImage 且 0 <= y < height。
 *
 * 负 stride 时 data 指向内存第一行、后续行朝低地址走（与 image_saver 的
 * 处理一致），所以统一用 data + y * stride 寻址，不能按连续块算。
 */
std::uint8_t* rowPointer(const ShotImage& image, int y) {
    return image.data + static_cast<std::ptrdiff_t>(y) *
                            static_cast<std::ptrdiff_t>(image.stride);
}

/** @brief ARGB（0xAARRGGBB）写入内存 B、G、R、A 四字节。 */
void storeArgb(std::uint8_t* pixel, std::uint32_t argb) {
    pixel[0] = static_cast<std::uint8_t>((argb >> kShiftBlue) & 0xFFu);
    pixel[1] = static_cast<std::uint8_t>((argb >> kShiftGreen) & 0xFFu);
    pixel[2] = static_cast<std::uint8_t>((argb >> kShiftRed) & 0xFFu);
    pixel[3] = static_cast<std::uint8_t>((argb >> kShiftAlpha) & 0xFFu);
}

/** @brief 内存 B、G、R、A 四字节读成 ARGB（0xAARRGGBB）。 */
std::uint32_t loadArgb(const std::uint8_t* pixel) {
    return (static_cast<std::uint32_t>(pixel[3]) << kShiftAlpha) |
           (static_cast<std::uint32_t>(pixel[2]) << kShiftRed) |
           (static_cast<std::uint32_t>(pixel[1]) << kShiftGreen) |
           static_cast<std::uint32_t>(pixel[0]);
}

/**
 * @brief 直通 alpha 的 source-over 合成：把 argb 按自身 alpha 混到目标 BGRA 像素。
 *
 * 公式（直通 alpha，不是预乘）：out_a = sa + da*(1-sa)，
 * out_c = (sc*sa + dc*da*(1-sa)) / out_a。
 * 截图目标通常 A=255，此时退化成 out_c = sc*sa + dc*(255-sa)；
 * alpha=0 表示"什么都不做"，alpha=255 直接覆盖（省掉一次读改写）。
 *
 * @note image_ops.cpp 里另有一个 ARGB 值版本的 blendArgb——算法通过 getPixel/
 *       setPixel 访问像素，拿到的就是值，公式必须与这里保持一致。
 */
void blendPixel(std::uint8_t* pixel, std::uint32_t argb) {
    const std::uint32_t sourceAlpha = (argb >> kShiftAlpha) & 0xFFu;
    if (sourceAlpha == 0) {
        return;
    }
    if (sourceAlpha == 255) {
        storeArgb(pixel, argb);
        return;
    }
    const std::uint32_t destAlpha = pixel[3];
    const std::uint32_t outAlpha = sourceAlpha + destAlpha * (255u - sourceAlpha) / 255u;
    if (outAlpha == 0) {
        storeArgb(pixel, 0);
        return;
    }
    // 分子最大 2 * 255^3 ≈ 3.3e7，uint32 装得下；分母 255 * outAlpha。
    const auto mix = [sourceAlpha, destAlpha, outAlpha](std::uint32_t sourceChannel,
                                                        std::uint32_t destChannel) {
        return (sourceChannel * sourceAlpha * 255u +
                destChannel * destAlpha * (255u - sourceAlpha)) /
               (255u * outAlpha);
    };
    const std::uint32_t blue = mix((argb >> kShiftBlue) & 0xFFu, pixel[0]);
    const std::uint32_t green = mix((argb >> kShiftGreen) & 0xFFu, pixel[1]);
    const std::uint32_t red = mix((argb >> kShiftRed) & 0xFFu, pixel[2]);
    storeArgb(pixel, (outAlpha << kShiftAlpha) | (red << kShiftRed) |
                         (green << kShiftGreen) | blue);
}

/**
 * @brief 矩形（像素坐标）是否完整落在图像内。
 *
 * 用 int64 算 x+w：脚本可能传很大的 w，int 加法会溢出成负数而骗过检查。
 */
bool rectFits(const ShotImage& image, int x, int y, int w, int h) {
    return x >= 0 && y >= 0 &&
           static_cast<std::int64_t>(x) + w <= image.width &&
           static_cast<std::int64_t>(y) + h <= image.height;
}

}  // namespace

ScriptImage::ScriptImage(ShotImage& image) : m_image(&image) {}

ScriptImage::~ScriptImage() = default;

int ScriptImage::width() const { return m_image != nullptr ? m_image->width : 0; }
int ScriptImage::height() const { return m_image != nullptr ? m_image->height : 0; }
int ScriptImage::stride() const { return m_image != nullptr ? m_image->stride : 0; }
int ScriptImage::channels() const { return m_image != nullptr ? m_image->channels : 0; }

bool ScriptImage::fill(std::uint32_t argb, std::string& error) {
    error.clear();
    if (!validateImage(m_image, error)) {
        return false;
    }
    // 契约明确"alpha 会被忽略"：不管传入什么 alpha 都填成不透明。截图链路的图像
    // 本来就不透明，脚本不需要为 alpha 操心；如果保留传入 alpha，传 0x00FFFFFF
    // 会把整张图变成全透明，反而更难理解。
    const std::uint32_t opaque = (argb & 0x00FFFFFFu) | (0xFFu << kShiftAlpha);
    // 先拼好一行再一次 memcpy 到每行：stride 可能有行尾填充、也可能为负，
    // 逐行 memcpy 比逐像素写省一个数量级的循环开销，也不会写到行尾填充里。
    std::vector<std::uint8_t> row(static_cast<std::size_t>(m_image->width) * kBgraChannels);
    for (int x = 0; x < m_image->width; ++x) {
        storeArgb(row.data() + static_cast<std::size_t>(x) * kBgraChannels, opaque);
    }
    for (int y = 0; y < m_image->height; ++y) {
        std::memcpy(rowPointer(*m_image, y), row.data(), row.size());
    }
    return true;
}

bool ScriptImage::drawRect(int x, int y, int w, int h, std::uint32_t argb, bool filled,
                           std::string& error) {
    error.clear();
    if (!validateImage(m_image, error)) {
        return false;
    }
    if (w <= 0 || h <= 0) {
        error = "矩形宽高必须 >= 1（实际 " + std::to_string(w) + "x" +
                std::to_string(h) + "）";
        return false;
    }
    if (!rectFits(*m_image, x, y, w, h)) {
        error = "矩形 (" + std::to_string(x) + ", " + std::to_string(y) + ", " +
                std::to_string(w) + "x" + std::to_string(h) + ") 超出" +
                imageSizeText(*m_image);
        return false;
    }
    const bool stroke = !filled;
    for (int row = 0; row < h; ++row) {
        std::uint8_t* line = rowPointer(*m_image, y + row);
        for (int col = 0; col < w; ++col) {
            // 描边只画最外一圈。用"是否边界"判断而不是依次画四条线：1px 矩形或
            // 半透明颜色时，角像素被同一颜色叠两次会明显变深。
            if (stroke && row != 0 && row != h - 1 && col != 0 && col != w - 1) {
                continue;
            }
            blendPixel(line + static_cast<std::size_t>(x + col) * kBgraChannels, argb);
        }
    }
    return true;
}

// drawImage / drawText / mosaic / blur 的成员函数定义在 image_ops.cpp：
// 它们依赖 stb 解码与字体缓存，属于"算法"；成员函数可以定义在任意 TU，
// 所以这里只留像素原语，不需要（也不能）写转发函数。

bool ScriptImage::getPixel(int x, int y, std::uint32_t& argb, std::string& error) const {
    error.clear();
    if (!validateImage(m_image, error)) {
        return false;
    }
    if (x < 0 || y < 0 || x >= m_image->width || y >= m_image->height) {
        error = pixelRangeError(*m_image, x, y);
        return false;
    }
    argb = loadArgb(rowPointer(*m_image, y) +
                    static_cast<std::size_t>(x) * kBgraChannels);
    return true;
}

bool ScriptImage::setPixel(int x, int y, std::uint32_t argb, std::string& error) {
    error.clear();
    if (!validateImage(m_image, error)) {
        return false;
    }
    if (x < 0 || y < 0 || x >= m_image->width || y >= m_image->height) {
        error = pixelRangeError(*m_image, x, y);
        return false;
    }
    // setPixel 是"直接写"而不是合成：脚本要贴半透明颜色时自己用 alpha 混合，
    // 画布语义下写什么就是什么（fill/drawRect/drawText 才做 alpha 合成）。
    storeArgb(rowPointer(*m_image, y) + static_cast<std::size_t>(x) * kBgraChannels,
              argb);
    return true;
}

}  // namespace script_host
