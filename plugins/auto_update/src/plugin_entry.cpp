// 唯一的导出符号 + 索引目录 + ABI 胶水。
//
// 一个 DLL = 一个插件包：kEntries[] 顺序 = metadata.json plugins[] 顺序 =
// create(index) 的索引。能力函数表通过 query_interface 回答；宿主拿到的实例是
// 不透明指针，由插件 create/destroy 自己管理。异常绝不越过 extern "C" 边界。

#include <cstdint>
#include <iterator>
#include <new>

#include "auto_update_config.h"
#include "auto_update_plugin.h"
#include "plugin_api.h"
#include "plugin_entry.h"
#include "shot_plugin_helpers.h"

namespace {

using auto_update::PluginEntry;

const PluginEntry* const kEntries[] = {
    &auto_update::kAutoUpdate,
};

constexpr std::uint32_t kEntryCount = static_cast<std::uint32_t>(std::size(kEntries));

using auto_update::PluginInstance;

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
    // 没有 ui_provider 的 init/deinit：create(index, host) 是唯一能拿到服务表的
    // 时机，所以绑定/订阅在实例创建路径里建立；destroy 路径调用 stop()。
    if (entry == &auto_update::kAutoUpdate && instance->state != nullptr) {
        try {
            if (!static_cast<auto_update::AutoUpdatePlugin*>(instance->state)->start(host)) {
                shot::Logger(host).warn("[auto_update] 部分初始化失败，插件以降级方式继续运行");
            }
        } catch (...) {
            shot::Logger(host).warn("[auto_update] 初始化异常，自动更新功能不可用");
        }
    }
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

std::int32_t module_init(const ShotHostServices* host, std::uint32_t flags) {
    (void)flags;
    if (host == nullptr) {
        return 0;  // 老宿主没有服务表：安静降级，不拒绝加载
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
    .shutdown        = nullptr,
    .get_info        = &get_info,
    .create          = &create_instance,
    .destroy         = &destroy_instance,
    .query_interface = &query_instance,
};

}  // namespace

extern "C" {

/**
 * @brief 唯一导出符号，返回静态模块表。
 */
SCREENSHOT_API const ShotModule* shot_module_entry(void) { return &kModule; }

}  // extern "C"

namespace auto_update {
namespace {

/** @brief 创建 AutoUpdatePlugin 状态对象。 */
void* create_state() { return new (std::nothrow) AutoUpdatePlugin(); }

/** @brief 销毁 AutoUpdatePlugin 状态：先 stop（退订 + join + 释放），再 delete。 */
void destroy_state(void* self) {
    auto* state = static_cast<AutoUpdatePlugin*>(self);
    if (state != nullptr) {
        try {
            state->stop();
        } catch (...) {
            // 析构路径同样不能把异常带过 ABI 边界；继续释放内存。
        }
        delete state;
    }
}

// ---- shot.configurable：转发给 AutoUpdatePlugin / AutoUpdateConfig ----

std::uint32_t config_count(void* self) {
    auto* state = static_cast<AutoUpdatePlugin*>(state_of(self));
    return (state == nullptr) ? 0 : state->configCount();
}

std::int32_t config_desc(void* self, std::uint32_t index, ShotConfigDesc* out) {
    auto* state = static_cast<AutoUpdatePlugin*>(state_of(self));
    return (state == nullptr) ? 1 : state->configDesc(index, out);
}

std::int32_t config_get(void* self, const char* key, char* buf, std::uint32_t bufSize) {
    auto* state = static_cast<AutoUpdatePlugin*>(state_of(self));
    return (state == nullptr) ? -1 : state->getConfig(key, buf, bufSize);
}

std::int32_t config_set(void* self, const char* key, const char* value) {
    auto* state = static_cast<AutoUpdatePlugin*>(state_of(self));
    if (state == nullptr) {
        return -1;
    }
    try {
        return state->setConfig(key, value);
    } catch (...) {
        return -1;
    }
}

const ShotConfigurableV1 kConfigOps = SHOT_OPS(ShotConfigurableV1,
                                               .get_config_count = &config_count,
                                               .get_config_desc  = &config_desc,
                                               .get_config       = &config_get,
                                               .set_config       = &config_set);

const ShotIfaceEntry kIfaces[] = {
    { SHOT_IFACE_CONFIGURABLE, 1, &kConfigOps },
    { nullptr, 0, nullptr },
};

}  // namespace

const PluginEntry kAutoUpdate = {
    "auto_update.main", "Auto Update", "0.3.0", &create_state, &destroy_state, kIfaces,
};

}  // namespace auto_update
