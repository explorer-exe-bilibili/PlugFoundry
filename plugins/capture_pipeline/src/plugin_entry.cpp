// 唯一的导出符号 + 索引目录 + ABI 胶水。
//
// 一个 DLL = 一个插件包：
//   · kEntries 的顺序就是 create(index) 的索引，必须与 metadata.json 的
//     plugins[] 顺序一一对应（本包只有一个插件，对应关系仍然保留）；
//   · 本插件没有具名能力（metadata.interfaces 为空），能力目录 kIfaces 是空表：
//     宿主按 PluginType::Generic 包装，create 里的订阅与 worker 线程才是它的全部行为；
//   · 宿主拿到的 instance 是一个不透明指针：插件自己分配、自己释放；
//   · 用户可见文案的语言表由 src/pipeline_i18n.cpp 提供，create 拿到宿主服务表后
//     立即加载（设置页/托盘才能把 key 解析成当前语言）。
//
// 匿名命名空间里的函数都是 ABI 回调 / 模块表回调：签名由契约固定，只能是自由函数
// （STYLE §6.7 的合法例外）。

#include <cstdint>
#include <iterator>
#include <new>

#include "capture_pipeline.h"
#include "plugin_api.h"
#include "plugin_entry.h"
#include "shot_plugin_helpers.h"

namespace {

using capture_pipeline::PluginEntry;

const PluginEntry* const kEntries[] = {
    &capture_pipeline::kCapturePipeline,
};

constexpr std::uint32_t kEntryCount = static_cast<std::uint32_t>(std::size(kEntries));

using capture_pipeline::PluginInstance;

// 空能力目录：必须以 { nullptr, 0, nullptr } 结尾，shot_query_interface 靠它停下。
const ShotIfaceEntry kIfaces[] = {
    {nullptr, 0, nullptr},
};

void* create_state() {
    try {
        return new capture_pipeline::CapturePipeline();
    } catch (...) {
        // 异常绝不越过 DLL 边界（ABI 政策 §2.6）：分配失败按"创建失败"上报。
        return nullptr;
    }
}

void destroy_state(void* self) {
    auto* pipeline = static_cast<capture_pipeline::CapturePipeline*>(self);
    delete pipeline;  // 析构里 stop()：退订 → 置停止 → 丢弃队列 → join worker
}

void* create_instance(std::uint32_t index, const ShotHostServices* host) {
    if (index >= kEntryCount) {
        return nullptr;
    }
    const PluginEntry* entry = kEntries[index];
    void* state = entry->create ? entry->create() : nullptr;
    if (state == nullptr) {
        return nullptr;
    }
    auto* instance = new (std::nothrow) PluginInstance{entry, state};
    if (instance == nullptr) {
        if (entry->destroy) {
            entry->destroy(state);
        }
        return nullptr;
    }

    // 本插件没有 ui_provider 的 init/deinit：create(index, host) 是唯一能拿到宿主
    // 服务表的时机，所以订阅事件、加载语言表、贡献列表、起 worker 都在这里做。
    if (entry == &capture_pipeline::kCapturePipeline) {
        auto* pipeline = static_cast<capture_pipeline::CapturePipeline*>(instance->state);
        // start 失败（worker 线程建不起来）不阻止插件加载：实例仍要出现在插件页、
        // 可以被禁用/重新启用；只是这次截图不可用。
        if (!pipeline->start(host)) {
            shot::Logger(host).error("[capture.pipeline] 启动失败（worker 线程创建失败），截图不可用");
        }
    }
    shot::Logger(host).info("[capture.pipeline] 插件已加载（id=capture.pipeline）");
    return instance;
}

void destroy_instance(void* handle) {
    auto* instance = static_cast<PluginInstance*>(handle);
    if (instance == nullptr) {
        return;
    }
    if (instance->entry->destroy) {
        instance->entry->destroy(instance->state);
    }
    delete instance;
}

void* query_instance(void* handle, const char* iface_id, std::uint32_t version) {
    auto* instance = static_cast<PluginInstance*>(handle);
    if (instance == nullptr) {
        return nullptr;
    }
    return shot_query_interface(instance->entry->ifaces, iface_id, version);
}

std::int32_t get_info(std::uint32_t index, ShotPluginInfo* out) {
    if (out == nullptr || index >= kEntryCount) {
        return 1;
    }
    // 先看宿主给的这块内存够不够长，再决定能填到哪。
    if (out->struct_size < SHOT_REQUIRES(ShotPluginInfo, version)) {
        return 2;
    }
    const PluginEntry* entry = kEntries[index];
    out->abi_minor = SHOT_ABI_MINOR;
    out->id = entry->id;
    out->name = entry->name;
    out->version = entry->version;
    return 0;
}

// 模块级初始化：拿宿主版本做一次协商。
// 返回非 0 = "这个 DLL 无法在本宿主上工作"，宿主会直接卸载它。
std::int32_t module_init(const ShotHostServices* host, std::uint32_t flags) {
    (void)flags;
    if (host == nullptr) {
        return 0;  // 老宿主没有服务表，仍然可以工作（只是能力代理等会降级）
    }
    if (SHOT_HAS_FIELD(host, ShotHostServices, abi_major) && host->abi_major != SHOT_ABI_MAJOR) {
        return 1;
    }
    return 0;
}

const ShotModule kModule = {
    .struct_size     = sizeof(ShotModule),
    .abi_major       = SHOT_ABI_MAJOR,
    .abi_minor       = SHOT_ABI_MINOR,
    .plugin_count    = kEntryCount,
    .init            = &module_init,
    .shutdown        = nullptr,  // 没有模块级资源要收（实例资源都在 destroy 里）
    .get_info        = &get_info,
    .create          = &create_instance,
    .destroy         = &destroy_instance,
    .query_interface = &query_instance,
};

}  // namespace

namespace capture_pipeline {

const PluginEntry kCapturePipeline = {
    "capture.pipeline", "Capture Pipeline", "0.2.0", &create_state, &destroy_state, kIfaces,
};

}  // namespace capture_pipeline

extern "C" {

/**
 * @brief 唯一导出符号，返回静态模块表。
 */
SCREENSHOT_API const ShotModule* shot_module_entry(void) { return &kModule; }

}  // extern "C"
