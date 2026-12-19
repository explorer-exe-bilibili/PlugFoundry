#pragma once

// ============================================================================
//  settings_window_impl.h —— 内部头：SettingsWindow 的 PIMPL 与窗口内部类型
//
//  **不是插件对外接口**：只有本插件的 .cpp 包含它。窗口层基于 GLFW，跨平台；
//  GLFW 只以 `struct GLFWwindow;` 前置声明出现在这里，本头不拖 <GLFW/glfw3.h>，
//  更不含任何平台头。公共头 settings_window.h 不包含任何平台类型。
//
//  ImGui 是跨平台库（不是平台头），这里为了保存"未缩放的默认样式" include 了
//  imgui.h；它本来就通过 settings_panel_impl.h 进入本插件的内部头（同一依赖）。
//
//  定义按职责拆成四个 .cpp：
//    settings_window.cpp   —— 生命周期 / 窗口线程 / GLFW 事件循环 / 事件队列
//    settings_graphics.cpp —— GLFW 窗口 + ImGui 后端 + 字体与 DPI + 每帧渲染
//    settings_geometry.cpp —— 窗口几何持久化与屏幕内 clamp
//    settings_icon.cpp     —— Windows 窗口图标（与托盘同源；独立成类 SettingsIcon）
//  原生文件对话框在 settings_dialog.cpp（不依赖窗口句柄，单独一个内部模块）。
// ============================================================================

#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>

#include "imgui.h"

#include "plugin_api.h"
#include "settings_panel.h"
#include "settings_window.h"

struct GLFWwindow;  // 前置声明：内部头不拖 GLFW/GL 头文件

namespace shot {

class I18n;  // 前置声明：多语言对象只在 .cpp 里构造/销毁，内部头不拖 nlohmann-json

}  // namespace shot

namespace settings_ui {

class SettingsIcon;  // 前置声明：图标模块的头只被 settings_window.cpp / settings_icon.cpp 包含

/** @brief 窗口默认宽度（逻辑像素）。 */
inline constexpr int kDefaultWindowWidth = 760;

/** @brief 窗口默认高度（逻辑像素）。 */
inline constexpr int kDefaultWindowHeight = 620;

/** @brief 窗口允许缩到的最小宽度。 */
inline constexpr int kMinimumWindowWidth = 560;

/** @brief 窗口允许缩到的最小高度。 */
inline constexpr int kMinimumWindowHeight = 420;

/** @brief 主题强调色的默认值：core/theme_color 缺失、非法或读不到时回退到它（与宿主一致）。 */
inline constexpr char kDefaultThemeColorHex[] = "#4C9AFF";

/** @brief 队列里的一个事件：主题名 + 负载字节（总线负载在上限 64 KiB 以内）。 */
struct QueuedEvent {
    std::string name;
    std::string payload;
};

/** @brief 窗口几何（屏幕坐标，单位像素；GLFW 的"窗口位置/大小"指客户区）。 */
struct WindowGeometry {
    int x = 0;
    int y = 0;
    int width = kDefaultWindowWidth;
    int height = kDefaultWindowHeight;
};

/**
 * @brief SettingsWindow 的实现：GLFW 窗口、事件队列、线程握手全在这里。
 *
 * 声明集中在这个结构里，定义按职责分散到多个 .cpp（STYLE.md §6.7）。
 */
struct SettingsWindow::Impl {
    // ---- start() / stop() 跨线程共享的状态（mutex 保护） ----
    std::thread thread;
    std::mutex mutex;
    std::queue<QueuedEvent> queue;
    bool acceptingEvents = false;  // start 成功拉起线程后为 true；stop 一开始就置 false
    bool glfwInitialized = false;  // 任意线程据此判断能否 glfwPostEmptyEvent 唤醒
    bool quitRequested = false;    // stop()/host.shutdown 要求事件循环退出

    // ---- 主题强调色快照（主线程读宿主配置写、UI 线程消费） ----
    // 宿主配置服务底层读的是 core::Config：它没有锁、只在宿主 main 线程被 lists.update /
    // lists.commit 改动，所以 UI 线程不能直接调 shot::Config 读 core/theme_color。主线程在
    // start() 与事件总线回调里把当前值存成快照（mutex 保护），UI 线程只消费这份副本。
    std::string requestedThemeColor = kDefaultThemeColorHex;
    bool themeColorRequested = false;  // 主线程置位；UI 线程取走后清零

    // ---- start() 与 UI 线程之间的"窗口 + ImGui 就绪了没有"握手 ----
    std::mutex readyMutex;
    std::condition_variable readyCv;
    bool ready = false;
    bool failed = false;

    const ShotHostServices* host = nullptr;
    bool busSubscribed = false;

    // 多语言解析器：start() 里构造并发布语言表，stop() 在窗口线程 join 之后销毁。
    // 用 unique_ptr 是因为 shot::I18n 不可拷贝/移动；前置声明让本头不拖 nlohmann-json。
    std::unique_ptr<shot::I18n> i18n;

    SettingsPanel panel;

    // ---- 以下只在 UI 线程（GLFW 的主线程）上访问 ----
    GLFWwindow* window = nullptr;
    // Windows 窗口图标（来源与托盘一致：tray.main/icon → IDI_ICON1 → IDI_APPLICATION）。
    // 只在 UI 线程使用；建窗后创建，窗口销毁后 release/reset（见 settings_icon.cpp）。
    std::unique_ptr<SettingsIcon> icon;
    bool imguiInitialized = false;
    bool visible = false;
    bool escHideRequested = false;  // 键盘回调只置位，隐藏动作在事件循环里做

    // ---- DPI 缩放（settings_graphics.cpp） ----
    // 1.92 的 ScaleAllSizes 是乘法（还会乘间距/圆角/边框），所以必须保留一份
    // "未缩放的默认样式"当基线：跨屏 DPI 变化时从基线重新放一次，不能在上一次
    // 结果上继续放大。FontScaleMain 是 1.92 的全局字号缩放（字体按需动态烘焙）。
    ImGuiStyle baseStyle;       // 未缩放的默认样式（CreateContext 之后、缩放之前）
    float contentScale = 1.0f;  // 已经应用到 style 的 content scale
    bool dpiScaleDirty = false; // content scale 回调置位；下一帧 / 下次显示时重建
    // 已经应用到本窗口 ImGui 上下文的主题色（规范化大写 #RRGGBB）；只在 UI 线程访问。
    std::string appliedThemeColor;

    // ---- 生命周期与事件循环（settings_window.cpp） ----
    ~Impl();  // 定义在 .cpp：unique_ptr<shot::I18n> 析构需要完整的 shot::I18n
    void run();
    void messageLoop();
    void drainEvents();
    void enqueue(const char* name, const char* data, std::uint32_t len);
    bool shouldQuit();
    void requestQuit();  // 任意线程可调：置退出标记并唤醒事件循环
    void showWindow();
    void hideWindow();
    /**
     * @brief 按当前托盘 `icon` 配置刷新窗口图标（只在 UI 线程调用）。
     *
     * 建窗后、打开窗口前与收到 config.applied 后各调一次：插件加载时宿主还没
     * apply_stored，建窗那一刻未必读得到已存配置；来源没变时 SettingsIcon 不会重设图标。
     */
    void refreshWindowIcon();

    // ---- 主题强调色（settings_window.cpp 读宿主 / settings_graphics.cpp 应用） ----
    /**
     * @brief 在宿主 main 线程读取 core/theme_color 并写入共享快照（mutex 保护）。
     *
     * 宿主配置服务底层读的是 core::Config（无锁、只在宿主 main 线程读写），所以只允许在
     * 插件 init 的 start() 与事件总线回调里调用；绝不能在 UI 线程上直接调宿主配置服务。
     */
    void captureHostThemeColor();
    /**
     * @brief UI 线程消费主线程留下的最新主题快照；规范化失败回退默认色，变化才改样式。
     */
    void applyPendingThemeColor();

    /**
     * @brief 按当前界面语言刷新窗口标题（任务栏/窗口管理器中可见）。
     *
     * 窗口创建发生在宿主 init 阶段，那时 i18n_list 还没生成（语言表也刚发布），
     * 所以标题不能只在 createWindow 里算一次；打开窗口前和收到 lists.changed 后各刷新
     * 一次，语言切换后标题才不会停留在启动时的语言。
     */
    void updateWindowTitle();
    bool initGlfw();
    bool createWindow();
    void shutdownGlfw();
    static void onBusEvent(void* user, const char* topic, const void* data, std::uint32_t len);
    static void onGlfwError(int errorCode, const char* description);
    static void onKey(GLFWwindow* window, int key, int scancode, int action, int mods);
    static void onContentScale(GLFWwindow* window, float xScale, float yScale);

    // ---- 多语言（settings_window.cpp 定义；对象为空时安静降级） ----
    /**
     * @brief 查本插件自己的文案。
     * @param[in] key      文案 key（本插件用 settings_ui.*）。
     * @param[in] fallback 查不到时的中文原文；i18n 为空（老宿主 / 构造失败）时直接返回它。
     * @return 当前语言文本；指向语言表节点，跨语言切换后失效。
     */
    const char* tr(const char* key, const char* fallback) const;

    /**
     * @brief 把数据列表里的"文本 key 或字面量"解析成当前语言文本。
     * @param[in] owner     贡献方 id（core 或插件 id）。
     * @param[in] textOrKey key 或字面量。
     * @return 当前语言文本；i18n 为空或查不到时原样返回 textOrKey。
     */
    const char* resolve(const char* owner, const char* textOrKey) const;

    // ---- ImGui / 字体与 DPI / 每帧渲染（settings_graphics.cpp） ----
    bool initImGui();
    void loadFonts();
    void applyContentScale();
    /**
     * @brief 把当前主题色派生出的强调色调色板写入 style（只在 UI 线程、帧外调用）。
     *
     * 只写 CheckMark / SliderGrab / Button* / Header* / Tab* 等交互强调色，不动背景、
     * 普通文字与语义状态色；交互表面以白色正文为前景至少 5:1，任意 #RRGGBB 下都可读。
     */
    void applyThemeColors(ImGuiStyle& style) const;
    void refreshDpiScale();
    float queryContentScale() const;
    void shutdownGraphics();
    bool renderFrame();

    // ---- 窗口几何（settings_geometry.cpp） ----
    void saveGeometry();
    void restoreGeometry();
    static bool parseGeometry(const std::string& text, WindowGeometry& out);
    WindowGeometry clampToVisibleArea(const WindowGeometry& geometry) const;
};

}  // namespace settings_ui
