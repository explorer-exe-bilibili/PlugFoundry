// 右下角马赛克处理器实现：BGRA8 像素块取平均，块大小与区域占比可配置。
//
//   区域：side = max(1, min(width, height) * region_percent / 100)
//         右下角正方形的边长（像素），锚定在图像的右下角。
//   马赛克：把区域内按 block_size × block_size 分块，块内 B/G/R 取平均后写回；
//          alpha 不动（马赛克不应该改变透明信息）。
//
// 两条能力规则（docs/CAPTURE.md §2.2 / plugin_api/image.h）：
//   · 只能改像素，不得改 ShotImage 的 width/height/stride/data 等字段；
//   · stride 可以小于 0、也可以大于 width*4，必须按行寻址，不能当成连续块遍历。
//
// stride 与"视觉行"的关系（本文件唯一需要想清楚的地方）：
//   · stride > 0：y = 0 是图像顶部，右下角从这里开始：y ∈ [height - side, height)；
//   · stride < 0：data 指向最后一行，y = 0 是图像底部：右下角从 y = 0 开始。
//   两种情况的块内平均都在连续 y 上进行，行地址始终是 data + y * stride。
//
// label / tooltip 写的是语言表 key，不是中文：设置页按
// display(owner, key) = i18n_list[(owner, key)] ?? key 解析，文案本体在 kLangTables。

#include "mosaic_processor.h"

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <string>

#include "plugin_entry.h"

namespace processor_mosaic {
namespace {

const char kKeyEnabled[] = "enabled";
const char kKeyBlockSize[] = "block_size";
const char kKeyRegionPercent[] = "region_percent";

// 默认值只在描述符里写一遍，构造函数也从这几个常量取，避免两处漂移。
const char kDefaultEnabled[] = "1";
const char kDefaultBlockSize[] = "8";
const char kDefaultRegionPercent[] = "33";

constexpr int kMinBlockSize = 2;
constexpr int kMaxBlockSize = 64;
constexpr int kMinRegionPercent = 10;
constexpr int kMaxRegionPercent = 100;

const char kLabelEnabled[] = "config.enabled.label";
const char kTooltipEnabled[] = "config.enabled.tooltip";
const char kLabelBlockSize[] = "config.block_size.label";
const char kTooltipBlockSize[] = "config.block_size.tooltip";
const char kLabelRegionPercent[] = "config.region_percent.label";
const char kTooltipRegionPercent[] = "config.region_percent.tooltip";

const ShotConfigDesc kConfig[] = {
    {
        .struct_size   = sizeof(ShotConfigDesc),
        .kind          = SHOT_CONFIG_KIND_BOOL,
        .key           = kKeyEnabled,
        .label         = kLabelEnabled,
        .default_value = kDefaultEnabled,
        .options       = nullptr,
        .min           = 0.0,
        .max           = 1.0,
        .step          = 1.0,
        .tooltip       = kTooltipEnabled,
    },
    {
        .struct_size   = sizeof(ShotConfigDesc),
        .kind          = SHOT_CONFIG_KIND_INT,
        .key           = kKeyBlockSize,
        .label         = kLabelBlockSize,
        .default_value = kDefaultBlockSize,
        .options       = nullptr,
        .min           = static_cast<double>(kMinBlockSize),
        .max           = static_cast<double>(kMaxBlockSize),
        .step          = 1.0,
        .tooltip       = kTooltipBlockSize,
    },
    {
        .struct_size   = sizeof(ShotConfigDesc),
        .kind          = SHOT_CONFIG_KIND_INT,
        .key           = kKeyRegionPercent,
        .label         = kLabelRegionPercent,
        .default_value = kDefaultRegionPercent,
        .options       = nullptr,
        .min           = static_cast<double>(kMinRegionPercent),
        .max           = static_cast<double>(kMaxRegionPercent),
        .step          = 1.0,
        .tooltip       = kTooltipRegionPercent,
    },
};

// 语言表：每语言一张单行 JSON（@meta 必填）；整行会超过 120 列，所以用相邻
// raw 字面量拼接——拼出来仍然是一行合法 JSON。各语言的 key 集必须一致。
const char* const kLangTables[] = {
    R"json({"@meta":"zh-CN",)json"
    R"json("plugin.name":"右下角马赛克示例",)json"
    R"json("plugin.description":"示例：给截图右下角区域打马赛克（块大小与区域可配置）",)json"
    R"json("config.enabled.label":"启用马赛克",)json"
    R"json("config.enabled.tooltip":"关闭后本插件不处理任何图像",)json"
    R"json("config.block_size.label":"马赛克块大小",)json"
    R"json("config.block_size.tooltip":"每个马赛克块的边长（像素）；越大越糊",)json"
    R"json("config.region_percent.label":"区域占比",)json"
    R"json("config.region_percent.tooltip":"右下角正方形边长占图像短边的百分比",)json",
    R"json({"@meta":"en-US",)json"
    R"json("plugin.name":"Bottom-right mosaic example",)json"
    R"json("plugin.description":"Example: mosaics the bottom-right area of each screenshot",)json"
    R"json("config.enabled.label":"Enable mosaic",)json"
    R"json("config.enabled.tooltip":"When off, this plugin leaves images untouched",)json"
    R"json("config.block_size.label":"Block size",)json"
    R"json("config.block_size.tooltip":"Side length of one mosaic block in pixels; )json"
    R"json("larger = blurrier",)json"
    R"json("config.region_percent.label":"Area ratio",)json"
    R"json("config.region_percent.tooltip":"Side of the bottom-right square as a percentage )json"
    R"json("of the shorter image side",)json",
};

/**
 * @brief 把配置里的布尔文本解析成 bool（只把 "0" / "false" 当关）。
 * @param[in] value 配置值文本，不能为 nullptr。
 * @return true = 开；false = 关。
 */
bool parseBool(const char* value) {
    return !(std::strcmp(value, "0") == 0 || std::strcmp(value, "false") == 0);
}

/**
 * @brief 把十进制文本解析成整数，并夹到 [min, max]。
 * @param[in] value 配置值文本，不能为 nullptr。
 * @param[in] min   下界。
 * @param[in] max   上界。
 * @param[in] fallback 解析失败时的返回值。
 * @return 夹取后的整数。
 */
int parseClampedInt(const char* value, int min, int max, int fallback) {
    char* end = nullptr;
    const long parsed = std::strtol(value, &end, 10);
    if (end == value || end == nullptr || *end != '\0') {
        return fallback;
    }
    if (parsed < min) {
        return min;
    }
    if (parsed > max) {
        return max;
    }
    return static_cast<int>(parsed);
}

/**
 * @brief 按契约把字符串写进调用方缓冲（buf_size 大于长度才写入，含结尾 NUL）。
 * @param[in]  value   要写入的文本。
 * @param[out] buf     接收缓冲；可为 nullptr（只查长度）。
 * @param[in]  bufSize buf 的字节数。
 * @return >= 0 = 值的字节数（不含 NUL）；< 0 = value 为空。
 */
std::int32_t copyValue(const char* value, char* buf, std::uint32_t bufSize) {
    if (value == nullptr) {
        return -1;
    }
    const std::size_t len = std::strlen(value);
    if (buf != nullptr && bufSize > len) {
        std::memcpy(buf, value, len + 1);
    }
    return static_cast<std::int32_t>(len);
}

/**
 * @brief 把静态描述符拷进宿主提供的 ShotConfigDesc。
 * @param[in]  src 静态描述符。
 * @param[out] out 宿主输出结构（已填 struct_size）。
 * @return 0 = 成功；1 = 参数为空；2 = 宿主结构太短。
 */
std::int32_t copyDesc(const ShotConfigDesc* src, ShotConfigDesc* out) {
    if (out == nullptr || src == nullptr) {
        return 1;
    }
    if (out->struct_size < SHOT_REQUIRES(ShotConfigDesc, tooltip)) {
        return 2;
    }
    *out = *src;
    return 0;
}

/**
 * @brief 把一块区域打马赛克（块内 B/G/R 取平均，alpha 保持原值）。
 *
 * @param[in,out] image     BGRA8 图像，按 stride 逐行寻址。
 * @param[in]     blockSize 马赛克块边长（像素，>= 2）。
 * @param[in]     side      右下角正方形区域边长（像素）。
 * @param[in]     startY    区域第一行的行索引（已在调用方按 stride 方向算好）。
 * @param[in]     startX    区域第一列的列索引。
 */
void applyMosaic(ShotImage* image, int blockSize, int side, int startY, int startX) {
    const int endY = startY + side;
    const int endX = startX + side;
    for (int blockY = startY; blockY < endY; blockY += blockSize) {
        const int blockEndY = std::min(blockY + blockSize, endY);
        for (int blockX = startX; blockX < endX; blockX += blockSize) {
            const int blockEndX = std::min(blockX + blockSize, endX);

            // 块内累加 B/G/R 与像素数；用 int64 防止 64×64 块 × 255 溢出没必要，
            // 但 int 足够（最多 64*64*255 ≈ 1e6），这里用 int 更直观。
            std::int64_t sumB = 0;
            std::int64_t sumG = 0;
            std::int64_t sumR = 0;
            for (int y = blockY; y < blockEndY; ++y) {
                std::uint8_t* row = image->data + static_cast<std::ptrdiff_t>(y) * image->stride;
                for (int x = blockX; x < blockEndX; ++x) {
                    const std::uint8_t* pixel = row + static_cast<std::ptrdiff_t>(x) * 4;
                    sumB += pixel[0];
                    sumG += pixel[1];
                    sumR += pixel[2];
                }
            }
            const std::int64_t count =
                static_cast<std::int64_t>(blockEndY - blockY) * (blockEndX - blockX);
            const auto avgB = static_cast<std::uint8_t>(sumB / count);
            const auto avgG = static_cast<std::uint8_t>(sumG / count);
            const auto avgR = static_cast<std::uint8_t>(sumR / count);

            // 第二遍只写 B/G/R，alpha 保持原值（不改变透明信息）。
            for (int y = blockY; y < blockEndY; ++y) {
                std::uint8_t* row = image->data + static_cast<std::ptrdiff_t>(y) * image->stride;
                for (int x = blockX; x < blockEndX; ++x) {
                    std::uint8_t* pixel = row + static_cast<std::ptrdiff_t>(x) * 4;
                    pixel[0] = avgB;
                    pixel[1] = avgG;
                    pixel[2] = avgR;
                }
            }
        }
    }
}

}  // namespace

MosaicProcessor::MosaicProcessor()
    : m_enabled(parseBool(kDefaultEnabled)),
      m_blockSize(parseClampedInt(kDefaultBlockSize, kMinBlockSize, kMaxBlockSize, 8)),
      m_regionPercent(
          parseClampedInt(kDefaultRegionPercent, kMinRegionPercent, kMaxRegionPercent, 33)) {}

MosaicProcessor::~MosaicProcessor() {
    stop();
}

bool MosaicProcessor::start(const ShotHostServices* host) {
    m_host = host;
    // 语言表要在宿主生成 config_list 快照之前发布；create() 拿不到服务表，
    // 这里是第一个能拿到 host 的生命周期路径。
    m_i18n = std::make_unique<shot::I18n>(host, kMosaic.id);
    if (!m_i18n->loadTables(kLangTables, std::size(kLangTables))) {
        shot::Logger(host).warn("[processor_mosaic] 语言表解析失败，配置项文案回退为 key");
    }
    shot::Logger(host).info("[processor_mosaic] 右下角马赛克处理器就绪（块大小 2~64）");
    return true;
}

void MosaicProcessor::stop() {
    m_i18n.reset();
}

std::int32_t MosaicProcessor::process(ShotImage* image) {
    // ---- 参数校验：任何不认识的形状都返回 1，宿主只记 warn、不中断流水线 ----
    if (image == nullptr || image->data == nullptr) {
        return 1;
    }
    if (image->width < 1 || image->height < 1) {
        return 1;
    }
    // 老宿主的 ShotImage 可能没有 pixel_format 字段：先 SHOT_HAS_FIELD 再读。
    if (!SHOT_HAS_FIELD(image, ShotImage, pixel_format) ||
        image->pixel_format != SHOT_PIXEL_FORMAT_BGRA8) {
        return 1;
    }
    if (image->channels != 4) {
        return 1;
    }
    const std::int32_t rowBytes = image->width * 4;
    const std::int32_t absStride = image->stride < 0 ? -image->stride : image->stride;
    // 每行有效字节是 width*4：stride 绝对值比它小说明行与行重叠，不敢写。
    if (absStride < rowBytes) {
        return 1;
    }

    const Settings settings = settingsSnapshot();
    if (!settings.enabled) {
        return 0;  // 关闭：什么都不改，仍算处理成功
    }

    // 区域边长按短边百分比取，至少 1 像素、最多短边本身；块大小不能超过区域。
    const std::int32_t shortSide = std::min(image->width, image->height);
    const std::int32_t side = std::max<std::int32_t>(
        1, static_cast<std::int32_t>(
               static_cast<std::int64_t>(shortSide) * settings.regionPercent / 100));
    const int blockSize = std::max(2, std::min(settings.blockSize, static_cast<int>(side)));

    // 右下角在视觉坐标里锚定；stride 为负时行 0 是图像底部（见文件头注释）。
    const std::int32_t startX = image->width - side;
    const std::int32_t startY =
        image->stride >= 0 ? image->height - side : 0;
    applyMosaic(image, blockSize, static_cast<int>(side),
                static_cast<int>(startY), static_cast<int>(startX));
    return 0;
}

MosaicProcessor::Settings MosaicProcessor::settingsSnapshot() const {
    std::lock_guard<std::mutex> lock(m_configMutex);
    Settings settings;
    settings.enabled = m_enabled;
    settings.blockSize = m_blockSize;
    settings.regionPercent = m_regionPercent;
    return settings;
}

std::uint32_t MosaicProcessor::configCount() const noexcept {
    return static_cast<std::uint32_t>(std::size(kConfig));
}

std::int32_t MosaicProcessor::configDesc(std::uint32_t index, ShotConfigDesc* out) const {
    if (index >= std::size(kConfig)) {
        return 1;
    }
    return copyDesc(&kConfig[index], out);
}

std::int32_t MosaicProcessor::getConfig(const char* key, char* buf, std::uint32_t bufSize) const {
    if (key == nullptr) {
        return -1;
    }
    std::lock_guard<std::mutex> lock(m_configMutex);
    if (std::strcmp(key, kKeyEnabled) == 0) {
        return copyValue(m_enabled ? "1" : "0", buf, bufSize);
    }
    if (std::strcmp(key, kKeyBlockSize) == 0) {
        return copyValue(std::to_string(m_blockSize).c_str(), buf, bufSize);
    }
    if (std::strcmp(key, kKeyRegionPercent) == 0) {
        return copyValue(std::to_string(m_regionPercent).c_str(), buf, bufSize);
    }
    return -1;  // 不认识的 key：安全忽略
}

std::int32_t MosaicProcessor::setConfig(const char* key, const char* value) {
    if (key == nullptr || value == nullptr) {
        return -1;
    }
    std::lock_guard<std::mutex> lock(m_configMutex);
    if (std::strcmp(key, kKeyEnabled) == 0) {
        m_enabled = parseBool(value);
        return 0;
    }
    if (std::strcmp(key, kKeyBlockSize) == 0) {
        m_blockSize = parseClampedInt(value, kMinBlockSize, kMaxBlockSize, m_blockSize);
        return 0;
    }
    if (std::strcmp(key, kKeyRegionPercent) == 0) {
        m_regionPercent = parseClampedInt(value, kMinRegionPercent, kMaxRegionPercent,
                                          m_regionPercent);
        return 0;
    }
    return -1;
}

}  // namespace processor_mosaic
