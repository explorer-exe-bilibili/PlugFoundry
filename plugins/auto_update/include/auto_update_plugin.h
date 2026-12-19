#pragma once

// ============================================================================
//  include/auto_update_plugin.h —— auto_update 插件实例（Generic + configurable）
//
//  没有 ui_provider 的 init/deinit 生命周期：create(index, host) 是唯一能拿到
//  宿主服务表的时机，所以语言表、列表贡献、事件订阅、工作线程和配置回调都在
//  start(host) 建立；destroy 路径调用 stop()：先退订事件总线，再停/join 工作
//  线程，最后释放发布器与语言表（顺序保证 worker 不会调用已销毁对象）。
// ============================================================================

#include <cstdint>
#include <memory>

#include "auto_update_config.h"
#include "plugin_api.h"

namespace shot {
class I18n;
}

namespace auto_update {

class UpdateEngine;
class UpdatePublisher;

/** @brief auto_update 插件实例：配置 + i18n + 发布器 + 更新引擎。 */
class AutoUpdatePlugin {
public:
    /** @brief 构造：尚未绑定宿主，start() 前不做事（定义在 .cpp 以支持 unique_ptr 前置声明）。 */
    AutoUpdatePlugin();

    /** @brief 析构前兜底 stop()（正常路径由 destroy 调 stop）。 */
    ~AutoUpdatePlugin();

    /** @brief 不可拷贝：订阅句柄（this）与工作线程必须唯一。 */
    AutoUpdatePlugin(const AutoUpdatePlugin&) = delete;
    /** @brief 不可赋值。 */
    AutoUpdatePlugin& operator=(const AutoUpdatePlugin&) = delete;

    /**
     * @brief 绑定宿主：加载语言表、发布初始贡献、启动更新引擎并订阅事件。
     * @param[in] host 宿主服务表；可为 nullptr（安静降级）。
     * @return true = 已开始运行（事件订阅成功且引擎启动）；false = 部分降级，插件仍存活。
     */
    bool start(const ShotHostServices* host);

    /**
     * @brief 退订事件总线、停止/join 工作线程并释放全部资源；重复调用是空操作。
     */
    void stop();

    /** @brief 配置项个数（转发给 AutoUpdateConfig）。 */
    std::uint32_t configCount() const noexcept;
    /** @brief 取配置声明（转发给 AutoUpdateConfig）。 */
    std::int32_t configDesc(std::uint32_t index, ShotConfigDesc* out) const;
    /** @brief 读配置值（转发给 AutoUpdateConfig）。 */
    std::int32_t getConfig(const char* key, char* buf, std::uint32_t bufSize) const;
    /** @brief 写配置值并在成功后唤醒工作线程重新评估自动策略。 */
    std::int32_t setConfig(const char* key, const char* value);

private:
    /** @brief update.check 事件回调（宿主 main 线程）：只入队，不做网络/文件操作。 */
    static void onCheckEvent(void* user, const char* topic, const void* data, std::uint32_t len);
    /** @brief update.action 事件回调：入队按当前 action 执行。 */
    static void onActionEvent(void* user, const char* topic, const void* data, std::uint32_t len);
    /** @brief app.quit 事件回调：auto_install_on_exit 开启时同步启动更新助手。 */
    static void onAppQuitEvent(void* user, const char* topic, const void* data, std::uint32_t len);

    const ShotHostServices* m_host = nullptr;        /**< 宿主服务表。 */
    AutoUpdateConfig m_config;                       /**< 三个 BOOL 配置项。 */
    std::unique_ptr<shot::I18n> m_i18n;              /**< 语言表 + i18n_list 解析。 */
    std::unique_ptr<UpdatePublisher> m_publisher;    /**< 列表/事件/通知发布器。 */
    std::unique_ptr<UpdateEngine> m_engine;          /**< 状态机与工作线程。 */
    bool m_subscribed = false;                       /**< 是否已订阅事件。 */
};

}  // namespace auto_update
