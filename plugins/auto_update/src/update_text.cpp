// UTF-8 / UTF-16 转换实现：只在这里包含 <windows.h>，业务代码看不到 Win32 类型。

#include "update_text.h"

#include <climits>
#include <windows.h>

namespace auto_update {

bool TextCodec::toWide(std::string_view text, std::wstring& out) {
    out.clear();
    if (text.empty()) {
        return true;
    }
    if (text.size() > static_cast<std::size_t>(INT_MAX)) {
        return false;
    }
    const int sourceLen = static_cast<int>(text.size());
    const int needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), sourceLen,
                                           nullptr, 0);
    if (needed <= 0) {
        return false;
    }
    out.resize(static_cast<std::size_t>(needed));
    const int written = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), sourceLen,
                                            out.data(), needed);
    if (written != needed) {
        out.clear();
        return false;
    }
    return true;
}

bool TextCodec::toUtf8(std::wstring_view text, std::string& out) {
    out.clear();
    if (text.empty()) {
        return true;
    }
    if (text.size() > static_cast<std::size_t>(INT_MAX)) {
        return false;
    }
    const int sourceLen = static_cast<int>(text.size());
    const int needed = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), sourceLen,
                                           nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return false;
    }
    out.resize(static_cast<std::size_t>(needed));
    const int written = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), sourceLen,
                                            out.data(), needed, nullptr, nullptr);
    if (written != needed) {
        out.clear();
        return false;
    }
    return true;
}

std::string TextCodec::sanitizeUtf8(std::string_view text) {
    // 错误消息可能夹带对端返回的任意字节（例如网关 HTML 被截断在多字节字符中间）；
    // 直接进 JSON 会抛异常或让日志乱码，这里统一替换成 U+FFFD。
    std::string out;
    out.reserve(text.size());
    const std::size_t size = text.size();
    std::size_t index = 0;
    while (index < size) {
        const auto byte = static_cast<unsigned char>(text[index]);
        std::size_t length = 0;
        if (byte < 0x80) {
            out.push_back(static_cast<char>(byte));
            ++index;
            continue;
        }
        if ((byte & 0xE0) == 0xC0) {
            length = 2;
        } else if ((byte & 0xF0) == 0xE0) {
            length = 3;
        } else if ((byte & 0xF8) == 0xF0) {
            length = 4;
        } else {
            out += "\xEF\xBF\xBD";
            ++index;
            continue;
        }
        if (index + length > size) {
            out += "\xEF\xBF\xBD";
            break;
        }
        bool valid = true;
        for (std::size_t offset = 1; offset < length; ++offset) {
            const auto continuation = static_cast<unsigned char>(text[index + offset]);
            if ((continuation & 0xC0) != 0x80) {
                valid = false;
                break;
            }
        }
        if (!valid) {
            out += "\xEF\xBF\xBD";
            ++index;
            continue;
        }
        out.append(text.substr(index, length));
        index += length;
    }
    return out;
}

std::string TextCodec::trim(std::string_view text) {
    std::size_t begin = 0;
    std::size_t end = text.size();
    const auto isSpace = [](char c) {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n';
    };
    while (begin < end && isSpace(text[begin])) {
        ++begin;
    }
    while (end > begin && isSpace(text[end - 1])) {
        --end;
    }
    return std::string(text.substr(begin, end - begin));
}

}  // namespace auto_update
