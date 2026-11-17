// pipeline_host 模板实现：请求事件 -> 有界队列 -> worker 线程 -> 借子插件能力表 -> 结果事件。
//
// 为什么事件回调里只入队：宿主的事件分发在 main 线程上，回调阻塞会拖住所有插件
// （document/EVENT_BUS.md）。真正的流水线工作（这里先是"借表 + 调用子插件"，
// 产品里可能是采集/编码/上传）必须转到自己的线程，否则宿主界面与其它插件都会卡。
//
// 为什么每次请求都重新 count/get，而不是在 start() 时缓存能力表：子插件可能被
// 宿主热禁用/热启用，缓存下来的能力表会指向已卸载/已销毁的实例。broker 的
// count/get 本来就是给"任意线程随时问"设计的，按请求现查是正确做法。
//
// 日志前缀用 [{{TARGET}}]，方便在宿主日志里精确 grep 到自己。模板不引入语言表
// （失败原因用英文短语，产品里应改成 i18n key + 语言表）。

#include "pipeline_host.h"

#include <cstddef>
#include <string>
#include <utility>

#include <nlohmann/json.hpp>

#include "shot_plugin_helpers.h"

namespace pipeline_host_template {
namespace {

// 有界队列上限：满则丢弃并 WARN。数值按"单条请求的处理耗时"调：模板的处理是
// 纯计算（几微秒），8 已经足够吸收突发；产品里如果一条请求要抓屏+编码几百毫秒，
// 就应取更小的值（2~4），避免请求在队列里排到过期。
constexpr std::size_t kQueueCapacity = 8;

// 事件主题全部带自己的插件命名空间，避免与宿主主题（capture.* 等）或其它插件冲突。
// 脚手架的占位符替换后，这三个主题就是 "acme.foo.pipeline.request" 这类具体名字。
const char kRequestTopic[] = "{{PLUGIN_ID}}.pipeline.request";
const char kDoneTopic[] = "{{PLUGIN_ID}}.pipeline.done";
const char kFailedTopic[] = "{{PLUGIN_ID}}.pipeline.failed";

/**
 * @brief 从 JSON 对象里读一个整数字段。
 * @param[in] event    已解析的事件对象。
 * @param[in] key      字段名。
 * @param[in] fallback 缺字段/类型不对时的缺省值。
 * @return 字段值或缺省值。
 */
std::int32_t intField(const nlohmann::json& event, const char* key, std::int32_t fallback) {
    const auto it = event.find(key);
    if (it == event.end() || !it->is_number_integer()) {
        return fallback;
    }
    return it->get<std::int32_t>();
}

/**
 * @brief 从 JSON 对象里读一个字符串字段。
 * @param[in] event 已解析的事件对象。
 * @param[in] key   字段名。
 * @return 字段值；缺字段/类型不对时返回空串。
 */
std::string stringField(const nlohmann::json& event, const char* key) {
    const auto it = event.find(key);
    if (it == event.end() || !it->is_string()) {
        return {};
    }
    return it->get<std::string>();
}

}  // namespace

PipelineHost::~PipelineHost() {
    stop();  // 正常路径由 destroy 调；析构兜底，重复调用是空操作
}

bool PipelineHost::start(const ShotHostServices* host) {
    m_host = host;
    shot::Logger log(m_host);
    if (m_host == nullptr) {
        return false;
    }

    // 能力代理是 0.2.0 新增的宿主服务：老宿主没有它时安静降级（仍能收事件，
    // 只是借不到子插件能力）。metadata 的 requires: ["core>=0.2.0"] 已经保证不会
    // 在更老的宿主上被加载，这里的判空主要是容错与"能降级就降级"的习惯。
    void* caps = nullptr;
    if (SHOT_HAS_FIELD(m_host, ShotHostServices, query_interface) &&
        m_host->query_interface != nullptr) {
        caps = m_host->query_interface(m_host->host_context, SHOT_HOST_IFACE_CAPABILITIES, 1);
    }
    if (caps == nullptr) {
        log.warn("[{{TARGET}}] 宿主没有 shot.host.capabilities（需要 Plugin-shot 0.2.0+），"
                 "子插件能力不可用");
    } else {
        m_caps = static_cast<const ShotHostCapabilitiesV1*>(caps);
        if (m_caps->struct_size < sizeof(ShotHostCapabilitiesV1) || m_caps->count == nullptr ||
            m_caps->get == nullptr) {
            m_caps = nullptr;
            log.warn("[{{TARGET}}] shot.host.capabilities 表不完整，按没有服务处理");
        }
    }

    // 先起 worker 再订阅：订阅之后立刻到达的请求只会进队列，不需要额外的握手。
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stopping = false;
        m_queue.clear();
    }
    m_worker = std::thread(&PipelineHost::workerLoop, this);

    shot::EventBus bus(m_host);
    if (!bus.subscribe(kRequestTopic, &PipelineHost::onRequest, this)) {
        log.warn("[{{TARGET}}] 订阅 {{PLUGIN_ID}}.pipeline.request 失败（宿主无事件总线？），"
                 "流水线不可用");
        return false;
    }
    m_subscribed = true;
    log.info("[{{TARGET}}] 流水线就绪：宿主上用 "
             "--publish {{PLUGIN_ID}}.pipeline.request --data '{\"value\":3}' 触发");
    return true;
}

void PipelineHost::stop() {
    // 先退订：宿主事件分发期间不能再回调一个正在销毁的状态（会踩悬空 this）。
    if (m_subscribed) {
        shot::EventBus bus(m_host);
        bus.unsubscribe(this);
        m_subscribed = false;
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stopping = true;   // 停止后新事件一律丢弃
        m_queue.clear();     // 未处理的请求直接丢弃：实例正在销毁，没人会等结果
    }
    m_cv.notify_all();
    if (m_worker.joinable()) {
        m_worker.join();     // 正在处理的那一条会跑完再退出（不 mid-flight 销毁状态）
    }
    m_caps = nullptr;
    m_host = nullptr;
}

void PipelineHost::onRequest(void* user, const char* /*topic*/, const void* data,
                             std::uint32_t len) {
    auto* self = static_cast<PipelineHost*>(user);
    if (self == nullptr) {
        return;
    }
    // 回调里不抛异常是硬要求（异常绝不跨越 DLL 边界）：解析失败只 WARN。
    try {
        self->handleRequestEvent(data, len);
    } catch (...) {
        shot::Logger(self->m_host).warn("[{{TARGET}}] 处理请求事件时异常，已忽略本次事件");
    }
}

void PipelineHost::handleRequestEvent(const void* data, std::uint32_t len) {
    // 事件负载只在回调期间有效：先解析、把要用的字段拷进 Request，再入队。
    std::string payload;
    if (data != nullptr && len > 0) {
        payload.assign(static_cast<const char*>(data), len);
    }
    Request request;
    if (!payload.empty()) {
        const nlohmann::json event = nlohmann::json::parse(payload, nullptr, false);
        if (event.is_discarded() || !event.is_object()) {
            shot::Logger(m_host).warn("[{{TARGET}}] 请求负载不是合法 JSON 对象，已忽略");
            return;
        }
        request.requestId = stringField(event, "request_id");
        request.value = intField(event, "value", 0);
    }
    if (request.requestId.empty()) {
        request.requestId = "anonymous";  // 不强制请求方给 id，回传一个可见的占位
    }
    enqueue(std::move(request));
}

void PipelineHost::enqueue(Request request) {
    bool dropped = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_stopping) {
            return;
        }
        if (m_queue.size() >= kQueueCapacity) {
            dropped = true;  // 在锁外记日志：host->log 可能做 IO，别占着队列锁
        } else {
            m_queue.push_back(std::move(request));
        }
    }
    if (dropped) {
        shot::Logger(m_host).warn("[{{TARGET}}] 请求队列已满（上限 8），丢弃本次请求");
        return;
    }
    m_cv.notify_one();
}

void PipelineHost::workerLoop() {
    for (;;) {
        Request request;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_cv.wait(lock, [this] { return m_stopping || !m_queue.empty(); });
            if (m_stopping && m_queue.empty()) {
                return;
            }
            request = std::move(m_queue.front());
            m_queue.pop_front();
        }
        // worker 线程上的异常同样不能逃逸（std::thread 里抛出 = std::terminate）。
        try {
            process(request);
        } catch (...) {
            shot::Logger(m_host).warn("[{{TARGET}}] 处理请求时异常，已忽略本次请求");
        }
    }
}

void PipelineHost::process(const Request& request) {
    if (m_caps == nullptr) {
        publishFailed(request, "broker", "host has no capabilities service");
        return;
    }
    const WorkSummary summary = runChildWorkers(request.value);
    if (summary.failed) {
        publishFailed(request, "worker", "child worker failed");
        return;
    }
    publishDone(request, summary);
}

PipelineHost::WorkSummary PipelineHost::runChildWorkers(std::int32_t input) {
    WorkSummary summary;
    shot::Logger log(m_host);

    // broker 的 count/get 任意线程可调；这里在 worker 线程上按请求枚举当前提供者。
    summary.providers = m_caps->count(m_host->host_context, kChildIfaceId, kChildIfaceVersion);
    for (std::uint32_t index = 0; index < summary.providers; ++index) {
        // 调用方必须填 struct_size；get 成功时把 self/table/owner 三个都填好。
        ShotHostCapabilityV1 ref{};
        ref.struct_size = sizeof(ref);
        if (m_caps->get(m_host->host_context, kChildIfaceId, kChildIfaceVersion, index, &ref) != 0 ||
            ref.table == nullptr) {
            log.warn("[{{TARGET}}] 取第 " + std::to_string(index) + " 个子插件能力表失败，跳过");
            summary.failed = true;
            continue;
        }
        // out->owner 只保证到下一次 broker 调用前有效：立刻拷成 std::string。
        if (!summary.owners.empty()) {
            summary.owners.append(",");
        }
        summary.owners.append(ref.owner != nullptr ? ref.owner : "(unknown)");

        const auto* ops = static_cast<const ChildWorkerV1*>(ref.table);
        // 子插件可能是用旧头编的：先看表够不够长、版本认不认识、函数在不在。
        if (ops->struct_size < sizeof(ChildWorkerV1) || ops->version < kChildIfaceVersion ||
            ops->run == nullptr) {
            log.warn("[{{TARGET}}] 子插件 " + summary.owners + " 的能力表过旧/不完整，跳过");
            summary.failed = true;
            continue;
        }
        // 关键：能力函数表第一个参数是 provider 实例指针，用 broker 一并交回的 self。
        const std::int32_t one = ops->run(ref.self, input);
        if (one < 0) {
            log.warn("[{{TARGET}}] 子插件 " + summary.owners + " 返回失败，本次请求按失败处理");
            summary.failed = true;
            continue;
        }
        summary.result += one;
    }
    return summary;
}

void PipelineHost::publishDone(const Request& request, const WorkSummary& summary) {
    const nlohmann::json event = {
        {"request_id", request.requestId},
        {"value", request.value},
        {"result", summary.result},
        {"providers", summary.providers},
        {"owners", summary.owners},
    };
    shot::EventBus bus(m_host);
    if (!bus.publish(kDoneTopic, event.dump())) {
        shot::Logger(m_host).warn("[{{TARGET}}] 发布 " + std::string(kDoneTopic) + " 失败");
        return;
    }
    shot::Logger(m_host).info("[{{TARGET}}] 请求 " + request.requestId + " 完成（结果 " +
                              std::to_string(summary.result) + "，子插件 " +
                              std::to_string(summary.providers) + " 个）");
}

void PipelineHost::publishFailed(const Request& request, const char* stage, const char* reason) {
    const nlohmann::json event = {
        {"request_id", request.requestId},
        {"value", request.value},
        {"stage", stage != nullptr ? stage : ""},
        {"reason", reason != nullptr ? reason : ""},
    };
    shot::EventBus bus(m_host);
    if (!bus.publish(kFailedTopic, event.dump())) {
        shot::Logger(m_host).warn("[{{TARGET}}] 发布 " + std::string(kFailedTopic) + " 失败");
        return;
    }
    shot::Logger(m_host).warn("[{{TARGET}}] 请求 " + request.requestId + " 失败（阶段 " +
                              (stage != nullptr ? stage : "") + "）");
}

}  // namespace pipeline_host_template
