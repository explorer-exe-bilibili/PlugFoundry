// 严格 semver 解析与比较；只处理更新源目录/清单里的 x.y.z。

#include "update_version.h"

#include <cstddef>

namespace auto_update {
namespace {

/** @brief 解析一个十进制非负整数段（不允许前导零，除非就是 "0"）。 */
bool parseNumber(std::string_view text, int& value) {
    if (text.empty() || text.size() > 9) {
        return false;
    }
    if (text.size() > 1 && text[0] == '0') {
        return false;
    }
    int parsed = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') {
            return false;
        }
        parsed = parsed * 10 + (c - '0');
    }
    value = parsed;
    return true;
}

}  // namespace

bool parseSemVersion(std::string_view text, SemVersion& out) {
    const std::size_t first = text.find('.');
    if (first == std::string_view::npos) {
        return false;
    }
    const std::size_t second = text.find('.', first + 1);
    if (second == std::string_view::npos) {
        return false;
    }
    if (text.find('.', second + 1) != std::string_view::npos) {
        return false;
    }
    int major = 0;
    int minor = 0;
    int patch = 0;
    if (!parseNumber(text.substr(0, first), major) ||
        !parseNumber(text.substr(first + 1, second - first - 1), minor) ||
        !parseNumber(text.substr(second + 1), patch)) {
        return false;
    }
    out.major = major;
    out.minor = minor;
    out.patch = patch;
    return true;
}

bool parseVersionDirectoryName(std::string_view name, SemVersion& out) {
    if (name.empty()) {
        return false;
    }
    if (name.front() == 'v' || name.front() == 'V') {
        name.remove_prefix(1);
    }
    return parseSemVersion(name, out);
}

int compareSemVersion(const SemVersion& lhs, const SemVersion& rhs) {
    if (lhs.major != rhs.major) {
        return lhs.major < rhs.major ? -1 : 1;
    }
    if (lhs.minor != rhs.minor) {
        return lhs.minor < rhs.minor ? -1 : 1;
    }
    if (lhs.patch != rhs.patch) {
        return lhs.patch < rhs.patch ? -1 : 1;
    }
    return 0;
}

std::string SemVersion::toString() const {
    return std::to_string(major) + "." + std::to_string(minor) + "." + std::to_string(patch);
}

}  // namespace auto_update
