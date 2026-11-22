#pragma once

// ============================================================================
//  include/pipeline_lite.h —— 小型流水线示例的流水线状态
//
//  这个示例演示"一条能跑的流水线插件"（宿主完全不知道它存在）：
//    · metadata 写 role: "pipeline_host" + consumes: ["shot.screen_capture",
//      "shot.image_saver"]，不实现任何具名能力；
//    · 订阅自己的请求事件（默认 "example.pipeline_lite.request"）；
//    · worker 线程里用 shot.host.capabilities（broker）**每次现查**采集/保存能力，
//      依次完成 抓屏 → 落盘；
//    · 发布自己的结果/失败事件（".done" / ".failed"）。
//
//  与 pipeline_host 模板的区别：模板只演示"借一个示例子插件的能力表"，本示例直接
//  借宿主真实存在的 shot.screen_capture / shot.image_saver，装进宿主就能截图。
//
//  线程模型：事件回调跑在宿主 main 线程，只做"解析 + 入队"；请求在 worker 线程上
//  处理（describe/capture/save 都是阻塞系统调用）。destroy 里先退订、再停线程 join。
// ============================================================================

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

#include "plugin_api.h"

namespace pipeline_lite {

/**
 * @brief 小型流水线插件实例：broker 取表 + worker 线程 + 有界队列 + 结果事件。
 */
class PipelineLite {
public:
    PipelineLite() = default;
    ~PipelineLite();

    PipelineLite(const PipelineLite&) = delete;
    PipelineLite& operator=(const PipelineLite&) = delete;

    /**
     * @brief 绑定宿主：取 broker、起 worker、订阅请求事件。
     * @param[in] host 宿主服务表；可为 nullptr（没有宿主服务，插件空转）。
     * @return true = 订阅成功；false = 宿主太老（无事件总线/无能力代理），插件留在
     *         加载态但没有流水线可用（不崩溃、不阻塞）。
     */
    bool start(const ShotHostServices* host);

    /** @brief 退订事件、停 worker、排空队列；可重复调用（析构里也会兜底调一次）。 */
    void stop();

private:
    /** @brief 一条待处理请求：事件负载在回调返回后失效，所以先把字段拷出来。 */
    struct Request {
        std::string requestId; /**< 请求方标识，原样回传。 */
        std::string directory; /**< 可选：覆盖保存目录（空 = 保存插件配置）。 */
        std::string basename;  /**< 可选：覆盖文件名（空 = 保存插件默认命名）。 */
    };

    /**
     * @brief 事件总线回调：跑在宿主分发线程上，只做入队。
     * @param[in] user  this。
     * @param[in] topic 主题（固定为请求主题）。
     * @param[in] data  负载字节；回调返回后失效。
     * @param[in] len   负载字节数。
     */
    static void onRequest(void* user, const char* topic, const void* data, std::uint32_t len);

    /**
     * @brief 解析一条请求事件并入队；队列满时记 WARN 并丢弃（绝不阻塞宿主线程）。
     * @param[in] data 负载字节；可为 nullptr。
     * @param[in] len  负载字节数。
     */
    void handleRequestEvent(const void* data, std::uint32_t len);

    /**
     * @brief 把请求放进有界队列；停止中或队列满时丢弃。
     * @param[in] request 已从事件负载拷好的请求。
     */
    void enqueue(Request request);

    /** @brief worker 线程主循环：等队列、取一条、处理。 */
    void workerLoop();

    /**
     * @brief 处理一条请求：借采集能力抓屏 → 借保存能力落盘 → 发布结果事件。
     * @param[in] request 请求。
     */
    void process(const Request& request);

    /**
     * @brief 发布 "<plugin-id>.done" 事件。
     * @param[in] request   对应请求。
     * @param[in] savedPath 保存插件写回的最终路径。
     * @param[in] width     图像宽。
     * @param[in] height    图像高。
     */
    void publishDone(const Request& request, const std::string& savedPath, std::int32_t width,
                     std::int32_t height);

    /**
     * @brief 发布 "<plugin-id>.failed" 事件。
     * @param[in] request 对应请求。
     * @param[in] stage   失败阶段（"broker" / "capture" / "save"）。
     * @param[in] reason  失败原因（英文短语，便于脚本匹配）。
     */
    void publishFailed(const Request& request, const char* stage, const char* reason);

    const ShotHostServices* m_host = nullptr;       /**< 宿主服务表，生命周期覆盖本实例。 */
    const ShotHostCapabilitiesV1* m_caps = nullptr; /**< shot.host.capabilities，可为空。 */
    bool m_subscribed = false;                      /**< 是否已订阅请求事件。 */

    std::mutex m_mutex;               /**< 保护下面的队列与停止标志。 */
    std::condition_variable m_cv;     /**< worker 等待新请求/停止。 */
    std::deque<Request> m_queue;      /**< 有界队列（上限见 .cpp 的 kQueueCapacity）。 */
    bool m_stopping = false;          /**< true = stop() 已开始，之后的事件一律丢弃。 */
    std::thread m_worker;             /**< 处理线程；joinable 表示已启动。 */
};

}  // namespace pipeline_lite
