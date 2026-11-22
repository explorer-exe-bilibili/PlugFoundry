// runtime_lua.cpp —— 单个脚本的 Lua 5.5 运行时（host.* API + 事件/timer/process）。
//
// TODO: 本文件约 1100 行，按 STYLE §6.8 应在脚本 API 稳定后拆成「运行时生命周期 /
//       main.lua 加载」与「host.* 与 img 绑定」两个 TU（共享一个内部 Impl 头）。
//       现在先保持单文件：API 还在跟 S3 的图像原语联调，拆了会反复改两处。
//
// 安全子集：只打开 base / table / string / math / utf8 / coroutine，并删掉 base 的
// dofile / loadfile；io / os / package / debug 完全不打开。给脚本的"文件与网络"
// 只能走 host.fs.* / host.http.request，路径受 script_io.h 的白名单约束；时间/日期
// 走 host.time.*（开 os 库会顺带把环境变量、进程控制、os.exit 暴露给用户脚本）。
//
// 错误处理：所有脚本调用都经 lua_pcall；Lua 错误转成 "false + error 文本" 返回给
// 管理器（记日志/标 failed），C++ 异常不跨 DLL 边界。指令预算用 debug hook 实现：
// 每次调用允许 kInstructionBudgetHooks × kHookInstructionCount 条指令，超了报
// "脚本执行超过指令预算"，防止用户脚本死循环把宿主线程拖死。
//
// 线程：本文件所有函数都假定调用方已持有 ScriptHost 的互斥量（Lua 状态不安全），
// 唯一例外是事件总线回调（在 ScriptHost 里，只入队）。

#include "lua_runtime.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <string>
#include <utility>
#include <vector>

extern "C" {
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"
}

#include "lua_image_api.h"
#include "plugin_api.h"
#include "script_image.h"
#include "script_io.h"
#include "script_metadata.h"
#include "script_paths.h"

namespace script_host {

namespace {

/** @brief 脚本 API 版本号（host.version() 返回它）。 */
constexpr lua_Integer kScriptApiVersion = 1;

/** @brief 每次脚本调用允许的 hook 次数（每次 hook = kHookInstructionCount 条指令）。 */
constexpr int kInstructionBudgetHooks = 40;

/** @brief 每个指令 hook 覆盖的指令数。 */
constexpr int kHookInstructionCount = 1000000;

/** @brief timer 间隔上限：24 小时（防脚本写个天文数字把等待算溢出）。 */
constexpr std::int64_t kMaxTimerIntervalMs = 24 * 60 * 60 * 1000;

/** @brief host.http.request 的默认超时（毫秒）。 */
constexpr int kDefaultHttpTimeoutMs = 10000;

/** @brief host.time.format 的格式串上限（字节）：用户脚本给的值，限制后不必为它开大缓冲。 */
constexpr std::size_t kMaxTimeFormatBytes = 256;

/**
 * @brief host.time.format 的 epoch 上界（不含）：3000-01-01T00:00:00Z。
 *
 * MSVC 的 localtime_s 文档只保证 1970-01-01 ~ 3000-12-31（本机实测略超出也成功，
 * 但不能依赖），Linux 64 位的 time_t 能表示更远的未来。这里取两个平台都安全的上界，
 * 保证同一个脚本在 Windows / Linux 上对同一个 epoch 得到一致结果。时间戳水印、
 * 按日期归档这类真实用途只格式化当前时间，碰不到这个上限。
 */
constexpr double kMaxTimeEpochSeconds = 32503680000.0;

/** @brief registry 里存 Impl* 的键（用静态地址当 lightuserdata，不会与字符串键冲突）。 */
char kImplRegistryKey = 0;

/**
 * @brief 事件主题是否匹配订阅模式（与宿主事件总线同一套规则）。
 * @param[in] pattern 订阅模式：精确 / "prefix.*" / "*"。
 * @param[in] topic   事件主题。
 * @return true = 命中。
 */
bool topicMatches(const std::string& pattern, const std::string& topic) {
    if (pattern == "*") {
        return true;
    }
    if (pattern.size() >= 2 && pattern.compare(pattern.size() - 2, 2, ".*") == 0) {
        const std::string prefix = pattern.substr(0, pattern.size() - 1);
        return topic.size() >= prefix.size() && topic.compare(0, prefix.size(), prefix) == 0;
    }
    return pattern == topic;
}

/** @brief 当前单调时钟毫秒（timer 用；不受系统时间调整影响）。 */
std::int64_t steadyNowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

/** @brief 当前 Unix epoch 秒（double，毫秒精度；host.time.now 的返回值）。 */
double currentEpochSeconds() {
    const std::int64_t millis = std::chrono::duration_cast<std::chrono::milliseconds>(
                                    std::chrono::system_clock::now().time_since_epoch())
                                    .count();
    return static_cast<double>(millis) / 1000.0;
}

/**
 * @brief 把 Unix 秒拆成本地时间。
 *
 * std::localtime 返回共享静态缓冲、非线程安全，脚本线程与流水线线程都会走到这里，
 * 因此 MSVC 用 localtime_s、POSIX 用 localtime_r（与 plugins/image_saver 的取时间
 * 方式一致）。
 *
 * @param[out] out   本地时间结构（成功时写入）。
 * @param[in]  value Unix 秒；调用方保证已做范围检查。
 * @return true = 成功；false = 平台不支持这个时间戳（例如 MSVC 的 1970 年以前）。
 */
bool localTimeSafe(std::tm& out, std::time_t value) {
#if defined(_MSC_VER)
    // MSVC 的 localtime_s 返回 errno_t；POSIX 的 localtime_r 返回指针。
    return ::localtime_s(&out, &value) == 0;
#else
    return ::localtime_r(&value, &out) != nullptr;
#endif
}

/**
 * @brief host.time.format 允许交给 strftime 展开的转换符（其余一律在调用前拒绝）。
 *
 * 只放行 Windows（UCRT）与 Linux（glibc）都实现、且输出是 ASCII 的转换符：
 *
 * - 数值类：C d D e F g G H I j m M S T R u U V w W y Y z；
 * - 名称类：a A b B c h p r x X（英文缩写；宿主 CRT 保持 C locale）；
 * - 空白类：n t（换行/制表符，两个平台都支持）；
 * - %（输出单个 %）。
 *
 * 为什么必须有白名单：MSVC 的 strftime 遇到非法转换符（%Q、%#d、%3d、结尾单个 % 等）
 * 会走 invalid parameter handler 直接终止进程——脚本里写错一个格式串不能把宿主带崩，
 * 所以非法格式必须在调用 strftime 之前拒绝，不能指望它返回 0。%Z 也拒绝：Windows 的
 * CRT 会按系统 ANSI 代码页（中文系统是 GBK）输出时区名，不是 UTF-8，放进 Lua 字符串
 * 会成坏字节；需要时区偏移用 %z。
 */
constexpr char kSupportedTimeConversions[] = "aAbBcCdDeFgGhHIjmMnprRStTuUVwWxXyYz%";

/**
 * @brief 转换符字节是否在白名单里。
 * @param[in] conversion '%' 后面的那一个字节（调用方已排除 NUL）。
 * @return true = 可以交给 strftime。
 */
bool isSupportedTimeConversion(char conversion) {
    // strchr 对 '\0' 会返回指向结束符的非空指针，必须单独排除；非 ASCII 字节按
    // unsigned char 传（strchr 的 int 参数要求能表示成 unsigned char）。
    return conversion != '\0' &&
           std::strchr(kSupportedTimeConversions, static_cast<unsigned char>(conversion)) !=
               nullptr;
}

/**
 * @brief 把转换符字节渲染成 UTF-8 安全的可读文本（给错误消息用）。
 *
 * 格式串是任意字节，不能把非 ASCII 字节原样拼进错误消息（日志是 UTF-8）：
 * 可打印 ASCII 写成 '%X'，其余写成 "0xNN"。
 *
 * @param[in] conversion '%' 后面的那一个字节。
 * @return 错误消息片段，如 "'%Y'" 或 "'%' + 0xE5"。
 */
std::string describeTimeConversion(char conversion) {
    const auto byte = static_cast<unsigned char>(conversion);
    if (byte >= 0x21 && byte <= 0x7E) {
        return std::string("'%") + static_cast<char>(byte) + "'";
    }
    char buffer[8];
    std::snprintf(buffer, sizeof(buffer), "0x%02X", byte);
    return std::string("'%' + ") + buffer;
}

/**
 * @brief 把 Lua 栈顶的错误对象转成字符串并弹栈。
 * @param[in] lua lua_State。
 * @return 可读错误文本。
 */
std::string popErrorText(lua_State* lua) {
    const char* text = lua_tostring(lua, -1);
    std::string message = (text != nullptr) ? std::string(text) : std::string("(Lua 错误无文本)");
    lua_pop(lua, 1);
    return message;
}

/**
 * @brief 把任意 Lua 值转成配置值字符串（bool → "0"/"1"，数字 → 十进制，字符串原样）。
 * @param[in]  lua     lua_State。
 * @param[in]  index   栈下标。
 * @param[out] out     结果。
 * @param[out] error   失败原因（类型不支持）。
 * @return true = 可转换。
 */
bool luaValueToString(lua_State* lua, int index, std::string& out, std::string& error) {
    switch (lua_type(lua, index)) {
        case LUA_TSTRING: {
            std::size_t length = 0;
            const char* text = lua_tolstring(lua, index, &length);
            out.assign(text, length);
            return true;
        }
        case LUA_TBOOLEAN:
            out = lua_toboolean(lua, index) != 0 ? "1" : "0";
            return true;
        case LUA_TNUMBER: {
            if (lua_isinteger(lua, index)) {
                out = std::to_string(static_cast<long long>(lua_tointeger(lua, index)));
                return true;
            }
            char buffer[64];
            const int written = std::snprintf(buffer, sizeof(buffer), "%.17g",
                                              static_cast<double>(lua_tonumber(lua, index)));
            if (written <= 0 || static_cast<std::size_t>(written) >= sizeof(buffer)) {
                error = "数字无法转成配置值";
                return false;
            }
            out.assign(buffer, static_cast<std::size_t>(written));
            return true;
        }
        default:
            error = "配置值只支持 string/number/boolean";
            return false;
    }
}

}  // namespace

/**
 * @brief LuaRuntime 的实现（PIMPL；全都只在管理器互斥量内使用）。
 */
struct LuaRuntime::Impl {
    /** @brief 一个已注册的事件 handler：主题模式 + Lua registry 引用。 */
    struct Handler {
        std::string topic; /**< 订阅模式 */
        int ref = LUA_NOREF; /**< Lua registry 引用（1 起；LUA_NOREF = 空） */
    };

    /** @brief 一个定时任务。 */
    struct Timer {
        int ref = LUA_NOREF;        /**< 回调的 Lua registry 引用 */
        std::int64_t intervalMs = 0;/**< 间隔（every）或延迟（after） */
        std::int64_t nextDueMs = 0; /**< 下次到期的单调时钟毫秒 */
        bool repeat = false;        /**< true = every；false = after */
    };

    std::string scriptId;        /**< 脚本 id（日志/条目前缀） */
    std::string scriptsDir;      /**< 脚本根目录（paths.scripts 用） */
    SandboxPaths sandbox;        /**< fs 白名单根目录 */
    LuaRuntimeServices services; /**< 与宿主交互的回调 */
    lua_State* lua = nullptr;    /**< 打开的 lua_State；空 = 未加载 */
    bool loaded = false;         /**< main.lua 是否已成功执行 */
    bool active = false;         /**< 是否可接收 process/事件（unload 后为 false） */
    int processRef = LUA_NOREF;  /**< 全局 process 函数的引用；空 = 未定义 */
    bool hasProcessFlag = false; /**< 是否定义了 process(img) */
    int instructionHooksLeft = kInstructionBudgetHooks; /**< 本次调用的指令配额 */
    std::int64_t nextTimerId = 1;/**< 下一个 timer id */
    std::map<int, Timer> timers; /**< timer id -> 定时任务 */
    std::vector<Handler> handlers; /**< 已注册事件 handler（按注册顺序） */

    // ---- 基础工具 ----
    /** @brief 取 registry 里登记的本对象指针。 */
    static Impl* fromLua(lua_State* state) {
        lua_pushlightuserdata(state, &kImplRegistryKey);
        lua_rawget(state, LUA_REGISTRYINDEX);
        auto* impl = static_cast<Impl*>(lua_touserdata(state, -1));
        lua_pop(state, 1);
        return impl;
    }

    /** @brief 写一条带脚本前缀的日志（服务缺失时静默丢弃）。 */
    void log(int32_t level, const std::string& message) const {
        if (services.log) {
            services.log(level, "[script:" + scriptId + "] " + message);
        }
    }

    /**
     * @brief 调用栈上"函数 + nargs 个参数"（函数必须在参数下方）。
     * @param[in]  nargs   参数个数。
     * @param[in]  nresults 期望返回值个数。
     * @param[out] error   失败时的 Lua 错误文本。
     * @return true = 调用成功。
     */
    bool pcall(int nargs, int nresults, std::string& error) {
        instructionHooksLeft = kInstructionBudgetHooks;
        const int status = lua_pcall(lua, nargs, nresults, 0);
        if (status == LUA_OK) {
            return true;
        }
        error = popErrorText(lua);
        return false;
    }

    /** @brief 释放全部 handler 引用（lua_State 关闭前必须做）。 */
    void clearHandlers() {
        for (const Handler& handler : handlers) {
            luaL_unref(lua, LUA_REGISTRYINDEX, handler.ref);
        }
        handlers.clear();
    }

    /** @brief 释放全部 timer 引用。 */
    void clearTimers() {
        for (const auto& [id, timer] : timers) {
            (void)id;
            luaL_unref(lua, LUA_REGISTRYINDEX, timer.ref);
        }
        timers.clear();
    }

    /**
     * @brief 关闭 lua_State 并清空运行时资源。
     * @param[in] callOnUnload true = 先调用脚本的 on_unload（正常停用）；
     *                         false = 直接关（析构/加载失败兜底）。
     */
    void close(bool callOnUnload) {
        if (lua == nullptr) {
            active = false;
            loaded = false;
            return;
        }
        active = false;
        if (callOnUnload && loaded) {
            const int top = lua_gettop(lua);
            lua_getglobal(lua, "on_unload");
            if (lua_isfunction(lua, -1)) {
                std::string error;
                if (!pcall(0, 0, error)) {
                    log(SHOT_LOG_WARN, "on_unload 执行失败: " + error);
                }
            } else {
                lua_pop(lua, 1);
            }
            lua_settop(lua, top);
        }
        invalidateImageUserdata(lua);
        clearHandlers();
        clearTimers();
        if (processRef != LUA_NOREF) {
            luaL_unref(lua, LUA_REGISTRYINDEX, processRef);
            processRef = LUA_NOREF;
        }
        lua_close(lua);
        lua = nullptr;
        loaded = false;
        hasProcessFlag = false;
    }

    // ---- 指令预算 hook（防死循环） ----
    /** @brief lua debug hook：配额用完就报错，让 pcall 把控制权交回来。 */
    static void instructionHook(lua_State* state, lua_Debug* /*debug*/) {
        Impl* impl = fromLua(state);
        if (impl == nullptr) {
            return;
        }
        if (impl->instructionHooksLeft > 0) {
            --impl->instructionHooksLeft;
            return;
        }
        luaL_error(state, "脚本执行超过指令预算（单次调用约 %d 百万条指令，可能是死循环）",
                   kInstructionBudgetHooks);
    }

    // ---- host 全局 API ----
    /** @brief host.log(level, message)。 */
    static int hostLog(lua_State* state) {
        Impl* impl = fromLua(state);
        int32_t level = SHOT_LOG_INFO;
        if (lua_type(state, 1) == LUA_TSTRING) {
            const std::string name = lua_tostring(state, 1);
            if (name == "debug") {
                level = SHOT_LOG_DEBUG;
            } else if (name == "warn" || name == "warning") {
                level = SHOT_LOG_WARN;
            } else if (name == "error" || name == "err") {
                level = SHOT_LOG_ERROR;
            }
        } else if (lua_isnumber(state, 1)) {
            level = static_cast<int32_t>(lua_tointeger(state, 1));
        }
        std::size_t length = 0;
        const char* message = luaL_checklstring(state, 2, &length);
        if (impl != nullptr) {
            impl->log(level, std::string(message, length));
        }
        return 0;
    }

    /** @brief host.on(topic, fn)：注册事件 handler。 */
    static int hostOn(lua_State* state) {
        Impl* impl = fromLua(state);
        const char* topic = luaL_checkstring(state, 1);
        luaL_checktype(state, 2, LUA_TFUNCTION);
        if (impl == nullptr) {
            lua_pushboolean(state, 0);
            return 1;
        }
        lua_pushvalue(state, 2);
        const int ref = luaL_ref(state, LUA_REGISTRYINDEX);
        impl->handlers.push_back(Handler{topic, ref});
        lua_pushboolean(state, 1);
        return 1;
    }

    /** @brief host.off(topic, fn)：退订；fn 为 nil 时退订该主题全部 handler。 */
    static int hostOff(lua_State* state) {
        Impl* impl = fromLua(state);
        const char* topic = luaL_checkstring(state, 1);
        const bool matchAnyFunction = lua_isnoneornil(state, 2) != 0;
        if (impl == nullptr) {
            lua_pushboolean(state, 0);
            return 1;
        }
        bool removed = false;
        for (auto it = impl->handlers.begin(); it != impl->handlers.end();) {
            bool match = it->topic == topic;
            if (match && !matchAnyFunction) {
                lua_rawgeti(state, LUA_REGISTRYINDEX, it->ref);
                match = lua_rawequal(state, -1, 2) != 0;
                lua_pop(state, 1);
            }
            if (!match) {
                ++it;
                continue;
            }
            luaL_unref(state, LUA_REGISTRYINDEX, it->ref);
            it = impl->handlers.erase(it);
            removed = true;
        }
        lua_pushboolean(state, removed ? 1 : 0);
        return 1;
    }

    /** @brief host.emit(topic, payload)。 */
    static int hostEmit(lua_State* state) {
        Impl* impl = fromLua(state);
        const char* topic = luaL_checkstring(state, 1);
        std::string payload;
        if (!lua_isnoneornil(state, 2)) {
            std::size_t length = 0;
            const char* text = luaL_checklstring(state, 2, &length);
            payload.assign(text, length);
        }
        const bool ok = impl != nullptr && impl->services.emit && impl->services.emit(topic, payload);
        lua_pushboolean(state, ok ? 1 : 0);
        return 1;
    }

    /** @brief host.version()：脚本 API 版本号。 */
    static int hostVersion(lua_State* state) {
        lua_pushinteger(state, kScriptApiVersion);
        return 1;
    }

    // ---- host.lists ----
    /** @brief host.lists.add(list, itemsJson)。 */
    static int hostListsAdd(lua_State* state) {
        Impl* impl = fromLua(state);
        const char* list = luaL_checkstring(state, 1);
        std::size_t length = 0;
        const char* items = luaL_checklstring(state, 2, &length);
        std::string error;
        const bool ok = impl != nullptr && impl->services.listsAdd &&
                        impl->services.listsAdd(list, std::string(items, length), error);
        if (!ok) {
            lua_pushnil(state);
            lua_pushlstring(state, error.data(), error.size());
            return 2;
        }
        lua_pushboolean(state, 1);
        return 1;
    }

    /** @brief host.lists.remove(list, idsJson)。 */
    static int hostListsRemove(lua_State* state) {
        Impl* impl = fromLua(state);
        const char* list = luaL_checkstring(state, 1);
        std::size_t length = 0;
        const char* ids = luaL_checklstring(state, 2, &length);
        std::string error;
        const bool ok = impl != nullptr && impl->services.listsRemove &&
                        impl->services.listsRemove(list, std::string(ids, length), error);
        if (!ok) {
            lua_pushnil(state);
            lua_pushlstring(state, error.data(), error.size());
            return 2;
        }
        lua_pushboolean(state, 1);
        return 1;
    }

    // ---- host.config（宿主普通配置） ----
    /** @brief host.config.get(key) -> 字符串 / nil。 */
    static int hostConfigGet(lua_State* state) {
        Impl* impl = fromLua(state);
        const char* key = luaL_checkstring(state, 1);
        bool found = false;
        const std::string value =
            (impl != nullptr && impl->services.configGet) ? impl->services.configGet(key, found)
                                                         : std::string();
        if (!found) {
            lua_pushnil(state);
            return 1;
        }
        lua_pushlstring(state, value.data(), value.size());
        return 1;
    }

    /** @brief host.config.set(key, value) -> 布尔。 */
    static int hostConfigSet(lua_State* state) {
        Impl* impl = fromLua(state);
        const char* key = luaL_checkstring(state, 1);
        std::string rawValue;
        std::string error;
        if (!luaValueToString(state, 2, rawValue, error)) {
            lua_pushboolean(state, 0);
            return 1;
        }
        const bool ok =
            impl != nullptr && impl->services.configSet && impl->services.configSet(key, rawValue);
        lua_pushboolean(state, ok ? 1 : 0);
        return 1;
    }

    // ---- host.settings（本脚本配置，对应 metadata.config） ----
    /** @brief host.settings.get(key) -> 按声明类型返回 bool/number/string / nil。 */
    static int hostSettingsGet(lua_State* state) {
        Impl* impl = fromLua(state);
        const char* key = luaL_checkstring(state, 1);
        bool found = false;
        int kind = SHOT_CONFIG_KIND_STRING;
        const std::string value = (impl != nullptr && impl->services.settingsGet)
                                      ? impl->services.settingsGet(key, found, kind)
                                      : std::string();
        if (!found) {
            lua_pushnil(state);
            return 1;
        }
        if (kind == SHOT_CONFIG_KIND_BOOL) {
            lua_pushboolean(state, (value == "1" || value == "true" || value == "TRUE") ? 1 : 0);
            return 1;
        }
        if (kind == SHOT_CONFIG_KIND_INT) {
            lua_pushinteger(state, static_cast<lua_Integer>(std::strtoll(value.c_str(), nullptr, 10)));
            return 1;
        }
        if (kind == SHOT_CONFIG_KIND_FLOAT) {
            lua_pushnumber(state, std::strtod(value.c_str(), nullptr));
            return 1;
        }
        lua_pushlstring(state, value.data(), value.size());
        return 1;
    }

    /** @brief host.settings.set(key, value) -> true / nil,err。 */
    static int hostSettingsSet(lua_State* state) {
        Impl* impl = fromLua(state);
        const char* key = luaL_checkstring(state, 1);
        std::string rawValue;
        std::string error;
        if (!luaValueToString(state, 2, rawValue, error)) {
            lua_pushnil(state);
            lua_pushlstring(state, error.data(), error.size());
            return 2;
        }
        const bool ok = impl != nullptr && impl->services.settingsSet &&
                        impl->services.settingsSet(key, rawValue, error);
        if (!ok) {
            lua_pushnil(state);
            lua_pushlstring(state, error.data(), error.size());
            return 2;
        }
        lua_pushboolean(state, 1);
        return 1;
    }

    // ---- host.fs（受控文件操作） ----
    /** @brief 解析脚本路径到白名单；失败时压 nil,err 并返回 false。 */
    static bool resolvePath(lua_State* state, Impl* impl, int index, std::string& out) {
        const char* path = luaL_checkstring(state, index);
        std::string error;
        if (impl == nullptr ||
            !resolveSandboxPath(impl->sandbox, path, out, error)) {
            if (error.empty()) {
                error = "script_host 未初始化";
            }
            lua_pushnil(state);
            lua_pushlstring(state, error.data(), error.size());
            return false;
        }
        return true;
    }

    /** @brief host.fs.read(path) -> 内容 / nil,err。 */
    static int hostFsRead(lua_State* state) {
        Impl* impl = fromLua(state);
        std::string path;
        if (!resolvePath(state, impl, 1, path)) {
            return 2;
        }
        std::string content;
        std::string error;
        if (!readFile(path, content, error)) {
            lua_pushnil(state);
            lua_pushlstring(state, error.data(), error.size());
            return 2;
        }
        lua_pushlstring(state, content.data(), content.size());
        return 1;
    }

    /** @brief host.fs.write(path, data) -> true / nil,err。 */
    static int hostFsWrite(lua_State* state) {
        Impl* impl = fromLua(state);
        std::string path;
        if (!resolvePath(state, impl, 1, path)) {
            return 2;
        }
        std::size_t length = 0;
        const char* data = luaL_checklstring(state, 2, &length);
        std::string error;
        if (!writeFile(path, std::string(data, length), error)) {
            lua_pushnil(state);
            lua_pushlstring(state, error.data(), error.size());
            return 2;
        }
        lua_pushboolean(state, 1);
        return 1;
    }

    /** @brief host.fs.exists(path) -> 布尔（越界返回 false）。 */
    static int hostFsExists(lua_State* state) {
        Impl* impl = fromLua(state);
        std::string path;
        if (!resolvePath(state, impl, 1, path)) {
            // resolvePath 推了 nil+err：exists 语义只需要布尔，改回 false。
            lua_pop(state, 2);
            lua_pushboolean(state, 0);
            return 1;
        }
        lua_pushboolean(state, pathExists(path) ? 1 : 0);
        return 1;
    }

    /** @brief host.fs.move(src, dst) -> true / nil,err。 */
    static int hostFsMove(lua_State* state) {
        Impl* impl = fromLua(state);
        std::string source;
        if (!resolvePath(state, impl, 1, source)) {
            return 2;
        }
        std::string target;
        if (!resolvePath(state, impl, 2, target)) {
            return 2;
        }
        std::string error;
        if (!movePath(source, target, error)) {
            lua_pushnil(state);
            lua_pushlstring(state, error.data(), error.size());
            return 2;
        }
        lua_pushboolean(state, 1);
        return 1;
    }

    /** @brief host.fs.mkdir(path) -> true / nil,err。 */
    static int hostFsMkdir(lua_State* state) {
        Impl* impl = fromLua(state);
        std::string path;
        if (!resolvePath(state, impl, 1, path)) {
            return 2;
        }
        std::string error;
        if (!makeDirectory(path, error)) {
            lua_pushnil(state);
            lua_pushlstring(state, error.data(), error.size());
            return 2;
        }
        lua_pushboolean(state, 1);
        return 1;
    }

    /** @brief host.fs.list(dir) -> 名字数组（目录带结尾 "/"）/ nil,err。 */
    static int hostFsList(lua_State* state) {
        Impl* impl = fromLua(state);
        std::string path;
        if (!resolvePath(state, impl, 1, path)) {
            return 2;
        }
        std::vector<DirectoryEntry> entries;
        std::string error;
        if (!listDirectory(path, entries, error)) {
            lua_pushnil(state);
            lua_pushlstring(state, error.data(), error.size());
            return 2;
        }
        lua_createtable(state, static_cast<int>(entries.size()), 0);
        for (std::size_t index = 0; index < entries.size(); ++index) {
            lua_pushlstring(state, entries[index].name.data(), entries[index].name.size());
            lua_rawseti(state, -2, static_cast<lua_Integer>(index + 1));
        }
        return 1;
    }

    // ---- host.http ----
    /** @brief host.http.request(method, url[, headers[, body[, timeoutMs]]])。 */
    static int hostHttpRequest(lua_State* state) {
        const char* method = luaL_checkstring(state, 1);
        const char* url = luaL_checkstring(state, 2);
        HttpRequest request;
        request.method = method;
        request.url = url;
        if (!lua_isnoneornil(state, 3)) {
            luaL_checktype(state, 3, LUA_TTABLE);
            lua_pushnil(state);
            while (lua_next(state, 3) != 0) {
                // 只接受字符串键值；数字键（数组形式）退化成 "k: v" 或忽略。
                if (lua_type(state, -2) == LUA_TSTRING && lua_type(state, -1) == LUA_TSTRING) {
                    request.headers.emplace_back(lua_tostring(state, -2), lua_tostring(state, -1));
                }
                lua_pop(state, 1);
            }
        }
        if (!lua_isnoneornil(state, 4)) {
            std::size_t length = 0;
            const char* body = luaL_checklstring(state, 4, &length);
            request.body.assign(body, length);
        }
        request.timeoutMs =
            lua_isnoneornil(state, 5) ? kDefaultHttpTimeoutMs
                                      : static_cast<int>(luaL_checkinteger(state, 5));
        HttpResponse response;
        std::string error;
        if (!httpRequest(request, response, error)) {
            lua_pushnil(state);
            lua_pushlstring(state, error.data(), error.size());
            return 2;
        }
        lua_createtable(state, 0, 2);
        lua_pushinteger(state, static_cast<lua_Integer>(response.status));
        lua_setfield(state, -2, "status");
        lua_pushlstring(state, response.body.data(), response.body.size());
        lua_setfield(state, -2, "body");
        return 1;
    }

    // ---- host.timer ----
    /**
     * @brief host.timer.after / every 的共同实现。
     * @param[in] repeat true = every，false = after。
     */
    static int addTimer(lua_State* state, bool repeat) {
        Impl* impl = fromLua(state);
        const lua_Integer rawInterval = luaL_checkinteger(state, 1);
        luaL_checktype(state, 2, LUA_TFUNCTION);
        if (impl == nullptr) {
            lua_pushnil(state);
            lua_pushliteral(state, "script_host 未初始化");
            return 2;
        }
        if (rawInterval <= 0) {
            return luaL_error(state, "timer 间隔必须是正整数毫秒");
        }
        std::int64_t interval = static_cast<std::int64_t>(rawInterval);
        if (interval > kMaxTimerIntervalMs) {
            interval = kMaxTimerIntervalMs;
        }
        lua_pushvalue(state, 2);
        const int ref = luaL_ref(state, LUA_REGISTRYINDEX);
        const std::int64_t now = steadyNowMs();
        Timer timer;
        timer.ref = ref;
        timer.intervalMs = interval;
        timer.nextDueMs = now + interval;
        timer.repeat = repeat;
        const int id = static_cast<int>(impl->nextTimerId++);
        impl->timers[id] = timer;
        lua_pushinteger(state, id);
        return 1;
    }

    /** @brief host.timer.after(ms, fn)。 */
    static int hostTimerAfter(lua_State* state) { return addTimer(state, false); }
    /** @brief host.timer.every(ms, fn)。 */
    static int hostTimerEvery(lua_State* state) { return addTimer(state, true); }

    /** @brief host.timer.cancel(id) -> 布尔。 */
    static int hostTimerCancel(lua_State* state) {
        Impl* impl = fromLua(state);
        const lua_Integer id = luaL_checkinteger(state, 1);
        if (impl == nullptr) {
            lua_pushboolean(state, 0);
            return 1;
        }
        const auto it = impl->timers.find(static_cast<int>(id));
        if (it == impl->timers.end()) {
            lua_pushboolean(state, 0);
            return 1;
        }
        luaL_unref(state, LUA_REGISTRYINDEX, it->second.ref);
        impl->timers.erase(it);
        lua_pushboolean(state, 1);
        return 1;
    }

    // ---- host.time（本地时间；不打开 os 库，脚本仍碰不到环境变量/进程控制） ----
    /** @brief host.time.now() -> Unix epoch 秒（double，毫秒精度）。 */
    static int hostTimeNow(lua_State* state) {
        lua_pushnumber(state, currentEpochSeconds());
        return 1;
    }

    /** @brief host.time.format(fmt[, epoch]) -> 本地时间字符串 / nil,err。 */
    static int hostTimeFormat(lua_State* state) {
        // 参数错误也走 nil,err（不用 luaL_error）：格式串是用户手写的，写错不该让脚本
        // 直接失败、更不该把错误抛给宿主线程；与 host.fs.* 的返回约定保持一致。
        const auto fail = [state](const std::string& message) {
            lua_pushnil(state);
            lua_pushlstring(state, message.data(), message.size());
            return 2;
        };
        if (lua_type(state, 1) != LUA_TSTRING) {
            return fail("格式串必须是字符串");
        }
        std::size_t formatLength = 0;
        const char* format = lua_tolstring(state, 1, &formatLength);
        if (formatLength == 0) {
            return fail("格式串不能为空");
        }
        if (formatLength > kMaxTimeFormatBytes) {
            return fail("格式串过长（" + std::to_string(formatLength) + " 字节，上限 " +
                        std::to_string(kMaxTimeFormatBytes) + " 字节）");
        }
        if (std::memchr(format, '\0', formatLength) != nullptr) {
            return fail("格式串不能包含 NUL 字节");
        }
        // 第二参数省略/nil = 当前时间；脚本自己算出来的时间戳也支持。
        double epochSeconds = 0.0;
        if (lua_isnoneornil(state, 2)) {
            epochSeconds = currentEpochSeconds();
        } else if (lua_type(state, 2) == LUA_TNUMBER) {
            epochSeconds = static_cast<double>(lua_tonumber(state, 2));
        } else {
            return fail("epoch 必须是数字（Unix 秒）");
        }
        // 先做范围检查再转 time_t：double 超范围转 time_t 是未定义行为。
        if (!std::isfinite(epochSeconds) || epochSeconds < 0.0 ||
            epochSeconds >= kMaxTimeEpochSeconds) {
            return fail("epoch 超出支持范围（1970-01-01 ~ 3000-01-01 的 Unix 秒）");
        }
        const std::time_t seconds = static_cast<std::time_t>(epochSeconds);
        std::tm local{};
        if (!localTimeSafe(local, seconds)) {
            return fail("本地时间转换失败（epoch 超出平台本地时间范围）");
        }
        // 逐段展开：字面量（含中文等 UTF-8 多字节文本）由我们自己原样拷贝，只有转换符
        // 交给 strftime。不能把整串格式交给 Windows 的窄字符 strftime——它会把格式串
        // 按系统 ANSI 代码页重新编码，UTF-8 字面量判非法后直接返回 0（实测 "%Y年"
        // EILSEQ），中文时间格式就全废了。
        std::string result;
        result.reserve(formatLength + 32);
        for (std::size_t index = 0; index < formatLength;) {
            const char current = format[index];
            if (current != '%') {
                result.push_back(current);
                ++index;
                continue;
            }
            if (index + 1 >= formatLength) {
                return fail("格式串不能以单个 % 结尾");
            }
            const char conversion = format[index + 1];
            if (!isSupportedTimeConversion(conversion)) {
                return fail(
                    "不支持的转换符 " + describeTimeConversion(conversion) +
                    "（支持 strftime 标准转换符：Y y m d e H I M S j C g G u V w W z D F T R "
                    "a A b B h c p r x X n t %；%Z / %# / %E / %O / 宽度等扩展不支持）");
            }
            index += 2;
            if (conversion == '%') {
                result.push_back('%');
                continue;
            }
            // 只把 "%X" 这两个字节交给 strftime：格式是我们自己构造的合法串，不会再
            // 触发 invalid parameter handler；单个转换符的输出 128 字节足够（本地化
            // 的 %c 最长也就几十字节），返回 0 说明输出为空或超缓冲，按失败返回。
            const char specification[3] = {'%', conversion, '\0'};
            char buffer[128];
            const std::size_t written =
                std::strftime(buffer, sizeof(buffer), specification, &local);
            if (written == 0) {
                return fail("展开转换符 " + describeTimeConversion(conversion) +
                            " 失败（输出为空或超出缓冲）");
            }
            result.append(buffer, written);
        }
        lua_pushlstring(state, result.data(), result.size());
        return 1;
    }

    // ---- host.paths ----
    /** @brief host.paths.data()。 */
    static int hostPathsData(lua_State* state) {
        Impl* impl = fromLua(state);
        const std::string& path = (impl != nullptr) ? impl->sandbox.data : std::string();
        lua_pushlstring(state, path.data(), path.size());
        return 1;
    }
    /** @brief host.paths.pictures()。 */
    static int hostPathsPictures(lua_State* state) {
        Impl* impl = fromLua(state);
        const std::string& path = (impl != nullptr) ? impl->sandbox.pictures : std::string();
        lua_pushlstring(state, path.data(), path.size());
        return 1;
    }
    /** @brief host.paths.scripts()。 */
    static int hostPathsScripts(lua_State* state) {
        Impl* impl = fromLua(state);
        const std::string& path = (impl != nullptr) ? impl->scriptsDir : std::string();
        lua_pushlstring(state, path.data(), path.size());
        return 1;
    }

    // ---- host.i18n ----
    /** @brief host.i18n.text(key, fallback) -> 当前语言文本。 */
    static int hostI18nText(lua_State* state) {
        Impl* impl = fromLua(state);
        const char* key = luaL_checkstring(state, 1);
        std::string fallback;
        if (!lua_isnoneornil(state, 2)) {
            std::size_t length = 0;
            const char* text = luaL_checklstring(state, 2, &length);
            fallback.assign(text, length);
        }
        std::string text = fallback;
        if (impl != nullptr && impl->services.i18nText) {
            text = impl->services.i18nText(key, fallback);
        }
        lua_pushlstring(state, text.data(), text.size());
        return 1;
    }

    // ---- print 重定向 ----
    /** @brief 替换 base 的 print：输出进宿主日志（不写控制台）。 */
    static int luaPrint(lua_State* state) {
        Impl* impl = fromLua(state);
        const int count = lua_gettop(state);
        std::string message;
        for (int index = 1; index <= count; ++index) {
            std::size_t length = 0;
            const char* text = luaL_tolstring(state, index, &length);
            if (index > 1) {
                message.push_back('\t');
            }
            message.append(text, length);
            lua_pop(state, 1);  // luaL_tolstring 的返回值
        }
        if (impl != nullptr) {
            impl->log(SHOT_LOG_INFO, message);
        }
        return 0;
    }

    // ---- 生命周期辅助 ----
    /** @brief 打开安全子集库并重定向 print。 */
    static void openSafeLibraries(lua_State* state) {
        // 只打开纯计算/字符串/表相关的库；io/os/package/debug 一律不打开。
        const int load = LUA_GLIBK | LUA_COLIBK | LUA_TABLIBK | LUA_STRLIBK | LUA_MATHLIBK |
                         LUA_UTF8LIBK;
        luaL_openselectedlibs(state, load, 0);
        // 去掉 base 里的文件入口：脚本读写文件必须走 host.fs.*（受白名单约束）。
        lua_pushnil(state);
        lua_setglobal(state, "dofile");
        lua_pushnil(state);
        lua_setglobal(state, "loadfile");
        lua_pushcfunction(state, &Impl::luaPrint);
        lua_setglobal(state, "print");
    }

    /** @brief 创建全局 host 表（含全部子表）。 */
    static void installHostApi(lua_State* state) {
        lua_newtable(state);  // host
        const auto setFunction = [state](const char* name, lua_CFunction function) {
            lua_pushcfunction(state, function);
            lua_setfield(state, -2, name);
        };
        setFunction("on", &Impl::hostOn);
        setFunction("off", &Impl::hostOff);
        setFunction("emit", &Impl::hostEmit);
        setFunction("log", &Impl::hostLog);
        setFunction("version", &Impl::hostVersion);

        const auto makeTable = [state]() { lua_newtable(state); };
        const auto finishTable = [state](const char* name) { lua_setfield(state, -2, name); };

        makeTable();
        setFunction("add", &Impl::hostListsAdd);
        setFunction("remove", &Impl::hostListsRemove);
        finishTable("lists");

        makeTable();
        setFunction("get", &Impl::hostConfigGet);
        setFunction("set", &Impl::hostConfigSet);
        finishTable("config");

        makeTable();
        setFunction("get", &Impl::hostSettingsGet);
        setFunction("set", &Impl::hostSettingsSet);
        finishTable("settings");

        makeTable();
        setFunction("read", &Impl::hostFsRead);
        setFunction("write", &Impl::hostFsWrite);
        setFunction("exists", &Impl::hostFsExists);
        setFunction("move", &Impl::hostFsMove);
        setFunction("mkdir", &Impl::hostFsMkdir);
        setFunction("list", &Impl::hostFsList);
        finishTable("fs");

        makeTable();
        setFunction("request", &Impl::hostHttpRequest);
        finishTable("http");

        makeTable();
        setFunction("after", &Impl::hostTimerAfter);
        setFunction("every", &Impl::hostTimerEvery);
        setFunction("cancel", &Impl::hostTimerCancel);
        finishTable("timer");

        makeTable();
        setFunction("now", &Impl::hostTimeNow);
        setFunction("format", &Impl::hostTimeFormat);
        finishTable("time");

        makeTable();
        setFunction("data", &Impl::hostPathsData);
        setFunction("pictures", &Impl::hostPathsPictures);
        setFunction("scripts", &Impl::hostPathsScripts);
        finishTable("paths");

        makeTable();
        setFunction("text", &Impl::hostI18nText);
        finishTable("i18n");

        lua_setglobal(state, "host");
    }
};

// ============================================================================
//  LuaRuntime 的公开接口（全部要求调用方已持有 ScriptHost 互斥量）
// ============================================================================

LuaRuntime::LuaRuntime(std::string scriptId, std::string scriptsDir, SandboxPaths sandbox,
                       LuaRuntimeServices services)
    : m_impl(std::make_unique<Impl>()) {
    m_impl->scriptId = std::move(scriptId);
    m_impl->scriptsDir = std::move(scriptsDir);
    m_impl->sandbox = std::move(sandbox);
    m_impl->services = std::move(services);
}

LuaRuntime::~LuaRuntime() {
    // 析构兜底：正常路径管理器已经先 unload()（会调 on_unload + 记日志）；
    // 这里只保证 lua_State 一定被关闭，不再执行任何脚本代码。
    if (m_impl != nullptr) {
        m_impl->close(false);
    }
}

bool LuaRuntime::load(const ScriptMetadata& metadata, const std::string& mainLuaPath,
                      bool requireProcess, std::string& error) {
    error.clear();
    m_impl->close(false);
    lua_State* lua = luaL_newstate();
    if (lua == nullptr) {
        error = "luaL_newstate 失败（内存不足？）";
        return false;
    }
    m_impl->lua = lua;
    // extraspace 在 Lua 5.4+ 由 lua_newstate 预留，可放任意宿主指针；这里存 registry 键
    // 之外还需要 hook 能快速找到 Impl，所以两边都登记（hook 用 registry 查一次开销也够小）。
    Impl::openSafeLibraries(lua);
    installImageApi(lua);
    Impl::installHostApi(lua);
    // 用 static 函数指针做 hook：每次调用一次 pcall 就重置配额（见 Impl::pcall）。
    lua_sethook(lua, &Impl::instructionHook, LUA_MASKCOUNT, kHookInstructionCount);

    // 登记 Impl 到 registry（C 函数从这里反查自己属于哪个脚本）。
    lua_pushlightuserdata(lua, &kImplRegistryKey);
    lua_pushlightuserdata(lua, m_impl.get());
    lua_rawset(lua, LUA_REGISTRYINDEX);

    // 读 main.lua 用宿主自己的文件层：Lua 的 loadfile 走 C fopen，Windows 上非 ASCII
    // 路径会失败；而且我们要在加载前限制文件大小。
    std::string source;
    std::string readError;
    if (!readFile(mainLuaPath, source, readError)) {
        error = "读取 main.lua 失败: " + readError;
        m_impl->close(false);
        return false;
    }
    const std::string chunkName = "@" + mainLuaPath;
    if (luaL_loadbufferx(lua, source.data(), source.size(), chunkName.c_str(), "t") != LUA_OK) {
        error = "main.lua 编译失败: " + popErrorText(lua);
        m_impl->close(false);
        return false;
    }
    if (!m_impl->pcall(0, 0, error)) {
        error = "main.lua 顶层执行失败: " + error;
        m_impl->close(false);
        return false;
    }

    if (requireProcess) {
        lua_getglobal(lua, "process");
        if (!lua_isfunction(lua, -1)) {
            lua_pop(lua, 1);
            error = "脚本声明 provides=[\"shot.image_processor\"]，但没有定义全局 process(img) 函数";
            m_impl->close(false);
            return false;
        }
        m_impl->processRef = luaL_ref(lua, LUA_REGISTRYINDEX);
        m_impl->hasProcessFlag = true;
    }

    // on_load 可选；它失败等同加载失败（脚本自己初始化没做完，继续用只会行为怪异）。
    lua_getglobal(lua, "on_load");
    if (lua_isfunction(lua, -1)) {
        if (!m_impl->pcall(0, 0, error)) {
            error = "on_load 执行失败: " + error;
            m_impl->close(false);
            return false;
        }
    } else {
        lua_pop(lua, 1);
    }

    m_impl->loaded = true;
    m_impl->active = true;
    (void)metadata;  // metadata 的 config/provides 已由管理器投影，运行时只需要 id
    return true;
}

void LuaRuntime::unload() {
    if (m_impl != nullptr) {
        m_impl->close(true);
    }
}

bool LuaRuntime::process(ScriptImage& image, std::string& error) {
    error.clear();
    Impl* impl = m_impl.get();
    if (impl->lua == nullptr || !impl->active || impl->processRef == LUA_NOREF) {
        error = "脚本未启用或未定义 process(img)";
        return false;
    }
    lua_State* lua = impl->lua;
    const int top = lua_gettop(lua);
    lua_rawgeti(lua, LUA_REGISTRYINDEX, impl->processRef);
    pushImageUserdata(lua, &image);
    const bool ok = impl->pcall(1, 0, error);
    // process 返回后 img 立即失效：脚本把 img 存到全局后再用会得到明确错误。
    invalidateImageUserdata(lua);
    lua_settop(lua, top);
    return ok;
}

bool LuaRuntime::dispatchEvent(const std::string& topic, const std::string& payload,
                               std::string& error) {
    error.clear();
    Impl* impl = m_impl.get();
    if (impl->lua == nullptr || !impl->active) {
        return true;
    }
    lua_State* lua = impl->lua;
    // 先快照匹配的 handler：回调里可能 host.off 改 handlers，不能在遍历时引用迭代器。
    std::vector<std::pair<std::string, int>> matched;
    for (const Impl::Handler& handler : impl->handlers) {
        if (topicMatches(handler.topic, topic)) {
            matched.emplace_back(handler.topic, handler.ref);
        }
    }
    for (const auto& [pattern, ref] : matched) {
        (void)pattern;
        lua_rawgeti(lua, LUA_REGISTRYINDEX, ref);
        if (!lua_isfunction(lua, -1)) {
            lua_pop(lua, 1);  // 已被 host.off 撤掉的 handler：引用已释放，跳过
            continue;
        }
        if (payload.empty()) {
            lua_pushnil(lua);
        } else {
            lua_pushlstring(lua, payload.data(), payload.size());
        }
        if (!impl->pcall(1, 0, error)) {
            return false;
        }
    }
    return true;
}

bool LuaRuntime::runDueTimers(std::int64_t nowMs, std::string& error) {
    error.clear();
    Impl* impl = m_impl.get();
    if (impl->lua == nullptr || !impl->active) {
        return true;
    }
    lua_State* lua = impl->lua;
    // 按到期时间排序处理；回调里可能新增/取消 timer，所以每次处理前重新查 map。
    std::vector<std::pair<std::int64_t, int>> due;
    for (const auto& [id, timer] : impl->timers) {
        if (timer.nextDueMs <= nowMs) {
            due.emplace_back(timer.nextDueMs, id);
        }
    }
    std::sort(due.begin(), due.end());
    for (const auto& [dueMs, id] : due) {
        (void)dueMs;
        auto it = impl->timers.find(id);
        if (it == impl->timers.end()) {
            continue;  // 被前面的回调取消了
        }
        lua_rawgeti(lua, LUA_REGISTRYINDEX, it->second.ref);
        if (!lua_isfunction(lua, -1)) {
            lua_pop(lua, 1);
            impl->timers.erase(it);
            continue;
        }
        if (!impl->pcall(0, 0, error)) {
            impl->timers.erase(it);
            return false;
        }
        it = impl->timers.find(id);  // 回调里可能 host.timer.cancel 了自己
        if (it == impl->timers.end()) {
            continue;
        }
        if (!it->second.repeat) {
            luaL_unref(lua, LUA_REGISTRYINDEX, it->second.ref);
            impl->timers.erase(it);
            continue;
        }
        // 固定间隔：以原到期时间为基准推进，避免回调执行时间造成漂移；
        // 落后太多（宿主卡过）就原地对齐，不补跑已经错过的那些轮次。
        it->second.nextDueMs += it->second.intervalMs;
        if (it->second.nextDueMs <= nowMs) {
            it->second.nextDueMs = nowMs + it->second.intervalMs;
        }
    }
    return true;
}

std::int64_t LuaRuntime::nextTimerDueMs() const {
    if (m_impl == nullptr || !m_impl->active || m_impl->timers.empty()) {
        return -1;
    }
    std::int64_t earliest = -1;
    for (const auto& [id, timer] : m_impl->timers) {
        (void)id;
        if (earliest < 0 || timer.nextDueMs < earliest) {
            earliest = timer.nextDueMs;
        }
    }
    return earliest;
}

bool LuaRuntime::hasProcess() const { return m_impl != nullptr && m_impl->hasProcessFlag; }

bool LuaRuntime::isActive() const { return m_impl != nullptr && m_impl->active; }

const std::string& LuaRuntime::scriptId() const { return m_impl->scriptId; }

}  // namespace script_host
