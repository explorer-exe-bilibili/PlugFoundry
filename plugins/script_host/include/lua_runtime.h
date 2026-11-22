// ============================================================================
//  script_host/include/lua_runtime.h —— 单个脚本的 Lua 5.5 运行时
//
//  每个启用的脚本一个 lua_State；本类负责：
//    · 打开安全子集（base 去掉 dofile/loadfile、table、string、math、utf8、coroutine；
//      不打开 io/os/package/debug）；
//    · 注册全局 host 表（事件/列表/配置/设置/fs/http/timer/time/paths/i18n/version）；
//    · 加载 main.lua、调用 on_load/on_unload/process(img)；
//    · 维护脚本注册的事件 handler 与 timer 队列（timer 由管理器的脚本线程驱动）；
//    · 错误隔离：Lua 错误经 pcall 转成"返回 false + error 文本"，绝不抛给宿主；
//    · 指令预算：debug hook 限流（防 `while true do end` 把宿主线程拖死）。
//
//  线程模型：本类**不保证线程安全**；所有成员调用都由 ScriptHost 的互斥量串行化
//  （事件分发、timer、process(img) 共用同一把锁，见 document/SCRIPTING.md）。
// ============================================================================

#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "script_io.h"

namespace script_host {

class ScriptImage;   // 前向声明：process 只在调用期间借用图像，不拥有它
struct ScriptMetadata;

/**
 * @brief Lua 运行时与宿主交互的回调集合（由 ScriptHost 提供）。
 *
 * 用 std::function 而不是直接依赖 ScriptHost，是为了让运行时这一层只依赖
 * "宿主能力"而不是"管理器实现"，也方便测试时替换。
 */
struct LuaRuntimeServices {
    /** @brief 写一条宿主日志：level 用 SHOT_LOG_*，message 已带 `[script:<id>]` 前缀。 */
    std::function<void(int32_t level, const std::string& message)> log;

    /** @brief 发布一条事件（host.emit）；payload 空串表示无负载。 */
    std::function<bool(const std::string& topic, const std::string& payload)> emit;

    /** @brief 读宿主普通配置（host.config.get）；找不到时 found=false。 */
    std::function<std::string(const std::string& key, bool& found)> configGet;

    /** @brief 写宿主普通配置（host.config.set）；成功时返回 true。 */
    std::function<bool(const std::string& key, const std::string& value)> configSet;

    /** @brief 读本脚本配置（host.settings.get）；找不到时 found=false，kind 回填种类。 */
    std::function<std::string(const std::string& key, bool& found, int& kind)> settingsGet;

    /** @brief 写本脚本配置（host.settings.set）；失败原因写 error。 */
    std::function<bool(const std::string& key, const std::string& value, std::string& error)>
        settingsSet;

    /** @brief 贡献列表条目（host.lists.add）；itemsJson 是 JSON 数组文本。 */
    std::function<bool(const std::string& listId, const std::string& itemsJson,
                       std::string& error)>
        listsAdd;

    /** @brief 撤回列表条目（host.lists.remove）；idsJson 是 JSON 数组文本。 */
    std::function<bool(const std::string& listId, const std::string& idsJson, std::string& error)>
        listsRemove;

    /** @brief 取当前语言文本（host.i18n.text）；查不到时返回 fallback。 */
    std::function<std::string(const std::string& key, const std::string& fallback)> i18nText;
};

/**
 * @brief 一个脚本的 Lua 5.5 运行时（一个 lua_State）。
 *
 * 生命周期：ScriptHost 在"脚本启用"时创建、在"脚本停用/热重载/进程退出"时销毁；
 * `load()` 成功后才算可用。所有公开函数都要求调用方已持有 ScriptHost 的互斥量
 * （Lua 调用必须全局串行化）。
 */
class LuaRuntime {
public:
    /**
     * @brief 构造运行时（不开 lua_State；load 时才开）。
     * @param[in] scriptId    脚本 id（用于日志前缀与列表条目 id 前缀）。
     * @param[in] sandbox     脚本 fs 白名单根目录。
     * @param[in] services    与宿主交互的回调集合（必须全部非空）。
     */
    LuaRuntime(std::string scriptId, std::string scriptsDir, SandboxPaths sandbox,
               LuaRuntimeServices services);
    /** @brief 析构：若还开着 lua_State，直接关闭（不调用 on_unload，调用方应先 unload）。 */
    ~LuaRuntime();

    LuaRuntime(const LuaRuntime&) = delete;
    LuaRuntime& operator=(const LuaRuntime&) = delete;

    /**
     * @brief 打开 lua_State、注册 host API、加载 main.lua 并调用 on_load。
     * @param[in]  metadata      脚本 metadata（provides / config / id 等）。
     * @param[in]  mainLuaPath   main.lua 的绝对路径。
     * @param[in]  requireProcess true = provides 含 image_processor，必须定义全局 process(img)。
     * @param[out] error         失败原因（含 Lua 编译/运行错误的行号）。
     * @return true = 加载成功。
     * @note 失败时内部关闭 lua_State，对象可丢弃；on_load 失败也算加载失败。
     */
    bool load(const ScriptMetadata& metadata, const std::string& mainLuaPath,
              bool requireProcess, std::string& error);

    /**
     * @brief 调用 on_unload（若定义）并关闭 lua_State；可重复调用。
     * @note on_unload 的错误只记日志，不影响关闭流程。
     */
    void unload();

    /**
     * @brief 调用脚本的 process(img)（processor 脚本专用）。
     * @param[in,out] image 宿主图像视图；只在本次调用期间有效。
     * @param[out]    error 失败原因（脚本抛错或未定义 process）。
     * @return true = 脚本执行成功；false = 脚本报错（调用方 WARN 后继续其它处理器）。
     */
    bool process(ScriptImage& image, std::string& error);

    /**
     * @brief 把一个事件分发给本脚本注册的 handler（主题匹配规则与宿主事件总线一致）。
     * @param[in]  topic   事件主题（精确字符串）。
     * @param[in]  payload 负载字节；空串按"无负载"（nil）传给脚本。
     * @param[out] error   第一个 handler 的错误文本；返回 false 时有效。
     * @return true = 所有匹配的 handler 都正常返回；false = 有 handler 报错。
     */
    bool dispatchEvent(const std::string& topic, const std::string& payload, std::string& error);

    /**
     * @brief 运行所有到期的 timer 回调。
     * @param[in]  nowMs 当前单调时钟毫秒。
     * @param[out] error 第一个报错的 timer 的错误文本；返回 false 时有效。
     * @return true = 全部正常；false = 有 timer 报错（调用方按"脚本运行期错误"处理）。
     */
    bool runDueTimers(std::int64_t nowMs, std::string& error);

    /**
     * @brief 最近一个 timer 的到期时间。
     * @return 单调时钟毫秒；没有 timer 时返回 -1。
     */
    std::int64_t nextTimerDueMs() const;

    /** @brief 是否定义了 process(img)（load 成功后固定）。 */
    bool hasProcess() const;

    /** @brief lua_State 是否处于打开且未被标记结束的状态。 */
    bool isActive() const;

    /** @brief 脚本 id（日志/列表前缀用）。 */
    const std::string& scriptId() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace script_host
