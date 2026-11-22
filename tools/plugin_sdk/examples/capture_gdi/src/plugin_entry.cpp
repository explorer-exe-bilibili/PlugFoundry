// 唯一导出符号 + 索引目录 + ABI 胶水（Windows GDI 抓屏示例）。
//
// 一个 DLL = 一个插件包：
//   · kEntries 的顺序就是 create(index) 的下标，必须与 metadata.json 的
//     plugins[] 顺序一一对应（本示例只有一个插件，对应关系仍然保留）；
//   · 插件"会什么"由能力目录回答：本插件实现 shot.screen_capture；
//   · 宿主拿到的 instance 是一个不透明指针（PluginInstance）：插件自己分配、
//     自己释放，宿主绝不 delete。
//
// 匿名命名空间里的函数都是 ABI 回调 / 模块表回调：签名由契约固定，只能是自由
// 函数（STYLE.md §6.7 的合法例外）。

#include <cstdint>
#include <iterator>
#include <new>
#include <string>

#include "gdi_capture.h"
#include "plugin_api.h"
#include "plugin_entry.h"
#include "shot_plugin_helpers.h"

namespace capture_gdi {

void* state_of(void* self) {
    auto* instance = static_cast<PluginInstance*>(self);
    return instance == nullptr ? nullptr : instance->state;
}

namespace {

/** @brief 分配插件状态：宿主 create(index) 的第一步。 */
void* create_state() {
    return new (std::nothrow) GdiCapture();
}

/** @brief 释放插件状态：stop() 清空宿主指针后再 delete。 */
void destroy_state(void* state) {
    auto* plugin = static_cast<GdiCapture*>(state);
    if (plugin != nullptr) {
        plugin->stop();
        delete plugin;
    }
}

/** @brief 绑定宿主（只保存日志用服务表）。 */
bool start_state(void* state, const ShotHostServices* host) {
    auto* plugin = static_cast<GdiCapture*>(state);
    return plugin != nullptr && plugin->start(host);
}

// ---- shot.screen_capture：ABI 层只做参数转发 ----
//
// describe / capture 的返回码由契约固定：0 成功、1 无屏幕、2 参数非法、3 系统调用失败。
// 两个函数都在采集 worker 线程上调用，异常绝不能穿过 extern "C" 边界。

std::int32_t capture_describe(void* self, ShotCaptureInfo* out) {
    auto* plugin = static_cast<GdiCapture*>(state_of(self));
    return plugin == nullptr ? 2 : plugin->describe(out);
}

std::int32_t capture_capture(void* self, ShotImage* dst) {
    auto* plugin = static_cast<GdiCapture*>(state_of(self));
    return plugin == nullptr ? 2 : plugin->capture(dst);
}

const ShotScreenCaptureV1 kCaptureOps = SHOT_OPS(ShotScreenCaptureV1,
                                                 .describe = &capture_describe,
                                                 .capture  = &capture_capture);

// 能力目录：宿主按 id + version 查询；必须 {nullptr, 0, nullptr} 结尾。
const ShotIfaceEntry kIfaces[] = {
    {SHOT_IFACE_SCREEN_CAPTURE, 1, &kCaptureOps},
    {nullptr, 0, nullptr},
};

}  // namespace

// 本示例唯一插件的静态描述：id / name / version 必须与 metadata.json 一致。
const PluginEntry kGdiCapture = {
    .id      = "example.capture_gdi",
    .name    = "GDI 抓屏示例",
    .version = "1.0.0",
    .ifaces  = kIfaces,
    .create  = &create_state,
    .destroy = &destroy_state,
    .start   = &start_state,
};

}  // namespace capture_gdi

namespace {

using capture_gdi::PluginEntry;
using capture_gdi::PluginInstance;

const PluginEntry* const kEntries[] = {
    &capture_gdi::kGdiCapture,
};

constexpr std::uint32_t kEntryCount = static_cast<std::uint32_t>(std::size(kEntries));

/**
 * @brief 创建第 index 个插件实例。
 * @param[in] index 0..kEntryCount-1。
 * @param[in] host  宿主服务表；create 是插件唯一能拿到它的时机。
 * @return 不透明实例指针；失败返回 nullptr，宿主跳过该插件。
 */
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

    shot::Logger(host).info(entry->id);

    // 初始化只降级、不失败；异常绝不穿过 extern "C" 边界。
    if (entry->start != nullptr) {
        try {
            entry->start(state, host);
        } catch (...) {
            shot::Logger(host).warn(std::string(entry->id) + " 初始化时异常，采集不可用");
        }
    }
    return instance;
}

/** @brief 销毁插件实例：先让插件自己收资源，再释放句柄。 */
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

/** @brief 按能力 id 查询本实例的函数表；没有这个能力返回 nullptr（宿主安静跳过）。 */
void* query_instance(void* handle, const char* iface_id, std::uint32_t version) {
    auto* instance = static_cast<PluginInstance*>(handle);
    if (instance == nullptr) {
        return nullptr;
    }
    return shot_query_interface(instance->entry->ifaces, iface_id, version);
}

/** @brief 填插件身份证；宿主不创建实例也能列清单。 */
std::int32_t get_info(std::uint32_t index, ShotPluginInfo* out) {
    if (out == nullptr || index >= kEntryCount) {
        return 1;
    }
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

/** @brief 模块级初始化：拿宿主 ABI 版本做一次协商。 */
std::int32_t module_init(const ShotHostServices* host, std::uint32_t flags) {
    (void)flags;
    if (host == nullptr) {
        return 0;
    }
    if (SHOT_HAS_FIELD(host, ShotHostServices, abi_major) && host->abi_major != SHOT_ABI_MAJOR) {
        return 1;  // 返回非 0 = 本 DLL 无法在这个宿主上工作，宿主会直接卸载它
    }
    return 0;
}

const ShotModule kModule = {
    .struct_size     = sizeof(ShotModule),
    .abi_major       = SHOT_ABI_MAJOR,
    .abi_minor       = SHOT_ABI_MINOR,
    .plugin_count    = kEntryCount,
    .init            = &module_init,
    .shutdown        = nullptr,  // 没有模块级资源要收
    .get_info        = &get_info,
    .create          = &create_instance,
    .destroy         = &destroy_instance,
    .query_interface = &query_instance,
};

}  // namespace

extern "C" {

/**
 * @brief 唯一导出符号，返回静态模块表。
 * @return 指向插件内静态存储的模块表，DLL 卸载前一直有效。
 */
SCREENSHOT_API const ShotModule* shot_module_entry(void) { return &kModule; }

}  // extern "C"
