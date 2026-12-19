#include "host/base.h"

#include <cstdint>
#include <cstdlib>
#include <string>

#ifdef _WIN32
#include <windows.h>
#include <ShlObj_core.h>
#elif defined(__APPLE__)
#include <mach-o/dyld.h>

#include <climits>
#else
#include <unistd.h>
#endif

namespace {

#ifdef _WIN32
/** @brief 用户数据目录名：Windows 下是 %LOCALAPPDATA%\\PlugFoundry。 */
constexpr char kDataDirName[] = "PlugFoundry";
#else
/** @brief 用户数据目录名：POSIX 下是隐藏目录（$HOME/.PlugFoundry）。 */
constexpr char kDataDirName[] = ".PlugFoundry";
#endif

/** @brief 数据目录覆盖变量（隔离测试与便携模式用）。 */
constexpr char kDataDirEnv[] = "PLUGFOUNDRY_DATA_DIR";

/**
 * @brief 读环境变量。
 * @param[in] name 变量名。
 * @return 变量值；未设置或为空串时返回 nullptr（空串视为未设置）。
 */
const char* readEnv(const char* name) {
    const char* value = std::getenv(name);
    return (value != nullptr && value[0] != '\0') ? value : nullptr;
}

/**
 * @brief 去掉末尾的路径分隔符；Windows 盘根（"C:\\"）保留分隔符。
 * @param[in] text 路径文本。
 * @return 去掉末尾分隔符后的文本（原地修改的副本）。
 */
std::string stripTrailingSeparators(std::string text) {
    while (text.size() > 1) {
        const char last = text.back();
        if (last != '\\' && last != '/') {
            break;
        }
        if (text.size() == 3 && text[1] == ':') {
            break;  // "C:\\" 这类盘根不再删
        }
        text.pop_back();
    }
    return text;
}

/**
 * @brief 用户目录的父路径：Windows 为 %LOCALAPPDATA%，POSIX 为 $HOME。
 * @return 路径（末尾无分隔符）；取不到时返回空串。
 */
std::string userBaseDirectory() {
#ifdef _WIN32
    char buffer[MAX_PATH] = {};
    // KnownFolder API 失败在精简容器/服务账号里会出现：退回环境变量，至少不丢用户配置。
    if (SUCCEEDED(SHGetFolderPathA(nullptr, CSIDL_LOCAL_APPDATA, nullptr, SHGFP_TYPE_CURRENT,
                                   buffer)) &&
        buffer[0] != '\0') {
        return stripTrailingSeparators(std::string(buffer));
    }
    if (const char* localAppData = readEnv("LOCALAPPDATA")) {
        return stripTrailingSeparators(localAppData);
    }
    return {};
#else
    if (const char* home = readEnv("HOME")) {
        return stripTrailingSeparators(home);
    }
    return {};
#endif
}

/** @brief 默认数据目录；父路径取不到时退回当前目录下的相对路径。 */
std::string defaultDataPath() {
    const std::string base = userBaseDirectory();
    return (base.empty() ? std::string(".") : base) + "/" + kDataDirName;
}

}  // namespace

namespace core{
    std::string appPath;
    std::string dataPath;

    void getAppPath(){
#ifdef _WIN32
        //用Windows API获取当前程序的路径
        char buffer[MAX_PATH];
        GetModuleFileNameA(NULL, buffer, MAX_PATH);
        std::string path(buffer);
        path = path.substr(0, path.find_last_of("\\/"));
        appPath = path;
#else
        // POSIX 没有统一的"当前可执行文件" API：macOS 走 dyld，Linux 读 /proc/self/exe。
        // 两者都可能失败（无 /proc 的容器、被删除的 exe），失败时 appPath 保持空串，
        // 下面的 .back() 必须先判空 —— 否则空串 back() 是未定义行为（实测 macOS 直接崩）。
        std::string path;
#if defined(__APPLE__)
        // _NSGetExecutablePath 不保证返回绝对路径（可能含 "." / ".." / 符号链接），
        // 用 realpath 归一化；归一化失败就退回 dyld 给的原串，至少不是空。
        char rawPath[PATH_MAX] = {};
        std::uint32_t rawSize = sizeof(rawPath);
        if (_NSGetExecutablePath(rawPath, &rawSize) == 0) {
            char resolvedPath[PATH_MAX] = {};
            if (realpath(rawPath, resolvedPath) != nullptr) {
                path = resolvedPath;
            } else {
                path = rawPath;
            }
        }
#else
        char buffer[1024];
        const ssize_t len = readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);
        if (len != -1) {
            buffer[len] = '\0';  // readlink 不补 NUL 结尾
            path = buffer;
        }
#endif
        if (!path.empty()) {
            appPath = path.substr(0, path.find_last_of("\\/"));
        }
#endif
        if(!appPath.empty() && (appPath.back()=='\\'||appPath.back()=='/')) appPath.pop_back();
    }

    void getDataPath(){
        // 隔离测试 / 便携模式：环境变量优先。自检模式（--test-plugin）必须在调用本函数
        // 之前把它指向临时目录，否则日志与配置会落到用户真实数据目录里；Windows 与
        // POSIX 都要认，Linux 的 CI/容器里同样靠它隔离。空串视为未设置，保持原行为。
        const char* overridePath = readEnv(kDataDirEnv);
        if (overridePath != nullptr) {
            dataPath = overridePath;
        } else {
            dataPath = defaultDataPath();
        }
        // 末尾分隔符一律去掉；用 while 是为了让环境变量里手写的 "dir//" 也归一化。
        dataPath = stripTrailingSeparators(dataPath);
    }
}
