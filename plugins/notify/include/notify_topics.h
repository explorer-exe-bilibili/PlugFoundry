#pragma once

// ============================================================================
//  include/notify_topics.h —— 通知插件用到的事件主题常量
//
//  为什么单独一个头：Windows 与 Linux 两个后端、类型注册表与请求解析都要引用
//  同一批主题字符串；各写一份容易在改协议时漏掉其中一个平台（STYLE §6.6：共享
//  声明不要靠复制粘贴）。主题的完整语义见 README §3 与 document/EVENT_BUS.md。
// ============================================================================

namespace notify {

/** @brief 订阅：截屏落盘成功（JSON {"path","width","height","processors"}）。 */
inline constexpr char kTopicCaptureDone[] = "capture.done";
/** @brief 订阅：截屏某个阶段失败（JSON {"stage","reason"}）。 */
inline constexpr char kTopicCaptureFailed[] = "capture.failed";
/** @brief 订阅：其它插件请求显示一条通用通知（见 README §3.4）。 */
inline constexpr char kTopicNotifyRequest[] = "notify.request";
/** @brief 订阅：宿主通知列表内容变化（负载 {"list":"<list id>"}）。 */
inline constexpr char kTopicListsChanged[] = "lists.changed";
/** @brief 发布：请求宿主写值/重建 config_list（本插件只用空 changes 触发重建）。 */
inline constexpr char kTopicListsUpdate[] = "lists.update";
/**
 * @brief 订阅：宿主即将退出（托盘"退出"菜单发布）。
 *
 * 本插件没有 ui_provider，收不到 post_to_plugin 的 host.shutdown；用 app.quit
 * 事件提前收 Windows 通知线程，destroy 路径的 stop() 仍然是最后兜底。
 */
inline constexpr char kTopicAppQuit[] = "app.quit";

}  // namespace notify
