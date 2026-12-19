#pragma once

// ============================================================================
//  plugins/auto_update/include/plugin_entry.h —— 内部头，不属于对外接口
//
//  与其它插件共用同一套插件身份证与实例结构：一个 DLL = 一个插件包，宿主拿到
//  的永远是不透明的 PluginInstance*；self 是 PluginInstance*，不是插件状态。
//  拆成独立头让 plugin_entry.cpp（唯一导出符号 + ABI 胶水）与
//  auto_update_plugin.cpp 看到同一份声明（STYLE.md §6.8）。
// ============================================================================

#include "plugin_api.h"
#include "shot_plugin_helpers/shot_iface_entry.h"

namespace auto_update {

/** @brief 插件静态描述：插件身份证 + 能力目录 + create/destroy。 */
struct PluginEntry {
    const char* id;               /**< "auto_update.main"，与 metadata.json 一致。 */
    const char* name;             /**< "Auto Update"。 */
    const char* version;          /**< 插件版本。 */
    void* (*create)();            /**< 分配插件状态。 */
    void (*destroy)(void* self);  /**< 释放插件状态（与 create 成对）。 */
    const ShotIfaceEntry* ifaces; /**< 能力目录，以 { nullptr, 0, nullptr } 结尾。 */
};

/** @brief auto_update.main 的静态描述。 */
extern const PluginEntry kAutoUpdate;

/** @brief 宿主拿到的不透明实例：entry + 插件状态。 */
struct PluginInstance {
    const PluginEntry* entry; /**< 静态插件描述。 */
    void* state;              /**< AutoUpdatePlugin*（由插件解释）。 */
};

/**
 * @brief 从能力回调的 self（PluginInstance*）取回插件状态指针。
 * @param[in] self 宿主传入的不透明实例，可为 nullptr。
 * @return 插件状态；self 为空时返回 nullptr。
 */
inline void* state_of(void* self) {
    auto* instance = static_cast<PluginInstance*>(self);
    return (instance == nullptr) ? nullptr : instance->state;
}

}  // namespace auto_update
