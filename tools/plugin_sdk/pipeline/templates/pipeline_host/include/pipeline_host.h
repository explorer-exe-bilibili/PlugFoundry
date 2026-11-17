#pragma once

// ============================================================================
//  include/pipeline_host.h —— pipeline_host 模板的流水线状态
//
//  这个模板演示"流水线插件"的最小闭环（宿主不再内置任何截图/录屏流水线）：
//    · 订阅自己的请求事件（默认 "<plugin-id>.pipeline.request"）；
//    · 用 shot.host.capabilities（broker）的 count/get 借"子插件"的能力表，
//      调用时把 broker 一并交回的 provider 实例指针（self）作为第一个参数；
//    · 事件回调只入队，真正干活在自己的 worker 线程 + 有界队列上；
//    · 处理完成发布结果事件（".pipeline.done" / ".pipeline.failed"）。
//
//  与普通插件模板的区别：流水线插件不实现宿主的具名能力（metadata.interfaces 为空），
//  它用 role: "pipeline_host" + consumes: [...] 告诉宿主"我会代其它插件消费能力"，
//  宿主据此把子插件排在它前面加载，并在运行期通过 broker 把子插件的能力表交给它。
//  宿主完全不知道这条流水线的业务语义 —— 这就是"流水线插件化"的全部要点。
// ============================================================================

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

#include "plugin_api.h"

namespace pipeline_host_template {

// ---------------------------------------------------------------------------
//  你自己的"子插件"接口（不属于宿主契约）
// ---------------------------------------------------------------------------

/**
 * @brief 示例子插件接口 id：子插件在 metadata.interfaces 里声明它，本模板的
 *        metadata.consumes 里写同一个 id。
 *
 * @note 脚手架会把 {{PLUGIN_ID}} 换成实际插件 id，所以默认 id 落在"同作者命名空间"
 *       下。真正做产品时，子插件与本插件是两个 DLL（同一个工程也可以），由作者
 *       自行发布、共享同一个接口头。
 */
inline constexpr char kChildIfaceId[] = "{{PLUGIN_ID}}.worker";

/** @brief 示例子插件接口版本：与子插件能力表的第一个版本一致。 */
inline constexpr std::uint32_t kChildIfaceVersion = 1;

/**
 * @brief 示例子插件能力表（你自己的 ABI，不是宿主契约）。
 *
 * 与宿主所有能力表的约定一致：函数第一个参数是 self（子插件 create() 的实例
 * 指针），由调用方原样传入。宿主 broker 的 get() 会把「能力表」和「实例指针」
 * 配对填进 ShotHostCapabilityV1，所以跨插件调用不需要任何额外约定。
 *
 * @note 消费前必须检查 struct_size / version：旧子插件的表可能比你的头短，
 *       直接按新布局读字段就是越界。
 */
struct ChildWorkerV1 {
    std::uint32_t struct_size;  /**< = sizeof(ChildWorkerV1)，消费方先检查 */
    std::uint32_t version;      /**< 表版本，当前 1 */
    /**
     * @brief 做一件小事（模板里返回 input 的平方）。
     * @param[in] self  子插件实例指针（broker 的 ShotHostCapabilityV1.self）。
     * @param[in] input 输入值。
     * @return 结果；负数表示失败（本模板把负数当失败上报）。
     */
    std::int32_t (*run)(void* self, std::int32_t input);
};

// ---------------------------------------------------------------------------
//  流水线状态
// ---------------------------------------------------------------------------

/**
 * @brief 模板插件实例：broker 取表 + worker 线程 + 有界队列 + 结果事件。
 *
 * 线程模型：事件回调跑在宿主 main 线程上，只做"拷贝 + 入队"；请求在 worker
 * 线程上处理（借子插件能力表、发布结果事件）。这保证宿主的事件分发线程永远不
 * 会因为一条流水线慢操作被拖住。
 */
class PipelineHost {
public:
    PipelineHost() = default;
    ~PipelineHost();

    PipelineHost(const PipelineHost&) = delete;
    PipelineHost& operator=(const PipelineHost&) = delete;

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
        std::string requestId;   /**< 请求方标识，原样回传 */
        std::int32_t value = 0;  /**< 示例输入（模板里做平方） */
    };

    /** @brief 一次请求的处理摘要（worker 线程算完交给发布函数）。 */
    struct WorkSummary {
        std::int32_t result = 0;      /**< 所有子插件返回值之和 */
        std::uint32_t providers = 0;  /**< 本轮枚举到的子插件个数 */
        bool failed = false;          /**< 有子插件返回失败/表不完整 */
        std::string owners;           /**< 子插件 id 列表（逗号分隔），便于排查 */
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
     * @brief 处理一条请求：向全部子插件借表并调用，然后发布结果事件。
     * @param[in] request 请求。
     */
    void process(const Request& request);

    /**
     * @brief 通过 broker 枚举子插件能力表并逐个调用（每次请求都重新枚举：
     *        子插件可能在运行期被宿主热禁用/启用，缓存会拿到失效表）。
     * @param[in] input 示例输入。
     * @return 处理摘要（含返回值之和、提供者个数、失败标记、owner 列表）。
     */
    WorkSummary runChildWorkers(std::int32_t input);

    /**
     * @brief 发布 "<plugin-id>.pipeline.done" 事件。
     * @param[in] request 对应请求。
     * @param[in] summary 处理摘要。
     */
    void publishDone(const Request& request, const WorkSummary& summary);

    /**
     * @brief 发布 "<plugin-id>.pipeline.failed" 事件。
     * @param[in] request 对应请求。
     * @param[in] stage   失败阶段（"broker" / "worker"），便于调用方分类处理。
     * @param[in] reason  失败原因（英文短语；模板不引入语言表，产品里应走 i18n）。
     */
    void publishFailed(const Request& request, const char* stage, const char* reason);

    const ShotHostServices* m_host = nullptr;          /**< 宿主服务表，生命周期覆盖本实例 */
    const ShotHostCapabilitiesV1* m_caps = nullptr;    /**< shot.host.capabilities，可为空 */
    bool m_subscribed = false;                          /**< 是否已订阅请求事件 */

    std::mutex m_mutex;               /**< 保护下面的队列与停止标志 */
    std::condition_variable m_cv;     /**< worker 等待新请求/停止 */
    std::deque<Request> m_queue;      /**< 有界队列（上限见 .cpp 的 kQueueCapacity） */
    bool m_stopping = false;          /**< true = stop() 已开始，之后的事件一律丢弃 */
    std::thread m_worker;             /**< 处理线程；joinable 表示已启动 */
};

}  // namespace pipeline_host_template
