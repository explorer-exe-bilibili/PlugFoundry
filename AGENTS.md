# AGENTS.md —— 给接手这个仓库的 AI / 人

> 这份文件是**操作手册**：怎么构建、怎么验证、哪些规则不能破、哪些坑已经踩过。
> 风格与编码约定在 [`STYLE.md`](STYLE.md)，**两者的优先级一样高**：
> `STYLE.md` 管"代码长什么样"，`AGENTS.md` 管"怎么干活、怎么验收、别踩哪些坑"。
>
> 上一任负责人（AI）的上下文快满了，这份是交接。当前基线：`main` 分支、
> **版本 0.3.0（未发布，见 CHANGELOG；0.3.0 起产品更名为 PlugFoundry，旧名 Plugin-shot）**、
> 契约 **ABI 2.2**、16 个插件工程（含 Windows 专用的自动更新 `auto_update` 与重构后的通用通知 `notify`）；截图流水线
> 已插件化（`plugins/capture_pipeline` + 通用能力代理 `shot.host.capabilities`；2.2 追加已合成图像提交能力
> `shot.image_pipeline`，长截图最终保存统一走该入口），0.3.0 新增
> 脚本插件宿主 `script_host`（Lua，零编译）、插件页分组树与插件目录热重扫；本轮新增 Windows 便携包自动更新
> （`auto_update` + 独立 `PlugFoundryUpdater.exe`）、设置页「软件更新」区块与按类型独立开关的通用通知。

---

## 0. 30 秒上手

| 事项 | 值 |
| --- | --- |
| 工程根 | `D:\src\repo\plugin-shot\Host`（本地检出目录名，不是产品名；Windows-first，C++23） |
| 构建目录 | `build\Windows`（**Windows 默认 = 静态混合布局**；Ninja + MSVC），Linux 用 `build\Linux`（WSL 已验证）；`release` / `debug` preset 共用 `build\Windows`，`static-hybrid` / `static-hybrid-debug` 是它们的 Windows 别名（见 §6.1.1） |
| 宿主产物 | `build\Windows\bin\PlugFoundry.exe`，插件在 `build\Windows\bin\plugins\`（平铺 DLL + 包目录插件）；`Release` 为**窗口子系统**（双击启动不弹控制台），`Debug` 为**控制台子系统**（调试 / 看日志用 Debug） |
| 自动更新助手 | `build\Windows\bin\PlugFoundryUpdater.exe`（独立控制台小 exe；由 `plugins/auto_update/CMakeLists.txt` 的 `PlugFoundryUpdater` 目标产出；打包脚本强制要求并打进便携包顶层）；更新数据在 `<PLUGFOUNDRY_DATA_DIR 或 %LOCALAPPDATA%\PlugFoundry>\updates\`（`state.json`/`result.json`/`updater.log`/`backups/`/`<版本>/stage`） |
| 静态混合产物 | `build\Windows\bin\`：根目录**零第三方 DLL**（/MD 系统 CRT 除外），普通插件平铺、唯一动态库集合在 `plugins\opencv_provider\runtime\`；两棵 vcpkg 树在 `build\Windows\vcpkg_installed`（主树）与 `build\Windows\vcpkg-opencv`（OpenCV 动态树）；便携包见 §6.1.1 |
| 配置文件 | `%LOCALAPPDATA%\PlugFoundry\config.json`（POSIX 路径 `~/.PlugFoundry`）；只认当前路径，不迁移/读取旧 `plugin-shot` 目录 |
| 日志 | `%LOCALAPPDATA%\PlugFoundry\logs\host.log`（UTF-8，中文会显示成乱码是编码问题，不是 bug） |
| 改名与兼容 | 产品 0.3.0 起更名 **PlugFoundry**（旧名 **Plugin-shot**，中文「插件工坊」）：可执行文件 `PlugFoundry.exe`、配置目录 `%LOCALAPPDATA%\PlugFoundry`、环境变量 `PLUGFOUNDRY_*`；旧数据目录/旧环境变量及配置迁移已删除，不再回退或读取。契约 `shot.*` / `SHOT_*` / `shot::` / `shot_module_entry` 与插件 id 是 **legacy 前缀，一律不改** |
| CLI | `--publish <topic> [--data/--expect/--fail/--timeout-ms]` 发布事件并等待结果（一次性，打印命中事件的 payload）/ `--settings` 打开设置页后常驻 / `--quit` / `--test-plugin <dll>` 离线插件自检 / `--help`；`--capture` / `--capture-region` / `--region` / `--window` / `--long-capture` / `--update-check` 是**插件贡献的别名**（`cli_command_list`；`--update-check` 由 auto_update 贡献，检查完成打印 `update.checked` JSON 后退出 0，失败退出 1） |
| 脚本插件 | `scripts/<id>/{metadata.json,main.lua}` 由原生插件 `script.host` 加载（Lua 5.5，**不需要编译**）；根目录默认 `<exe>/scripts`，可用 `PLUGFOUNDRY_SCRIPTS_DIR` 覆盖；改完发 `--publish script_host.reload` 生效；设置页「插件」页签的「脚本插件（script.host）」子组即时启停；SDK `scripts/` 自带 5 个示例（时间水印/马赛克/托盘命令/按日期归档/事件日志） |
| 插件热重扫 | 常驻期每 1.5s 轮询 `plugins/*.dll`（250ms 稳定窗口）：新增自动加载，删除/替换仅在没有已加载消费者时生效；手动 `--publish plugins.rescan`。坏 DLL 只 WARN 跳过（`SetErrorMode`，不弹框） |
| 插件 SDK | `bash tools/verify/build.sh --target package_sdk` → `dist/plugfoundry-sdk-<版本>-win64.zip`（核心包）+ `-opencv.zip`（可选叠加包）+ `plugfoundry-pipeline-sdk-<版本>-win64.zip`（0.2.0 新增流水线叠加包）；文档见 `document/README_SDK.md`、`document/AUTHORING.md` |
| 发布物料 | `powershell -File tools/package/make_host_package.ps1 -Version <版本>` → `dist/PlugFoundry-<版本>-win64.zip` + `.sha256` + `update.json`（自动更新清单；见 `tools/package/README.md`） |
| 契约头 | `include/plugin_api.h`（汇总头，只 include）＋ `include/plugin_api/*.h`（按主题的子头；纯 C、append-only、**当前 2.2**） |

最小验证（本机路径见 §8）：

```bash
# 构建（等价于 cmake --build build/Windows，带构建锁）
bash tools/verify/build.sh                 # 全量
bash tools/verify/build.sh --target tray   # 单个 target

# 端到端冒烟（在交互桌面上跑，会启动宿主）
powershell -NoProfile -ExecutionPolicy Bypass -File tools/verify/smoke_capture.ps1
```

---

## 1. 仓库地图

```
include/            宿主与契约头
  plugin_api.h        ★ ABI 契约汇总头（纯 C，只 include；正文在 plugin_api/）
  plugin_api/         ★ 契约正文，按主题一个子头（basics / interfaces / 各能力 / host_services /
                      module / abi_layout；不要嵌套子目录）
  plugin_api_export.h 导出宏（契约的一部分，随 SDK 导出）
  shot_plugin_helpers/ 插件侧 C++ 封装（每类一个头，汇总头只 include）
  PluginInstances/   宿主侧插件实例基类与 UIProvider（UI 生命周期需要）；处理器/采集/保存/库提供者只记类型，自检直接查 ABI 表
  host/              宿主内部头（**不导出进 SDK**；目录外的源码写 `#include "host/xxx.h"`）
    dllHandler.h / config.h / configItem.h / cliCommand.h / pluginManager.h / base.h
    hostRuntime.h（宿主编排：生命周期锁 + tick）
    hostServices.h / hostListCatalog.h / hostCapabilityBroker.h / hostConfigurable.h
    hostI18n*.h / hostRescan*.h / hostPluginRegistry.h / hostLogging.h
    plugin_meta.h / plugin_requirement.h / shot_semver.h / version.h.in
    pluginTest/      --test-plugin 自检头（pluginTest.h / pluginTestChecks.h）
src/                宿主实现 + main.cpp
  main.cpp          CLI / 一次性模式 / --test-plugin 入口（保持原位）
  host/             宿主实现（HostServices / PluginManager / HostRuntime …）
  pluginTest/       --test-plugin 自检实现（pluginTest*.cpp）
plugins/            16 个插件工程，各自独立 CMakeLists + metadata.json
  auto_update        Windows 便携包自动更新（Generic，仅 Windows；Alist/OpenList 更新源，libcurl/miniz/picosha2/nlohmann-json 静态链入；贡献 update_status_list、tray/cli/notify_type_list/i18n_source_list；独立 helper `PlugFoundryUpdater.exe`）
  capture_pipeline   截图流水线插件（id `capture.pipeline`；Generic，role=pipeline_host，consumes 采集/处理/保存；贡献 --capture 等别名与托盘两条命令）
  script_host        脚本插件宿主（id `script.host`；Generic，role=script_host；原生 Lua 5.5 解释器，加载 scripts/ 下的零编译脚本：processor 提供 image_processor、动作脚本贡献托盘/热键/CLI/配置）
  example_processor  一 DLL 两插件（image_processor）+ 贡献一条托盘命令
  opencv_provider    lib_provider（把 OpenCV 带进进程）
  screen_capture     shot.screen_capture（Windows GDI 多屏；Linux Wayland portal + PipeWire / X11 XShmGetImage + XFixes，均已真机验证，Linux 单显示器）
  image_saver        shot.image_saver（PNG/JPEG，stb）
  settings_ui        设置页（ImGui + GLFW + OpenGL3，跨平台；Windows / Linux 已验证）
  translator         外部语言包（Generic；扫描官方/用户目录，跨平台代码，Windows / Linux 已验证）
  tray               托盘（图标 + 数据驱动菜单；Windows Win32 托盘 + Linux StatusNotifierItem，Linux 顶栏已验证）
  region_selector    区域框选覆盖层（Windows 完整交互；Wayland 门户定格图 + 拖选；X11 GLFW 覆盖层 + XComposite 背景快照，均已真机验证，Linux 单显示器）
  hotkey             全局热键（Windows 用 RegisterHotKey；Linux 用 X11 XGrabKey 已验证，纯 Wayland 运行期降级为不注册）
  session_control    Linux Wayland 的 D-Bus 触发入口（Generic；代替全局热键；D-Bus 触发已在 Ubuntu 24/26 真机验证）
  long_capture       手动滚动长截图（Windows P1；真机完整交互已验证：选窗口 → 滚动 → HUD → 保存）
  clipboard          截图 → 剪贴板（Windows CF_DIB；Linux 走 X11 selection，已验证，Wayland 经 XWayland）
  notify             通用系统通知：notify.request（瞬态事件）+ notify_type_list 动态独立开关 + 内建截屏成功/失败通知（Windows Shell；Linux libnotify；旧通知配置键已全量删除）
document/           设计文档与文档索引（改代码必须同步，见 §4）；入口先看 INDEX.md；
                    插件作者入口是 AUTHORING.md / PLUGIN_TEST.md；脚本插件看 SCRIPTING.md，
                    SDK 示例库看 PLUGIN_TYPES.md；design/ 是设计冻结稿/历史方案（状态见其 README）
cmake/              构建规则（ShotPlugin.cmake / ValidatePluginMeta.cmake / export_sdk.cmake / package_sdk.cmake …）
tools/verify/       真机验证脚本（带构建锁的 build 包装 + clean 清理脚本 + e2e 冒烟，见 tools/verify/README.md）
tools/plugin_sdk/   SDK 模板（generic/image_processor/image_saver/lib_provider + pipeline/）+ 两个一句话 demo
                    （watermark/archive）+ examples/ 示例库（6 个原生示例 + index.json + fetch 脚本）
                    + scripts/ 5 个 Lua 脚本示例（时间水印/马赛克/托盘命令/按日期归档/事件日志）
                    + new_plugin.cmake 脚手架（-DTEMPLATE / -DEXAMPLE）+ 第三方许可证
tools/package/      宿主便携包打包脚本（dist/）
tools/opencv-dynamic/  静态混合布局的独立动态 OpenCV vcpkg 清单（triplet x64-windows，只装 opencv4；见 §6.1.1）
skills/plugfoundry-dev/   DSH 技能正文（下载 SDK→写插件→编译→自检→安装）
dsh-plugin-plugfoundry-dev/      可安装到 DeepSeek Harness 的插件 bundle（携带上面那份技能）
STYLE.md            ★ 代码风格与工程约定（硬约定）
```

---

## 2. 架构速览（改代码前必须懂）

**万物皆插件**：宿主只负责「扫描 → 校验 → 加载 → 调度」，一切能力都在 DLL 里。

> 平台状态见 [`document/PLATFORMS.md`](document/PLATFORMS.md)：**Windows 与 Linux（Ubuntu 24.04 X11 /
> Ubuntu 26 Wayland，单显示器）的核心链路都已真机验证**——采集/框选/保存/剪贴板/通知/热键（X11）/
> D-Bus 触发（Wayland）/设置页/语言包/托盘；Windows 本轮另确认区域截图悬停吸附、长截图完整交互、
> 通知点击与应用名、官方 zh-TW 语言包。Linux 默认目标是 Wayland，X11 为第二优先；两套分支
> （`screen_capture` 的 portal/ScreenCast 与 XShm/XGetImage、`region_selector` 的门户定格图与 GLFW
> 覆盖层、`hotkey` 的 `XGrabKey`、`session_control` 的 D-Bus 入口）都已实现并在真机跑过，
> `region_selector` 与 `screen_capture` 的 X11 分支也已联调。托盘（StatusNotifierItem + dbusmenu，
> 会话总线协议，Wayland/X11 都适用）已在 Ubuntu 顶栏验证，依赖 GNOME 的 Ubuntu AppIndicators 扩展
> （Ubuntu 默认自带，纯净 GNOME 需手动装）；`hotkey` 在纯 Wayland（取不到 X11 Display）运行期
> 降级为只提供列表与配置项、不注册并 WARN 指向 `session_control`；`long_capture` 仍只在 Windows
> 构建（真机完整交互已验证）。**仍未验证**：X11 多显示器 / 多 X screen / 负坐标；Wayland 窗口悬停
> （协议限制）；macOS 全部；CI 的 Linux / macOS job。改平台相关代码、CMake 跳过条件或根 README
> 平台段前先看矩阵。

```text
插件 DLL ──(唯一导出符号 shot_module_entry)──► ShotModule{get_info, create, destroy, query_interface}
                                                      │
                          查询能力：shot.image_processor / shot.screen_capture /
                                    shot.image_saver / shot.image_pipeline / shot.configurable /
                                    shot.lib_provider / shot.ui_provider
```

**六类宿主服务**（插件用 `host->query_interface(host_context, id, 1)` 取）：

| 服务 id | 作用 |
| --- | --- |
| `shot.host.config` | 宿主普通键值配置（低频，如窗口几何） |
| `shot.host.event_bus` | 进程内主题发布/订阅（**跨线程通信的唯一方式**） |
| `shot.host.plugin_lists` | **通用列表服务**：按 list id 返回 JSON 快照（只读） |
| `shot.host.plugin_registry` | 已安装插件清单 + 异步启停（热卸载） |
| `shot.host.capabilities` | **通用能力代理**（ABI 2.1）：按 interface id 枚举加载顺序里实现了它的插件，返回能力表；宿主不解释表内容（流水线插件靠它取能力） |
| `shot.host.board_msg` | 旧广播接口（保留，新代码用事件总线） |

**两条最重要的设计原则**（违反会被 review 打回）：

1. **数据形状不进 ABI**：新增一类 UI/宿主数据（菜单项、配置项、热键、目标列表……）＝
   定义一个新 **list id + JSON schema**，插件用 `lists.add` 注册、`lists.changed` 通知、
   `lists.update` 写值、`lists.commit` 提交。**不要新增 ABI 结构体或宿主服务**。
   详见 [`document/LISTS.md`](document/LISTS.md)。
2. **跨线程通信只走事件总线**：宿主按加载顺序直接调用插件能力（同一 worker 线程上的
   `image_processor` 链共享同一张 `ShotImage`，不经过总线），插件之间不直接互调；
   需要通知其它线程/插件时发事件，订阅回调只在宿主 main 线程执行。宿主不硬编码任何
   插件的能力细节。

**采集流水线**（0.2.0 起是插件 `plugins/capture_pipeline`，详见
[`document/CAPTURE.md`](document/CAPTURE.md) 与 [`document/PIPELINE.md`](document/PIPELINE.md)）：

```text
capture.request（事件，插件在 main 线程只入队） → 插件 worker 线程：
   经 broker 取 screen_capture 抓整屏 → 按 region 裁剪 → 所有 image_processor 依次处理
   → broker 取 image_saver 落盘
   → 发布 capture.done {path,width,height,processors} / capture.failed {stage,reason}
```

**宿主不再订阅 `capture.request`、不再有 `Host::CapturePipeline`**；`--capture` 等别名由插件
通过 `cli_command_list` 贡献，宿主只保留通用 `--publish/--expect/--fail`（见 §0 CLI）。

**ABI 2.2 的第二个入口 `shot.image_pipeline`**（由 `capture.pipeline` 提供）：长截图等
自己完成选区/抓帧/拼接的来源，把最终 BGRA8 `ShotImage` 同步提交给同一个 worker；它不经过
`screen_capture`、不做裁剪，但复用同一公共末端（全部 `image_processor` → 首个 `image_saver`
→ 发布一条 `capture.done` / `capture.failed`）。`long_capture` 已删除自有 PNG 保存器，
不再读 `image_saver` 配置，也不再自己发 `capture.*` 事件；普通 `capture.request` 路径不变。
`finalize` 另收 `const char* options_json`（UTF-8 JSON 对象，NULL/空白/`{}` 为默认）：
当前支持 `{"skip_processors":true}` 跳过全部处理器直接保存，`processors=0`；未知/错误
选项返回 1（不入队/不发事件）；以后扩展参数走 JSON schema，不再改 ABI 布局。

`capture.request` 负载三态（**别改**）：

- 空 / 非 region → 整屏采集；
- `{"mode":"region","region":{x,y,width,height}}` → 物理虚拟桌面像素，裁剪采集；
- `{"mode":"region"}`（无 region）→ **"请开始框选"**，流水线忽略不采集（region_selector 消费）。

---

## 3. 契约（ABI）规则

- 契约头是**汇总头 + 子头**：`include/plugin_api.h` 只 include，正文在
  `include/plugin_api/*.h`（basics / interfaces / 各能力 / host_services / module / abi_layout）。
  改契约 = 改对应子头，**不要**把内容塞回汇总头；子头之间用 `#include "plugin_api/xxx.h"`。
- 契约头 **只追加**：末尾加字段、加新 interface id + 新结构体；
  永不重排/改类型/删字段。破坏性变更才涨 `SHOT_ABI_MAJOR`（当前 2）；追加能力涨
  `SHOT_ABI_MINOR`（当前 2）。
- 每个跨边界结构体第一个字段是 `struct_size`；读取前用 `SHOT_HAS_FIELD`。
- `abi_minor`：追加能力时 +1；`cmake/ValidatePluginMeta.cmake` 要求
  **metadata.abimajor == 头文件 major** 且 **minor ≤ 头文件 minor**。
- 所有 interface id / 配置 key 约定登记在 [`document/ABI_POLICY.md`](document/ABI_POLICY.md)，
  加新的必须补表。
- 布局锚点：`include/plugin_api/abi_layout.h` 里的 `static_assert` 是 ABI 的机器可读副本
  （汇总头里最后 include），改结构体必须同步。
- 构建期脚本按文本读契约（`cmake/ReadContractHeader.cmake` 拼接汇总头 + 全部子头），
  所以子头里的宏名/字面量格式不能随便改，`plugin_api/` 下也不要再嵌套子目录。

---

## 4. 硬性工作规则（用户会亲自 review）

1. **STYLE.md 是硬约定**：中文注释解释"为什么"、Doxygen、4 空格/K&R/`if (`、≤120 列、
   UTF-8 + LF、一个类一个头文件、`.cpp` 按职责拆分（>500 行就该拆）、所有类成员函数必须在
   `.h` 里声明（匿名命名空间内部辅助函数除外）。
2. **改代码必须同步改文档**（STYLE §9.1 矩阵）：`document/*.md`、根 `README*.md`、
   插件自己的 `README.md` 一起改；接口/行为变化还要改 `ABI_POLICY/LISTS/EVENT_BUS` 等。
3. **未完成的事写成代码里的 `// TODO:`**，不要写在文档里；做完就删掉那行（STYLE §5.2）。
4. **不要自动 `git push`**。改完 → 构建/验证 → `git add` 具体文件 → 本地 commit（中文说明）
   → 把 hash 和摘要告诉维护者，**推送由维护者手动执行**。
5. 提交时**排除 `build_number.txt`**（每次构建自动 +1，是构建脚本改的，不是你的改动）。
6. 不提交 `build/`、`sdk/`（已在 `.gitignore`）。
7. **不要为了消 bug 去"优化"已经写死原因的地方**（例如覆盖层窗口 +1px、GLFW 延迟初始化、
   隐藏用条件变量），代码注释里都写了真机实测原因，改了会复现历史 bug。

---

## 5. 常用修改配方

### 5.1 给插件加一个配置项

1. 插件内 `ShotConfigDesc` 数组加一项（`kind` 用 `SHOT_CONFIG_KIND_*`）；
2. `get_config/set_config` 里处理这个 key（不认识的 key 必须返回负值、不影响其它项）；
3. 值一律字符串；范围类只对 INT/FLOAT 有意义；PATH 项用 `options="directory"` 或 `"file"`
   指定"浏览…"弹哪种对话框（不写则按当前值推断）；STRING 项可以写 `options="hotkey"`，
   设置页会把它渲染成"当前组合键 + 录入…"控件（见 `document/SETTINGS.md` §6）；
4. 什么都不用改宿主：它会自动出现在 `config_list` → 设置页出现一节。
5. 插件 README 的配置表 + 根 README 状态表（如果是一眼可见的行为）。

### 5.2 给托盘菜单加一项（插件零代码之外的推荐做法）

在插件 `init/create` 后发布一条事件即可：

```cpp
shot::EventBus(host).publish("lists.add", R"json({
  "list":"tray_command_list","owner":"<自己的插件 id>",
  "items":[{"id":"my.command","label":"显示名","event":"some.topic","data":"","order":50}]
})json");
```

宿主校验 `owner` 必须是"当前已加载的插件 id"；同 `(list,owner,id)` 覆盖；`order` 缺省 1000；
点击时托盘只 `publish(item.event, item.data)`。插件卸载时宿主自动清掉它的贡献。
条目的 `label` 可以写文本 key（推荐用命令 id 作 key），宿主会把列表级 owner 注入每条
条目，托盘按 `display(owner,label)` 用 `i18n_list` 解析（`document/I18N.md`）；写中文
字面量的老插件照常显示。**core 预置项自 0.2.0 起只剩「打开设置」「退出」两条**，截图/区域
截屏两条由 `plugins/capture_pipeline` 自己贡献，别再往宿主里加截图语义的托盘项。

### 5.3 给功能加热键 = 贡献 hotkey_list 条目，不要自己注册

全局热键只有 `plugins/hotkey`（`hotkey.main`）一个 provider 负责注册；功能插件只贡献数据：

```cpp
shot::EventBus(host).publish("lists.add", R"json({
  "list":"hotkey_list","owner":"<自己的插件 id>",
  "items":[{"id":"long_capture.start","combo":"Ctrl+Alt+L",
            "event":"long_capture.start","data":"","label":"long.config.hotkey.label"}]
})json");
```

- `id` 在 owner 内唯一，**同时是设置页配置键** `hotkey.main/<id>`，所以不同 owner 之间
  也应避免同名（冲突时先到者生效并 WARN）；发布后不要改；
- `combo` 是默认组合键（语法见 `plugins/hotkey/include/hotkey_binding.h`）；用户在设置页
  改过的值存 `hotkey.main/<id>`，key 不存在或非法时回落到 `combo`；
- `event` / `data` 是按下时发布的事件主题与负载（`data` 空串 = 空负载）；
- `label` 是设置页显示文本 key（i18n，缺省用 `id`）；设置页按 `display("hotkey.main", label)`
  解析（配置项 owner 是 provider），所以贡献方自己的 key 要么配 `target:"hotkey.main"` 的
  i18n 译文，要么直接写中文字面量；
- provider 在 `lists.changed` 后重读快照并**整批重注册**，注册顺序 = 列表顺序；插件卸载时
  宿主自动清掉它的 `hotkey_list` 条目；
- `hotkey_list` 增删时宿主会在同一轮重建 `config_list`，设置页立刻出现/消失对应热键条目，
  不需要重启宿主或手动刷新；
- **不要**在功能插件里自己调用 `RegisterHotKey`，也不要为热键新增 ABI 结构体/宿主服务；
  完整 schema 与运行时语义见 `document/LISTS.md` §5.5。

### 5.4 新增一类 UI 数据（新 list）

1. 在 `document/LISTS.md` §5.9 登记新 list id + JSON schema；
2. 提供方用 `lists.add` 注册、变化时（数据变化后由宿主）发 `lists.changed`；
3. 消费方读 `shot::PluginLists(host).json("<list id>")`；
4. 需要写值就定义 `lists.update` 语义并在宿主 `HostListCatalog` 里实现对应分支
   （**只允许宿主 main 线程处理**）。
5. 需要命令行入口就贡献 `cli_command_list` 条目（`document/LISTS.md` §5.7），**不要**改
   宿主 CLI；`--settings` / `--quit` / `--publish` / `--test-plugin` / `--help` 是保留名。

### 5.5 新建一个插件

照抄 `plugins/image_saver`（最干净的样板）：

```text
plugins/<name>/{CMakeLists.txt, metadata.json, README.md, include/, src/}
```

- `CMakeLists.txt` 用 `shot_add_plugin(<target> METADATA metadata.json SOURCES ... INCLUDE_DIRS include)`
  （Windows-only 插件先判断 `if(NOT WIN32)` → `set(SHOT_PLUGIN_SKIPPED TRUE PARENT_SCOPE)` + `return()`）；
- `metadata.json`：`abi` 与契约头一致、`interfaces` 必须是契约里真实存在的 id、`requires` 写
  `core>=0.1.0`；
- `src/plugin_entry.cpp` 是唯一导出 `shot_module_entry` 的 TU，ABI 胶水只放这里；
- 纯订阅者/纯配置插件（只声明 `shot.configurable`）也能加载——宿主会按 `PluginType::Generic`
  包装（**前提是有 metadata**）；订阅必须在 `create` 做、`destroy` 里退订。

### 5.6 新增一种能力（ABI minor +1）

1. 契约头：新 interface id 宏加进 `plugin_api/interfaces.h`，新 `...V1` 结构体加进对应的
   能力子头（`plugin_api/*.h`，末尾定义、带 `struct_size`），布局 `static_assert` 加进
   `plugin_api/abi_layout.h`；汇总头 `plugin_api.h` 只 include，不用动；
2. `SHOT_ABI_MINOR` +1；所有插件 `metadata.json` 的 `abi.minor` 可以不跟（校验只要求 ≤）；
3. `document/ABI_POLICY.md` §4/§6 登记；
4. 宿主 `PluginManager::createPlugin` 识别能力并记 `PluginType`；只有 UI 能力需要 `UIProvider` 包装（init/deinit），处理器/采集/保存/库提供者不建包装，自检时直接查 ABI 表；
5. 新插件实现它并在 README 写清线程/返回码语义；同步把新 `shot.*` id 加进
   `src/pluginTest/pluginTestChecks.cpp` 的 `isKnownInterface`（否则 `--test-plugin` 会对
   metadata 报 WARN，即使宿主运行时不解释接口表）。

### 5.7 UI 插件的热卸载要求（硬要求）

`deinit` 返回前必须：停线程 → 销毁窗口 → **`UnregisterClassW` 注销窗口类**（类属于进程，
不随 DLL 卸载消失，不注销会在禁用→启用后踩悬空 WndProc，历史上崩过）→ 退订事件总线 →
join。`host.shutdown` 事件要先响应。

### 5.8 在宿主之外开发一个插件（离线 SDK，不需要宿主源码）

面向第三方/用户/AI 的标准流程（细节见 [`document/AUTHORING.md`](document/AUTHORING.md)）：

1. 拿到 SDK：`bash tools/verify/build.sh --target package_sdk` → `dist/plugfoundry-sdk-<ver>-win64.zip`
   （核心包；用 OpenCV 再解压 `-opencv.zip` 的 `opencv/` 到 SDK 根；写流水线再加解压
   `plugfoundry-pipeline-sdk-<ver>-win64.zip` 的 `pipeline/` 到 SDK 根）；
2. 用 SDK 自带脚手架：`cmake -DTEMPLATE=generic -DDEST=<工程目录> -DPLUGIN_ID=<作者.功能> ... -P <SDK>/tools/new_plugin.cmake`
   （核心模板：`generic` / `image_processor` / `image_saver` / `lib_provider`；
   流水线模板 `pipeline_host` 在 **pipeline 叠加包**里（`<SDK>/pipeline/templates/pipeline_host/`），
   解压叠加包后传 `-DTEMPLATES_DIR="<SDK>/pipeline/templates"`（或直接把模板绝对路径传给
   `-DTEMPLATE`）；`demos/` 里有两个完整示例）；
3. 构建：`cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DSHOT_SDK_ROOT=<SDK>` + `cmake --build build`；
   SDK 自带 nlohmann/stb（`third_party/include`），**不要** `find_package` 或装 vcpkg；
4. 自检：`PlugFoundry.exe --test-plugin build/bin/plugins/<target>.dll --json-out report.json`
   （真实宿主加载路径 + 隔离数据目录；PASS/FAIL/SKIP + JSON；见 `document/PLUGIN_TEST.md`）；
5. 安装：把 DLL 放进宿主 `plugins/` 并重启（新插件默认启用；只有 `plugins.disabled` 里的禁用）。

发布 SDK 时注意：`sdk/` 是 gitignored 的生成物，改 `document/*.md`、`templates/`、`skills/`
后必须重跑 `package_sdk`，否则发布包里的文档/模板是旧的（`manifest.files[]` 有哈希但不会自动重跑）。

### 5.9 新增/修改自检检查项

自检代码在 `src/pluginTest/*.cpp`（`--test-plugin` 入口在 `src/main.cpp`）。检查项按
`metadata.` / `host.` / `capability.` / `config.` / `list.` / `events.` 前缀命名，新增时：
1. 在 `include/host/pluginTest/pluginTest.h` 的报告结构里沿用现有 `PluginTestCheck`（不要新增 ABI 结构体）；
2. 检查要"能行动"：FAIL 的 detail 必须写清是哪个文件/哪个字段/期望什么；
3. UI 类、需要交互桌面的检查默认 SKIP，不要在无头环境里判 FAIL；
4. 加完用 `tools/verify/smoke_plugin_test.ps1` + 一个故意写坏的示例 DLL 回归。

### 5.10 新增一条流水线（消耗其它插件能力，不改宿主）

截图流水线是第一个样板（`plugins/capture_pipeline`），完整步骤/伪代码/常见错误见
[`document/PIPELINE.md`](document/PIPELINE.md) §5、§7。要点：

1. 新插件包，metadata 写 `role: "pipeline_host"`、`consumes: [<要消费的 interface id>...]`、
   `interfaces: []`、`requires: ["core>=0.2.0"]`、`abi.minor: 1`；
2. worker 线程里用 `shot.host.capabilities` 的 `count/get` 取提供者表，**每次执行重新取**；
3. 订阅自己的入口主题（不要复用 `capture.request`），发布自己的结果主题（不要冒用
   `capture.failed` 的 stage 语义）；回调只入队，执行放 worker；
4. 入口用 `cli_command_list` / `tray_command_list` / `hotkey_list` 贡献，**不要改宿主 CLI**；
5. `consumes` 会让宿主做三件事：提供者先加载、**禁用入口时先确认再一并禁用它的阶段子插件**
   （子插件 = 该插件 `consumes` 命中且只被它使用的已加载提供者；`role: script_host` 的
   脚本运行时宿主不列入，它提供接口只是代理脚本能力、不是入口专用阶段插件；
   **禁用子插件本身不级联、不被拒绝**，入口运行期按既有路径报 `capture.failed`；
   `plugin.error.required_by` 已删除）、退出/卸载时消费者先于提供者销毁——这是流水线执行
   安全的前提。

### 5.11 写一个脚本插件（零编译，不走 SDK）

1. **先判断该写脚本还是原生插件**：一次性像素效果 / 截图后动作 → 脚本插件；换采集/保存、
   做 UI、写流水线、用第三方库、高性能/全图处理 → 原生插件（对照表见
   [`document/SCRIPTING.md`](document/SCRIPTING.md) §1）；
2. 脚本包 = `<脚本根>/<id>/{metadata.json,main.lua}`；脚本根默认 `<exe>/scripts`，开发期用
   `PLUGFOUNDRY_SCRIPTS_DIR` 指向测试目录（不要写进 `plugins/`）；
3. processor 脚本：metadata 写 `provides: ["shot.image_processor"]`，`main.lua` 定义全局
   `process(img)`；动作脚本：`host.on("capture.done", ...)` + 可选 `host.lists.add`
   贡献托盘/热键/CLI/i18n；配置项写在 `metadata.config`，脚本里用 `host.settings.*` 读写；
4. 验证：先用 Python 校验 JSON；再跑
   `PLUGFOUNDRY_SCRIPTS_DIR=<测试目录> PlugFoundry.exe --test-plugin plugins/script_host.dll`
   （可加 `--keep-data` 保留隔离日志）看脚本加载/failed 原因；改完发
   `--publish script_host.reload`；
5. 交付：整个 `<id>/` 目录拷进用户 `scripts/` 即可（不编译、不打包 DLL、不改宿主）。
   完整 API、`img` 边界、线程与错误处理见 [`document/SCRIPTING.md`](document/SCRIPTING.md)。

---

## 6. 构建与验证

### 6.1 构建

仓库里已固化构建包装脚本 `tools/verify/build.bat`（vcvars + cmake）与 `tools/verify/build.sh`（加构建锁）：

```bat
@echo off
cd /d "%~dp0..\.."
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
"D:\src\cmake\bin\cmake.exe" --build build/Windows %*
exit /b %ERRORLEVEL%
```

在本会话的 shell 里**不能直接 `cmd //c`**（会被包装吃掉参数），统一用：

```bash
powershell.exe -NoProfile -Command "& '.\tools\verify\build.bat' --target tray 2>&1 | Select-Object -Last 40; exit \$LASTEXITCODE"
```

`tools/verify/build.sh` 只是给上面这条命令加了**构建锁**（多个 agent/终端共用同一个
Ninja 目录时必须串行；锁目录 `build/.build-lock` 里写 PID，能自动清理过期锁）。用法：
`bash tools/verify/build.sh [cmake --build 的参数]`，**调用时给足超时**（默认 2 分钟不够，
建议 600000ms）。脚本自己识别 WSL / Git Bash / MSYS 并把仓库根转成 Windows 路径
（WSL 用 `wslpath -w`，Git Bash 用 sed），参数逐个透传，路径含空格/引号也能用。

清理 gitignored 产物用 `tools/verify/clean.ps1`（**只删仓库内路径**；默认只清
`build/verify/`、`build_number.txt`、仓库根 `*.obj`、`sdk/`、`dist/sdk/`，
`dist/*.zip` 发布资产保留；加 `-All` 才删 `build/Windows`、`build/Linux`）：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools/verify/clean.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File tools/verify/clean.ps1 -All
```

#### 6.1.1 静态混合布局（Windows 默认；宿主/普通插件全静态 + 仅 OpenCV 动态）

**Windows 的 `debug` / `release` preset 就是静态混合布局**（构建目录 `build\Windows`）：
主依赖走 `x64-windows-static-md`（静态库 + /MD 动态 CRT），宿主与普通插件全部静态链接；
OpenCV 走独立的动态 vcpkg 树（triplet `x64-windows`），运行时只出现在包目录
`plugins\opencv_provider\runtime\`。`static-hybrid` / `static-hybrid-debug` 保留为
`release` / `debug` 的 Windows 别名（同一构建目录、同一配置）。

目标布局：

```text
build\Windows\bin\
  PlugFoundry.exe            # spdlog/fmt/nlohmann 等静态链接；根目录零第三方 DLL（/MD 系统 CRT 除外）
  plugins\*.dll              # 普通插件，各自静态链接 glfw3/nfd/imgui/lua 等
                             #   其中 script_host.dll 静态链接 Lua 5.5（bin 根目录没有 lua.dll）
  plugins\opencv_provider\
     opencv_provider.dll     # 唯一动态库提供者
     runtime\                # 唯一动态库集合：opencv_*.dll + jpeg/png/tiff/webp/z 等
  files\
```

构建（首次配置会自动装两棵独立 vcpkg 树，清单里的 lua 作为静态包装进主树；
需要 `VCPKG_ROOT`；逻辑见根 CMakeLists §15.1）：

```bash
cmake --preset release                  # 或 cmake --preset debug（共用 build/Windows，切换会重建）
bash tools/verify/build.sh              # 带构建锁；等价 cmake --build build/Windows
```

- 主树：`build\Windows\vcpkg_installed`，triplet `x64-windows-static-md`，
  清单是根 `vcpkg.json`（**不含 opencv4**）。
- OpenCV 树：`build\Windows\vcpkg-opencv`，triplet `x64-windows`，清单是
  `tools/opencv-dynamic/vcpkg.json`；缺失时配置期自动 `vcpkg install --x-install-root`
  （可用 `-DSHOT_OPENCV_DYNAMIC_AUTO_INSTALL=OFF` 关掉后按提示手动装）。
- 加载：包目录插件（`plugins/<pkg>/`）在 LoadLibrary 前把 `<pkg>/runtime` 加进 DLL 搜索路径
  （`include/host/dllHandler.h` + `src/host/pluginManager.cpp`）；平铺插件行为不变。
- `--test-plugin` 支持包目录插件：被测 DLL 在包目录里时按 `<pkg>/<dll> + <pkg>/runtime/`
  结构复制进隔离目录，宿主按同一布局加载。
- script_host（0.3.0）：vcpkg `lua` 在 `x64-windows-static-md` 下是静态库，直接链进
  `plugins/script_host.dll`；**bin 根目录不会出现 lua.dll**（CMake 按导入目标 TYPE 判断，
  只有 SHARED_LIBRARY 才 POST_BUILD 拷 lua.dll）。
- 插件目录热重扫（0.3.0）对包目录同样生效：运行期新增/替换/移除 `plugins/<pkg>/` 会被
  `Host::scanPluginFiles`（下探一层、跳过 `runtime/` 依赖）识别，加载走 `acquireModule`
  的包 runtime 搜索路径；有已加载消费者时整包跳过并 WARN。
- OpenCV 插件只 Windows 构建：`SHOT_ENABLE_OPENCV` 在 Windows 默认 ON，Linux/macOS 默认 OFF；
  需要 OpenCV 的非 Windows 构建可自行 `-DSHOT_ENABLE_OPENCV=ON` 并提供系统 OpenCV。
- 实测（本机 18 核、vcpkg 二进制缓存已预热；合并到 main 后重测）：`cmake --preset release`
  配置 9.6–13.4s（两棵树已就位），全量构建 146 个 target / `-j10` **93s**；`--preset debug`
  配置 9.0s、`bash tools/verify/build.sh` 全量 Debug 构建 exit 0。产物 `bin` ~18MB、
  便携包约 7.7 MB（14 个插件：13 平铺 + opencv_provider 包目录，顶层另含
  `PlugFoundryUpdater.exe` 与 `update.json`；测试包 `PlugFoundry-0.9.0-win64.zip` 为
  8,068,648 字节）。与旧 x64-windows 动态布局
  （备份在 `build/verify/legacy-dynamic-backup/`：根目录 25 个 DLL / 12.3MB、exe 0.89MB）
  相比：**根目录 DLL 25→0**、exe +0.20MB、平铺插件合计 +0.29MB，`bin` 总字节基本持平。
- 旧的 `x64-windows` 动态 triplet **不再是受支持的运行时布局**：`copy_dlls` 不再把普通依赖
  拷到 `bin/`，配置期会打 WARNING（`cmake/copy_runtime_deps.cmake` 顶部有说明）；
  需要过渡时按 legacy 分支自行恢复拷贝逻辑，或继续用旧 tag 构建。
- `tools/verify/build.sh` / `build.bat` 仍直接构建 `build\Windows`，根 `bin` 路径没变；
  脚本会按当前 configure 的配置（Release/Debug）构建，切换配置要先重新 `cmake --preset`。
- 本轮静态混合布局验证覆盖：`--help`、截图链路（PNG 落盘、脚本 processor `processors>0`）、
  `--test-plugin example_processor` / `opencv_provider`（包目录）/ `script_host`
  （带 `PLUGFOUNDRY_SCRIPTS_DIR` demo 脚本）、`--settings`、便携包解压运行、插件目录热重扫
  （平铺 + 包目录 + 消费者跳过 + opencv_provider 运行期增删）、SDK
  `export_sdk`/`package_sdk`（docs 含 SCRIPTING.md、examples 6 个原生示例 + scripts 5 个
  Lua 示例）。验证脚本在
  `build/verify/` 下（一次性、不入库）。



### 6.2 冒烟 / e2e 脚本

常用验证脚本已固化在 `tools/verify/`（用法与断言语义见 `tools/verify/README.md`）：

| 脚本 | 验证内容 |
| --- | --- |
| `build.sh` / `build.bat` / `run.bat` / `common.ps1` | 构建包装、脚本运行器与公共辅助函数（不是独立用例） |
| `clean.ps1` | 清理 gitignored 产物：`build/verify/`、`build_number.txt`、仓库根 `*.obj`、`sdk/`、`dist/sdk/`（保留 `dist/*.zip`）；`-All` 才删 `build/Windows`、`build/Linux`（只删仓库内路径） |
| `smoke_capture.ps1` | `--publish capture.request --expect capture.done --fail capture.failed`：exit 0、解析 stdout 的 `capture.done` JSON 取 `path` / `width` / `height`，再校验 PNG 落盘且尺寸 = 物理虚拟桌面 |
| `smoke_cursor_capture.ps1` | 抓屏合成鼠标光标：光标两个位置各截一张（`--capture` 别名），比对对应区域像素差异且尺寸 = 物理虚拟桌面 |
| `smoke_settings.ps1` | `--settings`：设置窗口出现、能截到画面、日志有"设置窗口已显示"、无 error（窗口查找语言无关） |
| `e2e_hotkey_capture.ps1` | 常驻 + 配置里的截屏热键 → 采集落盘（hotkey + capture.pipeline + 保存；日志锚点 `已保存`） |
| `e2e_clipboard.ps1` | 截图后系统剪贴板里有一张图（CF_DIB） |
| `smoke_settings_i18n.ps1` | 多语言：`core/language=en-US` / `zh-CN` 两次启动设置页，标题/截图/日志锚点（`界面语言 = <tag>`），备份恢复 config |
| `smoke_i18n_translator.ps1` | 外部语言包：翻译插件扫描官方/用户目录，`@language/` 与 `target` 条目、用户包优先级、坏包只 WARN（与翻译插件同期新增） |
| `smoke_region_window.ps1` | 区域框选：悬停窗口吸附、单击截窗口（尺寸 = DWM 扩展边界）、拖动选区尺寸、边框/折角主题色（脚本设非默认 `#BF5AF2` 做像素抽检）；自己开关目标窗口并恢复 config |
| `smoke_plugin_test.ps1` | 插件自检：`--test-plugin` 对 `example_processor.dll` exit 0、JSON `result=pass`、plugins ≥ 2；负例（不存在的 DLL）exit 2。**唯一不杀宿主、不碰用户 config 的脚本** |

脚本插件与插件热重扫**没有独立的冒烟脚本**（本轮也没新增）：脚本宿主用
`--test-plugin plugins/script_host.dll` 走真实加载路径，脚本目录用 `PLUGFOUNDRY_SCRIPTS_DIR`
指向 `build/verify/script-demo`（开发期示例，不入库），`--keep-data` 保留隔离日志
（命令见 [`document/SCRIPTING.md`](document/SCRIPTING.md) §12.3）；热重扫手动验证是
`--publish plugins.rescan` 后看日志 `Plugin rescan: ...` 与设置页是否刷新。

> **CI 产物**：CI 现在会在三平台构建完成后上传 artifact（`plugfoundry-<platform>-release`，
> 即 `build/<platform>/bin` 的 zip；Windows 另有 `plugfoundry-windows-dist-<版本>`，含宿主便携包
> 与 SDK 包，名称与内容见 `.github/workflows/cmake.yml`）。但 Linux / macOS 的 artifact 只是编译
> 产物打包，依赖构建目录里的 vcpkg 运行库（RPATH 指向构建目录），**不能直接跨机运行**；需要
> 可运行产物时用 Windows 包或按 §6.1 从源码构建。

运行方式（**必须带 `-ExecutionPolicy Bypass`**，原因见 §7 第 15 条）：

```bat
tools\verify\run.bat smoke_settings.ps1
:: 或
powershell -NoProfile -ExecutionPolicy Bypass -File tools/verify/smoke_settings.ps1
```

`build/verify/` 里还留着开发期的一次性探针脚本（托盘点击、区域框选、DPI 探针、假宿主
harness 等），**不入库**，换机器会丢；需要时按同样思路重写一个。

运行宿主的脚本大多会**杀掉已有宿主进程**、写 `config.json`，所以：

- **同一时间只允许一个 agent/终端跑宿主 e2e**（互相抢焦点/抢 config/被 kill_running 杀掉，
  结果不可信）；
- 跑前确认 `build/Windows/bin/plugins/` 里**没有别人的临时探针 DLL**（探针会污染菜单/配置/退出流程；
  社区约定：验证完立刻删）。

---

## 7. 已踩过的坑（真机血泪，改动前务必读）

1. **全屏覆盖窗口不要"刚好等于显示器尺寸"**：尺寸与显示器完全相等时 Windows 会判定为全屏窗口、
   走 fullscreen optimization，表现为显示/隐藏闪一下，进程退出后甚至留下黑色残影（要重启 dwm）。
   修法：窗口比显示器**每边大 1px**（`kOverlayOversize`，见 `plugins/region_selector`）。
2. **不要用透明帧缓冲做覆盖层**：`GLFW_TRANSPARENT_FRAMEBUFFER` 首次可用，`hide→show` 一轮后
   DWM 合成失效 → 整屏黑 + 只剩十字线。现在的做法是"先截桌面快照当背景的不透明窗口"。
3. **不要 hide/show 覆盖层来消闪**：`ShowWindow`/`HideWindow` 触发 DWM 过渡动画，同样闪；
   而且"挪到屏幕外代替隐藏"会让 DWM 留下残影。目前用**普通 hide/show + 尺寸 +1px**。
4. **GLFW 全局 helper window 只属于"第一个 `glfwInit` 的线程"**：`glfwPostEmptyEvent` 只唤醒那
   个线程。所以后加载的插件**不要**在启动阶段 init GLFW，否则 settings_ui 的 `stop()` 永远等不到
   唤醒，宿主退出卡 30s。region_selector 因此延迟到第一次框选才初始化 GLFW，隐藏态用条件变量唤醒。
5. **DPI**：宿主 `main()` 最先声明 `PER_MONITOR_AWARE_V2`；采集插件再对线程做
   `SetThreadDpiAwarenessContext` 兜底。坐标一律物理像素，`content scale` 只放大字号、**绝不乘坐标**。
6. **窗口类属于进程，不随 DLL 卸载**：UI 插件 deinit 必须 `UnregisterClassW`，否则热卸载→重新加载
   会踩已卸载代码里的 WndProc（0xC000041D，历史上崩过）。
7. **`kill_running.bat` 会在链接前杀掉正在运行的 `PlugFoundry.exe`**：并行验证/构建时会误杀别人的
   e2e，这不是崩溃。
8. **多 agent 共用一个构建目录**：任何一方写了"引用了不存在源文件"的 CMakeLists，全仓 configure
   都会失败（报 `shot_add_plugin` / `Cannot find source file`）。写 CMakeLists 时保持可配置。
9. **CMake `if(NOT CMAKE_MATCH_1)` 会把字符串 "0" 当假**：曾导致 `SHOT_ABI_MINOR 0` 报"契约头里
   找不到"，已改为 `if(NOT _m)`。
10. **文件系统大小写**：NTFS 不区分大小写，`include/PluginManager.h` 曾与代码里的
    `#include "pluginManager.h"` 不一致，Linux 干净 checkout 才炸（已改 git 跟踪名）。
11. **PowerShell 5.1 读 UTF-8 脚本需要 BOM**：否则中文串变乱码、语法报错。新写 `.ps1` 一律
    **UTF-8 + BOM + CRLF**；`.bat` 只写英文注释。
12. **GDI 截屏对 layered/透明窗口不可靠**：用截图验证覆盖层效果时，"看着没变"可能是抓取问题而不是
    没渲染，优先看日志（`region_selector` 会打印"已截取覆盖层背景"）。
13. **`--publish` / 别名的一次性模式**必须在退出前 `dispatchEvents()` 一轮，否则剪贴板/通知类
    订阅者收不到 `capture.done`；旧 `--capture` 的这条行为已由通用 CLI 继承，勿回退。
14. **config.json 会被多个宿主进程整文件覆盖**：并行跑宿主时测试配置会被互相踩，验证脚本要
    备份/恢复，测完确保 `plugins.disabled` 等恢复原值。
15. **PowerShell 执行策略会拒跑"新建目录"里的脚本**：本机 `RemoteSigned`，但仓库里新建的
    `tools/`、`scripts/` 下的 `.ps1` 会被判"not digitally signed"（`build/` 反而不受影响）。
    统一用 `-ExecutionPolicy Bypass` 启动：`tools\verify\run.bat <script>` 已包好。
16. **cmd 批处理括号块里的 `%VAR%` 在整块解析时展开**：`tools/verify/build.bat` 曾把
    vcvars 调用包在 `if not defined VCINSTALLDIR ( ... call "%VSPATH%\..." )` 里，for 循环
    set 的 `VSPATH` 在解析整块时还是空串 → vcvars 从未执行 → 所有编译报
    `C1083: 无法打开包括文件: "cstdint"`。修复：改用 `goto` 流程，别把 `set`/`call`
    包进括号块（或 `setlocal EnableDelayedExpansion` + `!VAR!`）。
17. **Win11 会把裸按 PrintScreen 交给系统截图工具**：默认开启的「设置 → 辅助功能 → 键盘 →
    使用 Print Screen 键打开截图工具」会先消费掉裸 PrintScreen，`RegisterHotKey(VK_SNAPSHOT)`
    虽然返回成功，但 `WM_HOTKEY` 不会到达插件（本机实测：keybd_event/SendInput 各种方式都不行）。
    带修饰键的 `Ctrl+PrintScreen` 等不受影响（实测能触发并落盘）。hotkey 插件注册裸
    PrintScreen 时会打 WARN；要用裸键需关闭该 Windows 设置。
18. **改公共/窗口 Impl 头文件后必须确认相关 TU 真的重编了**：用 `cp` 恢复源码、或从备份拷回文件时
    mtime 可能不变，ninja 会认为对象是最新的而不重编 → 不同 TU 看到的 `RegionWindow::Impl` 布局
    不一致，真机表现是"某个字段读出垃圾值、行为诡异回归"（本项目遇到过：`panelInsets` 被读成
    1/2560/1600，Windows 全屏误命中，区域截图永远整屏）。改结构体/头文件后如果出现无法解释的
    回归，先 `cmake --build <dir> --clean-first` 全量重建（注意 `--clean-first` 配合单 target 会
    把宿主 exe 删掉，之后必须再跑一次全量 build）。本轮再次踩中：`ninja -t deps` 显示所有
    `settings_ui` 对象的 `#deps 0`（编译器头文件依赖没有被记录），只改 `settings_panel_impl.h`
    后旧 `settings_form/...obj` 不会重编；`--settings` 打开时在 VCRUNTIME 访问违例
    （0xC0000005，仅当 auto_update 提供更新状态块时触发），全量 `build.sh --clean-first`
    后恢复。判断“ninja 说 no work”不等于对象已跟上头文件布局；涉及 Impl/结构体改动直接全量
    重建最稳。
19. **X11 没有 `MOD_NOREPEAT` 等价物**：Windows 的 `RegisterHotKey` 可以带 `MOD_NOREPEAT`，
    X11 的 `XGrabKey` 没有对应标志——`plugins/hotkey` 在 X11 上按住热键会按服务器的自动重复
    连续触发。这是已知差异，不要据此判断注册失败（见 `plugins/hotkey/README.md` §10）。
20. **SDK 的第三方头必须整树拷**：nlohmann-json 的 `json.hpp` 是多文件入口，只拷单个文件编不过
    （`C1083: nlohmann/adl_serializer.hpp`）；stb 是扁平的 `stb_image_write.h`，不是 `stb/` 目录。
    `export_sdk.cmake` 已从 vcpkg 抽取整树，**不要**为了"减小 SDK 体积"删 `third_party` 里的文件；
    改 SDK 后必须重跑 `package_sdk` 并用解压出的 zip 重新做一次离线编译验证。
21. **多构建目录共用 vcpkg 依赖时不能写死 `CMAKE_BINARY_DIR/vcpkg_installed`**：CI/Release 构建会
    用 `-DVCPKG_INSTALLED_DIR=<另一份构建>` 复用已装好的依赖，copy_dlls / 剪枝 / RPATH 都走
    `SHOT_VCPKG_INSTALLED_DIR`（根 CMakeLists §5.1）；写死会报"运行时依赖目录不存在"（本机
    Release 构建实测踩过）。`shot_add_plugin` 的 `SHOT_DEP_SCAN_DIRS` 同理。
22. **`--test-plugin` 必须用与插件同配置的宿主**：Debug 插件只能用 Debug 宿主自检（`/MD` 与 CRT
    不匹配时加载会失败），JSON 里 `build.type` 会写明 Debug/Release；跨配置失败不是插件 bug。
23. **MSYS bash 里不要 `cmd //c` 调批处理**：参数会被 MSYS 吞掉（表现为只打印 cmd banner、命令没跑）。
    统一 `powershell.exe -NoProfile -Command "& 'D:\...\x.bat'; exit \$LASTEXITCODE"`（与 §6.1 一致）。
24. **受限令牌 / 沙箱环境启动后"功能全坏"不是包坏了**：从某些 agent 终端或受限令牌 / 沙箱
    环境启动宿主时，会出现 `File logging disabled`、`Failed to open config file for writing`、
    `Shell_NotifyIconW NIM_ADD 失败`、截图保存失败、剪贴板为空——根因是进程没有普通用户
    桌面与文件权限，**不是缺 OpenCV DLL，也不是发布包损坏**。`HostRuntime::tick` 现在对配置
    保存失败做 **30 秒退避重试**（首次失败打完整 WARN，之后只报"第 N 次失败"），不会再每秒
    刷屏。换普通用户从资源管理器或系统终端启动即正常（本机已实测）。
25. **Release 是窗口子系统，别把 subsystem 改回 console**：`CMakeLists.txt` 的
    `if(WIN32 AND BUILD_RELEASE)` 段设置 `WIN32_EXECUTABLE TRUE` + `/ENTRY:mainCRTStartup` +
    `SHOT_GUI_SUBSYSTEM`，Release 双击启动才不弹控制台；Debug 仍是控制台子系统（调试 /
    看日志用 Debug）。Release 从终端带参数启动（`--publish` / `--capture` 别名 / `--test-plugin` /
    `--help` / `--settings`）依赖 `src/main.cpp` 顶部的 `AttachConsole(ATTACH_PARENT_PROCESS)`
    分支附着父控制台才有命令行输出。改 CMake 前先看这两处，否则控制台窗口会回来。
26. **`consumes` 只影响顺序/入口禁用时的子插件级联，不是权限**：broker
    `shot.host.capabilities` 不校验调用方是否声明过 `consumes`，也不校验返回表是否完整
    （缺函数指针的表由消费方 `SHOT_HAS_FIELD` 自己判）。把 `consumes` 当权限或安全边界会
    写出错误假设；同进程插件本来就完全互信。
27. **流水线执行期间**不能靠插件自己"持锁"防止提供者被卸载：宿主按**逆加载顺序**销毁实例
    （消费者先死、提供者后死），`capture.pipeline.destroy` 里 `join` 自己的 worker 是保证
    当前这张图走完的关键。改 `PluginManager::unloadAll` 的销毁顺序前先读
    [`document/PIPELINE.md`](document/PIPELINE.md) §3.3。**依赖方向是"入口 → 阶段子插件"**：
    禁用**入口**（`capture.pipeline`）时设置页先确认，确认后宿主先禁用入口、再一并禁用它的
    阶段子插件（见 [`document/SETTINGS.md`](document/SETTINGS.md) §3.1）；**禁用子插件不
    级联、不被拒绝**（软依赖，入口运行期报 `capture.failed`）。`plugin.error.required_by`
    已随宿主 i18n 删除，再看到它出现在代码/日志里就是回退了。
28. **别名是插件贡献的**：`--capture` / `--capture-region` / `--long-capture` 等来自
    `cli_command_list`，插件被禁用/卸载后这些参数变成"未知参数 exit 2"。排错先看
    `capture.pipeline` 是否加载、`cli_command_list` 快照里有没有该 id；**不要**因为"脚本里
    写死了 --capture"就把它加回宿主 CLI。
29. **宿主不再有内置流水线**：`src/` / `include/`（`plugin_api` 契约头除外）里不应出现
    `capturePipeline` / 截图编排 / `--capture` 实现；`git grep` 到就说明改错了位置。
    新增截图相关行为改 `plugins/capture_pipeline`，新流水线改新插件（PIPELINE.md §5）。
30. **插件目录热重扫是"安全优先"**：删除/替换的包若仍被**已加载消费者**依赖，
    `PluginManager::rescanPlugins` 会整包跳过并 WARN（"消费者先于提供者销毁"的方向不允许
    反过来），跳过的包保留旧指纹基线，下次重扫/手动触发再试；改热重扫逻辑前先读
    [`document/SETTINGS.md`](document/SETTINGS.md) §3.4。另外，坏 DLL 不弹框靠 `main()`
    最早期设置的 `SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX)`，**别删**：
    无交互桌面下 Windows 的 "Bad Image" 硬错误框会让常驻进程永久挂起。
31. **脚本宿主是单线程 Lua 锁 + 解释执行**：事件/timer/`process(img)` 共用一把锁，脚本在
    事件回调里做同步 HTTP/全图处理会卡住其它脚本和流水线；性能敏感或全图处理写原生
    `image_processor`。Lua 每次调用有约 4000 万条指令预算（防死循环）；`process` 失败只 WARN
    并继续、事件/timer 错误会禁用该脚本；**没有文件监听**——改脚本后必须
    `script_host.reload`（v1 已知限制，见 `document/SCRIPTING.md` §14）。
32. **包目录插件的私有依赖搜索路径必须是绝对路径**：`plugins/<pkg>/<name>.dll` 的依赖在
    `<pkg>/runtime/`，宿主加载前用 `AddDllDirectory` + `LoadLibraryEx(LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR |
    LOAD_LIBRARY_SEARCH_DEFAULT_DIRS)`（cookie 在句柄析构时移除，见 `include/host/dllHandler.h`）。
    这两个 API **只接受绝对路径**——宿主以 `./plugins` 扫描时记录里是相对路径，
    `PluginManager::acquireModule` 加载前必须转绝对，否则包目录插件会加载失败
    （`Failed to load DLL`；平铺插件走 `LoadLibraryA` 不受影响，很难第一眼看出）。
33. **静态混合布局是两棵 vcpkg 树，不能合并**：一个 `VCPKG_INSTALLED_DIR` 只对应一个 triplet。
    主树 `x64-windows-static-md`、OpenCV 树 `x64-windows`（DLL + /MD）；`find_package(OpenCV)`
    除了 `OpenCV_DIR` 还要把动态树的 `<triplet>` / `<triplet>/share` 加进 `CMAKE_PREFIX_PATH`
    ——`OpenCVModules.cmake` 里有 `find_dependency(TIFF)`，主静态树没有 tiff，找不到会报
    `Could NOT find TIFF`。`bin/` 根目录零 DLL 是硬约束（`cmake/copy_runtime_deps.cmake`
    会清掉旧布局遗留的根 DLL 并断言），`plugins/opencv_provider/runtime/` 是唯一动态库目录。
34. **改名不能改到 ABI / 插件 id 上**：0.3.0 起产品名是 **PlugFoundry**（中文「插件工坊」），
    但 `shot.*` interface id / 宿主服务 id、`SHOT_*` 宏、`shot::` 命名空间、`shot_module_entry`
    导出符号和插件 id 前缀都是 **legacy 兼容面**，一律不改。改这些字面量会同时破坏已发布插件与
    用户配置；新增能力沿用同一前缀即可。
35. **旧迁移层已按“无真实用户”授权删除，不要从旧文档/旧分支加回**：宿主与 `script_host` 只认
    `PLUGFOUNDRY_DATA_DIR` / `PLUGFOUNDRY_SCRIPTS_DIR` 和 `%LOCALAPPDATA%\PlugFoundry` /
    `~/.PlugFoundry`（translator 用户语言包目录同理），不再兼容 `PLUGIN_SHOT_*`、旧 `plugin-shot`
    目录或 `plugin-shot/langs`；`config.schema` 不再读写，`plugins.disabled` 默认列表只在键缺失时
    写入（含 `long_capture.main`，已有键不迁移、不自动补项）；旧热键键
    `capture_hotkey`/`region_hotkey`/`settings_hotkey`/`long_capture.main/hotkey` 已删，只认
    `hotkey.main/<id>`；旧裸 ENUM 值（`monitor`/`window`、`png`/`jpeg`、`luma`/`average`、
    `hash`/`correlate`/`phase`、archive `copy`/`move`）不再接受，**唯一例外是 `long_capture` 的
    `auto`/`algorithm.auto` 预留值必须保留**；SDK fetch 只认 `PLUGFOUNDRY_FETCH_*` 与
    `plugfoundry-sdk-*` 资产名。清理轮细节见 CHANGELOG“清理轮”条目。
36. **多入口共享末端用同步能力提交（ABI 2.2 `shot.image_pipeline`）**：`capture.pipeline`
    暴露 `ShotImagePipelineV1::finalize`（`ABI_POLICY.md` §4.4），`long_capture` 在会话线程
    把最终画布转成 BGRA8 后经 broker 同步提交。长截图每帧仍自带 GDI 采集并在内存拼接，
    **不要每帧走 pipeline，也不要把它伪装成 `shot.screen_capture`**；只有最终保存提交一次。
    该入口与普通 `capture.request` 共用同一 worker，处理器/保存器同一实例不会并发调用；
    同步任务不占普通队列上限 4、不得在 worker/处理器/保存器回调里重入，`stop()` 会取消未
    执行任务（返回 2）、完成在途任务并唤醒调用者。`long_capture` 不得再自写 PNG、自读
    `image_saver.main/directory` 或自发布 `capture.done`；`capture.pipeline` 缺失/禁用时按
    本地化错误失败且不落盘。改长截图保存或新增其它已合成图来源时先看 `document/CAPTURE.md`
    与 `document/PIPELINE.md`；改公开 `shot.*` 契约后正式构建仍应重编宿主，但宿主运行逻辑
    不需要认识新接口（broker 只传表）。新增 interface 时别忘了插件自检 `isKnownInterface` 表。
    `finalize` 的 `options_json` 是按次传入的 UTF-8 JSON 对象（NULL/空/纯空白/`{}` 默认；
    上限 4096 字节；当前仅 `skip_processors` 布尔，`true` 跳过全部处理器、`processors=0`，
    仍经同一 image_saver 保存/发一条事件）；未知 key、错类型、非法 JSON、BOM/尾随垃圾一律
    返回 1 且不入队、不发事件——不要改成静默忽略未知选项，否则旧提供者会悄悄不跳过处理器。
    新选项只扩 JSON schema（文档/实现/测试），不要为此加 options struct 字段或涨 ABI minor。

---

## 8. 本机环境（Windows 开发机）

| 项 | 路径 / 值 |
| --- | --- |
| CMake | `D:\src\cmake\bin\cmake.exe`（4.4.0-rc1） |
| vcpkg | `D:\src\vcpkg`（`VCPKG_ROOT` 已设置；清单模式，baseline 见 `vcpkg-configuration.json`） |
| MSVC | VS 18 Community：`C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat` |
| Ninja | 随 VS / `cmake --build` 自动调用 |
| 显示器 | 双屏混合 DPI，虚拟桌面 3584x1600（详见下方说明） |
| WSL | Ubuntu 24.04（Linux 构建已验证，见 `.github/workflows/cmake.yml`） |
| Python | DSH 运行时自带，装了 Pillow/numpy；路径用 `load_workspace_dependencies` 查 |

显示器细节（写测试/坐标相关代码时用）：

- 主屏：物理 `(0,0)` 起，`2560x1600`，150% DPI（逻辑 1707x1067，content scale 1.5）
- 副屏：物理 `(2560,0)` 起，`1024x768`，100% DPI（content scale 1.0）
- 物理虚拟桌面 = `3584x1600`，origin `(0,0)`；两个屏都在原点右侧，**负 origin 未实机验证**

---

## 9. 当前 backlog（按优先级）

1. **CI 跑绿（进行中）**：billing 已解除（维护者确认），最近的 run 已真实执行：Windows job ✅，
   Linux / macOS 在 configure 阶段失败，根因是 `vcpkg-configuration.json` 的 builtin-baseline
   指向维护者 fork 上的合并提交（CI fresh clone 里没有该对象，vcpkg `git show` 失败）——已改成
   上游 microsoft/vcpkg 上的等价提交 `44819aa…`（`versions/baseline.json` 内容一致，端口版本不变）。
   待维护者 push 后看 CI 结果；macOS 从未真机构建，可能仍会暴露编译问题。
   Windows job 另有一个隐患：`ilammy/msvc-dev-cmd` 之后 VCPKG_ROOT 被指到 VS 自带 vcpkg，
   Windows 实际没用工作流 clone 的 vcpkg；本轮未动，等后续单独处理。
2. ~~把关键验证脚本固化进仓库~~ **已完成**：`tools/verify/`（build + 冒烟 / e2e，见 §6.2）。
   可继续把托盘点菜单、区域框选、DPI 探针也整理进去。
2.1 ~~离线插件 SDK 产品化~~ **已完成（0.1.0）**：SDK 拆成核心包 + 可选 OpenCV 叠加包
   （`export_sdk` / `package_sdk`），自带 nlohmann/stb、文档、4 个模板、2 个一句话 demo、
   脚手架 `new_plugin.cmake`；宿主新增 `--test-plugin` 离线自检（PASS/FAIL/SKIP + JSON）；
   `document/AUTHORING.md` + `skills/plugfoundry-dev/` + `dsh-plugin-plugfoundry-dev/` bundle；
   发布脚本 `tools/package/make_host_package.ps1`。回归：SDK 核心 zip 在无 vcpkg 机器上
   生成并编译插件 → `--test-plugin` PASS；两个 demo 装进真机宿主截图验证。
2.2 **Linux SDK**（P1）：`export_sdk` 目前只在 `WIN32` 定义；Linux 只差头/文档/模板打包
   （无 OpenCV 时插件只链系统库，有 OpenCV 时走 `.so` + RPATH）。做的时候同步
   `document/README_SDK.md`、`document/SDK_DOCS.md` 与 skill 的 `sdk-acquire.md`。
2.3 **tag 触发的 release CI**（P1）：现在发布资产是本地打 `dist/` 后手动上传；可在
   `.github/workflows` 增加 tag `v*` 触发的 job：Release 构建 → `package_sdk` + 宿主便携包 →
   上传 GitHub Release。注意 Windows job 的 `VCPKG_ROOT` 隐患（见 backlog 1）。
2.4 **自检工具独立化 / 崩溃隔离**（P2）：`--test-plugin` 与宿主同进程，插件访问违例会带走
   自检进程（C++ 异常已兜底，SEH 未做）。后续可抽独立 `shot-plugin-test.exe`（共享检查代码）
   或加 SEH/子进程看门狗；当前局限已写进 `document/PLUGIN_TEST.md` §7。
2.5 **DSH 技能上架**（P2）：`dsh-plugin-plugfoundry-dev/` 是本地可安装 bundle；若要进插件市场，
   需要补 `package.json` 元数据、图标、详情页与发布流程（按 DSH 插件规范）。
2.6 ~~流水线插件化（0.2.0）~~ **已完成**：宿主删除 `Host::CapturePipeline`，新增通用能力
   代理 `shot.host.capabilities`（ABI 2.1）+ 通用 CLI `--publish/--expect/--fail/--quit`；
   截图编排搬进第一方插件 `plugins/capture_pipeline`（`role: pipeline_host`，`consumes` 三类
   能力，贡献 `--capture` 等别名与托盘两条命令）；metadata 追加 `role`/`consumes`（加载顺序、
   入口禁用时的阶段子插件级联（设置页先确认）、逆序卸载、`plugin_list` 展示）；新增 pipeline
   SDK 叠加包与 `document/PIPELINE.md`。回归：三平台构建 + 集成 e2e（见 CHANGELOG 0.2.0）。
2.7 ~~脚本插件宿主（0.3.0）~~ **已完成**：`plugins/script_host`（Lua 5.5，零编译脚本、
   processor/动作脚本、`plugin_children_list`、错误隔离、指令预算）+ 设置页插件页分组树 +
   插件目录热重扫 + SDK 示例库 / `document/PLUGIN_TYPES.md`；文档见 `document/SCRIPTING.md`，
   回归见 CHANGELOG 0.3.0「验证」。
2.8 **脚本宿主后续**（P1/P2）：①`scripts/` 文件自动监听（改脚本免手动 `script_host.reload`）；
   ②`host.http.request` 的 Linux/macOS 实现（当前仅 Windows）；③设置页加「重新扫描插件」按钮
   （事件 `plugins.rescan` 已就绪，0.3.0 只做事件与日志）；~~④脚本 SDK/模板与 skill 的脚本章节~~
   **已完成**（SDK `scripts/` 5 个示例 + skill `references/lua-scripts.md`，技能改为 Lua 优先）。
3. **跨屏框选**（`region_selector` TODO）：现在只覆盖鼠标所在显示器，跨屏选择被夹在当前屏。
4. ~~光标合成~~ **已完成**：`plugins/screen_capture` 可选 `include_cursor`（默认开），
   `GetCursorInfo` + `DrawIconEx` 合成；`tools/verify/smoke_cursor_capture.ps1` 用两处光标
   位置的像素差异验证通过（13/13）。
5. **负 origin 多屏**：代码链已复核 + 桩测试通过，但未实机验证（本机两屏都在原点右侧）。
6. **macOS**：无真机；代码级审计已做（`base.cpp` 用 `_NSGetExecutablePath`），已知风险：
   Mach-O 贴尾可能影响 ad-hoc 签名、settings_ui 的 GLFW 要求主线程。
7. ~~主循环 16ms 轮询~~ **已完成**：main 循环改为事件驱动阻塞等待
   （`HostServices::waitForActivity()` + `requestMainThreadWork()` 唤醒，1s 仅兜底），
   见 `src/main.cpp` 与 `document/EVENT_BUS.md` §3。
8. **录屏能力**：0.2.0 起不再需要改宿主——录屏应当是一条新流水线插件（订阅自己的入口主题、
   用 broker 消费 `shot.screen_capture`、发布自己的结果主题，见 `document/PIPELINE.md` §5）；
   目前尚未实现。
9. 产品向可选：另存为/上传入口、设置页搜索、配置导入导出。

---

## 10. 多 agent 协作约定（如果用 Agent Teams）

- **写作用域不重叠**：每个 agent 只改自己任务列出的文件/目录；跨作用域（契约头、别人的插件、
  根 README/document）先问 Lead。
- **构建串行**：一律走 `tools/verify/build.sh`；构建被别的进程占用（`LNK1104`）是正常现象，
  等它退出重试。
- **宿主 e2e 串行**：同一时间只允许一个 agent 跑宿主；跑完恢复 `config.json`、删掉自己放进去的
  探针 DLL、确认没有残留 `PlugFoundry.exe`。
- **不要 git commit/push**：多 agent 共用工作区，提交由 Lead 统一做（且**不 push**）。
- 汇报时给证据：构建 exit code、日志关键行、落盘文件尺寸、截图路径（`build/verify/` 下）。

---

## 11. 交接检查清单（接第一单前）

- [ ] 读过 [`STYLE.md`](STYLE.md) 与本文档
- [ ] `bash tools/verify/build.sh` 能 exit 0（没有就先修构建环境）
- [ ] 知道配置文件/日志在哪，能跑一次
      `PlugFoundry.exe --publish capture.request --expect capture.done --fail capture.failed`
      （或 `--capture` 别名）并看到落盘
- [ ] 知道"数据形状不进 ABI"这条铁律，以及 `document/LISTS.md` 在哪
- [ ] 知道改完代码要同步文档、TODO 只写在代码里、**不自动 push**
