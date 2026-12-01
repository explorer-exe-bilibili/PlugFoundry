#include "host/base.h"

#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>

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
/** @brief 用户数据目录名：新品牌（%LOCALAPPDATA%\\PlugFoundry）。 */
constexpr char kDataDirName[] = "PlugFoundry";
/** @brief 0.2.x 及更早版本的数据目录名，一次性迁移的来源。 */
constexpr char kLegacyDataDirName[] = "plugin-shot";
#else
/** @brief 用户数据目录名：POSIX 下是隐藏目录（$HOME/.PlugFoundry）。 */
constexpr char kDataDirName[] = ".PlugFoundry";
/** @brief 0.2.x 及更早版本的隐藏目录名，一次性迁移的来源。 */
constexpr char kLegacyDataDirName[] = ".plugin-shot";
#endif

/** @brief 数据目录覆盖变量：新名优先（文档/--help 只展示新名）。 */
constexpr char kDataDirEnv[] = "PLUGFOUNDRY_DATA_DIR";
/** @brief 旧版本数据目录变量：只在未设置新变量时作兼容回退。 */
constexpr char kLegacyDataDirEnv[] = "PLUGIN_SHOT_DATA_DIR";

/**
 * @brief 读环境变量。
 * @param[in] name 变量名。
 * @return 变量值；未设置或为空串时返回 nullptr（空串视为未设置，与旧行为一致）。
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

/** @brief 默认（新品牌）数据目录；父路径取不到时退回当前目录下的相对路径。 */
std::string defaultDataPath() {
    const std::string base = userBaseDirectory();
    return (base.empty() ? std::string(".") : base) + "/" + kDataDirName;
}

/** @brief 旧品牌数据目录（只在迁移/回退时使用）；父路径取不到时返回空串。 */
std::string legacyDataPath() {
    const std::string base = userBaseDirectory();
    return base.empty() ? std::string() : base + "/" + kLegacyDataDirName;
}

/**
 * @brief 判断路径是否为已存在的目录（不抛异常）。
 * @param[in] path 路径文本。
 * @return true = 是目录。
 */
bool isExistingDirectory(const std::string& path) {
    std::error_code ec;
    return std::filesystem::is_directory(path, ec) && !ec;
}

/**
 * @brief 一次性迁移旧数据目录：把 0.2.x 的 plugin-shot 目录搬到 PlugFoundry。
 *
 * 触发条件由调用方保证：新目录不存在且旧目录存在。先尝试整体改名（同卷、原子、
 * 保留时间戳）；改名失败（跨卷/旧版本宿主还占着日志句柄）再退化为逐项复制，只有
 * 复制完整才删旧目录。任何一步失败都不删旧目录，由调用方回退读旧目录，保证数据
 * 不丢、宿主仍可使用。
 *
 * @param[in]  legacy  旧数据目录（已存在）。
 * @param[in]  target  新数据目录（不存在）。
 * @param[out] notice  迁移成功时的 INFO 文本。
 * @param[out] warning 迁移失败/只能回退时的 WARN 文本。
 * @return true = 已迁移到新目录；false = 迁移失败，应继续使用旧目录。
 */
bool migrateLegacyDataDir(const std::string& legacy, const std::string& target,
                          std::string& notice, std::string& warning) {
    std::error_code renameError;
    std::filesystem::rename(legacy, target, renameError);
    if (!renameError) {
        notice = "已迁移旧数据目录 " + legacy + " -> " + target;
        return true;
    }

    // 改名失败：跨卷或旧进程占用。退化为逐项复制（新目录里若有半成品也一并补齐）。
    std::error_code createError;
    std::filesystem::create_directories(target, createError);
    if (createError) {
        warning = "数据目录迁移失败（无法创建 " + target + "：" + createError.message() +
                  "），继续使用旧目录 " + legacy;
        return false;
    }

    bool copiedOk = true;
    std::error_code iterateError;
    std::filesystem::directory_iterator it(legacy, iterateError);
    const std::filesystem::directory_iterator end;
    for (; copiedOk && !iterateError && it != end; it.increment(iterateError)) {
        std::error_code copyError;
        std::filesystem::copy(it->path(), std::filesystem::path(target) / it->path().filename(),
                              std::filesystem::copy_options::recursive |
                                  std::filesystem::copy_options::overwrite_existing,
                              copyError);
        if (copyError) {
            warning = "数据目录迁移失败（复制 " + it->path().string() + " 时：" +
                      copyError.message() + "），继续使用旧目录 " + legacy;
            copiedOk = false;
        }
    }
    if (iterateError) {
        warning = "数据目录迁移失败（遍历 " + legacy + " 时：" + iterateError.message() +
                  "），继续使用旧目录 " + legacy;
        copiedOk = false;
    }
    if (!copiedOk) {
        // 清掉半成品新目录（旧目录原样保留），下次启动还会再试一次迁移。
        std::error_code removeError;
        std::filesystem::remove_all(target, removeError);
        return false;
    }

    // 复制完整：尽力删旧目录；删不掉（例如句柄占用）也无妨——新目录已存在，
    // 下次启动不会再迁移，旧目录相当于一份备份。
    std::error_code removeError;
    std::filesystem::remove_all(legacy, removeError);
    notice = "已迁移旧数据目录 " + legacy + " -> " + target;
    if (removeError) {
        notice += "（旧目录删除失败，已保留副本：" + removeError.message() + "）";
    }
    return true;
}

}  // namespace

namespace core{
    std::string appPath;
    std::string dataPath;
    std::string dataPathNotice;
    bool dataPathNoticeIsWarning = false;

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
        // 0.3.0 起变量改名为 PLUGFOUNDRY_DATA_DIR；旧 PLUGIN_SHOT_DATA_DIR 只作兼容
        // 回退（新变量已设置时优先），文档与 --help 只展示新名。
        const char* overridePath = readEnv(kDataDirEnv);
        if (overridePath == nullptr) {
            overridePath = readEnv(kLegacyDataDirEnv);
        }
        if (overridePath != nullptr) {
            dataPath = overridePath;
        } else {
            // 默认位置从 %LOCALAPPDATA%\plugin-shot 改为 %LOCALAPPDATA%\PlugFoundry：
            // 新目录不存在、旧目录存在时做一次性迁移（详见 migrateLegacyDataDir）。
            // 迁移失败就回退旧目录，保证升级后配置/日志/语言包不丢、宿主照常可用。
            const std::string target = defaultDataPath();
            const std::string legacy = legacyDataPath();
            dataPathNotice.clear();
            dataPathNoticeIsWarning = false;
            if (!isExistingDirectory(target) && !legacy.empty() && isExistingDirectory(legacy)) {
                std::string notice;
                std::string warning;
                if (migrateLegacyDataDir(legacy, target, notice, warning)) {
                    dataPath = target;
                    dataPathNotice = notice;
                } else {
                    dataPath = legacy;
                    dataPathNotice = warning;
                    dataPathNoticeIsWarning = true;
                }
            } else {
                dataPath = target;
            }
        }
        // 末尾分隔符一律去掉；用 while 是为了让环境变量里手写的 "dir//" 也归一化。
        dataPath = stripTrailingSeparators(dataPath);
    }
}
