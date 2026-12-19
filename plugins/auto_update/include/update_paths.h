#pragma once

// ============================================================================
//  include/update_paths.h —— 更新数据目录、文件读写与时间工具
//
//  数据目录：优先环境变量 PLUGFOUNDRY_DATA_DIR（测试隔离），否则
//  %LOCALAPPDATA%\PlugFoundry。所有更新文件都在 <数据目录>\updates\ 下：
//    · state.json                 跨重启状态（last_checked_at / staged_version…）
//    · result.json                更新助手最近一次安装结果（助手写、下次启动读）
//    · updater.log                助手日志（追加）
//    · <version>\*.part           下载中的压缩包（可 Range 续传）
//    · <version>\PlugFoundry-<v>-win64.zip  校验通过的压缩包
//    · <version>\stage\           严格解包后的待安装目录（helper 只读取这里）
//    · backups\<version>-<stamp>\ 覆盖前备份与回滚源
//
//  所有路径在 JSON/事件/日志里以 UTF-8 暴露；文件系统 API 用宽字符路径，
//  转换统一走 TextCodec。
// ============================================================================

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace auto_update {

/** @brief 更新目录/文件/时间辅助（无状态静态函数，可任意线程调用）。 */
class UpdatePaths {
public:
    /**
     * @brief 解析更新数据目录（不创建目录）。
     * @param[out] out   数据目录绝对路径。
     * @param[out] error 失败原因（UTF-8）。
     * @return true = 已解析；false = 环境变量/目录无效。
     */
    static bool resolveDataDir(std::filesystem::path& out, std::string& error);

    /**
     * @brief 确保目录存在（递归创建）。
     * @param[in]  dir   目标目录。
     * @param[out] error 失败原因（UTF-8）。
     * @return true = 目录可用；false = 创建失败。
     */
    static bool ensureDirectory(const std::filesystem::path& dir, std::string& error);

    /**
     * @brief 把文件系统路径转成 UTF-8 文本（用于 JSON / 事件 / 日志）。
     * @param[in]  path 路径。
     * @param[out] out  UTF-8 结果；失败时清空。
     * @return true = 成功。
     */
    static bool pathToUtf8(const std::filesystem::path& path, std::string& out);

    /**
     * @brief 把 UTF-8 文本转成文件系统路径。
     * @param[in]  text UTF-8 路径。
     * @param[out] out  结果路径；失败时清空。
     * @return true = 成功。
     */
    static bool utf8ToPath(std::string_view text, std::filesystem::path& out);

    /**
     * @brief 读取小文件全部内容（带大小上限）。
     * @param[in]  path     文件路径。
     * @param[in]  maxBytes 允许的最大字节数。
     * @param[out] out      文件内容。
     * @param[out] error    失败原因（UTF-8）。
     * @return true = 读取成功。
     */
    static bool readFileBytes(const std::filesystem::path& path, std::uint64_t maxBytes,
                              std::string& out, std::string& error);

    /**
     * @brief 原子写 UTF-8 文本文件：写同目录临时文件 → MoveFileEx 替换。
     * @param[in]  path  目标路径（父目录不存在时自动创建）。
     * @param[in]  text  文件内容。
     * @param[out] error 失败原因（UTF-8）。
     * @return true = 已原子替换。
     */
    static bool writeFileAtomic(const std::filesystem::path& path, std::string_view text,
                                std::string& error);

    /**
     * @brief 递归删除目录（不存在视为成功）。
     * @param[in]  dir   目标目录。
     * @param[out] error 失败原因（UTF-8，可为 nullptr）。
     * @return true = 目录已不存在。
     */
    static bool removeDirectory(const std::filesystem::path& dir, std::string* error);

    /** @brief 路径是否存在且为普通文件（不跟随重解析点视为不可信，调用方另行处理）。 */
    static bool isRegularFile(const std::filesystem::path& path);

    /** @brief 路径是否存在且为目录。 */
    static bool isDirectory(const std::filesystem::path& path);

    /**
     * @brief 检查待安装目录是否具备顶层 PlugFoundry.exe、PlugFoundryUpdater.exe 与 plugins\。
     * @param[in] stageDir 解包后的 stage 目录。
     * @return true = 结构满足增量安装要求。
     */
    static bool isValidStage(const std::filesystem::path& stageDir);

    /** @brief 当前 Unix 时间（秒）。 */
    static std::int64_t unixNow();

    /** @brief 适合做备份目录名的紧凑时间戳（本地时间 yyyyMMdd-HHmmss）。 */
    static std::string compactTimestamp();

    /** @brief 日志用本地时间（yyyy-MM-dd HH:mm:ss.zzz）。 */
    static std::string logTimestamp();

    /** @brief <dataDir>/updates。 */
    static std::filesystem::path updatesDir(const std::filesystem::path& dataDir);
    /** @brief <dataDir>/updates/<version>。 */
    static std::filesystem::path versionDir(const std::filesystem::path& dataDir,
                                            const std::string& version);
    /** @brief <dataDir>/updates/<version>/stage。 */
    static std::filesystem::path stageDir(const std::filesystem::path& dataDir,
                                          const std::string& version);
    /** @brief <dataDir>/updates/state.json。 */
    static std::filesystem::path stateFile(const std::filesystem::path& dataDir);
    /** @brief <dataDir>/updates/result.json。 */
    static std::filesystem::path resultFile(const std::filesystem::path& dataDir);
    /** @brief <dataDir>/updates/updater.log。 */
    static std::filesystem::path updaterLogFile(const std::filesystem::path& dataDir);
    /** @brief <dataDir>/updates/backups/<version>-<stamp>。 */
    static std::filesystem::path backupDir(const std::filesystem::path& dataDir,
                                           const std::string& version);
};

}  // namespace auto_update
