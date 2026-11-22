// ============================================================================
//  script_host/include/script_io.h —— 脚本受限文件操作与 HTTP 请求
//
//  脚本 API 的 host.fs.* / host.http.request 落在这里：不依赖 Lua，纯 C++ 实现，
//  方便单测与替换。安全边界：
//    · fs 只能碰「数据目录 / 图片目录 / scripts 目录」三者之内（词法前缀判断，
//      符号链接逃逸是 v1 已知限制）；
//    · 单次读文件上限 kMaxReadBytes，避免脚本一条 read 把宿主内存打爆；
//    · HTTP 用 WinHTTP 同步请求，超时上限 kMaxHttpTimeoutMs，不做长轮询/流式。
//
//  所有函数都以"不抛异常"为契约：失败通过返回值 + error 文本表达。
// ============================================================================

#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace script_host {

/** @brief 脚本 fs 白名单的三个根目录（绝对路径，末尾无分隔符）。 */
struct SandboxPaths {
    std::string data;     /**< 宿主数据目录 */
    std::string pictures; /**< 系统图片目录 */
    std::string scripts;  /**< 脚本根目录 */
};

/** @brief 单次 host.fs.read 允许的最大字节数（超过返回错误，不截断）。 */
constexpr std::uintmax_t kMaxReadBytes = 32ull * 1024 * 1024;

/** @brief host.http.request 的超时上限（毫秒）：v1 不允许无限等待。 */
constexpr int kMaxHttpTimeoutMs = 30000;

/** @brief host.fs.list 返回的一条目录项。 */
struct DirectoryEntry {
    std::string name; /**< 文件名（目录带结尾 "/"，方便脚本一眼区分） */
};

/**
 * @brief 把一个脚本传入的路径解析进白名单，并做归一化。
 *
 * 相对路径以数据目录为基准（脚本最常用"自己的数据文件"）。路径归一化后必须
 * 落在三个白名单根之一内，否则返回 false + error。
 *
 * @param[in]  roots 白名单根目录。
 * @param[in]  path  脚本传入的路径（UTF-8，可相对）。
 * @param[out] out   归一化后的绝对路径。
 * @param[out] error 失败原因（中文，会回给脚本）。
 * @return true = 路径在白名单内。
 */
bool resolveSandboxPath(const SandboxPaths& roots, const std::string& path, std::string& out,
                        std::string& error);

/**
 * @brief 读一个文本/二进制文件（有大小上限）。
 * @param[in]  path  已通过 resolveSandboxPath 的绝对路径。
 * @param[out] out   文件内容。
 * @param[out] error 失败原因。
 * @return true = 读取成功。
 */
bool readFile(const std::string& path, std::string& out, std::string& error);

/**
 * @brief 写一个文件（必要时创建父目录，覆盖已有文件）。
 * @param[in]  path  已通过 resolveSandboxPath 的绝对路径。
 * @param[in]  data  要写入的字节。
 * @param[out] error 失败原因。
 * @return true = 写入成功。
 */
bool writeFile(const std::string& path, const std::string& data, std::string& error);

/**
 * @brief 判断文件/目录是否存在。
 * @param[in] path 绝对路径。
 * @return true = 存在（文件或目录）。
 */
bool pathExists(const std::string& path);

/**
 * @brief 移动/重命名文件或目录（目标存在时失败，不做覆盖）。
 * @param[in]  source 源路径。
 * @param[in]  target 目标路径。
 * @param[out] error  失败原因。
 * @return true = 移动成功。
 */
bool movePath(const std::string& source, const std::string& target, std::string& error);

/**
 * @brief 创建目录（含不存在的父目录；已存在视为成功）。
 * @param[in]  path  目录路径。
 * @param[out] error 失败原因。
 * @return true = 目录存在。
 */
bool makeDirectory(const std::string& path, std::string& error);

/**
 * @brief 列目录内容（按名字排序，目录名带结尾 "/"）。
 * @param[in]  path    目录绝对路径。
 * @param[out] entries 目录项。
 * @param[out] error   失败原因。
 * @return true = 列举成功。
 */
bool listDirectory(const std::string& path, std::vector<DirectoryEntry>& entries,
                   std::string& error);

/** @brief 一次同步 HTTP 请求（host.http.request 的参数）。 */
struct HttpRequest {
    std::string method;                         /**< 方法，默认 "GET"（内部会转大写） */
    std::string url;                            /**< http:// 或 https:// 的完整 URL */
    std::string body;                           /**< 请求体；空 = 无请求体 */
    std::vector<std::pair<std::string, std::string>> headers; /**< 附加请求头 */
    int timeoutMs = 10000;                      /**< 超时毫秒（1..kMaxHttpTimeoutMs） */
};

/** @brief 一次同步 HTTP 请求的结果。 */
struct HttpResponse {
    int status = 0;     /**< HTTP 状态码 */
    std::string body;   /**< 响应体（可能为空） */
};

/**
 * @brief 发一次同步 HTTP(S) 请求（v1 只在 Windows 上实现，其它平台返回错误）。
 *
 * @param[in]  request 请求参数。
 * @param[out] response 响应结果。
 * @param[out] error   失败原因。
 * @return true = 拿到了 HTTP 响应（状态码非 2xx 也算拿到了）。
 * @note 同步阻塞调用线程；脚本运行在脚本线程上，不能用于长轮询。
 */
bool httpRequest(const HttpRequest& request, HttpResponse& response, std::string& error);

}  // namespace script_host
