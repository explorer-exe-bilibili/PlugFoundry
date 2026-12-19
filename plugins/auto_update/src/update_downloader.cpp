// 下载/校验/解包编排实现：保留 .part 续传、校验失败自动整包重下一次、最后原子替换 stage。

#include "update_downloader.h"

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <system_error>
#include <vector>

#include <picosha2.h>

#include "update_http.h"
#include "update_paths.h"
#include "update_text.h"
#include "update_version.h"
#include "update_zip.h"

namespace auto_update {
namespace {

constexpr std::uint64_t kMaxPackageBytes = 200ull * 1024ull * 1024ull;

/** @brief 流式计算文件 SHA-256（每块检查取消）。 */
bool hashFile(const std::filesystem::path& path, const std::atomic<bool>* cancel,
              std::string& sha256, std::string& error) {
    sha256.clear();
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        error = "无法打开更新包计算 SHA-256";
        return false;
    }
    picosha2::hash256_one_by_one hasher;
    std::vector<unsigned char> buffer(64 * 1024);
    for (;;) {
        if (cancel != nullptr && cancel->load(std::memory_order_relaxed)) {
            error = "更新操作已取消";
            return false;
        }
        input.read(reinterpret_cast<char*>(buffer.data()),
                   static_cast<std::streamsize>(buffer.size()));
        const std::streamsize got = input.gcount();
        if (got > 0) {
            hasher.process(buffer.begin(), buffer.begin() + got);
        }
        if (!input) {
            if (input.eof()) {
                break;
            }
            error = "读取更新包计算 SHA-256 失败";
            return false;
        }
        if (got == 0) {
            break;
        }
    }
    hasher.finish();
    sha256 = picosha2::get_hash_hex_string(hasher);
    return true;
}

/** @brief 把字符串规范成小写 64 位 hex SHA-256；非法返回空串。 */
std::string normalizeSha256Hex(std::string_view text) {
    const std::string trimmed = TextCodec::trim(text);
    if (trimmed.size() != 64) {
        return {};
    }
    std::string out;
    out.reserve(64);
    for (const char c : trimmed) {
        if (c >= '0' && c <= '9') {
            out.push_back(c);
        } else if (c >= 'a' && c <= 'f') {
            out.push_back(c);
        } else if (c >= 'A' && c <= 'F') {
            out.push_back(static_cast<char>(c - 'A' + 'a'));
        } else {
            return {};
        }
    }
    return out;
}

/** @brief 检查本地 zip 文件名安全（来自清单/生成值，必须无路径分隔符）。 */
bool safeLocalFilename(const std::string& name) {
    if (name.empty() || name == "." || name == "..") {
        return false;
    }
    for (const unsigned char c : name) {
        if (c < 0x20 || c == ':' || c == '/' || c == '\\' || c == '<' || c == '>' || c == '"' ||
            c == '|' || c == '?' || c == '*' || c == 0x7F) {
            return false;
        }
    }
    return name.back() != '.' && name.back() != ' ';
}

/** @brief 取普通文件大小；不存在/出错返回 false。 */
bool fileSizeIfExists(const std::filesystem::path& path, std::uint64_t& size) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) {
        return false;
    }
    const std::uintmax_t value = std::filesystem::file_size(path, ec);
    if (ec) {
        return false;
    }
    size = static_cast<std::uint64_t>(value);
    return true;
}

}  // namespace

bool UpdateDownloader::downloadAndStage(const std::filesystem::path& dataDir,
                                        const UpdateRelease& release,
                                        const std::atomic<bool>* cancel,
                                        const std::function<void(int)>& onProgress,
                                        std::string& failedStage, std::string& error) const {
    failedStage.clear();
    error.clear();
    SemVersion version;
    if (!parseSemVersion(release.version, version)) {
        failedStage = "download";
        error = "更新版本号非法：" + release.version;
        return false;
    }
    if (release.size == 0 || release.size > kMaxPackageBytes) {
        failedStage = "download";
        error = "更新包预期大小非法（" + std::to_string(release.size) + " 字节）";
        return false;
    }
    if (normalizeSha256Hex(release.sha256).empty()) {
        failedStage = "download";
        error = "更新包预期 SHA-256 摘要非法";
        return false;
    }
    std::string filename = release.filename.empty()
                               ? ("PlugFoundry-" + release.version + "-win64.zip")
                               : release.filename;
    if (!safeLocalFilename(filename)) {
        failedStage = "download";
        error = "更新包本地文件名非法：" + filename;
        return false;
    }
    const std::filesystem::path versionDir = UpdatePaths::versionDir(dataDir, release.version);
    if (!UpdatePaths::ensureDirectory(versionDir, error)) {
        failedStage = "download";
        return false;
    }
    const std::filesystem::path finalZip = versionDir / std::filesystem::path(filename);
    const std::filesystem::path partPath = finalZip.wstring() + L".part";
    const std::string expectedSha = normalizeSha256Hex(release.sha256);
    if (onProgress) {
        onProgress(0);
    }
    HttpClient http;
    bool downloaded = false;
    bool hadPartialBefore = false;
    std::uint64_t partialSize = 0;
    if (fileSizeIfExists(partPath, partialSize) && partialSize > 0 && partialSize < release.size) {
        hadPartialBefore = true;
    }
    for (int attempt = 0; attempt < 2 && !downloaded; ++attempt) {
        int lastPercent = -1;
        const auto progressCallback = [&](std::uint64_t written, std::uint64_t total) {
            if (!onProgress || total == 0) {
                return;
            }
            const int percent = static_cast<int>(
                std::min<std::uint64_t>(99, (written * 100ull) / total));
            if (percent != lastPercent) {
                lastPercent = percent;
                onProgress(percent);
            }
        };
        if (!http.download(release.downloadUrl, release.allowLoopbackHttp, partPath, release.size,
                           cancel, progressCallback, error)) {
            failedStage = "download";
            return false;
        }
        std::uint64_t actualSize = 0;
        if (!fileSizeIfExists(partPath, actualSize) || actualSize != release.size) {
            failedStage = "download";
            error = "下载大小与预期不一致（期望 " + std::to_string(release.size) + "，实际 " +
                    std::to_string(actualSize) + "）";
            std::error_code removeEc;
            std::filesystem::remove(partPath, removeEc);
            return false;
        }
        std::string actualSha;
        std::string hashError;
        if (!hashFile(partPath, cancel, actualSha, hashError)) {
            failedStage = "download";
            error = "计算下载文件 SHA-256 失败：" + hashError;
            return false;
        }
        if (actualSha == expectedSha) {
            downloaded = true;
            break;
        }
        std::error_code removeEc;
        std::filesystem::remove(partPath, removeEc);
        error = "SHA-256 校验失败（期望 " + expectedSha + "，实际 " + actualSha + "）";
        if (hadPartialBefore && attempt == 0) {
            // 续传拼接的旧分段可能已损坏：删掉 .part 从零重下一次。
            hadPartialBefore = false;
            continue;
        }
        failedStage = "download";
        return false;
    }
    if (!downloaded) {
        failedStage = "download";
        if (error.empty()) {
            error = "下载校验失败";
        }
        return false;
    }
    if (cancel != nullptr && cancel->load(std::memory_order_relaxed)) {
        failedStage = "extract";
        error = "更新操作已取消";
        return false;
    }
    // 校验通过：.part 改名为正式压缩包（同目录内 rename；先移除旧 zip）。
    std::error_code ec;
    std::filesystem::remove(finalZip, ec);
    std::filesystem::rename(partPath, finalZip, ec);
    if (ec) {
        failedStage = "download";
        error = "保存校验通过的更新包失败：" + ec.message();
        return false;
    }
    // 严格解包到 stage.tmp；成功后替换旧 stage。
    const std::filesystem::path stageTarget = UpdatePaths::stageDir(dataDir, release.version);
    const std::filesystem::path stageTmp = versionDir / L"stage.tmp";
    std::string extractError;
    if (!ZipExtractor::extract(finalZip, stageTmp, extractError, cancel)) {
        failedStage = "extract";
        error = extractError.empty() ? "解压更新包失败" : ("解压更新包失败：" + extractError);
        return false;
    }
    if (!UpdatePaths::removeDirectory(stageTarget, &extractError)) {
        failedStage = "extract";
        error = "替换暂存目录失败：" + extractError;
        UpdatePaths::removeDirectory(stageTmp, nullptr);
        return false;
    }
    std::filesystem::rename(stageTmp, stageTarget, ec);
    if (ec) {
        failedStage = "extract";
        error = "启用新暂存目录失败：" + ec.message();
        UpdatePaths::removeDirectory(stageTmp, nullptr);
        return false;
    }
    if (cancel != nullptr && cancel->load(std::memory_order_relaxed)) {
        failedStage = "extract";
        error = "更新操作已取消";
        return false;
    }
    if (onProgress) {
        onProgress(100);
    }
    return true;
}

}  // namespace auto_update
