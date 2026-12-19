# 脚本插件（Lua，`script_host`）

**一句话**：`scripts/<id>/{metadata.json,main.lua}` 就是一个插件——不用编译、不用 SDK，
原生插件 `script.host`（`plugins/script_host/`）把 Lua 5.5 脚本加载成 `shot.image_processor`
提供者或纯事件/动作脚本，通过宿主已有的列表、配置、事件总线参与协作。

这份文档是**脚本作者与 DSH 的单一事实源**：脚本包格式、metadata、`host.*` / `img` API、
状态机、列表/事件契约、线程与错误处理、目录/配置、安全与性能建议、完整示例。
实现细节以 `plugins/script_host/README.md` 与插件源码为准（两者冲突时以代码为准并回改本文）。

相关文档：

| 文档 | 内容 |
| --- | --- |
| [`LISTS.md`](LISTS.md) §5.8 | `plugin_children_list`（脚本状态列表）schema 与刷新规则 |
| [`EVENT_BUS.md`](EVENT_BUS.md) §4 | `plugin_children.set_enabled` / `script_host.reload` 主题 |
| [`SETTINGS.md`](SETTINGS.md) §6.2 | 设置页插件树里的脚本子组与即时启停 |
| [`PIPELINE.md`](PIPELINE.md) §2 | 流水线如何通过 broker 收集 `shot.image_processor` 提供者 |
| [`METADATA.md`](METADATA.md) §4.4 | `role: "script_host"` 的展示语义 |
| [`I18N.md`](I18N.md) | 语言表协议（脚本 i18n 是它的一个贡献方） |

---

## 1. 定位：零编译的插件路径

宿主加载的插件有两种形态，能力与代价不同：

| | 原生插件（DLL） | 脚本插件（Lua） |
| --- | --- | --- |
| 交付物 | `plugins/*.dll`（编译产物 + 尾部 metadata） | `scripts/<id>/`（纯文本，无编译） |
| 开发链路 | C++ 源码 → CMake → `--test-plugin` 自检 | 写 `metadata.json` + `main.lua` → 重启/重载 |
| 能力 | 六类契约能力任意组合 | **v1 只提供 `shot.image_processor`**（processor 脚本）或纯动作（事件/列表/配置） |
| 运行位置 | 宿主进程内的 DLL | `script.host` 插件内部的 Lua `lua_State` |
| 生命周期 | 宿主 `plugin_registry` 启停 / 热卸载 | `script.host` 内部的托管子项（`plugin_children_list`） |
| 隔离 | 同进程 DLL（无崩溃隔离；异常/错误码不跨边界） | 单线程 Lua 锁下串行；Lua 错误被收敛成"禁用该脚本" |
| 性能 | 原生代码 | 解释执行，适合小图/区域处理，不适合全图逐像素重活 |
| 适用 | 采集/保存/UI/流水线/高性能处理/第三方库 | 一次性像素效果（水印、马赛克、边框）、截图后的动作（归档、上传、通知） |

**脚本不是注册表插件**：宿主的 `plugin_registry` 不认识它们，`plugin_list` 里也没有条目；
它们的"安装/启用"由 `script.host` 自己管理。禁用 `script.host` 本体 = 整个脚本运行时不加载；
脚本级启停走托管子项协议（§7、§8）。

`script.host` 本身是一个普通原生插件：`id = "script.host"`、`role = "script_host"`、
`interfaces = ["shot.image_processor", "shot.configurable"]`、`consumes = []`。它对宿主
**只暴露一张** `shot.image_processor` 表——内部把所有启用的 processor 脚本按 `order` 串成
一条链，所以流水线通过 broker 看到的仍然只是一个提供者（§6.1）。

**但它不是流水线的阶段子插件**：`role == "script_host"` 的运行时宿主被排除在入口禁用级联
与 `plugin_list.dependents` 之外（即使它声明提供 `shot.image_processor`）——禁用
`capture.pipeline` 不会连带关掉脚本宿主、带走用户的动作脚本 / 托盘 / 热键贡献；它仍按普通
插件参与加载顺序、逆序卸载与热重扫的消费者保护（见 [`PIPELINE.md`](PIPELINE.md) §3.2、
[`METADATA.md`](METADATA.md) §4.4）。

---

## 2. 形态与目录

### 2.1 脚本包

```
scripts/                       ← 脚本根目录（见 §2.2）
└── <脚本 id>/
    ├── metadata.json          ← 必需：身份/能力/分组/配置/语言表
    └── main.lua               ← 必需：Lua 实现
```

- 只有**一级子目录**是脚本；隐藏目录、普通文件一律跳过（按名字排序扫描）。
- `metadata.json` 的 `id` 缺省用目录名；两者不一致时以 metadata 为准（目录名只做兜底）。
- 脚本集合是**运行期快照**：新增/删除目录后需要一次 `script_host.reload`（§7），
  自动文件监听是 v1 之后的 TODO。
- 发行时把 `scripts/` 放在宿主 exe 旁边：Windows 便携包为 `PlugFoundry-<版本>-win64/scripts/`
  （与 `PlugFoundry.exe` 同级，只带时间水印脚本示例），构建树运行时为 `bin/scripts/`。
  **仓库与离线 SDK 都自带 5 个开箱示例**：仓库源是 `tools/plugin_sdk/scripts/`，
  导出后在 `<SDK>/scripts/`（纯文本，可直接拷进宿主 `scripts/`；见 §12.0）。
  开发期另有 gitignored 的 `build/verify/script-demo/`（§12.3）。

### 2.2 目录解析

脚本根目录按以下顺序确定（`plugins/script_host/src/script_paths.cpp`）：

1. 环境变量 `PLUGFOUNDRY_SCRIPTS_DIR` 非空 → 直接用它（测试/自定义位置，不要求目录存在）；
2. 否则取**本插件 DLL 所在目录**：若末级目录名是 `plugins`，上跳一层得到宿主 exe 目录，
   再拼 `/scripts`；其它布局（DLL 与 exe 同目录）直接用 DLL 所在目录 + `/scripts`。

> **0.3.0 改名**：环境变量改为 `PLUGFOUNDRY_SCRIPTS_DIR` / `PLUGFOUNDRY_DATA_DIR`（旧名
> `PLUGIN_SHOT_SCRIPTS_DIR` / `PLUGIN_SHOT_DATA_DIR` 仍兼容）。

环境变量**只影响脚本从哪加载**，不改变 `host.fs.*` 的白名单（白名单固定是
「数据目录 / 图片目录 / scripts 目录」三者，见 §5.4）。目录不存在只记一条 INFO，
"没有脚本"是合法状态（插件照常加载，`plugin_children_list` 为空）。

> **不要**把脚本写进 `plugins/`：那里是宿主扫描 DLL 的目录。脚本目录与插件目录是两个概念。

### 2.3 能做什么、不能做什么

能：

- 订阅宿主事件（`capture.done` / `capture.failed` / 自定义主题……），用 `host.emit` 发布事件；
- 定时器（`host.timer.*`）、受控文件操作（`host.fs.*`）、Windows 同步 HTTP（`host.http.request`）；
- 贡献托盘 / 热键 / CLI / i18n 列表（owner 固定 `script.host`，条目 id 自动加 `<脚本 id>.` 前缀）；
- 声明自己的配置项（`metadata.config`，自动出现在设置页的 `script.host` 分区），读写本脚本配置。

不能（v1 刻意不做）：

- **不能改图像尺寸 / stride / 像素格式**（ABI：处理器只能改像素；需要缩放/裁剪/换格式请用
  saver 或原生 processor）；
- 不能直接调用其它插件的能力（没有 broker 访问；截图用发 `capture.request` 事件、保存交给
  流水线）——所以 `script.host` 不需要声明 `consumes`；
- 不能提供 `shot.screen_capture` / `shot.image_saver` / `shot.ui_provider` / 流水线宿主能力；
- 不能用 `io` / `os` / `package` / `debug` 库，不能 `dofile` / `loadfile`（§4.2）；
- 不保证在 Linux 上能发 HTTP（v1 只有 Windows WinHTTP 实现）。

---

## 3. metadata.json

```json
{
  "schema": 1,
  "id": "mosaic_blur",
  "name": "右下角马赛克",
  "description": "给截图右下角打马赛克",
  "version": "1.0.0",
  "provides": ["shot.image_processor"],
  "scope": "capture.pipeline",
  "order": 50,
  "config": [
    { "key": "block", "label": "马赛克块大小", "type": "int", "default": "12",
      "min": 2, "max": 64, "step": 2, "tooltip": "色块边长（像素）" }
  ],
  "i18n": {
    "zh-CN": { "name": "右下角马赛克", "config.block.label": "马赛克块大小" },
    "en-US": { "name": "Bottom-right mosaic", "config.block.label": "Mosaic block size" }
  }
}
```

### 3.1 字段

| 字段 | 必填 | 说明 |
| --- | --- | --- |
| `schema` | 否 | metadata 格式版本，v1 写 `1`。解析器接受这个字段但不做版本门禁（写别的值不会拒绝，只按 v1 字段解析） |
| `id` | 否 | 脚本 id，缺省 = 目录名；只允许 `字母/数字/_/./-`，长度 1..64。会进配置键、列表条目 id 与 i18n key，发布后不要改。同一 id 出现在多个目录时按目录名排序靠后的覆盖前面（不建议） |
| `name` / `description` / `version` | 否 | 显示名 / 描述 / 版本；缺省 `id` / 空串 / `"0.0.0"`。`name` 为空串时同样回落到 id |
| `provides` | 否 | 能力接口 id 数组。v1 只支持 `shot.image_processor`：声明了就必须定义全局 `process(img)`，否则加载失败 |
| `scope` | 否 | 归属的流水线 id（设置页分组用）；空 = 公共脚本。**只影响展示**，不影响执行顺序或权限 |
| `order` | 否 | processor 链顺序：小的先跑，缺省 `1000`，范围夹到 ±1000000；同 order 按脚本 id 排序 |
| `config` | 否 | 配置项数组（§3.2）；`enabled` 由运行时统一加，metadata 里可覆盖它的 `label` / `tooltip` / `default` |
| `i18n` | 否 | 语言表（§3.3），`{语言标签: {文本 key: 文本}}` |

`provides` 里的其它接口（如 `shot.image_saver`）在 v1 只记录、不生效——实际仍是纯动作脚本。
需要新的能力请写原生插件。

### 3.2 配置项

| 字段 | 必填 | 说明 |
| --- | --- | --- |
| `key` | ✅ | 脚本内唯一（`config` 里重复会解析失败）；`enabled` 是保留键，不能用作自己的项 |
| `label` | 否 | 显示名；空时用 key 兜底。可被 i18n 的 `config.<key>.label` 覆盖 |
| `type` | 否 | `string` / `bool`（也接受 `boolean`）/ `int` / `float`（也接受 `double`、`number`）/ `enum` / `path`（也接受 `file`、`directory`）；缺省 `string`；不认识时按 `string` 处理（v1 不为此额外告警，设置页会显示成文本框） |
| `default` | 否 | 默认值，**一律字符串表达**（metadata 里写 JSON 字符串/数字/布尔都会被转成字符串，推荐直接写字符串）；空串是合法默认值 |
| `min` / `max` / `step` | 否 | 仅 INT / FLOAT 有意义，设置页据此画滑块 |
| `options` | 否 | ENUM 用 `"a\|b\|c"`（或 JSON 数组）给候选值；PATH 用 `"directory"` / `"file"` 指定对话框类型 |
| `tooltip` | 否 | 悬停提示；可被 i18n 的 `config.<key>.tooltip` 覆盖 |

- **`enabled` 是每个脚本都有的 BOOL 配置项**（即使 metadata 没写），它控制脚本启停：
  设置页勾选走 `lists.update`（owner `script.host`、key `<脚本 id>/enabled`），
  宿主再回落到 `script.host` 的 `set_config` → 脚本立即启停；
  metadata 里的 `enabled` 项只取 `default` / `label` / `tooltip`，`type` 恒为 BOOL。
- 配置值持久化在宿主配置 `script.host/<脚本 id>/<配置键>`，重启后保持；
  脚本里用 `host.settings.get/set` 读写（按声明类型转换，§5.3）。
- 设置页里这些项出现在「常规」页签的 `script.host` 分区（显示名 `plugin.name`），
  每脚本一组，没有脚本时该分区消失。

### 3.3 语言表

`i18n` 是 `{语言标签: {key: 文本}}`，脚本加载后由 `script.host` 投影成
`i18n_source_list`（owner / target 都是 `script.host`，key 自动加 `<脚本 id>.` 前缀）。
脚本可以覆盖的约定 key：

| key | 用途 |
| --- | --- |
| `name` / `description` | 脚本名 / 描述（`plugin_children_list`、设置页插件树） |
| `config.<配置键>.label` / `.tooltip` | 配置项的显示名 / 悬停提示（含 `config.enabled.*`） |
| 其它自定义 key | 脚本自用文本，用 `host.i18n.text` 取（§5.7） |

查不到当前语言的译文时按宿主既有回退链（见 [`I18N.md`](I18N.md)），最终回落到 metadata 原文。

### 3.4 坏 metadata 的隔离

解析失败 / `main.lua` 缺失 / 编译失败 / 顶层执行或 `on_load` 抛错，都会把该脚本标记
`failed` 并把原因写进 `plugin_children_list.reason`（设置页插件树里带「重新加载」按钮）。
**其它脚本与宿主照常运行**；修好文件后发一次 `script_host.reload` 重试。

---

## 4. Lua 运行时

- **Lua 5.5**（vcpkg `lua` port，Windows 与 Linux 都可用），每个**启用的脚本**一个独立
  `lua_State`；
- 加载 `main.lua` 时用宿主自己的文件层读取（UTF-8 路径可用），先编译再执行；
- 顶层 chunk 在加载时执行一次，之后 `on_load()`（可选）→ 接受事件/timer/`process`；
- 停用/重载/卸载前调用 `on_unload()`（可选），失败只 WARN 不影响停用。

### 4.1 生命周期回调

```lua
function on_load() end                 -- 可选：加载成功后调用；抛错 = 加载失败
function on_unload() end               -- 可选：停用/卸载/重载前调用；抛错只 WARN
function process(img) return true end  -- provides 含 shot.image_processor 时必须
```

顶层可以注册事件（`host.on(...)`），效果与在 `on_load` 里注册相同；停用/重载时运行时自动
退订全部 handler、取消全部 timer、撤回列表贡献。

### 4.2 安全库与指令预算

- 打开的库：`base`（去掉 `dofile` / `loadfile`）、`table`、`string`、`math`、`utf8`、
  `coroutine`；`io` / `os` / `package` / `debug` **不打开**（文件读写走 `host.fs.*`，
  网络走 `host.http.request`，时间/日期走 `host.time.*`）；
- `print` 被重定向到宿主日志（INFO，多参数用 tab 分隔）；
- **指令预算**：每次脚本调用（chunk / `on_load` / `on_unload` / 事件回调 / timer /
  `process`）约 **4000 万条 Lua 指令**（40 次 hook × 每次 100 万条），超了报
  `脚本执行超过指令预算（可能是死循环）`——防用户脚本死循环拖死宿主线程；
- 每个脚本的每次调用都在 `pcall` 里跑，Lua 错误不会穿过 DLL 边界。

---

## 5. `host.*` API

全局 `host` 表。返回值约定：

- 成功：`true` / 值；
- 失败：`false, "原因"`（动作类）或 `nil, "原因"`（取值类）——**永远检查第二个返回值**；
- 事件负载 / 日志文本都是 UTF-8 字符串。

### 5.1 事件与日志

| API | 返回 | 说明 |
| --- | --- | --- |
| `host.on(topic, fn)` | `true` | 订阅事件；主题支持精确、`prefix.*`、`*`（与宿主总线同一套匹配规则）；同一主题可多个 handler，按注册顺序调用 |
| `host.off(topic[, fn])` | `bool` | 退订；`fn` 省略/nil 时退订该主题全部 handler |
| `host.emit(topic, payload)` | `bool` | 发布事件；`payload` 是字符串（可空 = 空负载） |
| `host.log(level, msg)` | — | `level` 可写 `"debug"/"info"/"warn"/"error"` 或 `SHOT_LOG_*` 数值 |
| `host.version()` | `1` | 脚本 API 版本号（v1 = 1） |

事件回调收到 `payload` 字符串；空负载时参数是 `nil`。handler 抛错 = 该脚本运行期错误，
按"禁用该脚本"处理（§9）。回调在**脚本线程**执行，不是宿主 main 线程，也不是流水线线程。

### 5.2 列表贡献

| API | 返回 | 说明 |
| --- | --- | --- |
| `host.lists.add(list, itemsJson)` | `true` / `false, err` | `itemsJson` 是 JSON **数组文本**（条目对象数组）；owner 固定 `script.host`，每个条目 id 自动加 `<脚本 id>.` 前缀 |
| `host.lists.remove(list, idsJson)` | `true` / `false, err` | `idsJson` 是 JSON 数组或单个 id 字符串（写**未加前缀的原始 id**）；脚本停用时运行时自动撤回它贡献的全部条目 |

- 可贡献的列表：`tray_command_list` / `hotkey_list` / `cli_command_list` / `i18n_source_list`
  以及第三方自定义列表；**宿主生成的只读列表**（`config_list` / `i18n_list` /
  `plugin_list` / `plugin_children_list`）会被拒绝；
- 同一 `(list, owner=script.host, id=<脚本 id>.<原 id>)` 重复 add 是覆盖（与 `lists.add`
  的 upsert 语义一致）；
- 不同脚本的条目不会撞：前缀保证 id 唯一——但用户在热键/CLI 里看到的 id 是带前缀的；
- `i18n_source_list` 的 `target` 会被强制改成 `script.host`（并 WARN 原值），保留语言条目
  `@meta` / `@language/*` 会被拒绝；`host.lists.add` 里写**原始 key**（运行时统一加
  `<脚本 id>.` 前缀，与 `metadata.i18n` 的投影规则一致）；`host.i18n.text` 按同一个 target
  解析。

### 5.3 配置与设置

| API | 返回 | 说明 |
| --- | --- | --- |
| `host.config.get(key)` | `string` / `nil` | 读宿主普通配置（低频；键如 `core/language`） |
| `host.config.set(key, value)` | `bool` | 写宿主普通配置并落盘（低频；字符串值） |
| `host.settings.get(key)` | 按声明类型 / `nil` | 读本脚本配置：`bool`→boolean、`int`/`float`→number、`string`/`enum`/`path`→string；`enabled` 也是本脚本的一项 |
| `host.settings.set(key, value)` | `true` / `false, err` | 写本脚本配置并落盘；会按声明类型校验（BOOL 接受 `true/false` 或 `1/0` 等文本，INT/FLOAT 必须是合法数字，ENUM 必须命中候选）；写 `enabled` 会立刻启停脚本 |

`host.config.*` 是宿主全局配置（写别人的键会影响别的插件），脚本自己的状态优先用
`metadata.config` + `host.settings.*`。两者都是同步写内存 + 宿主随后落盘。

### 5.4 文件系统白名单

| API | 返回 | 说明 |
| --- | --- | --- |
| `host.fs.read(path)` | `string` / `nil, err` | 读文件（单次 ≤ **32 MiB**，超了报错不截断） |
| `host.fs.write(path, data)` | `true` / `false, err` | 写文件（自动创建父目录；覆盖已有文件） |
| `host.fs.exists(path)` | `bool` | 文件或目录是否存在（越界直接 `false`） |
| `host.fs.move(src, dst)` | `true` / `false, err` | 移动/重命名（目标存在则失败，不覆盖） |
| `host.fs.mkdir(path)` | `true` / `false, err` | 创建目录（含父目录；已存在算成功） |
| `host.fs.list(dir)` | 数组 / `nil, err` | 列目录（名字升序；目录名带结尾 `/`） |

路径规则：

- 绝对路径或相对路径都行；**相对路径以宿主数据目录为基准**；
- 归一化（处理 `.` / `..`）后必须落在「数据目录 / 系统图片目录 / scripts 目录」三者之内，
  否则 `nil, 路径越界…`；
- 这是**防手滑**，不是安全沙箱：只做词法前缀判断，不解析符号链接（脚本本来就是用户自己写的
  代码，同进程插件之间完全互信）；
- Windows 走宽字符 API，中文路径可用。

### 5.5 HTTP（仅 Windows）

| API | 返回 | 说明 |
| --- | --- | --- |
| `host.http.request(method, url[, headers[, body[, timeoutMs]]])` | `{status, body}` / `nil, err` | 同步 HTTP(S) 请求（WinHTTP）；`headers` 是 `{[名]=值}` 表；`timeoutMs` 缺省 10000、上限 30000 |

- 拿到 HTTP 响应就算成功（**4xx/5xx 也返回 `status`**，不抛错）；只有传输层失败才 `nil, err`；
- **同步阻塞**调用线程（脚本线程）：不要在事件回调里做长请求，否则会卡住其它脚本与
  `process(img)`（同一把 Lua 锁，§9）；
- 非 Windows（Linux/macOS）返回明确错误——v1 未实现，不要写依赖网络的跨平台脚本。

### 5.6 定时器

| API | 返回 | 说明 |
| --- | --- | --- |
| `host.timer.after(ms, fn)` | id | 一次性定时器（到点在**脚本线程**执行）；`ms` 必须是正整数，上限 24 小时（超过按 24h 算） |
| `host.timer.every(ms, fn)` | id | 周期定时器；`ms` 必须是正整数，上限 24 小时（不补跑错过的轮次） |
| `host.timer.cancel(id)` | `bool` | 取消定时器 |

timer 回调抛错 = 运行期错误，按"禁用该脚本"处理。脚本停用/重载时全部 timer 自动取消。

### 5.7 路径与文本

| API | 返回 | 说明 |
| --- | --- | --- |
| `host.paths.data()` | 路径 | 宿主数据目录（`PLUGFOUNDRY_DATA_DIR` 优先，否则系统默认位置） |
| `host.paths.pictures()` | 路径 | 系统图片目录（Windows 跟随「图片」库重定位） |
| `host.paths.scripts()` | 路径 | 脚本根目录（`PLUGFOUNDRY_SCRIPTS_DIR` 或宿主 exe 旁） |
| `host.i18n.text(key, fallback)` | `string` | 按当前语言取**脚本自己的**文本：`key` 可写相对脚本 id 的形式（`"name"`、`"config.block.label"`）或完整 `<脚本 id>.<key>`；查不到返回 `fallback` |

### 5.8 时间（本地时间）

| API | 返回 | 说明 |
| --- | --- | --- |
| `host.time.now()` | number | 当前 Unix epoch 秒（double，毫秒精度，如 `1763834400.123`）；受系统时钟调整影响，不能当耗时测量用 |
| `host.time.format(fmt[, epoch])` | `string` / `nil, err` | 按**本地时区**格式化时间；`fmt` 是 strftime 格式（UTF-8，≤ **256 字节**，不含 NUL），`epoch` 省略时取当前时间；失败返回 `nil, err`，不抛异常 |

- 时区固定是本地时区（v1 没有 UTC / 时区参数）；`epoch` 是 Unix 秒（可带小数，不足 1 秒
  在格式化时截断），范围 `[0, 32503680000)`（1970-01-01 ~ 3000-01-01），超出返回 `nil, err`；
- `fmt` 只接受 Windows 与 Linux 都实现的转换符：`%Y %y %m %d %e %H %I %M %S %j %C %g %G %u
  %U %V %w %W %z %D %F %T %R %a %A %b %B %h %c %p %r %x %X %n %t %%`；**不支持** `%Z`
  （Windows 下 CRT 会按系统 ANSI 代码页输出时区名，不是 UTF-8；为跨平台一致两个平台都拒绝），
  也不支持 `%#` / `%E` / `%O` / 宽度等扩展——这些返回 `nil, err`（不会崩宿主：MSVC 的
  `strftime` 遇到非法转换符会直接终止进程，所以格式串在调用前校验）；
- UTF-8 字面量原样保留（如 `"%Y年%m月%d日"`）；字面量里的 `%` 要写 `%%`；
- 名称类转换符输出英文（宿主保持 C locale），要中文写中文字面量或 `host.i18n.text` 拼接；
- 典型用法（时间戳水印 / 按日期归档）：

```lua
local stamp = host.time.format("%Y-%m-%d %H:%M:%S")          -- 2026-11-23 01:30:00
local folder = host.paths.data() .. "/archive/" .. host.time.format("%Y/%m/%d")
host.fs.mkdir(folder)
```

---

## 6. processor 脚本与 `img` 对象

### 6.1 处理器链语义

- 声明 `provides: ["shot.image_processor"]` 的脚本必须定义 `process(img)`；
- `script.host` 对宿主只暴露**一张** `shot.image_processor` 表：流水线（或任何调用方）用
  broker 取到这一张表并调用一次，`script.host` 内部按 `order` 升序（同 order 按 id）
  依次调用所有**启用**的 processor 脚本；
- 单个脚本抛 Lua 错误（`error(...)`）→ 只 WARN 并继续下一个脚本，整张表仍对宿主
  返回 0（与宿主"处理器失败继续保存"的语义一致）；
- `process` 什么时候被调用、在哪个线程、一次处理哪张图，都由流水线决定
  （`plugins/capture_pipeline` 在它自己的 worker 线程调用，共享同一张 `ShotImage`）。

### 6.2 `img` 对象

只在一次 `process(img)` 调用期间有效；调用返回后所有 `img` 立即失效——脚本把 `img` 存到
全局下次再用会得到明确的 `img 已失效：只能在 process(img) 调用期间使用`，而不是踩悬空指针。
`process` 的返回值被忽略：成功就正常返回，失败请抛 Lua 错误（`error(...)`）——
`script.host` 会把这次失败记 WARN 并继续下一个 processor。

| API | 返回 | 说明 |
| --- | --- | --- |
| `img:width()` / `img:height()` | 整数 | 只读；不允许修改图像结构 |
| `img:stride()` | 整数 | 行字节跨度，**可以为负**（自底向上存储），也可能大于 `width*4`（行尾填充） |
| `img:channels()` | 整数 | 每像素通道数（v1 只有 4） |
| `img:getPixel(x, y)` | ARGB 整数 / `nil, err` | 越界返回 `nil, err`；颜色是 `0xAARRGGBB` |
| `img:setPixel(x, y, argb)` | `true` / `false, err` | 直接写像素（不混合）；越界返回 `false, err` |
| `img:fill(argb)` | `true` / `false, err` | 整图填充；**忽略传入的 alpha，恒填不透明**（传 `0x00FFFFFF` 也会得到不透明白） |
| `img:drawRect(x, y, w, h, argb[, filled])` | `true` / `false, err` | `filled` 缺省 `false` = 只描最外一圈 1px 边（角像素只画一次）；`filled=true` 填充；按 source-over 做 alpha 合成 |
| `img:drawText(x, y, text, argb, fontSize)` | `true` / `false, err` | `(x,y)` 是第一行文本的左上角；支持 `\n` 换行、`\t` 按 4 空格宽；字号按像素高 1..2048；用系统字体（Windows 优先微软雅黑等 CJK 字体），找不到字体/起点越界/空文本返回 `false` |
| `img:drawImage(path, x, y[, w, h])` | `true` / `false, err` | 叠加 PNG/JPEG（stb 能解码的格式）；`w`/`h` 都 ≤0 = 原尺寸，只给一边 ≤0 时按源图宽高比补另一边，都 >0 = 精确缩放（双线性）；按 source-over 合成；文件 >128 MiB 直接报错 |
| `img:mosaic(x, y, w, h, block)` | `true` / `false, err` | 区域马赛克；`block` 块边长 **必须 ≥2**（超过区域边长时按区域边长处理） |
| `img:blur(x, y, w, h, radius)` | `true` / `false, err` | 区域盒式模糊；`radius` 必须在 **1..32** 之间（会夹到区域边缘） |

### 6.3 图像语义与边界（务必读）

- **颜色统一是 `0xAARRGGBB`**（内存里是 B、G、R、A 顺序，脚本不需要关心）；
- **只能改像素**：`width/height/stride/channels` 只读；v1 只支持 BGRA8，其它格式
  `process` 会直接失败（整张表仍对宿主返回 0，其它脚本照常跑）；
- **越界一律失败，不做静默裁剪**：`getPixel` / `setPixel` 越界 → `nil/false, err`；
  `drawRect` / `drawImage` / `mosaic` / `blur` 的区域必须**完整落在图内**，否则 `false, err`；
  `drawText` 是例外——起点必须在图内，字形超出边缘的部分逐像素裁掉（画一半不报错）；
- `drawImage` / `blur` 对透明像素是**近似处理**（直通 alpha，不做预乘），截图链路本来是不
  透明图，一般不需要关心；
- **图像结构由宿主构造，处理器不能改**：需要缩放/裁剪/换格式，用 saver 或原生 processor。

### 6.4 性能

脚本是解释执行，`img` 原语内部是逐像素循环。量级参考（本机全屏截图，3584×1600）：

- 一次**全屏模糊**约 100 ms、一次**全屏贴图**约 75 ms——在流水线里已经能感到卡顿；
- 建议**只处理区域**：水印/马赛克/边框按固定位置 + 小尺寸画，别对全图做逐像素 Lua 循环；
- 每个脚本的 `process` 都在流水线调用线程上串行执行（同一把 Lua 锁），脚本多、处理重会
  直接拉长截图总耗时；
- 需要全图重活（降噪、复杂滤镜、大图缩放）请写原生 `image_processor` 插件。

---

## 7. 状态机与启停

```
加载（start / 启用 / reload）：
    loading ──成功──▶ enabled
       └────失败──▶ failed（reason 里是原因）
用户禁用（enabled / failed）──▶ disabled（不占 Lua 状态，配置项仍显示）
用户启用（disabled）──▶ loading ──▶ enabled / failed
运行期错误（事件 / timer）──▶ failed（自动禁用）
reload / 修改后重试：failed ──▶ loading ──▶ enabled / failed
```

| 状态 | 含义 |
| --- | --- |
| `loading` | 正在同步加载（对外几乎看不到） |
| `enabled` | Lua 已加载；事件 / timer / `process` 可用 |
| `disabled` | 用户关闭：不占 Lua 状态，但配置项仍显示，随时可再打开 |
| `failed` | metadata 无效 / `main.lua` 缺失 / 编译或 `on_load` 失败 / 事件或 timer 运行期错误；`reason` 在列表里 |

- 启用状态持久化在宿主配置 `script.host/<脚本 id>/enabled`（`1`/`0`），重启保持；
  metadata 的 `enabled.default` 只作为**首次运行**的默认值；
- **同值重复设置不重试**：`failed` 脚本再收到 `enabled=true` 不会重载（避免刷屏）——
  改完脚本要发 `script_host.reload`；
- **运行期错误（事件/timer）会禁用该脚本**（`failed`），不会让宿主或其它脚本崩溃；
- **`process` 失败不改变脚本状态**：只 WARN 并继续下一个 processor；
- 手动重载：
  - `script_host.reload`，空负载 = 重新扫描全部脚本（新增目录加入、消失目录移除、已有脚本
    全部重载）；
  - `script_host.reload`，负载 `{"id":"<脚本 id>"}` = 只重载一个（它不存在时静默忽略）；
  - 设置页脚本子项失败行有「重新加载」按钮；命令行可
    `PlugFoundry.exe --publish script_host.reload` 触发；
- **自动文件监听不在 v1**：改 `main.lua` / `metadata.json` 后必须手动 reload 或重启宿主。

---

## 8. 列表与事件契约（数据形状不进 ABI）

### 8.1 `plugin_children_list`

`script.host` 贡献的**只读**列表（宿主不解释内容，完整 schema 见
[`LISTS.md`](LISTS.md) §5.8）。每个脚本一条，`lists.changed` 通知刷新：

```json
[
  {"id":"mosaic_blur","name":"右下角马赛克","description":"给截图右下角打马赛克",
   "version":"1.0.0","state":"enabled","enabled":true,"order":50,
   "provides":["shot.image_processor"],"scope":"capture.pipeline"}
]
```

| 字段 | 类型 | 说明 |
| --- | --- | --- |
| `id` | string | 脚本 id（`plugin_children.set_enabled` 用它定位） |
| `name` / `description` / `version` | string | 按当前语言解析后的显示名 / 描述 / 版本；`description` 只在非空时出现 |
| `state` | string | `loading` / `enabled` / `disabled` / `failed` |
| `enabled` | bool | 用户期望的开关（`failed` 脚本仍可能是 `true`：用户没关它，只是这次没起来） |
| `reason` | string | 仅 `failed` 时出现：失败原因 |
| `order` | number | 恒有：processor 链顺序（metadata 缺省 1000） |
| `provides` / `scope` | 数组/字符串 | metadata 原文，设置页据此决定脚本显示在哪个 pipeline 的哪个小节；为空时不出现 |

- owner 固定 `script.host`；条目由脚本运行时贡献，**设置页/其它插件只读**；
- 脚本加载/启停/失败/重载后 `script.host` 更新列表并由宿主发 `lists.changed`；
- 语言切换（`lists.changed {list:"i18n_list"}`）后脚本名/描述会按新语言重新投影并发
  `lists.changed`。

### 8.2 启停与重载事件

| 事件 | 方向 | 负载 |
| --- | --- | --- |
| `plugin_children.set_enabled` | 设置页 / 任意插件 → `script.host` | `{"owner":"script.host","id":"<脚本 id>","enabled":true\|false}` |
| `script_host.reload` | 任意插件 / 调试 → `script.host` | 空，或 `{"id":"<脚本 id>"}` |

- `script.host` 只处理 `owner == "script.host"` 的 `plugin_children.set_enabled`，其它 owner
  的条目原样忽略（事件是广播的，别的托管宿主可能用同一主题）；
- `enabled` 接受 JSON 布尔、`0/1` 数字或 `"1"/"0"/"true"/"false"/"on"/"off"` 字符串；
  缺省按 `true`；非法值忽略并 WARN；
- 两个事件由 `script.host` 消费，**不再分发给脚本自身**（脚本收不到这两个主题）；
- 设置页是"即时生效"的：发事件后等 `lists.changed(plugin_children_list)`，5 秒超时兜底，
  见 [`SETTINGS.md`](SETTINGS.md) §6.2。

### 8.3 脚本贡献的其它列表

脚本用 `host.lists.add` 贡献的条目 owner 都是 `script.host`，条目 id 自动加
`<脚本 id>.` 前缀，脚本停用/重载时自动整批撤回：

| 列表 | 典型用法 |
| --- | --- |
| `tray_command_list` | 托盘菜单项：`{"id":"upload","label":"…","event":"my.script.upload","data":""}` |
| `hotkey_list` | 功能热键：`{"id":"upload","combo":"Ctrl+Alt+U","event":"my.script.upload","data":""}` |
| `cli_command_list` | CLI 别名：`{"id":"upload","event":"my.script.upload","expect":["…"],"fail":["…"]}` |
| `i18n_source_list` | 脚本语言表（通常直接用 metadata.i18n，一般不用手写） |
| 第三方自定义列表 | 定义自己的 list id + JSON schema（见 [`LISTS.md`](LISTS.md) §5.9） |

- 条目里的 `label` / `event` 只是数据，宿主/消费方按各自协议解释；
- 用户看到/配置的热键 id 是带前缀的 `<脚本 id>.<原 id>`，脚本之间不会冲突；
- 脚本停用后贡献立刻撤回（托盘项消失、热键撤销、CLI 别名失效）。

---

## 9. 线程与错误处理

```
宿主 main 线程                      script.host 脚本线程              流水线 worker 线程
  │ 事件总线回调                      │ 事件队列（有界 2048）          │
  │  └─ 只入队 + 唤醒 ───────────────▶│ ── 分发事件给各脚本 ──────────▶│ process(img) 直接调用
  │                                  │ ── 跑到期 timer                │ （内部拿同一把 Lua 锁）
  │                                  └─ 启停/重载（plugin_children.set_enabled / script_host.reload）
```

- **一把递归互斥量保护脚本表与全部 Lua 执行**：事件分发、timer、`process(img)` 共用同一把
  锁 → Lua 调用天然串行（Lua 不是线程安全的）；某个脚本在事件回调里同步 HTTP 长请求会
  阻塞其它脚本与 `process`（HTTP 有 30s 上限，但仍应避免）；
- 事件总线回调在宿主 **main 线程只做入队 + notify**，绝不碰脚本表/Lua；
- **脚本线程**只有一个（所有脚本共用），负责事件与 timer；
- **`process(img)` 由流水线 worker 线程直接调用**（不经过事件队列），内部同样拿锁；
- **错误隔离**：
  - 加载期错误 → 该脚本 `failed` + reason，其它脚本/宿主照常；
  - 事件/timer 运行期错误 → 该脚本 `failed` + reason（运行时停掉、撤回贡献）；
  - `process` 失败 → 只 WARN + 继续下一个 processor，脚本状态不变；
  - 所有 Lua 错误都在 `pcall` 内，C++ 异常不跨 DLL 边界；
- 事件队列上限 **2048**：满时丢弃**新事件**并只 WARN 一次（脚本是只读消费者，丢事件比
  无限涨内存好）；长时间卡住的脚本会丢事件，别在回调里做重活；
- 一个进程只支持一个 `script_host` 实例；脚本之间不隔离（同一 Lua 分配器/同一把锁），
  它们本来就是用户自己的代码。

---

## 10. 配置、数据与 i18n

| 数据 | 落点 | 说明 |
| --- | --- | --- |
| `plugin_children_list` | `script.host` 贡献，owner `script.host` | 脚本状态列表（§8.1） |
| `config_list` | 宿主从 `script.host` 的 `shot.configurable` 投影 | 每脚本 `enabled` + `metadata.config`；对外键 `<脚本 id>/<配置键>`，存盘键 `script.host/<脚本 id>/<配置键>` |
| `i18n_source_list` | `script.host` 贡献，target `script.host` | 脚本 `metadata.i18n` 的投影 + 脚本自贡献语言表；key 前缀 `<脚本 id>.` |
| 脚本私有数据 | `host.paths.data()` 之下（或图片/scripts 目录内） | 用 `host.fs.*` 读写；建议每个脚本用自己的子目录 |

脚本的数据目录约定：`host.paths.data()` 是宿主数据目录（Windows 默认
`%LOCALAPPDATA%\PlugFoundry`，可用 `PLUGFOUNDRY_DATA_DIR` 覆盖），不要假设可写位置以外
的路径（fs 白名单会拒绝）。

---

## 11. 安全与性能建议

**信任模型**：脚本 = 用户自己写的代码，与原生插件同进程、完全互信；fs 白名单与 HTTP
只做防手滑，不是沙箱。不要在脚本里执行不可信来源的内容。

建议：

1. **只处理区域**：全屏模糊/贴图在 4K 级截图上要几十到上百毫秒；用固定位置小区域
   （水印、马赛克），避免逐像素 Lua 循环；
2. **事件回调里不做重活**：回调在脚本线程串行执行，同步 HTTP、大文件读写、全图处理都会
   拖慢其它脚本与 `process`；耗时机用 `host.timer.after` 延后或让流水线/原生插件做；
3. **总是检查返回值**：`img:drawImage` 失败（路径错/区域越界）不检查会静默漏画；
4. **不要依赖自动文件监听**：改脚本后发 `script_host.reload`；
5. **热键/托盘/CLI 条目 id 不要改**：用户配置的键是按 id 存的，改 id = 用户要重配；
6. **跨平台脚本要判平台**：HTTP 仅 Windows；字体/路径大小写/中文路径行为有差异；
7. **配置值一律字符串**：`metadata.config.default` 与 `host.settings.set` 的跨边界值是
   字符串（`bool` 在 `host.settings.get` 里会转成 Lua boolean）；
8. **别把 `img` 存到全局**：`process` 返回后失效；需要跨调用保留像素就自己读出来存表；
9. **别写死宿主路径**：用 `host.paths.*` 拿目录；
10. **调试用 `host.log`**：日志在 `%LOCALAPPDATA%\PlugFoundry\logs\host.log`，脚本错误会带
    脚本 id。

---

## 12. 完整示例

### 12.0 SDK 自带的可运行示例（推荐起点）

仓库 `tools/plugin_sdk/scripts/`（导出到 SDK 后是 `<SDK>/scripts/`）自带 **5 个开箱
脚本示例**，不用改宿主、不用编译，整目录拷进宿主 `<exe>/scripts/` 即可：

| 示例目录（= 脚本 id） | 类型 | 用途 |
| --- | --- | --- |
| `example.timestamp_watermark` | processor | 角落半透明背景条 + 当前时间（位置/字号/格式/不透明度可配） |
| `example.mosaic_sensitive` | processor | 右下角 / 底部条 / 自定义矩形马赛克（块大小可配） |
| `example.tray_capture_action` | 动作 | 托盘命令 + 全局热键触发 `capture.request` |
| `example.archive_by_date` | 动作 | 截图后按日期目录复制/移动（`fs.read+write` 复制 / `fs.move` 移动） |
| `example.event_logger` | 动作 | 订阅 `capture.done/failed/lists.changed` 写日志 + 托盘自测命令 |

取用方式（SDK 内 `docs/PLUGIN_TYPES.md` §4.4 有完整安装/验证步骤）：

```bash
# 直接拷（最快）；或用 <SDK>/examples/fetch.ps1|fetch.sh -Name example.timestamp_watermark
cp -R <SDK>/scripts/example.timestamp_watermark <宿主目录>/scripts/
```

每个示例目录都有 `README.md`：一句话需求、metadata 字段解释、配置项表、安装/验证命令、
限制与"什么时候改用原生插件"。下面 §12.1 / §12.2 是**最小骨架**（从零理解脚本结构），
§12.3 是开发期示例/自检，§12.4 是调试。

### 12.1 最小 processor 脚本（右下角马赛克）

`scripts/mosaic_blur/metadata.json`：

```json
{
  "schema": 1,
  "id": "mosaic_blur",
  "name": "右下角马赛克",
  "version": "1.0.0",
  "description": "给截图右下角打马赛克",
  "provides": ["shot.image_processor"],
  "scope": "capture.pipeline",
  "order": 100,
  "config": [
    { "key": "size", "label": "马赛克区域边长", "type": "int", "default": "240",
      "min": 40, "max": 1200, "step": 20 },
    { "key": "block", "label": "色块大小", "type": "int", "default": "16",
      "min": 2, "max": 64, "step": 2 }
  ],
  "i18n": {
    "en-US": { "name": "Bottom-right mosaic", "config.size.label": "Mosaic size",
               "config.block.label": "Block size" }
  }
}
```

`scripts/mosaic_blur/main.lua`：

```lua
local function get_int(key, fallback)
  local value = host.settings.get(key)
  if type(value) == "number" then return math.floor(value) end
  return fallback
end

function process(img)
  local size = math.min(get_int("size", 240), img:width(), img:height())
  local block = get_int("block", 16)
  local x = img:width() - size
  local y = img:height() - size
  local ok, err = img:mosaic(x, y, size, size, block)
  if not ok then
    host.log("warn", "mosaic_blur: " .. tostring(err))
  end
end
```

### 12.2 纯动作脚本（截图完成后归档 + 托盘命令）

`scripts/archive/metadata.json`：

```json
{
  "schema": 1,
  "id": "archive",
  "name": "截图归档",
  "version": "1.0.0",
  "description": "记住最近一张截图，托盘点「归档上一张」时复制到归档目录",
  "config": [
    { "key": "enabled", "label": "启用", "type": "bool", "default": "1" },
    { "key": "folder", "label": "归档目录", "type": "path", "default": "",
      "options": "directory" }
  ],
  "i18n": {
    "en-US": { "name": "Screenshot archive", "config.folder.label": "Archive folder" }
  }
}
```

`scripts/archive/main.lua`：

```lua
local last_path = nil

-- 注意：生命周期回调必须是**全局函数**（运行时按全局名查找 on_load/on_unload/process）
function on_load()
  -- 托盘命令：owner 固定 script.host，item id 会自动变成 archive.archive_last
  local ok, err = host.lists.add("tray_command_list", [[
    [{"id":"archive_last","label":"归档上一张","event":"archive.last","data":"","order":80}]
  ]])
  if not ok then
    host.log("warn", "archive: 贡献托盘命令失败: " .. tostring(err))
  end
end

local function archive(path)
  if not path or path == "" then
    host.log("info", "archive: 还没有截图")
    return
  end
  -- capture.done 是 JSON 文本：取 path 字段并还原 JSON 转义
  local data, read_err = host.fs.read(path)
  if not data then
    host.log("warn", "archive: 读取失败（路径可能不在 fs 白名单内）: " ..
                        tostring(read_err))
    return
  end
  local name = path:match("([^/\\]+)$") or "capture.png"
  local folder = host.settings.get("folder")
  if type(folder) ~= "string" or folder == "" then
    folder = host.paths.data() .. "/archive"
  end
  local dest = folder .. "/" .. name
  local ok, write_err = host.fs.write(dest, data)
  if not ok then
    host.log("warn", "archive: 写入失败: " .. tostring(write_err))
    return
  end
  host.log("info", "archive: 已归档到 " .. dest)
end

host.on("capture.done", function(payload)
  if type(payload) == "string" then
    local path = payload:match('"path"%s*:%s*"([^"]+)"')
    if path then
      last_path = path:gsub("\\(.)", "%1")   -- 还原 JSON 转义（Windows 反斜杠）
    end
  end
end)

host.on("archive.last", function()
  archive(last_path)
end)
```

要点：

- 托盘条目在 `on_load`（或顶层）贡献一次即可；脚本停用时运行时自动撤回，不用手写 remove；
- 事件 handler 里只做轻量工作，真实归档建议把文件 IO 放在 `host.timer.after` 或让原生插件做；
- **`capture.done` 的 `path` 不保证在 fs 白名单内**：image_saver 默认存到系统图片目录
  （白名单内），但用户把保存目录配到别处时 `host.fs.read` 会拒绝。需要处理任意路径时，
  读文件/移动文件应交给原生插件；
- Lua 没有 `os` / `io` 库：日期用 `host.time.*`、文件/目录用 `host.fs.*`（白名单内），
  重活或任意路径让原生插件做。**SDK 自带可直接抄的完整示例**：
  `scripts/example.archive_by_date`（按日期归档，`host.time.format` + fs 复制/移动）、
  `scripts/example.tray_capture_action`（托盘/热键触发截图）、
  `scripts/example.event_logger`（事件日志）；开发期草稿见 `build/verify/script-demo/`。
  同一件事用 DLL 怎么写见 `examples/action_archive`（SDK 示例库，原生插件）。

### 12.3 开发期示例与自检

> **正式示例看 §12.0**（`tools/plugin_sdk/scripts/` → SDK 的 `scripts/`，入库、随 SDK
> 发布）。下面是开发期临时草稿（**不入库**，换机器会丢），放在 `build/verify/script-demo/`：

| 示例 | 演示 |
| --- | --- |
| `mosaic_blur` | processor 脚本：`process(img)` + 马赛克 |
| `archive_notify` | 事件 + 托盘命令 + 配置 |
| `broken_script` | `main.lua` 语法错误 → `failed` + reason |
| `crash_on_event` | 事件运行期错误 → 自动禁用该脚本 |
| `bad_metadata` | 坏 metadata → 只影响自己 |

用 `--test-plugin` 走真实加载路径（隔离数据目录）自检：

```bash
cd build/Windows/bin
PLUGFOUNDRY_SCRIPTS_DIR=<仓库根>/build/verify/script-demo \
  ./PlugFoundry.exe --test-plugin ./plugins/script_host.dll \
                    --json-out ../verify/script_host-demo-report.json --keep-data --language zh-CN
```

- 不带 `PLUGFOUNDRY_SCRIPTS_DIR` 时脚本目录是 `<隔离数据目录>/scripts`（通常不存在），
  自检走"没有脚本"路径，仍然 PASS；
- `--keep-data` 保留隔离数据目录，可直接看 `logs/host.log` 里的脚本加载 / `lists.add` /
  错误隔离日志。

### 12.4 调试

```bash
# 触发一次重载（空负载 = 全部；可加 --data '{"id":"mosaic_blur"}' 只重载一个）
PlugFoundry.exe --publish script_host.reload

# 截图后观察脚本处理（与普通截图命令一致）
PlugFoundry.exe --capture
```

日志锚点：`脚本已启用: <名>（<id> v<版本>）` / `脚本加载失败: <原因>` /
`脚本运行期错误，已禁用: <原因>` / `脚本已重载`。

---

## 13. DSH 写脚本指引

面向 DSH（或任何用离线 SDK 写插件的 AI）的决策与操作步骤。**先判断该写脚本还是原生插件**：

```
需要改截图像素（水印/马赛克/边框/简单调色）？
  ├─ 是，且区域小、性能要求不高 ──▶ 写 processor 脚本（本节）
  └─ 是，但全图逐像素/大图缩放/复杂算法 ──▶ 原生 image_processor 插件（SDK 模板）
需要截图后做动作（归档/上传/通知）──▶ 纯动作脚本（事件 + 可选托盘/热键/CLI）
需要执行外部命令/任意系统 API、换采集/保存、做 UI、写流水线、用第三方库 ──▶ 原生插件（SDK 模板/示例库）
```

步骤：

1. **确定脚本根目录**：用户宿主的 `<exe>/scripts`（Windows 便携包是
   `PlugFoundry-<版本>-win64/scripts`）。不要写进 `plugins/`；不要假设仓库里有 `scripts/`。
2. **建脚本目录** `<scripts>/<id>/`：id 用小写字母/数字/下划线（如 `time_watermark`），
   会进配置键与列表条目 id，发布后不要改。
3. **写 `metadata.json`**：最小 `{"id","name","version","provides"}`；配置项用 §3.2 的
   字符串默认值；英语用户加 `i18n.en-US`。
4. **写 `main.lua`**：processor 脚本必须定义 `process(img)`；动作脚本订阅事件
   （`host.on("capture.done", ...)`）。先照 §12.1 / §12.2 的骨架改。
5. **本地验证**（不需要编译）：
   - `python -c "import json;json.load(open(...))"` 校验 JSON；
   - 用 `PLUGFOUNDRY_SCRIPTS_DIR=<临时目录>` 启动宿主/`--test-plugin`，看日志
     `脚本已启用` / `failed` 原因；
   - 触发真实事件（`--publish` / 托盘 / 热键）验收效果；
   - 改完发 `--publish script_host.reload` 让改动生效（v1 无文件监听）。
6. **交付**：把整个 `<id>/` 目录拷进用户的 `scripts/`，重启宿主或发一次
   `script_host.reload`；卸载 = 删目录。不需要 DLL、不需要 SDK、不需要改宿主。
7. **发布前自查**：§15 检查清单 + 错误路径（文件不存在、区域越界、空配置）都要走到。

注意：

- **脚本目录路径以用户环境为准**：不同安装方式（便携包/源码构建）不一样，别写死；
- **同步给用户的信息**：脚本是用户自己代码、完全信任；HTTP 仅 Windows；热重载要手动；
- 需要本地化时，把 `name` / `config.<key>.label` 等写进 `i18n`，不要只写中文；
- 不改宿主源码、不改 SDK：脚本是运行时产物，**不要**为脚本 Pack 一个 DLL。

---

## 14. 已知限制（v1）

1. `host.http.request` 只在 Windows 实现（WinHTTP）；Linux/macOS 返回明确错误；
2. `host.fs.*` 只做词法白名单，不解析符号链接；
3. **没有自动文件监听**：改脚本要发 `script_host.reload`（或重启宿主）；
4. 所有 Lua 调用共用一把锁：某个脚本在事件回调里做同步 HTTP 长请求会阻塞其它脚本与
   `process(img)`（HTTP 上限 30s）；
5. 运行期错误（事件/timer）按"禁用该脚本"处理；`process(img)` 失败只 WARN 并继续；
6. 一个进程只支持一个 `script_host` 实例；脚本之间不隔离（同一 Lua 分配器/同一把锁）；
7. processor 脚本只能改像素，不能改尺寸/stride/格式；v1 只支持 BGRA8；
8. `provides` 里只有 `shot.image_processor` 真正生效；其它接口只记录；
9. 脚本不能直接调用其它插件能力（没有 broker 访问权限）；
10. 脚本不支持加密/打包分发（纯文本目录）；
11. `host.time.*` 只做本地时间格式化：没有 UTC / 时区参数、没有字符串解析（`parse`）、
    不支持 `%Z` 与 `%#`/`%E`/`%O`/宽度等扩展；格式串最多 256 字节。

---

## 15. 检查清单

写/改脚本提交前：

- [ ] `metadata.json` 是合法 JSON，`id` 只含 `字母/数字/_/./-` 且 ≤64，`name` 非空？
- [ ] 声明了 `provides: ["shot.image_processor"]` 的脚本定义了全局 `process(img)`？
- [ ] 配置项 `key` 在脚本内唯一、没有占用保留键 `enabled`；`default` 一律字符串？
- [ ] 所有 `host.*` 调用的错误分支都处理了（`false/nil, err`）？
- [ ] `img` 操作区域都有边界检查；没有把 `img` 存到全局跨调用使用？
- [ ] 事件回调里没有同步长任务（HTTP / 大文件 / 全图循环）？
- [ ] 用 `PLUGFOUNDRY_SCRIPTS_DIR` + `--test-plugin`/真实宿主验证过启用、失败原因与重载？
- [ ] 托盘/热键/CLI 贡献的 id 发布后不再改；多语言写进了 `i18n`？
- [ ] 用户数据写到 `host.paths.data()` 之下（fs 白名单内）？
- [ ] 改了列表/事件契约的内容 -> 同步 `document/LISTS.md` §5.8 / `document/EVENT_BUS.md` §4？
