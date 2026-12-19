# settings_ui —— 设置窗口插件（`shot.ui_provider`）

无主窗口架构下的设置页：窗口、OpenGL 上下文和 ImGui 全部由插件自己创建和管理，
宿主只调 `init` / `deinit` / `post_to_plugin`，既不知道插件开了几个线程，也拿不到窗口句柄。
配置项来自宿主列表服务 `shot.host.plugin_lists` 的 `config_list` JSON 快照，插件启停来自
`shot.host.plugin_registry`，脚本子项来自 `script.host` 贡献的 `plugin_children_list`；
「常规」页顶部的「软件更新」状态来自 `auto_update.main` 贡献的只读 `update_status_list` 快照；
写值与提交是事件（`lists.update` / `lists.commit`），脚本启停/重载也是事件
（`plugin_children.set_enabled` / `script_host.reload`），更新检查/下载/安装同样只发布事件
（`update.check` / `update.action`），本插件**不直接调用任何其它插件**
——所有读写都由宿主转调（契约与线程模型见
`document/LISTS.md`、`document/SETTINGS.md`、`document/EVENT_BUS.md`）。

窗口层用 **GLFW**（跨平台：Windows / Linux / macOS 同一套代码），渲染用
**ImGui + OpenGL3**，PATH 配置项的「浏览…」用 **nativefiledialog-extended**。

## 1. 目录

```
plugins/settings_ui/
├── CMakeLists.txt                  # shot_add_plugin + imgui / glfw3 / nfd / nlohmann-json 依赖
├── metadata.json                   # 插件清单（id settings_ui.main，接口 shot.ui_provider）
├── README.md
├── include/
│   ├── plugin_entry.h              # PluginEntry / PluginInstance / state_of（插件样板）
│   ├── settings_window.h           # SettingsWindow 公共接口（PIMPL，不含平台/图形库类型）
│   ├── settings_panel.h            # SettingsPanel 公共接口（PIMPL，不含模型细节）
│   ├── settings_window_impl.h      # 内部头：SettingsWindow::Impl 与窗口内部类型
│   ├── settings_panel_impl.h       # 内部头：SettingsPanel::Impl 与设置页模型
│   ├── settings_icon.h             # 内部头：Windows 窗口图标（来源 / 所有权 / 刷新，与托盘同源）
│   └── settings_dialog.h           # 内部头：原生文件/目录对话框（NFD）封装
└── src/
    ├── plugin_entry.cpp            # 唯一导出符号 shot_module_entry + kEntries + ABI 胶水
    ├── settings_window.cpp         # 生命周期 / GLFW 窗口 / 事件循环 / 事件队列 / 显示隐藏 / 主题色主线程快照
    ├── settings_graphics.cpp       # ImGui 后端 + 字体/DPI + 主题强调色派生 + 每帧渲染
    ├── settings_geometry.cpp       # 窗口几何持久化 + 屏幕内 clamp
    ├── settings_icon.cpp           # Windows 窗口图标来源与刷新（与托盘同源；非 Windows 空操作）
    ├── settings_dialog.cpp         # nativefiledialog-extended 的封装与降级
    ├── settings_panel.cpp          # SettingsPanel 公共接口转发 + render() 顶层框架
    ├── settings_model.cpp          # config_list 解析 + 插件清单合并 + 插件页分组树/脚本子组 + plugin_children_list 解析 + 模型刷新
    ├── settings_form.cpp           # 操作条 + 配置节 + 7 种 kind 的控件渲染
    ├── settings_config_groups.cpp  # 配置项两列表格外壳 + 脚本运行时配置按脚本分组（组标题 = 脚本名/id）
    ├── settings_hotkey.cpp         # STRING + options="hotkey" 的"按组合键录入"控件（模态弹窗 + suspend/resume）
    ├── settings_color.cpp          # STRING + options="#..." 的颜色控件（预设色块 + 自定义取色弹窗 + hex 输入）
    ├── settings_plugin_table.cpp   # 插件管理页签（pipeline 分组树 + 脚本子组/即时启停 + 被依赖插件的禁用确认弹窗）
    ├── settings_update.cpp         # 「常规」页顶部「软件更新」状态区：update_status_list 解析/渲染 + 空负载事件
    └── settings_apply.cpp          # 应用状态机（lists.update / commit）、取消 / 恢复默认、事件 / 等待超时、脚本即时启停
```

公共头一个类一个（`SettingsWindow` / `SettingsPanel` 各占一个），`*_impl.h`、
`settings_icon.h` 与 `settings_dialog.h` 是**内部头**：只被本插件的 `.cpp` 包含。`.cpp`
按关注点拆分（模型 / 表单 / 配置分组 / 热键录入 / 颜色 / 插件表 / 更新状态区 / 提交、生命周期 / 图形 /
几何 / 窗口图标 / 对话框），每个文件都能一句话说清职责（`STYLE.md` §6.8）。

## 2. 构建

宿主仓库内构建（`shot_add_plugin()` 由根工程提供）：

```bash
cmake -S . -B build/settings_ui -G Ninja -DCMAKE_BUILD_TYPE=Debug
cmake --build build/settings_ui --target settings_ui
```

离线 SDK 独立构建：

```bash
cmake -S plugins/settings_ui -B build -DCMAKE_MODULE_PATH=<SDK>/cmake
cmake --build build
```

产物：`<构建树>/bin/plugins/settings_ui.dll`（仓库内整体构建时是
`build/Windows/bin/plugins/settings_ui.dll`；下面示例用自己的 `build/settings_ui` 构建树）。本插件在宿主
仓库内构建时，根 `CMakeLists.txt` 会通过 `plugins/*/CMakeLists.txt` 的 glob 自动纳入，不需要手改根文件。

依赖（都由 vcpkg 清单模式提供，插件不链接 spdlog）：

| 依赖 | 用途 | 说明 |
| --- | --- | --- |
| `imgui`（glfw / opengl3 binding） | 表单控件与后端 | 静态库，两个后端已编进 `imgui.lib`，只链接 `imgui::imgui` |
| `glfw3` | 窗口 / OpenGL 上下文 / 事件循环 | vcpkg 导出的 CMake 包名是 `glfw3`，target 是 `glfw`；是动态库，运行时与宿主同目录 |
| `nativefiledialog-extended` | PATH 的「浏览…」 | 动态库；vcpkg 包名与它同名，CMake 包名却是 **`nfd`**（target `nfd::nfd`） |
| `nlohmann-json` | 解析 `config_list` / `update_status_list` / `lists.updated` / `plugins.changed` 的 JSON 负载 | header-only，不引入运行库 |
| OpenGL | 渲染 | Windows 链系统 `opengl32`；Linux/macOS 链 `OpenGL::GL` |

**平台支持**：

| 平台 | 状态 |
| --- | --- |
| Windows（MSVC x64） | ✅ 已验证（构建 + 端到端冒烟；**双屏 150% + 100%**：运行中跨屏拖动按新 DPI 重缩放、几何恢复按目标显示器 DPI clamp；窗口图标与托盘同源，见 §3.1） |
| Linux | ✅ 已验证：Ubuntu 24.04（X11）与 Ubuntu 26（Wayland）真机打开设置页、渲染正常，中文显示正常；与 Windows 共用同一套 GLFW + OpenGL3 + NFD 分支，CMake 走 `OpenGL::GL` 分支 |
| macOS | **未验证**：代码走同一套 GLFW + OpenGL3 + NFD 分支，但当前没有 macOS 真机 |

POSIX 上仍需确认的点（都留了代码里的 `// TODO:`）：

- macOS 上 GLFW（Cocoa）要求窗口与事件循环在进程主线程，而本插件的 UI 线程是自建线程；
- macOS 上 NFD（NSOpenPanel）可能同样要求主线程，且主线程调用才最稳；
- Linux 的中文字体路径（Noto CJK / 文泉驿）已在 Ubuntu 24.04（X11）/ Ubuntu 26（Wayland）
  真机验证中文显示正常；其它发行版的字体候选路径仍是常见发行版候选，未逐一验证；
- `glfwGetMonitorWorkarea` 在没有窗口管理器的环境下可能拿不到，代码会退回视频模式分辨率；
- Linux 只验证了单显示器默认缩放；其它 DPI 组合（125% / 200% / 三屏以上）、多屏负 origin 的
  摆放、以及 POSIX 多屏**未实测**：DPI 逻辑按 GLFW content scale / 显示器矩形通用处理
  （不是硬编码 1.5/1.0），Windows 双屏（主屏 150% @0,0 + 副屏 100% @2560,0）下的跨屏拖动与
  副屏越界恢复已验证。

## 3. 生命周期与事件

| 时机 | 插件做什么 |
| --- | --- |
| `init(self, host)` | 订阅 5 个主题（下表全部）；在宿主 main 线程读一次 `core/theme_color` 初始快照（§3.2）；起 UI 线程，`glfwInit` 后建**隐藏**窗口 + GL 上下文 + ImGui，Windows 上同时按与托盘相同的来源设置窗口图标（§3.1）；返回 `0` 时已就绪 |
| `settings.open` | 显示窗口（显示前按当前配置复核窗口图标，§3.1，并重读主题色快照，§3.2）+ 全量刷新模型（含重读 `update_status_list` 的「软件更新」区，§4.7；窗口已显示时只刷新，不重置位置） |
| `config.applied` | 保存完成：结束"保存配置"等待；空闲时重建配置区（保留未应用的本地修改，见 §4）；按与托盘相同的口径重读 `tray.main/icon`，来源变了才切换窗口图标（§3.1）；同时重读主题色快照（§3.2） |
| `lists.changed` | `list == "update_status_list"` 时**只**重读更新状态快照并刷新「软件更新」区，不重建配置区、不碰未应用编辑（§4.7）；其它已知列表按 §6.1 刷新配置区（`config_list` 按 owner+id 合并回未应用修改）/ 插件表 / 脚本树 |
| `lists.updated` | 写值结果：按同 `tag` 匹配本次提交；`ok=false` 的项标红显示 `reason`，然后自动进入 `lists.commit`；收到事件时已刷新主题色快照（§3.2） |
| `plugins.changed` | 整表重新枚举注册表与配置列表（节可能增删），把负载里的 `reason` 显示在对应行，结束"应用中…" |
| 点击「检查更新」/ 条件动作按钮 | 只发布空负载的 `update.check` / `update.action`（经 `shot::EventBus`）：不直接调用 auto_update、不发 `lists.update` / `lists.commit`、不改本地模型；等 auto_update 更新 `update_status_list` 后的 `lists.changed` 回填（§4.7） |
| 点击热键项的「录入…」/ 结束录入 | 发布 `hotkey.suspend` / `hotkey.resume`（空负载）：让 hotkey 插件撤销 / 恢复全局注册，避免录入时按到旧组合键先触发真实动作（见 §4.1） |
| 窗口跨屏拖动 | GLFW `content scale` 回调置脏标记 → 下一帧从默认样式基线重算 `ScaleAllSizes` + `FontScaleMain`（运行中 150% ↔ 100% 自动重缩放，不累积），并按已记住的主题色重放强调色调色板（§3.2）；`settings.open` 恢复几何到另一块屏时也会先按目标屏 DPI 重建，第一帧就是对的 |
| X / Esc | 只隐藏窗口：点 X 清掉 GLFW 的 should-close 标记，Esc 由键盘回调置位后统一 `glfwHideWindow`；线程、窗口、GL 上下文全部保留（正在录入热键时 Esc 先取消录入、正在等待禁用确认时 Esc 先回退确认，见 §4.1 / §4.3） |
| `host.shutdown` / `deinit` | 先退订事件总线，再让事件循环退出并 `join` UI 线程，最后销毁窗口（同时释放文件加载的自有图标句柄）、终止 GLFW |

窗口几何在每次隐藏（以及宿主退出时窗口仍开着）时写进**宿主配置**的
`settings_ui.window`（字符串 `"x,y,w,h"`，GLFW 的**内容区**坐标/大小），下次显示前恢复，
并用 `glfwGetMonitorWorkarea` 做屏幕内 clamp——换分辨率、拔掉副显示器后窗口不会跑到屏幕外。

clamp 的坐标语义与边框处理（实测确认）：GLFW 的窗口位置/尺寸/工作区/边框是**同一坐标
空间**；Windows 上进程被 GLFW 设为 per-monitor DPI aware，所以都是**物理像素**（150%
缩放下 760x620 的内容区外层是 782x676、标题栏 45px）。保存的是内容区，但"完整可见"
要求**外层矩形**落在工作区内，所以 clamp 用 `glfwGetWindowFrameSize` 把标题栏/边框一起
算进去，先夹尺寸、再夹位置（含标题栏与底边）。

事件总线回调只做两件事：拷进队列 + `glfwPostEmptyEvent` 唤醒 UI 线程。事件循环空闲时
隐藏状态阻塞在 `glfwWaitEvents()`、可见状态用 `glfwWaitEventsTimeout(0.016)` 驱动重绘；
所有 GLFW / ImGui 调用都只在插件自己的 UI 线程上发生。

### 3.1 窗口图标（Windows，与托盘同源）

GLFW 创建的 Win32 窗口默认带系统默认图标；设置页在 Windows 上把标题栏 / 任务栏 /
Alt-Tab 的窗口图标设成和托盘相同的来源（实现：`src/settings_icon.cpp`，与
`plugins/tray/src/tray_icon_icon.cpp` 同一套优先级，失败逐级回退、每步留日志）：

1. 托盘的 `icon` 配置（宿主配置键 `tray.main/icon`，UTF-8 路径）非空且能加载 → 该
   `.ico` 文件（`LoadImageW(..., LR_LOADFROMFILE | LR_DEFAULTSIZE)`）；
2. 配置为空或文件加载失败（中文 WARN 后回退）→ 宿主 exe 的命名资源 `IDI_ICON1`
   （`LoadIconW(GetModuleHandleW(nullptr), L"IDI_ICON1")`，拿不到再兼容数字资源 ID `1`）；
3. 宿主资源也拿不到（WARN）→ 系统默认应用图标 `IDI_APPLICATION`。

- **设置与刷新时机**：窗口创建后立刻应用一次；`settings.open` 显示窗口前再按当前配置
  复核一次（插件加载时宿主可能还没 `apply_stored`，已存的自定义图标那时还读不到）；
  收到 `config.applied` 后在 UI 线程重读配置。`SettingsIcon` 按（来源种类、文件路径）
  比较，来源没变就不碰窗口——`config.applied` 可能由别的插件触发，而且重设图标会让
  标题栏 / 任务栏闪一下。
- **big / small**：同一个解析结果同时 `WM_SETICON` 到 `ICON_BIG` 与 `ICON_SMALL`
  （用 `glfwGetWin32Window` 取 HWND），标题栏、任务栏、Alt-Tab 的图标保持一致。
- **句柄所有权**：`LoadIconW` 返回的宿主 / 系统图标是共享资源，**绝不 `DestroyIcon`**；
  从文件 `LoadImageW` 得到的图标归设置窗口所有（`m_owned`），来源切换、窗口销毁
  （`shutdownGlfw`）或插件停止时必须 `DestroyIcon`；同一来源重复解析出来的文件句柄
  也当场释放。所有 Win32 调用只在 UI 线程（GLFW / ImGui 所在线程）执行，事件回调
  只入队、不碰图标。
- **非 Windows**：不设置窗口图标，沿用 GLFW / 桌面主题的默认窗口图标；
  `tray.main/icon` 是 Windows 专用的 `.ico` 配置，Linux / macOS 上忽略（`SettingsIcon::apply`
  空操作，不需要也不尝试加载 `.ico`）。

### 3.2 主题强调色（`core/theme_color`）

设置页的交互强调色跟随宿主配置 `core/theme_color`（合法值 `#RRGGBB`，宿主会规范成大写；
默认 `#4C9AFF`），不再固定使用 ImGui 默认蓝。读取在 `src/settings_window.cpp` 的
`captureHostThemeColor()`，规范化 / 调色板派生 / 写入在 `src/settings_graphics.cpp` 的
`applyPendingThemeColor()` / `applyThemeColors()`；只改本插件自己 `ImGui::CreateContext()`
出来的当前上下文的 `ImGuiStyle::Colors`，不调用 `StyleColors*`，不影响其它窗口。

**生效时机**：

- 插件 `init` → `start()` 在宿主 main 线程先读一次快照（隐藏窗口建好时就带主题色）；
  `settings.open` 到达时再读一次，所以关窗再打开、或窗口隐藏期间配置被别处改过都会跟上；
- 用户在设置页改主题色并点「应用」：宿主接受 `lists.update` 后（`lists.updated` 回调时
  `core/theme_color` 已是新值）下一次 `drainEvents` 就换强调色，不必等重开设置页；
  `config.applied`（落盘确认）以及 `lists.changed` / `plugins.changed` 到达时也会重读快照
  （同一轮事件先在帧外写样式，再派发面板事件）。写入被拒绝 / 落盘失败但值已被宿主接受时，
  强调色跟宿主运行期已生效的值一致，与 region_selector / long_capture 读到的配置同源；
- 取消修改、或点「恢复全部默认」但还没点「应用」：只改本地编辑缓冲，强调色仍与宿主**已生效**
  的配置一致；让宿主接受恢复默认的值（`#4C9AFF`）后强调色切回默认蓝；
- 跨屏 DPI 变化 / `showWindow()` 里的 `refreshDpiScale()`：`applyContentScale()` 从
  `baseStyle` 重建样式（这一步会把颜色还原成默认蓝）后，再按已记住的 `appliedThemeColor`
  重放整个主题调色板，所以 DPI 重建不丢主题色；
- 首帧前、`initImGui` / `drainEvents` / `renderFrame` 里的样式写入都在 UI 线程、`NewFrame`
  之前（帧外）完成。

**读取、回退与线程模型**：

- `core/theme_color` 缺失、宿主没有配置服务（老宿主）→ `#4C9AFF`；不是严格的 `#RRGGBB`
  （如旧配置里的 `red` / `#12345` / `#8E8E93AA`）→ 同样回退 `#4C9AFF`；大小写不敏感，
  统一规范成大写后比较。设置页的颜色控件仍按 `config_list` 的已生效值显示（§4.2）。
- 宿主 `shot.host.config` 底层读的是 `core::Config`：它**没有锁、只在宿主 main 线程**被
  `lists.update` / `lists.commit` 改动，所以不能在 UI 线程直接调 `shot::Config` 读主题色。
  `start()` 与事件总线回调都在宿主 main 线程：在那里读宿主配置并存入 `Impl` 的共享快照
  （`mutex` 保护），UI 线程只消费这份字符串副本，绝不直接调宿主配置服务。（`settings_icon.cpp`
  的图标配置读取是既有路径，未在本次主题色改动内。）

**调色板派生（所有 6 个预设与任意 `#RRGGBB` 下可读）**：只改交互强调相关角色，窗口 / 弹出层 /
输入框底色的常态、普通文字、表格行与语义状态色（`kToneSuccess` / `kToneWarning` /
`kToneError` / `kToneNormal`，用于状态条、错误提示、更新状态语气色）保持不变：

| 角色 | 派生方式 |
| --- | --- |
| 指示 / 前景强调：`CheckMark`、`SliderGrab` / `SliderGrabActive`（激活再提亮 18%）、`InputTextCursor`、`NavCursor`、`TextLink`、`SeparatorActive`、`TabSelectedOverline` / `TabDimmedSelectedOverline` | 用主题原色；若对深色窗口与默认输入底色的对比度不足 4.5:1（如纯黑 `#000000`），朝白色提亮到刚好达标，避免深色主题上看不见。`SeparatorHovered`（α 0.85）、`ResizeGrip` / `ResizeGripHovered`（α 0.32 / 0.80）/ `ResizeGripActive` 用同一前景色加不同透明度 |
| 交互表面：`Button` / `ButtonHovered` / `ButtonActive`、`Header` / `HeaderHovered` / `HeaderActive`、`Tab` / `TabHovered` / `TabSelected` / `TabDimmed` / `TabDimmedSelected`、`TableHeaderBg`、`CheckboxSelectedBg`、`FrameBgHovered` / `FrameBgActive`、`TextSelectedBg` | **深色中性底 + 主题色薄染（不透明）**：常态 / 悬停 / 激活逐级加大混色比例，亮色（如 `#FF9F0A`、`#34C759`、纯白）自动收回混色，保证**白色正文对任一交互表面 ≥ 5:1**（WCAG AA 4.5:1 之上留 8 位量化余量），不会白字白底；很暗的主题色（如 `#000000`）下中性底仍让按钮 / 表头 / 页签有可见轮廓；主题色勾选线对 `CheckboxSelectedBg` / `FrameBgHovered` / `FrameBgActive` 以及滑块 / 光标对默认输入底色保持清晰（实测抽样均 ≥ 3.6:1）。`TextSelectedBg` 用不透明深色薄染，选中文本的白字仍可读 |

未列出的角色（`WindowBg` / `PopupBg` / `FrameBg` / `Text` / `TextDisabled` / `Border` / 表体行等）
不改；`kTone*` 常量未动。`Tab` / `TabDimmed` 只带很轻的主题倾向，`TabSelected` / `TabHovered`
以及失焦时的 `TabDimmedSelected` 都覆盖，窗口失焦后选中页签不会变回默认蓝。

## 4. 表单与编辑模型

顶部固定操作条（`应用` / `取消` / `恢复全部默认` / 状态文本），下面用 `BeginTabBar`
分「常规 / 插件」两个页签（`document/SETTINGS.md` §6）：

- 「常规」：按提供者分 `CollapsingHeader` 的滚动内容，宿主 `core` 固定在最前；
  滚动区最上方（配置节之前）在宿主提供了合法 `update_status_list` 快照时先显示「软件更新」
  区块（§4.7），没有合法快照时不占任何布局；
  脚本运行时（`role == "script_host"`）的配置节再**按脚本分组**（组标题 = 脚本名 + 灰字 id，
  见 §4.6），其它提供者仍是一节一张表；
- 「插件」：按作用域分组的插件树（pipeline → 能力小节 → 提供者 + 最后的「公共插件」），
  组头可展开/折叠（默认展开），名称下方用 `TextWrapped` 显示描述，行高由 ImGui 按
  描述换行后的高度自动撑开；`script.host` 的脚本子项以「脚本插件（script.host）」子组
  挂在对应小节/组/公共区末尾（勾选即时生效）。分组规则、共享显示、脚本子组与平铺回落
  见 §4.4 / §4.5。

| `SHOT_CONFIG_KIND_*` | 控件 | 值格式 |
| --- | --- | --- |
| `BOOL` | Checkbox | `"1"` / `"0"` |
| `INT` / `FLOAT` | Slider + Input（用 `min/max/step`，越界 clamp，非法输入回退） | 十进制字符串 |
| `ENUM` | Combo（`options` 按 `\|` 切；显示名 `resolve(owner, 候选值)`） | 选项 key（原样存回） |
| `STRING` | InputText；`options` 是 `"hotkey"` 时换成"当前组合键 + 录入…"（见 §4.1） | 原样 / 规范化组合键 |
| `STRING` + `options` 以 `#` 开头 | 颜色控件：预设色块 + `自定义…` 取色弹窗 + `#RRGGBB` 输入框（见 §4.2） | 统一存大写 `#RRGGBB` |
| `COLOR` | ColorEdit4 + hex 输入 | 统一存 `#RRGGBBAA`，读取兼容 `#RRGGBB` / `R,G,B,A` |
| `PATH` | InputText + `浏览…`（nativefiledialog-extended） | 原样 |
| 未知 kind | 灰色"不支持的配置类型"，不崩 | —— |

`PATH` 的「浏览…」：描述符 `options` 写 `"directory"`（或 `"dir"` / `"folder"`）时弹
"选择文件夹"，写 `"file"` 时弹"打开文件"；两者都没写时按当前值推断——当前值指向**已存在
的目录**就弹"选择文件夹"，否则弹"打开文件"
（与旧版"只选文件"一致，目录是额外支持）；描述符里没有文件/目录类型信息，只能按现状判断。
对话框库不可用（如 Linux 缺 GTK/portal）时，在配置项下方显示原因并**降级为手输路径**。

每项都有 `label` + 悬停 tooltip（含配置键）+ `恢复默认` 小按钮。编辑采用**本地副本 +
应用/取消**（`document/SETTINGS.md` §4、`document/LISTS.md`）：

1. 打开时把值读进本地缓冲，拖滑块只改缓冲（不会每帧写宿主打断插件）；
2. 点「应用」：脏配置项打包发布 `lists.update`（带本插件自增 `tag`），等**同 tag** 的
   `lists.updated`；操作条显示「应用中…（写入配置）」；
3. 逐项结果：`ok=false` 的项标红「写入失败：reason」并**保留脏标记**，其余项以提交值
   为新基线；然后自动发布 `lists.commit`（同 tag），等 `config.applied` 确认落盘
   （保存失败时宿主回同 tag 的 `lists.updated` + `error`）；两个等待都有 5 秒超时兜底；
4. 配置阶段结束后再登记插件启停（`shot.host.plugin_registry` 不变）：有变更时进入
   「应用中…（等待宿主完成插件启停）」，等 `plugins.changed` 到达后刷新并结束等待
   （5 秒超时兜底）；
5. 点「取消」丢弃全部未应用修改；「恢复全部默认」只把值改回 `default`，仍要点「应用」。

插件管理表列：启用复选框 / 插件名(id) + 描述 / 版本 / 状态（已加载、已禁用、加载失败：
原因）。名称按 `display(插件id,"plugin.name")` 解析，没译文时回退 metadata 名；描述按
`display(插件id,"plugin.description")` 解析，回退宿主生成的 `plugin_list` 里的
metadata description（`document/LISTS.md` §5.6）；`plugin_list` 读不到时只显示注册表
快照里的 id/name/version/state，不显示描述。**原生插件**的勾选只改本地 pending，应用时才
`set_enabled`；**脚本子项**的勾选即时生效（见 §4.5），两种行的视觉与状态列规则一致；
入口插件（`settings_ui.main` 自己）的复选框置灰——禁用入口插件等于把当前设置页一起卸载，
`document/SETTINGS.md` §3.1 明确这一行由设置页负责置灰，宿主不加特判。勾掉一个有**已加载
子插件**的插件（`plugin_list` 条目的 `dependents` 非空）会先弹确认框，见 §4.3。

**窄窗口文本（760x620@150%）**：名称(id)、状态 + 脚本计数、版本、阶段数与失败原因放不进
列宽时统一做**省略号截断 + 悬停 tooltip 显示全文**（只在真的截断时才弹 tooltip），
不再让中文/括号被列边界硬裁成半个字；描述与失败原因仍是 `TextWrapped`，但最多显示 3 / 2
行（超出部分省略号收尾、tooltip 给全文），长描述不会把行高撑爆。宽窗口（1500x1400）下
列宽足够、不触发截断，观感与改造前一致；列宽仍是两个 Stretch 列（`2.3 : 1.9`），
**不引入横向滚动条**。

### 4.1 热键组合录入（`options == "hotkey"`）

`kind == STRING` 且描述符 `options` 为 `"hotkey"`（大小写不敏感）的配置项（目前是 hotkey
插件按 `hotkey_list` 动态生成的 `capture` / `region` / `settings` 等条目，存盘键
`hotkey.main/<id>`）不再显示文本框，而是：

1. 行内显示当前组合键（空值显示「（未设置）」）+「录入…」按钮；
2. 点按钮弹一个**模态窗**独占键盘（鼠标与键盘导航都被挡在弹窗外，其它控件不响应），
   提示按 `[Ctrl+][Alt+][Shift+][Win+]<A-Z|0-9|F1..F12|PrintScreen>`；
3. 按下合法组合后写成**规范化文本**（修饰键固定顺序 `Ctrl+Alt+Shift+Win`；小键盘数字按
   `0-9` 算）写回 `item.value`，仍然要点「应用」才提交（走 §4 的脏标记 / 基线流程）；
4. Esc 取消（值不变）；Backspace / Delete 清空，存空串——语义是"这个动作不设热键"：
   hotkey 插件解析时按"热键为空"warn 跳过该项，不报错、也不让插件失败；
5. 录入期间发布 `hotkey.suspend`、结束/取消时发布 `hotkey.resume`，让 hotkey 插件撤掉 /
   恢复全局注册，避免按下旧组合键触发真实动作；hotkey 插件未加载或宿主没有事件总线时
   安静降级（录入照常可用，只是不能避免触发已注册热键，日志记 WARN）；
6. 录入中关窗 / 隐藏 / 宿主退出：窗口层取消录入并补发 `hotkey.resume`（`resume` 幂等；
   漏发会让热键永久停在暂停状态）。

边界：**没有修饰键的裸键允许录入**（`F9`、裸字母都合法，语法归 hotkey 插件），但会拦截
正常输入，控件下方用提示行说明（用户配置责任，不擅自改）。**旧配置里的非法值原样显示、
设置页不做语法校验**——解析器只有 hotkey 插件一份（`hotkey_binding.h`），再写一份会漂移；
注册时非法值只 warn 跳过。`F1..F12`、`PrintScreen` 支持；`F13+`、方向键、空格等不在语法范围内，弹窗里
提示"不支持的按键"并继续等待。Windows 11 默认把**裸按 PrintScreen** 交给系统截图工具
（带修饰键的组合不受影响）：录入裸 PrintScreen 后按了没反应时，请关闭系统的
「设置 → 辅助功能 → 键盘 → 使用 Print Screen 键打开截图工具」。

### 4.2 颜色控件（`options` 以 `#` 开头）

`kind == STRING` 且描述符 `options` 以 `#` 开头的配置项（目前是宿主设置里的
`core/theme_color`）不再显示文本框，而是：

1. 一行预设色块：`options` 按 `|` 切分（例如
   `#4C9AFF|#34C759|#FF9F0A|#FF453A|#BF5AF2|#8E8E93`），只保留合法的 `#RRGGBB`；
   点击色块即选中，与当前值相同的色块画外边框 + 勾选标记；
2. 「自定义…」按钮打开非模态取色窗（ImGui `ColorPicker3`，不透明度固定 1），
   拖动时把颜色**实时写回本地编辑缓冲**，配置行与十六进制输入框同步预览；
   「确定」/ 点窗外保留预览，「取消」回滚到打开弹窗时的值；
3. 旁边的十六进制输入框只认 `#RRGGBB`（大小写不敏感）：输入暂时非法时**不提交、
   不标红**，缓冲保留原文让用户继续编辑；输入合法的瞬间把 `item.value` 规范化成
   大写 `#RRGGBB`。

所有改动只写本地 `ConfigItem`，仍然要点「应用」才走 §4 的 `lists.update` /
`lists.commit`，不绕过现有提交路径。主题强调色（§3.2）同样遵守这条边界：点色块、取色器
实时预览、输入合法 hex、「恢复默认」都只改本地缓冲，强调色仍显示宿主已生效配置对应的颜色；
宿主接受新值后强调色随之切换，点「取消」后下一次显示仍与已生效配置一致。

边界：这是**设置页解释 `options`** 的又一种语义（与 `"hotkey"`、PATH 的
`"directory"` 同一套约定），不新增 `SHOT_CONFIG_KIND_*`、不涨 ABI。插件只要在
`ShotConfigDesc.options` 里写预设串就能用；老版本设置页没有这个语义时仍按普通
`STRING` 文本框渲染同一份值，配置本身不需要迁移。旧配置里的非法值（例如 `red`、
`#12345`）会被宿主 `set_config` 拒绝：运行期保持默认色，`config_list` / 设置页显示的
就是默认色；`config.json` 里的旧坏值**不会自动改写**，用户重新选一次颜色并点「应用」
后才覆盖。直接通过 `shot.host.config.get_config("core/theme_color")` 读磁盘值的插件
会看到旧坏值，需要按自己的解析失败路径降级。

### 4.3 入口插件与其子插件的禁用确认

宿主在应用 `set_enabled(false)` 时会先禁用目标插件，再一并禁用它的**子插件**——当前加载中、
提供了目标 `consumes` 所需能力的插件（`requires` 的通用库提供者不列入；某个提供者如果还被
另一个消费者声明，也会从级联集合里剔除；见 `document/SETTINGS.md` §3.1）。所以设置页勾掉一个
"当前有已加载子插件"的插件（典型是入口流水线）时不能当普通勾选处理：

1. 判定只看 `plugin_list` 条目的 `dependents` 数组（宿主算好的、当前加载中的子插件快照；
   空数组 = 没有子插件，走原来的普通勾选流程）。数据形状不进 ABI，设置页不自己算依赖拓扑。
2. 勾掉且 `dependents` 非空：该行先保持未勾选（视觉上就是「待应用」），弹出**模态确认框**；
   正文列出子插件的显示名（与插件页同一条解析链：`plugin.name` 译文 → metadata 名 → id，
   最多列前 5 个、超出时加"等"，正文同时给出总数）。弹窗期间其它控件（含「应用」）不响应。
3. 「一并禁用」：保持未勾选并关闭弹窗，不发任何启停请求；用户点「应用」后才走
   `beginApplyPlugins` → 宿主级联（目标先禁用、子插件随后禁用）。`plugins.changed` 到达后
   插件页整表刷新，子插件行变成「已禁用」。
4. 「回退」（或 Esc）：把该行恢复勾选、关闭弹窗、**不发请求**，操作条提示
   「已取消，插件保持启用」。
5. 弹窗打开期间模型仍可能被 `plugins.changed` / `lists.changed` 整表重建：刷新时按插件 id
   重新按上这一行的未勾选（否则待应用的取消勾选会被注册表当前状态冲掉）；目标插件从清单
   消失、或刷新后 `dependents` 变空时，安静结束会话（后者按普通未勾选处理）。
6. 关窗（X / Esc 被让给别处时）与宿主退出：窗口层按「回退」收尾，不会留下"本地看着已勾掉、
   却再也没机会应用"的半状态。

**反向是软依赖**：禁用子插件（`dependents` 为空的普通插件，如 `screen_capture.main`）不弹
确认框、不被拒绝、也不影响入口；入口下次运行按 `capture.failed` 报缺能力。所以
`dependents` 非空**不等于**"这个插件有依赖者、不能单独禁用"，它只表示"禁用它会一并禁用
这些子插件"。

**确认框不会列出 `script.host`**：`role == "script_host"` 的运行时宿主被排除在入口
`dependents` / 禁用级联之外——即使它声明提供 `shot.image_processor`，勾掉
`capture.pipeline` 时的确认框也不会列出它，确认后也不会关闭脚本宿主（用户的动作脚本 /
托盘 / 热键贡献照常保留）。

### 4.4 插件页分组树（pipeline → 能力小节 → 提供者）

「插件」页签按**展示范围**分组（设计稿 `build/design/plugin-tree-ui.md` §2；原生插件树与
脚本子组均已实现，脚本部分见 §4.5）。结构完全由 `plugin_list` 已有字段计算，**不改宿主、
不加 ABI**：

| 层级 | 判定 | 渲染 |
| --- | --- | --- |
| pipeline 组（一级组） | `plugin_list` 条目 `role == "pipeline_host"`，顺序 = 插件加载顺序 | 组头行：启用勾选 / 展开箭头 + 名称(id) / 版本 / 状态，名称后显示「N 个阶段插件」（N = 该组各小节去重后的提供者数，含已禁用的）；默认展开，折叠状态按插件 id 记在插件内存里，模型刷新不重置 |
| 能力小节 | pipeline 条目的 `consumes`（去重、保持声明顺序） | 一节一行缩进标题，标题 = 接口 id 的 i18n 显示名（`settings_ui.iface.<接口 id>`；未知接口显示 id，悬停显示接口 id）；没有原生提供者也没有脚本的小节不显示 |
| 提供者行 | 其它已安装插件 Q 满足 `Q.interfaces` 含该小节接口 | 缩进渲染，复用普通行（勾选 / 名称(id) / 描述 / 版本 / 状态）；已禁用的插件也在（位置稳定） |
| 公共插件 | 不是组头、也不在任何小节里的其余已安装行 | 固定最后，平铺（用户确认：公共不细分） |

**脚本运行时宿主固定在公共插件**：`role == "script_host"` 的原生运行时宿主（当前是
`script.host`）本体只在「公共插件」平铺一行，不作为任何 pipeline 能力小节的提供者——即使它
声明提供某个接口（当前声明 `shot.image_processor`）也不进「处理」小节。该判定只看 role、
不写死插件 id，以后加 python/wasm 运行时宿主可复用同一语义。本体行第 4 列右侧显示脚本规模
（「N 个脚本」/「N 个脚本（M 个加载失败）」）或「运行时未加载」；脚本实例的展示与即时启停
见 §4.5。

**共享（方案 B）**：同一个提供者被多条 pipeline 命中时，在每条 pipeline 的对应小节下都
显示，并用灰字「共享」标记（悬停说明勾选状态在所有位置同步）。树里存的是同一个
`PluginRow` 对象而不是副本：任意一处勾选只改这一个 `enabledPending`，其它显示位置下一帧
自然同步，点「应用」也只走一次 `set_enabled`。**同一插件在同一条 pipeline 组内只出现一次**
（接口命中多个小节时归第一个小节），避免组内重复。

**展示位置不是归属/权限**：树只决定显示在哪，不改变启停语义——共享提供者被禁用不会连带
禁用任何 pipeline（软依赖）；禁用 pipeline 的确认框仍只按宿主 `plugin_list.dependents`
（独占的阶段子插件）级联，共享提供者不会被一起禁用，所以确认框没有额外提示（保持 §4.3
现状）。禁用单个提供者同样不级联 pipeline，入口下次执行按 `capture.failed` 报缺能力。

**兼容/回落**：`plugin_list` 读不到、老宿主没有 `role` / `consumes` / `interfaces` 字段、
或当前没有任何 `pipeline_host` 插件时，树不可用，插件页回落成原来的平铺表（无小节、
无「公共插件」标题），行为与改造前一致。这三个字段的 schema 见 `document/LISTS.md` §5.6。

**新增接口要配的展示名**：pipeline 新增 `consumes` 条目后，如果希望小节标题本地化，在
`kLangTables[]` 的两张表里加 `settings_ui.iface.<接口 id>`（如
`settings_ui.iface.shot.screen_capture` = 采集 / Capture）；不配时直接显示接口 id。

### 4.5 脚本子组与即时启停（`script.host`）

脚本不是已安装插件：`script.host` 是原生运行时宿主，它把 `scripts/` 目录下的 Lua 脚本加载成
**托管子项**，并贡献只读列表 `plugin_children_list`（owner `script.host`，条目
`{id,name,description?,version,state,reason?,provides?,scope?,order?,enabled}`；见
`plugins/script_host/README.md`）。设置页只读这份列表，**不改宿主、不加 ABI**：

| 层级 / 行为 | 判定 | 渲染 |
| --- | --- | --- |
| 能力小节里的脚本子组 | 脚本 `provides` 含该小节接口（如 `shot.image_processor`） | 该小节末尾再缩进一层：「脚本插件（script.host）」标题 + 脚本行；同一脚本被多条 pipeline 消费时每条都列（方案 B），灰字「共享」 |
| pipeline 组末尾的脚本子组 | 纯动作脚本（`provides` 为空）且 `scope == <pipeline id>` | 组内全部能力小节之后：「脚本插件（script.host）」标题 + 脚本行 |
| 公共插件区末尾的脚本子组 | 其余脚本（无 `scope` / `scope` 指向不存在的 pipeline / `provides` 没有匹配到任何 pipeline） | 「公共插件」平铺行之后：「脚本插件（script.host）」标题 + 脚本行 |
| 脚本行 | —— | 缩进 + 启用勾选 / 名称(id) + 描述 / 版本 / 状态（已运行、已禁用、加载中、加载失败 + `reason` tooltip；失败行带「重新加载」按钮） |
| 运行时未加载 | `plugin_list` 里 `role == "script_host"` 的本体行不存在或未加载（被禁用/卸载） | 公共区脚本子组显示「运行时未加载」占位行，本体行右侧显示同一提示；此时脚本列表已被宿主清空，无法再按 pipeline 分组 |

**同一 pipeline 组内不重复**：脚本提供多个接口且都被同一条 pipeline 消费时只放第一个命中的
小节（与原生提供者的组内去重规则一致），跨 pipeline 才重复显示并标「共享」。

**即时生效（不走「应用」事务）**：脚本是运行时内部的子项，宿主的
`shot.host.plugin_registry` 里没有它们，所以勾选**立刻**生效：

1. 勾选/取消 → 发 `plugin_children.set_enabled`
   `{"owner":"script.host","id":"<脚本 id>","enabled":true|false}`（事件总线，广播）；
2. `script_host` 在自己的脚本线程里启停该脚本（停 = 退订事件 / 取消 timer / 撤回列表贡献 /
   调 `on_unload`；起 = 重新加载 Lua），然后更新 `plugin_children_list`；
3. 宿主处理完 `lists.add` 后发 `lists.changed {list:"plugin_children_list"}`；设置页收到后
   只重读脚本列表并重建树，按列表里的 `enabled` 结算等待状态（「脚本已启用 / 已禁用」）；
4. 等待期间**所有脚本控件置灰**、目标行状态显示「处理中…」（同一时间只处理一个脚本操作），
   拿到 `lists.changed` 后恢复；5 秒等不到（运行时没加载 / 事件丢失 / 列表没有变化）按超时
   兜底，状态条报「等待脚本启停超时」，控件恢复可点。

**加载失败与重新加载**：`state == "failed"` 的行显示「加载失败」，`reason`（Lua 编译错误 /
metadata 无效等）放在悬停 tooltip 里（可能很长，不撑爆行高）；行内「重新加载」按钮发
`script_host.reload`（空负载 = 重新加载全部脚本）并提示「正在重新加载脚本…」，收到
`lists.changed` 后结算（仍失败的脚本继续显示失败原因）。改脚本文件后点一次即可生效
（文件自动监听是 `script_host` 的后续工作，见其 README「已知限制」）。

**多语言**：脚本名/描述由运行时就地按当前语言解析后写进 `plugin_children_list`（脚本的
`metadata.i18n`），设置页直接显示；语言切换后运行时会在下次 `lists.changed(i18n_list)` 时
重投影列表。

### 4.6 配置页的脚本配置分组（`script.host`）

脚本运行时把**每个脚本**的配置项平铺在同一个 `config_list` owner 下：键是
`<脚本 id>/<配置键>`（如 `example.timestamp_watermark/enabled`），模型只按 owner 分节。
不分组时「常规」页的 Script Host 节会连续出现多个「启用 / 日志级别 / 马赛克块大小」，
看不出属于哪个脚本。所以「常规」页对脚本运行时的配置节做**纯渲染层**分组
（`src/settings_config_groups.cpp`）：

| 项 | 规则 |
| --- | --- |
| 谁是脚本运行时 | 优先 `plugin_list` 里 `role == "script_host"` 的本体行 id（插件页树已算好 `PluginTree::scriptHost`）；`plugin_list` 读不到 / 老宿主没有 `role` 字段时兜底 `owner == "script.host"`（运行时贡献 `config_list` 的协议身份），不写死某个实现 |
| 分组 | 按 `ConfigItem.desc.key` 第一个 `/` 前的脚本 id 分组：**保持 config_list 原顺序、连续同 id 归一组**；键里没有 `/` 的条目是运行时自身的全局配置，收进「运行时」组并固定放最前（当前为空组，不显示） |
| 组标题 | `plugin_children_list` 里同 id 的 `name`（运行时已按当前语言解析）+ 灰字脚本 id；脚本未加载 / 列表读不到时标题回退成脚本 id（不丢组、不崩） |
| 组内容 | 标题 + 分隔线 + 与原来相同的两列表格（200px 配置项列 + 拉伸的值列）；条目仍走原有控件、脏值标记、错误标红与「恢复默认」，配置读写 /「应用」逻辑零改动 |
| 其它提供者 | 宿主 core / 普通插件不走这个分支：仍是一节一张表，外观与行为不变 |

分组标题与表格用「脚本 id + 组序号」做 ImGui id 前缀；分组视图每帧现算、**不写回模型**
（不存在第二份归属表，组标题不参与配置读写）。已知边界：同一脚本的配置项理论上被列表拆成
两段不相邻区间时显示成两组同名标题（顺序优先于合并）；配置项与 `plugin_children_list` 短暂
不同步时最多是组标题显示 id / 名字换一帧，不影响任何配置项的读写。

### 4.7 软件更新状态区（`update_status_list`）

「常规」页签滚动区最上方（操作条下方、配置节之前）在
`shot::PluginLists(host).json("update_status_list")` 能读到合法快照时显示「软件更新」区块；
读不到、空、非 JSON、非数组或数组里没有合法对象时整块不显示（安静降级，不占布局、不报错）。
数据由 `auto_update.main` 用 `lists.add` 贡献，是宿主注入 `owner` 后的 **JSON 数组**；设置页只读
快照，取第一个合法对象（优先 `id == "status"`，没有时退回第一个 JSON 对象；非对象条目跳过），
把字段拷成本地 `UpdateStatus`：

| 字段 | 类型 | 默认 / 说明 |
| --- | --- | --- |
| `id` | string | 条目标识；优先取 `id == "status"` 的对象，其余字段不依赖它 |
| `state` | string 枚举 | `idle` / `checking` / `up_to_date` / `available` / `downloading` / `ready` / `installing` / `error`；缺失或非字符串按 `idle`，未知值显示通用文本「未知的更新状态」 |
| `current_version` | string | 当前版本；缺失为空串，界面显示「当前版本 未知」 |
| `latest_version` | string，可空 | 最新版本；`available` / `ready` 时显示「发现新版本：<版本>」/「更新已就绪：<版本>」，为空时显示不带版本的通用文案 |
| `last_checked_at` | 整数 Unix 秒 | 0、负数、越界或本地时间转换失败都显示「从未检查」；有效值按**本地时间**显示「上次检查：YYYY-MM-DD HH:mm」 |
| `action` | string 枚举 | `none` / `download` / `install`；缺失或非字符串按 `none`，其它值不显示动作按钮 |
| `progress` | 可选整数 0..100 | 仅 `downloading` 有意义；缺失/非数字不显示百分比，数字越界 clamp 到 0..100（「正在下载更新… N%」） |
| `message` | 可选 string | auto_update 给的最终文本，**直接显示、不二次翻译**；`state == "error"` 时并入「更新失败：<message>」状态行，其它状态在状态行下方作为提示换行显示 |

区块内容与行为：

- 标题「软件更新」、`当前版本 …`、上次检查时间、按 `state` 的状态文本（正常 / 成功 / 警告 /
  错误沿用现有主题语气色：`up_to_date` 成功；`available` / `ready` 警告；`error` 错误；其余正常）；
- 「检查更新」按钮：除 `checking` / `downloading` / `installing` 外都可用（`ready` 状态仍可重新检查）；
- 条件动作按钮：`action == "download"` 显示「下载更新」，`action == "install"` 显示「重启并安装更新」，
  只受 `action` 与上述忙碌状态控制；
- 点击按钮只经 `shot::EventBus` 发布**空负载**事件：检查更新发 `update.check`，动作按钮发
  `update.action`。设置页不直接调用 auto_update、不发 `lists.update` / `lists.commit`、不进入
  「应用」状态机、不碰配置编辑缓冲与未应用修改；点击后也不在本地假定成功或改写状态——按钮置灰 /
  恢复与状态文案完全由 auto_update 随后更新的 `lists.changed(update_status_list)` 快照决定
  （等待期间重复点击最多重复发同一条空负载事件，去重归 auto_update）；
- 区块用 `ImGui::PushID` 隔离 id，底部用 `Separator` 与配置节分开；不弹模态。

**刷新时机（绝不每帧解析 JSON）**：

| 触发 | 动作 |
| --- | --- |
| `SettingsPanel::refresh(host)`（打开窗口 / `settings.open` / 全量刷新 / `plugins.changed`） | `refreshUpdateStatus()` 重读并解析 `update_status_list` |
| `lists.changed` 负载 `{"list":"update_status_list"}` | 只调 `refreshUpdateStatus()` 刷新更新状态区并返回；**不调用** `refreshConfig()`，不重建配置区/插件表，不丢未应用编辑 |
| 渲染每帧 | 只读 `Impl::updateStatus` 本地副本，不访问列表服务、不解析 JSON |

降级：列表读不到/空/非 JSON/非数组/无合法对象时 `UpdateStatus::available == false`，区块整块
不显示；非 JSON/非数组的格式错误在连续失败期间最多记一条中文 WARN（解析恢复成功后复位）；宿主
没有事件总线或队列满时点击按钮只记中文 WARN、界面不崩。auto_update 被禁用或卸载后宿主清空列表，
设置页在 `lists.changed(update_status_list)` / `refresh()` 后区块自动消失，重新贡献后自动恢复。

## 5. 为什么这么设计

| 决定 | 理由 |
| --- | --- |
| 窗口/线程/GL 上下文全在 `Impl` 里（PIMPL） | 平台/图形库类型不可能顺着契约漏给宿主；公共头连 `<GLFW/glfw3.h>` 都不包含 |
| 一个类一个头文件，`.cpp` 按关注点拆 | 头文件是类的完整契约（`STYLE.md` §6.7/§6.8）：模型 / 表单 / 配置分组 / 插件表 / 提交各自一个文件，改渲染不用碰模型，改窗口不用碰设置页 |
| GLFW 而不是各平台自己写窗口层 | 一套窗口/上下文/输入代码跨平台；事件循环用 `glfwWaitEventsTimeout` / `glfwWaitEvents`，宿主事件用 `glfwPostEmptyEvent` 唤醒 |
| 窗口图标复用托盘的来源（Windows，`settings_icon.cpp`） | 托盘与设置页是同一个应用的两个入口，标题栏 / 任务栏 / Alt-Tab 不应显示成两套图标；直接读 `tray.main/icon`，用户换托盘图标时设置窗口跟着换，不新增配置项、不引入依赖，也不让 Win32 类型进公共头 |
| 事件回调只入队 + `glfwPostEmptyEvent` | 总线回调跑在宿主分发线程上，而 GLFW / ImGui 不是线程安全的；唤醒后统一在 UI 线程 drain |
| 配置数据用 `config_list` JSON + `lists.*` 事件 | 数据形状不进 ABI（`document/LISTS.md`）：宿主只暴露只读 JSON 快照，写值与提交是事件、天然单线程；插件新增配置项设置页代码不动 |
| 本地编辑 + 应用/取消 | 避免每帧写宿主；批量提交走 `lists.update` + `lists.commit`，逐项结果（失败原因）能回到界面上（`document/LISTS.md`） |
| 列表数据驱动而不是硬编码配置项 | 插件新增配置项只改自己的 `kConfig[]`；宿主把它聚进 `config_list`，设置页按条目渲染，代码一行不动 |
| 请求 3.3 core 上下文 | ImGui 1.92 的 OpenGL3 后端在 core profile 下最省心；macOS 另加 forward-compatible |
| GLSL 按 GL 版本选 150/130 | 3.2+ 用 150，3.0/3.1 用 130；低于 3.0 干净失败（`NewFrame` 建 shader 失败是 `IM_ASSERT`） |
| 中文字体按平台候选（msyh / PingFang / Noto CJK / WenQuanYi） | 只是显示效果降级；全部缺失时退回 ImGui 内置字体，功能不受影响 |
| DPI：content scale + `style.ScaleAllSizes` + `FontScaleMain` | ImGui 1.92 的全局字号缩放；字体按需动态烘焙，改完不需要手动重建图集。运行中跨屏变化时保留"未缩放的默认样式"基线重新放大（乘法缩放不能累积） |
| 几何存宿主配置，`io.IniFilename = nullptr` | 不在插件目录/工作目录旁边生成 `imgui.ini`；几何属于用户界面状态，不占用任何插件配置节 |
| 几何恢复 clamp 计入窗口边框、且边框按**目标显示器** DPI 取 | 先把隐藏窗口搬进目标显示器再 `glfwGetWindowFrameSize`（真机实测 setPos 返回时已同步更新），否则 150% 创建、100% 恢复会拿错边框；实测主屏 L11/T45/R11/B11、副屏 L8/T31/R8/B8 |
| 原生对话框只经 `settings_dialog` 一个模块 | 平台差异与库生命周期收在一处；设置页模型不需要知道窗口句柄 |
| 热键录入用 `STRING + options="hotkey"`，不新增 kind / ABI | `options` 已经是"给设置页的交互提示"（PATH 就这么用）；新增一种控件只改设置页，插件只需在描述符写一个字符串（数据形状不进 ABI） |
| 颜色控件用 `STRING + options` 以 `#` 开头，不新增 kind / ABI | 与热键同一套约定：预设值只是设置页的展示提示，存储值仍是 `#RRGGBB` 字符串；老宿主 / 老设置页按普通文本框渲染同一份值，配置无需迁移 |
| 主题强调色由主线程快照驱动、在 UI 线程帧外写本上下文样式 | 宿主配置服务底层 `core::Config` 无锁且只在 main 线程读写，UI 线程不能直接调用；主线程在 `start()` 与总线回调里读 `core/theme_color`，共享快照加锁交给 UI 线程。派生只改交互强调色：亮色薄染保白色正文 ≥ 5:1，暗色前景提亮保 ≥ 4.5:1；不改背景 / 普通文本 / `kTone*`，也不动其它窗口的 ImGui 状态。写入 `lists.updated` 后即随已生效值刷新，`config.applied` 再确认 |
| 录入用模态弹窗而不是行内按键捕获 | ImGui 模态窗天然独占鼠标与键盘导航，满足"录入期间其它控件不响应"；行内状态要自己挡导航焦点，容易误触别的控件 |
| 结束录入一定发 `hotkey.resume`（含关窗 / 宿主退出） | 漏发会让 hotkey 插件的全局热键永久停在暂停状态；`resume` 是幂等的，多发明发都安全 |
| 插件页树从 `plugin_list` 的 `role` / `consumes` / `interfaces` 现算 | 展示位置是派生数据、不是归属关系：同一提供者可被多条 pipeline 重复显示，但状态始终是同一个 `PluginRow`；只读投影，不进 ABI、宿主零改动 |
| 脚本子组从 `plugin_children_list` 的 `provides` / `scope` 现算 | 与原生插件同一套"展示位置是派生数据"原则：脚本不是注册表插件，运行时列表是唯一事实来源；`provides` 命中能力小节、`scope` 决定纯动作脚本归属，设置页不维护第二份归属表 |
| 脚本启停走 `plugin_children.set_enabled` / `script_host.reload`，不进「应用」事务 | 脚本是运行时内部子项，宿主的 `plugin_registry` 不认识它们；塞进 `ApplyPhase` 会让"应用"状态机去等一个不属于它的异步结果，即时生效也是设计稿 §3 的明确要求 |
| 脚本子组是否可展示由「本体行状态 + `plugin_children_list`」共同决定 | 列表服务只给数据、不给"运行时是否可用"；本体行被禁用/卸载时列表会被清空，靠 `role == "script_host"` 的行状态区分"没有脚本"与"运行时没加载"，才能给出准确降级提示 |
| 脚本运行时的配置按脚本分组只在渲染层做 | `config_list` 是唯一数据源：分组只是按 `<脚本 id>/<配置键>` 前缀切出来的展示视图；模型、脏值合并、「应用」仍只认 owner + 配置键，脚本运行时与宿主零改动，其它提供者的表格行为也完全不变 |
| 禁用入口插件先弹确认，设置页不自己算子插件集合 | `plugin_list` 的 `dependents` 已是宿主算好的"当前加载中、作为该插件子插件（提供它 `consumes` 的能力）"快照；设置页只决定交互（一并禁用 / 回退），级联顺序与安全兜底归宿主，数据形状不进 ABI |
| 更新状态区独立成 `settings_update.cpp`，只在触发点重读快照 | 解析、本地时间格式化、状态文案映射与按钮交互是独立关注点，不塞进配置表单/提交状态机；快照拷成本地副本，渲染每帧只读内存，不每帧读列表服务或解析 JSON |
| 更新按钮只发空负载事件 `update.check` / `update.action` | 设置页不直接调用 auto_update、不进「应用」事务、不发 `lists.update` / `lists.commit`；状态推进与请求去重归 auto_update，界面只以随后到达的 `update_status_list` 快照为准，不假定点击成功 |

## 6. 降级行为

宿主比插件老、插件被热卸载、驱动/对话框不可用……都必须是**安静降级**，不能让宿主崩：

| 情况 | 行为 |
| --- | --- |
| `tray.main/icon` 配置的文件不存在 / 不是 `.ico`（Windows） | 记中文 WARN，回退宿主应用图标 `IDI_ICON1`；设置窗口照常显示 |
| 宿主 exe 没有 `IDI_ICON1` 资源（Windows） | 记 WARN，回退系统默认图标 `IDI_APPLICATION` |
| 系统默认图标也拿不到 / 取不到原生窗口句柄（Windows） | 记 WARN，保留当前窗口图标；不影响窗口其余功能 |
| 非 Windows 配了 `tray.main/icon` | 忽略：窗口图标用 GLFW / 桌面主题的默认图标（与托盘在该平台的图标来源无关） |
| 宿主没有 `shot.host.plugin_lists`（老宿主） | 配置区显示「宿主不支持列表服务（shot.host.plugin_lists）」降级，插件管理照常渲染 |
| `config_list` 读不到 / 不是合法 JSON | 配置区显示具体降级原因（并记一条 WARN），插件管理照常渲染，不崩 |
| `plugin_list` 读不到 / 不是合法 JSON | 插件页退回注册表快照（id/name/version/state）并回落成平铺表（没有分组树），不显示描述；记一条 WARN，启停不受影响 |
| `plugin_list` 条目缺 `role` / `consumes` / `interfaces`（老宿主 / 旧条目） | 分组树不可用：没有 `pipeline_host` 行时插件页回落平铺表；描述与启停不受影响 |
| `plugin_list` 条目缺 `dependents`（老宿主） | 子插件按空数组处理：禁用时不弹确认，走该宿主原有的行为；描述与启停不受影响 |
| `plugin_children_list` 读不到 / 不是合法 JSON | 脚本子组不显示真实脚本（有 `script.host` 本体行时公共区只显示「运行时未加载」占位行），记一条 WARN；原生插件与配置管理不受影响 |
| `plugin_children_list` 读不到 / 脚本未加载（配置页组标题） | 配置页仍按 `<脚本 id>/` 前缀分组，组标题回退成脚本 id（灰字 id 不重复画）；配置读写不受影响 |
| `plugin_list` 读不到 / 条目缺 `role`（配置页分组判定） | 按固定 owner `"script.host"` 兜底识别脚本运行时，配置分组照常生效；插件页树本身按本节降级规则回落平铺表 |
| `script.host` 被禁用 / 卸载 | 脚本列表被宿主清空：各 pipeline 的脚本子组消失，公共区脚本子组显示「运行时未加载」占位行，本体行右侧显示同一提示；重新启用后随 `plugin_list` / `plugin_children_list` 刷新自动恢复 |
| 脚本启停 / 重新加载 5 秒等不到 `lists.changed(plugin_children_list)` | 超时兜底：状态条报超时，脚本控件恢复可点（状态以运行时列表为准，不会假装成功） |
| 等待期间脚本被删除 / 改名 | 收到列表刷新后找不到目标脚本：状态条提示「脚本已不存在」，等待结束（不会一直置灰） |
| 等待期间脚本运行时被禁用 / 卸载 | 收到 `plugins.changed` 后立即收尾并提示「脚本运行时未加载，启停/重新加载没有执行」，不等 5 秒超时 |
| 宿主没有事件总线（老宿主） | 脚本启停 / 重新加载发不出去：状态条报「请求没有发出去」，脚本控件不进入等待（原生插件启停同样不可用） |
| 宿主没有 `shot.host.plugin_registry` | 显示"宿主未提供插件注册表服务"提示，配置表单照常渲染 |
| 宿主没有事件总线 | 记一条 WARN，窗口不会自动弹出（只能靠宿主 `post_to_plugin` 投递 `settings.open`）；配置写不出去，插件启停仍可用 |
| 配置提供者被热卸载 | 收到 `plugins.changed` 后整表重读；消失的节显示成灰色"插件已卸载"一节，下一次刷新消失 |
| 某个配置项写入被拒绝 | 该项标红「写入失败：原因」并保留脏标记，不中断其它项的提交 |
| `lists.updated` / `config.applied` / `plugins.changed` 等不到 | 5 秒超时兜底：结束"应用中…"并显示原因，未应用的修改保留，可以重试 |
| 文件对话框不可用 | PATH 项下方提示原因并降级为手输路径（记一条 WARN） |
| 系统字体全部缺失 | 退回 ImGui 内置字体并记 WARN（中文显示为方块，功能正常） |
| OpenGL < 3.0 或 shader 创建失败 | `init` 返回失败并记 ERROR；宿主按"这个 UI 插件初始化失败"处理，其余功能不受影响 |
| GLFW 初始化 / 建窗口失败 | `init` 返回失败并记 ERROR；宿主照常运行 |
| 所有读取失败 | 不抛异常：`shot::PluginLists` / `shot::PluginRegistry` 在服务缺失时返回空结果 |
| hotkey 插件未加载 / 宿主没有事件总线 | 发布的 `hotkey.suspend` / `hotkey.resume` 没有订阅者或直接失败（记 WARN）；录入控件照常可用，只是按下已注册热键仍可能触发真实动作 |
| 录入中窗口被关闭 / 宿主退出 | 窗口层取消录入并补发 `hotkey.resume`，热键不会停在暂停状态 |
| 旧配置里是非法热键字符串 | 原样显示、不做校验；重新录入一次即被规范化覆盖（解析仍归 hotkey 插件，注册时 warn 跳过） |
| 旧配置里是非法主题色（不是 `#RRGGBB`） | 宿主 `set_config` 拒绝并保持默认色；设置页显示默认色。`config.json` 旧值不自动改写，用户重新选色并「应用」后才覆盖 |
| 主题色配置缺失 / 宿主没有配置服务 / 不是 `#RRGGBB` | 设置页强调色回退默认 `#4C9AFF`（与宿主默认一致）；颜色控件仍按 `config_list` 已生效值显示，配置编辑与窗口渲染不受影响 |
| 主题色很亮（`#34C759` / `#FF9F0A` / 纯白）或很暗（`#000000`） | 亮色：交互表面自动收回混色，白色正文仍 ≥ 5:1；暗色：指示 / 前景强调朝白色提亮到 ≥ 4.5:1，交互表面保留深色中性底轮廓；语义状态色不变 |
| `update_status_list` 读不到 / 空 / 非 JSON / 非数组 / 没有合法对象 | 「软件更新」区块整块不显示、不占布局；配置区与其它功能照常，不报错不崩。非 JSON/非数组最多记一条中文 WARN（连续失败期间不重复刷日志，解析恢复后复位） |
| `update_status_list` 条目缺字段 / 字段类型不对 | 按默认值：`state` 缺省 `idle`（界面「可检查更新」）、`action` 缺省 `none`（不显示动作按钮）、版本缺失显示「当前版本 未知」、`last_checked_at` 缺省 0（「从未检查」）、`progress` 缺失不显示百分比；未知 `state` 显示「未知的更新状态」，未知 `action` 不显示动作按钮 |
| `last_checked_at` 为 0 / 负数 / 越界 / 本地时间转换失败 | 显示「从未检查」；有效值按本地时区 `YYYY-MM-DD HH:mm` 显示 |
| `progress` 越界或不是数字 | 数字 clamp 到 0..100；非数字/缺失按没有进度处理（不显示百分比） |
| 宿主没有事件总线 / 更新事件队列已满 | 点击「检查更新」/ 动作按钮只记一条中文 WARN，界面不崩、不改变本地显示；当前快照继续只读展示 |
| auto_update 被禁用 / 卸载（或重新启用） | 宿主清空/重建列表后，`lists.changed(update_status_list)` 或 `refresh()` 使区块自动消失 / 恢复；不影响配置编辑与其它页签 |

### 6.1 多语言（i18n）

> 语言表同时包含插件自身的 `plugin.name` / `plugin.description`：设置页的插件分区标题按
> `display(插件 id, "plugin.name")` 解析（查不到时回退成 key 本身）。

设置页自身文案与从别处读来的 label/tooltip 都跟随界面语言（`document/I18N.md`）：

- 语言表：`src/settings_window.cpp` 的 `kLangTables[]`（zh-CN / en-US 各一张 JSON，
  `settings_ui.*` key，`@meta` 必填）；`SettingsWindow::start()` 里
  `shot::I18n(host, "settings_ui.main")` + `loadTables()`，并把只读解析器经
  `SettingsPanel::setI18n()` 借给面板；`stop()` 在 UI 线程 join 之后先
  `setI18n(nullptr)` 再销毁解析器。
- 自己文案用 `Impl::tr(key, 中文兜底)`；窗口标题 `PlugFoundry 设置 / PlugFoundry Settings`
  也按当前语言生成。
- 配置区按**谁渲染谁解析**：`config_list` 的 `label`/`tooltip` 与 ENUM 候选值都可能
  是文本 key，渲染时 `Impl::resolve(owner, 值)` → `i18n_list[(owner,值)] ?? 值`。
  **ENUM 的候选值本身就是 i18n key**（插件负责命名空间，如 `format.png` /
  `source.monitor`）：设置页只解析显示，存储与写值都是原始 key，不做拼接/剥离；
  插件读配置时只接受描述符声明的现行候选值（带命名空间的 i18n key），不兼容旧裸技术值。
- 插件页的名字/描述也按同一规则解析：名字用 `plugin.name`，描述用
  `plugin.description`（owner 都是插件 id）；解析不到时分别回退 `plugin_list` 里的
  metadata name / description（`document/LISTS.md` §5.6）。
- 插件页分组树的标记同样走 `tr`：能力小节标题 `settings_ui.iface.<接口 id>`（未知接口
  回退成接口 id）、「共享」/「N 个阶段插件」/「公共插件」/接口 id 悬停提示；新增 key 必须
  同时补 zh-CN / en-US 两张表，且 printf 说明符与中文 fallback 一致（`trFormat` 会校验）。
- 脚本子组的文案同样是 `settings_ui.script_*` key：子组标题/悬停说明、「处理中…」、四种
  状态（已运行/已禁用/加载中/加载失败）、「原因：%s」、「重新加载」及其提示、
  「N 个脚本（M 个加载失败）」/「运行时未加载」、成功/超时/发不出去等状态条文案；新增时
  两张表一起补，`%d` / `%s` 数量必须与中文 fallback 一致。
- 配置页脚本分组的文案是 `settings_ui.script_config_*` key：「运行时」组标题与悬停说明、
  组标题悬停「以下配置项属于脚本：%s」、灰字 id 的「（%s）」；同样两张表一起补，
  printf 说明符必须与中文 fallback 一致。
- 「软件更新」区块的文案是 `settings_ui.update_*` key：标题、`当前版本 %s`、上次检查
  「上次检查：%s」/「从未检查」、`检查更新`、`下载更新` / `重启并安装更新`、8 种状态文本与
  未知状态/无版本/空 message 的兜底文案；`%s` / `%d%%` 等说明符与中文 fallback 一致
  （`trFormat` 校验）。`message` 是 auto_update 给的最终文本，直接显示、不做二次翻译。
- 刷新：`lists.changed` 接受 `config_list` / `i18n_list` / `plugin_list` /
  `plugin_children_list` / `update_status_list`——语言快照变化时重读配置区与插件表，`config_list` / `plugin_list`
  变化时重读对应模型；`plugin_children_list` 变化时只重读脚本列表并重建展示树，然后结算
  进行中的脚本启停/重载；`update_status_list` 变化时只重读更新状态快照并刷新「软件更新」区
  （不整表重建配置区，保留未应用修改）。
- 降级：`i18n` 为空（老宿主 / 未启动）时 `tr` 返回中文原文、`resolve` 原样返回 key，
  界面行为与改造前一致。**日志不翻译**（e2e 按中文日志断言）。

## 7. 刻意不做的事

| 不做 | 原因 |
| --- | --- |
| 多个设置窗口 / 多实例 | 单实例足够；多实例会出现"两处同时改同一项"的冲突 |
| 每帧写回插件（无「应用」按钮） | 拖滑块会打断插件，且无法批量提交与撤销 |
| 回滚已经写入的配置项 | `lists.update` 是逐项语义：失败的项标红并保留脏标记，成功项不回滚——界面上能逐项看到结果，比整批回滚更可解释 |
| 在设置页安装/删除插件 | 只管理**已安装**插件的启停，安装属于安装器层 |
| 按 pipeline 单独启用/禁用同一个共享提供者 | 启停状态是**插件 id 粒度**的（宿主注册表只有这一份）；树里重复显示的是同一个 `PluginRow`，按 pipeline 拆状态需要新语义/ABI，也与"软依赖"设计冲突 |
| 在设置页编辑 / 安装脚本 | 脚本是磁盘上的 Lua 文件：编辑用编辑器、加载归 `script_host`（手动「重新加载」）；设置页只做展示与启停，安装脚本属于用户目录操作 |
| 按 pipeline 单独启停同一个脚本 | 脚本启停是**脚本 id 粒度**的（运行时里一个脚本一份状态）；树里重复显示的是同一行，勾选在所有显示位置同步——与共享原生提供者同一套语义 |
| 自动监听脚本文件变化 | 文件监听是 `script_host` 的后续工作；本页只提供「重新加载」按钮（`script_host.reload`），不做定时轮询 |
| 把分组树当归属/依赖去做级联启停 | 树只算展示位置（`consumes × interfaces`）；级联仍只按宿主 `dependents`（独占阶段子插件），共享提供者不级联 |
| 自己写各平台窗口层 | GLFW 已经把这层做稳了；再写一份只会多三份平台代码 |
| 生成 `imgui.ini` / `imgui_log.txt` | 窗口几何进宿主配置；日志走宿主日志服务 |
| 链接 spdlog | 插件只能通过 `host->log`（`shot::Logger`）写日志（`STYLE.md` §6.4） |
| 在设置页校验热键字符串语法 | 解析器只有 hotkey 插件一份（`hotkey_binding.h`），再实现一份会漂移；设置页只产出规范化文本，非法旧值原样显示 |
| 在设置页直接检查 / 下载 / 安装更新或调用 auto_update | 设置页只读 `update_status_list` 快照，点击只发布 `update.check` / `update.action`（空负载）；下载、校验、安装、去重与状态推进全归 auto_update，也不进「应用」事务 |
| 定时轮询或每帧解析 `update_status_list` | 只在 `refresh()` / `settings.open` / `lists.changed(update_status_list)` 时重读一次，渲染只读本地 `UpdateStatus` 副本 |

## 8. 检查清单

- [ ] 新增配置项只改插件自己的 `kConfig[]`，没有改设置页代码？
- [ ] 配置值仍然一律用字符串、没有跨边界传结构体/数字？
- [ ] 不认识的 kind / 读不到的提供者仍然是安静跳过，而不是报错崩溃？
- [ ] 收到 `lists.changed` / `config.applied` 才重建模型，没有在渲染循环里每帧读 `list_json`？
- [ ] 主题强调色只在宿主 main 线程（`start()` / 总线回调）读 `core/theme_color`，UI 线程只消费加锁快照，没有在 UI 线程直接调 `shot::Config`？
- [ ] 主题色缺失 / 非法回退 `#4C9AFF`；取消、恢复默认未应用、关窗再开、DPI 重建（`applyContentScale`）后强调色都与已生效配置一致？
- [ ] 调色板只改交互强调角色，没改背景 / 普通文字 / `kTone*`，且亮色预设与任意 `#RRGGBB` 下按钮 / 表头 / 页签白字 ≥ 4.5:1、勾选 / 滑块清晰？
- [ ] `lists.update` / `lists.commit` 都带本插件自增 `tag`，且只接受同 tag 的 `lists.updated`？
- [ ] 未应用的本地修改在 `lists.changed` 刷新后仍然保留（按 owner+id 合并回脏值）？
- [ ] 勾掉 `dependents` 非空的插件先弹确认、回退不发请求，弹窗期间刷新不会把该行重新勾上？
- [ ] 树里的共享提供者仍指向同一个 `PluginRow`（pending 从任意一处勾选都同步），且同一 pipeline 组内没有重复行？
- [ ] 脚本子组只从 `plugin_children_list` 读数据、只发 `plugin_children.set_enabled` / `script_host.reload`，没有把脚本混进宿主的 `plugin_registry` / 「应用」事务？
- [ ] 脚本勾选等待 `lists.changed(plugin_children_list)` 期间控件置灰、目标行显示「处理中…」，且 5 秒超时兜底（运行时没加载时不会永久卡住）？
- [ ] 脚本运行时被禁用/卸载时，公共区脚本子组与本体行都显示「运行时未加载」，重新启用后能随列表刷新恢复？
- [ ] `script.host` 的配置项在「常规」页按脚本分组显示（组标题 = 脚本名 + id），脚本未加载时标题回退 id，且分组不改变任何配置项的控件/脏值/「恢复默认」行为？
- [ ] 「软件更新」区块只在 `update_status_list` 有合法对象时显示；列表读不到 / 空 / 坏 JSON / 非数组 / 无对象时整体隐藏且不占位（坏格式最多记一条 WARN）？
- [ ] 更新状态只在 `refresh()` / `settings.open` / `lists.changed(update_status_list)` 重读解析，渲染循环里没有读列表服务或解析 JSON？
- [ ] `lists.changed(update_status_list)` 只刷新更新状态区，没有整表重建配置区、没有丢掉未应用编辑？
- [ ] 「检查更新」/ 动作按钮只发布空负载 `update.check` / `update.action`，不直接调用 auto_update、不发 `lists.update` / `lists.commit`、不进「应用」事务？
- [ ] `checking` / `downloading` / `installing` 期间按钮置灰；只在 `action == download` / `install` 时显示动作按钮；`progress` 越界已 clamp；`last_checked_at` 为 0 / 无效显示「从未检查」；`message` 直接显示不二次翻译？
- [ ] 新增 `settings_ui.update_*` key 时 zh-CN / en-US 两张表一起补，printf 说明符与中文 fallback 一致？
- [ ] 新增 `consumes` 接口时补了 `settings_ui.iface.<接口 id>` 的两张语言表（或确认可以直接显示 id）？
- [ ] 事件总线回调里只做入队与唤醒，没有直接碰 GLFW / ImGui？
- [ ] `deinit` / `host.shutdown` 返回前退订了事件总线、停了 UI 线程、销毁了窗口？
- [ ] 异常没有越过 `extern "C"` 边界（`create` / `init` / `post` 都有 catch 兜底）？
- [ ] Windows：窗口图标来源与托盘一致（`tray.main/icon` → `IDI_ICON1` → `IDI_APPLICATION`），`settings.open` 与 `config.applied` 都会按当前配置复核（来源没变不重设）？
- [ ] 文件图标的自有 `HICON` 在切换 / 销毁窗口时 `DestroyIcon`，宿主 / 系统共享图标不释放，且 Win32 图标调用只在 UI 线程？
- [ ] 非 Windows：`settings_icon.cpp` 不引入平台依赖、编译通过，窗口仍用 GLFW / 桌面主题的默认图标？
- [ ] 平台 / 图形库类型仍然只出现在内部头 `settings_window_impl.h`、`settings_icon.h` 与窗口相关 `.cpp` 里（公共头不含 `<GLFW/glfw3.h>` / `<windows.h>`）？
- [ ] `metadata.json` 的 `interfaces` 与 `query_interface` 的实际回答一致（只有 `shot.ui_provider`）？
- [ ] 改了 `lists.*` / `plugins.changed` / `settings.open` 的语义？→ 同步 `document/LISTS.md`、`document/SETTINGS.md`、`document/EVENT_BUS.md`
- [ ] 新增 `options` 语义 / 控件类型？→ 同步 `document/LISTS.md` §5.1、`document/SETTINGS.md` §6 与本文件 §4
- [ ] 热键录入在窗口隐藏 / 宿主退出时补发 `hotkey.resume`（录入是跨帧状态）？
