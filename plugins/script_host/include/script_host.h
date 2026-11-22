// ============================================================================
//  script_host/include/script_host.h —— 脚本插件管理器（script.host 的核心）
//
//  职责：
//    · 扫描脚本目录、解析 metadata、按状态机加载/启停/热重载 Lua 脚本；
//    · 把脚本集合投影成宿主数据：plugin_children_list（子项列表）、动态 config_list
//      （每脚本 enabled + metadata.config）、i18n_source_list（脚本语言表）；
//    · 订阅宿主事件总线（"*"），把事件/timer 交给脚本线程串行执行；
//    · 出错隔离：单个脚本的语法/运行期错误只 WARN + 标记 failed，不拖崩宿主；
//    · 对外只走 ABI：本类通过 plugin_entry 暴露 shot.image_processor（转发给
//      ScriptProcessor）与 shot.configurable（本类实现）。
//
//  线程模型（v1，刻意简单）：
//    · 一把递归互斥量保护脚本表与全部 Lua 执行：事件分发、timer、process(img)
//      共用同一把锁 → Lua 调用天然串行化（Lua 不是线程安全的）；
//    · 事件总线回调在宿主 main 线程只做"入队 + notify"，不碰脚本表/Lua；
//    · 一个脚本线程（worker）消费事件队列、跑 timer；
//    · process(img) 由流水线 worker 线程直接调用，内部同样拿这把锁；
//    · 启停/重载可能发生在 main 线程（plugin_children.set_enabled）或脚本线程
//      （script_host.reload 事件），两处都在锁内完成。
// ============================================================================

#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "plugin_api.h"
#include "script_io.h"
#include "script_metadata.h"
#include "script_processor.h"
#include "shot_plugin_helpers.h"

namespace script_host {

class LuaRuntime;
struct LuaRuntimeServices;

/**
 * @brief 脚本插件管理器：扫描/加载/启停/重载 + 列表与配置投影。
 *
 * 生命周期：plugin_entry 的 Instance 里持有一个；create 时构造并 start()，
 * destroy 时析构（析构里 stop()：退订 → 停脚本线程 → 卸载全部脚本 → 清处理器）。
 *
 * @note 进程内只有一个实例（宿主一个 DLL 只创建一个 script.host 实例）；
 *       configurable 的静态回调通过进程内活动实例指针找到自己。
 */
class ScriptHost {
public:
    /**
     * @brief 构造管理器（不扫描脚本；start 才做）。
     * @param[in] host      宿主服务表；不能为空（为空时全部功能降级为 no-op）。
     * @param[in] processor 脚本处理器门面（S3 实现）；由 plugin_entry 持有，必须
     *                      比本对象活得久。
     */
    ScriptHost(const ShotHostServices* host, ScriptProcessor* processor);
    /** @brief 析构：等价于 stop()，并保证异常不外泄。 */
    ~ScriptHost();

    ScriptHost(const ScriptHost&) = delete;
    ScriptHost& operator=(const ScriptHost&) = delete;

    /**
     * @brief 初始化：解析目录、扫描/加载脚本、发布列表、订阅事件、启动脚本线程。
     *
     * 重复调用是空操作。脚本目录不存在只记 INFO（用户可能还没放脚本），不算失败。
     */
    void start();

    /**
     * @brief 停止：退订事件、停脚本线程、卸载全部脚本、撤列表贡献、清处理器。
     * 重复调用是空操作。
     */
    void stop();

    /**
     * @brief query_interface 转发：本类只提供 shot.configurable。
     * @param[in] ifaceId    能力 id。
     * @param[in] minVersion 宿主认识的版本；本类只支持 1。
     * @return 能力函数表；其它接口返回 nullptr。
     */
    void* queryInterface(const char* ifaceId, std::uint32_t minVersion);

    /**
     * @brief 手动重载全部脚本（重新读 metadata、重新加载 Lua、重建列表/配置）。
     *
     * 与事件 `script_host.reload`（payload 空或 {"id":...}）等价，供调试/测试使用；
     * 文件监听是 v1 之后的 TODO。
     */
    void reloadAllScripts();

    /**
     * @brief 手动重载一个脚本。
     * @param[in] id 脚本 id。
     * @return true = 找到该脚本（重载本身失败只会把该脚本标 failed，不返回 false）。
     */
    bool reloadScript(const std::string& id);

    /** @brief 当前扫描到的脚本个数（含 disabled/failed）。 */
    std::size_t scriptCount() const;

private:
    /** @brief 脚本状态：与 plugin_children_list 的 state 字符串一一对应。 */
    enum class ScriptState {
        Loading, /**< 正在加载（同步过程，对外几乎看不到） */
        Enabled, /**< 已加载，事件/timer/process 可用 */
        Disabled,/**< 用户禁用：不加载 Lua，不响应事件，不进处理器链 */
        Failed,  /**< 加载失败或运行期错误：reason 里是原因 */
    };

    /** @brief 一个脚本的运行时状态（metadata + Lua 运行时 + 配置/列表记账）。 */
    struct Script {
        ScriptMetadata metadata;              /**< metadata.json 解析结果 */
        bool metadataValid = false;           /**< metadata 是否解析成功（失败时只有 id/版本兜底） */
        ScriptState state = ScriptState::Loading; /**< 当前状态 */
        std::string reason;                   /**< Failed 时的原因（其它状态为空） */
        bool desiredEnabled = true;           /**< 用户期望的启用状态（重启后保持） */
        std::shared_ptr<LuaRuntime> runtime;  /**< Enabled 时的 Lua 运行时；否则为空 */
        std::map<std::string, std::string> configValues; /**< 非 enabled 配置项的当前值 */
        /** list id -> 本脚本贡献的条目 id（已加 `<脚本 id>.` 前缀），停用时整批撤回 */
        std::map<std::string, std::set<std::string>> contributions;
    };

    /** @brief config_list 投影用的一条配置项（字符串常驻，保证 desc 指针生命周期）。 */
    struct ConfigEntry {
        std::string scriptId;     /**< 所属脚本 id */
        std::string configKey;    /**< 脚本内配置键（get_config/set_config 用） */
        std::string key;          /**< 对外配置键：`<脚本 id>/<配置键>` */
        std::string label;        /**< 显示名（已按当前语言解析） */
        std::string defaultValue; /**< 默认值（字符串表达） */
        std::string options;      /**< ENUM/PATH 的 options 串 */
        std::string tooltip;      /**< 悬停提示 */
        std::uint32_t kind = SHOT_CONFIG_KIND_STRING; /**< SHOT_CONFIG_KIND_* */
        double min = 0.0;         /**< INT/FLOAT 下界 */
        double max = 0.0;         /**< INT/FLOAT 上界 */
        double step = 0.0;        /**< INT/FLOAT 步长 */
    };

    /** @brief 事件队列里的一环（宿主 main 线程写入、脚本线程消费）。 */
    struct QueuedEvent {
        std::string topic;   /**< 主题 */
        std::string payload; /**< 负载字节（可为空） */
    };

    // ---- shot.configurable 的静态回调（self = 插件实例指针，进程内唯一实例） ----
    /** @brief get_config_count 回调。 */
    static std::uint32_t configCountCallback(void* self);
    /** @brief get_config_desc 回调。 */
    static std::int32_t configDescCallback(void* self, std::uint32_t index, ShotConfigDesc* out);
    /** @brief get_config 回调。 */
    static std::int32_t configGetCallback(void* self, const char* key, char* buf,
                                          std::uint32_t bufSize);
    /** @brief set_config 回调。 */
    static std::int32_t configSetCallback(void* self, const char* key, const char* value);

    /** @brief get_config_count 实现（内部加锁）。 */
    std::uint32_t configCount();
    /** @brief get_config_desc 实现（内部加锁；out 必须由调用方填好 struct_size）。 */
    std::int32_t configDesc(std::uint32_t index, ShotConfigDesc* out);
    /** @brief get_config 实现（两段式读取）。 */
    std::int32_t configGet(const char* key, char* buf, std::uint32_t bufSize);
    /** @brief set_config 实现（未知 key 返回负数）。 */
    std::int32_t configSet(const char* key, const char* value);

    // ---- 扫描与脚本生命周期（函数名带 Locked 表示调用方必须已持有 m_mutex） ----
    /** @brief 扫描脚本目录并按 metadata 默认状态加载（start/reload 共用）。 */
    void scanAndLoadLocked();
    /** @brief 重新扫描：新增目录加入、消失目录移除、已有脚本按需重载。 */
    void reloadAllLocked();
    /** @brief 重新扫描的实现。@param[in] onlyId 非空 = 只重载这个脚本。 */
    void rescanLocked(const std::string& onlyId);
    /** @brief 从宿主配置读回脚本的已存配置值（含 enabled），缺失时用 metadata 默认值。 */
    void applyPersistedConfigLocked(Script& script);
    /** @brief 读取目录名列表（排序，跳过隐藏目录/非目录）。 */
    std::vector<std::string> listScriptFoldersLocked() const;
    /** @brief 打开 Lua、加载 main.lua、按 metadata 初始化配置值；失败置 Failed。 */
    bool loadScriptLocked(Script& script);
    /** @brief 停止脚本运行时（撤列表贡献、取消 timer、调 on_unload、关 state）。 */
    void stopRuntimeLocked(Script& script);
    /** @brief 把脚本置为 Failed + reason，并停掉运行时。 */
    void failScriptLocked(Script& script, const std::string& reason);
    /**
     * @brief 切换 enabled/disabled（含持久化 enabled 配置项）。
     * @param[in] requestConfigRebuild 是否需要主动请宿主重建 config_list；
     *            由宿主的 set_config 调用时传 false（宿主随后自己会重建，避免重复）。
     */
    void setScriptEnabledLocked(Script& script, bool enabled, bool requestConfigRebuild = true);
    /** @brief 撤回脚本在全部列表里的贡献（lists.remove）。 */
    void retractContributionsLocked(Script& script);
    /** @brief 重建 config_list 的投影条目（脚本集合变化时调用）。 */
    void rebuildConfigDescriptorsLocked();
    /** @brief 发布时间列表更新（plugin_children_list 全量 upsert + 删除消失项）。 */
    void publishChildrenListLocked();
    /** @brief 重建全部脚本的 i18n 语言表并重新发布 i18n_source_list。 */
    void rebuildI18nTablesLocked();
    /** @brief 请宿主重建 config_list（脚本集合/状态变化后）。 */
    void requestConfigListRebuildLocked();
    /** @brief 按当前语言解析一个脚本 i18n key（查不到返回 fallback）。 */
    std::string resolveScriptTextLocked(const std::string& key, const std::string& fallback);
    /** @brief 判断 metadata 是否声明提供某个能力。 */
    static bool providesImageProcessor(const ScriptMetadata& metadata);

    // ---- 脚本 API 回调（LuaRuntimeServices 的实现；全部在 m_mutex 内被调用） ----
    /** @brief 为指定脚本构造 host.* 回调集合（捕获脚本 id）。 */
    LuaRuntimeServices makeRuntimeServicesLocked(const std::string& scriptId);
    /** @brief host.settings.get 实现。 */
    std::string settingsGetValue(const std::string& scriptId, const std::string& key,
                                 bool& found, int& kind);
    /** @brief host.settings.set 实现。 */
    bool settingsSetValue(const std::string& scriptId, const std::string& key,
                          const std::string& value, std::string& error);
    /** @brief host.lists.add 实现：加前缀、校验条目、发布 lists.add。 */
    bool listsAddValue(const std::string& scriptId, const std::string& listId,
                       const std::string& itemsJson, std::string& error);
    /** @brief host.lists.remove 实现：加前缀、发布 lists.remove。 */
    bool listsRemoveValue(const std::string& scriptId, const std::string& listId,
                          const std::string& idsJson, std::string& error);

    // ---- 处理器投影（ScriptProcessor 门面） ----
    /** @brief 标记处理器快照需要重建（不立即重建，避免在持锁时调用 S3 门面）。 */
    void markProcessorDirtyLocked();
    /** @brief 若处理器快照脏，重建并推给 ScriptProcessor（调用时不得持有 m_mutex）。 */
    void flushProcessorIfDirty();
    /** @brief 构造当前启用脚本的处理器快照（调用方持 m_mutex）。 */
    std::vector<ScriptProcessorEntry> buildProcessorSnapshotLocked();

    // ---- 脚本线程 ----
    /** @brief 脚本线程主循环：事件队列 + timer。 */
    void workerLoop();
    /** @brief 事件总线回调（宿主 main 线程）：只入队 + notify。 */
    static void onBusEvent(void* user, const char* topic, const void* data, std::uint32_t len);
    /** @brief 入队一条事件（任意线程；队列满时丢弃并 WARN 一次）。 */
    void enqueueEvent(const char* topic, const void* data, std::uint32_t len);
    /** @brief 消费一批事件（内部加锁）：内部主题优先，然后分发给脚本。 */
    void processQueuedEvents();
    /** @brief 在锁内分发一批事件；处理 plugin_children.set_enabled / script_host.reload。 */
    void dispatchEventsLocked(std::vector<QueuedEvent>& events);
    /** @brief 处理 plugin_children.set_enabled 负载。 */
    void handleSetEnabledLocked(const std::string& payload);
    /** @brief 处理 script_host.reload 负载（空 = 全部）。 */
    void handleReloadLocked(const std::string& payload);
    /** @brief 跑所有到期 timer；运行期错误按"禁用该脚本"处理。 */
    void runTimers();
    /** @brief 最近一个 timer 的到期毫秒（无 timer 返回 -1；调用方持 m_mutex）。 */
    std::int64_t nextTimerDueLocked() const;

    // ---- 小工具 ----
    /** @brief 状态转 plugin_children_list 的 state 字符串。 */
    static const char* stateName(ScriptState state);
    /** @brief 单调时钟毫秒。 */
    static std::int64_t nowMs();
    /** @brief 把 Lua 错误文本整理成单行（去掉末尾换行、限制长度）。 */
    static std::string compactError(const std::string& text);
    /** @brief 解析 `<脚本 id>/<配置键>`，失败返回 false。 */
    static bool parseConfigKey(const std::string& key, std::string& scriptId,
                               std::string& configKey);
    /** @brief 按 metadata 找到配置项（不含 enabled）。 */
    static const ScriptConfigItem* findConfigItem(const Script& script,
                                                  const std::string& configKey);
    /** @brief 校验字符串值是否符合配置项种类；不合法写 error。 */
    static bool validateConfigValue(const ScriptConfigItem& item, const std::string& value,
                                    std::string& error);
    /** @brief 解析布尔配置值（"1"/"0"/"true"/"false"/"on"/"off"）；失败返回 false。 */
    static bool parseBoolText(const std::string& text, bool& value);
    /** @brief 把 enabled 开关持久化到宿主配置（script.host/<id>/enabled）。 */
    void persistEnabledLocked(const Script& script, bool enabled);

    // ---- 成员 ----
    const ShotHostServices* m_host = nullptr; /**< 宿主服务表；可为空（全功能降级） */
    ScriptProcessor* m_processor = nullptr;   /**< 处理器门面；由 plugin_entry 持有 */
    shot::Logger m_log;                       /**< 宿主日志（带判空降级） */
    shot::Config m_config;                    /**< 宿主普通配置（持久化脚本开关） */
    shot::EventBus m_bus;                     /**< 事件总线封装 */
    std::unique_ptr<shot::I18n> m_i18n;       /**< 脚本语言表发布/查询 */
    std::string m_scriptsDir;                 /**< 脚本根目录（绝对路径） */
    SandboxPaths m_sandbox;                   /**< fs 白名单根目录 */
    mutable std::recursive_mutex m_mutex;     /**< 保护脚本表、Lua 执行与全部投影 */
    std::map<std::string, std::unique_ptr<Script>> m_scripts; /**< 脚本 id -> 状态 */
    std::deque<ConfigEntry> m_configStorage;  /**< 配置项字符串常驻（deque 引用稳定） */
    std::vector<const ConfigEntry*> m_configIndex; /**< 当前 config_list 投影顺序 */
    std::set<std::string> m_publishedChildIds; /**< 已发布的 plugin_children_list 条目 id */
    std::vector<std::string> m_publishedI18nKeys; /**< 已发布的 i18n_source_list key */
    bool m_childrenDirty = false;             /**< 需要重新发布 plugin_children_list */
    std::atomic<bool> m_processorDirty{false};/**< 处理器快照需要重建 */
    std::atomic<bool> m_stopRequested{false}; /**< 脚本线程退出标志 */
    bool m_started = false;                   /**< start 是否已完成 */
    bool m_subscribed = false;                /**< 是否订阅了事件总线 */
    std::thread m_worker;                     /**< 脚本线程 */
    std::mutex m_queueMutex;                  /**< 只保护事件队列（不嵌套脚本锁） */
    std::condition_variable m_queueCv;        /**< 唤醒脚本线程 */
    std::deque<QueuedEvent> m_pendingEvents;  /**< 待分发事件 */
    bool m_droppedEventWarned = false;        /**< 队列满的 WARN 只打一次 */

    /** @brief 事件队列上限：超过后丢弃新事件（脚本是只读消费者，丢事件比无限涨内存好）。 */
    static constexpr std::size_t kMaxQueuedEvents = 2048;
};

}  // namespace script_host
