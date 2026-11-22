// ============================================================================
//  image_ops.cpp —— 需要解码/字体/区域统计的图像算法
//
//  负责 ScriptImage 的四个算法成员：drawImage（stb_image 解码 + 双线性缩放）、
//  drawText（stb_truetype 光栅化系统字体）、mosaic（块平均）、blur（分离式盒式
//  模糊）。像素原语与格式/stride/越界校验在 script_image.cpp，本文件一律通过
//  getPixel / setPixel 读写像素，不碰原始字节——校验规则只有一份实现。
//
//  为什么成员函数定义在这里：include/script_image.h 是冻结的契约头，内部辅助
//  不落头文件；C++ 允许成员函数定义在任意 TU，于是按"像素原语 / 算法"把实现
//  拆到两个 .cpp，不需要新增内部头（本插件的写作用域只有这几个源文件）。
//
//  v1 范围：只做像素级效果（BGRA8、直通 alpha；缩放/裁剪/换色域是 saver 或其它
//  processor 的职责）。透明图上的 drawImage/blur 是近似处理：alpha 当普通通道
//  参与插值/平均、不做预乘——截图流水线里的目标图像本来就不透明。
//
//  本文件同时是 stb_image / stb_truetype 的唯一实现 TU（IMPLEMENTATION 宏只能
//  展开一次）。图片解码走"自己读文件 → stbi_load_from_memory"：stb 的按文件名
//  接口在 Windows 上把路径当 ANSI，中文路径会失败，与本仓库 image_saver 一致。
// ============================================================================

#include "script_image.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

// stb 是 header-only 第三方库，/W4 下它自己有转换/未引用告警；只在包含它的
// 范围内屏蔽，本插件自己的代码仍按 /W4 保持干净（与 image_saver 同一做法）。
// STBI_NO_STDIO：只用 stbi_load_from_memory，不需要 stb 的 fopen 接口，顺便
// 避开 MSVC 对 CRT 调用的 C4996。
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4100 4244 4245 4267 4305 4324 4456 4457 4505 4701 4702 4706 4996)
#endif
#define STBI_NO_STDIO
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"
#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

namespace script_host {
namespace {

// ---------------------------------------------------------------------------
//  常量
// ---------------------------------------------------------------------------

/** @brief stb 解码/字体的像素格式：我们要 stb 统一输出 RGBA 四通道。 */
constexpr int kRgbaChannels = 4;

/**
 * @brief drawImage 接受的最大文件字节数。
 *
 * 8K 截图的 PNG 也只有几十 MB；再大基本是脚本传错了路径或者把别的文件当图片，
 * 与其让 stb 吃进去、不如在读文件时就给明确错误（读整个文件本来就要占内存）。
 */
constexpr std::uintmax_t kMaxImageFileBytes = 128u * 1024u * 1024u;

/** @brief 字号上限：2048px 的 CJK 字形缓冲约 4MB，截图场景再大没有意义。 */
constexpr int kMaxFontSize = 2048;

/** @brief 双线性采样的权重分母：0..256 的整数权重，避免浮点采样点漂移。 */
constexpr std::uint32_t kBilinearWeight = 256u;

// ---------------------------------------------------------------------------
//  路径：UTF-8 <-> filesystem::path
//
//  Windows 上 std::filesystem::path 的窄字符串构造按 ANSI 解释，中文路径必须
//  走 u8string（内部转宽字符）；两个方向各包一个函数，日志/错误信息里也用它。
// ---------------------------------------------------------------------------

/** @brief UTF-8 字节 → filesystem::path。 */
std::filesystem::path fromUtf8Path(const std::string& utf8) {
    if (utf8.empty()) {
        return {};
    }
    const std::u8string text(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size());
    return std::filesystem::path(text);
}

/** @brief filesystem::path → UTF-8 字节。 */
std::string toUtf8Path(const std::filesystem::path& path) {
    const std::u8string utf8 = path.u8string();
    return std::string(reinterpret_cast<const char*>(utf8.data()), utf8.size());
}

/**
 * @brief 按 UTF-8 路径读整个文件到内存。
 *
 * 读整个文件而不是流式喂 stb：stbi_load_from_memory 只认连续缓冲，而解码本身
 * 也必须看到全部字节；font 缓存同理（字体文件读一次后一直活着）。
 *
 * @param[in]  path  文件路径（Windows 上支持中文路径）。
 * @param[out] bytes 读到的字节；失败时内容未定义。
 * @param[out] error 失败原因（中文，带路径）。
 * @return true = 读完；false = 打不开/为空/过大/读不完整。
 */
bool readFileBytes(const std::filesystem::path& path, std::vector<std::uint8_t>& bytes,
                   std::string& error) {
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    if (!stream.is_open()) {
        error = "无法打开文件：" + toUtf8Path(path);
        return false;
    }
    const std::streamoff size = stream.tellg();
    if (size <= 0) {
        error = "文件为空或无法读取大小：" + toUtf8Path(path);
        return false;
    }
    if (static_cast<std::uintmax_t>(size) > kMaxImageFileBytes) {
        error = "文件过大（上限 " + std::to_string(kMaxImageFileBytes / (1024u * 1024u)) +
                " MiB）：" + toUtf8Path(path);
        return false;
    }
    bytes.resize(static_cast<std::size_t>(size));
    stream.seekg(0, std::ios::beg);
    stream.read(reinterpret_cast<char*>(bytes.data()),
                static_cast<std::streamsize>(size));
    if (stream.gcount() != static_cast<std::streamsize>(size)) {
        error = "文件读取不完整：" + toUtf8Path(path);
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
//  ARGB 值与 alpha 合成（与 script_image.cpp 的 blendPixel 同一公式）
// ---------------------------------------------------------------------------

/** @brief 四通道打包成 0xAARRGGBB。 */
std::uint32_t makeArgb(std::uint32_t alpha, std::uint32_t red, std::uint32_t green,
                       std::uint32_t blue) {
    return ((alpha & 0xFFu) << 24) | ((red & 0xFFu) << 16) | ((green & 0xFFu) << 8) |
           (blue & 0xFFu);
}

/**
 * @brief 直通 alpha 的 source-over 合成（ARGB 值版本）。
 *
 * 公式与 script_image.cpp 的 blendPixel 完全一致：out_a = sa + da*(1-sa)，
 * out_c = (sc*sa + dc*da*(1-sa)) / out_a。两处各写一份是因为调用面不同
 * （这里只拿到 getPixel/setPixel 的值，那边拿到的是原始 BGRA 字节），
 * 改公式时两个文件必须一起改。
 */
std::uint32_t blendArgb(std::uint32_t dest, std::uint32_t source) {
    const std::uint32_t sourceAlpha = source >> 24;
    if (sourceAlpha == 0) {
        return dest;
    }
    if (sourceAlpha == 255) {
        return source;
    }
    const std::uint32_t destAlpha = dest >> 24;
    const std::uint32_t outAlpha =
        sourceAlpha + destAlpha * (255u - sourceAlpha) / 255u;
    if (outAlpha == 0) {
        return 0;
    }
    // 分子最大 2 * 255^3 ≈ 3.3e7，uint32 装得下；分母 255 * outAlpha。
    const auto mix = [sourceAlpha, destAlpha, outAlpha](std::uint32_t sourceChannel,
                                                        std::uint32_t destChannel) {
        return (sourceChannel * sourceAlpha * 255u +
                destChannel * destAlpha * (255u - sourceAlpha)) /
               (255u * outAlpha);
    };
    return makeArgb(outAlpha, mix((source >> 16) & 0xFFu, (dest >> 16) & 0xFFu),
                    mix((source >> 8) & 0xFFu, (dest >> 8) & 0xFFu),
                    mix(source & 0xFFu, dest & 0xFFu));
}

/** @brief 通道累加（马赛克/模糊的求和；顺序 A、R、G、B）。 */
void addArgb(std::uint32_t sums[4], std::uint32_t argb) {
    sums[0] += (argb >> 24) & 0xFFu;
    sums[1] += (argb >> 16) & 0xFFu;
    sums[2] += (argb >> 8) & 0xFFu;
    sums[3] += argb & 0xFFu;
}

/** @brief 通道累减（模糊的滑动窗口移出用；调用方保证窗口非空）。 */
void subtractArgb(std::uint32_t sums[4], std::uint32_t argb) {
    sums[0] -= (argb >> 24) & 0xFFu;
    sums[1] -= (argb >> 16) & 0xFFu;
    sums[2] -= (argb >> 8) & 0xFFu;
    sums[3] -= argb & 0xFFu;
}

/** @brief 通道和 / 像素数 → 平均 ARGB（四舍五入）。 */
std::uint32_t averageArgb(const std::uint32_t sums[4], std::uint32_t count) {
    const std::uint32_t half = count / 2;
    return makeArgb((sums[0] + half) / count, (sums[1] + half) / count,
                    (sums[2] + half) / count, (sums[3] + half) / count);
}

// ---------------------------------------------------------------------------
//  公共校验辅助
// ---------------------------------------------------------------------------

/**
 * @brief 借一次像素访问完成整图校验。
 *
 * 格式（BGRA8 / pixel_format）、data 非空、尺寸、stride 的校验只在
 * script_image.cpp 的 validateImage 里实现一份；算法侧不需要也不应该再写一套
 * 字节级检查——getPixel(0, 0) 失败就代表整张图不可用，错误信息原样带出去。
 */
bool ensureImageUsable(const ScriptImage& image, std::string& error) {
    std::uint32_t probe = 0;
    return image.getPixel(0, 0, probe, error);
}

/**
 * @brief 区域参数校验：宽高为正且整块落在图像内。
 *
 * 与 ScriptImage 的越界语义一致：越界返回 false + error，不做静默裁剪——
 * 脚本算错坐标时应该看到明确错误，而不是把效果画到别的位置。
 *
 * @param[in]  image 目标图像（用其 width/height）。
 * @param[in]  x,y,w,h 区域（图像内像素坐标）。
 * @param[in]  name  区域名（"叠加"/"马赛克"/"模糊"），只用于错误信息。
 * @param[out] error 失败原因。
 */
bool checkRegion(const ScriptImage& image, int x, int y, int w, int h, const char* name,
                 std::string& error) {
    if (w <= 0 || h <= 0) {
        error = std::string(name) + "区域宽高必须 >= 1（实际 " + std::to_string(w) + "x" +
                std::to_string(h) + "）";
        return false;
    }
    // 用 int64 算 x+w：脚本可能传很大的值，int 加法溢出会骗过检查。
    if (x < 0 || y < 0 || static_cast<std::int64_t>(x) + w > image.width() ||
        static_cast<std::int64_t>(y) + h > image.height()) {
        error = std::string(name) + "区域 (" + std::to_string(x) + ", " +
                std::to_string(y) + ", " + std::to_string(w) + "x" + std::to_string(h) +
                ") 超出图像 " + std::to_string(image.width()) + "x" +
                std::to_string(image.height());
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
//  UTF-8 解码
// ---------------------------------------------------------------------------

/** @brief 非法 UTF-8 字节统一替换成 U+FFFD，保证循环一定前进、绝不越界。 */
constexpr std::uint32_t kReplacementCodepoint = 0xFFFDu;

/**
 * @brief 从 UTF-8 文本里解一个码点。
 *
 * 只处理标准 UTF-8（1~4 字节）：拒绝超长编码、代理区码点与 > U+10FFFF 的值，
 * 遇到非法序列按 U+FFFD 处理并只前进 1 字节。这样 drawText 永远能往前走，
 * 坏字节最多画不出字，不会死循环。
 *
 * @param[in]     text  UTF-8 文本。
 * @param[in,out] index 当前字节下标；成功时前进到下一个码点。
 * @return 解出的码点；非法序列返回 U+FFFD。
 */
std::uint32_t nextCodepoint(const std::string& text, std::size_t& index) {
    const auto byteAt = [&text](std::size_t offset) {
        return static_cast<std::uint32_t>(
            static_cast<unsigned char>(text[offset]));
    };
    const auto isContinuation = [&text](std::size_t offset) {
        if (offset >= text.size()) {
            return false;
        }
        const auto value = static_cast<unsigned char>(text[offset]);
        return (value & 0xC0u) == 0x80u;
    };

    const std::uint32_t lead = byteAt(index);
    if (lead < 0x80u) {
        ++index;
        return lead;
    }
    if ((lead & 0xE0u) == 0xC0u && isContinuation(index + 1)) {
        const std::uint32_t codepoint =
            ((lead & 0x1Fu) << 6) | (byteAt(index + 1) & 0x3Fu);
        if (codepoint >= 0x80u) {
            index += 2;
            return codepoint;
        }
        ++index;
        return kReplacementCodepoint;
    }
    if ((lead & 0xF0u) == 0xE0u && isContinuation(index + 1) &&
        isContinuation(index + 2)) {
        const std::uint32_t codepoint = ((lead & 0x0Fu) << 12) |
                                        ((byteAt(index + 1) & 0x3Fu) << 6) |
                                        (byteAt(index + 2) & 0x3Fu);
        // 排除超长编码与 UTF-16 代理区（0xD800..0xDFFF 不是合法码点）。
        if (codepoint >= 0x800u && !(codepoint >= 0xD800u && codepoint <= 0xDFFFu)) {
            index += 3;
            return codepoint;
        }
        ++index;
        return kReplacementCodepoint;
    }
    if ((lead & 0xF8u) == 0xF0u && isContinuation(index + 1) &&
        isContinuation(index + 2) && isContinuation(index + 3)) {
        const std::uint32_t codepoint = ((lead & 0x07u) << 18) |
                                        ((byteAt(index + 1) & 0x3Fu) << 12) |
                                        ((byteAt(index + 2) & 0x3Fu) << 6) |
                                        (byteAt(index + 3) & 0x3Fu);
        if (codepoint >= 0x10000u && codepoint <= 0x10FFFFu) {
            index += 4;
            return codepoint;
        }
        ++index;
        return kReplacementCodepoint;
    }
    ++index;
    return kReplacementCodepoint;
}

// ---------------------------------------------------------------------------
//  系统字体：候选列表 + 进程级缓存
// ---------------------------------------------------------------------------

#if defined(_WIN32)
/**
 * @brief 读环境变量值；不存在或为空时返回空串。
 *
 * MSVC 把 getenv 标成 C4996（"不安全"），但这里只读、拿到值立刻构造 std::string，
 * 不涉及释放，用 _dupenv_s 反而多一次分配；在函数内局部屏蔽该警告。
 * 只有 Windows 候选路径用 SystemRoot（其余平台是固定路径），所以整段只在 Windows 编。
 */
std::string environmentValue(const char* name) {
#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)  // getenv：只读环境变量，无释放问题
#endif
    const char* value = std::getenv(name);
#if defined(_MSC_VER)
#pragma warning(pop)
#endif
    return value != nullptr ? std::string(value) : std::string();
}
#endif  // defined(_WIN32)

/** @brief 系统字体候选（按优先级）：先中文字体，再西文字体。 */
std::vector<std::filesystem::path> fontCandidates() {
    std::vector<std::filesystem::path> candidates;
#if defined(_WIN32)
    // msyh.ttc（微软雅黑）是 Win10/11 的默认中文字体，CJK + Latin 覆盖最全；
    // Win7 只有 msyh.ttf；之后退 Segoe UI / Arial——它们没有 CJK 字形，
    // 纯英文脚本够用，中文会按"缺字形跳过"处理（见 drawText）。
    const std::string systemRoot = environmentValue("SystemRoot");
    const std::string fontsDirectory =
        !systemRoot.empty() ? systemRoot + "\\Fonts\\" : std::string("C:\\Windows\\Fonts\\");
    candidates.push_back(fromUtf8Path(fontsDirectory + "msyh.ttc"));
    candidates.push_back(fromUtf8Path(fontsDirectory + "msyh.ttf"));
    candidates.push_back(fromUtf8Path(fontsDirectory + "simsun.ttc"));
    candidates.push_back(fromUtf8Path(fontsDirectory + "segoeui.ttf"));
    candidates.push_back(fromUtf8Path(fontsDirectory + "arial.ttf"));
#elif defined(__APPLE__)
    candidates.push_back(
        fromUtf8Path("/System/Library/Fonts/PingFang.ttc"));
    candidates.push_back(
        fromUtf8Path("/System/Library/Fonts/Supplemental/Arial.ttf"));
#else
    // Linux：Noto CJK 是发行版最常见的中文字体，DejaVu/Liberation 兜底西文。
    candidates.push_back(
        fromUtf8Path("/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc"));
    candidates.push_back(
        fromUtf8Path("/usr/share/fonts/truetype/noto/NotoSansCJK-Regular.ttc"));
    candidates.push_back(
        fromUtf8Path("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"));
    candidates.push_back(
        fromUtf8Path("/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf"));
    candidates.push_back(fromUtf8Path("/usr/share/fonts/TTF/DejaVuSans.ttf"));
#endif
    return candidates;
}

/**
 * @brief 进程级字体缓存。
 *
 * data 必须与 info 同寿命：stbtt_fontinfo 里的指针直接指进字体文件内容，
 * 所以整份文件一直留在内存里（msyh.ttc 约 20MB）。这是刻意的缓存——
 * 每次 drawText 重新读 20MB 字体会让截图流水线明显卡顿。
 */
struct FontCache {
    FontCache() = default;
    // stbtt_fontinfo 里的指针直接指进 data 缓冲：拷贝出来会指向已释放的内存，
    // 所以明确禁止拷贝/移动，缓存只在 FontCacheHolder 里原地构造一次。
    FontCache(const FontCache&) = delete;
    FontCache& operator=(const FontCache&) = delete;
    FontCache(FontCache&&) = delete;
    FontCache& operator=(FontCache&&) = delete;

    bool loaded = false;            /**< 是否成功初始化 stbtt_fontinfo */
    std::vector<std::uint8_t> data; /**< 字体文件全文；info 内部指针指向它 */
    stbtt_fontinfo info{};          /**< 初始化后只读，并发光栅化安全 */
    std::string path;               /**< 命中的字体文件（诊断用） */
    std::string attempts;           /**< 尝试过的候选路径（失败时进错误信息） */
};

/**
 * @brief 按候选顺序把第一个可用字体加载进 cache（原地填充，不产生拷贝）。
 *
 * .ttc 是字体集合：stbtt_GetFontOffsetForIndex(data, 0) 取第 0 个字体的偏移；
 * 普通 .ttf 返回 0，同一套调用兼容两者。
 *
 * @param[out] cache 调用前应为空（默认构造）；失败时 loaded == false 且
 *                   attempts 列出所有候选路径。
 */
void loadFontCache(FontCache& cache) {
    for (const std::filesystem::path& candidate : fontCandidates()) {
        if (!cache.attempts.empty()) {
            cache.attempts += "、";
        }
        cache.attempts += toUtf8Path(candidate);
        std::error_code ec;
        if (!std::filesystem::is_regular_file(candidate, ec) || ec) {
            continue;
        }
        std::vector<std::uint8_t> data;
        std::string readError;
        if (!readFileBytes(candidate, data, readError)) {
            continue;
        }
        const int offset = stbtt_GetFontOffsetForIndex(data.data(), 0);
        if (offset < 0) {
            continue;
        }
        stbtt_fontinfo info{};
        if (!stbtt_InitFont(&info, data.data(), offset)) {
            continue;
        }
        // 先接管数据再拷 info：vector 的 move 不搬堆缓冲区，info 里的指针
        // 仍然指向同一块内存（顺序反了的话指针会短暂悬空，很容易将来踩坑）。
        cache.data = std::move(data);
        cache.info = info;
        cache.path = toUtf8Path(candidate);
        cache.loaded = true;
        return;
    }
}

/**
 * @brief 字体缓存持有者：自身构造时原地加载字体。
 *
 * 不写成 "static const FontCache cache = loadFontCache();"：FontCache 禁止拷贝
 * 和移动（见上面的析构指针约束），只能原地构造，所以让 holder 的构造函数填它。
 */
struct FontCacheHolder {
    FontCacheHolder() { loadFontCache(cache); }
    FontCache cache;
};

/**
 * @brief 取进程级字体缓存（首次 drawText 时加载，之后只读）。
 *
 * 函数内 static 的初始化在 C++11 起是线程安全的，且只跑一次；初始化后
 * stbtt_fontinfo 只读，多个 worker 并发 drawText 不会互相踩。缓存活到 DLL
 * 卸载（static 析构），不是每次调用的泄漏。
 */
const FontCache& fontCache() {
    static const FontCacheHolder kHolder;
    return kHolder.cache;
}

// ---------------------------------------------------------------------------
//  双线性采样位置
// ---------------------------------------------------------------------------

/**
 * @brief 计算缩放时目标索引对应的源采样位置。
 *
 * 源坐标按像素中心对齐：src = (dst + 0.5) * srcSize / dstSize - 0.5，再夹到
 * [0, srcSize-1]。这样 1:1 缩放退化成精确拷贝、放大时不会采到图像外面。
 *
 * @param[in]  destIndex  目标索引（0 <= destIndex < destSize）。
 * @param[in]  destSize   目标边像素数（>= 1）。
 * @param[in]  sourceSize 源边像素数（>= 1）。
 * @param[out] index      源像素索引（0..sourceSize-1）。
 * @param[out] weight     取右/下邻居的权重（0..255，左/上邻居权重 256-weight）。
 */
void bilinearTap(int destIndex, int destSize, int sourceSize, int& index, int& weight) {
    const float sourcePosition =
        (static_cast<float>(destIndex) + 0.5f) * static_cast<float>(sourceSize) /
            static_cast<float>(destSize) -
        0.5f;
    const float clamped = std::clamp(sourcePosition, 0.0f,
                                     static_cast<float>(sourceSize - 1));
    index = static_cast<int>(std::floor(clamped));
    weight = static_cast<int>((clamped - static_cast<float>(index)) *
                              static_cast<float>(kBilinearWeight));
    if (weight > static_cast<int>(kBilinearWeight) - 1) {
        weight = static_cast<int>(kBilinearWeight) - 1;
    }
}

/** @brief stb 的解码缓冲必须用 stbi_image_free 释放（stb 内部 malloc）。 */
struct StbImageDeleter {
    void operator()(unsigned char* pixels) const { stbi_image_free(pixels); }
};

}  // namespace

// ---------------------------------------------------------------------------
//  drawImage：PNG/JPEG 解码 + 双线性缩放到 (x, y, w, h)
// ---------------------------------------------------------------------------

bool ScriptImage::drawImage(const std::string& path, int x, int y, int w, int h,
                            std::string& error) {
    error.clear();
    if (!ensureImageUsable(*this, error)) {
        return false;
    }
    if (path.empty()) {
        error = "图片路径为空";
        return false;
    }

    // 先自己读文件：stb 的按文件名接口在 Windows 上按 ANSI 打开，中文路径会失败。
    std::vector<std::uint8_t> fileBytes;
    if (!readFileBytes(fromUtf8Path(path), fileBytes, error)) {
        return false;
    }

    int sourceWidth = 0;
    int sourceHeight = 0;
    int sourceChannels = 0;
    // 要 4 通道：stb 会把灰度/JPEG 统一扩成 RGBA（没有 alpha 的格式补 255），
    // 后面的采样就不用按源格式分支了。
    unsigned char* decoded = stbi_load_from_memory(
        fileBytes.data(), static_cast<int>(fileBytes.size()), &sourceWidth,
        &sourceHeight, &sourceChannels, kRgbaChannels);
    if (decoded == nullptr) {
        const char* reason = stbi_failure_reason();
        error = "图片解码失败（只支持 stb_image 能识别的格式，如 PNG/JPEG）：" + path +
                "（" + (reason != nullptr ? std::string(reason) : std::string("未知原因")) +
                "）";
        return false;
    }
    // 后面有多条失败路径（尺寸非法、越界），统一用 RAII 释放，避免漏掉哪条分支。
    const std::unique_ptr<unsigned char, StbImageDeleter> pixels(decoded);

    // w/h <= 0 用原尺寸；只给了一边时按源图宽高比补另一边（脚本贴 logo 最常用）。
    int destWidth = w;
    int destHeight = h;
    if (destWidth <= 0 && destHeight <= 0) {
        destWidth = sourceWidth;
        destHeight = sourceHeight;
    } else if (destWidth <= 0) {
        destWidth = static_cast<int>(std::max<std::int64_t>(
            1, (static_cast<std::int64_t>(sourceWidth) * destHeight +
                sourceHeight / 2) /
                   sourceHeight));
    } else if (destHeight <= 0) {
        destHeight = static_cast<int>(std::max<std::int64_t>(
            1, (static_cast<std::int64_t>(sourceHeight) * destWidth +
                sourceWidth / 2) /
                   sourceWidth));
    }
    if (!checkRegion(*this, x, y, destWidth, destHeight, "叠加", error)) {
        return false;
    }

    for (int destRow = 0; destRow < destHeight; ++destRow) {
        int sourceY0 = 0;
        int weightY = 0;
        bilinearTap(destRow, destHeight, sourceHeight, sourceY0, weightY);
        const int sourceY1 = std::min(sourceY0 + 1, sourceHeight - 1);
        const std::uint32_t weightTop =
            static_cast<std::uint32_t>(kBilinearWeight - static_cast<std::uint32_t>(weightY));
        const std::uint32_t weightBottom = static_cast<std::uint32_t>(weightY);
        for (int destCol = 0; destCol < destWidth; ++destCol) {
            int sourceX0 = 0;
            int weightX = 0;
            bilinearTap(destCol, destWidth, sourceWidth, sourceX0, weightX);
            const int sourceX1 = std::min(sourceX0 + 1, sourceWidth - 1);
            const std::uint32_t weightLeft =
                static_cast<std::uint32_t>(kBilinearWeight -
                                           static_cast<std::uint32_t>(weightX));
            const std::uint32_t weightRight = static_cast<std::uint32_t>(weightX);

            const auto* rowTop =
                pixels.get() + static_cast<std::size_t>(sourceY0) *
                                   static_cast<std::size_t>(sourceWidth) * kRgbaChannels;
            const auto* rowBottom =
                pixels.get() + static_cast<std::size_t>(sourceY1) *
                                   static_cast<std::size_t>(sourceWidth) * kRgbaChannels;
            const std::uint8_t* pixel00 =
                rowTop + static_cast<std::size_t>(sourceX0) * kRgbaChannels;
            const std::uint8_t* pixel10 =
                rowTop + static_cast<std::size_t>(sourceX1) * kRgbaChannels;
            const std::uint8_t* pixel01 =
                rowBottom + static_cast<std::size_t>(sourceX0) * kRgbaChannels;
            const std::uint8_t* pixel11 =
                rowBottom + static_cast<std::size_t>(sourceX1) * kRgbaChannels;

            // 四个角的权重：w00/w10/w01/w11，和恒为 256*256；加 32768 做四舍五入。
            const std::uint32_t cornerWeights[4] = {
                weightLeft * weightTop, weightRight * weightTop,
                weightLeft * weightBottom, weightRight * weightBottom};
            const auto sampleChannel = [&cornerWeights, pixel00, pixel10, pixel01,
                                        pixel11](int offset) {
                const std::uint32_t sum =
                    static_cast<std::uint32_t>(pixel00[offset]) * cornerWeights[0] +
                    static_cast<std::uint32_t>(pixel10[offset]) * cornerWeights[1] +
                    static_cast<std::uint32_t>(pixel01[offset]) * cornerWeights[2] +
                    static_cast<std::uint32_t>(pixel11[offset]) * cornerWeights[3];
                return (sum + 32768u) >> 16;
            };
            const std::uint32_t sourceAlpha = sampleChannel(3);
            if (sourceAlpha == 0) {
                continue;  // 全透明像素：目标保持原样
            }
            const std::uint32_t sourceArgb =
                makeArgb(sourceAlpha, sampleChannel(0), sampleChannel(1),
                         sampleChannel(2));
            std::uint32_t destArgb = 0;
            if (!getPixel(x + destCol, y + destRow, destArgb, error)) {
                return false;
            }
            if (!setPixel(x + destCol, y + destRow, blendArgb(destArgb, sourceArgb),
                          error)) {
                return false;
            }
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
//  drawText：stb_truetype 光栅化系统字体
// ---------------------------------------------------------------------------

bool ScriptImage::drawText(int x, int y, const std::string& utf8Text, std::uint32_t argb,
                           int fontSize, std::string& error) {
    error.clear();
    if (!ensureImageUsable(*this, error)) {
        return false;
    }
    if (fontSize < 1 || fontSize > kMaxFontSize) {
        error = "字号必须在 1.." + std::to_string(kMaxFontSize) + " 之间（实际 " +
                std::to_string(fontSize) + "）";
        return false;
    }
    if (utf8Text.empty()) {
        error = "文本为空";
        return false;
    }
    if (x < 0 || y < 0 || x >= width() || y >= height()) {
        error = "文本起点 (" + std::to_string(x) + ", " + std::to_string(y) +
                ") 超出图像 " + std::to_string(width()) + "x" +
                std::to_string(height());
        return false;
    }

    const FontCache& font = fontCache();
    if (!font.loaded) {
        error = "找不到可用的系统字体，已尝试：" + font.attempts;
        return false;
    }
    const stbtt_fontinfo& info = font.info;

    // 字号按"像素高"理解：ScaleForPixelHeight 让 ascent-descent 正好等于 fontSize。
    const float scale = stbtt_ScaleForPixelHeight(&info, static_cast<float>(fontSize));
    int ascent = 0;
    int descent = 0;
    int lineGap = 0;
    stbtt_GetFontVMetrics(&info, &ascent, &descent, &lineGap);
    const int lineHeight =
        std::max({1, fontSize,
                  static_cast<int>(std::ceil(static_cast<float>(ascent - descent + lineGap) *
                                             scale))});

    // 传进来的 (x, y) 是文本第一行的左上角；stb 的光栅化以基线为基准，
    // 所以第一行基线 = y + ascent*scale（ascent 为正、descent 为负，两者之差是字面上沿到字面下沿）。
    int baseline = y + static_cast<int>(std::lround(static_cast<float>(ascent) * scale));
    float penX = static_cast<float>(x);
    std::uint32_t previousCodepoint = 0;
    bool hasPrevious = false;

    // 制表符按 4 个空格宽处理：脚本里写缩进对齐时不用自己算像素。
    int spaceAdvance = 0;
    const int spaceGlyph = stbtt_FindGlyphIndex(&info, ' ');
    if (spaceGlyph != 0) {
        stbtt_GetGlyphHMetrics(&info, spaceGlyph, &spaceAdvance, nullptr);
    }

    std::vector<unsigned char> glyphBitmap;  // 复用以减少逐字重分配
    std::size_t index = 0;
    while (index < utf8Text.size()) {
        const std::uint32_t codepoint = nextCodepoint(utf8Text, index);
        if (codepoint == '\n') {
            penX = static_cast<float>(x);
            baseline += lineHeight;
            hasPrevious = false;
            continue;
        }
        if (codepoint == '\r') {
            continue;
        }
        if (codepoint == '\t') {
            penX += static_cast<float>(spaceAdvance) * scale * 4.0f;
            hasPrevious = false;
            continue;
        }

        const int glyphIndex = stbtt_FindGlyphIndex(&info, static_cast<int>(codepoint));
        if (glyphIndex == 0) {
            // 字体没有这个字形（例如用 Segoe UI 画中文）：跳过，不画豆腐块。
            // 想画 CJK 就把 msyh.ttc / Noto CJK 放在候选最前面（本文件已如此）。
            continue;
        }
        // 字偶距（kerning）：只对同一行相邻字符生效，换行/制表符后重置。
        const float kern =
            hasPrevious
                ? static_cast<float>(stbtt_GetCodepointKernAdvance(
                      &info, static_cast<int>(previousCodepoint),
                      static_cast<int>(codepoint))) *
                      scale
                : 0.0f;
        const float originX = penX + kern;

        int glyphX0 = 0;
        int glyphY0 = 0;
        int glyphX1 = 0;
        int glyphY1 = 0;
        stbtt_GetGlyphBitmapBox(&info, glyphIndex, scale, scale, &glyphX0, &glyphY0,
                                &glyphX1, &glyphY1);
        const int glyphWidth = glyphX1 - glyphX0;
        const int glyphHeight = glyphY1 - glyphY0;
        if (glyphWidth > 0 && glyphHeight > 0) {
            glyphBitmap.assign(static_cast<std::size_t>(glyphWidth) *
                                   static_cast<std::size_t>(glyphHeight),
                               0);
            stbtt_MakeGlyphBitmap(&info, glyphBitmap.data(), glyphWidth, glyphHeight,
                                  glyphWidth, scale, scale, glyphIndex);
            const int drawX = static_cast<int>(std::lround(originX)) + glyphX0;
            const int drawY = baseline + glyphY0;
            const std::uint32_t colorAlpha = (argb >> 24) & 0xFFu;
            const std::uint32_t colorRgb = argb & 0x00FFFFFFu;
            for (int row = 0; row < glyphHeight; ++row) {
                const int pixelY = drawY + row;
                if (pixelY < 0 || pixelY >= height()) {
                    continue;  // 字形可能有一部分在图像外：逐像素裁剪，不整体失败
                }
                for (int col = 0; col < glyphWidth; ++col) {
                    const int pixelX = drawX + col;
                    if (pixelX < 0 || pixelX >= width()) {
                        continue;
                    }
                    const std::uint32_t coverage =
                        glyphBitmap[static_cast<std::size_t>(row) *
                                        static_cast<std::size_t>(glyphWidth) +
                                    static_cast<std::size_t>(col)];
                    if (coverage == 0) {
                        continue;
                    }
                    // 字形的 8 位覆盖率当透明度，再乘脚本给的颜色 alpha；四舍五入。
                    const std::uint32_t alpha =
                        (colorAlpha * coverage + 127u) / 255u;
                    if (alpha == 0) {
                        continue;
                    }
                    std::uint32_t destArgb = 0;
                    if (!getPixel(pixelX, pixelY, destArgb, error)) {
                        return false;
                    }
                    const std::uint32_t sourceArgb =
                        (alpha << 24) | colorRgb;
                    if (!setPixel(pixelX, pixelY, blendArgb(destArgb, sourceArgb),
                                  error)) {
                        return false;
                    }
                }
            }
        }

        int advanceWidth = 0;
        stbtt_GetGlyphHMetrics(&info, glyphIndex, &advanceWidth, nullptr);
        penX = originX + static_cast<float>(advanceWidth) * scale;
        previousCodepoint = codepoint;
        hasPrevious = true;
    }
    return true;
}

// ---------------------------------------------------------------------------
//  mosaic：块平均
// ---------------------------------------------------------------------------

bool ScriptImage::mosaic(int x, int y, int w, int h, int block, std::string& error) {
    error.clear();
    if (!ensureImageUsable(*this, error)) {
        return false;
    }
    if (block < 2) {
        error = "马赛克块边长必须 >= 2（实际 " + std::to_string(block) + "）";
        return false;
    }
    if (!checkRegion(*this, x, y, w, h, "马赛克", error)) {
        return false;
    }
    // 块边长夹到区域尺寸：脚本传 1000 时按"整块区域一个颜色"处理，
    // 同时保证 blockY += blockSize 不会溢出、循环一定前进。
    const int blockSize = std::min(block, std::max(w, h));
    for (int blockY = y; blockY < y + h; blockY += blockSize) {
        const int blockHeight = std::min(blockSize, y + h - blockY);
        for (int blockX = x; blockX < x + w; blockX += blockSize) {
            const int blockWidth = std::min(blockSize, x + w - blockX);
            std::uint32_t sums[4] = {0, 0, 0, 0};
            for (int row = 0; row < blockHeight; ++row) {
                for (int col = 0; col < blockWidth; ++col) {
                    std::uint32_t pixel = 0;
                    if (!getPixel(blockX + col, blockY + row, pixel, error)) {
                        return false;
                    }
                    addArgb(sums, pixel);
                }
            }
            const std::uint32_t count =
                static_cast<std::uint32_t>(blockWidth) *
                static_cast<std::uint32_t>(blockHeight);
            const std::uint32_t average = averageArgb(sums, count);
            for (int row = 0; row < blockHeight; ++row) {
                for (int col = 0; col < blockWidth; ++col) {
                    if (!setPixel(blockX + col, blockY + row, average, error)) {
                        return false;
                    }
                }
            }
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
//  blur：分离式盒式模糊
// ---------------------------------------------------------------------------

bool ScriptImage::blur(int x, int y, int w, int h, int radius, std::string& error) {
    error.clear();
    if (!ensureImageUsable(*this, error)) {
        return false;
    }
    if (radius < 1 || radius > 32) {
        error = "模糊半径必须在 1..32 之间（实际 " + std::to_string(radius) + "）";
        return false;
    }
    if (!checkRegion(*this, x, y, w, h, "模糊", error)) {
        return false;
    }

    // 分离式盒式模糊：先水平后垂直，两趟都是一维滑动窗口，复杂度 O(w*h)，
    // 与半径无关——直接对每个像素扫 2r+1 个邻居在 32px 半径下会慢一个数量级。
    // 窗口贴区域边时按可用像素数取平均：不越界读、也不把区域外的像素算进来。
    // alpha 和其他通道一样参与平均（截图目标本来就不透明；透明图边缘是近似处理，
    // v1 不做预乘 alpha，见 image_ops.cpp 文件头对 v1 范围的说明）。
    const std::size_t rowCount = static_cast<std::size_t>(w);
    // 两个缓冲：source 存原图（之后复用为垂直结果），horizontal 存水平模糊结果。
    std::vector<std::uint32_t> source(static_cast<std::size_t>(w) *
                                      static_cast<std::size_t>(h));
    std::vector<std::uint32_t> horizontal(source.size());

    for (int row = 0; row < h; ++row) {
        for (int col = 0; col < w; ++col) {
            if (!getPixel(x + col, y + row,
                          source[static_cast<std::size_t>(row) * rowCount +
                                 static_cast<std::size_t>(col)],
                          error)) {
                return false;
            }
        }
    }

    // 水平一趟：每行滑动窗口 [col-radius, col+radius]（夹到 [0, w-1]）。
    for (int row = 0; row < h; ++row) {
        const std::size_t rowOffset = static_cast<std::size_t>(row) * rowCount;
        std::uint32_t sums[4] = {0, 0, 0, 0};
        int windowCount = 0;
        const int initialEnd = std::min(radius, w - 1);
        for (int col = 0; col <= initialEnd; ++col) {
            addArgb(sums, source[rowOffset + static_cast<std::size_t>(col)]);
            ++windowCount;
        }
        for (int col = 0; col < w; ++col) {
            horizontal[rowOffset + static_cast<std::size_t>(col)] =
                averageArgb(sums, static_cast<std::uint32_t>(windowCount));
            const int removeIndex = col - radius;
            if (removeIndex >= 0) {
                subtractArgb(sums,
                             source[rowOffset + static_cast<std::size_t>(removeIndex)]);
                --windowCount;
            }
            const int addIndex = col + radius + 1;
            if (addIndex < w) {
                addArgb(sums, source[rowOffset + static_cast<std::size_t>(addIndex)]);
                ++windowCount;
            }
        }
    }

    // 垂直一趟：按列滑动窗口 [row-radius, row+radius]，结果写回 source（原图已不需要）。
    for (int col = 0; col < w; ++col) {
        std::uint32_t sums[4] = {0, 0, 0, 0};
        int windowCount = 0;
        const int initialEnd = std::min(radius, h - 1);
        for (int row = 0; row <= initialEnd; ++row) {
            addArgb(sums, horizontal[static_cast<std::size_t>(row) * rowCount +
                                    static_cast<std::size_t>(col)]);
            ++windowCount;
        }
        for (int row = 0; row < h; ++row) {
            source[static_cast<std::size_t>(row) * rowCount +
                   static_cast<std::size_t>(col)] =
                averageArgb(sums, static_cast<std::uint32_t>(windowCount));
            const int removeIndex = row - radius;
            if (removeIndex >= 0) {
                subtractArgb(sums,
                             horizontal[static_cast<std::size_t>(removeIndex) * rowCount +
                                        static_cast<std::size_t>(col)]);
                --windowCount;
            }
            const int addIndex = row + radius + 1;
            if (addIndex < h) {
                addArgb(sums, horizontal[static_cast<std::size_t>(addIndex) * rowCount +
                                         static_cast<std::size_t>(col)]);
                ++windowCount;
            }
        }
    }

    for (int row = 0; row < h; ++row) {
        for (int col = 0; col < w; ++col) {
            if (!setPixel(x + col, y + row,
                          source[static_cast<std::size_t>(row) * rowCount +
                                 static_cast<std::size_t>(col)],
                          error)) {
                return false;
            }
        }
    }
    return true;
}

}  // namespace script_host
