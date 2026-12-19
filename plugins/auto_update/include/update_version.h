#pragma once

// ============================================================================
//  include/update_version.h —— 更新版本号的严格解析与比较
//
//  更新源版本目录可能叫 `0.4.0` 或 `v0.4.0`；只接受三段十进制数字的语义化版本，
//  其它目录名（含 `v0.1.0` 这种旧版本目录、非 semver 的杂项目录）一律忽略。
//  这里不引入预发布版本语法：当前发布包与目录命名只使用 x.y.z。
// ============================================================================

#include <string>
#include <string_view>

namespace auto_update {

/** @brief 语义化版本号（主.次.修订），纯数据。 */
struct SemVersion {
    int major = 0;  /**< 主版本号。 */
    int minor = 0;  /**< 次版本号。 */
    int patch = 0;  /**< 修订版本号。 */

    /**
     * @brief 转成规范的 `major.minor.patch` 字符串。
     * @return 不带 `v` 前缀的版本文本。
     */
    std::string toString() const;
};

/**
 * @brief 解析不带前缀的严格 semver（`x.y.z`）；不允许多余字符或前导零。
 * @param[in]  text 输入文本（例如 "0.4.0"；"v0.4.0" 不能用这个函数）。
 * @param[out] out  解析结果；失败时保持原值不变。
 * @return true = 合法；false = 非法。
 */
bool parseSemVersion(std::string_view text, SemVersion& out);

/**
 * @brief 解析更新源版本目录名：可选 `v`/`V` 前缀 + 严格 semver。
 * @param[in]  name 目录名（例如 "v0.4.0" / "0.4.0"）。
 * @param[out] out  解析结果；失败时不修改。
 * @return true = 是合法版本目录名。
 */
bool parseVersionDirectoryName(std::string_view name, SemVersion& out);

/**
 * @brief 比较两个版本号。
 * @return <0 = lhs 较小；0 = 相等；>0 = lhs 较大。
 */
int compareSemVersion(const SemVersion& lhs, const SemVersion& rhs);

}  // namespace auto_update
