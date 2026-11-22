#pragma once

// ============================================================================
//  include/plugin_entry.h —— 「零能力插件」示例的 ABI 胶水描述
//
//  与其它模板不同，这个示例的 metadata.interfaces 是空数组，插件不实现任何
//  具名能力（没有 shot.configurable、没有图像/保存/采集）。它照样能加载：
//  宿主按 metadata 把实例包装成 PluginType::Generic（docs/METADATA.md §4.3）。
//
//  PluginEntry 里的函数指针都【不跨边界】：只是同一 DLL 内部的静态描述。
// ============================================================================

#include <cstdint>

#include "plugin_api.h"
#include "shot_plugin_helpers/shot_iface_entry.h"

namespace action_tray_hotkey {

/** @brief 插件状态对象；定义在 tray_hotkey_plugin.h，这里只前向声明。 */
class TrayHotkeyPlugin;

/**
 * @brief 一个插件的静态描述：身份、能力目录与生命周期回调。
 *
 * @note id / name / version 必须是编译期静态字符串：get_info 会把指针直接交给
 *       宿主，有效期要求到 DLL 卸载。
 */
struct PluginEntry {
    const char* id;     /**< 全局唯一插件 id，必须与 metadata.json 的 plugins[].id 一致。 */
    const char* name;   /**< 界面显示名；语言表里的 plugin.name 是它的本地化版本。 */
    const char* version;/**< 插件语义化版本，如 "1.0.0"。 */
    const ShotIfaceEntry* ifaces; /**< 能力目录；本示例只有结尾哨兵 {nullptr, 0, nullptr}。 */

    void* (*create)(void);  /**< 分配插件状态；失败返回 nullptr。 */
    void (*destroy)(void* state); /**< 释放 create 的状态。 */
    bool (*start)(void* state, const ShotHostServices* host); /**< 绑定宿主；失败只降级。 */
};

/**
 * @brief 宿主 create(index) 拿到的不透明句柄：插件描述 + 插件自己的状态对象。
 *
 * 宿主只持有指针并原样回传，绝不访问字段；能力回调通过 state_of() 取状态。
 */
struct PluginInstance {
    const PluginEntry* entry; /**< 指向静态描述（kEntries 的一项）。 */
    void* state;              /**< 插件状态，由 entry->create 分配。 */
};

/**
 * @brief 从宿主回传的 self 取插件状态对象。
 * @param[in] self create(index) 的返回值；允许为 nullptr。
 * @return 插件状态指针；self 为空时返回 nullptr。
 */
void* state_of(void* self);

/** @brief 本示例唯一插件的静态描述（定义在 plugin_entry.cpp）。 */
extern const PluginEntry kTrayHotkey;

}  // namespace action_tray_hotkey
