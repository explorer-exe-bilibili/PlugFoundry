#pragma once

// ============================================================================
//  include/notify_config.h —— 通知插件的配置存储（shot.configurable）
//
//  配置面分三层（config_list 投影见 document/LISTS.md §5.1）：
//    · 全局静态项 4 个：
//        enabled               BOOL   默认 1（每条通知的总开关）
//        sound                 BOOL   默认 1（提示音）
//        capture_title         STRING 默认空（截屏内建通知的标题模板）
//        capture_click_action  ENUM   默认 click.open_image（点击成功的截屏通知时做什么）
//    · 内建截屏开关 2 个（动态开关，config id = capture.success / capture.failed）：
//        分别控制 capture.done / capture.failed 的内建通知是否显示，默认 1；
//        label/tooltip 是本插件自己的 i18n key。
//    · 外部插件注册的通知类型（notify_type_list，解析见 notify_types.h）：
//        每个类型一个 BOOL 开关，config id = <owner>/<id>，默认取注册项的
//        default_enabled；label/tooltip 原样使用注册项里的字符串，由设置页按
//        display("notify.main", ...) 解析（所以注册方要 i18n 就必须 target 到
//        notify.main，见 README §3.2）。
//
//  为什么动态：宿主可能先调 get_config_count/get_config_desc 再逐项 get_config，
//  而 notify_type_list 的贡献者可能在 notify 之后才加载/卸载。
//
//  线程模型：宿主 init 的 apply_stored、设置页的 lists.update 可能在任意线程调
//  set_config，Windows 通知线程显示前也会读开关。静态开关/枚举用 std::atomic，
//  capture_title 用互斥量保护；动态开关用"不可变描述符快照 + shared_ptr<
//  std::atomic<bool>> 状态"：
//    · 描述符字符串（key/label/default_value/tooltip）放在 Snapshot 里；新快照
//      替换旧快照时旧快照放进 m_retired 永不释放，get_config_desc 返回的指针在
//      本对象存活期间一直有效（宿主只读，不需要它先拷贝）；
//    · 开关当前值是与描述符分离的 shared_ptr<std::atomic<bool>>：同一类型跨两次
//      重建复用同一个状态对象，通知线程读、设置页线程写都没有数据竞争。
//
//  持久化边界：set_config 只改内存——宿主处理 lists.update 成功后会写
//  core::Config 的 `notify.main/<config id>`，lists.commit 再落盘（LISTS.md §3.3）。
//  但动态项出现在 notify_type_list 的时机可能在宿主 apply_stored 之后；因此外部
//  类型首次注册时由 replaceExternalTypes 自己用 shot::Config 读已有存盘值作为初值，
//  没有才用 default_enabled（内建开关始终在描述符里，由宿主 apply_stored 回灌）。
// ============================================================================

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "plugin_api.h"

namespace notify {

/** @brief 内建截屏成功通知的动态开关 config id（存盘 notify.main/capture.success）。 */
inline constexpr char kTypeCaptureSuccess[] = "capture.success";
/** @brief 内建截屏失败通知的动态开关 config id（存盘 notify.main/capture.failed）。 */
inline constexpr char kTypeCaptureFailed[] = "capture.failed";

/**
 * @brief 点击成功通知时的行为（配置项 `capture_click_action` 的取值）。
 *
 * 内部用枚举而不是字符串：通知后端在点击回调里要做一个二选一分支，比较字符串
 * 既慢又容易拼错。跨边界（配置值、config_list）仍然是字符串键（带命名空间，
 * 同时是 i18n key），见 clickActionKey()。
 */
enum class ClickAction : std::uint8_t {
    OpenImage = 0,   /**< 用系统默认程序打开图片（默认值）。 */
    OpenFolder = 1,  /**< 在文件管理器里定位图片（Windows 资源管理器 /select）。 */
};

/**
 * @brief notify_type_list 里一条通过校验的外部通知类型（notify_types.cpp 解析）。
 */
struct NotifyType {
    std::string owner;           /**< 注册方插件 id；非空，且不能是 core / notify.main。 */
    std::string id;              /**< 类型 id；非空，仅 [A-Za-z0-9_.-]，长度 <= 128。 */
    std::string label;           /**< 设置页显示名：字面量或文本 key；由设置页按 notify.main 解析。 */
    std::string tooltip;         /**< 悬停提示：字面量或文本 key；可为空串。 */
    bool defaultEnabled = true;  /**< 没存过开关值时的默认状态（注册项缺省 true）。 */
};

/**
 * @brief 通知插件的配置存储：4 个静态项 + 2 个内建开关 + 外部注册类型的动态开关。
 *
 * 为什么单独成一个类：配置声明、字符串值解析、动态开关状态表是一件独立职责，
 * 和窗口/线程/气泡（NotifyToast）混在一起会让头文件不再是单一契约
 * （STYLE.md §6.6 / §6.8）。ABI 回调在 plugin_entry.cpp 里只做参数转发。
 *
 * 线程安全：所有 public 函数都可在任意线程调用。
 */
class NotifyConfig {
public:
    /** @brief 构造：全局开关默认开、标题为空、点击打开图片，内建截屏开关各一个（默认开）。 */
    NotifyConfig();

    /** @brief 不可拷贝：值是跨线程共享的状态，复制没有意义。 */
    NotifyConfig(const NotifyConfig&) = delete;
    /** @brief 不可赋值。 */
    NotifyConfig& operator=(const NotifyConfig&) = delete;

    /**
     * @brief 配置项个数（供 shot.configurable 的 get_config_count 转发）。
     * @return 4 + 2 + 当前外部注册类型数；外部类型变化后立即反映。
     */
    std::uint32_t configCount() const;

    /**
     * @brief 声明第 index 个配置项。
     * @param[in]  index 从 0 开始：前 4 个是全局静态项，随后是 2 个内建截屏开关，
     *                   最后是当前外部注册类型（顺序 = notify_type_list 快照顺序）。
     * @param[out] out   由调用方提供并填好 struct_size；结构太短返回 2。
     * @return 0 = 已填入；1 = index 越界或 out 为空；2 = out 结构太短。
     * @note 返回的字符串指针指向本对象持有的不可变快照，在本对象销毁前一直有效。
     */
    std::int32_t configDesc(std::uint32_t index, ShotConfigDesc* out) const;

    /**
     * @brief 读一个配置项的当前值（值一律是字符串）。
     * @param[in]  key      配置键：静态 4 项、capture.success / capture.failed，或当前
     *                      外部注册类型的 `<owner>/<id>`。
     * @param[out] buf      接收缓冲区，可为 nullptr（此时只查长度）。
     * @param[in]  buf_size buf 的字节数；大于返回值时才写入（含结尾 NUL）。
     * @return >= 0 = 值的字节数（不含结尾 NUL）；< 0 = key 不认识或参数非法。
     */
    std::int32_t getValue(const char* key, char* buf, std::uint32_t buf_size) const;

    /**
     * @brief 写一个配置项；任意线程可调，只改内存（落盘由宿主 lists.commit 负责）。
     * @param[in] key   配置键；不认识的键返回负值且不改变任何状态。
     * @param[in] value 字符串形式的新值：BOOL 的 "0" / "false" 视为关，其余视为开；
     *                  ENUM 只接受 click.open_image / click.open_folder，其它取值
     *                  返回 -1 并保留原值。
     * @return 0 = 已生效；< 0 = key 不认识、参数非法或取值非法。
     */
    std::int32_t setValue(const char* key, const char* value);

    /** @brief 消息提示总开关（`enabled`）：关掉后任何类型的通知都不显示。 */
    bool enabled() const noexcept;

    /** @brief 通知是否播放系统提示音（`sound`）：false 时 Windows 用 NIIF_NOSOUND 静音。 */
    bool soundEnabled() const noexcept;

    /**
     * @brief 截屏内建通知的标题模板（`capture_title`）。
     * @return 用户配置的标题模板（UTF-8）；空串表示"用默认多语言标题"。
     * @note 返回拷贝：值可能被设置页线程同时改写，不能返回内部引用。
     */
    std::string captureTitle() const;

    /** @brief 点击成功通知时的行为（`capture_click_action`）；默认打开图片。 */
    ClickAction clickAction() const noexcept;

    /**
     * @brief 把点击行为映射成跨边界的配置值（同时是 i18n key）。
     * @param[in] action 点击行为。
     * @return "click.open_image" 或 "click.open_folder"；永远不为 nullptr。
     * @note 通知后端点击回调里要按当前动作二选一，平台代码也会用它取动作文案。
     */
    static const char* clickActionKey(ClickAction action) noexcept;

    /**
     * @brief 一条通知是否允许显示：总开关开且指定类型开关开。
     *
     * capture.done / capture.failed 与 notify.request 共用这一道检查，避免两条
     * 路径对"什么算开启"产生分歧。
     *
     * @param[in] typeConfigId 动态开关 config id（capture.success / capture.failed /
     *                         `<owner>/<id>`）；nullptr 或不存在的 id 视为关闭。
     * @return true = 允许显示。
     */
    bool notificationAllowed(const char* typeConfigId) const;

    /**
     * @brief (owner,id) 是否是当前已注册的外部通知类型（内建 capture.* 不算）。
     * @param[in] owner 注册方插件 id。
     * @param[in] id    类型 id。
     * @return true = 已注册；notify.request 据此区分"未注册 WARN"与"开关关闭 debug"。
     */
    bool isExternalTypeRegistered(const std::string& owner, const std::string& id) const;

    /**
     * @brief 用最新校验过的外部类型集合重建动态开关描述符与状态。
     *
     * 描述符集合（含顺序、label/tooltip/default_enabled）与上一次完全一致时直接
     * 返回 false，不重建、不读宿主配置。发生变化时：
     *   · 仍然存在的 config id 复用原状态对象（用户刚改的开关值不会丢）；
     *   · 新出现的 config id 新建状态：先读 shot::Config(host) 的
     *     `notify.main/<config id>`（上次运行存过就用它），读不到才用 default_enabled；
     *   · 消失的类型从新快照移除（旧快照留在 m_retired 里保活字符串）。
     *
     * @param[in] types 已校验的外部类型，顺序即 notify_type_list 快照顺序。
     * @param[in] host  宿主服务表；可为 nullptr（无配置服务时用 default_enabled）。
     * @return true = 描述符集合变了（调用方需要请求宿主重建 config_list）。
     */
    bool replaceExternalTypes(const std::vector<NotifyType>& types, const ShotHostServices* host);

private:
    /** @brief 一个动态开关的当前值；描述符重建时在同一 config id 上复用。 */
    struct SwitchState {
        std::atomic<bool> enabled{true};  /**< 当前开关值（任意线程读写）。 */
    };

    /** @brief 一个动态开关的不可变描述符（字符串由 Snapshot 持有）。 */
    struct SwitchEntry {
        std::string configId;     /**< 对外 key：capture.success / capture.failed / <owner>/<id>。 */
        std::string label;        /**< 显示名：i18n key 或字面量。 */
        std::string tooltip;      /**< 悬停提示：i18n key 或字面量；可为空串。 */
        std::string defaultText;  /**< 默认值字符串："1" / "0"。 */
        bool builtin = false;     /**< true = 内建截屏开关（不允许被 notify.request 当外部类型用）。 */
        std::shared_ptr<SwitchState> state;  /**< 当前值；生命周期跨描述符重建。 */
    };

    /** @brief 某一代动态开关的只读视图；被替换后仍由 m_retired 持有以保活字符串。 */
    struct Snapshot {
        std::vector<SwitchEntry> switches;  /**< 内建两项在前，外部项按列表顺序。 */
        std::map<std::string, std::shared_ptr<SwitchState>> statesById;  /**< config id -> 状态。 */
    };

    /**
     * @brief 按契约把字符串值写进宿主缓冲区并报告值的长度。
     * @param[in]  value   要返回的字符串；不能为 nullptr。
     * @param[out] buf     宿主缓冲区，可为 nullptr（只查询长度）。
     * @param[in]  buf_size buf 的字节数。
     * @return >= 0 = 值的字节数（不含结尾 NUL）。
     */
    static std::int32_t copyValue(const char* value, char* buf, std::uint32_t buf_size);

    std::atomic<bool> m_enabled{true};        /**< enabled：消息提示总开关。 */
    std::atomic<bool> m_sound{true};          /**< sound：是否播放提示音。 */

    // 点击行为用 int 存（std::atomic<enum> 合法但没优势）：读侧只做一次 load。
    std::atomic<int> m_clickAction{static_cast<int>(ClickAction::OpenImage)};

    mutable std::mutex m_titleMutex; /**< 保护 m_captureTitle（读侧拿拷贝，写侧来自任意线程）。 */
    std::string m_captureTitle;      /**< capture_title：标题模板；空串 = 默认标题。 */

    std::shared_ptr<SwitchState> m_captureSuccessState; /**< 内建 capture.success 的状态。 */
    std::shared_ptr<SwitchState> m_captureFailedState;  /**< 内建 capture.failed 的状态。 */

    mutable std::mutex m_mutex;       /**< 保护 m_snapshot / m_retired / m_externalTypes。 */
    std::shared_ptr<const Snapshot> m_snapshot;  /**< 当前动态开关快照；构造后永不为空。 */
    std::vector<std::shared_ptr<const Snapshot>> m_retired; /**< 旧快照永不释放：保活描述符字符串。 */
    std::vector<NotifyType> m_externalTypes; /**< 上一次的外部类型（比较是否真的变了）。 */
};

}  // namespace notify
