#pragma once

// ============================================================================
//  include/tray_hotkey_plugin.h —— 「零能力插件」示例的插件状态
//
//  这个示例演示"插件什么具名能力都不实现，只贡献数据 + 听事件"：
//    · metadata.json 的 interfaces 是空数组，query_interface 永远返回 nullptr；
//    · create 里发布语言表，然后用 lists.add 贡献三张列表：
//        tray_command_list —— 托盘菜单两条命令
//        hotkey_list       —— 一个默认组合键 Ctrl+Alt+F9
//        cli_command_list  —— 命令行别名 --examples-ping
//    · 订阅自己的 ping / about 主题与 capture.done，回调里**只打日志**（ping 会回一条
//      pong 事件，让 CLI 别名能等到结果）；没有 worker 线程、没有文件 IO。
//
//  为什么这也算一个插件：宿主按 metadata 把"没有任何能力表"的实例包装成
//  PluginType::Generic，配置项、事件订阅与列表贡献照常生效（docs/METADATA.md）。
//  托盘和全局热键都由别的插件渲染/注册，本插件只提供数据，不碰 UI。
// ============================================================================

#include <cstdint>
#include <memory>

#include <nlohmann/json.hpp>

#include "plugin_api.h"
#include "shot_plugin_helpers/shot_event_bus.h"
#include "shot_plugin_helpers/shot_i18n.h"
#include "shot_plugin_helpers/shot_logger.h"

namespace action_tray_hotkey {

/**
 * @brief 零能力插件实例：三张列表的数据贡献 + 两个事件订阅。
 */
class TrayHotkeyPlugin {
public:
    TrayHotkeyPlugin() = default;
    ~TrayHotkeyPlugin();

    TrayHotkeyPlugin(const TrayHotkeyPlugin&) = delete;
    TrayHotkeyPlugin& operator=(const TrayHotkeyPlugin&) = delete;

    /**
     * @brief 绑定宿主：发布语言表 + 三张列表 + 订阅 ping/about/capture.done。
     * @param[in] host 宿主服务表；可为 nullptr（老宿主，全部功能安静降级）。
     * @return true = 至少事件订阅成功；false = 宿主没有事件总线（放弃了列表贡献）。
     */
    bool start(const ShotHostServices* host);

    /** @brief 退订事件总线并销毁语言表；可重复调用。 */
    void stop();

private:
    /** @brief 事件总线统一回调：按主题分发，只做日志/转发，不阻塞。 */
    static void onEvent(void* user, const char* topic, const void* data, std::uint32_t len);

    /** @brief 处理 ping：解析来源后回一条 pong（CLI 别名的 expect 主题）。 */
    void handlePing(const void* data, std::uint32_t len);

    /** @brief 处理 about：只记一条日志。 */
    void handleAbout();

    /** @brief 处理 capture.done：只记一条日志（演示纯订阅者形态）。 */
    void handleCaptureDone(const void* data, std::uint32_t len);

    /** @brief 发布三张列表的贡献（tray / hotkey / cli）。 */
    void publishContributions();

    /**
     * @brief 发布一条 lists.add 事件。
     * @param[in] listId 列表 id（tray_command_list 等）。
     * @param[in] items  JSON 数组，每个元素是一条贡献。
     * @return true = 事件已入队。
     */
    bool publishList(const char* listId, const nlohmann::json& items);

    const ShotHostServices* m_host = nullptr; /**< 宿主服务表，生命周期覆盖本实例。 */
    std::unique_ptr<shot::I18n> m_i18n;       /**< 本插件的语言表。 */
    bool m_subscribed = false;                /**< 是否已订阅事件总线。 */
};

}  // namespace action_tray_hotkey
