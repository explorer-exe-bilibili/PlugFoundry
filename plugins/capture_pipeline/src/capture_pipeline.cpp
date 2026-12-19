#include "capture_pipeline.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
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
//  capture_pipeline.cpp —— 流水线生命周期、队列、worker 循环与同步 finalize 入口
//
//  数据流（详细线程/锁说明见 capture_pipeline.h 的文件头）：
//    capture.request  ──main 分发回调──►  队列  ──worker──►  capture → crop → 公共末端
//    shot.image_pipeline::finalize ──调用线程解析选项/入队并等待──► 队列 ──worker──► 公共末端
//    公共末端 = finalizeImage（pipeline_stages.cpp）：全部处理器（可按选项跳过）→
//               第一个保存器 → 结果
//
//  三条纪律（与旧宿主实现相同，别改）：
//    1. main 线程的回调只做"拷贝负载 + 入队"，绝不跑插件；
//    2. worker 串行执行插件能力；插件提供者的存活由宿主 consumes 保护（禁用级联 +
//       逆序卸载），本插件不再自己持宿主生命周期锁；
//    3. worker 发布的 capture.done / capture.failed 走事件总线（只入队、非阻塞），
//       订阅回调仍然在 main 线程执行 —— 所以 worker 永远不需要等 main。
//
//  同步 finalize 的额外纪律：
//    · 同步任务与异步请求共用同一个队列/worker，保证处理器、保存器同一实例不并发；
//    · 同步任务不占 4 条异步上限、绝不被丢弃；调用线程只等自己的任务完成或被 stop 取消；
//    · options_json 在调用线程、入队前严格解析，队列里只带解析后的 skipProcessors bool，
//      不保留调用方字符串指针（返回后调用方不必再保留）；
//    · stop() 取消未执行的同步任务并唤醒等待者，等在途任务完成后 join worker，最后等
//      所有 finalize 调用离开对象（m_activeFinalizers 归零）才返回。
// ============================================================================

namespace capture_pipeline {
namespace {

// 主题约定见 document/CAPTURE.md §3 与 document/EVENT_BUS.md §4。
constexpr char kCaptureRequestTopic[] = "capture.request";
constexpr char kCaptureDoneTopic[] = "capture.done";
constexpr char kCaptureFailedTopic[] = "capture.failed";

// 普通异步请求队列上限：worker 串行执行，一张 4K 图要几百毫秒；队列再长只会让用户觉得
// "点了很多次怎么现在才截"。4 条足够吸收连点，超出的丢弃并 WARN（验收要求有日志）。
// 只约束 capture.request；同步 finalize 任务不占这 4 条、不设上限、绝不丢弃。
constexpr std::size_t kMaxQueuedRequests = 4;

// shot.image_pipeline::finalize 的返回码（契约见 include/plugin_api/image_pipeline.h）。
constexpr std::int32_t kFinalizeOk = 0;               /**< 成功且已发布 capture.done */
constexpr std::int32_t kFinalizeInvalidArgument = 1;  /**< 参数非法：不入队、不发事件 */
constexpr std::int32_t kFinalizeUnavailable = 2;      /**< 不可用/停止中/未运行/排队被取消 */
constexpr std::int32_t kFinalizeSaveFailed = 3;       /**< 保存阶段失败，已发布 capture.failed */

// finalize 的 options_json 长度上限（UTF-8 字节数，不含结尾 NUL；契约见 image_pipeline.h）。
constexpr std::size_t kMaxFinalizeOptionsBytes = 4096;

/**
 * @brief options_json 的"空串/纯空白"判定所用的 ASCII 空白。
 *
 * 显式列出字节，不依赖 locale 的 isspace，避免不同运行环境对高位字节的判定漂移。
 * @param[in] ch 待判定的字节。
 * @return true = 空格、制表、换行、回车、垂直制表或换页。
 */
bool isAsciiWhitespace(unsigned char ch) {
    return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\v' || ch == '\f';
}

/**
 * @brief 严格解析 finalize 的 options_json（调用方线程、入队前执行）。
 *
 * 接受 NULL、空串、纯 ASCII 空白、{}、{"skip_processors":false} 与
 * {"skip_processors":true}；其余一律拒绝：超长、非法 JSON、非对象、尾随垃圾、未知 key、
 * skip_processors 值不是 JSON boolean。失败原因只返回固定文案，绝不回显调用方输入原文。
 *
 * @param[in]  optionsJson   调用方传入的选项字符串（可 NULL）。
 * @param[out] skipProcessors 解析结果：true = 跳过全部处理器；默认 false（运行全部处理器）。
 * @param[out] reason        失败（返回 false）时写入固定的中文原因，供外层记简洁 WARN。
 * @return true = 合法（含默认）；false = 参数非法，应返回 1 且不入队、不执行、不发事件。
 */
bool parseFinalizeOptions(const char* optionsJson, bool& skipProcessors, const char*& reason) {
    skipProcessors = false;
    if (optionsJson == nullptr) {
        return true;
    }
    // 有界扫描长度：不信任未以 NUL 结尾的输入；读到第 4097 个字节仍未结束就按超长拒绝。
    std::size_t length = 0;
    while (length <= kMaxFinalizeOptionsBytes && optionsJson[length] != '\0') {
        ++length;
    }
    if (length > kMaxFinalizeOptionsBytes) {
        reason = "options_json 超过 4096 字节上限";
        return false;
    }
    bool whitespaceOnly = true;
    for (std::size_t index = 0; index < length; ++index) {
        if (!isAsciiWhitespace(static_cast<unsigned char>(optionsJson[index]))) {
            whitespaceOnly = false;
            break;
        }
    }
    if (whitespaceOnly) {
        return true;  // NULL、空串或纯空白 = 默认：运行全部处理器。
    }
    // nlohmann-json 默认跳过 UTF-8 BOM；BOM 不是 JSON 文本的一部分，契约要求严格 JSON 对象，
    // 这里显式拒绝，避免带 BOM 的输入被静默接受。
    if (length >= 3 && static_cast<unsigned char>(optionsJson[0]) == 0xEF &&
        static_cast<unsigned char>(optionsJson[1]) == 0xBB &&
        static_cast<unsigned char>(optionsJson[2]) == 0xBF) {
        reason = "options_json 不接受 UTF-8 BOM";
        return false;
    }
    // 严格 JSON：语法错误、尾随垃圾、非 UTF-8 都解析失败；allow_exceptions=false 不抛异常。
    const nlohmann::json parsed =
        nlohmann::json::parse(optionsJson, nullptr, /*allow_exceptions=*/false);
    if (parsed.is_discarded()) {
        reason = "options_json 不是合法的 UTF-8 JSON（或含尾随垃圾）";
        return false;
    }
    if (!parsed.is_object()) {
        reason = "options_json 必须是 JSON 对象";
        return false;
    }
    for (const auto& item : parsed.items()) {
        if (item.key() != "skip_processors") {
            reason = "不支持的选项 key（仅支持 skip_processors）";
            return false;
        }
        if (!item.value().is_boolean()) {
            reason = "skip_processors 必须是 JSON boolean";
            return false;
        }
        skipProcessors = item.value().get<bool>();
    }
    return true;
}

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
    // 顺序有讲究：先退订（之后不会再有新的异步回调进来），再置停止、取消/丢弃未开始的
    // 排队任务并唤醒等待者，然后 join —— 正在执行的那个任务会先走完，worker 退出后
    // 宿主才继续销毁插件。最后等所有已进入的 finalize 调用离开本对象再返回。
    if (m_subscribed) {
        shot::EventBus bus(m_host);
        bus.unsubscribe(this);
        m_subscribed = false;
    }
    std::deque<QueuedJob> abandoned;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_workerRunning) {
            return;  // 没启动过 / 已停止：重复调用是空操作
        }
        m_stopping = true;
        abandoned.swap(m_queue);  // 宿主退出/插件禁用：没开始的任务不再执行
        m_asyncQueued = 0;
        // 尚未执行的同步任务：标记取消，由等待者自己返回 2（未执行、不发事件）。
        // 正在执行的那个不在队列里，不能在这里动它——由 worker 走完后唤醒等待者。
        for (QueuedJob& job : abandoned) {
            if (job.sync != nullptr) {
                job.sync->cancelled = true;
            }
        }
    }
    m_requestCv.notify_all();  // worker 醒来：看到 stopping + 空队列后退出
    m_doneCv.notify_all();     // 被取消的 finalize 等待者立即醒来返回 2
    if (m_worker.joinable()) {
        m_worker.join();
    }
    {
        // worker 已退出：在途的同步任务一定已经写回结果并唤醒调用方。这里再等这些
        // 调用方把 m_activeFinalizers 归还（它们此后不再访问本对象），之后才能销毁。
        std::unique_lock<std::mutex> lock(m_mutex);
        m_finalizersCv.wait(lock, [this] { return m_activeFinalizers == 0; });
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
        if (m_stopping) {
            // stop() 已经清过队列：不能在这之后才入队，否则请求会残留在无人执行的队列里。
            shot::Logger(m_host).warn(
                "[capture.pipeline] capture.request 被丢弃：流水线正在停止");
            return false;
        }
        // 上限只数异步请求：同步 finalize 任务也在 m_queue 里，但不占这 4 条。
        if (m_asyncQueued >= kMaxQueuedRequests) {
            // 验收要求：队列满必须留下明确日志，用户/开发者能看出"这次点击被丢了"。
            shot::Logger(m_host).warn(
                "[capture.pipeline] capture.request 队列已满（上限 " +
                std::to_string(kMaxQueuedRequests) + "），丢弃本次请求");
            return false;
        }
        sequence = ++m_nextSequence;
        m_queue.push_back(QueuedJob{sequence, std::move(payload), nullptr});
        ++m_asyncQueued;
        queued = m_queue.size();
    }
    m_requestCv.notify_one();
    shot::Logger(m_host).info("[capture.pipeline] capture.request 入队：序号 #" +
                              std::to_string(sequence) + "（排队 " + std::to_string(queued) + "）");
    return true;
}

std::int32_t CapturePipeline::finalize(ShotImage* image, const char* optionsJson, char* path,
                                       std::uint32_t path_size, std::uint32_t* processors) {
    // 输出先归零：参数非法、排队取消、失败时调用方都拿到确定值（path 为空串）。
    if (path != nullptr && path_size > 0) {
        path[0] = '\0';
    }
    if (processors != nullptr) {
        *processors = 0;
    }
    // options_json 在本调用线程、入队前严格解析：非法返回 1（不入队、不执行、不发事件）。
    // 解析结果只有 skipProcessors 这个 bool 会进入同步任务，不保留 optionsJson 指针。
    bool skipProcessors = false;
    const char* optionsError = nullptr;
    if (!parseFinalizeOptions(optionsJson, skipProcessors, optionsError)) {
        try {
            shot::Logger(m_host).warn(
                std::string("[capture.pipeline] image_pipeline 选项非法：") +
                ((optionsError != nullptr) ? optionsError : "未知原因"));
        } catch (...) {
            // 日志字符串分配失败不改变返回码：仍是参数非法（1），不入队。
        }
        return kFinalizeInvalidArgument;
    }
    if (image == nullptr || path == nullptr || path_size == 0) {
        return kFinalizeInvalidArgument;
    }
    // 只接受已就绪的 BGRA8 四通道整图：不采集、不裁剪、不转换格式，字段不全/非法直接拒绝，
    // 不入队也不发任何 capture.* 事件。
    if (!SHOT_HAS_FIELD(image, ShotImage, channels) || image->data == nullptr ||
        image->width <= 0 || image->height <= 0 ||
        image->pixel_format != SHOT_PIXEL_FORMAT_BGRA8 || image->channels != 4) {
        return kFinalizeInvalidArgument;
    }
    // stride 按 ShotImage 契约允许负值（自底向上）或大于 width*4（行尾填充），但行距
    // 绝对值必须至少容纳一行有效像素；用 int64 取绝对值，避免 -INT32_MIN 溢出。
    const std::int64_t rowBytes = static_cast<std::int64_t>(image->width) * 4;
    const std::int64_t stride = static_cast<std::int64_t>(image->stride);
    const std::int64_t absStride = (stride < 0) ? -stride : stride;
    if (absStride < rowBytes) {
        return kFinalizeInvalidArgument;
    }

    // 同步任务对象在本调用方栈上：任务完成（worker 写回结果并置 done）或排队阶段被
    // stop 取消之前，本函数不会返回，所以队列里的 SyncJob* 一直有效。
    SyncJob job;
    job.image = image;
    job.path = path;
    job.pathSize = path_size;
    job.skipProcessors = skipProcessors;
    std::uint64_t sequence = 0;
    std::size_t queued = 0;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_workerRunning || m_stopping) {
            return kFinalizeUnavailable;
        }
        sequence = ++m_nextSequence;
        try {
            m_queue.push_back(QueuedJob{sequence, std::string{}, &job});
        } catch (...) {
            // 入队分配失败等同于流水线不可用：未执行、不发任何 capture.* 事件。
            return kFinalizeUnavailable;
        }
        ++m_activeFinalizers;
        queued = m_queue.size();
    }
    m_requestCv.notify_one();
    try {
        shot::Logger(m_host).info("[capture.pipeline] image_pipeline 提交入队：序号 #" +
                                  std::to_string(sequence) + "（排队 " +
                                  std::to_string(queued) + "）");
    } catch (...) {
        // 日志字符串分配失败不影响本次提交：后面照常等待任务完成。
    }

    std::unique_lock<std::mutex> lock(m_mutex);
    m_doneCv.wait(lock, [&job] { return job.done || job.cancelled; });
    const bool cancelled = job.cancelled;
    if (!cancelled && processors != nullptr) {
        *processors = job.processors;
    }
    const std::int32_t code = cancelled ? kFinalizeUnavailable : job.code;
    --m_activeFinalizers;
    // 仍在持锁时通知；stop() 看到计数归零后可能立刻销毁本对象，此后不得再访问成员。
    m_finalizersCv.notify_all();
    lock.unlock();
    return code;
}

void CapturePipeline::workerLoop() {
    for (;;) {
        QueuedJob job;
        std::size_t remaining = 0;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_requestCv.wait(lock, [this] { return m_stopping || !m_queue.empty(); });
            if (m_queue.empty()) {
                return;  // m_stopping 且队列已清空：退出（stop 负责 join）
            }
            job = std::move(m_queue.front());
            m_queue.pop_front();
            if (job.sync == nullptr) {
                --m_asyncQueued;  // 同步任务不占 4 条异步上限
            }
            remaining = m_queue.size();
        }

        if (job.sync != nullptr) {
            runSyncJob(job.sync, job.sequence);
            continue;
        }

        shot::Logger log(m_host);
        log.info("[capture.pipeline] capture worker: 开始 #" + std::to_string(job.sequence) +
                 "（排队 " + std::to_string(remaining) + "）");
        const auto startedAt = std::chrono::steady_clock::now();
        const PipelineResult result = runPipeline(job.payload);
        if (result.skipped) {
            // 区域框选占位请求：不采集、不落盘、不发任何 capture.* 事件。
            // debug 级别是刻意的：用户正常工作路径，不该刷 info 日志。
            log.debug("[capture.pipeline] capture worker: 完成 #" +
                      std::to_string(job.sequence) +
                      "：区域框选请求交给 region_selector，流水线不采集");
        } else {
            publishResult(result);
            const auto elapsedMs =
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - startedAt)
                    .count();
            log.info("[capture.pipeline] capture worker: 完成 #" +
                     std::to_string(job.sequence) + "：" + (result.ok ? "成功" : "失败") +
                     "，用时 " + std::to_string(elapsedMs) + " ms");
        }
    }
}

void CapturePipeline::runSyncJob(SyncJob* job, std::uint64_t sequence) {
    shot::Logger log(m_host);
    const auto startedAt = std::chrono::steady_clock::now();
    const std::uint32_t pathSize = job->pathSize;  // done 之后不能再解引用 job（调用方随时返回）
    const bool skipProcessors = job->skipProcessors;  // 入队前已解析；不保留调用方 options 指针
    try {
        log.info("[capture.pipeline] image_pipeline worker: 开始 #" + std::to_string(sequence));
    } catch (...) {
        // 日志失败不影响任务执行；下面仍会写回结果并唤醒调用方。
    }

    std::uint32_t processed = 0;
    std::int32_t code = kFinalizeSaveFailed;
    std::string savedPath;
    try {
        if (!m_broker.available()) {
            // 没有能力代理 = 流水线不可用：不执行处理器/保存器，也不发任何 capture.* 事件。
            code = kFinalizeUnavailable;
        } else {
            PipelineResult result = finalizeImage(*job->image, processed, skipProcessors);
            if (result.ok) {
                savedPath = result.savedPath;
                code = kFinalizeOk;
            } else {
                code = kFinalizeSaveFailed;
            }
            // 成功发 capture.done；保存失败发 capture.failed（stage="save"）。事件都在 worker
            // 上发布，调用方不另发；先发布再唤醒调用方，保证 finalize 返回 0/3 时事件已入总线。
            publishResult(result);
        }
    } catch (...) {
        // 异常不能逃出 worker，更不能让同步调用方永久阻塞：按保存阶段失败收尾并唤醒。
        // processed 保留抛出前已成功的处理器个数（契约要求失败时也写回）。
        savedPath.clear();
        code = kFinalizeSaveFailed;
        try {
            log.error("[capture.pipeline] 同步提交执行异常，按保存阶段失败返回");
        } catch (...) {
            // 日志也不允许再抛：后面必须写回结果并通知等待者。
        }
    }

    bool truncated = false;
    if (code == kFinalizeOk) {
        // 保存器写回的路径可能比调用方缓冲长：截断到 pathSize-1 并保证 NUL 结尾。
        const std::size_t capacity = static_cast<std::size_t>(pathSize - 1);
        const std::size_t length = (savedPath.size() < capacity) ? savedPath.size() : capacity;
        if (length > 0) {
            std::memcpy(job->path, savedPath.data(), length);
        }
        job->path[length] = '\0';
        truncated = length < savedPath.size();
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        job->processors = processed;
        job->code = code;
        job->done = true;
    }
    m_doneCv.notify_all();

    // 调用方可能已经醒来并返回（栈上的 SyncJob 随之失效）：此后只使用局部变量。
    try {
        const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now() - startedAt)
                                   .count();
        if (code == kFinalizeUnavailable) {
            log.warn("[capture.pipeline] image_pipeline worker: 完成 #" +
                     std::to_string(sequence) + "：流水线不可用（未执行，返回 2）");
        } else {
            log.info("[capture.pipeline] image_pipeline worker: 完成 #" +
                     std::to_string(sequence) + "：" +
                     (code == kFinalizeOk ? "成功" : "保存失败") + "，用时 " +
                     std::to_string(elapsedMs) + " ms");
        }
        if (truncated) {
            log.warn("[capture.pipeline] 最终路径超过调用方缓冲（" + std::to_string(pathSize) +
                     " 字节），已截断");
        }
    } catch (...) {
        // 任务已完成且调用方已唤醒；日志失败不影响结果。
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
