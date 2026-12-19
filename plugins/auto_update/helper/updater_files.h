#pragma once

// ============================================================================
//  helper/updater_files.h —— 更新助手的 Win32 文件/路径/命令行小工具
//
//  把重试策略（12×150ms 应对杀毒/退出中的句柄）、Win32 错误文案、路径 UTF-8
//  展示、符号链接/重解析点判断与相对路径安全校验集中到一个无状态类，供
//  UpdaterApp 的事务/预检/重启流程共用。
// ============================================================================

#include <cstdint>
#include <filesystem>
#include <string>

namespace auto_update {

/** @brief 更新助手文件/路径/命令行工具（全部为静态方法）。 */
class UpdaterFiles {
public:
    /** @brief 把 Win32 错误码格式化为可读中文（无法格式化时返回错误码）。 */
    static std::string win32ErrorText(std::uint32_t code);

    /** @brief 把宽字符路径转 UTF-8（日志/结果展示用；失败返回占位文本）。 */
    static std::string pathUtf8(const std::filesystem::path& path);

    /** @brief 文件/目录是否存在（不跟随失效链接）。 */
    static bool pathExists(const std::filesystem::path& path);

    /** @brief 是否带重解析点属性（符号链接/junction/挂载点）。 */
    static bool isReparsePoint(const std::filesystem::path& path);

    /** @brief 比较两个路径是否指向同一目录（尽量规范化；失败按词法路径）。 */
    static bool samePath(const std::filesystem::path& lhs, const std::filesystem::path& rhs);

    /** @brief 复制文件并短暂重试共享冲突。 */
    static bool copyFileRetry(const std::filesystem::path& source,
                              const std::filesystem::path& target, bool failIfExists,
                              std::string& error);

    /** @brief MoveFileEx 原子替换并短暂重试文件锁（杀毒/退出中的进程句柄）。 */
    static bool moveReplaceRetry(const std::filesystem::path& source,
                                 const std::filesystem::path& target, std::string& error);

    /** @brief 删除文件并短暂重试；文件原本不存在视为成功。 */
    static bool deleteFileRetry(const std::filesystem::path& path, std::string& error);

    /** @brief 按 Windows 命令行规则给参数加引号。 */
    static std::wstring quoteArgument(const std::wstring& arg);

    /** @brief 校验相对路径组件安全（无 ..、无盘符、无 Windows 非法字符）。 */
    static bool validateRelativePath(const std::filesystem::path& relative, std::string& error);
};

}  // namespace auto_update
