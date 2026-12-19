// settings_icon —— 设置窗口的窗口图标：来源优先级与托盘一致，设置 big / small 图标，
// 并按句柄归属释放资源。
//
// 为什么设置页也要自己设图标：GLFW 创建的 Win32 窗口默认带系统默认图标，用户会在
// 标题栏 / 任务栏 / Alt-Tab 里看到一个通用 exe 图标，和托盘里的应用图标对不上。
// 图标来源与托盘（plugins/tray/src/tray_icon_icon.cpp）保持同一套优先级，每步失败都
// WARN 后逐级回退：
//   1. 托盘的 `icon` 配置（宿主配置键 `tray.main/icon`，UTF-8 路径）非空 → 该 .ico 文件；
//   2. 配置为空 / 文件加载失败 → 宿主 exe 的命名资源 `IDI_ICON1`（兼容数字 ID 1）；
//   3. 宿主资源也失败 → 系统默认应用图标 `IDI_APPLICATION`。
//
// 句柄归属：LoadIconW 返回的宿主 / 系统图标是共享资源，绝不能 DestroyIcon；从文件
// LoadImageW 得到的图标归本对象所有，替换或销毁窗口时必须 DestroyIcon。ResolvedIcon
// 把"句柄 / 能否销毁 / 来源"绑在一起上报，日志与"来源没变就不重设"的比较都只看它。
//
// 所有 Win32 调用只在 UI 线程（GLFW / ImGui 所在线程）执行：apply() 只由
// SettingsWindow::Impl 在 createWindow / showWindow / drainEvents(config.applied) 里调。

#include "settings_icon.h"

#include <string>

#if defined(_WIN32)

#ifndef GLFW_EXPOSE_NATIVE_WIN32
#define GLFW_EXPOSE_NATIVE_WIN32
#endif
#include <GLFW/glfw3.h>
#include <GLFW/glfw3native.h>  // glfwGetWin32Window：拿到标题栏 / 任务栏对应的 HWND

#include "shot_plugin_helpers.h"

namespace settings_ui {
namespace {

// 宿主 exe 的图标资源名：app.rc.in 里 `IDI_ICON1 ICON "PlugFoundry.ico"` 是命名资源。
constexpr wchar_t kHostIconResourceName[] = L"IDI_ICON1";

// 兼容宿主把 rc 写成数字 ID 的遗留写法：`1 ICON "..."`（文件图标 ID 不是 1）。
constexpr int kHostIconResourceId = 1;

// 托盘的 `icon` 配置在宿主配置里的存盘键：宿主把 provider 配置投影成
// `<插件 id>/<配置键>`（document/LISTS.md）；即使托盘插件此刻没加载，这个用户偏好
// 也对设置窗口生效。
constexpr char kTrayIconConfigKey[] = "tray.main/icon";

/**
 * @brief 把 UTF-8 文本转成 UTF-16（宽字符）。
 *
 * 配置值按契约是 UTF-8，而 Win32 的 LoadImageW 需要 UTF-16；不用 LoadImageA：A 版按
 * 系统 ANSI 代码页解释路径，中文 / emoji 路径会直接失败。只在本 TU 用，不属于任何类
 * （STYLE.md §6.7）。
 *
 * @param[in] host 宿主服务表，仅用于失败时写 WARN（可为 nullptr）。
 * @param[in] utf8 待转换文本；空串返回空串。
 * @return 转换结果；转换失败返回空串（调用方按"路径无效"回退）。
 */
std::wstring toWide(const ShotHostServices* host, const std::string& utf8) {
    if (utf8.empty()) {
        return std::wstring();
    }
    const int length =
        MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (length <= 0) {
        shot::Logger(host).warn("settings_ui：图标配置路径 UTF-8 转 UTF-16 失败");
        return std::wstring();
    }
    std::wstring wide(static_cast<std::size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), wide.data(), length);
    return wide;
}

}  // namespace

bool SettingsIcon::resolveIcon(const ShotHostServices* host, ResolvedIcon& out) {
    out = ResolvedIcon{};

    // 1. 托盘的 `icon` 配置非空就先试 .ico 文件；失败只 WARN，继续回退宿主图标。
    const std::string path = shot::Config(host).getString(kTrayIconConfigKey, "");
    if (!path.empty()) {
        const std::wstring wide = toWide(host, path);
        HICON fileIcon = wide.empty()
            ? nullptr
            : static_cast<HICON>(LoadImageW(nullptr, wide.c_str(), IMAGE_ICON, 0, 0,
                                            LR_LOADFROMFILE | LR_DEFAULTSIZE));
        if (fileIcon != nullptr) {
            out.handle = fileIcon;
            out.owned = true;
            out.configPath = path;
            return true;
        }
        shot::Logger(host).warn(
            "settings_ui：icon 配置的图标文件加载失败（不存在或不是 .ico），设置窗口回退宿主应用图标；"
            "配置值: " + path);
    }

    // 2. 宿主应用图标：app.rc 里是命名资源 IDI_ICON1；先按名字找，再兼容数字 ID 1。
    //    GetModuleHandleW(nullptr) 是宿主 exe 模块，不是本插件 DLL。
    const HINSTANCE hostModule = GetModuleHandleW(nullptr);
    HICON hostIcon = LoadIconW(hostModule, kHostIconResourceName);
    if (hostIcon == nullptr) {
        hostIcon = LoadIconW(hostModule, MAKEINTRESOURCEW(kHostIconResourceId));
    }
    if (hostIcon != nullptr) {
        out.handle = hostIcon;
        out.hostResource = true;
        return true;
    }
    shot::Logger(host).warn("settings_ui：加载宿主应用图标失败（IDI_ICON1），设置窗口回退系统默认图标");

    // 3. 系统默认图标兜底：连它都拿不到就只能保留窗口当前的图标。
    out.handle = LoadIconW(nullptr, reinterpret_cast<LPCWSTR>(IDI_APPLICATION));
    if (out.handle == nullptr) {
        shot::Logger(host).warn("settings_ui：加载系统默认图标失败，设置窗口图标不可用");
        return false;
    }
    return true;
}

void SettingsIcon::apply(const ShotHostServices* host, GLFWwindow* window) {
    if (window == nullptr) {
        return;
    }
    ResolvedIcon resolved;
    if (!resolveIcon(host, resolved)) {
        return;  // 三级来源全部失败：保留当前图标，别把窗口图标弄没
    }

    // 来源没变就不碰窗口：config.applied 可能因为别的插件的配置触发，而且每次重设
    // 图标都会让标题栏 / 任务栏闪一下。比较口径与托盘一致：(来源种类, 文件路径)。
    const bool sameSource = (resolved.configPath == m_configPath) &&
                            (resolved.hostResource == m_hostResource) &&
                            (resolved.owned == m_owned);
    if (sameSource && m_current != nullptr) {
        if (resolved.owned) {
            DestroyIcon(resolved.handle);  // 同一文件重复加载出来的句柄要释放
        }
        return;
    }

    const HWND hwnd = glfwGetWin32Window(window);
    if (hwnd == nullptr) {
        shot::Logger(host).warn("settings_ui：取不到 GLFW 窗口的原生句柄，窗口图标未应用");
        if (resolved.owned) {
            DestroyIcon(resolved.handle);  // 没设到窗口上：刚加载的文件图标不能泄漏
        }
        return;
    }

    // 同时设置 big / small：标题栏用 small，任务栏与 Alt-Tab 用 big；只设一个会有
    // 一处退回系统默认图标。用 SendMessageW 在同一 UI 线程上同步改窗口属性。
    SendMessageW(hwnd, WM_SETICON, static_cast<WPARAM>(ICON_BIG),
                 reinterpret_cast<LPARAM>(resolved.handle));
    SendMessageW(hwnd, WM_SETICON, static_cast<WPARAM>(ICON_SMALL),
                 reinterpret_cast<LPARAM>(resolved.handle));

    const bool firstApply = (m_current == nullptr);
    adoptIcon(resolved);
    if (firstApply) {
        shot::Logger(host).info("settings_ui：设置窗口图标已应用（来源 " +
                                iconSourceDescription() + "）");
    } else {
        shot::Logger(host).info("settings_ui：设置窗口图标已切换为 " + iconSourceDescription());
    }
}

}  // namespace settings_ui

#else  // 非 Windows

namespace settings_ui {

void SettingsIcon::apply(const ShotHostServices* /*host*/, GLFWwindow* /*window*/) {
    // 非 Windows 平台没有 Win32 图标资源：GLFW 用桌面环境的默认窗口图标（Linux 主题 /
    // macOS 应用图标）。`tray.main/icon` 是 Windows 专用的 .ico 配置，这里不处理。
}

}  // namespace settings_ui

#endif  // defined(_WIN32)

namespace settings_ui {

SettingsIcon::SettingsIcon() = default;

SettingsIcon::~SettingsIcon() {
    release();
}

void SettingsIcon::release() {
    releaseIcon();
}

std::string SettingsIcon::iconSourceDescription() const {
    if (m_owned) {
        return "文件 " + m_configPath;
    }
    if (m_hostResource) {
        return "宿主应用图标(IDI_ICON1)";
    }
    return "系统默认图标(IDI_APPLICATION)";
}

void SettingsIcon::releaseIcon() {
#if defined(_WIN32)
    if (m_owned && m_current != nullptr) {
        // 只有 LoadImageW 从文件加载的图标归本窗口所有；销毁共享图标会连累托盘 / 其它
        // 使用同一资源的窗口，所以必须看 m_owned 而不是看句柄非空。
        DestroyIcon(m_current);
    }
    m_current = nullptr;
#endif
    m_owned = false;
    m_hostResource = false;
    m_configPath.clear();
}

void SettingsIcon::adoptIcon(const ResolvedIcon& resolved) {
    releaseIcon();
#if defined(_WIN32)
    m_current = resolved.handle;
#endif
    m_owned = resolved.owned;
    m_hostResource = resolved.hostResource;
    m_configPath = resolved.configPath;
}

}  // namespace settings_ui
