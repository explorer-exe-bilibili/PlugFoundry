# 能力决策：需求 → Lua 脚本 / 能力 / 事件 / 列表

> 本文件随 PlugFoundry 离线 SDK 分发（SDK `skill/plugfoundry-dev/references/`）。
> 接口以 SDK `docs/` 内快照为准；宿主源码版 `document/` 是上游源。
> **先看"能不能用 Lua 脚本"**：零编译路线不需要 SDK、不需要编译器，见
> [lua-scripts.md](lua-scripts.md)。

## 1. 先判断：Lua 脚本优先

```text
需求只改截图像素（水印/打码/马赛克/模糊/边框/文字/简单调色）？
  ├─ 区域小、性能要求不高 ──▶ processor 脚本（scripts/<id>/，零编译）★优先
  └─ 全图逐像素/大图缩放/复杂算法 ──▶ 原生 image_processor 插件
需求是截图后做件事（归档/复制/上传/通知/跑命令/托盘/热键/CLI）？
  ├─ 逻辑简单、host.fs/host.http 够用 ──▶ 动作脚本（scripts/<id>/，零编译）★优先
  └─ 需要复杂线程/大文件/任意路径/系统 API ──▶ 原生 Generic 插件
需求是换采集/保存实现、做 UI、新增流水线、用第三方库、改尺寸格式？
  └─ 原生插件（SDK 模板/示例库）
```

**脚本路线**（`scripts/<id>/{metadata.json,main.lua}`，由原生插件 `script.host` 加载）：

- 不需要 SDK、不需要编译器、不需要改宿主；拷贝目录 + `script_host.reload` 即生效；
- 能贡献托盘/热键/CLI/i18n、声明配置项、订阅事件、定时器、Windows 同步 HTTP；
- 限制：processor **只能改像素**（不能改尺寸/格式）；动作脚本写文件受 `host.fs` 白名单限制；
  只有一把 Lua 锁、HTTP 仅 Windows、没有自动文件监听。完整 API 见
  [lua-scripts.md](lua-scripts.md) 与宿主仓库 `document/SCRIPTING.md`（SDK 内 `docs/SCRIPTING.md`）。

下表给"需要编译的 DLL 插件"的实现位置；**标"Lua 可做"的优先写脚本**。

| 需求原话（示例） | 实现位置 | Lua 可做? | 原生模板 | 完整示例 |
| --- | --- | --- | --- | --- |
| "右下角加时间水印" / "打码" / "模糊" / "调色" / "加边框" | processor 脚本 `process(img)` 或 `ShotImageProcessorV1::process` | ✅ 区域处理（实时时间需宿主有 `host.time.*`，否则原生/静态文字） | `image_processor` | `examples/processor_mosaic` / 脚本示例 |
| "按日期归档到文件夹" | 动作脚本订阅 `capture.done`；或原生 Generic | ✅ 路径在白名单内时 | `generic` | `examples/action_archive` / 脚本示例 |
| "另存一份宽度 1280 的图" | 原生 Generic：stb 解码→缩放→写文件 | ❌ 脚本不能改尺寸/写文件 | `generic`（SDK 已含 stb） | 参考 `examples/action_archive` |
| "截图后复制到剪贴板 / 弹通知" | 原生 Generic（剪贴板/通知 API 自己调） | ❌ 脚本无剪贴板/通知 API | `generic` | 参考 `examples/action_archive` |
| "托盘多一个菜单项" | 动作脚本 `host.lists.add` 或原生 `lists.add` | ✅ | `generic` 片段 | `examples/action_tray_hotkey` / 脚本示例 |
| "功能热键（如长截图/自定义动作）" | 动作脚本 `host.lists.add("hotkey_list")`；原生同样**不要自己 RegisterHotKey** | ✅ | `generic` 片段 | `examples/action_tray_hotkey` / 脚本示例 |
| "给命令行加个别名" | 动作脚本 `host.lists.add("cli_command_list")`；原生 Generic | ✅ | `generic` 片段 | `examples/action_tray_hotkey` |
| "加几个设置项" | 脚本 `metadata.config` + `host.settings.*`；或 `shot.configurable` | ✅ | 任意模板 | `examples/action_archive` |
| "把 OpenCV 带进进程供别的插件用" | `shot.lib_provider` + metadata `provides` | ❌ | `lib_provider` | 无（模板即最小实现） |
| "新增一条流水线：录屏/连拍/批处理编排" | metadata `role: "pipeline_host"` + `consumes`，worker 里用 `shot.host.capabilities` | ❌ | `pipeline_host`（pipeline 叠加包） | `examples/pipeline_lite` |
| "换保存格式/目录/命名" | `shot.image_saver` + `shot.configurable` | ❌ | `image_saver` | `examples/saver_custom` |
| "自定义窗口/覆盖层/托盘" | `shot.ui_provider` | ❌ | 无模板 | 无示例（工作量大，先确认） |
| "替换抓屏（GDI → 别的 API）" | `shot.screen_capture` | ❌ | 无模板 | `examples/capture_gdi`（仅 Windows） |

需要编译时再按类型选原生实现（与 `docs/AUTHORING.md` §2 一致）：

```text
需要改截图像素？ ── 是 → image_processor（抄 processor_mosaic）
        │否
        ▼
需要换"保存"行为？ ── 是 → image_saver（抄 saver_custom）
        │否
        ▼
需要换/加屏幕采集？ ── 是 → screen_capture（抄 capture_gdi，仅 Windows）
        │否
        ▼
要编排多个插件完成一条流程？ ── 是 → pipeline_host（抄 pipeline_lite）
        │否
        ▼
截图后要做事 / 加托盘、热键、CLI？ → Generic（抄 action_archive / action_tray_hotkey）
```

## 2. 能力契约速查（ABI 2.2）

| interface id | 结构体 | 关键语义 |
| --- | --- | --- |
| `shot.image_processor` | `ShotImageProcessorV1` | `process(self, ShotImage*)`：就地改像素，返回 0 = 成功；必须按 `stride` 逐行寻址，`stride` 可为负。**脚本 processor 由 `script.host` 代理成这一张表** |
| `shot.image_saver` | `ShotImageSaverV1` | `save(self, image, directory, basename, path, path_size)`：`0`=落盘、`1`=参数非法、`2`=path 缓冲不足、`3`=保存失败；成功时写回最终绝对路径 |
| `shot.screen_capture` | `ShotScreenCaptureV1` | `describe` 报虚拟桌面几何（物理像素），`capture` 写宿主分配的 BGRA8 缓冲；插件从不分配图像内存 |
| `shot.configurable` | `ShotConfigurableV1` | 声明配置项 + 字符串读写；未知 key 返回负值；宿主自动渲染进设置页（脚本的配置项由 `script.host` 投影，无需写 C++） |
| `shot.lib_provider` | `ShotLibProviderV1` | 只报告库名/版本；`metadata.provides` 提供依赖名 |
| `shot.ui_provider` | `ShotUIProviderV1` | 宿主只调 `init`/`deinit`/`post_to_plugin`；窗口/线程全归插件 |
| `shot.image_pipeline` | `ShotImagePipelineV1` | **由 `capture.pipeline` 提供（ABI 2.2 追加，非宿主服务）**：`finalize(self, image, options_json, path, path_size, processors)` 同步提交已拼好、已就绪的 BGRA8 `ShotImage`，在流水线 worker 上串行执行公共末端（默认全部处理器 → 首个保存器 → 发布唯一一条 `capture.done` / `capture.failed {stage:"save"}`）。`options_json`（JSON 选项 v1，`image` 之后、`path` 之前的第三个参数）：`NULL`、空串、纯 ASCII 空白、`{}` 或 `{"skip_processors":false}` = 默认运行全部处理器；仅 `{"skip_processors":true}` = 跳过全部 `shot.image_processor`（不枚举、不调用，`processors=0`），但**不跳过**首个 `shot.image_saver`（`directory`/`basename` 为 `NULL`，格式/目录/质量/文件名服从保存器配置）、同一个 worker 串行，并只发唯一一条事件。非 `NULL` 时必须是 NUL 结尾、≤ 4096 字节（不含 NUL）的 UTF-8 JSON **对象**，仅接受 `skip_processors` 且值必须是 JSON boolean；未知 key、错类型、非对象、非法 JSON（含 UTF-8 BOM）、尾随垃圾、超长一律严格拒绝并返回 `1`，不静默忽略。返回 `0` 成功且已发 `capture.done`（跳过时 `processors=0`）、`1` 参数/`options_json` 非法（不入队、不执行、不发事件）、`2` 不可用/停止/取消（未执行、不发事件）、`3` 保存失败且已发 `capture.failed`。`options_json` 在调用线程入队前解析，只保留 bool，返回后无需保留该字符串；选项只影响本次调用，按来源按次选择，默认传 `NULL`/`nullptr`，不要默认跳过。调用方在 `consumes` 声明并每次经 broker 取，只在非 main 线程调用、不在处理器/保存器回调重入；只做已就绪整图的公共末端，不用于每帧采集/录屏，也不采集/裁剪/转格式 |

> 当前契约为 **ABI 2.2**：2.1 追加了宿主服务 broker `shot.host.capabilities` 与
> `role`/`consumes`；2.2 只追加了插件能力 `shot.image_pipeline`（`include/plugin_api/image_pipeline.h`），
> 没有新增宿主服务。契约能力共 7 个（上表 7 行）；自检与 `ValidatePluginMeta` 的已知能力
> 也是这 7 个。

宿主服务：`shot.host.config`、`shot.host.event_bus`、`shot.host.plugin_lists`、
`shot.host.plugin_registry`、`shot.host.capabilities`（0.2.0 起：按 interface id 枚举
加载顺序里实现了它的插件，流水线插件靠它消费采集/处理/保存能力）、`shot.host.board_msg`（旧接口）。
插件侧封装（`#include "shot_plugin_helpers.h"`）：`shot::Logger` / `shot::Config` /
`shot::EventBus` / `shot::PluginLists` / `shot::PluginRegistry` / `shot::I18n`。
脚本侧对应 `host.*`（`host.on/emit/log/lists/settings/fs/http/timer/paths/i18n`），见
[lua-scripts.md](lua-scripts.md) §4。

## 3. 事件与负载（订阅/发布）

| 主题 | 方向 | 负载 |
| --- | --- | --- |
| `capture.request` | 任意 → `capture.pipeline` 插件 | 空 = 整屏；`{"mode":"region","region":{x,y,width,height}}` = 裁剪；`{"mode":"region"}` = 请求框选（流水线忽略） |
| `capture.done` | `capture.pipeline` 插件 → 订阅者 | `{"path":"...","width":1920,"height":1080,"processors":2}`；`path` 是**最终绝对路径**，`path` 可能为空（保存器没写回时只警告） |
| `capture.failed` | `capture.pipeline` 插件 → 订阅者 | `{"stage":"capture"\|"save","reason":"..."}` |
| `config.applied` | 宿主 → 插件 | 空；一批设置提交完成，插件可据此重算派生状态 |
| `lists.changed` | 宿主 → 订阅者 | `{"list":"<list id>"}` |
| `plugins.changed` | 宿主 → 插件 | JSON：插件启停结果 |
| `settings.open` | 托盘 → 设置页 | 空 |
| `app.quit` | 任意 → 宿主 | 空；插件应响应并清理 |
| `script_host.reload` | 任意 → `script.host` | 空 = 重扫全部脚本；`{"id":"<脚本 id>"}` = 只重载一个 |
| `plugin_children.set_enabled` | 设置页/任意插件 → `script.host` | `{"owner":"script.host","id":"<脚本 id>","enabled":true}` |

`capture.done` / `capture.failed` 由 `capture.pipeline` 发布：普通 `capture.request` 与
`shot.image_pipeline::finalize` 共用公共末端与同一负载 schema；`finalize` 的 `options_json` 默认
（`NULL`/空串/纯 ASCII 空白/`{}`/`{"skip_processors":false}`）运行全部处理器，仅
`{"skip_processors":true}` 按次跳过全部处理器（不枚举、不调用，写回与事件的 `processors` 都是 `0`），
仍由同一 worker 串行保存并只发一条事件。`capture.failed.stage` 仍只有 `capture` / `save` 两值，
`finalize` 只可能报 `save` 失败（返回 3）且已发事件；返回 1（含 `options_json` 非法/超长）或 2 时
不发任何 `capture.*` 事件。长截图最终保存自 ABI 2.2 起也由流水线发布这条事件（`long_capture`
调用时 `options_json` 传 `NULL`，默认全处理器）。

限制：单条负载 ≤ **64 KiB**，队列 4096（脚本事件队列 2048）；订阅回调只在宿主 **main 线程**
（脚本回调在脚本线程）执行；回调里不要阻塞。

## 4. 列表贡献配方（托盘 / 热键）

**Lua 脚本**（优先；停用/重载时自动撤回，条目 id 自动加 `<脚本 id>.` 前缀）：

```lua
host.lists.add("tray_command_list",
  '[{"id":"archive","label":"归档上一张","event":"my.archive","data":"","order":80}]')
host.lists.add("hotkey_list",
  '[{"id":"snap","combo":"Ctrl+Alt+T","event":"my.snap","data":"","label":"截一张"}]')
```

**原生插件**：`create()` 里发一次；owner 必须是自己的插件 id：

```cpp
// 托盘命令
shot::EventBus bus(host);
bus.publish("lists.add", R"json({
  "list": "tray_command_list",
  "owner": "acme.tools",
  "items": [{"id":"acme.capture","label":"acme.capture","event":"capture.request",
             "data":"","order":20,"separator":false}]
})json");

// 功能热键：只贡献数据，注册由 hotkey.main 负责
bus.publish("lists.add", R"json({
  "list": "hotkey_list",
  "owner": "acme.tools",
  "items": [{"id":"acme.snap","combo":"Ctrl+Alt+T","event":"acme.snap.start",
             "data":"","label":"acme.snap"}]
})json");
```

- `label` 允许是字面量或文本 key（托盘/hotkey 按 `display(owner,label)` 解析；脚本条目的 owner
  是 `script.host`，用 key 时写 `<脚本 id>.<原始 key>`）。
- 插件卸载/禁用时宿主按 owner 自动清理贡献；重新启用会重新 `create`/`on_load`，**要重新发**。
- 同一 DLL 多插件时，用静态标记保证每条贡献只发一次，并在实例销毁时重置。

## 5. 能力边界话术（不要写代码，照着说）

| 需求 | 对用户说 |
| --- | --- |
| 水印/马赛克/模糊/边框/文字、截图后归档/复制/通知/托盘/热键 | "这类需求可以写成**零编译的 Lua 脚本插件**（放进 `scripts/` 即可，不用 SDK、不用编译器）；先做脚本版，只有全图重活或需要改尺寸/格式时才升级到原生插件。" |
| 录屏 / GIF / 多帧 | "0.2.0 起可以做成一条新的**流水线插件**（pipeline SDK 的 `pipeline_host` 模板 + 能力代理），但连续取帧、编码、帧率与交互都要自己实现，工作量和独立应用相当；当前官方没有录屏成品。" |
| OCR / 人脸/物体识别 | "离线 SDK 不含 OCR/模型运行时；要做得自带模型或第三方库，属于定制项目。" |
| 标注/画框/图片编辑器 | "这需要一个完整的 UI 插件（窗口+交互+撤销），脚本做不到，工作量和独立应用相当，建议单独立项。" |
| 上传图床/网盘 | "可以写：简单请求用脚本的 `host.http.request`（仅 Windows），复杂重试/凭据管理写原生插件；需要你提供接口地址与凭据，并确认允许以你的权限联网。" |
| 改区域截图/多屏/热键注册逻辑 | "这些在宿主核心或内置插件里，离线 SDK 改不了，需要宿主源码。" |
| 新增一种能力/改 ABI | "契约是只追加的，新增能力要改宿主并重编，不是插件能做的。" |
| 定时截图/监控 | "脚本可以用 `host.timer.*` 做简单定时；间隔、停止条件、是否落盘要确认，属于定制。" |
| 替换内置保存器/采集器 | "可以，但内置插件先加载，要禁用内置的，会影响所有截图；确认要做吗？" |

## 6. 选错能力的典型后果

- **能用 Lua 却让用户装 SDK/编译器**：多花几十分钟、引入构建风险；像素效果/截图后动作
  应优先脚本（§1）。
- 用脚本做"全图缩放/换格式/写任意文件"：v1 脚本只能改像素，做不到 → 白做，应写原生。
- 用 processor 做"归档"：拿不到文件路径，只能改内存里的图 → 白做。
- 用订阅者做"水印"：拿不到像素（`capture.done` 只有路径和尺寸），还得自己解码 → 多余且慢。
- 自己 `RegisterHotKey`：与 `hotkey.main` 抢注册、卸载不干净 → 用 `hotkey_list`。
- 新增 ABI 字段/服务表达菜单项：违反"数据形状不进 ABI" → 用 `lists.add`。

相关文档（SDK `docs/`）：`SCRIPTING.md`（脚本插件，**先看**）、`PLUGIN_TYPES.md`
（需求→类型→示例 + 自取流程）、`AUTHORING.md`、`CAPTURE.md`、`EVENT_BUS.md`、`LISTS.md`、
`I18N.md`、`SETTINGS.md`、`METADATA.md`、`ABI_POLICY.md`。
