#pragma once

// ============================================================================
//  include/plugin_entry.h —— pipeline_host 模板的 ABI 胶水描述
//
//  一个 DLL = 一个插件。kEntries[] 的顺序就是宿主 create(index) 的下标，必须与
//  metadata.json 的 plugins[] 一一对应（本模板只有一个插件，对应关系仍然保留）。
//
//  流水线插件与普通模板的最大差别是 interfaces 为空：它不向宿主提供任何具名能力，
//  宿主只把它当 Generic 插件加载；它自己的能力（这条流水线）只通过事件总线暴露。
//  因此本模板没有 shot.configurable 的配置回调，PluginEntry 只保留生命周期三件套。
//
//  PluginEntry 里的函数指针都不跨边界：它们是同一 DLL 内部的静态描述，
//  create_state / destroy_state 管插件状态对象的生命周期，start 在拿到宿主服务表
//  后绑定宿主（订阅事件）——create(index, host) 是插件唯一能拿到服务表的时机，
//  所以"订阅必须在 create 路径里做"。
// ============================================================================

#include <cstdint>

#include "plugin_api.h"
#include "shot_plugin_helpers/shot_iface_entry.h"

namespace pipeline_host_template {

/** @brief 插件状态对象；定义在 pipeline_host.h，这里只前向声明。 */
class PipelineHost;

/**
 * @brief 一个插件的静态描述：身份、能力目录与生命周期回调。
 *
 * 字段全在 DLL 内部使用，不参与 ABI；宿主只通过模块表的 get_info / create /
 * query_interface 看到它们的结果。
 *
 * @note id / name / version 必须是编译期静态字符串：get_info 会把指针直接交给
 *       宿主，有效期要求到 DLL 卸载。
 */
struct PluginEntry {
    const char* id;     /**< 全局唯一插件 id，必须与 metadata.json 的 plugins[].id 一致。 */
    const char* name;   /**< 界面显示名；语言表里的 plugin.name 是它的本地化版本。 */
    const char* version;/**< 插件语义化版本，如 "1.0.0"。 */
    const ShotIfaceEntry* ifaces; /**< 能力目录，必须以 {nullptr, 0, nullptr} 结尾；本模板为空。 */

    void* (*create)(void);  /**< 分配插件状态；失败返回 nullptr。 */
    void (*destroy)(void* state); /**< 释放 create 的状态（内部会停止 worker/退订）。 */
    bool (*start)(void* state, const ShotHostServices* host); /**< 绑定宿主；失败只降级。 */
};

/**
 * @brief 宿主 create(index) 拿到的不透明句柄：插件描述 + 插件自己的状态对象。
 *
 * 宿主只持有指针并原样回传，绝不访问字段；所有回调通过 state_of() 取状态。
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

/** @brief 本模板唯一插件的静态描述（定义在 plugin_entry.cpp）。 */
extern const PluginEntry kPipelineHost;

}  // namespace pipeline_host_template
