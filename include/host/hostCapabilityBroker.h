#pragma once

#include <cstdint>
#include <mutex>
#include <string>

#include "plugin_api.h"

namespace Plugin {
class PluginManager;
}  // namespace Plugin

// ============================================================================
//  Host::HostCapabilityBroker —— 宿主能力代理（shot.host.capabilities）
//
//  0.2.0 起截图流水线从宿主搬到插件（plugins/capture_pipeline）：流水线插件要
//  依次调用 screen_capture / image_processor / image_saver，却又不能直接持有
//  别的插件实例。宿主只保留这一层通用代理：
//
//    · count(iface_id, 1) —— 已加载且真实实现了该接口的提供者个数；
//    · get(iface_id, 1, index, &out) —— 第 index 个的 {self, table, owner}。
//
//  提供者的判定完全交给插件自己：对 PluginManager 的实例快照逐个调
//  PluginBase::queryInterface(iface_id, min_version)，非 NULL 即提供者；宿主
//  不解释表内容，也不代替消费方调用能力函数。
//
//  线程模型：服务函数可能在任意插件线程上被调用。内部只用一把短锁保护
//  "管理器指针 + 最近一次 get 的 owner 字符串"；调用插件的 queryInterface 一律
//  在锁外做，避免插件在回调里再进 broker 造成死锁。
// ============================================================================

namespace Host {

/**
 * @brief 能力代理：ShotHostCapabilitiesV1 的实现。
 *
 * 进程内只应有一个实例（HostRuntime 持有）；构造时登记为服务表回调目标，
 * 析构时注销。没有实例时 service() 返回 nullptr，插件按"宿主没有这个服务"
 * 安静降级（例如 2.0 老宿主）。
 *
 * @warning owner 字符串的存活期是"到下一次 broker 调用前"：get 把插件 id 拷进
 *          成员字符串再返回它的 c_str()，下一次 get 覆盖它。这是契约允许的，
 *          和列表/注册表服务的快照语义一致；调用方必须立即拷贝。
 */
class HostCapabilityBroker {
public:
    /** @brief 构造并登记为进程内唯一的能力代理。 */
    HostCapabilityBroker();
    /** @brief 注销服务表回调目标。 */
    ~HostCapabilityBroker();

    /** @brief 禁止拷贝：一个进程只有一个能力代理。 */
    HostCapabilityBroker(const HostCapabilityBroker&) = delete;
    /** @brief 禁止赋值：一个进程只有一个能力代理。 */
    HostCapabilityBroker& operator=(const HostCapabilityBroker&) = delete;

    /**
     * @brief 绑定插件管理器（生命周期内指针不变；为空表示没有任何提供者）。
     * @param[in] manager 插件管理器；宿主启动时绑定，退出时解绑。
     */
    void bind(Plugin::PluginManager* manager);

    /**
     * @brief 解绑插件管理器并释放 owner 字符串；之后 service() 返回 nullptr。
     *
     * 必须在销毁插件实例（PluginManager::unloadAll）之前调用：否则在途的
     * broker 调用会枚举到正在被销毁的实例。
     */
    void unbind();

    /**
     * @brief 取服务表指针；没有存活的 HostCapabilityBroker 时返回 nullptr。
     * @return 静态服务表，调用方只读、不得释放。
     */
    static const ShotHostCapabilitiesV1* service();

private:
    /**
     * @brief 服务表 count 的实现：转发给当前存活的 broker 对象。
     * @param[in] ctx        未使用（host_context 为 nullptr）。
     * @param[in] ifaceId    能力 id；NULL/空串返回 0。
     * @param[in] minVersion 请求的能力表版本，原样传给插件的 query_interface。
     * @return 提供者个数；没有存活的 broker 时返回 0。
     */
    static std::uint32_t countProviders(void* ctx, const char* ifaceId, std::uint32_t minVersion);

    /**
     * @brief 服务表 get 的实现：转发给当前存活的 broker 对象。
     * @param[in]  ctx        未使用。
     * @param[in]  ifaceId    能力 id；NULL/空串返回 -1。
     * @param[in]  minVersion 请求的能力表版本。
     * @param[in]  index      提供者下标（按宿主加载顺序）。
     * @param[out] out        调用方填好 struct_size；成功时写入其余字段。
     * @return 0 = 成功；1 = out 太短；负数 = 越界/无提供者/参数非法。
     */
    static std::int32_t getProvider(void* ctx, const char* ifaceId, std::uint32_t minVersion,
                                    std::uint32_t index, ShotHostCapabilityV1* out);

    /**
     * @brief count 的实例实现（服务函数先拿到存活对象，再转发到这里）。
     * @param[in] ifaceId    能力 id；NULL/空串返回 0。
     * @param[in] minVersion 请求的能力表版本。
     * @return 提供者个数。
     */
    std::uint32_t countImpl(const char* ifaceId, std::uint32_t minVersion) const;

    /**
     * @brief get 的实例实现（服务函数先拿到存活对象，再转发到这里）。
     * @param[in]  ifaceId    能力 id；NULL/空串返回 -1。
     * @param[in]  minVersion 请求的能力表版本。
     * @param[in]  index      提供者下标。
     * @param[out] out        调用方填好 struct_size；成功时写入其余字段。
     * @return 0 = 成功；1 = out 太短；负数 = 越界/无提供者/参数非法。
     */
    std::int32_t getImpl(const char* ifaceId, std::uint32_t minVersion, std::uint32_t index,
                         ShotHostCapabilityV1* out);

    /** @brief 取管理器指针的线程安全副本（拿到之后在锁外调用插件）。 */
    Plugin::PluginManager* managerPointer() const;

    mutable std::mutex m_mutex;                 /**< 保护 m_manager / m_ownerCache */
    Plugin::PluginManager* m_manager = nullptr; /**< 插件实例来源；bind/unbind 时改 */
    std::string m_ownerCache;                   /**< 最近一次 get 的 owner；保活返回的指针 */
};

}  // namespace Host
