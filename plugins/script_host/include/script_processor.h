// ============================================================================
//  script_host/include/script_processor.h —— 脚本处理器集合 → shot.image_processor
//
//  script_host 对宿主只暴露**一张** shot.image_processor 表（一个插件实例只能
//  这么给）。这张表内部按 order 依次调用所有启用的 processor 脚本：单个脚本
//  失败只 WARN 并继续，对宿主返回 0（与宿主"处理器失败继续保存"的语义一致）。
//
//  实现在 src/script_processor.cpp（S3）。script_host 核心在脚本加载/启停/重载后
//  调用 setProcessors() 重建快照；process 回调由运行时提供闭包。
// ============================================================================

#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "plugin_api.h"
#include "script_image.h"

namespace script_host {

/**
 * @brief 一条脚本处理器：脚本身份 + 调用闭包。
 *
 * invoke 由脚本运行时提供：把 ScriptImage 传给脚本的 process(img)，返回 false
 * 时 error 里是脚本侧原因（日志用，不影响其它处理器）。
 */
struct ScriptProcessorEntry {
    std::string id;    /**< 脚本 id（如 "mosaic_blur"） */
    std::string label; /**< 显示名（日志/列表用） */
    std::function<bool(ScriptImage&, std::string&)> invoke; /**< 调用脚本 process() */
};

/**
 * @brief 脚本处理器集合的宿主侧门面（线程安全）。
 *
 * @note 进程内只有一个 script_host 实例，能力函数表里的 self 是插件实例指针而
 *       不是本对象，所以实现用"进程内活动实例"找到自己（与宿主 broker 同模式）。
 */
class ScriptProcessor {
public:
    ScriptProcessor();
    ~ScriptProcessor();

    ScriptProcessor(const ScriptProcessor&) = delete;
    ScriptProcessor& operator=(const ScriptProcessor&) = delete;

    /** @brief 重建处理器快照（脚本加载/启停/热重载后调用；可被任意线程调用）。 */
    void setProcessors(std::vector<ScriptProcessorEntry> processors);
    /** @brief 清空处理器（销毁/全部停用）。 */
    void clear();
    /** @brief 当前处理器个数。 */
    std::size_t count() const;

    /**
     * @brief 设置日志回调（script_host 核心把宿主 logger 接进来）。
     * @param[in] sink 任意线程调用；为空表示不记录。实现不得在持锁时调用 sink。
     */
    using LogFn = std::function<void(const std::string&)>;
    void setLogSink(LogFn sink);

    /**
     * @brief query_interface 转发：只有 shot.image_processor / 版本 1 返回表。
     * @return 能力函数表指针；其它接口或版本返回 nullptr。
     */
    const void* queryInterface(const char* ifaceId, std::uint32_t minVersion);

    /** @brief 本对象提供的能力接口 id（"shot.image_processor"）。 */
    static const char* interfaceId();

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace script_host
