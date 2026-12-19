#pragma once

// ============================================================================
//  capture_pipeline —— 采集流水线（从宿主 Host::CapturePipeline 移植而来）
//
//  把三件事串起来：屏幕采集插件出像素 → 图像处理插件原地处理 → 保存插件落盘。
//  本插件自己不做任何采集/处理/保存算法，只负责按旧版宿主验证过的顺序调用、
//  分配像素缓冲、把结果变成事件发出去。事件主题与负载见 document/CAPTURE.md。
//
//  为什么要工作线程：4K/多显示器抓屏 + 图像处理 + PNG 编码是"几百毫秒级"的活，
//  以前它跑在事件分发线程（宿主 main 线程）上，抓一张图就把设置页/托盘/插件启停
//  全部卡住。现在有两个入口，共用同一个 worker 与同一段公共末端：
//
//    capture.request（任意线程 publish）
//          │  main 线程分发回调：只拷贝负载 + 入队（非阻塞，队列满则 WARN 丢弃）
//          │
//    shot.image_pipeline::finalize（外部插件 worker 调用，ABI 2.2）
//          │  调用线程先严格解析 options_json 并校验参数，只把 skipProcessors 这个
//          │  bool 存进同步任务挂进同一队列，然后阻塞等完成 / 被取消
//          ▼
//    [同一请求队列] ──► worker 线程（串行）：
//          │            普通请求：capture → crop → 公共末端
//          │            同步任务：已合成图像 → 公共末端（不采集、不裁剪）
//          │            公共末端：全部 image_processor（可按选项跳过）→ 第一个 image_saver
//          │                      → 结果
//          ▼
//    capture.done / capture.failed（worker 发布；总线只入队，订阅回调仍在 main）
//
//  队列规则：普通 capture.request 仍有上限 4（满了 WARN 丢弃，验收要求）；同步任务
//  不占这 4 条、不设上限、绝不因为队列满被丢弃。两者按入队顺序在同一个 worker 上
//  串行执行，所以处理器/保存器的同一实例不会被并发调用。
//
//  与旧宿主实现的差异（只有两处，其余逐行保留）：
//    1. 能力表不再从宿主 PluginManager 取，而是走 shot.host.capabilities（broker）；
//    2. 不再整段持宿主生命周期锁（插件拿不到它）：提供者 DLL 的存活由宿主保证——
//       metadata 的 consumes 会做加载顺序拓扑排序、禁用级联（禁用提供者时本插件先被
//       禁用），卸载时消费者先死。
//
//  死锁边界：worker 永不等待 main 线程（发布事件、宿主日志都是非阻塞的），所以
//  main 线程在 stop/destroy 里 join worker 不会环等。同步 finalize 的调用方只等
//  worker 完成或 stop 取消，不等 main；stop 在 join worker 之后还会等所有 finalize
//  调用离开本对象（m_activeFinalizers 归零）才返回，避免调用方醒来时踩到已释放状态。
// ============================================================================

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "capability_broker.h"
#include "pipeline_region.h"
#include "plugin_api.h"

namespace shot {
class I18n;  // 多语言对象；定义在 shot_plugin_helpers/shot_i18n.h，只在本类 .cpp 里用完整类型
}  // namespace shot

namespace capture_pipeline {

/**
 * @brief 采集流水线：把 capture.request 与同步 finalize 排进同一个队列，由内部工作线程串行执行。
 *
 * 能力来源与顺序（与旧版宿主 CapturePipeline 相同）：
 *  - 屏幕采集：broker 按宿主加载顺序取**第一个** shot.screen_capture 提供者，抓完整虚拟桌面；
 *    （仅 capture.request 路径；同步 finalize 提交的是调用方已合成的整图，不经过采集）
 *  - 区域截图：带合法 region 的请求抓整屏后按行裁剪（契约不变）；
 *    `{"mode":"region"}`（没有 region 对象）是"请开始框选"的占位请求，由
 *    region_selector 插件消费，**流水线直接忽略、不落盘**，否则会多存一张全屏图；
 *  - 图像处理：按加载顺序对**所有** shot.image_processor 提供者逐个 process；
 *    单个处理器失败只记警告，不影响整条流水线（两条入口共用 finalizeImage）；
 *    同步 finalize 的 options_json 含 `{"skip_processors":true}` 时整步跳过：不枚举、
 *    不调用任何处理器，processors 保持 0，仍照常保存并发事件；
 *  - 图像保存：broker 取**第一个** shot.image_saver 提供者，directory/basename 传 NULL。
 *
 * 线程模型：
 *  - start / stop 只允许在宿主 main 线程调用（create / destroy 路径）；
 *  - start 起 worker 线程、加载语言表、订阅 capture.request、贡献托盘/CLI 列表；
 *  - stop 退订、拒绝新提交、取消未执行的排队同步任务（等待者以返回码 2 醒来）、
 *    通知 worker 退出并 join；未执行的普通排队请求直接丢弃；随后等在途 finalize
 *    调用全部离开对象才返回；
 *  - 一次只处理一张图（串行）；普通异步请求队列上限 4，满了 WARN 丢弃；同步 finalize
 *    任务不占上限、不丢弃，由调用线程阻塞等待完成（见 document/ABI_POLICY.md §4.4）。
 */
class CapturePipeline {
public:
    /** @brief 构造：不读宿主配置、不起线程、不订阅；start() 之前什么都不做。 */
    CapturePipeline();

    /** @brief 析构：兜底调用 stop()，保证线程与订阅先于插件状态释放。 */
    ~CapturePipeline();

    /** @brief 禁止拷贝：订阅句柄（this）与 worker 线程必须唯一。 */
    CapturePipeline(const CapturePipeline&) = delete;
    /** @brief 禁止赋值：订阅句柄（this）与 worker 线程必须唯一。 */
    CapturePipeline& operator=(const CapturePipeline&) = delete;

    /**
     * @brief 挂上宿主服务：启动 worker、订阅 capture.request、贡献托盘与 CLI 列表。
     *
     * 本插件没有 ui_provider 的 init/deinit，create(index, host) 是唯一能拿到宿主
     * 服务表的时机，所以由 plugin_entry.cpp 在状态建好后调用一次。
     *
     * @param[in] host 宿主服务表；老宿主可能为 nullptr（此时只剩"列在插件页"这一件事，
     *                 订阅/能力代理都安静降级，日志里各留一条 WARN）。
     * @return true = 已就绪；false = worker 线程创建失败（实例仍可当空插件用，截图不可用）。
     */
    bool start(const ShotHostServices* host);

    /** @brief 退订、取消未执行的同步任务、join worker 并等在途 finalize 调用退出；可重复调用。 */
    void stop();

    /**
     * @brief 同步入口（shot.image_pipeline::finalize 的实现）：提交已合成图像并等它完成。
     *
     * 由 ABI 胶水层（plugin_entry.cpp）在外部插件线程上调用。参数校验失败直接返回 1
     * （不入队、不发事件）；worker 未运行/正在停止/排队被取消返回 2；执行到保存阶段
     * 失败返回 3（worker 已发布 capture.failed）；成功返回 0（worker 已发布 capture.done）。
     * 返回前不访问任何外部指针；调用方保证 image/path 在本函数返回前有效。
     *
     * optionsJson 在这里（调用方线程、入队前）完成严格解析与长度校验：NULL、空串、纯
     * ASCII 空白、{}、{"skip_processors":false} 为默认；{"skip_processors":true} 跳过全部
     * 处理器直接保存；未知 key、非 boolean、非法 JSON、非对象、尾随垃圾、超过 4096 字节
     * 返回 1（不入队、不执行、不发 capture.* 事件），并记一条只含原因的简洁 WARN。
     * 入队时只把解析出的 bool 存进 SyncJob；本函数返回后调用方不需要再保留 optionsJson。
     *
     * @param[in,out] image      已拼好、已就绪的 BGRA8 图像；处理器可原地修改像素。
     * @param[in]     optionsJson 可 NULL 的 UTF-8 JSON 选项字符串（schema 见
     *                           include/plugin_api/image_pipeline.h 与 ABI_POLICY.md §4.4）。
     * @param[out]    path       接收最终路径的缓冲；入口先写 path[0]='\0'。
     * @param[in]     path_size  path 的字节数；必须 > 0。
     * @param[out]    processors 可 NULL；非 NULL 时写入成功处理的处理器个数（失败时也写；
     *                           跳过处理器时为 0）。
     * @return 0 = 成功并已发布 capture.done；1 = 参数非法；2 = 未执行/被取消；
     *         3 = 保存阶段失败并已发布 capture.failed。
     */
    std::int32_t finalize(ShotImage* image, const char* optionsJson, char* path,
                          std::uint32_t path_size, std::uint32_t* processors);

private:
    /** @brief 一次流水线的结果（在 worker 线程上产生）。 */
    struct PipelineResult {
        bool ok = false;             /**< true = 已落盘并应发 capture.done */
        bool skipped = false;        /**< true = 本次请求不是给流水线的（区域占位请求），
                                          不采集、不落盘、也不发 capture.done/failed */
        std::string savedPath;       /**< 最终文件路径；插件没写回时为空串 */
        const char* failStage = nullptr; /**< 失败阶段："capture" / "save" */
        const char* failKey = nullptr;   /**< 失败原因的 i18n key（见 pipeline_i18n.cpp） */
        std::string failArg0;        /**< 失败原因模板的 {0} */
        std::string failArg1;        /**< 失败原因模板的 {1} */
        std::int32_t width = 0;      /**< 最终图像宽（region 裁剪后） */
        std::int32_t height = 0;     /**< 最终图像高（region 裁剪后） */
        std::uint32_t processors = 0;/**< 成功处理过这张图的处理器个数 */
    };

    /** @brief 一次同步 finalize 调用的完成状态；对象在调用方栈上，字段由 m_mutex 保护。 */
    struct SyncJob {
        ShotImage* image = nullptr;   /**< 调用方提交的已合成图像 */
        char* path = nullptr;         /**< 调用方路径缓冲（非空，pathSize > 0） */
        std::uint32_t pathSize = 0;   /**< path 的字节数 */
        bool skipProcessors = false;  /**< 入队前解析好的选项：true = 跳过全部 image_processor */
        std::uint32_t processors = 0; /**< 结果：成功处理的处理器个数（失败时为已成功数） */
        std::int32_t code = 2;        /**< 结果：0 成功 / 2 未执行 / 3 保存阶段失败 */
        bool done = false;            /**< worker 已执行完并写好结果（含发布事件） */
        bool cancelled = false;       /**< stop() 在排队阶段取消：未执行、不发事件 */
    };

    /** @brief 队列项：普通异步 capture.request（sync == nullptr）或同步 finalize 任务。 */
    struct QueuedJob {
        std::uint64_t sequence = 0; /**< 诊断日志用的自增序号 */
        std::string payload;        /**< 异步请求：capture.request 负载 */
        SyncJob* sync = nullptr;    /**< 同步任务：调用方栈上的 SyncJob；空 = 异步请求 */
    };

    /**
     * @brief 事件总线回调：capture.request → 入队（本函数只跑在 main 线程）。
     * @param[in] user this 指针。
     * @param[in] topic 主题（本插件不关心）。
     * @param[in] data 负载字节（可为 nullptr）。
     * @param[in] len  负载字节数。
     */
    static void onCaptureRequest(void* user, const char* topic, const void* data, uint32_t len);

    /**
     * @brief 把一次异步请求放进队列（main 线程调用；队列满/worker 未启动时丢弃并 WARN）。
     * @param[in] payload 负载 JSON 文本。
     * @return true = 已入队。
     */
    bool enqueue(std::string payload);

    /** @brief worker 主循环：取任务（异步请求或同步 finalize）→ 执行 → 发布/唤醒。 */
    void workerLoop();

    /**
     * @brief 执行一次采集流水线（worker 线程调用；内部不持任何锁）。
     *
     * 阶段失败返回 ok=false 的结果（不在这里发事件）；成功时带上最终尺寸与路径；
     * 不是给流水线的请求（见 RegionRequest::Ignore）返回 skipped=true，调用方不得
     * 发任何 capture.* 事件、也不落盘。采集/裁剪之后交给公共末端 finalizeImage。
     * @param[in] payload capture.request 负载（可能为空 = 全屏）。
     */
    PipelineResult runPipeline(const std::string& payload);

    /**
     * @brief 执行一个同步任务（worker 线程调用）：公共末端 → 发布事件 → 唤醒调用方。
     *
     * 没有能力代理（流水线不可用）时不执行、不发事件，结果为返回码 2。其余路径
     * 与普通截图末端共用 finalizeImage / publishResult，事件格式与语义完全一致。
     * @param[in,out] job      调用方栈上的同步任务；完成后置 done 并写回结果与路径。
     * @param[in]     sequence 队列序号，诊断日志用。
     */
    void runSyncJob(SyncJob* job, std::uint64_t sequence);

    /**
     * @brief 公共末端：全部 image_processor → 第一个 image_saver → 生成结果（worker 线程调用）。
     *
     * 普通 capture.request（采集 + 裁剪之后）与同步 finalize（调用方提交已合成图像）
     * 都走这里，保证两条入口的处理器/保存器调用顺序、失败语义与事件负载只有一份实现。
     * 单个处理器返回非 0 只 WARN 并继续，不算整体失败；没有保存器或 save 返回非 0
     * 属于保存阶段失败，由调用方（worker）通过 publishResult 发布 capture.failed。
     * skipProcessors=true 时完全跳过处理器阶段（不 count/get、不调用任何处理器，也不产生
     * 处理器失败 WARN），processors 保持 0，随后照常取保存器保存并生成结果。
     *
     * @param[in,out] image      待处理图像；处理器可原地修改像素。
     * @param[out]    processors 成功处理的处理器个数；入口先写 0，每成功一个加一，
     *                           失败返回时也保留已成功数。
     * @param[in]     skipProcessors true = 不枚举/不调用任何 shot.image_processor（仅同步入口
     *                               的选项可置 true；普通 capture.request 恒传 false）。
     * @return 结果；ok=true 时带 savedPath/width/height/processors，ok=false 时带
     *         保存阶段失败信息（stage 恒为 "save"）。
     */
    PipelineResult finalizeImage(ShotImage& image, std::uint32_t& processors, bool skipProcessors);

    /**
     * @brief 发布 capture.done / capture.failed（worker 线程调用）。
     * @param[in] result 流水线结果（skipped 的结果不应传进来）。
     */
    void publishResult(const PipelineResult& result);

    /**
     * @brief 贡献 tray_command_list（截屏 / 区域截屏）与 cli_command_list（四条别名）。
     *
     * 数据形状不进 ABI：全部走 lists.add 事件，宿主只读快照、不硬编码任何主题。
     * 事件总线不可用（老宿主）时安静跳过。
     */
    void publishLists();

    /**
     * @brief 给结果填一个失败阶段 + 本地化原因。
     * @param[in,out] result 结果对象。
     * @param[in] stage      失败阶段："capture" / "save"。
     * @param[in] key        失败原因 i18n key。
     * @param[in] arg0       模板 {0} 的文本。
     * @param[in] arg1       模板 {1} 的文本。
     */
    static void setFailure(PipelineResult& result, const char* stage, const char* key,
                           std::string arg0 = {}, std::string arg1 = {});

    const ShotHostServices* m_host = nullptr;      /**< 宿主服务表；只借用，不释放 */
    CapabilityBroker m_broker;                     /**< 能力代理（创建/处理/保存提供者） */
    std::unique_ptr<shot::I18n> m_i18n;            /**< 插件自己的语言表；可能为空（老宿主） */
    std::mutex m_mutex;                            /**< 保护队列、序号、计数、运行标志与 SyncJob 状态 */
    std::condition_variable m_requestCv;           /**< worker 等待新任务（异步请求或同步任务） */
    std::condition_variable m_doneCv;              /**< 同步 finalize 调用者等自己的任务完成/被取消 */
    std::condition_variable m_finalizersCv;        /**< stop() 等 m_activeFinalizers 归零 */
    std::deque<QueuedJob> m_queue;                 /**< 待执行队列：异步请求（上限 4）与同步任务共用 */
    std::thread m_worker;                          /**< 工作线程 */
    std::uint64_t m_nextSequence = 0;              /**< 入队序号，诊断日志用 */
    std::size_t m_asyncQueued = 0;                 /**< 队列里尚未开始的异步请求数（只用于 4 条上限） */
    std::uint32_t m_activeFinalizers = 0;          /**< 已进入对象、尚未返回的 finalize 调用数 */
    bool m_workerRunning = false;                  /**< worker 是否已启动且未停止 */
    bool m_stopping = false;                       /**< stop() 已通知退出；worker 据此收尾 */
    bool m_subscribed = false;                     /**< 是否已订阅 capture.request */
};

}  // namespace capture_pipeline
