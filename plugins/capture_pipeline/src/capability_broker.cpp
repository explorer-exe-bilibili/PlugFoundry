#include "capability_broker.h"

// ============================================================================
//  capability_broker.cpp —— shot.host.capabilities 的最薄封装
//
//  这里刻意不做缓存：提供者可能被热启停，缓存下来的 table/self 会指向已卸载的
//  DLL 代码。每次流水线需要时重新 count/get，代价只是宿主的一次加锁枚举。
// ============================================================================

namespace capture_pipeline {

void CapabilityBroker::attach(const ShotHostServices* host) {
    m_host = nullptr;
    m_service = nullptr;
    if (host == nullptr || !SHOT_HAS_FIELD(host, ShotHostServices, query_interface) ||
        host->query_interface == nullptr) {
        return;
    }
    void* iface = host->query_interface(host->host_context, SHOT_HOST_IFACE_CAPABILITIES, 1);
    if (iface == nullptr) {
        return;  // 老宿主没有能力代理服务：调用方按"没有提供者"降级
    }
    const auto* service = static_cast<const ShotHostCapabilitiesV1*>(iface);
    // 两个函数指针缺一个都不可用：count 用来枚举处理器，get 取表；只判断 get 会让
    // "枚举全部 processor"退化成"只处理第一个"。
    if (!SHOT_HAS_FIELD(service, ShotHostCapabilitiesV1, count) ||
        !SHOT_HAS_FIELD(service, ShotHostCapabilitiesV1, get) || service->count == nullptr ||
        service->get == nullptr) {
        return;
    }
    m_host = host;
    m_service = service;
}

std::uint32_t CapabilityBroker::count(const char* ifaceId) const noexcept {
    if (!available() || ifaceId == nullptr) {
        return 0;
    }
    return m_service->count(m_host->host_context, ifaceId, 1);
}

bool CapabilityBroker::get(const char* ifaceId, std::uint32_t index, CapabilityRef& out) const {
    out = CapabilityRef{};
    if (!available() || ifaceId == nullptr) {
        return false;
    }
    // struct_size 由调用方填（契约：构造方填自己的 sizeof），version 填本插件认识的 1。
    ShotHostCapabilityV1 borrowed{};
    borrowed.struct_size = sizeof(ShotHostCapabilityV1);
    borrowed.version = 1;
    const std::int32_t rc = m_service->get(m_host->host_context, ifaceId, 1, index, &borrowed);
    if (rc != 0 || borrowed.table == nullptr) {
        return false;
    }
    out.table = borrowed.table;
    out.self = borrowed.self;
    // owner 只保证到下一次 broker 调用前有效（规格 §1），立即拷走再返回。
    if (borrowed.owner != nullptr) {
        out.owner = borrowed.owner;
    }
    return true;
}

}  // namespace capture_pipeline
