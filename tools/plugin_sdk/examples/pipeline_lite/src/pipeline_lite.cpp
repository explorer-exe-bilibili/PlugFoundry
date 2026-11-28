// 小型流水线示例实现：请求事件 → 有界队列 → worker → 借采集能力抓屏 → 借保存能力落盘 → 结果事件。
//
// 为什么事件回调里只入队：宿主的事件分发在 main 线程上，回调阻塞会拖住所有插件
// （docs/EVENT_BUS.md）。抓屏/编码都是阻塞系统调用，必须转到自己的线程。
//
// 为什么每次请求都重新 count/get，而不是在 start() 时缓存能力表：提供者可能被
// 宿主热禁用/热启用，缓存下来的能力表会指向已卸载/已销毁的实例。broker 的
// count/get 本来就是给"任意线程随时问"设计的，按请求现查是正确做法。
//
// 日志前缀用 [pipeline_lite]；失败原因用英文短语（脚本可匹配），不引入语言表保持最小。

#include "pipeline_lite.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "shot_plugin_helpers.h"

namespace pipeline_lite {
namespace {

// 有界队列上限：一条请求要抓屏 + 编码，通常几十到几百毫秒；取 4 避免请求排队过期。
constexpr std::size_t kQueueCapacity = 4;

// 保存插件写最终路径的缓冲；契约建议 1024。
constexpr std::uint32_t kSavePathSize = 1024;

// 单张截图允许的字节上限（防御坏插件报告异常尺寸导致 vector 分配爆炸）。
constexpr std::int64_t kMaxCaptureBytes = 256LL * 1024 * 1024;

// 事件主题全部带自己的插件命名空间，避免与宿主 capture.* 或其它插件冲突。
const char kRequestTopic[] = "example.pipeline_lite.request";
const char kDoneTopic[] = "example.pipeline_lite.done";
const char kFailedTopic[] = "example.pipeline_lite.failed";

// 借来的一个能力提供者：能力表 + 调用 self + 插件 id（已拷贝）。
struct BorrowedCapability {
    const void* table = nullptr; /**< 能力函数表；nullptr = 这次借用失败。 */
    void* self = nullptr;        /**< 能力函数表第一个参数，原样传。 */
    std::string owner;           /**< 提供者插件 id，只用于日志。 */

    /** @brief 这次借用是否拿到了能力表。 */
    bool valid() const noexcept { return table != nullptr; }
};

/**
 * @brief 向 broker 借某接口第一个可用的提供者。
 * @param[in] host 宿主服务表（提供 host_context）。
 * @param[in] caps 能力代理函数表；可为 nullptr。
 * @param[in] ifaceId 能力 id（如 SHOT_IFACE_SCREEN_CAPTURE）。
 * @return 借到的能力；没有提供者时 table 为 nullptr。
 */
BorrowedCapability borrowFirst(const ShotHostServices* host,
                               const ShotHostCapabilitiesV1* caps, const char* ifaceId) {
    BorrowedCapability found;
    if (host == nullptr || caps == nullptr || ifaceId == nullptr) {
        return found;
    }
    const std::uint32_t count = caps->count(host->host_context, ifaceId, 1);
    for (std::uint32_t index = 0; index < count; ++index) {
        // 调用方必须填 struct_size；get 成功时把 self/table/owner 三个都填好。
        ShotHostCapabilityV1 ref{};
        ref.struct_size = sizeof(ref);
        if (caps->get(host->host_context, ifaceId, 1, index, &ref) != 0 || ref.table == nullptr) {
            continue;
        }
        found.table = ref.table;
        found.self = ref.self;
        // out->owner 只保证到下一次 broker 调用前有效：立刻拷成 std::string。
        found.owner = ref.owner != nullptr ? ref.owner : "(unknown)";
        return found;
    }
    return found;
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

PipelineLite::~PipelineLite() {
    stop();  // 正常路径由 destroy 调；析构兜底，重复调用是空操作
}

bool PipelineLite::start(const ShotHostServices* host) {
    m_host = host;
    shot::Logger log(m_host);
    if (m_host == nullptr) {
        return false;
    }

    // 能力代理是 0.2.0 新增的宿主服务：老宿主没有它时安静降级（仍能收事件，
    // 只是借不到采集/保存能力）。metadata 的 requires: ["core>=0.2.0"] 已经保证
    // 不会在更老的宿主上被加载，这里的判空主要是容错与"能降级就降级"的习惯。
    void* caps = nullptr;
    if (SHOT_HAS_FIELD(m_host, ShotHostServices, query_interface) &&
        m_host->query_interface != nullptr) {
        caps = m_host->query_interface(m_host->host_context, SHOT_HOST_IFACE_CAPABILITIES, 1);
    }
    if (caps == nullptr) {
        log.warn("[pipeline_lite] 宿主没有 shot.host.capabilities（需要 PlugFoundry 0.2.0+），"
                 "流水线不可用");
    } else {
        m_caps = static_cast<const ShotHostCapabilitiesV1*>(caps);
        if (m_caps->struct_size < sizeof(ShotHostCapabilitiesV1) || m_caps->count == nullptr ||
            m_caps->get == nullptr) {
            m_caps = nullptr;
            log.warn("[pipeline_lite] shot.host.capabilities 表不完整，按没有服务处理");
        }
    }

    // 先起 worker 再订阅：订阅之后立刻到达的请求只会进队列，不需要额外的握手。
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stopping = false;
        m_queue.clear();
    }
    m_worker = std::thread(&PipelineLite::workerLoop, this);

    shot::EventBus bus(m_host);
    if (!bus.subscribe(kRequestTopic, &PipelineLite::onRequest, this)) {
        log.warn("[pipeline_lite] 订阅 example.pipeline_lite.request 失败（宿主无事件总线？），"
                 "流水线不可用");
        return false;
    }
    m_subscribed = true;
    log.info("[pipeline_lite] 小型流水线就绪：宿主上用 --publish example.pipeline_lite.request "
             "--expect example.pipeline_lite.done 触发");
    return true;
}

void PipelineLite::stop() {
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

void PipelineLite::onRequest(void* user, const char* /*topic*/, const void* data,
                             std::uint32_t len) {
    auto* self = static_cast<PipelineLite*>(user);
    if (self == nullptr) {
        return;
    }
    // 回调里不抛异常是硬要求（异常绝不跨越 DLL 边界）：解析失败只 WARN。
    try {
        self->handleRequestEvent(data, len);
    } catch (...) {
        shot::Logger(self->m_host).warn("[pipeline_lite] 处理请求事件时异常，已忽略本次事件");
    }
}

void PipelineLite::handleRequestEvent(const void* data, std::uint32_t len) {
    // 事件负载只在回调期间有效：先解析、把要用的字段拷进 Request，再入队。
    std::string payload;
    if (data != nullptr && len > 0) {
        payload.assign(static_cast<const char*>(data), len);
    }
    Request request;
    if (!payload.empty()) {
        const nlohmann::json event = nlohmann::json::parse(payload, nullptr, false);
        if (event.is_discarded() || !event.is_object()) {
            shot::Logger(m_host).warn("[pipeline_lite] 请求负载不是合法 JSON 对象，已忽略");
            return;
        }
        request.requestId = stringField(event, "request_id");
        request.directory = stringField(event, "directory");
        request.basename = stringField(event, "basename");
    }
    if (request.requestId.empty()) {
        request.requestId = "anonymous";  // 不强制请求方给 id，回传一个可见的占位
    }
    enqueue(std::move(request));
}

void PipelineLite::enqueue(Request request) {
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
        shot::Logger(m_host).warn("[pipeline_lite] 请求队列已满（上限 4），丢弃本次请求");
        return;
    }
    m_cv.notify_one();
}

void PipelineLite::workerLoop() {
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
            shot::Logger(m_host).warn("[pipeline_lite] 处理请求时异常，已发布失败事件");
            publishFailed(request, "worker", "unexpected exception");
        }
    }
}

void PipelineLite::process(const Request& request) {
    shot::Logger log(m_host);
    if (m_caps == nullptr) {
        publishFailed(request, "broker", "host has no capabilities service");
        return;
    }

    // ---- 阶段 1：采集。取第一个可用提供者，按 describe 的尺寸自己分配缓冲 ----
    const BorrowedCapability captureRef = borrowFirst(m_host, m_caps, SHOT_IFACE_SCREEN_CAPTURE);
    if (!captureRef.valid()) {
        publishFailed(request, "capture", "no screen_capture provider");
        return;
    }
    const auto* captureOps = static_cast<const ShotScreenCaptureV1*>(captureRef.table);
    if (!SHOT_HAS_FIELD(captureOps, ShotScreenCaptureV1, capture) ||
        captureOps->describe == nullptr || captureOps->capture == nullptr) {
        publishFailed(request, "capture", "incomplete screen_capture table");
        return;
    }
    ShotCaptureInfo info{};
    info.struct_size = sizeof(ShotCaptureInfo);
    if (captureOps->describe(captureRef.self, &info) != 0 || info.width <= 0 || info.height <= 0) {
        publishFailed(request, "capture", "describe failed");
        return;
    }
    if (info.pixel_format != SHOT_PIXEL_FORMAT_BGRA8) {
        publishFailed(request, "capture", "unsupported pixel format");
        return;
    }
    // BGRA8 = 4 字节/像素；用 int64 算尺寸先防溢出，再决定要不要分配。
    const std::int64_t rowBytes = static_cast<std::int64_t>(info.width) * 4;
    const std::int64_t byteCount = rowBytes * static_cast<std::int64_t>(info.height);
    if (byteCount <= 0 || byteCount > kMaxCaptureBytes) {
        publishFailed(request, "capture", "capture too large");
        return;
    }
    std::vector<std::uint8_t> pixels(static_cast<std::size_t>(byteCount));
    ShotImage image = {
        .struct_size  = sizeof(ShotImage),
        .pixel_format = SHOT_PIXEL_FORMAT_BGRA8,
        .data         = pixels.data(),
        .width        = info.width,
        .height       = info.height,
        .stride       = static_cast<std::int32_t>(rowBytes),
        .channels     = 4,
    };
    if (captureOps->capture(captureRef.self, &image) != 0) {
        publishFailed(request, "capture", "capture failed");
        return;
    }

    // ---- 阶段 2：保存。directory/basename 空 = 用保存插件自己的配置 ----
    const BorrowedCapability saverRef = borrowFirst(m_host, m_caps, SHOT_IFACE_IMAGE_SAVER);
    if (!saverRef.valid()) {
        publishFailed(request, "save", "no image_saver provider");
        return;
    }
    const auto* saverOps = static_cast<const ShotImageSaverV1*>(saverRef.table);
    if (!SHOT_HAS_FIELD(saverOps, ShotImageSaverV1, save) || saverOps->save == nullptr) {
        publishFailed(request, "save", "incomplete image_saver table");
        return;
    }
    char path[kSavePathSize] = {0};
    const std::int32_t saveRc =
        saverOps->save(saverRef.self, &image,
                       request.directory.empty() ? nullptr : request.directory.c_str(),
                       request.basename.empty() ? nullptr : request.basename.c_str(), path,
                       sizeof(path));
    if (saveRc != 0) {
        publishFailed(request, "save", "save returned non-zero");
        return;
    }
    const std::string savedPath(path);
    if (savedPath.empty()) {
        // 契约说成功时 path 里是最终路径；空路径信息量不够，但文件可能已经写成了。
        log.warn("[pipeline_lite] 保存插件返回成功但没有写回路径");
    }
    log.info("[pipeline_lite] 抓屏并保存完成：" + savedPath);
    publishDone(request, savedPath, image.width, image.height);
}

void PipelineLite::publishDone(const Request& request, const std::string& savedPath,
                               std::int32_t width, std::int32_t height) {
    const nlohmann::json event = {
        {"request_id", request.requestId},
        {"path", savedPath},
        {"width", width},
        {"height", height},
    };
    shot::EventBus bus(m_host);
    if (!bus.publish(kDoneTopic, event.dump())) {
        shot::Logger(m_host).warn("[pipeline_lite] 发布 " + std::string(kDoneTopic) + " 失败");
    }
}

void PipelineLite::publishFailed(const Request& request, const char* stage, const char* reason) {
    const nlohmann::json event = {
        {"request_id", request.requestId},
        {"stage", stage != nullptr ? stage : ""},
        {"reason", reason != nullptr ? reason : ""},
    };
    shot::EventBus bus(m_host);
    if (!bus.publish(kFailedTopic, event.dump())) {
        shot::Logger(m_host).warn("[pipeline_lite] 发布 " + std::string(kFailedTopic) + " 失败");
        return;
    }
    shot::Logger(m_host).warn("[pipeline_lite] 请求 " + request.requestId + " 失败（阶段 " +
                              (stage != nullptr ? stage : "") + "）");
}

}  // namespace pipeline_lite
