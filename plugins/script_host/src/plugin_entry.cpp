// 唯一的导出符号 + 模块表：一个 DLL = 一个插件包，本包只有一个插件 script.host。
//
// 实例里持有两个协作者：
//   · ScriptProcessor —— 对宿主暴露唯一的 shot.image_processor 表（S3 实现，内部按
//     order 串起所有 processor 脚本）；
//   · ScriptHost      —— 脚本管理器，实现 shot.configurable（动态配置项），并在
//     脚本集合变化时调用 processor.setProcessors() 重建处理器快照。
// 成员声明顺序有讲究：processor 先声明，保证 host 析构（会 clear 处理器）时
// processor 还活着；processor 自身在 host 之后析构。
//
// ABI 边界纪律：create/destroy/query_interface/get_info 内部全部 try/catch，
// 异常绝不跨越 DLL 边界（STYLE §6.2）。

#include <cstdint>
#include <new>

#include "plugin_api.h"
#include "script_host.h"
#include "script_processor.h"

namespace {

using script_host::ScriptHost;
using script_host::ScriptProcessor;

/** @brief 宿主侧不透明实例：处理器门面 + 脚本管理器。 */
struct Instance {
    ScriptProcessor processor; /**< shot.image_processor 门面（S3） */
    ScriptHost host;           /**< 脚本管理器（本文件所在插件的核心） */

    explicit Instance(const ShotHostServices* services)
        : processor(), host(services, &processor) {}
};

constexpr char kPluginId[] = "script.host";
constexpr char kPluginName[] = "Script Host";
constexpr char kPluginVersion[] = "0.3.0";

void* create_instance(std::uint32_t index, const ShotHostServices* host) {
    if (index != 0) {
        return nullptr;
    }
    try {
        auto* instance = new Instance(host);
        // start() 内部已做错误隔离（坏脚本只标记 failed）；这里再兜一层，
        // 让"脚本目录/配置服务异常"之类的问题不至于让宿主认为插件创建失败。
        try {
            instance->host.start();
        } catch (...) {
        }
        return instance;
    } catch (...) {
        return nullptr;
    }
}

void destroy_instance(void* handle) {
    if (handle == nullptr) {
        return;
    }
    try {
        delete static_cast<Instance*>(handle);
    } catch (...) {
        // destroy 里再抛异常只能吞掉：宿主已经不再持有这个实例。
    }
}

void* query_instance(void* handle, const char* iface_id, std::uint32_t version) {
    auto* instance = static_cast<Instance*>(handle);
    if (instance == nullptr || iface_id == nullptr) {
        return nullptr;
    }
    try {
        if (const void* ops = instance->processor.queryInterface(iface_id, version)) {
            return const_cast<void*>(ops);
        }
        return instance->host.queryInterface(iface_id, version);
    } catch (...) {
        return nullptr;
    }
}

std::int32_t get_info(std::uint32_t index, ShotPluginInfo* out) {
    if (out == nullptr || index != 0) {
        return 1;
    }
    if (out->struct_size < SHOT_REQUIRES(ShotPluginInfo, version)) {
        return 2;
    }
    out->abi_minor = SHOT_ABI_MINOR;
    out->id = kPluginId;
    out->name = kPluginName;
    out->version = kPluginVersion;
    return 0;
}

const ShotModule kModule = {
    .struct_size     = sizeof(ShotModule),
    .abi_major       = SHOT_ABI_MAJOR,
    .abi_minor       = SHOT_ABI_MINOR,
    .plugin_count    = 1,
    .init            = nullptr,
    .shutdown        = nullptr,
    .get_info        = &get_info,
    .create          = &create_instance,
    .destroy         = &destroy_instance,
    .query_interface = &query_instance,
};

}  // namespace

extern "C" {

SCREENSHOT_API const ShotModule* shot_module_entry(void) { return &kModule; }

}  // extern "C"
