# Lua 脚本插件（零编译，优先路线）

> 事实源：PlugFoundry 仓库 `document/SCRIPTING.md`（SDK 内为 `docs/SCRIPTING.md`）。
> 本文是写脚本时的"边写边查"卡片：包格式、`host.*` / `img.*` API、贡献列表、
> 安装验证、已知限制，以及两个可直接抄的完整示例。
> 环境要求：**只要宿主里带原生插件 `script_host`（`script.host`），不需要 SDK、不需要编译器。**

## 1. 什么时候写脚本，什么时候升级到原生

| 需求 | 脚本（本文） | 原生 DLL |
| --- | --- | --- |
| 截图后改像素：水印 / 打码 / 马赛克 / 模糊 / 边框 / 文字 / 简单调色 | ✅ processor 脚本 | 全图逐像素、大图缩放/裁剪/换格式时才需要 |
| 截图后做动作：日志 / 归档 / 复制 / 上传 / 跑命令 / 托盘命令 / 热键动作 / CLI 别名 | ✅ 动作脚本 | 需要长期后台线程、复杂状态或高性能时 |
| 加设置项、中英文案 | ✅ `metadata.config` + `metadata.i18n` | 同样可做，但没有必要 |
| 换采集 / 保存实现、做 UI / 覆盖层、新增流水线、用第三方库（OpenCV 等） | ❌ | ✅ 必须原生 |
| 改图片尺寸 / stride / 像素格式，或输出/编码文件 | ❌ v1 只能改像素 | ✅ 必须原生（processor 不能改结构，saver 才能写文件） |
| 需要系统 API（Win32/DBus、注册表、窗口、剪贴板、第三方库） | ❌ 没有 `os` / `io` / FFI | ✅ 必须原生 |
| 需要**实时系统时间** | ✅ 0.3.0 起有 `host.time.*`（旧宿主回退，见 §5.5） | 旧宿主且不想升级时写原生 processor |

判断口诀：**"改像素"或"截图后做件事"→ 先写脚本；"换能力/做 UI/碰系统"→ 原生插件。**
用户明确要 Rust 时按原生路线（SDK 模板是 C++，Rust 可自己做 C ABI 导出，风险自负）。

## 2. 脚本包格式

```text
<脚本根>/                      ← 默认 <宿主 exe 所在目录>/scripts，见 §3
└── <脚本 id>/
    ├── metadata.json          ← 必需：身份 / 能力 / 分组 / 配置 / 语言表
    └── main.lua               ← 必需：脚本实现
```

- 只有脚本根下的**一级子目录**是脚本；其它普通文件/隐藏目录跳过，按名字排序扫描。
- `metadata.json` 的 `id` 缺省等于目录名；两者不一致时以 metadata 为准（不建议）。
- 脚本集合是**运行期快照**：新增/删除目录后要发一次 `script_host.reload`（v1 没有文件监听）。
- **不要把脚本放进 `plugins/`**：那是宿主扫描 DLL 的目录；脚本根是独立概念。

### 2.1 `metadata.json` 字段

```json
{
  "schema": 1,
  "id": "text_watermark",
  "name": "右下角文字水印",
  "version": "1.0.0",
  "description": "在截图右下角画一行文字（零编译脚本）",
  "provides": ["shot.image_processor"],
  "scope": "capture.pipeline",
  "order": 100,
  "config": [
    { "key": "text", "label": "水印文字", "type": "string", "default": "PlugFoundry" },
    { "key": "size", "label": "字号", "type": "int", "default": "28",
      "min": 8, "max": 96, "step": 2, "tooltip": "像素高度" }
  ],
  "i18n": {
    "en-US": { "name": "Text watermark", "config.text.label": "Watermark text" }
  }
}
```

| 字段 | 必填 | 说明 |
| --- | --- | --- |
| `schema` | 否 | metadata 格式版本，v1 写 `1`（解析器接受该字段，不做版本门禁） |
| `id` | 否 | 脚本 id，缺省 = 目录名；只允许 `字母/数字/_/./-`，长度 1..64，发布后不要改（会进配置键、列表条目 id 与 i18n key） |
| `name` / `description` / `version` | 否 | 显示名 / 描述 / 版本；缺省 `id` / 空串 / `"0.0.0"` |
| `provides` | 否 | 能力接口数组。v1 **只有 `shot.image_processor` 真正生效**：声明了就必须定义全局 `process(img)`，否则加载失败；其它接口只记录 |
| `scope` | 否 | 归属的流水线 id（设置页插件树分组用，如 `capture.pipeline`）；空 = 公共脚本。**只影响展示** |
| `order` | 否 | processor 链顺序：小的先跑，缺省 `1000`（夹到 ±1000000），同 order 按脚本 id 排序 |
| `config` | 否 | 配置项数组，见 §6.1；保留键 `enabled` 由运行时统一加 |
| `i18n` | 否 | 语言表 `{语言标签: {key: 文本}}`，见 §6.4 |

坏 metadata / 缺 `main.lua` / 编译失败 / `on_load` 抛错只会把**该脚本**标记 `failed` 并写原因，
其它脚本与宿主照常运行；修好后发 `script_host.reload` 重试。

### 2.2 Lua 运行时约束

- Lua 5.5，每个启用的脚本一个独立 `lua_State`；顶层 chunk 加载时执行一次，然后可选
  `on_load()`，之后接受事件 / timer / `process(img)`；停用/重载前调用可选 `on_unload()`。
- 打开的安全库：`base`（去掉 `dofile`/`loadfile`）、`table`、`string`、`math`、`utf8`、
  `coroutine`；**没有 `io` / `os` / `package` / `debug`**。文件读写走 `host.fs.*`，
  网络走 `host.http.request`，`print` 重定向到宿主日志。
- 每次脚本调用（chunk / 回调 / timer / `process`）约 **4000 万条 Lua 指令**预算，
  死循环会被中止并报错；所有 Lua 错误都在 `pcall` 内，不会击穿宿主。
- **同一把 Lua 锁**：事件、timer、`process(img)` 串行执行。在事件回调里做同步 HTTP、
  大文件读写或全图循环会卡住其它脚本和截图流水线。

## 3. 脚本根目录与示例来源

脚本根按以下顺序确定：

1. 环境变量 `PLUGFOUNDRY_SCRIPTS_DIR` 非空 → 直接用它（测试/自定义位置；不要求目录存在）；
2. 否则 `<宿主 exe 所在目录>/scripts`（插件 DLL 在 `<exe>/plugins` 下时自动上跳一层；
   DLL 与 exe 同目录的布局则用 DLL 所在目录）。

目录不存在只记一条 INFO，"没有脚本"是合法状态。

示例与自取：

- 宿主源码仓库：`tools/plugin_sdk/scripts/<name>/`（由 SDK 打包成 `<SDK>/scripts/<name>/`），
  目前带 5 个完整示例：`example.timestamp_watermark`（时间戳水印）、
  `example.mosaic_sensitive`（敏感区域马赛克）、`example.archive_by_date`（按日期归档）、
  `example.event_logger`（事件日志）、`example.tray_capture_action`（托盘动作），
  每个都有 `README.md`；以目录清单为准；
- 宿主文档 `document/SCRIPTING.md` §12 还有两段最小示例；
- 开发期临时示例可以放 `build/verify/script-demo/`（gitignored、不入库），用
  `PLUGFOUNDRY_SCRIPTS_DIR` 指过去；
- 没有 SDK 也能写脚本：脚本是纯文本，直接照本文示例建目录即可。

## 4. `host.*` API

全局表 `host`。返回值约定：成功 `true` / 值；失败 `false, "原因"`（动作类）或
`nil, "原因"`（取值类）——**永远检查第二个返回值**。事件负载、日志文本都是 UTF-8 字符串。

### 4.1 事件与日志

| API | 返回 | 说明 |
| --- | --- | --- |
| `host.on(topic, fn)` | `true` | 订阅事件；主题支持精确、`prefix.*`、`*`；同一主题可多个 handler，按注册顺序调用；回调参数是 payload 字符串，空负载为 `nil` |
| `host.off(topic[, fn])` | `bool` | 退订；省略 `fn` 退订该主题全部 handler |
| `host.emit(topic, payload)` | `bool` | 发布事件；payload 是字符串，可空 = 空负载 |
| `host.log(level, msg)` | — | level 写 `"debug" / "info" / "warn" / "error"`（也接受 `SHOT_LOG_*` 数值） |
| `host.version()` | `1` | 脚本 API 版本号（v1 = 1） |

订阅在顶层或 `on_load` 里注册都可以；停用/重载时运行时自动退订全部 handler，
不用手写 `off`。事件回调抛错 = 该脚本运行期错误 → 自动禁用（§7）。

### 4.2 列表贡献（托盘 / 热键 / CLI / i18n）

| API | 返回 | 说明 |
| --- | --- | --- |
| `host.lists.add(list, itemsJson)` | `true` / `false, err` | `itemsJson` 是 JSON **数组文本**；owner 固定 `script.host`，条目 id 自动加 `<脚本 id>.` 前缀 |
| `host.lists.remove(list, idsJson)` | `true` / `false, err` | 参数是 JSON 数组或单个 id 字符串；写**未加前缀的原始 id**；停用/重载时运行时自动撤回全部贡献，一般不用手写 |

- 可贡献：`tray_command_list` / `hotkey_list` / `cli_command_list` / `i18n_source_list`
  和第三方自定义列表；宿主生成的只读列表（`config_list` / `i18n_list` / `plugin_list` /
  `plugin_children_list`）会被拒绝。
- 同一 `(list, script.host, <脚本 id>.<原 id>)` 重复 add 是覆盖（upsert）。
- `i18n_source_list` 的 `target` 会被强制改成 `script.host`，写原始 key（运行时统一加前缀）。

### 4.3 配置与设置

| API | 返回 | 说明 |
| --- | --- | --- |
| `host.config.get(key)` | `string` / `nil` | 读宿主普通配置（低频，如 `core/language`） |
| `host.config.set(key, value)` | `bool` | 写宿主配置并落盘（低频；字符串值；会影响别的插件） |
| `host.settings.get(key)` | 按声明类型 / `nil` | 读**本脚本**配置：`bool`→boolean，`int`/`float`→number，其余→string；`enabled` 也是一项 |
| `host.settings.set(key, value)` | `true` / `false, err` | 写本脚本配置并落盘，按声明类型校验；写 `enabled` 会立刻启停脚本 |

自己的状态优先用 `metadata.config` + `host.settings.*`（持久化在
`script.host/<脚本 id>/<配置键>`，重启保持）；`host.config.*` 是全局配置，别滥用。

### 4.4 文件系统（白名单）

| API | 返回 | 说明 |
| --- | --- | --- |
| `host.fs.read(path)` | `string` / `nil, err` | 读文件（单次 ≤ 32 MiB，超了报错不截断） |
| `host.fs.write(path, data)` | `true` / `false, err` | 写文件（自动建父目录；覆盖已有文件） |
| `host.fs.exists(path)` | `bool` | 文件/目录是否存在（越界直接 `false`） |
| `host.fs.move(src, dst)` | `true` / `false, err` | 移动/重命名（目标存在则失败，不覆盖） |
| `host.fs.mkdir(path)` | `true` / `false, err` | 建目录（含父目录；已存在算成功） |
| `host.fs.list(dir)` | 数组 / `nil, err` | 列目录（名字升序；目录名带结尾 `/`） |

- 绝对/相对路径都行；**相对路径以宿主数据目录为基准**；归一化后必须落在
  「数据目录 / 系统图片目录 / scripts 目录」三者内，否则 `nil, 路径越界…`；
- 这是防手滑的词法白名单，**不是安全沙箱**（不解析符号链接；脚本与插件完全互信）；
- 用户数据建议写到 `host.paths.data()` 下自己的子目录。

### 4.5 HTTP（仅 Windows）

| API | 返回 | 说明 |
| --- | --- | --- |
| `host.http.request(method, url[, headers[, body[, timeoutMs]]])` | `{status, body}` / `nil, err` | 同步 HTTP(S)（WinHTTP）；`headers` 是 `{名=值}` 表；timeoutMs 缺省 10000、上限 30000 |

4xx/5xx 也返回 `{status, body}`，只有传输层失败才 `nil, err`；**同步阻塞脚本线程**，
别在事件回调里做长请求；非 Windows 返回明确错误（v1 未实现，不要写跨平台联网脚本）。

### 4.6 定时器

| API | 返回 | 说明 |
| --- | --- | --- |
| `host.timer.after(ms, fn)` | id | 一次性定时器（在脚本线程执行）；ms 正整数，上限 24h |
| `host.timer.every(ms, fn)` | id | 周期定时器（不补跑错过的轮次）；ms 正整数，上限 24h |
| `host.timer.cancel(id)` | `bool` | 取消定时器 |

timer 回调抛错 = 运行期错误 → 禁用该脚本；停用/重载时自动取消全部 timer。

### 4.7 路径与文本

| API | 返回 | 说明 |
| --- | --- | --- |
| `host.paths.data()` | 路径 | 宿主数据目录（`%LOCALAPPDATA%\PlugFoundry`，可用 `PLUGFOUNDRY_DATA_DIR` 覆盖） |
| `host.paths.pictures()` | 路径 | 系统图片目录（Windows 跟随「图片」库重定位） |
| `host.paths.scripts()` | 路径 | 脚本根目录 |
| `host.i18n.text(key, fallback)` | `string` | 取**本脚本**文本：key 可写相对 id 的 `"name"` / `"config.text.label"`，也可写完整 `<脚本 id>.<key>`；查不到返回 fallback |

时间接口（`host.time.*`，0.3.0 起）单独放在 §5.5（时间戳水印/日期归档会用到）。

## 5. `img` 对象与像素效果

### 5.1 处理器链语义

- 声明 `provides: ["shot.image_processor"]` 的脚本必须定义**全局** `process(img)`；
- `script_host` 对宿主只暴露一张 `shot.image_processor` 表：按 `order` 升序调用所有
  **启用**的 processor 脚本；单个脚本抛错只 WARN 并继续下一个，整表仍对宿主返回 0；
- `process` 的返回值被忽略：成功正常返回，失败请 `error(...)`；
- `img` 只在本次 `process(img)` 调用期间有效，存到全局下次再用会得到
  `img 已失效：只能在 process(img) 调用期间使用`。

### 5.2 API

| API | 返回 | 说明 |
| --- | --- | --- |
| `img:width()` / `img:height()` | 整数 | 只读 |
| `img:stride()` | 整数 | 行字节跨度，**可为负**（自底向上存储），也可能 > `width*4`（行尾填充） |
| `img:channels()` | 整数 | 每像素通道数（v1 只有 4） |
| `img:getPixel(x, y)` | ARGB 整数 / `nil, err` | 越界返回 `nil, err` |
| `img:setPixel(x, y, argb)` | `true` / `false, err` | 直接写像素（不混合）；越界 `false, err` |
| `img:fill(argb)` | `true` / `false, err` | 整图填充；**忽略 alpha，恒填不透明** |
| `img:drawRect(x, y, w, h, argb[, filled])` | `true` / `false, err` | `filled` 缺省 false = 1px 描边；true = 填充；按 source-over 做 alpha 合成 |
| `img:drawText(x, y, text, argb, fontSize)` | `true` / `false, err` | `(x,y)` 第一行左上角；支持 `\n`、`\t`（4 空格）；字号 1..2048；系统字体（Windows 优先 CJK 字体）；起点越界/空文本/找不到字体返回 false；字形超出边缘的部分逐像素裁掉 |
| `img:drawImage(path, x, y[, w, h])` | `true` / `false, err` | 叠加 PNG/JPEG；`w`/`h` 都 ≤0 = 原尺寸，只给一边按比例补，都 >0 = 双线性缩放；文件 >128 MiB 报错 |
| `img:mosaic(x, y, w, h, block)` | `true` / `false, err` | 区域马赛克；`block` 必须 ≥2 |
| `img:blur(x, y, w, h, radius)` | `true` / `false, err` | 区域盒式模糊；`radius` 1..32 |

### 5.3 语义与边界（务必读）

- **颜色统一 `0xAARRGGBB`**（内存里是 B、G、R、A 顺序，脚本不用关心）；
- **只能改像素**：`width/height/stride/channels` 只读；v1 只支持 BGRA8；
- **越界一律失败，不做静默裁剪**：`getPixel` / `setPixel` 越界失败；
  `drawRect` / `drawImage` / `mosaic` / `blur` 的区域必须**完整落在图内**，否则 `false, err`；
  `drawText` 例外：起点须在图内，字形超出部分裁掉不报错；
- `drawImage` / `blur` 对透明像素是近似处理（直通 alpha，不预乘），截图一般是不透明图；
- 需要缩放/裁剪/换格式/写文件 → 原生 saver/processor，脚本做不到。

### 5.4 性能量级

解释执行，`img` 原语内部是逐像素循环。参考（3584×1600 全屏截图）：全屏模糊约 100 ms、
全屏贴图约 75 ms，流水线里已能感到卡顿。**只处理固定位置的小区域**（水印、马赛克、边框），
不要写 Lua 逐像素大循环；全图重活写原生 processor。

### 5.5 时间 API（0.3.0 起；旧宿主需回退）

Lua 运行时**不提供 `os` 库**。`script_host`（0.3.0 起）提供本地时间接口；旧宿主没有
`host.time`，脚本要自己判断并回退（画配置文字 / 不画时间）。SDK 脚本示例
`example.timestamp_watermark` 就是按这个方式写的，可直接抄。

| API | 返回 | 说明 |
| --- | --- | --- |
| `host.time.now()` | number | 当前 Unix epoch 秒（double，毫秒精度；不会失败） |
| `host.time.format(fmt[, epoch])` | `string` / `nil, err` | 按**本地时间**格式化；`fmt` 是 strftime 风格格式串（≤256 字节、不能为空/含 NUL）；省略 `epoch` = 当前时间；`epoch` 是 0 .. 3000-01-01 的 Unix 秒 |

- 支持的转换符（两个平台都实现、输出 ASCII 的那些）：`%Y %y %m %d %e %H %I %M %S %j %C %g %G %u %V %w %W %z %D %F %T %R %a %A %b %B %h %c %p %r %x %X %n %t %%`；
  `%Z`、`%#`、`%E`、`%O`、宽度/精度等扩展不支持（返回 `nil, err`，不会崩宿主）；
- 格式串里非 `%` 的文本（含中文，如 `"%Y年%m月%d日"`）原样保留；
- 调用前先判断 `type(host.time) == "table" and type(host.time.format) == "function"`；
  失败返回 `nil, err`，要处理错误分支；
- 需要复杂排版（描边、阴影、旋转、精确字宽）仍应写原生 processor。

## 6. 配置项、列表贡献与 i18n

### 6.1 配置项

| 字段 | 必填 | 说明 |
| --- | --- | --- |
| `key` | ✅ | 脚本内唯一；`enabled` 是保留键 |
| `label` | 否 | 显示名（空时用 key）；可被 i18n `config.<key>.label` 覆盖 |
| `type` | 否 | `string` / `bool` / `int` / `float` / `enum` / `path`；缺省 `string`；不认识按 `string` |
| `default` | 否 | 默认值，**一律字符串**（`"1"` / `"28"` / `"a.png"`）；空串合法 |
| `min` / `max` / `step` | 否 | 仅 INT/FLOAT 有意义 |
| `options` | 否 | ENUM 用 `"a\|b\|c"`；PATH 用 `"directory"` / `"file"` |
| `tooltip` | 否 | 悬停提示，可被 i18n `config.<key>.tooltip` 覆盖 |

`enabled` 是每个脚本都有的 BOOL 配置项（即使 metadata 没写）：设置页勾选 → 立即启停；
metadata 里写 `enabled` 只覆盖 `default` / `label` / `tooltip`。配置值持久化在
`script.host/<脚本 id>/<配置键>`，脚本里用 `host.settings.get/set` 读写。

### 6.2 托盘 / 热键 / CLI 贡献

在 `on_load()`（或顶层）里贡献一次即可；停用/重载时运行时自动整批撤回：

```lua
-- 托盘命令：点击时宿主 publish item.event（这里 data 为空）
host.lists.add("tray_command_list", [[
  [{"id":"save_note","label":"记录最近截图","event":"capture_note.save","data":"","order":200}]
]])

-- 功能热键：只贡献数据，注册由 hotkey.main 负责（不要自己 RegisterHotKey）
host.lists.add("hotkey_list", [[
  [{"id":"save_note","combo":"Ctrl+Alt+N","event":"capture_note.save","data":"","label":"记录最近截图"}]
]])

-- CLI 别名：`PlugFoundry --note` = 发布 capture_note.save 并等待结果主题
host.lists.add("cli_command_list", [[
  [{"id":"note","event":"capture_note.save","data":"",
    "expect":["capture_note.saved"],"fail":["capture_note.failed"],"timeout_ms":10000}]
]])
```

- 用户看到/配置的 id 是带前缀的 `<脚本 id>.<原 id>`（同名 id 不会撞）；
- `label` 可以直接写字面量；要跟随语言时写**完整文本 key** `<脚本 id>.<metadata.i18n 里的原始 key>`
  （metadata 的 key 会被加 `<脚本 id>.` 前缀），不确定就先用字面量；
- 条目 `id` 发布后不要改：用户配置的热键/CLI 是按 id 存的。

### 6.3 事件

常用主题（订阅或发布）：

| 主题 | 方向 | 负载 |
| --- | --- | --- |
| `capture.request` | 发布 → `capture.pipeline` | 空 = 整屏；`{"mode":"region","region":{x,y,width,height}}` = 裁剪 |
| `capture.done` | 订阅 | `{"path":"...","width":1920,"height":1080,"processors":2}`，`path` 是最终绝对路径 |
| `capture.failed` | 订阅 | `{"stage":"capture"\|"save","reason":"..."}` |
| `config.applied` | 订阅 | 空；一批设置提交完成 |
| `script_host.reload` | 发布 → `script.host` | 空 = 重扫全部；`{"id":"<脚本 id>"}` = 只重载一个 |
| `plugin_children.set_enabled` | 发布 → `script.host` | `{"owner":"script.host","id":"<脚本 id>","enabled":true}` |

负载上限 64 KiB，大对象（像素）不进总线；订阅回调跑在脚本线程，回调里只做轻量工作。

### 6.4 i18n

`metadata.i18n` 是 `{语言标签: {key: 文本}}`，加载后投影成 `i18n_source_list`
（owner/target 都是 `script.host`，key 自动加 `<脚本 id>.` 前缀）。可以覆盖的约定 key：
`name` / `description` / `config.<配置键>.label` / `config.<配置键>.tooltip`；
其它自定义 key 用 `host.i18n.text("key", fallback)` 取。查不到时按宿主回退链，
最终回退 metadata 原文。

## 7. 状态、失败与重载

```text
加载（启动/启用/reload）：loading ──成功──▶ enabled
                               └──失败──▶ failed（reason 写进 plugin_children_list）
用户禁用：enabled/failed ──▶ disabled      用户启用：disabled ──▶ loading ──▶ enabled/failed
运行期错误（事件/timer）──▶ failed（自动禁用，撤回列表贡献）
改完脚本：failed / enabled ──▶ reload ──▶ loading ──▶ enabled/failed
```

| 状态 | 含义 |
| --- | --- |
| `enabled` | Lua 已加载；事件 / timer / `process` 可用 |
| `disabled` | 用户关闭：不占 Lua 状态，配置项仍显示，可随时再开 |
| `failed` | metadata 无效 / `main.lua` 缺失 / 编译或 `on_load` 失败 / 事件或 timer 运行期错误；`reason` 在列表里 |

- 启用状态持久化在 `script.host/<脚本 id>/enabled`，重启保持；
- **同值重复设置不重试**：`failed` 脚本再收到 `enabled=true` 不会重载，改完要发
  `script_host.reload`；
- 运行期错误（事件/timer）→ 禁用该脚本；**`process` 失败只 WARN**、继续下一个 processor、
  脚本状态不变；
- 手动重载：`PlugFoundry.exe --publish script_host.reload`（空负载 = 全量）；
  只重载一个：`--publish script_host.reload --data "{\"id\":\"<脚本 id>\"}"`；
  设置页脚本子项失败行也有「重新加载」按钮；
- **v1 没有自动文件监听**：改 `main.lua` / `metadata.json` 必须手动 reload 或重启宿主。

状态列表 `plugin_children_list`（只读，owner `script.host`）每个脚本一条：
`id / name / description / version / state / enabled / reason? / order / provides / scope`；
设置页「插件」页签的 `script.host` 子组按它即时启停，不走「应用」事务。

## 8. 安装与验证

### 8.1 安装

1. 把整个 `<脚本 id>/` 目录（`metadata.json` + `main.lua`）拷进宿主的脚本根：
   便携包是 `<宿主目录>/scripts/`，源码构建是 `build/Windows/bin/scripts/`；
   开发期用 `PLUGFOUNDRY_SCRIPTS_DIR` 指到测试目录，不要写进 `plugins/`。
2. 重启宿主，或发一次 `script_host.reload`；设置页「插件」页签能看到脚本子组，
   勾选即时启停（失败行带原因与「重新加载」）。
3. 卸载 = 关宿主 → 删除该目录 → 重启（必要时清理 `config.json` 里
   `script.host/<脚本 id>/...` 残留；不清理也不会报错）。

**不需要**编译、打包 DLL、安装 SDK；不要为脚本需求安装编译器。

### 8.2 自检：`--test-plugin script_host.dll`

脚本没有独立 DLL，用宿主对原生插件 `script_host` 做自检，再用
`PLUGFOUNDRY_SCRIPTS_DIR` 让自检加载你的脚本目录（隔离数据目录，不碰用户配置）：

```powershell
# 交互验证（真实截图，处理器效果直接看 output PNG）
$env:PLUGFOUNDRY_SCRIPTS_DIR = "D:\work\my-scripts"
PlugFoundry.exe --publish capture.request --expect capture.done --fail capture.failed
```

```bat
:: 脚本宿主的加载/失败原因自检（--keep-data 保留隔离数据目录便于看日志）
set PLUGFOUNDRY_SCRIPTS_DIR=D:\work\my-scripts
PlugFoundry.exe --test-plugin plugins\script_host.dll ^
    --json-out script_host-report.json --keep-data --language zh-CN
```

- 不带 `PLUGFOUNDRY_SCRIPTS_DIR` 时脚本根是 `<隔离数据目录>/scripts`（通常不存在），
  自检走"没有脚本"路径仍然 PASS；
- 读 `report.json`：`result` / `summary` / `checks[]`；脚本加载失败原因也会进宿主日志；
- 真实截图验收：`--publish capture.request --expect capture.done --fail capture.failed`
  （或插件齐全时的 `--capture` 别名）→ exit 0 且 stdout 打印 `capture.done` JSON；
  processor 看落盘图；动作脚本看日志/目标文件/托盘菜单。
- 日志锚点（`%LOCALAPPDATA%\PlugFoundry\logs\host.log`）：
  `脚本已启用: <名>（<id> v<版本>）` / `脚本加载失败: <原因>` /
  `脚本运行期错误，已禁用: <原因>` / `脚本已重载`；
- 写脚本前先做 JSON 校验：`python -c "import json;json.load(open('metadata.json',encoding='utf-8'))"`
  （或任意等价的严格 JSON 校验），坏 JSON 会让脚本直接 `failed`。

### 8.3 交付话术要点

- 交付物：脚本目录（纯文本），不是 DLL；不需要 SDK/编译器；
- 安装：拷目录 + reload；卸载：删目录；
- 验证：上面 8.2 的自检命令 + 一次真实截图；
- 限制：HTTP 仅 Windows；没有文件监听；性能适合区域处理；不能改尺寸/格式（见 §9）。

## 9. 已知限制（v1）

1. `host.http.request` 只在 Windows 实现（WinHTTP）；Linux/macOS 返回明确错误；
2. `host.fs.*` 只做词法白名单，不解析符号链接；
3. **没有自动文件监听**：改脚本要发 `script_host.reload`（或重启宿主）；
4. 所有 Lua 调用共用一把锁：事件回调里的同步 HTTP / 大文件读写会阻塞其它脚本与
   `process(img)`（HTTP 上限 30s）；
5. 运行期错误（事件/timer）按"禁用该脚本"处理；`process` 失败只 WARN 并继续；
6. 一个进程只支持一个 `script_host` 实例；脚本之间不隔离（同一 Lua 分配器/同一把锁）；
7. processor 脚本**只能改像素**，不能改尺寸/stride/格式；v1 只支持 BGRA8；
8. `provides` 里只有 `shot.image_processor` 真正生效，其它接口只记录；
9. 脚本不能直接调用其它插件能力（没有 broker 访问；截图发 `capture.request`，
   保存交给流水线）；
10. 脚本没有 `os` / `io` / `debug` 库，也没有剪贴板、窗口、注册表等 OS API；系统时间用
    `host.time.*`（0.3.0 起；旧宿主回退到静态文字），其余 OS 需求写原生插件；
11. 不支持加密/打包分发（纯文本目录）。

## 10. 完整示例 1：processor 文字水印（零编译）

`scripts/text_watermark/metadata.json`：

```json
{
  "schema": 1,
  "id": "text_watermark",
  "name": "右下角文字水印",
  "version": "1.0.0",
  "description": "在截图右下角画一行文字（零编译 processor 脚本）",
  "provides": ["shot.image_processor"],
  "scope": "capture.pipeline",
  "order": 100,
  "config": [
    { "key": "text", "label": "水印文字", "type": "string", "default": "PlugFoundry" },
    { "key": "size", "label": "字号（像素）", "type": "int", "default": "28",
      "min": 8, "max": 96, "step": 2 },
    { "key": "margin", "label": "边距（像素）", "type": "int", "default": "24",
      "min": 0, "max": 200, "step": 4 },
    { "key": "alpha", "label": "不透明度", "type": "int", "default": "204",
      "min": 0, "max": 255, "step": 17, "tooltip": "0..255，204 ≈ 80%" }
  ],
  "i18n": {
    "en-US": {
      "name": "Bottom-right text watermark",
      "config.text.label": "Watermark text",
      "config.size.label": "Font size (px)",
      "config.margin.label": "Margin (px)",
      "config.alpha.label": "Opacity"
    }
  }
}
```

`scripts/text_watermark/main.lua`：

```lua
-- 右下角文字水印：演示 process(img) + host.settings + img:drawText。
-- 注意：Lua 没有 os 库；宿主提供 host.time.* 时可画实时时间（见 §5.5，旧宿主自行回退），
-- 否则画配置文字；需要复杂排版（描边/阴影/精确字宽）请写原生 processor。

local function int_setting(key, fallback)
  local value = host.settings.get(key)
  if type(value) == "number" then
    return math.floor(value)
  end
  return fallback
end

function on_load()
  host.log("info", "text_watermark: 已加载")
end

function process(img)
  local text = host.settings.get("text")
  if type(text) ~= "string" or text == "" then
    text = "PlugFoundry"
  end
  local size = int_setting("size", 28)
  local margin = int_setting("margin", 24)
  local alpha = int_setting("alpha", 204)

  -- 简单估算文字宽度（字形超出的部分 drawText 会逐像素裁掉，不会报错）
  local approx_width = #text * math.ceil(size * 0.6)
  local x = math.max(0, img:width() - approx_width - margin)
  local y = math.max(0, img:height() - size - margin)
  local argb = (alpha << 24) | 0x00FFFFFF   -- 0xAARRGGBB：白色 + 可配不透明度

  local ok, err = img:drawText(x, y, text, argb, size)
  if not ok then
    host.log("warn", "text_watermark: drawText 失败: " .. tostring(err))
    error("drawText 失败: " .. tostring(err))   -- 让 script_host 记 WARN 并继续下一个脚本
  end
end
```

验证：自检（§8.2）→ 设置页 `script.host` 分区改文字/字号 → 截一张图看右下角。

## 11. 完整示例 2：动作脚本 + 托盘命令（零编译）

`scripts/capture_note/metadata.json`：

```json
{
  "schema": 1,
  "id": "capture_note",
  "name": "截图备注",
  "version": "1.0.0",
  "description": "记住最近一张截图路径，托盘点「记录最近截图」时写进备注文件",
  "provides": [],
  "scope": "capture.pipeline",
  "config": [
    { "key": "journal", "label": "备注文件名", "type": "string", "default": "capture_note.txt" }
  ],
  "i18n": {
    "en-US": { "name": "Capture note", "config.journal.label": "Journal file name" }
  }
}
```

`scripts/capture_note/main.lua`：

```lua
-- 纯动作脚本：订阅截图完成事件 + 贡献一条托盘命令 + 用 host.fs 写数据目录。
-- 生命周期回调必须是全局函数（运行时按全局名查找 on_load / on_unload / process）。

local last_path = nil

function on_load()
  -- 托盘条目 id 会自动变成 capture_note.save_note；停用/重载时自动撤回。
  local ok, err = host.lists.add("tray_command_list", [[
    [{"id":"save_note","label":"记录最近截图","event":"capture_note.save","data":"","order":200}]
  ]])
  if not ok then
    host.log("warn", "capture_note: 贡献托盘命令失败: " .. tostring(err))
  end
end

host.on("capture.done", function(payload)
  if type(payload) ~= "string" then
    return
  end
  -- capture.done 是 JSON 文本：取 path 字段并还原 JSON 转义（Windows 反斜杠）
  local path = payload:match('"path"%s*:%s*"([^"]+)"')
  if path then
    last_path = path:gsub("\\(.)", "%1")
  end
end)

host.on("capture_note.save", function()
  if not last_path or last_path == "" then
    host.log("info", "capture_note: 还没有截图")
    host.emit("capture_note.failed", "{}")   -- CLI 别名等待的失败主题
    return
  end
  local name = host.settings.get("journal")
  if type(name) ~= "string" or name == "" then
    name = "capture_note.txt"
  end
  local dest = host.paths.data() .. "/" .. name
  local old = host.fs.read(dest) or ""
  local ok, err = host.fs.write(dest, old .. last_path .. "\n")
  if ok then
    host.log("info", "capture_note: 已记录 " .. dest)
    host.emit("capture_note.saved", "{}")    -- CLI 别名等待的成功主题
  else
    host.log("warn", "capture_note: 写入失败: " .. tostring(err))
    host.emit("capture_note.failed", "{}")
  end
end)
```

验证：自检 → 截一张图 → 托盘菜单点「记录最近截图」（或
`PlugFoundry.exe --publish capture_note.save --expect capture_note.saved --fail capture_note.failed`，
插件加载后也可以用贡献的别名 `PlugFoundry --note`）→ 看数据目录
`%LOCALAPPDATA%\PlugFoundry\capture_note.txt`。

注意：**`capture.done` 的 `path` 不保证在 `host.fs` 白名单内**——默认保存位置在系统图片
目录（白名单内），但用户把保存目录配到别处时 `host.fs.read` 会拒绝；需要处理任意路径时，
把读文件/移动文件交给原生插件。

## 12. 检查清单

提交脚本前：

- [ ] `metadata.json` 是严格合法 JSON；`id` 只含 `字母/数字/_/./-` 且 ≤64；`name` 非空？
- [ ] 声明 `provides: ["shot.image_processor"]` 的脚本定义了全局 `process(img)`？
- [ ] 配置项 `key` 在脚本内唯一、没有占用保留键 `enabled`；`default` 一律字符串？
- [ ] 所有 `host.*` 调用的错误分支都处理了（`false/nil, err`）？
- [ ] `img` 操作区域都有边界检查；没有把 `img` 存到全局跨调用使用？
- [ ] 事件回调里没有同步长任务（HTTP / 大文件 / 全图循环）？
- [ ] 用 `PLUGFOUNDRY_SCRIPTS_DIR` + `--test-plugin` / 真实宿主验证过启用、失败原因与 reload？
- [ ] 托盘/热键/CLI 贡献的 id 发布后不再改；多语言写进 `i18n`？
- [ ] 用户数据写到 `host.paths.data()` 之下（fs 白名单内）？
- [ ] 确认需求不需要改尺寸/格式、系统 API、第三方库——那些要原生插件？

相关文档（宿主源码仓库 `document/`，SDK 内 `docs/`）：`SCRIPTING.md`（本文件事实源）、
`LISTS.md` §5.8（`plugin_children_list`）、`EVENT_BUS.md` §4（脚本启停/重载主题）、
`SETTINGS.md` §6.2（设置页脚本子组）、`PIPELINE.md` §2（流水线如何收集处理器）。
