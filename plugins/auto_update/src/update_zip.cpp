// 严格 ZIP 解包适配层：ZIP/DEFLATE 解析与 CRC 校验由 vcpkg miniz 完成；
// 本文件只保留更新包必需的安全策略（路径穿越/符号链接/大小上限/布局校验）。

#include "update_zip.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <set>
#include <string>
#include <vector>

#include <miniz.h>

#include "update_paths.h"
#include "update_text.h"
#include "update_zip_paths.h"

namespace auto_update {
namespace {

constexpr std::size_t kMaxEntries = 20000;
constexpr std::uint64_t kMaxSingleFile = 256ull * 1024ull * 1024ull;
constexpr std::uint64_t kMaxTotalUncompressed = 512ull * 1024ull * 1024ull;
constexpr std::uint64_t kMaxEntryName = 4096;

/** @brief 文件句柄 RAII（_wfopen 支持中文等非 ASCII 路径）。 */
struct FileCloser {
    FILE* file = nullptr;
    ~FileCloser() {
        if (file != nullptr) {
            std::fclose(file);
        }
    }
    FileCloser() = default;
    FileCloser(const FileCloser&) = delete;
    FileCloser& operator=(const FileCloser&) = delete;
};

/** @brief mz_zip_archive RAII：构造清零，初始化成功后析构 reader_end。 */
struct ZipArchive {
    mz_zip_archive archive{};
    bool initialized = false;
    ZipArchive() { mz_zip_zero_struct(&archive); }
    ~ZipArchive() {
        if (initialized) {
            mz_zip_reader_end(&archive);
        }
    }
    ZipArchive(const ZipArchive&) = delete;
    ZipArchive& operator=(const ZipArchive&) = delete;
};

/** @brief 取 miniz 条目的完整文件名（支持超过 stat 内嵌缓冲的长路径）。 */
bool readEntryName(mz_zip_archive* archive, std::uint32_t index, std::string& name,
                   std::string& error) {
    name.clear();
    const mz_uint needed = mz_zip_reader_get_filename(archive, index, nullptr, 0);
    if (needed == 0 || needed > kMaxEntryName + 1) {
        error = "ZIP 条目文件名过长或读取失败";
        return false;
    }
    std::vector<char> buffer(static_cast<std::size_t>(needed) + 1, '\0');
    const mz_uint written =
        mz_zip_reader_get_filename(archive, index, buffer.data(), static_cast<mz_uint>(buffer.size()));
    if (written == 0) {
        error = "读取 ZIP 条目文件名失败";
        return false;
    }
    buffer.back() = '\0';
    name.assign(buffer.data(), std::strlen(buffer.data()));
    return true;
}

/** @brief 读取全部条目并做安全/大小预检；失败返回中文原因。 */
bool collectEntries(mz_zip_archive* archive, std::vector<ZipEntry>& entries, std::string& error) {
    const mz_uint count = mz_zip_reader_get_num_files(archive);
    if (count == 0) {
        error = "ZIP 不包含任何条目";
        return false;
    }
    if (count > kMaxEntries) {
        error = "ZIP 条目数超过上限（" + std::to_string(count) + " > " +
                std::to_string(kMaxEntries) + "）";
        return false;
    }
    std::uint64_t totalUncompressed = 0;
    for (mz_uint index = 0; index < count; ++index) {
        mz_zip_archive_file_stat stat{};
        if (mz_zip_reader_file_stat(archive, index, &stat) == MZ_FALSE) {
            error = std::string("读取 ZIP 条目信息失败：") + mz_zip_get_error_string(mz_zip_get_last_error(archive));
            return false;
        }
        std::string rawName;
        if (!readEntryName(archive, index, rawName, error)) {
            return false;
        }
        std::string safeName = rawName;
        for (char& c : safeName) {
            if (c == '\\') {
                c = '/';
            }
        }
        if (stat.m_is_encrypted != MZ_FALSE ||
            (stat.m_bit_flag & 0x0001u) != 0 || (stat.m_bit_flag & 0x0040u) != 0) {
            error = "不支持加密的 ZIP 条目：" + rawName;
            return false;
        }
        if (stat.m_method != 0 && stat.m_method != 8) {
            error = "不支持的 ZIP 压缩方法：" + std::to_string(stat.m_method) + "（" + rawName + "）";
            return false;
        }
        if (stat.m_is_supported == MZ_FALSE) {
            error = "ZIP 条目使用了不受支持的格式或补丁数据：" + rawName;
            return false;
        }
        // 符号链接 / 特殊文件 / Windows 重解析点：一律拒绝。
        const std::uint32_t unixMode = stat.m_external_attr >> 16;
        const std::uint32_t unixType = unixMode & 0xF000u;
        if (unixType == 0xA000u) {
            error = "ZIP 包含符号链接条目，拒绝解包：" + rawName;
            return false;
        }
        if (unixType != 0 && unixType != 0x8000u && unixType != 0x4000u) {
            error = "ZIP 包含非常规文件条目，拒绝解包：" + rawName;
            return false;
        }
        if ((stat.m_external_attr & 0x00000400u) != 0 &&
            (stat.m_version_made_by >> 8) == 0) {
            error = "ZIP 条目带 Windows 重解析点属性，拒绝解包：" + rawName;
            return false;
        }
        const bool trailingSlash = !safeName.empty() && safeName.back() == '/';
        const bool isDir = trailingSlash;
        if ((stat.m_is_directory != MZ_FALSE) != isDir) {
            error = "ZIP 条目的目录类型与名称/属性不一致：" + rawName;
            return false;
        }
        if (unixType != 0 && ((unixType == 0x4000u) != isDir || (unixType == 0x8000u) != !isDir)) {
            error = "ZIP 条目的目录类型与 Unix 属性不一致：" + rawName;
            return false;
        }
        if (!isDir) {
            if (stat.m_uncomp_size > kMaxSingleFile) {
                error = "ZIP 条目解压后过大（超过 256 MiB）：" + rawName;
                return false;
            }
            totalUncompressed += stat.m_uncomp_size;
            if (totalUncompressed > kMaxTotalUncompressed) {
                error = "ZIP 解压总大小超过上限（512 MiB）";
                return false;
            }
        }
        std::string normalized;
        if (!ZipPathRules::normalizeEntryName(safeName, isDir, normalized, error)) {
            return false;
        }
        ZipEntry entry;
        entry.rawName = safeName;
        entry.path = normalized;
        entry.index = index;
        entry.isDir = isDir;
        entry.uncompressedSize = stat.m_uncomp_size;
        entries.push_back(std::move(entry));
    }
    return true;
}

/** @brief miniz 解压回调上下文：写文件、检查取消/上限。 */
struct ExtractSink {
    std::ofstream* output = nullptr;
    const std::atomic<bool>* cancel = nullptr;
    std::uint64_t written = 0;
    std::uint64_t limit = 0;
    std::string error;
};

/** @brief miniz 写回调：返回实际写入字节数，0 表示中止。 */
std::size_t onExtract(void* opaque, mz_uint64 /*fileOfs*/, const void* buffer, std::size_t bytes) {
    auto* sink = static_cast<ExtractSink*>(opaque);
    if (sink->cancel != nullptr && sink->cancel->load(std::memory_order_relaxed)) {
        sink->error = "更新操作已取消";
        return 0;
    }
    if (sink->limit > 0 && sink->written + bytes > sink->limit) {
        sink->error = "解压输出超过条目声明大小上限";
        return 0;
    }
    sink->output->write(static_cast<const char*>(buffer), static_cast<std::streamsize>(bytes));
    if (!*sink->output) {
        sink->error = "写入解包文件失败（磁盘空间不足或权限不足）";
        return 0;
    }
    sink->written += bytes;
    return bytes;
}

}  // namespace

bool ZipExtractor::extract(const std::filesystem::path& zipPath,
                           const std::filesystem::path& destination, std::string& error,
                           const std::atomic<bool>* cancel) {
    error.clear();
    if (destination.empty() || !destination.has_filename()) {
        error = "解包目标目录非法";
        return false;
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(zipPath, ec)) {
        error = "更新压缩包不存在或不是普通文件";
        return false;
    }
    const std::uintmax_t fileSize = std::filesystem::file_size(zipPath, ec);
    if (ec || fileSize < 22) {
        error = "更新压缩包大小非法或无法读取";
        return false;
    }
    // 目标目录是专用临时/stage 目录；先清空，失败路径也会清理它。
    std::filesystem::remove_all(destination, ec);
    if (!UpdatePaths::ensureDirectory(destination, error)) {
        return false;
    }
    const auto cleanup = [&destination]() {
        std::error_code cleanupEc;
        std::filesystem::remove_all(destination, cleanupEc);
    };
    FileCloser input;
    if (_wfopen_s(&input.file, zipPath.c_str(), L"rb") != 0) {
        input.file = nullptr;
    }
    if (input.file == nullptr) {
        error = "无法打开更新压缩包读取";
        cleanup();
        return false;
    }
    ZipArchive zip;
    if (mz_zip_reader_init_cfile(&zip.archive, input.file, static_cast<mz_uint64>(fileSize), 0) ==
        MZ_FALSE) {
        error = std::string("更新压缩包不是有效 ZIP：") +
                mz_zip_get_error_string(mz_zip_get_last_error(&zip.archive));
        cleanup();
        return false;
    }
    zip.initialized = true;
    std::vector<ZipEntry> entries;
    if (!collectEntries(&zip.archive, entries, error) ||
        !ZipPathRules::stripTopLevelDirectory(entries, error) || !ZipPathRules::validateUniquePaths(entries, error)) {
        cleanup();
        return false;
    }
    for (const ZipEntry& entry : entries) {
        if (cancel != nullptr && cancel->load(std::memory_order_relaxed)) {
            error = "更新操作已取消";
            cleanup();
            return false;
        }
        if (entry.path.empty()) {
            continue;
        }
        std::filesystem::path target = destination;
        std::uint64_t componentStart = 0;
        while (componentStart <= entry.path.size()) {
            const std::size_t slash = entry.path.find('/', componentStart);
            const std::size_t end = (slash == std::string::npos) ? entry.path.size() : slash;
            std::wstring componentWide;
            if (!TextCodec::toWide(
                    std::string_view(entry.path).substr(componentStart, end - componentStart),
                    componentWide)) {
                error = "ZIP 条目路径编码转换失败";
                cleanup();
                return false;
            }
            target /= std::filesystem::path(componentWide);
            if (slash == std::string::npos) {
                break;
            }
            componentStart = slash + 1;
        }
        if (entry.isDir) {
            if (!UpdatePaths::ensureDirectory(target, error)) {
                cleanup();
                return false;
            }
            continue;
        }
        if (!UpdatePaths::ensureDirectory(target.parent_path(), error)) {
            cleanup();
            return false;
        }
        if (cancel != nullptr && cancel->load(std::memory_order_relaxed)) {
            error = "更新操作已取消";
            cleanup();
            return false;
        }
        std::ofstream output(target, std::ios::binary | std::ios::trunc);
        if (!output) {
            error = "无法创建解包目标文件：" + entry.path;
            cleanup();
            return false;
        }
        ExtractSink sink;
        sink.output = &output;
        sink.cancel = cancel;
        sink.limit = entry.uncompressedSize;
        const mz_bool extracted = mz_zip_reader_extract_to_callback(
            &zip.archive, entry.index, &onExtract, &sink, 0);
        if (extracted == MZ_FALSE) {
            if (!sink.error.empty()) {
                error = sink.error;
            } else if (cancel != nullptr && cancel->load(std::memory_order_relaxed)) {
                error = "更新操作已取消";
            } else {
                error = "解压失败（数据损坏或 CRC32 校验失败）：" + entry.path + "（" +
                        mz_zip_get_error_string(mz_zip_get_last_error(&zip.archive)) + "）";
            }
            output.close();
            cleanup();
            return false;
        }
        output.flush();
        if (!output) {
            error = "刷新解包目标文件失败：" + entry.path;
            output.close();
            cleanup();
            return false;
        }
        if (sink.written != entry.uncompressedSize) {
            error = "解压后大小与 ZIP 声明不一致：" + entry.path;
            output.close();
            cleanup();
            return false;
        }
        output.close();
    }
    if (!UpdatePaths::isValidStage(destination)) {
        error = "更新包结构不完整：顶层必须包含 PlugFoundry.exe、PlugFoundryUpdater.exe 与 plugins/ 插件目录";
        cleanup();
        return false;
    }
    return true;
}

}  // namespace auto_update
