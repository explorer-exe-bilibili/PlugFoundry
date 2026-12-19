#pragma once

// ============================================================================
//  include/update_text.h —— UTF-8 / UTF-16 转换工具（Win32 API 用宽字符）
//
//  JSON、事件负载、日志与配置都是 UTF-8；Win32 文件/进程 API 都是
//  UTF-16。所有跨编码边界都走这里，避免在业务代码里散落 MultiByteToWideChar
//  的参数差异（失败时的错误信息要保持可诊断）。
// ============================================================================

#include <string>
#include <string_view>

namespace auto_update {

/** @brief UTF-8 与 UTF-16 互转的纯函数工具（无状态，可任意线程调用）。 */
class TextCodec {
public:
    /**
     * @brief 把 UTF-8 字符串转成 UTF-16。
     * @param[in]  text   UTF-8 文本（允许空串）。
     * @param[out] out    转换结果；失败时清空。
     * @return true = 转换成功；false = 输入不是合法 UTF-8 或内存不足。
     */
    static bool toWide(std::string_view text, std::wstring& out);

    /**
     * @brief 把 UTF-16 字符串转成 UTF-8。
     * @param[in]  text   UTF-16 文本（允许空串）。
     * @param[out] out    转换结果；失败时清空。
     * @return true = 转换成功；false = 转换失败。
     */
    static bool toUtf8(std::wstring_view text, std::string& out);

    /**
     * @brief 规范化文本为 UTF-8（必要时替换非法序列），用于日志/错误消息兜底。
     * @param[in] text 任意 UTF-8 字节串。
     * @return 合法 UTF-8 字符串。
     */
    static std::string sanitizeUtf8(std::string_view text);

    /**
     * @brief 把所有空白（空格/\t/\r/\n）从两端去掉。
     * @param[in] text 输入文本。
     * @return 去掉首尾空白后的拷贝。
     */
    static std::string trim(std::string_view text);
};

}  // namespace auto_update
