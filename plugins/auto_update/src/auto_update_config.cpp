// auto_update 配置声明表与字符串值读写。

#include "auto_update_config.h"

#include <cstring>
#include <iterator>

namespace auto_update {
namespace {

const char kKeyAutoCheck[] = "auto_check";
const char kKeyAutoDownload[] = "auto_download";
const char kKeyAutoInstallOnExit[] = "auto_install_on_exit";

// label / tooltip 是 i18n key；对应文案在 update_lang.cpp 的 kLangTables 里。
const ShotConfigDesc kConfigs[] = {
    {
        .struct_size   = sizeof(ShotConfigDesc),
        .kind          = SHOT_CONFIG_KIND_BOOL,
        .key           = kKeyAutoCheck,
        .label         = "config.auto_check.label",
        .default_value = "1",
        .options       = nullptr,
        .min           = 0.0,
        .max           = 1.0,
        .step          = 1.0,
        .tooltip       = "config.auto_check.tooltip",
    },
    {
        .struct_size   = sizeof(ShotConfigDesc),
        .kind          = SHOT_CONFIG_KIND_BOOL,
        .key           = kKeyAutoDownload,
        .label         = "config.auto_download.label",
        .default_value = "1",
        .options       = nullptr,
        .min           = 0.0,
        .max           = 1.0,
        .step          = 1.0,
        .tooltip       = "config.auto_download.tooltip",
    },
    {
        .struct_size   = sizeof(ShotConfigDesc),
        .kind          = SHOT_CONFIG_KIND_BOOL,
        .key           = kKeyAutoInstallOnExit,
        .label         = "config.auto_install_on_exit.label",
        .default_value = "0",
        .options       = nullptr,
        .min           = 0.0,
        .max           = 1.0,
        .step          = 1.0,
        .tooltip       = "config.auto_install_on_exit.tooltip",
    },
};

/** @brief 大小写不敏感比较 ASCII 字符串。 */
bool equalsIgnoreCase(const char* lhs, const char* rhs) {
    if (lhs == nullptr || rhs == nullptr) {
        return false;
    }
    while (*lhs != '\0' && *rhs != '\0') {
        char a = *lhs++;
        char b = *rhs++;
        if (a >= 'A' && a <= 'Z') {
            a = static_cast<char>(a - 'A' + 'a');
        }
        if (b >= 'A' && b <= 'Z') {
            b = static_cast<char>(b - 'A' + 'a');
        }
        if (a != b) {
            return false;
        }
    }
    return *lhs == '\0' && *rhs == '\0';
}

/** @brief 解析 BOOL 字符串值。 */
bool parseBoolValue(const char* value, bool& out) {
    if (value == nullptr) {
        return false;
    }
    if (std::strcmp(value, "1") == 0 || equalsIgnoreCase(value, "true")) {
        out = true;
        return true;
    }
    if (std::strcmp(value, "0") == 0 || equalsIgnoreCase(value, "false")) {
        out = false;
        return true;
    }
    return false;
}

}  // namespace

std::uint32_t AutoUpdateConfig::configCount() const noexcept {
    return static_cast<std::uint32_t>(std::size(kConfigs));
}

std::int32_t AutoUpdateConfig::copyValue(const char* value, char* buf, std::uint32_t bufSize) {
    if (value == nullptr) {
        return -1;
    }
    const std::size_t length = std::strlen(value);
    if (length > 0x7FFFFFFFu) {
        return -1;
    }
    const auto result = static_cast<std::int32_t>(length);
    if (buf == nullptr) {
        return result;
    }
    if (bufSize <= length) {
        return -1;
    }
    std::memcpy(buf, value, length);
    buf[length] = '\0';
    return result;
}

std::int32_t AutoUpdateConfig::copyDesc(const ShotConfigDesc* src, ShotConfigDesc* out) {
    if (src == nullptr || out == nullptr) {
        return 1;
    }
    if (out->struct_size < sizeof(ShotConfigDesc)) {
        return 2;
    }
    *out = *src;
    return 0;
}

std::int32_t AutoUpdateConfig::configDesc(std::uint32_t index, ShotConfigDesc* out) const {
    if (out == nullptr || index >= std::size(kConfigs)) {
        return 1;
    }
    return copyDesc(&kConfigs[index], out);
}

std::int32_t AutoUpdateConfig::getValue(const char* key, char* buf, std::uint32_t bufSize) const {
    if (key == nullptr) {
        return -1;
    }
    if (std::strcmp(key, kKeyAutoCheck) == 0) {
        return copyValue(autoCheck() ? "1" : "0", buf, bufSize);
    }
    if (std::strcmp(key, kKeyAutoDownload) == 0) {
        return copyValue(autoDownload() ? "1" : "0", buf, bufSize);
    }
    if (std::strcmp(key, kKeyAutoInstallOnExit) == 0) {
        return copyValue(autoInstallOnExit() ? "1" : "0", buf, bufSize);
    }
    return -1;
}

std::int32_t AutoUpdateConfig::setValue(const char* key, const char* value) {
    if (key == nullptr || value == nullptr) {
        return -1;
    }
    bool parsed = false;
    if (!parseBoolValue(value, parsed)) {
        return -1;
    }
    if (std::strcmp(key, kKeyAutoCheck) == 0) {
        m_autoCheck.store(parsed, std::memory_order_relaxed);
        return 0;
    }
    if (std::strcmp(key, kKeyAutoDownload) == 0) {
        m_autoDownload.store(parsed, std::memory_order_relaxed);
        return 0;
    }
    if (std::strcmp(key, kKeyAutoInstallOnExit) == 0) {
        m_autoInstallOnExit.store(parsed, std::memory_order_relaxed);
        return 0;
    }
    return -1;
}

}  // namespace auto_update
