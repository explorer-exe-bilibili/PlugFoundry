#include "host/hostCapabilityBroker.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "host/pluginManager.h"

using namespace Host;

// ============================================================================
//  hostCapabilityBroker.cpp —— shot.host.capabilities 的实现
//
//  与 HostListCatalog / HostPluginRegistry 同一套服务登记模式：服务表函数拿不到
//  ctx（host_context 是 nullptr），所以用一个进程内唯一的原子指针回指实现对象。
//  构造时登记、析构时注销；注销之后 service() 返回 nullptr，插件按"没有这个服务"
//  安静降级。用原子指针是因为服务函数可能在插件线程上读它，而注销发生在宿主退出时。
// ============================================================================

namespace {

std::atomic<HostCapabilityBroker*> activeBroker{nullptr};

/**
 * @brief 一个"可借出的提供者"：能力表 + 调用它必须传的实例指针 + 插件 id。
 */
struct BorrowedCapability {
    void* self = nullptr;     /**< = PluginBase::nativeHandle()，能力函数表第一个参数 */
    const void* table = nullptr; /**< = queryInterface 的返回值，由消费方转型 */
    std::string owner;        /**< 提供者插件 id，填进 out->owner 前拷进成员字符串 */
};

/**
 * @brief 枚举实现了 ifaceId 的已加载实例，按宿主加载顺序。
 *
 * 判定标准只有一条：实例自己的 query_interface(ifaceId, minVersion) 返回非 NULL。
 * 宿主不检查 metadata 的 interfaces 声明——那是构建期校验/列表展示用的声明，
 * 运行期一切以插件回答为准（与其它能力路径一致）。
 *
 * @param[in] manager    插件管理器；为空时返回空表。
 * @param[in] ifaceId    能力 id（调用方保证非 NULL/空串）。
 * @param[in] minVersion 请求的能力表版本。
 * @return 提供者列表；没有提供者时为空。
 */
std::vector<BorrowedCapability> collectCapabilities(Plugin::PluginManager* manager,
                                                    const char* ifaceId,
                                                    std::uint32_t minVersion) {
    std::vector<BorrowedCapability> capabilities;
    if (manager == nullptr) {
        return capabilities;
    }
    // getAllInstances 返回 shared_ptr 快照：枚举与调用 queryInterface 期间实例
    // 不会被析构；卸载与这里并发时由宿主生命周期锁负责串行（见 pluginManager.h）。
    const std::vector<std::shared_ptr<Plugin::PluginBase>> instances = manager->getAllInstances();
    capabilities.reserve(instances.size());
    for (const std::shared_ptr<Plugin::PluginBase>& instance : instances) {
        if (instance == nullptr) {
            continue;
        }
        const void* table = instance->queryInterface(ifaceId, minVersion);
        if (table == nullptr) {
            continue;  // 没实现这个接口，或不认识请求的版本：不是提供者
        }
        BorrowedCapability capability;
        capability.self = instance->nativeHandle();
        capability.table = table;
        capability.owner = instance->getId();
        capabilities.push_back(std::move(capability));
    }
    return capabilities;
}

}  // namespace

HostCapabilityBroker::HostCapabilityBroker() { activeBroker.store(this); }

HostCapabilityBroker::~HostCapabilityBroker() {
    // 只有"当前这一个"才注销：防御将来万一出现第二个实例把别人的登记清掉。
    HostCapabilityBroker* expected = this;
    activeBroker.compare_exchange_strong(expected, nullptr);
}

void HostCapabilityBroker::bind(Plugin::PluginManager* manager) {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_manager = manager;
}

void HostCapabilityBroker::unbind() {
    std::lock_guard<std::mutex> lock(m_mutex);
    m_manager = nullptr;
    m_ownerCache.clear();
}

const ShotHostCapabilitiesV1* HostCapabilityBroker::service() {
    // 表是静态数据，函数指针只在类内部可取（回调是私有成员）。
    static const ShotHostCapabilitiesV1 kService = {
        .struct_size = sizeof(ShotHostCapabilitiesV1),
        .version     = 1,
        .count       = &HostCapabilityBroker::countProviders,
        .get         = &HostCapabilityBroker::getProvider,
    };
    return activeBroker.load() != nullptr ? &kService : nullptr;
}

Plugin::PluginManager* HostCapabilityBroker::managerPointer() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_manager;
}

std::uint32_t HostCapabilityBroker::countProviders(void* /*ctx*/, const char* ifaceId,
                                                   std::uint32_t minVersion) {
    // 服务表函数是静态的（要能当函数指针放进静态表），拿不到 this：用进程内登记
    // 指针找到存活的 broker。没有 broker（宿主退出/服务已注销）时按"没有提供者"处理。
    HostCapabilityBroker* broker = activeBroker.load();
    if (broker == nullptr) {
        return 0;
    }
    return broker->countImpl(ifaceId, minVersion);
}

std::int32_t HostCapabilityBroker::getProvider(void* /*ctx*/, const char* ifaceId,
                                               std::uint32_t minVersion, std::uint32_t index,
                                               ShotHostCapabilityV1* out) {
    HostCapabilityBroker* broker = activeBroker.load();
    if (broker == nullptr) {
        return -1;
    }
    return broker->getImpl(ifaceId, minVersion, index, out);
}

std::uint32_t HostCapabilityBroker::countImpl(const char* ifaceId, std::uint32_t minVersion) const {
    if (ifaceId == nullptr || ifaceId[0] == '\0') {
        return 0;
    }
    // ifaceId 是调用方（通常是插件 DLL 里的字符串常量）的指针：先拷成 std::string，
    // 后面调用插件代码期间就不再依赖调用方的缓冲区。
    const std::string iface(ifaceId);
    const std::vector<BorrowedCapability> capabilities =
        collectCapabilities(managerPointer(), iface.c_str(), minVersion);
    return static_cast<std::uint32_t>(capabilities.size());
}

std::int32_t HostCapabilityBroker::getImpl(const char* ifaceId, std::uint32_t minVersion,
                                           std::uint32_t index, ShotHostCapabilityV1* out) {
    if (out == nullptr || ifaceId == nullptr || ifaceId[0] == '\0') {
        return -1;
    }
    // struct_size 由调用方填。太短时写 self/table/owner 会越界，按契约单独返回 1；
    // 比这里更长的版本是未来追加字段的消费方，当前字段都能安全写入。
    if (out->struct_size < sizeof(ShotHostCapabilityV1)) {
        return 1;
    }
    const std::string iface(ifaceId);
    const std::vector<BorrowedCapability> capabilities =
        collectCapabilities(managerPointer(), iface.c_str(), minVersion);
    if (index >= capabilities.size()) {
        return -1;  // 越界或没有提供者：同一个负数，调用方按"取不到"处理
    }

    const BorrowedCapability& capability = capabilities[index];
    out->version = 1;
    out->self = capability.self;
    out->table = capability.table;
    {
        // owner 指向宿主成员字符串：拷进成员再返回 c_str()，比直接指向实例的
        // std::string 更稳（实例可能在下一次调用前被卸载）。锁只在这个赋值期间持有。
        std::lock_guard<std::mutex> lock(m_mutex);
        m_ownerCache = capability.owner;
        out->owner = m_ownerCache.c_str();
    }
    return 0;
}
