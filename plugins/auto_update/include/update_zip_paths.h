#pragma once

// ============================================================================
//  include/update_zip_paths.h —— ZIP 条目路径安全规则（miniz 解包适配层）
//
//  路径检查独立成文件，便于审计"拒绝什么"：绝对路径/盘符/ADS/..、空组件、
//  Windows 保留设备名/非法字符/尾点尾空格、大小写不敏感重复与文件目录冲突；
//  `\` 统一成 `/` 以兼容 Windows .NET 打包器写出的条目名。
// ============================================================================

#include <cstdint>
#include <string>
#include <vector>

namespace auto_update {

/** @brief 从 ZIP 中央目录读出的条目（路径已按安全规则规范化/剥离顶层目录）。 */
struct ZipEntry {
    std::string rawName; /**< 规范化分隔符后的原始文件名（/ 分隔）。 */
    std::string path;    /**< 剥离顶层目录后的相对路径（无尾 /）；空 = 顶层包装目录自身。 */
    std::uint32_t index = 0; /**< 中央目录索引（传给 miniz 解压）。 */
    bool isDir = false; /**< 是否目录条目。 */
    std::uint64_t uncompressedSize = 0; /**< 声明解压大小。 */
};

/** @brief ZIP 条目路径校验/布局规范化规则（无状态静态方法）。 */
class ZipPathRules {
public:
    /**
     * @brief 校验并规范化一个 ZIP 条目名。
     * @param[in]  rawName  原始名（`\` 会统一为 `/`）。
     * @param[in]  isDir    是否目录条目。
     * @param[out] normalized 规范化后的相对路径（无尾 /）。
     * @param[out] error    失败原因（中文）。
     * @return true = 合法。
     */
    static bool normalizeEntryName(const std::string& rawName, bool isDir,
                                   std::string& normalized, std::string& error);

    /**
     * @brief 若所有条目都在同一个顶层目录下则剥掉它（平铺布局保持不变）。
     * @return true = 布局可继续；false = 结构矛盾。
     */
    static bool stripTopLevelDirectory(std::vector<ZipEntry>& entries, std::string& error);

    /**
     * @brief 检查路径唯一性（大小写不敏感）与文件/目录冲突。
     * @return true = 无冲突。
     */
    static bool validateUniquePaths(const std::vector<ZipEntry>& entries, std::string& error);
};

}  // namespace auto_update
