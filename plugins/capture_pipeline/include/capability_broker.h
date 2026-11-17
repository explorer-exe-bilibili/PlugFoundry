#pragma once

// ============================================================================
//  plugins/capture_pipeline/include/capability_broker.h —— 宿主能力代理（broker）封装
//
//  设计不变量：插件不直接调用其它插件。流水线需要采集 / 处理 / 保存能力时，只向
//  宿主新服务 shot.host.capabilities 借"某一接口的第 index 个提供者"，拿到的
//  ShotHostCapabilityV1 里有三样东西：
//    · table —— 提供者的能力函数表（ShotScreenCaptureV1 等，按 iface_id 解释）；
//    · self  —— 调用该表第一个参数必须原样传的提供者实例指针；
//    · owner —— 提供者插件 id（只保证到下一次 broker 调用前有效，必须立即拷走）。
//
//  这层只做判空、填 struct_size、拷贝 owner 这些机械工作；真正的能力语义
//  （describe / capture / process / save）由调用方按契约解释，broker 不解释表内容。
// ============================================================================

#include <cstdint>
#include <string>

#include "plugin_api.h"

namespace capture_pipeline {

/** @brief 借来的一个能力提供者：能力表 + 调用 self + 插件 id（已拷贝）。 */
struct CapabilityRef {
    const void* table = nullptr;  /**< 能力函数表；nullptr = 这次借用失败 */
    void* self = nullptr;         /**< 能力函数表第一个参数，原样传 */
    std::string owner;            /**< 提供者插件 id，只用于日志/诊断 */

    /** @brief 这次借用是否拿到了能力表。 */
    bool valid() const noexcept { return table != nullptr; }
};

/**
 * @brief 宿主能力代理（broker）的薄封装：向 shot.host.capabilities 取提供者快照。
 *
 * 线程模型：attach 只在 create/start 里调用一次；count/get 可以在流水线 worker
 * 线程上调用（宿主保证任意线程可调）。每次请求都重新枚举，不做缓存——提供者可能
 * 被热启停，缓存表指针会踩到已卸载的 DLL。
 *
 * 老宿主没有这个服务时 available() 为 false，所有查询安静失败（返回 0 / false），
 * 调用方按"没有提供者"处理并发布 capture.failed。
 */
class CapabilityBroker {
public:
    /** @brief 构造一个未绑定的 broker；attach 之前 available() 为 false。 */
    CapabilityBroker() = default;

    /**
     * @brief 绑定宿主服务表并查询 shot.host.capabilities（幂等）。
     * @param[in] host 宿主传给 create() 的服务表指针；nullptr 时保持未绑定。
     */
    void attach(const ShotHostServices* host);

    /** @brief 宿主是否提供了可用的能力代理服务（老宿主可能没有）。 */
    bool available() const noexcept { return m_host != nullptr && m_service != nullptr; }

    /**
     * @brief 某个接口当前有几个"已加载且真实实现了该接口"的提供者。
     * @param[in] ifaceId 能力 id，例如 SHOT_IFACE_SCREEN_CAPTURE。
     * @return 提供者个数；服务不可用或参数非法时 0（调用方按"没有提供者"处理）。
     */
    std::uint32_t count(const char* ifaceId) const noexcept;

    /**
     * @brief 取某接口按宿主加载顺序的第 index 个提供者。
     * @param[in]  ifaceId 能力 id，不能为 nullptr。
     * @param[in]  index   0 .. count(ifaceId)-1。
     * @param[out] out     成功时填入能力表 / self / owner（owner 已拷贝）。
     * @return true = 拿到能力表；false = 越界、无提供者、服务不可用或参数非法。
     */
    bool get(const char* ifaceId, std::uint32_t index, CapabilityRef& out) const;

private:
    const ShotHostServices* m_host = nullptr;         /**< 宿主服务表；借用 ctx 用 */
    const ShotHostCapabilitiesV1* m_service = nullptr;/**< 绑定后的 broker 函数表 */
};

}  // namespace capture_pipeline
