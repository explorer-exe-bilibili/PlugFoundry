// script_host.cpp —— 脚本插件管理器：扫描、状态机、启停/热重载、脚本线程。
//
// TODO: 文件里的「脚本线程（事件队列 + timer）」一段约 200 行可以独立成
//       script_host_worker.cpp（状态都在头文件成员里，拆出去不需要新内部头）；
//       等 v1 联调结束、worker 不再频繁改动时再拆（STYLE §6.8）。
//
// 分工（其余 .cpp 在文件头注释里说明）：
//   · script_host_lists.cpp  —— plugin_children_list / i18n 语言表 / 脚本列表贡献
//   · script_host_config.cpp —— shot.configurable 的四张表 + host.settings 持久化
//   · runtime_lua.cpp        —— 单个脚本的 Lua 运行时
//
// 状态机：loading → enabled（加载成功） / disabled（用户禁用） / failed（加载或运行期
// 出错）。任何脚本错误都在这里被收敛成"WARN + 该脚本 failed"，绝不让异常/Lua 错误
// 穿过 DLL 边界；脚本集合变化后统一重建 config_list 投影与处理器快照。
//
// 线程：见头文件顶部注释。这里只强调两处容易踩的点：
//   · 事件总线回调（宿主 main 线程）只入队，不拿脚本锁、不碰 Lua；
//   · 调 ScriptProcessor::setProcessors 必须在放掉脚本锁之后（S3 门面有自己的锁，
//     在锁内调用会形成 ABBA 死锁），所以用"脏标记 + 锁外 flush"。

#include "script_host.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

#include "lua_runtime.h"
#include "script_paths.h"

namespace script_host {

namespace {

namespace fs = std::filesystem;

/** @brief 进程内活动的 ScriptHost（宿主一个 DLL 只创建一个实例；configurable 回调用）。 */
std::atomic<ScriptHost*> g_activeHost{nullptr};

// ---- 事件主题与列表 id（约定见 document/EVENT_BUS.md / LISTS.md，待补登记） ----
constexpr char kPluginChildrenListId[] = "plugin_children_list"; /**< 脚本子项列表 */
constexpr char kSetEnabledTopic[] = "plugin_children.set_enabled"; /**< 托管子项启停 */
constexpr char kReloadTopic[] = "script_host.reload";              /**< 手动重载脚本 */
constexpr char kListsChangedTopic[] = "lists.changed";             /**< 宿主列表变化通知 */
constexpr char kI18nListId[] = "i18n_list";                        /**< 宿主语言快照列表 */

/** @brief 宿主配置里脚本配置项的键前缀：`script.host/<脚本 id>/`（与 config_list 同源）。 */
constexpr char kScriptConfigPrefix[] = "script.host/";

/** @brief "键不存在"的哨兵值：shot::Config 只能返 fallback，不能区分"空值"与"缺失"。 */
constexpr char kMissingValue[] = "\x1Fscript-host-missing\x1F";

/** @brief 取 JSON 对象里的字符串字段；缺失/类型不对时返回空串。 */
std::string jsonFieldString(const nlohmann::json& object, const char* key) {
    const auto it = object.find(key);
    if (it == object.end() || !it->is_string()) {
        return {};
    }
    return it->get<std::string>();
}

/** @brief 把 JSON 负载解析成对象；坏负载返回空对象（is_null() 为 true 判失败）。 */
nlohmann::json parsePayload(const std::string& payload) {
    if (payload.empty()) {
        return nlohmann::json();
    }
    nlohmann::json data = nlohmann::json::parse(payload, nullptr, false);
    if (data.is_discarded() || !data.is_object()) {
        return nlohmann::json();
    }
    return data;
}

/** @brief 目录名是否是可当脚本 id 兜底的安全字符串（字母/数字/_/./-）。 */
bool isSafeFolderId(const std::string& name) {
    if (name.empty() || name.size() > 64) {
        return false;
    }
    return std::all_of(name.begin(), name.end(), [](char c) {
        const bool alpha = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        const bool digit = c >= '0' && c <= '9';
        return alpha || digit || c == '_' || c == '-' || c == '.';
    });
}

}  // namespace

// ============================================================================
//  构造 / 析构 / 生命周期
// ============================================================================

ScriptHost::ScriptHost(const ShotHostServices* host, ScriptProcessor* processor)
    : m_host(host), m_processor(processor), m_log(host), m_config(host), m_bus(host) {
    if (m_processor != nullptr) {
        // ScriptProcessor 的生命周期比 ScriptHost 长（Instance 里先声明），因此按值
        // 捕获 Logger（只持有宿主服务表），不能捕获 this，否则销毁后回调会悬空。
        shot::Logger logger(host);
        m_processor->setLogSink([logger](const std::string& message) { logger.warn(message); });
    }
    g_activeHost.store(this);
}

ScriptHost::~ScriptHost() {
    stop();
    if (m_processor != nullptr) {
        m_processor->setLogSink({});
    }
    ScriptHost* expected = this;
    g_activeHost.compare_exchange_strong(expected, nullptr);
}

void ScriptHost::start() {
    if (m_started) {
        return;
    }
    // 目录解析：环境变量优先（--test-plugin / 调试用），否则由 DLL 位置推到 exe 目录。
    m_scriptsDir = paths::scriptsDirectory();
    m_sandbox.data = paths::dataDirectory();
    m_sandbox.pictures = paths::picturesDirectory();
    m_sandbox.scripts = m_scriptsDir;
    if (m_scriptsDir.empty()) {
        m_log.warn("[script.host] 无法解析脚本目录（环境变量 PLUGFOUNDRY_SCRIPTS_DIR 未设置，"
                   "且拿不到插件 DLL 路径），本次运行没有脚本");
    } else if (!pathExists(m_scriptsDir)) {
        // 目录不存在属于正常情况（用户没放脚本），所以用 INFO 而不是 WARN。
        m_log.info("[script.host] 脚本目录不存在（没有脚本可加载）: " + m_scriptsDir);
    } else {
        m_log.info("[script.host] 脚本目录: " + m_scriptsDir);
    }

    // i18n 先构造：脚本名/描述/配置 label 要按当前语言解析后写进列表与配置投影。
    m_i18n = std::make_unique<shot::I18n>(m_host, "script.host");

    {
        std::lock_guard<std::recursive_mutex> lock(m_mutex);
        rescanLocked("");
    }
    flushProcessorIfDirty();

    if (m_bus.available()) {
        m_subscribed = m_bus.subscribe("*", &ScriptHost::onBusEvent, this);
        if (!m_subscribed) {
            m_log.warn("[script.host] 订阅事件总线失败，脚本将收不到事件（timer/process 仍可用）");
        }
    } else {
        m_log.warn("[script.host] 宿主没有事件总线（老宿主？），脚本只能使用 timer/process");
    }

    m_stopRequested.store(false);
    m_worker = std::thread(&ScriptHost::workerLoop, this);
    m_started = true;
    m_log.info("[script.host] 已启动，脚本数: " + std::to_string(m_scripts.size()));
}

void ScriptHost::stop() {
    if (!m_started) {
        // 没完整启动过也要把 Lua/贡献清掉（start 中途失败或 create 后立刻 destroy）。
        std::lock_guard<std::recursive_mutex> lock(m_mutex);
        for (auto& [id, script] : m_scripts) {
            (void)id;
            if (script->runtime) {
                script->runtime->unload();
                script->runtime.reset();
            }
        }
        m_scripts.clear();
        m_i18n.reset();
        return;
    }
    m_started = false;
    if (m_subscribed) {
        m_bus.unsubscribe(this);
        m_subscribed = false;
    }
    m_stopRequested.store(true);
    {
        std::lock_guard<std::mutex> lock(m_queueMutex);
        m_pendingEvents.clear();
    }
    m_queueCv.notify_all();
    if (m_worker.joinable()) {
        m_worker.join();
    }
    {
        std::lock_guard<std::recursive_mutex> lock(m_mutex);
        for (auto& [id, script] : m_scripts) {
            (void)id;
            stopRuntimeLocked(*script);
            script->state = ScriptState::Disabled;
        }
        m_scripts.clear();
        m_configIndex.clear();
        m_configStorage.clear();
        m_publishedChildIds.clear();
        m_publishedI18nKeys.clear();
        m_i18n.reset();
    }
    if (m_processor != nullptr) {
        m_processor->setProcessors({});
    }
    m_log.info("[script.host] 已停止");
}

void* ScriptHost::queryInterface(const char* ifaceId, std::uint32_t minVersion) {
    if (ifaceId == nullptr || minVersion > 1 || std::string(ifaceId) != SHOT_IFACE_CONFIGURABLE) {
        return nullptr;
    }
    // 函数表是静态数据；回调是私有静态成员，只能在成员函数内取地址 → 放函数内静态。
    static const ShotConfigurableV1 kOps = SHOT_OPS(
        ShotConfigurableV1, .get_config_count = &ScriptHost::configCountCallback,
        .get_config_desc = &ScriptHost::configDescCallback,
        .get_config = &ScriptHost::configGetCallback,
        .set_config = &ScriptHost::configSetCallback);
    return const_cast<ShotConfigurableV1*>(&kOps);
}

void ScriptHost::reloadAllScripts() {
    if (!m_started) {
        return;
    }
    {
        std::lock_guard<std::recursive_mutex> lock(m_mutex);
        reloadAllLocked();
    }
    flushProcessorIfDirty();
}

bool ScriptHost::reloadScript(const std::string& id) {
    if (!m_started) {
        return false;
    }
    bool found = false;
    {
        std::lock_guard<std::recursive_mutex> lock(m_mutex);
        found = m_scripts.find(id) != m_scripts.end();
        rescanLocked(id);
        found = found || (m_scripts.find(id) != m_scripts.end());
    }
    flushProcessorIfDirty();
    return found;
}

std::size_t ScriptHost::scriptCount() const {
    std::lock_guard<std::recursive_mutex> lock(m_mutex);
    return m_scripts.size();
}

// ============================================================================
//  shot.configurable 静态回调（self 忽略：进程内只有一个 ScriptHost 实例）
// ============================================================================

std::uint32_t ScriptHost::configCountCallback(void* /*self*/) {
    ScriptHost* host = g_activeHost.load();
    return (host != nullptr) ? host->configCount() : 0;
}

std::int32_t ScriptHost::configDescCallback(void* /*self*/, std::uint32_t index,
                                            ShotConfigDesc* out) {
    ScriptHost* host = g_activeHost.load();
    if (host == nullptr) {
        return 1;
    }
    return host->configDesc(index, out);
}

std::int32_t ScriptHost::configGetCallback(void* /*self*/, const char* key, char* buf,
                                           std::uint32_t bufSize) {
    ScriptHost* host = g_activeHost.load();
    if (host == nullptr) {
        return -1;
    }
    return host->configGet(key, buf, bufSize);
}

std::int32_t ScriptHost::configSetCallback(void* /*self*/, const char* key, const char* value) {
    ScriptHost* host = g_activeHost.load();
    if (host == nullptr) {
        return -1;
    }
    return host->configSet(key, value);
}

// ============================================================================
//  扫描 / 加载 / 启停 / 重载
// ============================================================================

std::vector<std::string> ScriptHost::listScriptFoldersLocked() const {
    std::vector<std::string> folders;
    if (m_scriptsDir.empty()) {
        return folders;
    }
    std::error_code ec;
    const fs::path root = paths::toPath(m_scriptsDir);
    if (!fs::is_directory(root, ec) || ec) {
        return folders;
    }
    for (fs::directory_iterator it(root, ec), end; it != end && !ec; it.increment(ec)) {
        std::error_code typeEc;
        if (!it->is_directory(typeEc) || typeEc) {
            continue;
        }
        const std::string name = paths::fromPath(it->path().filename());
        if (name.empty() || name[0] == '.') {
            continue;  // 隐藏目录/编辑器临时目录不算脚本
        }
        folders.push_back(name);
    }
    std::sort(folders.begin(), folders.end());
    return folders;
}

void ScriptHost::scanAndLoadLocked() { rescanLocked(""); }

void ScriptHost::reloadAllLocked() { rescanLocked(""); }

void ScriptHost::applyPersistedConfigLocked(Script& script) {
    const std::string prefix = std::string(kScriptConfigPrefix) + script.metadata.id + "/";
    script.configValues.clear();
    // 没有配置服务（老宿主）时退回 metadata 默认值：脚本仍能跑，只是不持久化。
    if (!m_config.available()) {
        for (const ScriptConfigItem& item : script.metadata.config) {
            script.configValues[item.key] = item.defaultValue;
        }
        script.desiredEnabled = script.metadata.enabledByDefault;
        return;
    }
    const std::string enabledText =
        m_config.getString((prefix + "enabled").c_str(), kMissingValue);
    if (enabledText != kMissingValue) {
        bool enabled = script.metadata.enabledByDefault;
        if (parseBoolText(enabledText, enabled)) {
            script.desiredEnabled = enabled;
        }
    } else {
        script.desiredEnabled = script.metadata.enabledByDefault;
    }
    for (const ScriptConfigItem& item : script.metadata.config) {
        const std::string stored =
            m_config.getString((prefix + item.key).c_str(), kMissingValue);
        script.configValues[item.key] =
            (stored != kMissingValue) ? stored : item.defaultValue;
    }
}

void ScriptHost::rescanLocked(const std::string& onlyId) {
    const std::vector<std::string> folders = listScriptFoldersLocked();
    bool changed = false;
    for (const std::string& folder : folders) {
        const std::string folderPath = paths::absolutePath(folder, m_scriptsDir);
        ScriptMetadata metadata;
        std::string parseError;
        const bool parsed = ScriptMetadata::parseFromFile(folderPath, folder, metadata, parseError);
        if (!parsed && !isSafeFolderId(folder)) {
            m_log.warn("[script.host] 跳过非法脚本目录（目录名不能当 id 兜底）: " + folderPath);
            continue;
        }
        const std::string id = parsed ? metadata.id : folder;
        if (!onlyId.empty() && id != onlyId) {
            continue;  // 只重载指定脚本时，其它脚本原样保留
        }

        const auto existing = m_scripts.find(id);
        if (existing != m_scripts.end()) {
            Script& script = *existing->second;
            stopRuntimeLocked(script);
            script.metadata = parsed ? metadata : ScriptMetadata{};
            script.metadataValid = parsed;
            script.reason.clear();
            if (!parsed) {
                script.metadata.id = id;
                script.metadata.folderPath = folderPath;
                script.metadata.mainLuaPath = paths::absolutePath("main.lua", folderPath);
                script.metadata.name = id;
                script.metadata.version = "0.0.0";
                script.state = ScriptState::Failed;
                script.reason = compactError(parseError);
                script.desiredEnabled = false;
                m_log.warn("[script.host] 脚本 " + id + " 的 metadata 无效: " + script.reason);
                changed = true;
                continue;
            }
            applyPersistedConfigLocked(script);
            script.state = script.desiredEnabled ? ScriptState::Loading : ScriptState::Disabled;
            if (script.desiredEnabled) {
                loadScriptLocked(script);
            }
            m_log.info("[script.host] 脚本已重载: " + script.metadata.name + "（" + id + "）");
            changed = true;
            continue;
        }

        // 新脚本
        auto script = std::make_unique<Script>();
        script->metadata = parsed ? metadata : ScriptMetadata{};
        script->metadataValid = parsed;
        if (!parsed) {
            script->metadata.id = id;
            script->metadata.folderPath = folderPath;
            script->metadata.mainLuaPath = paths::absolutePath("main.lua", folderPath);
            script->metadata.name = id;
            script->metadata.version = "0.0.0";
            script->state = ScriptState::Failed;
            script->reason = compactError(parseError);
            script->desiredEnabled = false;
            m_log.warn("[script.host] 跳过脚本 " + id + "（metadata 无效）: " + script->reason);
            m_scripts[id] = std::move(script);
            changed = true;
            continue;
        }
        applyPersistedConfigLocked(*script);
        script->state = script->desiredEnabled ? ScriptState::Loading : ScriptState::Disabled;
        Script* raw = script.get();
        m_scripts[id] = std::move(script);
        if (raw->desiredEnabled) {
            loadScriptLocked(*raw);
        }
        changed = true;
    }

    // 整目录重扫时清掉目录已经消失的脚本（只重载一个脚本时不动别的）。
    if (onlyId.empty()) {
        for (auto it = m_scripts.begin(); it != m_scripts.end();) {
            if (pathExists(it->second->metadata.folderPath)) {
                ++it;
                continue;
            }
            stopRuntimeLocked(*it->second);
            m_log.info("[script.host] 脚本目录已消失，卸载脚本: " + it->first);
            it = m_scripts.erase(it);
            changed = true;
        }
    }

    if (!changed) {
        return;
    }
    rebuildConfigDescriptorsLocked();
    rebuildI18nTablesLocked();
    m_childrenDirty = true;
    markProcessorDirtyLocked();
    requestConfigListRebuildLocked();
    publishChildrenListLocked();
}

bool ScriptHost::loadScriptLocked(Script& script) {
    script.state = ScriptState::Loading;
    script.reason.clear();
    if (!script.metadataValid) {
        script.state = ScriptState::Failed;
        script.reason = "metadata.json 无效，无法加载";
        return false;
    }
    if (!pathExists(script.metadata.mainLuaPath)) {
        script.state = ScriptState::Failed;
        script.reason = "main.lua 不存在: " + script.metadata.mainLuaPath;
        m_log.warn("[script.host] 脚本 " + script.metadata.id + " 加载失败: " + script.reason);
        return false;
    }
    auto runtime = std::make_shared<LuaRuntime>(script.metadata.id, m_scriptsDir, m_sandbox,
                                                makeRuntimeServicesLocked(script.metadata.id));
    std::string error;
    const bool requireProcess = providesImageProcessor(script.metadata);
    if (!runtime->load(script.metadata, script.metadata.mainLuaPath, requireProcess, error)) {
        script.runtime.reset();
        script.state = ScriptState::Failed;
        script.reason = compactError(error);
        m_log.warn("[script.host] 脚本 " + script.metadata.id + " 加载失败: " + script.reason);
        return false;
    }
    script.runtime = std::move(runtime);
    script.state = ScriptState::Enabled;
    script.reason.clear();
    m_log.info("[script.host] 脚本已启用: " + script.metadata.name + "（" + script.metadata.id +
               " v" + script.metadata.version + "）");
    return true;
}

void ScriptHost::stopRuntimeLocked(Script& script) {
    if (!script.runtime) {
        return;
    }
    retractContributionsLocked(script);
    script.runtime->unload();
    retractContributionsLocked(script);
    script.runtime.reset();
}

void ScriptHost::failScriptLocked(Script& script, const std::string& reason) {
    stopRuntimeLocked(script);
    script.state = ScriptState::Failed;
    script.reason = compactError(reason);
    m_log.warn("[script.host] 脚本 " + script.metadata.id + " 运行期错误，已禁用: " + script.reason);
    m_childrenDirty = true;
    markProcessorDirtyLocked();
    requestConfigListRebuildLocked();
}

void ScriptHost::setScriptEnabledLocked(Script& script, bool enabled, bool requestConfigRebuild) {
    // 同值重复设置直接返回：宿主 applyStored 会给每个配置项回灌默认值，
    // 每次都要重载 Lua/落盘会又慢又刷日志；只有状态真的变了才动。
    if (enabled == script.desiredEnabled) {
        if (enabled && (script.state == ScriptState::Enabled || script.state == ScriptState::Failed)) {
            return;  // failed 的同值重设不重试；reload 事件才重试
        }
        if (!enabled && script.state == ScriptState::Disabled) {
            return;
        }
    }
    script.desiredEnabled = enabled;
    persistEnabledLocked(script, enabled);
    if (enabled) {
        if (script.state != ScriptState::Enabled) {
            if (!script.metadataValid) {
                script.state = ScriptState::Failed;
                script.reason = "metadata.json 无效，无法启用";
            } else {
                loadScriptLocked(script);
            }
        }
    } else {
        stopRuntimeLocked(script);
        script.state = ScriptState::Disabled;
        script.reason.clear();
        m_log.info("[script.host] 脚本已禁用: " + script.metadata.id);
    }
    m_childrenDirty = true;
    markProcessorDirtyLocked();
    if (requestConfigRebuild) {
        requestConfigListRebuildLocked();
    }
}

// ============================================================================
//  处理器投影
// ============================================================================

void ScriptHost::markProcessorDirtyLocked() { m_processorDirty.store(true); }

void ScriptHost::flushProcessorIfDirty() {
    if (!m_processorDirty.exchange(false)) {
        return;
    }
    std::vector<ScriptProcessorEntry> snapshot;
    {
        std::lock_guard<std::recursive_mutex> lock(m_mutex);
        snapshot = buildProcessorSnapshotLocked();
    }
    if (m_processor != nullptr) {
        m_processor->setProcessors(std::move(snapshot));
    }
}

std::vector<ScriptProcessorEntry> ScriptHost::buildProcessorSnapshotLocked() {
    std::vector<ScriptProcessorEntry> entries;
    if (m_processor == nullptr) {
        return entries;
    }
    // 处理器顺序 = metadata.order（小的先跑），order 相同按 id 稳定排序。
    std::vector<Script*> ordered;
    for (auto& [id, script] : m_scripts) {
        (void)id;
        if (script->state == ScriptState::Enabled && script->runtime &&
            script->runtime->hasProcess()) {
            ordered.push_back(script.get());
        }
    }
    std::sort(ordered.begin(), ordered.end(), [](const Script* left, const Script* right) {
        if (left->metadata.order != right->metadata.order) {
            return left->metadata.order < right->metadata.order;
        }
        return left->metadata.id < right->metadata.id;
    });
    for (Script* script : ordered) {
        std::shared_ptr<LuaRuntime> runtime = script->runtime;  // 保活：闭包可能比脚本更新慢一拍
        const std::string id = script->metadata.id;
        ScriptProcessorEntry entry;
        entry.id = id;
        entry.label = script->metadata.name;
        entry.invoke = [this, runtime, id](ScriptImage& image, std::string& error) {
            std::lock_guard<std::recursive_mutex> lock(m_mutex);
            if (!runtime->isActive()) {
                error = "脚本已停止（" + id + "）";
                return false;
            }
            return runtime->process(image, error);
        };
        entries.push_back(std::move(entry));
    }
    return entries;
}

// ============================================================================
//  脚本线程：事件队列 + timer
// ============================================================================

void ScriptHost::onBusEvent(void* user, const char* topic, const void* data, std::uint32_t len) {
    auto* self = static_cast<ScriptHost*>(user);
    if (self == nullptr || topic == nullptr) {
        return;
    }
    self->enqueueEvent(topic, data, len);
}

void ScriptHost::enqueueEvent(const char* topic, const void* data, std::uint32_t len) {
    if (topic == nullptr) {
        return;
    }
    std::lock_guard<std::mutex> lock(m_queueMutex);
    if (m_pendingEvents.size() >= kMaxQueuedEvents) {
        if (!m_droppedEventWarned) {
            m_droppedEventWarned = true;
            m_log.warn("[script.host] 事件队列已满（" + std::to_string(kMaxQueuedEvents) +
                       " 条），后续事件将被丢弃，直到脚本线程追上");
        }
        return;
    }
    QueuedEvent event;
    event.topic = topic;
    if (data != nullptr && len != 0) {
        event.payload.assign(static_cast<const char*>(data), len);
    }
    m_pendingEvents.push_back(std::move(event));
    m_queueCv.notify_one();
}

void ScriptHost::workerLoop() {
    while (!m_stopRequested.load()) {
        processQueuedEvents();
        flushProcessorIfDirty();

        std::int64_t due = -1;
        {
            std::lock_guard<std::recursive_mutex> lock(m_mutex);
            due = nextTimerDueLocked();
        }
        const std::int64_t now = nowMs();
        if (due >= 0 && due <= now) {
            runTimers();
            flushProcessorIfDirty();
            continue;
        }

        std::unique_lock<std::mutex> queueLock(m_queueMutex);
        auto timeout = std::chrono::milliseconds(1000);
        if (due >= 0) {
            const std::int64_t delta = std::max<std::int64_t>(due - nowMs(), 1);
            timeout = std::chrono::milliseconds(std::min<std::int64_t>(delta, 1000));
        }
        m_queueCv.wait_for(queueLock, timeout, [this] {
            return m_stopRequested.load() || !m_pendingEvents.empty();
        });
    }
}

void ScriptHost::processQueuedEvents() {
    std::vector<QueuedEvent> events;
    {
        std::lock_guard<std::mutex> lock(m_queueMutex);
        if (m_pendingEvents.empty()) {
            return;
        }
        events.assign(m_pendingEvents.begin(), m_pendingEvents.end());
        m_pendingEvents.clear();
        // 队列已经追上：下一条丢事件 WARN 重新允许（日志不刷屏，但长跑能反映问题）。
        m_droppedEventWarned = false;
    }
    dispatchEventsLocked(events);
}

void ScriptHost::dispatchEventsLocked(std::vector<QueuedEvent>& events) {
    std::lock_guard<std::recursive_mutex> lock(m_mutex);
    std::vector<std::pair<std::string, std::string>> failures;
    std::set<std::string> failedIds;
    for (QueuedEvent& event : events) {
        if (event.topic == kSetEnabledTopic) {
            handleSetEnabledLocked(event.payload);
            continue;
        }
        if (event.topic == kReloadTopic) {
            handleReloadLocked(event.payload);
            continue;
        }
        if (event.topic == kListsChangedTopic) {
            // 语言切换后脚本名/描述要按新语言重新投影；只置脏，循环结束统一发布。
            const nlohmann::json payload = parsePayload(event.payload);
            if (!payload.is_null() && jsonFieldString(payload, "list") == kI18nListId) {
                m_childrenDirty = true;
            }
        }
        for (auto& [id, script] : m_scripts) {
            if (script->state != ScriptState::Enabled || !script->runtime) {
                continue;
            }
            if (failedIds.count(id) != 0) {
                continue;
            }
            std::string error;
            if (!script->runtime->dispatchEvent(event.topic, event.payload, error)) {
                failures.emplace_back(id, error);
                failedIds.insert(id);
            }
        }
    }
    for (auto& [id, reason] : failures) {
        const auto it = m_scripts.find(id);
        if (it != m_scripts.end()) {
            failScriptLocked(*it->second, reason);
        }
    }
    if (m_childrenDirty) {
        publishChildrenListLocked();
    }
}

void ScriptHost::handleSetEnabledLocked(const std::string& payload) {
    const nlohmann::json data = parsePayload(payload);
    if (data.is_null()) {
        m_log.warn("[script.host] plugin_children.set_enabled 负载不是合法 JSON 对象，已忽略");
        return;
    }
    // 只有 script.host 自己的子项归它管；其它 owner 的条目原样忽略（事件是广播的）。
    if (jsonFieldString(data, "owner") != "script.host") {
        return;
    }
    const std::string id = jsonFieldString(data, "id");
    if (id.empty()) {
        m_log.warn("[script.host] plugin_children.set_enabled 缺少 id，已忽略");
        return;
    }
    const auto scriptIt = m_scripts.find(id);
    if (scriptIt == m_scripts.end()) {
        m_log.warn("[script.host] plugin_children.set_enabled 引用了未知脚本: " + id);
        return;
    }
    bool enabled = true;
    const auto enabledIt = data.find("enabled");
    if (enabledIt != data.end()) {
        if (enabledIt->is_boolean()) {
            enabled = enabledIt->get<bool>();
        } else if (enabledIt->is_number()) {
            enabled = enabledIt->get<double>() != 0.0;
        } else if (enabledIt->is_string() && !parseBoolText(enabledIt->get<std::string>(), enabled)) {
            m_log.warn("[script.host] plugin_children.set_enabled 的 enabled 不是合法布尔值，已忽略");
            return;
        }
    }
    setScriptEnabledLocked(*scriptIt->second, enabled);
    publishChildrenListLocked();
}

void ScriptHost::handleReloadLocked(const std::string& payload) {
    const nlohmann::json data = parsePayload(payload);
    if (!data.is_null()) {
        const std::string id = jsonFieldString(data, "id");
        if (!id.empty()) {
            rescanLocked(id);
            return;
        }
    }
    rescanLocked("");
}

void ScriptHost::runTimers() {
    std::lock_guard<std::recursive_mutex> lock(m_mutex);
    const std::int64_t now = nowMs();
    std::vector<std::pair<std::string, std::string>> failures;
    for (auto& [id, script] : m_scripts) {
        if (script->state != ScriptState::Enabled || !script->runtime) {
            continue;
        }
        std::string error;
        if (!script->runtime->runDueTimers(now, error)) {
            failures.emplace_back(id, error);
        }
    }
    for (auto& [id, reason] : failures) {
        const auto it = m_scripts.find(id);
        if (it != m_scripts.end()) {
            failScriptLocked(*it->second, reason);
        }
    }
    if (m_childrenDirty) {
        publishChildrenListLocked();
    }
}

std::int64_t ScriptHost::nextTimerDueLocked() const {
    std::int64_t earliest = -1;
    for (const auto& [id, script] : m_scripts) {
        (void)id;
        if (script->state != ScriptState::Enabled || !script->runtime) {
            continue;
        }
        const std::int64_t due = script->runtime->nextTimerDueMs();
        if (due >= 0 && (earliest < 0 || due < earliest)) {
            earliest = due;
        }
    }
    return earliest;
}

// ============================================================================
//  小工具
// ============================================================================

const char* ScriptHost::stateName(ScriptState state) {
    switch (state) {
        case ScriptState::Loading: return "loading";
        case ScriptState::Enabled: return "enabled";
        case ScriptState::Disabled: return "disabled";
        case ScriptState::Failed: return "failed";
    }
    return "failed";
}

std::int64_t ScriptHost::nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::string ScriptHost::compactError(const std::string& text) {
    std::string compact;
    compact.reserve(std::min<std::size_t>(text.size(), 400));
    for (const char c : text) {
        if (c == '\r' || c == '\n') {
            if (!compact.empty() && compact.back() != ' ') {
                compact.push_back(' ');
            }
            continue;
        }
        compact.push_back(c);
        if (compact.size() >= 400) {
            compact += "…";
            break;
        }
    }
    while (!compact.empty() && compact.back() == ' ') {
        compact.pop_back();
    }
    return compact;
}

bool ScriptHost::providesImageProcessor(const ScriptMetadata& metadata) {
    return metadata.providesInterface(SHOT_IFACE_IMAGE_PROCESSOR);
}

bool ScriptHost::parseBoolText(const std::string& text, bool& value) {
    if (text == "1" || text == "true" || text == "TRUE" || text == "on") {
        value = true;
        return true;
    }
    if (text == "0" || text == "false" || text == "FALSE" || text == "off") {
        value = false;
        return true;
    }
    return false;
}

}  // namespace script_host
