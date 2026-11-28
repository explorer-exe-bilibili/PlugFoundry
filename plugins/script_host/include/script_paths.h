// ============================================================================
//  script_host/include/script_paths.h —— 脚本宿主的目录解析与路径工具
//
//  插件侧拿不到宿主的 core::getDataPath()（那是宿主内部实现），所以这里自己按
//  与宿主 src/base.cpp 相同的规则推导：
//    · 数据目录：PLUGFOUNDRY_DATA_DIR 优先（旧 PLUGIN_SHOT_DATA_DIR 兼容回退），
//      否则 Windows = %LOCALAPPDATA%/PlugFoundry、POSIX = $HOME/.PlugFoundry
//      （与宿主落盘位置一致，脚本的 fs 白名单才认得对）；
//    · 图片目录：Windows 用 KnownFolder(FOLDERID_Pictures)（跟随「图片」库重定位），
//      POSIX 走 $XDG_PICTURES_DIR → $HOME/Pictures；
//    · 脚本目录：PLUGFOUNDRY_SCRIPTS_DIR 优先（旧 PLUGIN_SHOT_SCRIPTS_DIR 兼容回退），
//      否则 "<宿主 exe 目录>/scripts" ——插件 DLL 位于 <exe 目录>/plugins 下，所以从 DLL
//      目录向上找一层。
//
//  这里只负责"路径字符串"；文件读写/HTTP 在 script_io.h，避免一个头文件管两件事。
// ============================================================================

#pragma once

#include <filesystem>
#include <string>

namespace script_host {
namespace paths {

#ifdef _WIN32
/**
 * @brief UTF-8 字符串转宽字符串（Windows 文件 API 用）。
 * @param[in] utf8 UTF-8 文本。
 * @return 宽字符文本；转换失败时返回空串。
 */
std::wstring widen(const std::string& utf8);

/**
 * @brief 宽字符串转 UTF-8（Windows 文件 API 返回值转出）。
 * @param[in] wide 宽字符文本。
 * @return UTF-8 文本；转换失败时返回空串。
 */
std::string narrow(const std::wstring& wide);
#endif

/**
 * @brief 把 UTF-8 路径转成 std::filesystem::path（Windows 上走宽字符，避免 ANSI 代码页）。
 * @param[in] utf8 UTF-8 路径。
 * @return 文件系统路径。
 */
std::filesystem::path toPath(const std::string& utf8);

/**
 * @brief 把 std::filesystem::path 转成 UTF-8 字符串（toPath 的逆操作）。
 * @param[in] path 文件系统路径。
 * @return UTF-8 路径文本。
 */
std::string fromPath(const std::filesystem::path& path);

/**
 * @brief 本插件 DLL 所在目录（绝对路径，末尾无分隔符）。
 * @return 目录路径；取不到时返回空串（调用方按"没有脚本目录"降级）。
 */
std::string moduleDirectory();

/**
 * @brief 脚本根目录：PLUGFOUNDRY_SCRIPTS_DIR 优先（旧 PLUGIN_SHOT_SCRIPTS_DIR 兼容回退），
 *        否则 <exe 目录>/scripts。
 *
 * 插件 DLL 在 <exe 目录>/plugins 下时自动上跳一层；其它布局（DLL 与 exe 同目录）
 * 直接用 DLL 所在目录。返回值不保证目录存在（调用方需要区分"空"与"不存在"）。
 *
 * @return 脚本根目录的绝对路径。
 */
std::string scriptsDirectory();

/**
 * @brief 宿主数据目录（与宿主 core::getDataPath 同一套规则）。
 * @return 绝对路径，末尾无分隔符。
 */
std::string dataDirectory();

/**
 * @brief 系统图片目录（与 image_saver 的默认保存目录同一套回退链）。
 * @return 绝对路径；取不到时返回数据目录（宁可受限也不返回空串）。
 */
std::string picturesDirectory();

/**
 * @brief 把可能相对的路径解析成绝对路径并做词法归一化（不要求文件存在）。
 * @param[in] path 输入路径（UTF-8，可为相对路径）。
 * @param[in] base 相对路径的基准目录（UTF-8，绝对路径）。
 * @return 规范化后的绝对路径。
 */
std::string absolutePath(const std::string& path, const std::string& base);

/**
 * @brief 判断 path 是否落在 root 之内（按归一化后的路径前缀判断）。
 *
 * Windows 大小写不敏感；`C:\data2` 不算落在 `C:\data` 内（要求分隔符边界）。
 * @param[in] root 白名单根目录（绝对路径）。
 * @param[in] path 待检查路径（绝对路径，可含 ".."，内部会归一化）。
 * @return true = 在白名单内。
 * @note 只做词法判断，不解析符号链接；符号链接逃逸是 v1 已知限制。
 */
bool isInside(const std::string& root, const std::string& path);

}  // namespace paths
}  // namespace script_host
