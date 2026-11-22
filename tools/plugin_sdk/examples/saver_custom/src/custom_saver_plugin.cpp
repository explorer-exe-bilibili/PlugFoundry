// 自定义保存示例实现：BGRA8 → PNG，目录与文件名模板来自配置项。
//
// 编码用 SDK 内置的 stb_image_write（third_party/include，header-only）：
//   · *_to_func 接口把编码结果写回调，本文件回调给 std::ofstream；
//   · 这样完全绕开 stb 的 from-file 接口（Windows 上它走 fopen + ANSI 代码页，
//     非 ASCII 目录会失败），路径统一用 std::filesystem / ofstream 处理。
//
// 必做转换：ShotImage 是 BGRA8，而 PNG 的内存顺序是 RGBA，所以先按行把像素拷进
// 一块连续缓冲（顺便把负 stride / 行尾填充抹平），再交给 stb。
//
// 返回码遵循 include/plugin_api/image_saver.h：
//   0 = 已落盘；1 = 参数/图像格式非法；2 = path 缓冲不足；3 = 保存失败。
//
// label / tooltip 写的是语言表 key，不是中文：设置页按
// display(owner, key) = i18n_list[(owner, key)] ?? key 解析，文案本体在 kLangTables。

// stb_image_write 内部用 sprintf（它自己的跨平台兼容写法），MSVC /W4 会报 C4996
// "sprintf 不安全"。这是 SDK 内置第三方头的已知噪音，在包含它之前关掉该弃用警告。
#if defined(_MSC_VER)
#define _CRT_SECURE_NO_WARNINGS
#endif

#include "custom_saver_plugin.h"

#include <cstddef>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

#include "plugin_entry.h"

namespace saver_custom {
namespace {

const char kKeyDirectory[] = "directory";
const char kKeyFilenamePattern[] = "filename_pattern";

// 默认值只在描述符里写一遍，构造函数也从这两个常量取，避免两处漂移。
const char kDefaultDirectory[] = "";  // 空 = 当前工作目录（宿主不保证有"图片"目录）
const char kDefaultFilenamePattern[] = "shot_{yyyy}{MM}{dd}_{HH}{mm}{ss}";

const char kLabelDirectory[] = "config.directory.label";
const char kTooltipDirectory[] = "config.directory.tooltip";
const char kLabelFilenamePattern[] = "config.filename_pattern.label";
const char kTooltipFilenamePattern[] = "config.filename_pattern.tooltip";

const ShotConfigDesc kConfig[] = {
    {
        .struct_size   = sizeof(ShotConfigDesc),
        .kind          = SHOT_CONFIG_KIND_PATH,
        .key           = kKeyDirectory,
        .label         = kLabelDirectory,
        .default_value = kDefaultDirectory,
        // PATH 借 options 声明对话框类型：空默认值时不写会被推断成"选文件"。
        .options       = "directory",
        .min           = 0.0,
        .max           = 0.0,
        .step          = 0.0,
        .tooltip       = kTooltipDirectory,
    },
    {
        .struct_size   = sizeof(ShotConfigDesc),
        .kind          = SHOT_CONFIG_KIND_STRING,
        .key           = kKeyFilenamePattern,
        .label         = kLabelFilenamePattern,
        .default_value = kDefaultFilenamePattern,
        .options       = nullptr,
        .min           = 0.0,
        .max           = 0.0,
        .step          = 0.0,
        .tooltip       = kTooltipFilenamePattern,
    },
};

// 语言表：每语言一张单行 JSON（@meta 必填）；整行会超过 120 列，所以用相邻
// raw 字面量拼接——拼出来仍然是一行合法 JSON。各语言的 key 集必须一致。
const char* const kLangTables[] = {
    R"json({"@meta":"zh-CN",)json"
    R"json("plugin.name":"自定义 PNG 保存示例",)json"
    R"json("plugin.description":"示例：按自定义目录与文件名模板把截图保存为 PNG",)json"
    R"json("config.directory.label":"保存目录",)json"
    R"json("config.directory.tooltip":"留空 = 当前工作目录；目录不存在时会自动创建",)json"
    R"json("config.filename_pattern.label":"文件名模板",)json"
    R"json("config.filename_pattern.tooltip":"支持 {yyyy} {MM} {dd} {HH} {mm} {ss}；不需要扩展名（固定 .png）")json",
    R"json({"@meta":"en-US",)json"
    R"json("plugin.name":"Custom PNG saver example",)json"
    R"json("plugin.description":"Example: saves screenshots as PNG with a custom folder )json"
    R"json("and filename template",)json"
    R"json("config.directory.label":"Output directory",)json"
    R"json("config.directory.tooltip":"Empty = current working directory; missing )json"
    R"json("directories are created automatically",)json"
    R"json("config.filename_pattern.label":"Filename template",)json"
    R"json("config.filename_pattern.tooltip":"Supports {yyyy} {MM} {dd} {HH} {mm} {ss}; )json"
    R"json("the .png extension is added automatically")json",
};

/**
 * @brief 把文字值以 UTF-8 写进调用方缓冲。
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

/** @brief UTF-8 文本 → std::filesystem::path（Windows 上必须走 u8string 才是真 UTF-8）。 */
std::filesystem::path pathFromUtf8(const std::string& text) {
#if defined(__cpp_char8_t)
    return std::filesystem::path(
        std::u8string(reinterpret_cast<const char8_t*>(text.data()), text.size()));
#else
    return std::filesystem::path(text);
#endif
}

/** @brief std::filesystem::path → UTF-8 文本（日志与事件负载里要的是 UTF-8）。 */
std::string toUtf8(const std::filesystem::path& path) {
#if defined(__cpp_char8_t)
    const std::u8string text = path.u8string();
    return std::string(reinterpret_cast<const char*>(text.data()), text.size());
#else
    return path.u8string();
#endif
}

/** @brief 当前本地时间（localtime_s / localtime_r 都是线程安全版本）。 */
std::tm localNow() {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#if defined(_WIN32)
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    return local;
}

/**
 * @brief 把模板里的所有 {token} 展开成本地时间。
 *
 * 未知记号原样保留：用户可以用它们当分隔符，拼错了也能一眼看出来。
 *
 * @param[in] pattern 文件名模板（不含扩展名）。
 * @param[in] local   本地时间。
 * @return 展开后的文件名（仍不含扩展名）。
 */
std::string expandPattern(const std::string& pattern, const std::tm& local) {
    struct Token {
        const char* key;   /**< 模板记号，如 "{yyyy}"。 */
        const char* format;/**< strftime 格式，如 "%Y"。 */
    };
    static const Token kTokens[] = {
        {"{yyyy}", "%Y"},
        {"{MM}", "%m"},
        {"{dd}", "%d"},
        {"{HH}", "%H"},
        {"{mm}", "%M"},
        {"{ss}", "%S"},
    };
    std::string result = pattern;
    for (const Token& token : kTokens) {
        char buffer[16] = {};
        if (std::strftime(buffer, sizeof(buffer), token.format, &local) == 0) {
            continue;
        }
        // 逐个替换所有出现：string::replace 一次只换一个位置。
        const std::string key(token.key);
        std::size_t pos = 0;
        while ((pos = result.find(key, pos)) != std::string::npos) {
            result.replace(pos, key.size(), buffer);
            pos += std::strlen(buffer);
        }
    }
    return result;
}

/**
 * @brief 校验图像能不能按 BGRA8 处理。
 * @param[in]  image 宿主给的图像。
 * @param[out] error 失败原因（中文）。
 * @return true = 可以处理；false = 参数/格式不支持。
 */
bool validateImage(const ShotImage* image, std::string& error) {
    if (image == nullptr || image->data == nullptr) {
        error = "图像或像素指针为空";
        return false;
    }
    if (image->width < 1 || image->height < 1) {
        error = "图像尺寸非法";
        return false;
    }
    if (!SHOT_HAS_FIELD(image, ShotImage, pixel_format) ||
        image->pixel_format != SHOT_PIXEL_FORMAT_BGRA8) {
        error = "像素格式不是 BGRA8";
        return false;
    }
    if (image->channels != 4) {
        error = "每像素通道数不是 4";
        return false;
    }
    const std::int32_t rowBytes = image->width * 4;
    const std::int32_t absStride = image->stride < 0 ? -image->stride : image->stride;
    if (absStride < rowBytes) {
        error = "stride 比一行像素还短";
        return false;
    }
    return true;
}

/** @brief 把 BGRA8 图像拷成连续内存的 RGBA。 */
std::vector<std::uint8_t> toRgba(const ShotImage& image) {
    const std::size_t rowPixels = static_cast<std::size_t>(image.width);
    std::vector<std::uint8_t> buffer(rowPixels * static_cast<std::size_t>(image.height) * 4);
    std::uint8_t* dstRow = buffer.data();
    for (std::int32_t y = 0; y < image.height; ++y) {
        // stride 可负（自底向上存储）：data + y*stride 仍然指向第 y 行。
        const std::uint8_t* srcRow = image.data + static_cast<std::ptrdiff_t>(y) * image.stride;
        for (std::int32_t x = 0; x < image.width; ++x) {
            const std::uint8_t* srcPixel = srcRow + static_cast<std::ptrdiff_t>(x) * 4;
            std::uint8_t* dstPixel = dstRow + static_cast<std::ptrdiff_t>(x) * 4;
            dstPixel[0] = srcPixel[2];  // R
            dstPixel[1] = srcPixel[1];  // G
            dstPixel[2] = srcPixel[0];  // B
            dstPixel[3] = srcPixel[3];  // A
        }
        dstRow += rowPixels * 4;
    }
    return buffer;
}

/** @brief stb 的写回调：把编码出来的字节追加进 std::ofstream。 */
void writeToStream(void* context, void* data, int size) {
    auto* out = static_cast<std::ofstream*>(context);
    if (out != nullptr && data != nullptr && size > 0) {
        out->write(static_cast<const char*>(data), size);
    }
}

}  // namespace

CustomSaverPlugin::CustomSaverPlugin()
    : m_directory(kDefaultDirectory), m_filenamePattern(kDefaultFilenamePattern) {}

CustomSaverPlugin::~CustomSaverPlugin() {
    stop();
}

bool CustomSaverPlugin::start(const ShotHostServices* host) {
    m_host = host;
    // 语言表要在宿主生成 config_list 快照之前发布；create() 拿不到服务表，
    // 这里是第一个能拿到 host 的生命周期路径。
    m_i18n = std::make_unique<shot::I18n>(host, kCustomSaver.id);
    if (!m_i18n->loadTables(kLangTables, std::size(kLangTables))) {
        shot::Logger(host).warn("[saver_custom] 语言表解析失败，配置项文案回退为 key");
    }
    shot::Logger(host).info("[saver_custom] 自定义 PNG 保存器就绪（目录 + 文件名模板）");
    return true;
}

void CustomSaverPlugin::stop() {
    m_i18n.reset();
}

std::int32_t CustomSaverPlugin::save(const ShotImage* image, const char* directory,
                                     const char* basename, char* path,
                                     std::uint32_t pathSize) {
    if (path == nullptr || pathSize == 0) {
        return 1;
    }
    std::string error;
    if (!validateImage(image, error)) {
        shot::Logger(m_host).warn("[saver_custom] save 已拒绝：" + error);
        return 1;
    }

    const Settings settings = settingsSnapshot();

    // 覆盖参数优先；空值视为"用插件配置 / 默认策略"（契约：NULL = 用配置）。
    std::string directoryText =
        (directory != nullptr && directory[0] != '\0') ? std::string(directory) : settings.directory;
    std::tm local = localNow();
    std::string basenameText =
        (basename != nullptr && basename[0] != '\0')
            ? std::string(basename)
            : expandPattern(settings.filenamePattern, local);
    if (basenameText.empty()) {
        basenameText = "shot";  // 用户把模板清空：给一个可用的兜底名字
    }

    std::error_code fsError;
    std::filesystem::path dirPath;
    if (directoryText.empty()) {
        dirPath = std::filesystem::current_path(fsError);
    } else {
        dirPath = pathFromUtf8(directoryText);
    }
    if (fsError) {
        shot::Logger(m_host).error("[saver_custom] 取当前目录失败：" + fsError.message());
        return 3;
    }
    std::filesystem::create_directories(dirPath, fsError);
    if (fsError) {
        shot::Logger(m_host).error("[saver_custom] 创建输出目录失败：" + fsError.message());
        return 3;
    }

    // 同名文件不覆盖：依次尝试 name_1、name_2……最多 1000 次，避免误删已有截图。
    std::filesystem::path filePath = dirPath / (basenameText + ".png");
    for (int suffix = 1; std::filesystem::exists(filePath, fsError) && suffix < 1000; ++suffix) {
        filePath = dirPath / (basenameText + "_" + std::to_string(suffix) + ".png");
    }
    if (std::filesystem::exists(filePath, fsError)) {
        shot::Logger(m_host).error("[saver_custom] 同名文件过多，放弃保存：" + toUtf8(filePath));
        return 3;
    }

    if (!encodePng(*image, toUtf8(filePath), error)) {
        shot::Logger(m_host).error("[saver_custom] 保存失败：" + error);
        return 3;
    }

    // path 缓冲不足时返回 2（不要截断路径）：宿主据此知道该给更大的缓冲。
    const std::string finalPath = toUtf8(filePath);
    if (finalPath.size() + 1 > pathSize) {
        shot::Logger(m_host).warn("[saver_custom] 回写路径失败：缓冲不足");
        return 2;
    }
    std::memcpy(path, finalPath.c_str(), finalPath.size() + 1);
    shot::Logger(m_host).info("[saver_custom] 已保存：" + finalPath);
    return 0;
}

CustomSaverPlugin::Settings CustomSaverPlugin::settingsSnapshot() const {
    std::lock_guard<std::mutex> lock(m_configMutex);
    Settings settings;
    settings.directory = m_directory;
    settings.filenamePattern = m_filenamePattern;
    return settings;
}

bool CustomSaverPlugin::encodePng(const ShotImage& image, const std::string& filePath,
                                  std::string& error) const {
    // 总开关放在 encode 里的最后一步：前面所有校验失败都在写文件之前返回。
    // 用 ofstream + 回调写文件：MSVC 的 ofstream 直接接受宽字符路径，非 ASCII 目录没问题。
    std::ofstream out(pathFromUtf8(filePath), std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        error = "无法打开输出文件（目录不可写？）";
        return false;
    }
    std::vector<std::uint8_t> rgba = toRgba(image);
    const int written = stbi_write_png_to_func(&writeToStream, &out, image.width, image.height, 4,
                                               rgba.data(), image.width * 4);
    out.flush();
    if (written == 0 || !out.good()) {
        error = "stb 编码或写盘失败";
        return false;
    }
    return true;
}

std::uint32_t CustomSaverPlugin::configCount() const noexcept {
    return static_cast<std::uint32_t>(std::size(kConfig));
}

std::int32_t CustomSaverPlugin::configDesc(std::uint32_t index, ShotConfigDesc* out) const {
    if (index >= std::size(kConfig)) {
        return 1;
    }
    return copyDesc(&kConfig[index], out);
}

std::int32_t CustomSaverPlugin::getConfig(const char* key, char* buf,
                                          std::uint32_t bufSize) const {
    if (key == nullptr) {
        return -1;
    }
    std::lock_guard<std::mutex> lock(m_configMutex);
    if (std::strcmp(key, kKeyDirectory) == 0) {
        return copyValue(m_directory.c_str(), buf, bufSize);
    }
    if (std::strcmp(key, kKeyFilenamePattern) == 0) {
        return copyValue(m_filenamePattern.c_str(), buf, bufSize);
    }
    return -1;  // 不认识的 key：安全忽略
}

std::int32_t CustomSaverPlugin::setConfig(const char* key, const char* value) {
    if (key == nullptr || value == nullptr) {
        return -1;
    }
    std::lock_guard<std::mutex> lock(m_configMutex);
    if (std::strcmp(key, kKeyDirectory) == 0) {
        m_directory = value;
        return 0;
    }
    if (std::strcmp(key, kKeyFilenamePattern) == 0) {
        m_filenamePattern = value;
        return 0;
    }
    return -1;
}

}  // namespace saver_custom
