# script_host —— 脚本插件宿主（Lua 解释器）

这是第一方原生插件 `script.host`：它把 `scripts/` 目录下的 Lua 脚本当作"非 DLL 插件"
加载，脚本通过宿主服务参与协作，不需要编译、不需要 SDK 工具链。

- 对宿主暴露 **一张** `shot.image_processor` 表：内部按脚本 `order` 依次调用所有启用
  processor 脚本，单个脚本失败只 WARN 并继续（与宿主处理器语义一致）。
- **不作为流水线的阶段子插件**：`role == "script_host"` 的运行时宿主被排除在入口禁用级联与
  `plugin_list.dependents` 之外——禁用 `capture.pipeline` 不会连带关掉 script.host（否则用户
  的动作脚本 / 托盘 / 热键贡献会被一起关掉）；该排除只作用于级联与展示，加载顺序、逆序
  卸载与热重扫的消费者保护不变。
- 同时实现 `shot.configurable`：每脚本一项 `enabled` + metadata 里声明的配置项，
  脚本集合/状态变化后重建 `config_list`。
- 脚本状态与启停通过 `plugin_children_list` / `plugin_children.set_enabled` 与 UI 交互
  （插件页树按 pipeline → 能力小节 → 「脚本插件」子组展示，见 `build/design/plugin-tree-ui.md`）。

## 目录

```
scripts/<脚本 id>/
    metadata.json    # id / name / provides / scope / order / config / i18n
    main.lua         # 脚本实现（可选 process(img) / on_load / on_unload + host.* API）
```

脚本目录解析顺序：

1. 环境变量 `PLUGFOUNDRY_SCRIPTS_DIR`（非空即用，便于测试/自定义位置；旧名 `PLUGIN_SHOT_SCRIPTS_DIR` 仍兼容）；
2. 否则 `<宿主 exe 所在目录>/scripts`。插件 DLL 在 `<exe 目录>/plugins` 下时自动上跳一层；
   其它布局（DLL 与 exe 同目录）直接用 DLL 所在目录。

> 环境变量只影响"脚本从哪加载"；脚本的 `host.fs.*` 白名单始终是
> 「数据目录 / 图片目录 / scripts 目录」三者（见下文）。

## metadata.json

```json
{
  "schema": 1,
  "id": "mosaic_blur",
  "name": "右下角马赛克",
  "version": "1.0.0",
  "description": "给截图右下角打马赛克",
  "provides": ["shot.image_processor"],
  "scope": "capture.pipeline",
  "order": 50,
  "config": [
    { "key": "enabled", "label": "启用", "type": "bool", "default": "1" },
    { "key": "block", "label": "马赛克块大小", "type": "int", "default": "12",
      "min": 2, "max": 64, "step": 2, "tooltip": "色块边长（像素）" }
  ],
  "i18n": {
    "zh-CN": { "name": "右下角马赛克", "config.block.label": "马赛克块大小" },
    "en-US": { "name": "Bottom-right mosaic", "config.block.label": "Mosaic block size" }
  }
}
```

| 字段 | 必填 | 说明 |
| --- | --- | --- |
| `schema` | 否 | metadata 格式版本，v1 写 `1`；解析器接受该字段但不做版本门禁（写别的值不会拒绝，按 v1 字段解析） |
| `id` | 否 | 脚本 id（默认目录名）。只允许 `字母/数字/_/./-`，≤64；会进配置键与列表条目 id |
| `name` / `description` / `version` | 否 | 显示名/描述/版本（默认 id / 空 / `0.0.0`） |
| `provides` | 否 | 能力接口数组；v1 只支持 `shot.image_processor`（声明了就必须有全局 `process(img)`） |
| `scope` | 否 | 归属的 pipeline id（插件页分组用）；空 = 公共脚本 |
| `order` | 否 | processor 链顺序（小的先跑，缺省 1000） |
| `config` | 否 | 配置项数组；`enabled` 是运行时统一加的开关，metadata 里可覆盖它的 label/default |
| `i18n` | 否 | `{语言标签: {key: 文本}}`；key 支持 `name` / `description` / `config.<配置键>.label/tooltip` 及脚本自用文本 |

配置项类型：`string` / `bool` / `int` / `float`（还接受 `enum`（options 用 `a|b|c` 或数组）、
`path`（options 用 `directory`/`file`））。值一律用字符串表达（与 `ShotConfigDesc` 一致）。
不认识的 `type` 静默按 `string` 处理（v1 不额外告警），设置页显示成文本框。

**坏 metadata 只影响自己**：解析失败/`main.lua` 不存在/编译失败/`on_load` 抛错都会把该脚本
标记 `failed` 并把原因写进 `plugin_children_list` 的 `reason`，其它脚本与宿主照常运行。

## Lua 运行时

- Lua 5.5（vcpkg `lua` port），每个启用的脚本一个 `lua_State`；
- 打开的安全子集：**base（去掉 `dofile`/`loadfile`）、table、string、math、utf8、coroutine**；
  `io`/`os`/`package`/`debug` 不打开（时间/日期用 `host.time.*`，文件用 `host.fs.*`，
  网络用 `host.http.request`——打开 `os` 会顺带把环境变量、进程控制暴露给用户脚本）；
  `print` 被重定向到宿主日志；
- 指令预算：单次脚本调用约 4000 万条指令，超了报
  `脚本执行超过指令预算（可能是死循环）` 并禁用该脚本——防用户脚本死循环拖死宿主线程；
- 所有 Lua 调用由 script_host 用一把互斥量串行化（事件回调、timer、`process(img)`）。

**链接方式与静态混合布局（0.3.0 起）**：

- 动态 triplet（`x64-windows`）下 vcpkg `lua` 是 DLL，script_host 的 CMake 在
  `--target script_host` 单目标构建时会兜底拷 `lua.dll` 到宿主 exe 旁；
- 静态混合布局（`x64-windows-static-md`，见 AGENTS.md §6.1.1）下 `lua` 是静态库，直接链进
  `plugins/script_host.dll`：**bin 根目录没有 `lua.dll`**，发布物只需一个插件 DLL。
  CMake 用导入目标的 `TYPE` 判断，只在 SHARED_LIBRARY 时才做拷贝。

`main.lua` 里可以定义：

```lua
function on_load() end                 -- 可选：加载成功后调用
function on_unload() end               -- 可选：停用/卸载/重载前调用
function process(img) return true end  -- provides 含 shot.image_processor 时必须
host.on("capture.done", function(payload) end)  -- 顶层或 on_load 里注册
```

## 脚本 API（全局 `host`）

| API | 返回 | 说明 |
| --- | --- | --- |
| `host.on(topic, fn)` | `true` | 订阅事件；主题支持精确、`prefix.*`、`*`（与宿主总线同一套匹配规则） |
| `host.off(topic, fn)` | `bool` | 退订；`fn` 省略/nil 时退订该主题全部 handler |
| `host.emit(topic, payload)` | `bool` | 发布事件（payload 字符串，可空） |
| `host.log(level, msg)` | – | `level` 可写 `"debug"/"info"/"warn"/"error"` 或 `SHOT_LOG_*` 数值 |
| `host.version()` | `1` | 脚本 API 版本号 |
| `host.lists.add(list, itemsJson)` | `true` / `nil,err` | 贡献列表条目；item id 运行时自动加 `<脚本 id>.` 前缀，owner 固定 `script.host` |
| `host.lists.remove(list, idsJson)` | `true` / `nil,err` | 撤回条目；`idsJson` 是 JSON 数组或单个 id 字符串 |
| `host.config.get(key)` | `string` / `nil` | 读宿主普通配置（低频） |
| `host.config.set(key, value)` | `bool` | 写宿主普通配置并落盘 |
| `host.settings.get(key)` | 按声明类型 / `nil` | 读本脚本配置（`bool`→boolean、`int`/`float`→number、其它→string） |
| `host.settings.set(key, value)` | `true` / `nil,err` | 写本脚本配置并落盘（`enabled` 会立刻启停脚本） |
| `host.fs.read(path)` | `string` / `nil,err` | 读文件（≤32 MiB） |
| `host.fs.write(path, data)` | `true` / `nil,err` | 写文件（自动建父目录） |
| `host.fs.exists(path)` | `bool` | 是否存在（越界直接 `false`） |
| `host.fs.move(src, dst)` | `true` / `nil,err` | 移动/重命名（目标存在则失败） |
| `host.fs.mkdir(path)` | `true` / `nil,err` | 建目录（含父目录，已存在算成功） |
| `host.fs.list(dir)` | 数组 / `nil,err` | 列目录（名字升序，目录名带结尾 `/`） |
| `host.http.request(method, url[, headers[, body[, timeoutMs]]])` | `{status, body}` / `nil,err` | 同步 HTTP(S)；v1 只在 Windows 用 WinHTTP 实现，超时上限 30s |
| `host.timer.after(ms, fn)` | id | 一次性定时器（脚本线程执行） |
| `host.timer.every(ms, fn)` | id | 周期定时器（间隔上限 24h） |
| `host.timer.cancel(id)` | `bool` | 取消定时器 |
| `host.time.now()` | number | 当前 Unix epoch 秒（double，毫秒精度，如 `1763834400.123`；受系统时钟调整影响） |
| `host.time.format(fmt[, epoch])` | `string` / `nil,err` | 本地时间格式化；`fmt` 是 strftime 格式（UTF-8，≤256 字节，不含 NUL），`epoch` 省略取当前时间 |
| `host.paths.data()` | 路径 | 宿主数据目录（`PLUGFOUNDRY_DATA_DIR` 优先；旧名 `PLUGIN_SHOT_DATA_DIR` 仍兼容） |
| `host.paths.pictures()` | 路径 | 系统图片目录（Windows 跟随「图片」库重定位） |
| `host.paths.scripts()` | 路径 | 脚本根目录 |
| `host.i18n.text(key, fallback)` | `string` | 按当前语言取脚本自己的文本 key（相对脚本 id，如 `"name"`；也接受完整 `<脚本 id>.<key>`） |

### 时间与日期（host.time）

`os` 库不打开，时间/日期统一走 `host.time.*`（只读、不阻塞脚本线程；C++ 侧用
`localtime_s`/`localtime_r`，线程安全）：

```lua
-- 时间戳水印 / 按日期归档：
local stamp = host.time.format("%Y-%m-%d %H:%M:%S")          -- 2026-11-23 01:30:00
local folder = host.paths.data() .. "/archive/" .. host.time.format("%Y/%m/%d")
host.fs.mkdir(folder)

-- 格式化一个已知时间戳（Unix 秒；比如自己在 capture.done 里记下的 host.time.now()）：
local text, err = host.time.format("%Y%m%d_%H%M%S", 1763834400.123)
if not text then
    host.log("warn", "时间格式化失败: " .. err)
end
```

- 固定用**本地时区**（v1 不做 UTC / 时区参数）；`epoch` 是 Unix 秒（可带小数，不足 1 秒的部分
  在格式化时截断），范围 `[0, 32503680000)`（1970-01-01 ~ 3000-01-01），超出返回 `nil,err`；
- 支持 `strftime` 标准转换符：`%Y %y %m %d %e %H %I %M %S %j %C %g %G %u %U %V %w %W %z
  %D %F %T %R %a %A %b %B %h %c %p %r %x %X %n %t %%`；**不支持** `%Z`（Windows 下 CRT 会按
  系统 ANSI 代码页输出时区名，不是 UTF-8；为跨平台一致两个平台都拒绝），也不支持
  `%#`/`%E`/`%O`/宽度等扩展——这些返回 `nil,err` 而不是让宿主崩（MSVC 的 `strftime` 遇到
  非法转换符会直接终止进程，所以格式串在调用前校验）；
- 宿主保持 C locale：`%a/%A/%b/%B/%c/%p/%r/%x/%X` 输出英文，要中文请写 UTF-8 字面量
  （如 `"%Y年%m月%d日"`）或用 `host.i18n.text` 拼接；字面量里的 `%` 要写 `%%`；
- 失败（格式非法/超长/含 NUL、epoch 越界、平台 `strftime` 返回 0）一律返回 `nil,err`，
  不抛未捕获异常。

### fs 白名单

`host.fs.*` 的路径（相对路径以**数据目录**为基准）归一化后必须落在
「数据目录 / 系统图片目录 / scripts 目录」之一内，否则返回 `nil, 路径越界…`。
这是**防手滑**，不是安全沙箱：词法前缀判断不解析符号链接（脚本本来就是用户自己的代码）。

### processor 脚本的 `img` 对象

只在一次 `process(img)` 调用期间有效；调用返回后所有 `img` 立即失效（脚本把 img 存到
全局下次再用会得到明确的 `img 已失效` 错误，而不是踩悬空指针）。

| API | 返回 | 说明 |
| --- | --- | --- |
| `img:width()` / `height()` / `stride()` / `channels()` | 整数 | 只读；不允许修改图像结构（ABI 规定） |
| `img:getPixel(x, y)` | ARGB 整数 / `nil,err` | 越界返回 nil+err |
| `img:setPixel(x, y, argb)` | `true` / `false,err` | |
| `img:fill(argb)` | `true` / `false,err` | |
| `img:drawRect(x, y, w, h, argb[, filled])` | `true` / `false,err` | `filled` 缺省 false（描边） |
| `img:drawText(x, y, text, argb, fontSize)` | `true` / `false,err` | 文字依赖 stb_truetype + 系统字体 |
| `img:drawImage(path, x, y[, w, h])` | `true` / `false,err` | 叠加 PNG/JPEG；w/h ≤0 用原尺寸 |
| `img:mosaic(x, y, w, h, block)` | `true` / `false,err` | 块边长 ≥2 |
| `img:blur(x, y, w, h, radius)` | `true` / `false,err` | 半径 1..32 |

## 事件与启停

- 脚本订阅任何宿主主题（`capture.*`、`lists.changed`、自己的自定义主题……）；
- 事件总线回调在宿主 main 线程只入队，由脚本线程串行执行 → 回调里可以放心做
  `host.settings.set` / `host.lists.add`；但 `host.http.request` 是同步阻塞，长轮询会
  卡住脚本线程（并让 `process(img)` 排队等锁），**不要**在事件回调里做长任务；
- `plugin_children.set_enabled`（事件，负载 `{"owner":"script.host","id":"<脚本 id>","enabled":true|false}`）
  即时启停单个脚本：停 = 退订事件、取消 timer、撤回列表贡献、调用 `on_unload`；起 = 重新加载 Lua；
- `script_host.reload`（事件，负载空 = 全部，或 `{"id":"<脚本 id>"}`）= 手动热重载：
  重新读 metadata、重新加载 Lua、重建列表/配置；
- 文件自动监听是 v1 之后的 TODO；改脚本后发一次 `script_host.reload` 即可生效。

## 运行时状态机

`loading → enabled / disabled / failed`：

- **enabled**：Lua 已加载，事件/timer/process 可用；
- **disabled**：用户关闭（`host.settings.set("enabled", false)` 或 `plugin_children.set_enabled`），
  不占 Lua 状态，但配置项仍显示，随时可再打开；
- **failed**：metadata 无效 / `main.lua` 缺失 / 编译或 `on_load` 失败 / 事件或 timer 运行期报错。
  `reason` 在 `plugin_children_list` 里；修改脚本后 `script_host.reload` 会重试加载。

`enabled` 状态持久化在宿主配置 `script.host/<脚本 id>/enabled`（1/0），重启保持。

### 对外列表/事件（数据形状不进 ABI）

| 数据 | 落点 | 说明 |
| --- | --- | --- |
| `plugin_children_list` | 本插件贡献，owner `script.host` | 每脚本 `{id,name,description?,version,state,reason?,provides?,scope?,order?,enabled}`，变化后宿主发 `lists.changed` |
| `plugin_children.set_enabled` | 事件 | 托管子项即时启停（只有 script_host 处理 owner=script.host 的条目） |
| `config_list` | 宿主生成的投影 | 每脚本 `enabled` + metadata.config；键 `<脚本 id>/<配置键>`，存盘键 `script.host/<脚本 id>/<配置键>` |
| `i18n_source_list` | 本插件贡献，target `script.host` | 脚本 `metadata.i18n` 的投影；脚本名/描述/配置 label 按当前语言解析 |

## 示例与调试

示例脚本（不入库）可以放在 `build/verify/script-demo/`：`mosaic_blur`（processor）、
`archive_notify`（事件 + 托盘命令）、`broken_script`（语法错误）、`crash_on_event`
（事件运行期错误）、`bad_metadata`（坏 metadata）。

```bash
cd build/Windows/bin
PLUGFOUNDRY_SCRIPTS_DIR=<仓库根>/build/verify/script-demo \
  ./PlugFoundry.exe --test-plugin ./plugins/script_host.dll \
                    --json-out ../verify/script_host-demo-report.json --keep-data --language zh-CN
```

- 不带 `PLUGFOUNDRY_SCRIPTS_DIR` 时脚本目录是 `<隔离数据目录>/scripts`（通常不存在），
  自检会走"没有脚本"路径，仍然 PASS；
- `--keep-data` 保留隔离数据目录，可直接看 `logs/host.log` 里的脚本加载/`lists.add`/错误隔离日志。

## 已知限制（v1）

1. `host.http.request` 只在 Windows 实现（WinHTTP）；Linux/macOS 返回明确错误，待补；
2. `host.fs.*` 只做词法白名单，不解析符号链接；
3. 文件监听未做：改脚本要手动发 `script_host.reload`（或重启宿主）；
4. 所有 Lua 调用共用一把锁：某个脚本在事件回调里做同步 HTTP 长请求会阻塞其它脚本与
   `process(img)`（有 30s 上限）；
5. 运行期错误（事件/timer）按"禁用该脚本"处理；`process(img)` 失败只 WARN 并继续，
   不影响其它处理器（与宿主处理器语义一致）；
6. 一个进程只支持一个 script_host 实例；脚本之间不隔离（同一 Lua 分配器/同一把锁），
   脚本可以互相看环境变量与进程内服务——它们本来就是用户自己写的代码；
7. `host.time.*` 只做**本地时间**：没有 UTC/时区参数、没有字符串解析（`parse`）、不支持
   `%Z` 与 `%#`/`%E`/`%O`/宽度等扩展；格式串只接受跨平台都实现的转换符（完整列表见
   「时间与日期（host.time）」）。

## 文档

- 脚本作者/DSH 单一事实源：[`document/SCRIPTING.md`](../../document/SCRIPTING.md)（脚本包格式、
  `host.*` / `img` API、状态机、线程与错误处理、示例）
- 列表协议：[`document/LISTS.md`](../../document/LISTS.md) §5.8（`plugin_children_list`）
- 事件协议：[`document/EVENT_BUS.md`](../../document/EVENT_BUS.md) §4
  （`plugin_children.set_enabled` / `script_host.reload`）
- 设置页分组树：[`document/SETTINGS.md`](../../document/SETTINGS.md) §6.2
- 设计稿：`build/design/script-host-v1.md`、`build/design/plugin-tree-ui.md`
