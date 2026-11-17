#include "capture_pipeline.h"

#include <chrono>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

#include <nlohmann/json.hpp>

#include "pipeline_i18n.h"
#include "plugin_entry.h"
#include "shot_plugin_helpers.h"

// ============================================================================
//  capture_pipeline.cpp —— 流水线生命周期、有界队列与 worker 循环
//
//  数据流（详细线程/锁说明见 capture_pipeline.h 的文件头）：
//    capture.request  ──main 分发回调──►  有界队列  ──worker──►  capture → crop
//                                                                 → process → save
//                                                                 → 发布结果
//
//  三条纪律（与旧宿主实现相同，别改）：
//    1. main 线程的回调只做"拷贝负载 + 入队"，绝不跑插件；
//    2. worker 串行执行插件能力；插件提供者的存活由宿主 consumes 保护（禁用保护 +
//       逆序卸载），本插件不再自己持宿主生命周期锁；
//    3. worker 发布的 capture.done / capture.failed 走事件总线（只入队、非阻塞），
//       订阅回调仍然在 main 线程执行 —— 所以 worker 永远不需要等 main。
// ============================================================================

namespace capture_pipeline {
namespace {

// 主题约定见 document/CAPTURE.md §3 与 document/EVENT_BUS.md §4。
constexpr char kCaptureRequestTopic[] = "capture.request";
constexpr char kCaptureDoneTopic[] = "capture.done";
constexpr char kCaptureFailedTopic[] = "capture.failed";

// 请求队列上限：worker 串行执行，一张 4K 图要几百毫秒；队列再长只会让用户觉得
// "点了很多次怎么现在才截"。4 条足够吸收连点，超出的丢弃并 WARN（验收要求有日志）。
constexpr std::size_t kMaxQueuedRequests = 4;

}  // namespace

CapturePipeline::CapturePipeline() = default;

CapturePipeline::~CapturePipeline() { stop(); }

bool CapturePipeline::start(const ShotHostServices* host) {
    m_host = host;
    m_broker.attach(host);
    shot::Logger log(host);
    if (!m_broker.available()) {
        log.warn(
            "[capture.pipeline] 宿主没有提供能力代理服务（shot.host.capabilities），截图不可用"
            "（旧版宿主？）");
    }

    // 语言表：托盘文案、插件名与 capture.failed.reason 都靠它；失败不致命，回退中文。
    try {
        auto i18n = std::make_unique<shot::I18n>(host, kCapturePipeline.id);
        std::size_t tableCount = 0;
        const char* const* tables = languageTables(tableCount);
        if (!i18n->loadTables(tables, tableCount)) {
            log.warn("[capture.pipeline] 语言表解析失败，界面文案回退为中文");
        }
        m_i18n = std::move(i18n);
    } catch (...) {
        m_i18n.reset();
        log.warn("[capture.pipeline] 初始化多语言异常，界面文案回退为中文");
    }

    // 事件订阅：先订阅再起 worker，避免启动阶段漏掉事件。
    shot::EventBus bus(host);
    if (bus.available()) {
        m_subscribed =
            bus.subscribe(kCaptureRequestTopic, &CapturePipeline::onCaptureRequest, this);
        if (!m_subscribed) {
            log.warn("[capture.pipeline] 订阅 capture.request 失败，截图入口不可用");
        }
    } else {
        log.warn("[capture.pipeline] 宿主未提供事件总线（旧版宿主？），无法接收 capture.request");
    }

    // 托盘菜单与 CLI 别名：数据贡献走 lists.add，宿主只读快照。
    publishLists();

    bool started = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_workerRunning) {
            try {
                m_worker = std::thread(&CapturePipeline::workerLoop, this);
                m_workerRunning = true;
                started = true;
            } catch (...) {
                // 线程创建失败只是"截图不可用"：实例仍要在插件页可见、可被禁用/重试。
                log.error("[capture.pipeline] 创建 worker 线程失败，截图不可用");
            }
        } else {
            started = true;
        }
    }
    if (started) {
        log.info("[capture.pipeline] 工作线程已启动（请求队列上限 " +
                 std::to_string(kMaxQueuedRequests) + "）");
    }
    return started;
}

void CapturePipeline::stop() {
    // 顺序有讲究：先退订（之后不会再有新回调进来），再置停止并丢弃未开始的请求，
    // 最后 join —— 正在执行的那张图会先走完，worker 退出后宿主才继续销毁插件。
    if (m_subscribed) {
        shot::EventBus bus(m_host);
        bus.unsubscribe(this);
        m_subscribed = false;
    }
    std::deque<PendingRequest> abandoned;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_workerRunning) {
            return;  // 没启动过 / 已停止：重复调用是空操作
        }
        m_stopping = true;
        abandoned.swap(m_queue);  // 宿主退出/插件禁用：没开始的请求不再执行
    }
    m_requestCv.notify_all();
    if (m_worker.joinable()) {
        m_worker.join();
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_workerRunning = false;
        m_stopping = false;
    }
    shot::Logger(m_host).info("[capture.pipeline] 工作线程已停止（丢弃 " +
                              std::to_string(abandoned.size()) + " 条未开始的请求）");
}

void CapturePipeline::onCaptureRequest(void* user, const char* /*topic*/, const void* data,
                                       uint32_t len) {
    auto* pipeline = static_cast<CapturePipeline*>(user);
    if (pipeline == nullptr) {
        return;
    }
    // 回调运行在宿主分发线程（main）：这里只做"拷贝负载 + 入队"，抓屏/编码在
    // worker 上跑，事件循环不会因为一次采集而停摆。
    std::string payload;
    if (data != nullptr && len != 0) {
        payload.assign(static_cast<const char*>(data), len);
    }
    pipeline->enqueue(std::move(payload));
}

bool CapturePipeline::enqueue(std::string payload) {
    std::uint64_t sequence = 0;
    std::size_t queued = 0;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_workerRunning) {
            shot::Logger(m_host).warn(
                "[capture.pipeline] capture.request 被丢弃：工作线程未启动（宿主还在初始化或已退出）");
            return false;
        }
        if (m_queue.size() >= kMaxQueuedRequests) {
            // 验收要求：队列满必须留下明确日志，用户/开发者能看出"这次点击被丢了"。
            shot::Logger(m_host).warn(
                "[capture.pipeline] capture.request 队列已满（上限 " +
                std::to_string(kMaxQueuedRequests) + "），丢弃本次请求");
            return false;
        }
        sequence = ++m_nextSequence;
        m_queue.push_back(PendingRequest{sequence, std::move(payload)});
        queued = m_queue.size();
    }
    m_requestCv.notify_one();
    shot::Logger(m_host).info("[capture.pipeline] capture.request 入队：序号 #" +
                              std::to_string(sequence) + "（排队 " + std::to_string(queued) + "）");
    return true;
}

void CapturePipeline::workerLoop() {
    for (;;) {
        PendingRequest request;
        std::size_t remaining = 0;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_requestCv.wait(lock, [this] { return m_stopping || !m_queue.empty(); });
            if (m_queue.empty()) {
                return;  // m_stopping 且队列已清空：退出（stop 负责 join）
            }
            request = std::move(m_queue.front());
            m_queue.pop_front();
            remaining = m_queue.size();
        }

        shot::Logger log(m_host);
        log.info("[capture.pipeline] capture worker: 开始 #" + std::to_string(request.sequence) +
                 "（排队 " + std::to_string(remaining) + "）");
        const auto startedAt = std::chrono::steady_clock::now();
        const PipelineResult result = runPipeline(request.payload);
        if (result.skipped) {
            // 区域框选占位请求：不采集、不落盘、不发任何 capture.* 事件。
            // debug 级别是刻意的：用户正常工作路径，不该刷 info 日志。
            log.debug("[capture.pipeline] capture worker: 完成 #" +
                      std::to_string(request.sequence) +
                      "：区域框选请求交给 region_selector，流水线不采集");
        } else {
            publishResult(result);
            const auto elapsedMs =
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - startedAt)
                    .count();
            log.info("[capture.pipeline] capture worker: 完成 #" +
                     std::to_string(request.sequence) + "：" + (result.ok ? "成功" : "失败") +
                     "，用时 " + std::to_string(elapsedMs) + " ms");
        }
    }
}

void CapturePipeline::publishResult(const PipelineResult& result) {
    shot::EventBus bus(m_host);
    shot::Logger log(m_host);
    if (!result.ok) {
        const char* const stage = (result.failStage != nullptr) ? result.failStage : "capture";
        const std::string reason =
            formatLocalized(m_i18n.get(), result.failKey, result.failArg0, result.failArg1);
        log.warn("[capture.pipeline] " + std::string(stage) + " 阶段失败：" +
                 formatChinese(result.failKey, result.failArg0, result.failArg1));
        nlohmann::json payload;
        payload["stage"] = stage;
        payload["reason"] = reason;
        if (!bus.publish(kCaptureFailedTopic, payload.dump())) {
            log.warn("[capture.pipeline] 发布 capture.failed 失败（事件队列满或宿主太旧）");
        }
        return;
    }
    nlohmann::json payload;
    payload["path"] = result.savedPath;
    payload["width"] = result.width;
    payload["height"] = result.height;
    payload["processors"] = result.processors;
    if (!bus.publish(kCaptureDoneTopic, payload.dump())) {
        log.warn("[capture.pipeline] 发布 capture.done 失败（事件队列满或宿主太旧）");
    }
    log.info("[capture.pipeline] 已保存 " + result.savedPath + "（" +
             std::to_string(result.width) + "x" + std::to_string(result.height) + "，" +
             std::to_string(result.processors) + " 个处理器生效）");
}

void CapturePipeline::setFailure(PipelineResult& result, const char* stage, const char* key,
                                 std::string arg0, std::string arg1) {
    result.ok = false;
    result.failStage = stage;
    result.failKey = key;
    result.failArg0 = std::move(arg0);
    result.failArg1 = std::move(arg1);
}

}  // namespace capture_pipeline
