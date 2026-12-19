// Alist/OpenList 协议细节：API 信封校验、分页列表、raw_url 获取、清单/回退解析。
// 公共 FeedClient 入口在 update_feed.cpp。

#include "update_feed_internal.h"

#include <algorithm>
#include <cctype>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "update_text.h"

namespace auto_update {
namespace {

constexpr std::uint64_t kMaxPackageBytes = 200ull * 1024ull * 1024ull;
constexpr std::size_t kMaxApiResponseBytes = 2ull * 1024ull * 1024ull;
constexpr std::size_t kMaxManifestBytes = 512ull * 1024ull;
constexpr std::size_t kMaxChecksumBytes = 64ull * 1024ull;
constexpr std::size_t kPerPage = 100;
constexpr int kMaxPages = 20;
/** @brief 截断并清洗文本用于错误消息（避免把巨型 HTML 塞进状态/通知）。 */
std::string snippet(std::string_view text, std::size_t maxLength = 120) {
    std::string cleaned = TextCodec::sanitizeUtf8(text.substr(0, std::min(text.size(), maxLength)));
    for (char& c : cleaned) {
        if (c == '\r' || c == '\n' || c == '\t') {
            c = ' ';
        }
    }
    return cleaned;
}

/** @brief 把值转成调试字符串（错误消息用）。 */
std::string jsonDebug(const nlohmann::json& value) {
    std::string dumped = value.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    if (dumped.size() > 80) {
        dumped.resize(80);
        dumped += "…";
    }
    return dumped;
}

/** @brief 校验并解析 Alist API 响应信封，返回 data 对象。 */
bool parseApiEnvelope(const std::string& body, long httpStatus, const std::string& what,
                      const std::string& apiPath, nlohmann::json& data, std::string& error) {
    if (httpStatus != 200) {
        error = "更新源 API 请求失败（" + what + "，path=" + apiPath + "）：HTTP " +
                std::to_string(httpStatus);
        if (!body.empty()) {
            error += "，响应开头：" + snippet(body, 80);
        }
        return false;
    }
    nlohmann::json doc = nlohmann::json::parse(body, nullptr, false);
    if (doc.is_discarded() || !doc.is_object()) {
        error = "更新源 API 返回的不是合法 JSON（" + what + "，path=" + apiPath +
                "；可能被网关/代理拦截返回 HTML），响应开头：" + snippet(body);
        return false;
    }
    const auto codeIt = doc.find("code");
    if (codeIt == doc.end() || !codeIt->is_number_integer() || codeIt->get<std::int64_t>() != 200) {
        std::string codeText = codeIt == doc.end() ? "<缺失>" : jsonDebug(*codeIt);
        std::string message;
        const auto messageIt = doc.find("message");
        if (messageIt != doc.end() && messageIt->is_string()) {
            message = snippet(messageIt->get<std::string>(), 200);
        }
        error = "更新源 API 返回错误（" + what + "，path=" + apiPath + "）：code=" + codeText;
        if (!message.empty()) {
            error += "，message=" + message;
        }
        return false;
    }
    const auto dataIt = doc.find("data");
    if (dataIt == doc.end() || !dataIt->is_object()) {
        error = "更新源 API 响应缺少 data 对象（" + what + "，path=" + apiPath + "）";
        return false;
    }
    data = *dataIt;
    return true;
}

/** @brief 调用 /api/fs/list 枚举一个目录（自动分页；最多 20 页）。 */
bool listDirectory(const HttpClient& http, const ParsedUrl& feed, const std::string& basePath,
                   bool allowLoopbackHttp, const std::string& dirPath,
                   const std::atomic<bool>* cancel, std::vector<DirEntry>& entries,
                   std::string& error) {
    (void)basePath;
    entries.clear();
    const std::string endpoint = feed.origin() + "/api/fs/list";
    std::int64_t total = -1;
    for (int page = 1; page <= kMaxPages; ++page) {
        if (cancel != nullptr && cancel->load(std::memory_order_relaxed)) {
            error = "更新操作已取消";
            return false;
        }
        const nlohmann::json request = {
            {"path", dirPath},
            {"password", ""},
            {"page", page},
            {"per_page", kPerPage},
            {"refresh", false},
        };
        std::string body;
        long status = 0;
        std::string finalUrl;
        std::string httpError;
        if (!http.postJson(endpoint, allowLoopbackHttp, request.dump(), kMaxApiResponseBytes, body,
                           status, finalUrl, httpError, cancel)) {
            error = "请求更新源目录失败（path=" + dirPath + "）：" + httpError;
            return false;
        }
        nlohmann::json data;
        if (!parseApiEnvelope(body, status, "fs/list", dirPath, data, error)) {
            return false;
        }
        const auto contentIt = data.find("content");
        if (contentIt == data.end() || !contentIt->is_array()) {
            error = "更新源 API 响应缺少 data.content 数组（fs/list，path=" + dirPath + "）";
            return false;
        }
        const auto totalIt = data.find("total");
        if (totalIt != data.end() && totalIt->is_number_integer()) {
            total = totalIt->get<std::int64_t>();
        }
        const std::size_t pageCount = contentIt->size();
        for (const nlohmann::json& raw : *contentIt) {
            if (!raw.is_object()) {
                error = "更新源目录条目不是 JSON 对象（path=" + dirPath + "）";
                return false;
            }
            const auto nameIt = raw.find("name");
            const auto dirIt = raw.find("is_dir");
            if (nameIt == raw.end() || !nameIt->is_string() ||
                nameIt->get<std::string>().empty()) {
                error = "更新源目录条目缺少合法 name（path=" + dirPath + "）";
                return false;
            }
            if (dirIt == raw.end() || !dirIt->is_boolean()) {
                error = "更新源目录条目缺少合法 is_dir（path=" + dirPath + "，name=" +
                        nameIt->get<std::string>() + "）";
                return false;
            }
            DirEntry entry;
            entry.name = nameIt->get<std::string>();
            entry.isDir = dirIt->get<bool>();
            const auto sizeIt = raw.find("size");
            if (sizeIt != raw.end() && sizeIt->is_number_integer()) {
                const std::int64_t size = sizeIt->get<std::int64_t>();
                entry.size = size > 0 ? static_cast<std::uint64_t>(size) : 0;
            } else if (sizeIt != raw.end() && sizeIt->is_number_unsigned()) {
                entry.size = sizeIt->get<std::uint64_t>();
            }
            entries.push_back(std::move(entry));
            if (entries.size() > 5000) {
                error = "更新源目录条目数超过上限（5000）";
                return false;
            }
        }
        if (pageCount == 0) {
            break;
        }
        const std::size_t collected = entries.size();
        if (total >= 0) {
            if (collected >= static_cast<std::size_t>(total)) {
                break;
            }
        } else if (pageCount < kPerPage) {
            break;
        }
        if (page == kMaxPages) {
            error = "更新源目录条目过多（超过 " + std::to_string(kMaxPages * kPerPage) + " 条）";
            return false;
        }
        if (pageCount < kPerPage) {
            break;
        }
    }
    return true;
}

/** @brief 调用 /api/fs/get 取指定文件的 raw_url 并校验 URL 策略。 */
bool getRawUrl(const HttpClient& http, const ParsedUrl& feed, const std::string& basePath,
               bool allowLoopbackHttp, const std::string& filePath,
               const std::atomic<bool>* cancel, std::string& rawUrl, std::string& error) {
    rawUrl.clear();
    const std::string endpoint = feed.origin() + "/api/fs/get";
    const nlohmann::json request = {
        {"path", filePath},
        {"password", ""},
    };
    std::string body;
    long status = 0;
    std::string finalUrl;
    std::string httpError;
    if (!http.postJson(endpoint, allowLoopbackHttp, request.dump(), kMaxApiResponseBytes, body,
                       status, finalUrl, httpError, cancel)) {
        error = "请求更新源文件信息失败（path=" + filePath + "）：" + httpError;
        return false;
    }
    nlohmann::json data;
    if (!parseApiEnvelope(body, status, "fs/get", filePath, data, error)) {
        return false;
    }
    const auto rawIt = data.find("raw_url");
    if (rawIt == data.end() || !rawIt->is_string() || rawIt->get<std::string>().empty()) {
        error = "更新源 API 的 data.raw_url 为空或缺失（path=" + filePath + "）";
        return false;
    }
    std::string candidate = rawIt->get<std::string>();
    ParsedUrl parsed;
    std::string urlError;
    if (!UrlPolicy::validateEndpoint(candidate, allowLoopbackHttp, parsed, urlError)) {
        error = "更新源返回的 raw_url 不合法（path=" + filePath + "）：" + urlError;
        return false;
    }
    rawUrl = std::move(candidate);
    (void)basePath;
    return true;
}

/** @brief GET 文本资源（清单/.sha256），校验 HTTP 200 与体积上限。 */
bool fetchText(const HttpClient& http, const std::string& url, bool allowLoopbackHttp,
               std::size_t maxBytes, const std::atomic<bool>* cancel, const std::string& what,
               std::string& out, std::string& error) {
    out.clear();
    long status = 0;
    std::string finalUrl;
    std::string httpError;
    if (!http.getText(url, allowLoopbackHttp, maxBytes, out, status, finalUrl, httpError, cancel)) {
        error = "获取" + what + "失败：" + httpError;
        return false;
    }
    if (status != 200) {
        error = "获取" + what + "失败：HTTP " + std::to_string(status);
        return false;
    }
    return true;
}

/** @brief 检查文件名是否是安全的单层文件名（无路径分隔符/盘符/相对组件）。 */
bool isSafeFilename(const std::string& name) {
    if (name.empty() || name == "." || name == "..") {
        return false;
    }
    if (name.back() == '.' || name.back() == ' ') {
        return false;
    }
    for (const unsigned char c : name) {
        if (c < 0x20 || c == ':' || c == '/' || c == '\\' || c == '<' || c == '>' || c == '"' ||
            c == '|' || c == '?' || c == '*' || c == 0x7F) {
            return false;
        }
    }
    return true;
}

/** @brief 在目录条目里按名称查找（精确匹配）。 */
const DirEntry* findEntry(const std::vector<DirEntry>& entries, const std::string& name) {
    for (const DirEntry& entry : entries) {
        if (entry.name == name) {
            return &entry;
        }
    }
    return nullptr;
}

/** @brief 解析版本目录里的资产信息（update.json 优先，缺失时回退 zip+.sha256）。 */
bool resolveDirectoryReleaseInternal(const HttpClient& http, const ParsedUrl& feed,
                             const std::string& basePath, bool allowLoopbackHttp,
                             const DirEntry& dirEntry, const SemVersion& dirVersion,
                             const std::atomic<bool>* cancel, UpdateRelease& release,
                             std::string& error) {
    const std::string dirPath = UrlPolicy::joinApiPath(basePath, dirEntry.name);
    std::vector<DirEntry> entries;
    if (!listDirectory(http, feed, basePath, allowLoopbackHttp, dirPath, cancel, entries, error)) {
        error = "列出更新源版本目录失败（" + dirEntry.name + "）：" + error;
        return false;
    }
    const DirEntry* updateJson = findEntry(entries, "update.json");
    if (updateJson != nullptr && updateJson->isDir) {
        error = "版本目录 " + dirEntry.name + " 里的 update.json 不是文件";
        return false;
    }
    UpdateRelease parsed;
    parsed.version = dirVersion.toString();
    parsed.directoryName = dirEntry.name;
    parsed.allowLoopbackHttp = allowLoopbackHttp;
    if (updateJson != nullptr) {
        // ---- 首选：update.json 清单 ----
        std::string manifestUrl;
        if (!getRawUrl(http, feed, basePath, allowLoopbackHttp,
                       UrlPolicy::joinApiPath(dirPath, "update.json"), cancel, manifestUrl, error)) {
            return false;
        }
        std::string manifestText;
        if (!fetchText(http, manifestUrl, allowLoopbackHttp, kMaxManifestBytes, cancel,
                       " update.json 清单", manifestText, error)) {
            return false;
        }
        nlohmann::json manifest = nlohmann::json::parse(manifestText, nullptr, false);
        if (manifest.is_discarded() || !manifest.is_object()) {
            error = "update.json 不是合法 JSON 对象（版本目录 " + dirEntry.name + "）";
            return false;
        }
        const auto schemaIt = manifest.find("schema");
        if (schemaIt == manifest.end() || !schemaIt->is_number_integer() ||
            schemaIt->get<std::int64_t>() != 1) {
            error = "update.json 校验失败：schema 必须为整数 1（版本目录 " + dirEntry.name + "）";
            return false;
        }
        const auto versionIt = manifest.find("version");
        SemVersion manifestVersion;
        if (versionIt == manifest.end() || !versionIt->is_string() ||
            !parseSemVersion(versionIt->get<std::string>(), manifestVersion)) {
            error = "update.json 校验失败：version 缺失或不是合法 semver（版本目录 " +
                    dirEntry.name + "）";
            return false;
        }
        if (compareSemVersion(manifestVersion, dirVersion) != 0) {
            error = "update.json 校验失败：manifest.version=" + manifestVersion.toString() +
                    " 与目录版本 " + dirVersion.toString() + " 不一致";
            return false;
        }
        const auto assetsIt = manifest.find("assets");
        if (assetsIt == manifest.end() || !assetsIt->is_object()) {
            error = "update.json 校验失败：缺少 assets 对象";
            return false;
        }
        const auto win64It = assetsIt->find("win64");
        if (win64It == assetsIt->end() || !win64It->is_object()) {
            error = "update.json 校验失败：缺少 assets.win64 对象";
            return false;
        }
        const auto urlIt = win64It->find("url");
        if (urlIt == win64It->end() || !urlIt->is_string() ||
            urlIt->get<std::string>().empty()) {
            error = "update.json 校验失败：assets.win64.url 缺失或为空";
            return false;
        }
        const auto sizeIt = win64It->find("size");
        if (sizeIt == win64It->end() || !sizeIt->is_number_integer()) {
            error = "update.json 校验失败：assets.win64.size 不是整数";
            return false;
        }
        const std::int64_t sizeValue = sizeIt->get<std::int64_t>();
        if (sizeValue <= 0 || static_cast<std::uint64_t>(sizeValue) > kMaxPackageBytes) {
            error = "update.json 校验失败：assets.win64.size 超出允许范围（1.." +
                    std::to_string(kMaxPackageBytes) + " 字节）";
            return false;
        }
        const auto shaIt = win64It->find("sha256");
        if (shaIt == win64It->end() || !shaIt->is_string()) {
            error = "update.json 校验失败：assets.win64.sha256 缺失或不是字符串";
            return false;
        }
        const std::string sha256 = normalizeFeedSha256Hex(shaIt->get<std::string>());
        if (sha256.empty()) {
            error = "update.json 校验失败：assets.win64.sha256 不是 64 位十六进制摘要";
            return false;
        }
        const std::string assetUrl = urlIt->get<std::string>();
        const std::string lowerUrl = [&assetUrl]() {
            std::string lower;
            lower.reserve(12);
            for (const char c : assetUrl.substr(0, 8)) {
                lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
            }
            return lower;
        }();
        if (lowerUrl.rfind("http://", 0) == 0 || lowerUrl.rfind("https://", 0) == 0) {
            ParsedUrl parsedUrl;
            std::string urlError;
            if (!UrlPolicy::validateEndpoint(assetUrl, allowLoopbackHttp, parsedUrl, urlError)) {
                error = "update.json 的 assets.win64.url 不合法：" + urlError;
                return false;
            }
            parsed.downloadUrl = assetUrl;
            parsed.filename = "PlugFoundry-" + parsed.version + "-win64.zip";
        } else {
            if (!isSafeFilename(assetUrl)) {
                error = "update.json 的 assets.win64.url 不是安全的相对文件名：" + assetUrl;
                return false;
            }
            const DirEntry* asset = findEntry(entries, assetUrl);
            if (asset == nullptr || asset->isDir) {
                error = "update.json 的 assets.win64.url=" + assetUrl + " 在版本目录 " +
                        dirEntry.name + " 中不存在";
                return false;
            }
            std::string rawUrl;
            if (!getRawUrl(http, feed, basePath, allowLoopbackHttp,
                           UrlPolicy::joinApiPath(dirPath, assetUrl), cancel, rawUrl, error)) {
                return false;
            }
            parsed.downloadUrl = std::move(rawUrl);
            parsed.filename = assetUrl;
        }
        parsed.size = static_cast<std::uint64_t>(sizeValue);
        parsed.sha256 = sha256;
        parsed.source = "manifest";
        const auto notesIt = manifest.find("notes");
        if (notesIt != manifest.end() && notesIt->is_string()) {
            parsed.notes = notesIt->get<std::string>();
        }
        release = std::move(parsed);
        return true;
    }

    // ---- 回退：PlugFoundry-<ver>-win64.zip + 同名 .sha256 ----
    const std::string zipName = "PlugFoundry-" + dirVersion.toString() + "-win64.zip";
    const std::string shaName = zipName + ".sha256";
    const DirEntry* zipEntry = findEntry(entries, zipName);
    const DirEntry* shaEntry = findEntry(entries, shaName);
    if (zipEntry == nullptr || zipEntry->isDir || shaEntry == nullptr || shaEntry->isDir) {
        error = "版本目录 " + dirEntry.name +
                " 缺少 update.json，且未同时找到回退资产 " + zipName + " 与 " + shaName;
        return false;
    }
    if (zipEntry->size == 0 || zipEntry->size > kMaxPackageBytes) {
        error = "回退资产 " + zipName + " 的大小非法（目录条目 size=" +
                std::to_string(zipEntry->size) + "，上限 " + std::to_string(kMaxPackageBytes) +
                " 字节）";
        return false;
    }
    std::string shaUrl;
    if (!getRawUrl(http, feed, basePath, allowLoopbackHttp,
                   UrlPolicy::joinApiPath(dirPath, shaName), cancel, shaUrl, error)) {
        return false;
    }
    std::string shaText;
    if (!fetchText(http, shaUrl, allowLoopbackHttp, kMaxChecksumBytes, cancel, " .sha256 校验文件",
                   shaText, error)) {
        return false;
    }
    const std::string trimmedSha = TextCodec::trim(shaText);
    const std::size_t tokenEnd = trimmedSha.find_first_of(" \t\r\n");
    const std::string firstToken =
        tokenEnd == std::string::npos ? trimmedSha : trimmedSha.substr(0, tokenEnd);
    const std::string sha256 = normalizeFeedSha256Hex(firstToken);
    if (sha256.empty()) {
        error = "校验文件 " + shaName + " 格式非法：第一段不是 64 位十六进制 SHA-256 摘要";
        return false;
    }
    std::string zipUrl;
    if (!getRawUrl(http, feed, basePath, allowLoopbackHttp,
                   UrlPolicy::joinApiPath(dirPath, zipName), cancel, zipUrl, error)) {
        return false;
    }
    parsed.downloadUrl = std::move(zipUrl);
    parsed.size = zipEntry->size;
    parsed.sha256 = sha256;
    parsed.filename = zipName;
    parsed.source = "fallback";
    release = std::move(parsed);
    return true;
}

/** @brief 列出 basePath 根目录，供 resolveLatest/resolveVersion 复用。 */
bool listRootInternal(const HttpClient& http, const ParsedUrl& feed, const std::string& basePath,
              bool allowLoopbackHttp, const std::atomic<bool>* cancel,
              std::vector<DirEntry>& entries, std::string& error) {
    if (!listDirectory(http, feed, basePath, allowLoopbackHttp, basePath, cancel, entries, error)) {
        error = "列出更新源根目录失败（path=" + basePath + "）：" + error;
        return false;
    }
    return true;
}
}  // namespace

bool FeedOperations::listRoot(const HttpClient& http, const ParsedUrl& feed,
                              const std::string& basePath, bool allowLoopbackHttp,
                              const std::atomic<bool>* cancel, std::vector<DirEntry>& entries,
                              std::string& error) {
    return listRootInternal(http, feed, basePath, allowLoopbackHttp, cancel, entries, error);
}

bool FeedOperations::resolveDirectoryRelease(const HttpClient& http, const ParsedUrl& feed,
                                             const std::string& basePath, bool allowLoopbackHttp,
                                             const DirEntry& dirEntry, const SemVersion& dirVersion,
                                             const std::atomic<bool>* cancel,
                                             UpdateRelease& release, std::string& error) {
    return resolveDirectoryReleaseInternal(http, feed, basePath, allowLoopbackHttp, dirEntry,
                                           dirVersion, cancel, release, error);
}

}  // namespace auto_update