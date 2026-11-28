// script_paths.cpp —— 脚本宿主的目录解析与路径工具（实现）。
#define _CRT_SECURE_NO_WARNINGS  // getenv 在本文件只读环境变量，不需要 MSVC 的 _dupenv_s
//
// 规则必须与宿主 src/base.cpp 保持一致：脚本的 fs 白名单、host.paths.data() 都按
// 这里推导的目录判断，两边不一致会出现"脚本以为在数据目录里、宿主却认为越界"。
// 详细规则见头文件注释；这里只记实现上的两个坑：
//   · Windows 上 UTF-8 ↔ 宽字符必须显式转换：MSVC 的窄字符文件 API 走 ANSI 代码页，
//     中文用户名/目录会直接打不开；
//   · KnownFolder API 返回的内存必须 CoTaskMemFree，忘了就是每进程泄漏。

#include "script_paths.h"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <string>

#ifdef _WIN32
#include <windows.h>

#include <ShlObj.h>
#else
#include <dlfcn.h>
#include <unistd.h>
#endif

namespace script_host {
namespace paths {

namespace {

/** @brief 去掉末尾的路径分隔符（保留根 "/" / "C:\"）。 */
std::string stripTrailingSeparators(std::string text) {
    while (text.size() > 1) {
        const char last = text.back();
        if (last != '\\' && last != '/') {
            break;
        }
        // Windows 盘根 "C:\" 保留分隔符；其它情况一路删到没有为止。
        if (text.size() == 3 && text[1] == ':' &&
            ((text[0] >= 'A' && text[0] <= 'Z') || (text[0] >= 'a' && text[0] <= 'z'))) {
            break;
        }
        text.pop_back();
    }
    return text;
}

/** @brief 小写化（只处理 ASCII；Windows 路径比较用）。 */
std::string lowerAscii(std::string text) {
    for (char& c : text) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return text;
}

/**
 * @brief 把一个路径归一化成"绝对 + 词法无 . / .."的形式（不要求存在）。
 * @param[in] path 输入路径。
 * @param[in] base 相对路径的基准目录。
 * @return 归一化结果；失败时返回输入原样。
 */
std::string normalizePath(const std::string& path, const std::string& base) {
    std::filesystem::path input = toPath(path);
    if (input.is_relative()) {
        input = toPath(base) / input;
    }
    std::error_code ec;
    std::filesystem::path canonical = std::filesystem::weakly_canonical(input, ec);
    if (ec) {
        canonical = std::filesystem::absolute(input, ec).lexically_normal();
        if (ec) {
            return path;
        }
    }
    return stripTrailingSeparators(fromPath(canonical));
}

/**
 * @brief 读环境变量。
 * @param[in] name 变量名。
 * @return 变量值；未设置或为空串时返回 nullptr（空串视为未设置）。
 */
const char* readEnv(const char* name) {
    const char* value = std::getenv(name);
    return (value != nullptr && value[0] != '\0') ? value : nullptr;
}

/** @brief 判断路径是否为已存在的目录（不抛异常）。 */
bool directoryExists(const std::string& path) {
    std::error_code ec;
    return std::filesystem::is_directory(toPath(path), ec) && !ec;
}

/**
 * @brief 用户目录的父路径：Windows 为 %LOCALAPPDATA%，POSIX 为 $HOME。
 * @return 路径（末尾无分隔符）；取不到时返回空串。
 */
std::string userBaseDirectory() {
#ifdef _WIN32
    PWSTR raw = nullptr;
    if (SUCCEEDED(::SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_DEFAULT, nullptr, &raw))) {
        const std::string localAppData = narrow(raw != nullptr ? raw : L"");
        ::CoTaskMemFree(raw);
        if (!localAppData.empty()) {
            return stripTrailingSeparators(localAppData);
        }
    }
    // KnownFolder 拿不到（极老系统/服务账号）：退回 %USERPROFILE%\AppData\Local。
    if (const char* profile = readEnv("USERPROFILE")) {
        return stripTrailingSeparators(std::string(profile) + "\\AppData\\Local");
    }
    return {};
#else
    if (const char* home = readEnv("HOME")) {
        return stripTrailingSeparators(home);
    }
    return {};
#endif
}

}  // namespace

#ifdef _WIN32

std::wstring widen(const std::string& utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                                           static_cast<int>(utf8.size()), nullptr, 0);
    if (length <= 0) {
        return {};
    }
    std::wstring wide(static_cast<std::size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                        static_cast<int>(utf8.size()), wide.data(), length);
    return wide;
}

std::string narrow(const std::wstring& wide) {
    if (wide.empty()) {
        return {};
    }
    const int length = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                                           nullptr, 0, nullptr, nullptr);
    if (length <= 0) {
        return {};
    }
    std::string utf8(static_cast<std::size_t>(length), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), utf8.data(), length,
                        nullptr, nullptr);
    return utf8;
}

#endif

std::filesystem::path toPath(const std::string& utf8) {
#ifdef _WIN32
    return std::filesystem::path(widen(utf8));
#else
    return std::filesystem::path(utf8);
#endif
}

std::string fromPath(const std::filesystem::path& path) {
#ifdef _WIN32
    return narrow(path.wstring());
#else
    return path.string();
#endif
}

std::string moduleDirectory() {
#ifdef _WIN32
    // 用"本函数地址"反查 DLL 句柄：插件没有自己的 HMODULE，这是 Windows 上的标准做法。
    HMODULE module = nullptr;
    const auto address = reinterpret_cast<LPCWSTR>(reinterpret_cast<std::uintptr_t>(&moduleDirectory));
    if (::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                 GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                             address, &module) == FALSE) {
        return {};
    }
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD written = ::GetModuleFileNameW(module, buffer.data(),
                                                   static_cast<DWORD>(buffer.size()));
        if (written == 0) {
            return {};
        }
        if (written < buffer.size()) {
            buffer.resize(written);
            break;
        }
        buffer.resize(buffer.size() * 2);  // 被截断：翻倍再试
    }
    return stripTrailingSeparators(fromPath(std::filesystem::path(buffer).parent_path()));
#else
    Dl_info info{};
    if (dladdr(reinterpret_cast<void*>(reinterpret_cast<std::uintptr_t>(&moduleDirectory)),
               &info) == 0 ||
        info.dli_fname == nullptr) {
        return {};
    }
    std::filesystem::path modulePath(info.dli_fname);
    std::error_code ec;
    modulePath = std::filesystem::weakly_canonical(modulePath, ec);
    if (ec) {
        modulePath = std::filesystem::absolute(modulePath, ec).lexically_normal();
    }
    return stripTrailingSeparators(fromPath(modulePath.parent_path()));
#endif
}

std::string scriptsDirectory() {
    // 0.3.0 起变量改名为 PLUGFOUNDRY_SCRIPTS_DIR；旧 PLUGIN_SHOT_SCRIPTS_DIR 只作兼容回退。
    const char* overridePath = readEnv("PLUGFOUNDRY_SCRIPTS_DIR");
    if (overridePath == nullptr) {
        overridePath = readEnv("PLUGIN_SHOT_SCRIPTS_DIR");
    }
    if (overridePath != nullptr) {
        return normalizePath(overridePath, std::filesystem::current_path().string());
    }
    const std::string directory = moduleDirectory();
    if (directory.empty()) {
        return {};
    }
    std::filesystem::path base = toPath(directory);
    // 插件 DLL 在 <exe 目录>/plugins/<name>.dll：脚本目录是 <exe 目录>/scripts，
    // 所以先上跳一层。其它部署布局（插件与 exe 同目录）直接用本目录。
    if (lowerAscii(fromPath(base.filename())) == "plugins") {
        base = base.parent_path();
    }
    return normalizePath(fromPath(base / "scripts"), directory);
}

std::string dataDirectory() {
    // 与宿主 src/base.cpp 同一套优先级：新变量优先，旧变量兼容回退（新变量已设置时不读旧变量）。
    const char* overridePath = readEnv("PLUGFOUNDRY_DATA_DIR");
    if (overridePath == nullptr) {
        overridePath = readEnv("PLUGIN_SHOT_DATA_DIR");
    }
    if (overridePath != nullptr) {
        return stripTrailingSeparators(overridePath);
    }
    const std::string base = userBaseDirectory();
    if (base.empty()) {
        // 极端环境（无 HOME/USERPROFILE）：退回当前目录，至少不是空串。
        std::error_code ec;
        const std::string current = std::filesystem::current_path(ec).string();
        return stripTrailingSeparators((ec ? std::string(".") : current) + "/PlugFoundry");
    }
#ifdef _WIN32
    const std::string target = stripTrailingSeparators(base + "\\PlugFoundry");
    const std::string legacy = stripTrailingSeparators(base + "\\plugin-shot");
#else
    const std::string target = stripTrailingSeparators(base + "/.PlugFoundry");
    const std::string legacy = stripTrailingSeparators(base + "/.plugin-shot");
#endif
    // 镜像宿主的数据目录结果：宿主启动时已把旧目录一次性迁移到新目录；迁移失败时
    // 宿主回退读旧目录（此时新目录不存在），这里跟它选同一个，脚本 fs 白名单才不会误判。
    if (!directoryExists(target) && directoryExists(legacy)) {
        return legacy;
    }
    return target;
}

std::string picturesDirectory() {
#ifdef _WIN32
    PWSTR raw = nullptr;
    // 跟随用户在「图片 → 属性 → 位置」里的重定位；硬拼 %USERPROFILE%\Pictures 在
    // 改过位置的机器上会写到旧目录（image_saver 踩过同样的坑）。
    if (SUCCEEDED(::SHGetKnownFolderPath(FOLDERID_Pictures, KF_FLAG_DEFAULT, nullptr, &raw))) {
        const std::string known = narrow(raw != nullptr ? raw : L"");
        ::CoTaskMemFree(raw);
        if (!known.empty()) {
            return stripTrailingSeparators(known);
        }
    }
    const char* profile = std::getenv("USERPROFILE");
    if (profile != nullptr && profile[0] != '\0') {
        return stripTrailingSeparators(std::string(profile) + "\\Pictures");
    }
#else
    const char* xdg = std::getenv("XDG_PICTURES_DIR");
    if (xdg != nullptr && xdg[0] == '/') {
        return stripTrailingSeparators(xdg);
    }
    const char* home = std::getenv("HOME");
    if (home != nullptr && home[0] != '\0') {
        return stripTrailingSeparators(std::string(home) + "/Pictures");
    }
#endif
    // 取不到图片目录：退回数据目录（白名单仍然有效，脚本不会因为路径为空而写错地方）。
    return dataDirectory();
}

std::string absolutePath(const std::string& path, const std::string& base) {
    return normalizePath(path, base);
}

bool isInside(const std::string& root, const std::string& path) {
    if (root.empty() || path.empty()) {
        return false;
    }
    std::string normalizedRoot = normalizePath(root, root);
    std::string normalizedPath = normalizePath(path, normalizedRoot);
#ifdef _WIN32
    normalizedRoot = lowerAscii(normalizedRoot);
    normalizedPath = lowerAscii(normalizedPath);
#endif
    // 统一成 '/' 再比前缀，避免 "C:/a" 与 "C:\a\b" 混用时误判。
    for (char& c : normalizedRoot) {
        if (c == '\\') {
            c = '/';
        }
    }
    for (char& c : normalizedPath) {
        if (c == '\\') {
            c = '/';
        }
    }
    if (normalizedPath == normalizedRoot) {
        return true;
    }
    if (normalizedPath.size() <= normalizedRoot.size()) {
        return false;
    }
    if (normalizedPath.compare(0, normalizedRoot.size(), normalizedRoot) != 0) {
        return false;
    }
    // 必须正好落在分隔符边界上：/data2 不算在 /data 里。
    return normalizedPath[normalizedRoot.size()] == '/';
}

}  // namespace paths
}  // namespace script_host
