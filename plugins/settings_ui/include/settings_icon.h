#pragma once

// ============================================================================
//  settings_icon.h —— 内部头：设置窗口的窗口图标（来源解析 / 设置 / 所有权）
//
//  **不是插件对外接口**：只有 settings_window.cpp 与 settings_icon.cpp 包含它。
//  设置窗口的图标要和托盘一致（plugins/tray/src/tray_icon_icon.cpp 的来源优先级）：
//    1. 托盘的 `icon` 配置（宿主配置键 `tray.main/icon`）非空且能加载 → 该 .ico 文件；
//    2. 配置为空 / 文件加载失败（WARN）→ 宿主 exe 的命名资源 `IDI_ICON1`（兼容数字 ID 1）；
//    3. 宿主资源也失败（WARN）→ 系统默认应用图标 `IDI_APPLICATION`。
//
//  句柄归属：宿主 / 系统图标是 LoadIconW 返回的共享资源，绝不能 DestroyIcon；从文件
//  LoadImageW 得到的图标归本对象所有，替换或销毁窗口时必须 DestroyIcon。解析结果把
//  "句柄 / 能否销毁 / 来源"绑在一起，日志与"来源没变就不重设"的比较都只看它。
//
//  只在 Windows 上处理：Win32 窗口图标只属于 Windows；Linux / macOS 沿用 GLFW 的
//  默认窗口图标（桌面主题决定），apply() / release() 是空操作。
//
//  线程：本类没有自己的锁——它只在 UI 线程（GLFW / ImGui 所在线程）上使用，与窗口
//  生命周期一致。config.applied 等宿主事件仍由事件队列切回 UI 线程后才调用 apply()，
//  所有 Win32 调用（LoadImageW / LoadIconW / SendMessageW(WM_SETICON)）都发生在那里。
//
//  Win32 类型（HICON）只出现在 Windows 分支的这个内部头里；公共头
//  settings_window.h 不包含本文件。
// ============================================================================

#include <string>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX  // 防止 <windows.h> 的 min/max 宏把 std::min / std::max 顶掉
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include "plugin_api.h"

struct GLFWwindow;  // 前置声明：调用方传 GLFW 窗口，本头不拖 <GLFW/glfw3.h>

namespace settings_ui {

/**
 * @brief 设置窗口的窗口图标：解析来源、设置 big / small 图标、按所有权释放句柄。
 *
 * 对应托盘的图标逻辑（`plugins/tray/src/tray_icon_icon.cpp`），来源优先级与日志口径
 * 保持一致，避免托盘与设置窗口显示成两个不同的图标。非 Windows 平台什么都不做。
 */
class SettingsIcon {
public:
    /** @brief 构造：还没有设置过图标，也没有任何句柄。 */
    SettingsIcon();
    /** @brief 析构：等价于 release()，释放自有图标句柄（共享图标不会被释放）。 */
    ~SettingsIcon();

    /** @brief 不可拷贝：持有可能由本对象拥有的 HICON。 */
    SettingsIcon(const SettingsIcon&) = delete;
    /** @brief 不可赋值。 */
    SettingsIcon& operator=(const SettingsIcon&) = delete;

    /**
     * @brief 按当前托盘 `icon` 配置解析图标并设置到窗口；来源没变时不重设。
     *
     * 解析顺序：`tray.main/icon` 的 .ico 文件 → 宿主 exe 的 `IDI_ICON1`（兼容数字 ID 1）
     * → 系统默认 `IDI_APPLICATION`。成功后同时设置 `ICON_BIG` 与 `ICON_SMALL`（标题栏、
     * 任务栏、Alt-Tab 显示一致）；失败只 WARN，保留当前图标。
     *
     * @param[in] host   宿主服务表；用于读配置与写日志，可为 nullptr（安静降级）。
     * @param[in] window GLFW 窗口；为 nullptr 时直接返回。必须是已创建的窗口。
     * @note 只允许在 UI 线程调用；非 Windows 平台为空操作。
     */
    void apply(const ShotHostServices* host, GLFWwindow* window);

    /**
     * @brief 释放本对象拥有的图标句柄并清空状态。
     *
     * 共享的宿主 / 系统图标不会被销毁。调用方应保证窗口已经不再使用该图标（通常是
     * 窗口销毁之后）；本函数可重复调用。
     */
    void release();

private:
    /** @brief 一次图标解析的结果：句柄 + 归属（能否销毁）+ 来源，用于日志与"来源没变就不重设"。 */
    struct ResolvedIcon {
#if defined(_WIN32)
        HICON handle = nullptr;     /**< 图标句柄；解析失败时为 nullptr。 */
#endif
        bool owned = false;         /**< true = LoadImageW 从文件加载，归本窗口所有，必须 DestroyIcon。 */
        bool hostResource = false;  /**< true = 宿主 exe 的 IDI_ICON1 资源（共享句柄，不能销毁）。 */
        std::string configPath;     /**< 非空 = 来自 `tray.main/icon` 配置的文件路径。 */
    };

#if defined(_WIN32)
    /**
     * @brief 按来源优先级解析一个图标（Windows；仅在 UI 线程调用）。
     * @param[in]  host 宿主服务表，可为 nullptr（读配置失败按空配置处理，日志安静降级）。
     * @param[out] out  解析结果；失败时为默认值。
     * @return true = 拿到可用句柄；false = 三级来源全部失败（当前图标保持不变）。
     */
    bool resolveIcon(const ShotHostServices* host, ResolvedIcon& out);
#endif

    /**
     * @brief 把解析结果收为当前图标：先释放旧的自有句柄，再记录新句柄与来源。
     * @param[in] resolved 解析成功且已经设置到窗口上的图标。
     */
    void adoptIcon(const ResolvedIcon& resolved);
    /** @brief 只释放当前句柄（若归本对象所有）并清空来源状态。 */
    void releaseIcon();
    /** @brief 当前图标的来源描述（日志用）；还没应用过时返回系统默认描述。 */
    std::string iconSourceDescription() const;

#if defined(_WIN32)
    HICON m_current = nullptr;  /**< 当前窗口图标句柄：文件图标 / 宿主图标 / 系统兜底图标。 */
#endif
    bool m_owned = false;         /**< true = 当前图标由本对象从文件加载，换 / 释放时必须 DestroyIcon。 */
    bool m_hostResource = false;  /**< true = 当前图标是宿主 exe 的 IDI_ICON1 资源（共享句柄）。 */
    std::string m_configPath;     /**< 非空 = 当前图标来自 `tray.main/icon` 配置的 .ico 路径。 */
};

}  // namespace settings_ui
