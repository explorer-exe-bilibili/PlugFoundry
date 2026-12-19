// ZIP 条目路径安全规则实现（与 miniz 解包主流程分离，便于审计）。

#include "update_zip_paths.h"

#include <algorithm>
#include <cstdint>
#include <set>
#include <string>
#include <vector>

#include "update_text.h"

namespace auto_update {
namespace {

constexpr std::uint64_t kMaxEntryName = 4096;
/** @brief 大小写不敏感的宽字符路径比较（防止 A.txt / a.txt 冲突）。 */
struct WideCaseInsensitiveLess {
    bool operator()(const std::wstring& lhs, const std::wstring& rhs) const {
        return _wcsicmp(lhs.c_str(), rhs.c_str()) < 0;
    }
};

/** @brief 判断是否 Windows 保留设备名（CON/PRN/AUX/NUL/COM1-9/LPT1-9）。 */
bool isReservedDeviceName(const std::wstring& component) {
    std::wstring base = component;
    const std::size_t dot = base.find(L'.');
    if (dot != std::wstring::npos) {
        base.resize(dot);
    }
    if (base.size() == 3) {
        if (_wcsicmp(base.c_str(), L"CON") == 0 || _wcsicmp(base.c_str(), L"PRN") == 0 ||
            _wcsicmp(base.c_str(), L"AUX") == 0 || _wcsicmp(base.c_str(), L"NUL") == 0) {
            return true;
        }
    }
    if (base.size() == 4 &&
        (_wcsnicmp(base.c_str(), L"COM", 3) == 0 || _wcsnicmp(base.c_str(), L"LPT", 3) == 0) &&
        base[3] >= L'1' && base[3] <= L'9') {
        return true;
    }
    return false;
}

/**
 * @brief 校验并规范化 ZIP 条目名（`\` 统一为 `/`）；成功返回无尾 `/` 的相对路径。
 *
 * 路径组件在 UTF-16 层面检查，避免 Unicode 规范化绕过 Windows 保留名/尾点规则。
 * 接受 `\` 是兼容 Windows 上的 .NET `ZipFile.CreateFromDirectory`（打包脚本）
 * 写出的条目名；统一分隔符后再做同一套穿越/绝对路径/组件拒绝规则。
 */
bool normalizeEntryNameImpl(const std::string& rawName, bool isDir, std::string& normalized,
                            std::string& error) {
    if (rawName.empty() || rawName.size() > kMaxEntryName) {
        error = "ZIP 条目名为空或过长";
        return false;
    }
    std::string work = rawName;
    for (char& c : work) {
        if (c == '\\') {
            c = '/';
        }
    }
    if (isDir) {
        if (work.empty() || work.back() != '/') {
            error = "ZIP 目录条目缺少结尾斜杠：" + rawName;
            return false;
        }
        work.pop_back();
    } else if (work.back() == '/') {
        error = "ZIP 文件条目以斜杠结尾：" + rawName;
        return false;
    }
    if (work.empty()) {
        error = "ZIP 条目路径为空";
        return false;
    }
    if (work.front() == '/') {
        error = "ZIP 条目是绝对路径：" + rawName;
        return false;
    }
    std::wstring wide;
    if (!TextCodec::toWide(work, wide)) {
        error = "ZIP 条目名不是合法 UTF-8：" + rawName;
        return false;
    }
    std::size_t start = 0;
    while (start <= wide.size()) {
        const std::size_t slash = wide.find(L'/', start);
        const std::size_t end = (slash == std::wstring::npos) ? wide.size() : slash;
        const std::wstring component = wide.substr(start, end - start);
        if (component.empty()) {
            error = "ZIP 条目包含空路径组件：" + rawName;
            return false;
        }
        if (component == L"." || component == L"..") {
            error = "ZIP 条目包含相对路径组件（. 或 ..）：" + rawName;
            return false;
        }
        if (component.back() == L'.' || component.back() == L' ') {
            error = "ZIP 条目组件以点或空格结尾：" + rawName;
            return false;
        }
        if (isReservedDeviceName(component)) {
            error = "ZIP 条目使用 Windows 保留设备名：" + rawName;
            return false;
        }
        for (const wchar_t c : component) {
            const bool invalid = c < 0x20 || c == 0x7F || c == L':' || c == L'<' || c == L'>' ||
                                 c == L'"' || c == L'|' || c == L'?' || c == L'*';
            if (invalid) {
                error = "ZIP 条目名含 Windows 非法字符：" + rawName;
                return false;
            }
        }
        if (slash == std::wstring::npos) {
            break;
        }
        start = slash + 1;
    }
    normalized = work;
    return true;
}


}  // namespace

bool ZipPathRules::normalizeEntryName(const std::string& rawName, bool isDir,
                                      std::string& normalized, std::string& error) {
    return normalizeEntryNameImpl(rawName, isDir, normalized, error);
}

/** @brief 若整个 ZIP 只有一个顶层目录则剥掉它（兼容打包脚本布局）。 */
bool ZipPathRules::stripTopLevelDirectory(std::vector<ZipEntry>& entries, std::string& error) {
    auto firstComponent = [](const std::string& path) {
        const std::size_t slash = path.find('/');
        return slash == std::string::npos ? path : path.substr(0, slash);
    };
    const std::string top = firstComponent(entries.front().path);
    bool hasNested = false;
    for (const ZipEntry& entry : entries) {
        if (firstComponent(entry.path) != top) {
            return true;  // 平铺布局：保留原路径
        }
        hasNested = hasNested || entry.path.size() > top.size();
    }
    if (!hasNested) {
        return true;
    }
    for (ZipEntry& entry : entries) {
        if (entry.path == top) {
            if (!entry.isDir) {
                error = "ZIP 顶层包装路径同时是文件与目录";
                return false;
            }
            entry.path.clear();
            continue;
        }
        entry.path.erase(0, top.size() + 1);
        if (entry.path.empty()) {
            error = "ZIP 条目剥离顶层目录后路径为空";
            return false;
        }
    }
    return true;
}

/** @brief 解包前检查路径唯一性与文件/目录冲突（大小写不敏感）。 */
bool ZipPathRules::validateUniquePaths(const std::vector<ZipEntry>& entries, std::string& error) {
    std::set<std::wstring, WideCaseInsensitiveLess> files;
    std::set<std::wstring, WideCaseInsensitiveLess> dirs;
    for (const ZipEntry& entry : entries) {
        if (entry.path.empty()) {
            continue;
        }
        std::wstring wide;
        if (!TextCodec::toWide(entry.path, wide)) {
            error = "ZIP 条目路径编码转换失败";
            return false;
        }
        if (entry.isDir) {
            if (files.find(wide) != files.end()) {
                error = "ZIP 中文件与目录同名：" + entry.path;
                return false;
            }
            dirs.insert(wide);
        } else {
            if (!files.insert(wide).second) {
                error = "ZIP 包含重复文件条目：" + entry.path;
                return false;
            }
            if (dirs.find(wide) != dirs.end()) {
                error = "ZIP 中文件与目录同名：" + entry.path;
                return false;
            }
        }
    }
    for (const std::wstring& file : files) {
        std::size_t slash = file.find(L'/');
        while (slash != std::wstring::npos) {
            const std::wstring parent = file.substr(0, slash);
            if (files.find(parent) != files.end()) {
                std::string parentUtf8;
                TextCodec::toUtf8(parent, parentUtf8);
                error = "ZIP 路径冲突：文件与父目录同名：" + parentUtf8;
                return false;
            }
            slash = file.find(L'/', slash + 1);
        }
    }
    return true;
}


}  // namespace auto_update
