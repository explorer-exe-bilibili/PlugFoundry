#pragma once

// ============================================================================
//  include/notify_request.h —— 通用通知请求（事件 notify.request）的负载校验
//
//  事件主题：notify.request（插件 → notify.main，经事件总线广播）。
//  负载必须是 JSON 对象：
//    {
//      "owner": "<注册方插件 id>",    必填，非空字符串
//      "id":    "<通知类型 id>",      必填，非空字符串
//      "title": "<最终 UTF-8 文本>",  必填，字符串（可为空串，但 title/body 不能全空）
//      "body":  "<最终 UTF-8 文本>"   必填，字符串（可为空串，但 title/body 不能全空）
//    }
//  owner/id 用来查 notify_type_list 注册表（config id = <owner>/<id>）；title/body
//  是调用方已经本地化好的最终文本，notify 原样显示、不二次翻译。通用通知不挂
//  点击动作（Windows 点击时没有可打开的目标，Linux 不添加 default 动作）。
//
//  为什么单独一个模块：Windows 与 Linux 两个后端都要按同一套规则校验，规则只能
//  有一份；放在任一平台文件里都会让另一个平台漂移（STYLE §6.6）。
// ============================================================================

#include <string>

namespace shot {
class Logger;
}  // namespace shot

namespace notify {

/** @brief 一条通过校验的通用通知请求。 */
struct NotifyRequest {
    std::string owner;  /**< 注册方插件 id（非空）。 */
    std::string id;     /**< 通知类型 id（非空）。 */
    std::string title;  /**< 标题：最终 UTF-8 文本，可为空串（与 body 不能同时为空）。 */
    std::string body;   /**< 正文：最终 UTF-8 文本，可为空串（与 title 不能同时为空）。 */
};

/**
 * @brief 解析并校验 notify.request 负载。
 *
 * 非法负载只记中文 WARN 并返回 false，由调用方丢弃；合法时写入 out（仅成功时）。
 * 负载大小由事件总线限制（<= 64 KiB），这里不再另设上限。
 *
 * @param[in]  payload 事件负载字节（可含结尾 NUL，按字符串长度解释）。
 * @param[out] out     校验通过时写入解析结果。
 * @param[in]  log     宿主日志（用于非法负载 WARN）。
 * @return true = 负载合法；false = 非法（已记 WARN）。
 */
bool parseNotifyRequest(const std::string& payload, NotifyRequest& out, const shot::Logger& log);

}  // namespace notify
