#pragma once

#include <stdint.h>
#include "plugin_api/image.h"

// ============================================================================
//  能力：提交已合成图像  "shot.image_pipeline"（ABI 2.2 追加）
//
//  ABI 2.2 尚未随 0.3.0 发布：finalize 的入参在发布前直接修订为带 options_json 的
//  六参数签名（不新增 finalize_ex、不提高 SHOT_ABI_MINOR；接口 id 与表版本仍为 1）。
// ============================================================================

/**
 * @brief 图像流水线能力函数表，对应 SHOT_IFACE_IMAGE_PIPELINE、版本 1。
 *
 * 由 capture.pipeline 插件提供：调用方提交一张**已经拼好、已经就绪**的 BGRA8
 * ShotImage，流水线在自己的 worker 线程上串行执行截图流水线的公共末端：
 *   1. 按 broker 加载顺序调用全部 shot.image_processor（原地改像素；单个失败只 WARN
 *      并继续，不算整体失败）；options_json 要求 skip_processors=true 时整步跳过：
 *      不枚举、不调用任何处理器，也不产生处理器失败 WARN，processors 保持 0；
 *   2. 取第一个 shot.image_saver，以 directory=NULL、basename=NULL 保存（格式、目录、
 *      质量、文件名全部服从保存插件自己的配置）；
 *   3. 成功发布 capture.done {path,width,height,processors}；保存阶段失败发布
 *      capture.failed {stage:"save",reason:<当前界面语言的本地化文案>}。事件格式与语义
 *      与普通 capture.request 的末端完全一致，也共用同一个 worker——所以同一处理器/
 *      保存器实例永远不会被并发调用。跳过处理器时 processors=0（写回与事件都是 0），
 *      仍然照常保存并只发布一条 capture.done 或 capture.failed。
 *
 * 选项 options_json（JSON 选项 v1）：
 *   · 可为 NULL；可为空串或纯 ASCII 空白（空格、制表、换行、回车、垂直制表、换页），
 *     表示默认行为。否则必须是以 NUL 结尾的 UTF-8 JSON **对象**，字节长度（不含结尾
 *     NUL）上限 4096；超过 4096 字节返回 1。
 *   · 仅支持一个 key：skip_processors，且值必须是 JSON boolean（true / false）。
 *     {} 或 {"skip_processors":false} = 默认：运行全部 shot.image_processor；
 *     {"skip_processors":true} = 跳过全部处理器，直接把图像交给第一个 shot.image_saver。
 *   · 严格校验：未知 key、skip_processors 非 boolean、JSON 非法（含以 UTF-8 BOM 开头）、
 *     不是对象、尾随垃圾（JSON 值之后还有非空白内容）、超长，一律按参数非法返回 1；
 *     不会静默忽略未知或错误选项。
 *   · 解析在 finalize 调用线程、入队前完成：流水线只把解析后的 bool 存进同步任务，
 *     不保留 options_json 指针；finalize 返回后调用方不需要再保留该字符串。
 *   · 跳过只省略处理器阶段：仍由同一个 worker 串行执行，仍取第一个 shot.image_saver
 *     以 directory=NULL、basename=NULL 保存（格式、目录、质量、文件名仍服从 image_saver
 *     配置），仍只发布一条 capture.done {path,width,height,processors} 或
 *     capture.failed {stage:"save",reason}；返回码 0/2/3 的语义不变。
 *   · 日志：非法 options 记一条简洁 WARN（只含键名/原因，不输出原始输入）；跳过时记
 *     INFO 注明 skip_processors=true；成功日志的 processors 为 0。
 *
 * 与 capture.request 的区别：本入口不经过 shot.screen_capture，不做任何裁剪，也不
 * 转换像素格式；长截图等已经自己合成好整图的入口用它把整图交给公共末端。
 *
 * 线程与生命周期（调用方必须遵守）：
 *   · finalize 同步阻塞调用方线程，直到该次任务完成（返回 0/3）或排队阶段被取消
 *     （返回 2）。只能在非宿主 main 线程调用（典型是外部插件的 worker 线程）；
 *     不得在流水线自己的 worker、处理器回调或保存器回调中重入调用。
 *   · 允许排队多个调用，但由同一个 worker 串行执行。同步任务不受普通 capture.request
 *     队列上限（4 条）限制，绝不会因为队列满被丢弃。
 *   · image 必须在整个 finalize 调用返回前保持有效；处理器可原地修改像素；流水线
 *     不在返回后保留 image/data 指针，也不负责释放调用方内存。
 *   · 调用方必须提供：struct_size（至少覆盖到 channels 字段）、BGRA8 pixel_format、
 *     4 通道、非 NULL 的 data、width/height > 0；stride 按 ShotImage 契约可为负
 *     （自底向上）或大于 width*4（行尾填充），但绝对值必须至少容纳一行有效像素。
 *   · path 必须非 NULL 且 path_size > 0；入口先写 path[0]='\0'。成功时把保存器写回
 *     的路径拷给调用方：必要时截断并保证 NUL 结尾。保存器返回成功但路径为空时沿用
 *     现有流水线规则：WARN、仍算成功，path 为空串。
 *   · processors 可为 NULL；非 NULL 时写入成功处理的处理器数量（成功 0..N；保存阶段
 *     失败时也写入已成功数；参数非法时为 0）。
 *
 * 返回码：
 *   0 = 成功，且流水线已发布 capture.done；
 *   1 = 参数非法（image/path/格式/尺寸/stride 等，或 options_json 不合规/超长），
 *       不入队、不执行、不发任何 capture.* 事件；
 *   2 = 流水线不可用 / 正在停止 / worker 未运行 / 排队阶段被取消：未入队或未执行，
 *       不发任何 capture.* 事件；
 *   3 = 已执行到保存阶段失败，流水线已发布 capture.failed。处理器失败不算整体失败。
 *
 * 停止与卸载：stop() 会拒绝新提交；尚未执行的排队同步任务被取消并以 2 返回、等待者
 * 被唤醒；正在执行的同步任务走完并唤醒等待者后 worker 才退出并被 join。worker 发布
 * 事件仍是非阻塞入队，永不等待宿主 main，所以 stop() 不会与调用方互相等待。
 */
typedef struct ShotImagePipelineV1 {
    uint32_t struct_size;   /**< = sizeof(ShotImagePipelineV1)；构造方填 */
    uint32_t version;       /**< 函数表版本，当前为 1 */
    /**
     * @brief 提交一张已合成图像，并在返回前完成公共末端（处理 → 保存 → 发事件）。
     *
     * @param[in]  self       能力提供者的不透明实例指针（从宿主 broker / query_interface
     *                        拿到后原样回传；调用方不得解引用或替换，也不能为 NULL）。
     * @param[in,out] image   已拼好、已就绪的 BGRA8 图像；处理器可原地改像素；调用返回前
     *                        必须保持有效；不能为 NULL。
     * @param[in]  options_json 可 NULL 的 UTF-8 JSON 选项（schema 见上）：NULL、空串、纯
     *                        ASCII 空白、{} 或 {"skip_processors":false} 为默认（运行全部
     *                        处理器）；{"skip_processors":true} 跳过全部处理器直接保存。
     *                        必须 NUL 结尾且长度（不含 NUL）不超过 4096 字节；未知 key、
     *                        非 boolean 值、非法 JSON、非对象、尾随垃圾或超长均返回 1。
     *                        只在本次调用期间借用，入队前解析完毕，流水线不保留其指针；
     *                        调用方在 finalize 返回后不需要再保留该字符串。
     * @param[out] path       接收最终文件路径的缓冲；必须非 NULL 且 path_size > 0。
     *                        入口先置空串；成功时写入保存器写回的路径（超长截断并 NUL 结尾）。
     * @param[in]  path_size  path 的字节数。
     * @param[out] processors 可 NULL；非 NULL 时写入成功处理的处理器个数（失败时也写已成功数；
     *                        跳过处理器时为 0；参数非法时也为 0）。
     * @return 0 = 成功并已发布 capture.done；1 = 参数非法（含 options_json 不合规，不入队、
     *         不执行、不发事件）；
     *         2 = 流水线不可用/正在停止/未运行/排队被取消（未执行、不发事件）；
     *         3 = 保存阶段失败（已发布 capture.failed）。
     */
    int32_t (*finalize)(void* self, ShotImage* image, const char* options_json,
                        char* path, uint32_t path_size, uint32_t* processors);
} ShotImagePipelineV1;
