// ============================================================================
//  script_processor.cpp —— ShotImageProcessorV1 表与脚本处理器链
//
//  宿主 broker 通过 query_interface("shot.image_processor", 1) 拿到这张表；
//  process(self, image) 按 S2 排好的 order 依次调用启用的 processor 脚本：
//  单个脚本失败只 WARN 并继续，最后始终返回 0 —— 与宿主管线"处理器失败继续
//  保存"的语义一致；脚本是用户内容，一个脚本写错不能阻断整条截图链路。
//
//  self 是插件实例指针而不是本对象（见契约头注释），进程内只有一个 script.host
//  实例，所以回调用文件私有的活动状态指针定位当前状态。状态做成文件私有的
//  ActiveState 类型而不是直接塞进私有嵌套的 Impl：匿名命名空间里的 ABI 回调
//  没有访问 Impl 的权限，而回调必须保持 C 函数指针形式。
//
//  线程模型：process 只在宿主流水线 worker 线程调用；setProcessors / clear /
//  setLogSink 可来自任意线程（脚本启停、热重载、宿主 logger 注入）。process 在
//  锁内只拷贝快照与日志回调，锁外才调用脚本和 sink——脚本热重载会重入
//  setProcessors，持锁调用外部代码就是死锁。
// ============================================================================

#include "script_processor.h"

#include <cstdint>
#include <cstring>
#include <exception>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "shot_plugin_helpers/shot_iface_entry.h"

namespace script_host {
namespace {

/**
 * @brief 活动实例的处理器快照与日志回调。
 *
 * 单独成类型（而不是直接放进私有嵌套的 Impl）是为了让下面的 ABI 回调能拿到
 * 它：回调是匿名命名空间的自由函数，没有访问 Impl 的权限。
 */
struct ActiveState {
    mutable std::mutex mutex;                     /**< 保护下面两个字段 */
    std::vector<ScriptProcessorEntry> processors; /**< 按 order 排好的快照 */
    ScriptProcessor::LogFn logSink;               /**< 宿主日志；可为空 */
};

/** @brief 当前进程内的活动实例状态；一个 DLL 只有一个 script.host 实例。 */
ActiveState* g_activeState = nullptr;

/** @brief 写一条处理器失败 WARN；sink 为空时静默（宿主没接日志服务）。 */
void logFailure(const ScriptProcessor::LogFn& sink, const ScriptProcessorEntry& entry,
                const std::string& reason) {
    if (!sink) {
        return;
    }
    std::string message = "[script.host] 脚本处理器 " + entry.label;
    if (!entry.id.empty()) {
        message += " (" + entry.id + ")";
    }
    message += " 处理失败：" + reason + "；继续下一个脚本";
    sink(message);
}

/**
 * @brief shot.image_processor 的 process 回调。
 *
 * 硬语义：
 *   · 没有活动实例 = 没有处理器，返回 0；
 *   · image 为 nullptr 是宿主 bug，返回 1 但不崩；
 *   · 单个脚本失败只 WARN 并继续，最后始终返回 0（宿主管线据此继续保存）；
 *   · 异常绝不穿过 DLL 边界：脚本运行时抛的 C++ 异常在这里兜住转成 WARN。
 */
std::int32_t process_image(void* /*self*/, ShotImage* image) {
    ActiveState* state = g_activeState;
    if (state == nullptr) {
        return 0;
    }
    if (image == nullptr) {
        return 1;
    }

    std::vector<ScriptProcessorEntry> entries;
    ScriptProcessor::LogFn sink;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        entries = state->processors;  // 快照：热重载改的是 state 里的那一份
        sink = state->logSink;
    }

    for (const ScriptProcessorEntry& entry : entries) {
        if (!entry.invoke) {
            logFailure(sink, entry, "处理器回调为空");
            continue;
        }
        ScriptImage scriptImage(*image);
        std::string error;
        bool ok = false;
        try {
            ok = entry.invoke(scriptImage, error);
        } catch (const std::exception& ex) {
            error = std::string("脚本抛出异常：") + ex.what();
            ok = false;
        } catch (...) {
            error = "脚本抛出未知异常";
            ok = false;
        }
        if (!ok) {
            logFailure(sink, entry, error.empty() ? "脚本未给出原因" : error);
        }
    }
    return 0;
}

}  // namespace

struct ScriptProcessor::Impl {
    ActiveState state;
};

ScriptProcessor::ScriptProcessor() : m_impl(std::make_unique<Impl>()) {
    g_activeState = &m_impl->state;
}

ScriptProcessor::~ScriptProcessor() {
    if (g_activeState == &m_impl->state) {
        g_activeState = nullptr;
    }
}

void ScriptProcessor::setProcessors(std::vector<ScriptProcessorEntry> processors) {
    // 顺序由调用方负责（脚本运行时按 metadata.order 排好再传进来）；本类只按
    // 传入顺序调用，不再排序——entry 里本来也没有 order 字段。
    std::lock_guard<std::mutex> lock(m_impl->state.mutex);
    m_impl->state.processors = std::move(processors);
}

void ScriptProcessor::clear() {
    std::lock_guard<std::mutex> lock(m_impl->state.mutex);
    m_impl->state.processors.clear();
}

std::size_t ScriptProcessor::count() const {
    std::lock_guard<std::mutex> lock(m_impl->state.mutex);
    return m_impl->state.processors.size();
}

void ScriptProcessor::setLogSink(LogFn sink) {
    // 只换回调、不在锁里调用它：sink 是宿主 logger，回调里可能再进本插件。
    std::lock_guard<std::mutex> lock(m_impl->state.mutex);
    m_impl->state.logSink = std::move(sink);
}

const void* ScriptProcessor::queryInterface(const char* ifaceId,
                                            std::uint32_t minVersion) {
    if (ifaceId == nullptr || minVersion > 1 ||
        std::strcmp(ifaceId, interfaceId()) != 0) {
        return nullptr;
    }
    // struct_size / version 由 SHOT_OPS 填；函数表第一次 query 时初始化，
    // C++11 起函数内 static 初始化线程安全，宿主从任意线程 query 都没问题。
    static const ShotImageProcessorV1 kOps =
        SHOT_OPS(ShotImageProcessorV1, .process = &process_image);
    return &kOps;
}

const char* ScriptProcessor::interfaceId() { return SHOT_IFACE_IMAGE_PROCESSOR; }

}  // namespace script_host
