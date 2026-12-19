# 插件类型、示例库与自取指南

**目的**：写插件时先按需求确定**路线**（先 Lua 脚本，做不到再 C++ 原生插件），再拿对应
的**完整示例**当起点。本文同时给 DSH（AI 助手）一份**可执行的示例获取流程**：优先用
本地 SDK，其次用 `examples/fetch` 脚本，最后才用 raw/codeload 命令手工取。

**事实源**：示例清单以 `<SDK>/examples/index.json` 为准（C++ 示例与 Lua 脚本示例共用
同一份索引与同一个 fetch 入口）；类型与能力语义以 `docs/AUTHORING.md`、
`docs/CAPTURE.md`、`docs/PIPELINE.md` 为准；脚本包格式/API 以 `docs/SCRIPTING.md` 为准；
SDK 版本/ABI 以 `manifest.json` 为准。本文里的 `<SDK>` 指解压后的
`plugfoundry-sdk-<ver>-win64` 根目录。

---

## 1. 需求 → 先判断写 Lua 还是 C++（先看这张表）

**默认先写 Lua 脚本插件**：`scripts/<id>/` 是纯文本插件，由宿主原生插件 `script_host`
（`script.host`）加载，**零编译、不需要 SDK/编译器**；整个目录拷进宿主 `<exe>/scripts/`
（或 `PLUGFOUNDRY_SCRIPTS_DIR` 指向的目录）后重启宿主 / 发一次 `script_host.reload` 即生效。
脚本能做：截图后改像素（水印 / 马赛克 / 边框 / 简单调色 / 文字）与截图后做动作（归档 /
日志 / 通知 / 托盘 / 热键 / CLI / 发事件），并提供设置项与多语言文案（`host.*` / `img.*`
API 见 `document/SCRIPTING.md`，SDK 内为 `docs/SCRIPTING.md`）。

| 一句话需求 | 首选路线 | 起点（SDK 路径） | 说明 |
| --- | --- | --- | --- |
| 截图落盘前加时间/日期水印 | **Lua processor 脚本** | `scripts/example.timestamp_watermark` | `host.time.*` + `img.drawRect/drawText`；位置/字号/格式/不透明度可配 |
| 把敏感区域打马赛克/模糊 | **Lua processor 脚本** | `scripts/example.mosaic_sensitive` | `img.mosaic`；右下角 / 底部条 / 自定义矩形 |
| 截图保存后按日期归档/复制/移动 | **Lua 动作脚本** | `scripts/example.archive_by_date` | `capture.done` + `host.fs.*` + `host.time.format` |
| 托盘命令 / 全局热键触发截图或自有动作 | **Lua 动作脚本** | `scripts/example.tray_capture_action` | `host.lists.add`（托盘/热键/CLI）+ `host.emit` |
| 只订阅事件、加配置项、记录日志/自测 | **Lua 动作脚本** | `scripts/example.event_logger` | 事件 + `metadata.config` + `metadata.i18n` |
| 需要换采集/保存实现、做 UI/覆盖层、新增一条流水线 | 原生 DLL | `examples/capture_gdi` / `examples/saver_custom` / `examples/pipeline_lite` / `pipeline/templates/pipeline_host` | 脚本 v1 只提供 `shot.image_processor` 与"动作"，没有采集/保存/UI/流水线能力 |
| 需要改图像尺寸/stride/像素格式、编码文件 | 原生 DLL | `examples/saver_custom` / `examples/processor_mosaic` | 脚本 processor 只能改像素，不能改结构；编码/落盘归 saver |
| 需要第三方库（OpenCV 等）/系统 API/全图高性能处理 | 原生 DLL | `examples/processor_mosaic`（+ OpenCV 叠加包）/ `templates/lib_provider` | 脚本无 FFI、无 `io`/`os`，解释执行不适合大图逐像素 |
| 需要网络上传等后置动作 | 先看平台 | 脚本 `host.http.request`（**仅 Windows**）或原生 DLL | Linux/macOS 脚本暂无 HTTP，跨平台请写原生 |
| 需要长期后台线程/复杂状态/进程生命周期 | 原生 DLL | `examples/action_archive` / `pipeline_lite` | 脚本运算在单线程 Lua 锁下同步执行，事件回调做重活会拖住截图链路 |

判断顺序：

```text
只是改像素 / 截图后做件事，区域小、性能不敏感？
  ├─ 是 ──▶ 写 Lua 脚本（scripts/example.*，零编译，抄现成示例改配置即可）
  └─ 否
       ├─ 需要换采集/保存、UI/覆盖层、流水线编排 ──▶ 原生 DLL（下表按类型选示例）
       ├─ 需要改尺寸/格式/编码、第三方库、系统 API ──▶ 原生 DLL
       └─ 需要全图逐像素、大图缩放、长期后台线程 ──▶ 原生 DLL
```

> **Lua 也做不到的典型**（遇到就直接写原生）：需要 `io`/`os` 等系统能力（脚本只有
> `host.fs.*` 白名单文件操作与 `host.time.*`，改脚本要手动 `script_host.reload`）；
> 需要脚本之间直接调用能力（脚本没有 broker 访问）；需要替换采集/保存/UI/流水线；
> 需要跨平台 HTTP（仅 Windows）；需要流式/大文件 IO（`host.fs.read` 单次 ≤32 MiB）。

### 1.1 需要编译时：按类型选 C++ 示例

表中「完整示例」的 SDK 路径是 `<SDK>/examples/<name>`（仓库内是
`tools/plugin_sdk/examples/<name>`）；取用命令见 §4（本地 SDK 用
`new_plugin.cmake -DEXAMPLE=<name>`，没有本地 SDK 用 `examples/fetch.*`）。

| 一句话需求 | 类型（metadata） | 完整示例 | 对应模板 |
| --- | --- | --- | --- |
| 截图落盘后做别的事：归档/复制/上传/通知/跑命令 | Generic（订阅 `capture.done`） | `examples/action_archive` | `templates/generic` |
| 只加托盘菜单 / 功能热键 / CLI 别名，不碰图像 | Generic（`interfaces: []` 也行） | `examples/action_tray_hotkey` | `templates/generic` |
| 改截图像素：水印/打码/模糊/调色/边框 | `shot.image_processor` | `examples/processor_mosaic` | `templates/image_processor` |
| 换保存格式/目录/命名/质量 | `shot.image_saver` | `examples/saver_custom` | `templates/image_saver` |
| 替换/补充屏幕采集 | `shot.screen_capture` | `examples/capture_gdi`（仅 Windows） | 无模板（平台 API） |
| 新增一条流水线：订阅事件 → 借能力 → 发结果 | `role: "pipeline_host"`（`interfaces: []`） | `examples/pipeline_lite` | `pipeline/templates/pipeline_host`（叠加包） |
| 把 OpenCV 等运行库带进进程 | `shot.lib_provider` | 无独立示例 | `templates/lib_provider` |
| 自定义窗口/覆盖层 | `shot.ui_provider` | 无示例（工作量大，先确认） | 无模板 |

---

## 2. 示例能力矩阵

### 2.1 Lua 脚本示例（零编译，`scripts/`）

图例：✅ = 示例演示了该能力；— = 不涉及。

| 示例 | 类型（`index.json`） | 事件 | 配置项 | 图像处理 | 文件 IO | 托盘/热键 | 时间 API |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `example.timestamp_watermark` | `script_processor` | — | ✅ 10 项（位置/字号/格式/透明度/占位文字） | ✅ 半透明背景条 + 文字 | — | — | ✅ `host.time.*` |
| `example.mosaic_sensitive` | `script_processor` | — | ✅ 7 项（区域模式/宽高/块大小） | ✅ 右下角 / 底部条 / 自定义矩形马赛克 | — | — | — |
| `example.tray_capture_action` | `script_action` | ✅ 发 `capture.request` | ✅ 4 项（托盘/热键开关、整屏/区域） | — | — | ✅ 托盘命令 + 全局热键 | — |
| `example.archive_by_date` | `script_action` | ✅ 订阅 `capture.done` | ✅ 4 项（复制/移动、目录、日期格式） | — | ✅ `read`+`write` 复制 / `move` / `mkdir` | — | ✅ `host.time.format` |
| `example.event_logger` | `script_action` | ✅ done/failed/lists.changed + ping/pong | ✅ 4 项（级别/前缀/记录列表变化） | — | — | ✅ 托盘自测命令 | — |

共同点：每个目录是 `<name>/{metadata.json,main.lua,README.md}`，**不需要编译**；拷进
宿主 `<exe>/scripts/`（或 `PLUGFOUNDRY_SCRIPTS_DIR`）后重启 / `script_host.reload`
即生效，由 `script_host` 统一加载、坏脚本只影响自己。安装与验证见 §4.4，完整 API 见
`docs/SCRIPTING.md`。

### 2.2 C++ 示例（需要编译，`examples/`）

图例：✅ = 示例演示了该能力；— = 不涉及。

| 示例 | 类型 | 事件 | 配置项 | 图像处理 | 保存 | 采集 | 流水线/ broker | 托盘/热键/CLI |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `action_archive` | Generic | ✅ 订阅 `capture.done` + worker 线程 | ✅ PATH/ENUM | — | — | — | — | — |
| `action_tray_hotkey` | Generic（零能力） | ✅ 订阅 ping/about/capture.done | — | — | — | — | — | ✅ 三张列表 |
| `processor_mosaic` | image_processor | — | ✅ BOOL/INT ×2 | ✅ 右下角马赛克 | — | — | — | — |
| `saver_custom` | image_saver | — | ✅ PATH/STRING | — | ✅ PNG + 目录/文件名模板 | — | — | — |
| `capture_gdi` | screen_capture | — | — | — | — | ✅ GDI 虚拟桌面 | — | — |
| `pipeline_lite` | pipeline_host | ✅ 请求/结果/失败三主题 | — | — | ✅（借 saver） | ✅（借 capture） | ✅ broker 取表 | — |

共同点：每个示例都是**独立可编译工程**（`CMakeLists.txt` + `metadata.json` + `README.md` +
`src/` + 可选 `include/`），只依赖核心 SDK；`--test-plugin` 能 PASS。

---

## 3. 机器可读索引 `examples/index.json`

数组，每个示例一项：

```json
{
  "name": "processor_mosaic",
  "type": "image_processor",
  "description": "图像处理：给截图右下角区域打马赛克（纯像素处理，BGRA8 正负 stride 都处理）",
  "provides": ["shot.image_processor", "shot.configurable"],
  "requires": [],
  "platform": "all",
  "path": "examples/processor_mosaic",
  "doc": "examples/processor_mosaic/README.md",
  "test": "--test-plugin <dll>"
}
```

Lua 脚本示例条目（`type` 是 `script_processor` / `script_action`，`path` 指向
`scripts/`，`test` 用真实宿主 + `PLUGFOUNDRY_SCRIPTS_DIR`）：

```json
{
  "name": "example.timestamp_watermark",
  "type": "script_processor",
  "description": "脚本（零编译）：截图角落半透明背景条 + 当前时间，位置/字号/时间格式/不透明度可配置",
  "provides": ["shot.image_processor"],
  "requires": ["script.host", "host.time"],
  "platform": "all",
  "path": "scripts/example.timestamp_watermark",
  "doc": "scripts/example.timestamp_watermark/README.md",
  "test": "PLUGFOUNDRY_SCRIPTS_DIR=<SDK>/scripts PlugFoundry.exe --test-plugin <宿主>/plugins/script_host.dll --json-out report.json --keep-data"
}
```

| 字段 | 含义 |
| --- | --- |
| `name` | 示例名 = 目录名；C++ 示例可直接给 `new_plugin.cmake -DEXAMPLE=`，脚本示例（`script_*`）是脚本目录名 |
| `type` | C++：`generic` / `image_processor` / `image_saver` / `screen_capture` / `pipeline_host` / `lib_provider`；Lua：`script_processor`（提供 `shot.image_processor`）/ `script_action`（纯动作脚本） |
| `description` | 一句话用途（中文，便于按关键字挑） |
| `provides` | 示例**提供**的能力 id / 列表 id / 事件主题（`script_*` 条目里是脚本 API / 事件主题，不是 ABI 能力） |
| `requires` | 示例**依赖**的能力 id / 宿主服务 / 其它插件 / 事件主题（脚本示例写 `script.host` / `host.fs` / `host.time` 等） |
| `platform` | `all` 或 `windows`（`windows` 的示例在非 Windows 上构建会被 CMake 跳过） |
| `path` / `doc` | 相对 SDK 根的目录与 README；C++ 在 `examples/<name>/`，Lua 在 `scripts/<name>/` |
| `test` | 自检命令模板：C++ 用 `--test-plugin <dll>`；脚本用 `PLUGFOUNDRY_SCRIPTS_DIR=<脚本根> PlugFoundry.exe --test-plugin <宿主>/plugins/script_host.dll` |

`script_*` 条目与 C++ 条目共用同一份索引和同一套 `fetch.ps1` / `fetch.sh`（`-Name`
直接写脚本目录名，如 `example.timestamp_watermark`）；区别是脚本示例没有 CMake 工程，
取到后拷进宿主 `scripts/` 即生效，不需要编译（见 §4.4）。

---

## 4. DSH 自取示例：三段式

### 4.1 第一段：先看本地 SDK（零网络）

DSH 在写插件前先按顺序找一个可用的 SDK：

```bash
# 1) 用户/环境变量显式指定
echo "$PLUGFOUNDRY_SDK_ROOT"            # Windows: %PLUGFOUNDRY_SDK_ROOT%
# 2) 本机缓存
#    Windows %USERPROFILE%\.plugfoundry-sdk\<ver>\{examples,scripts}
#    Linux/macOS ~/.plugfoundry-sdk/<ver>/{examples,scripts}
# 3) 从宿主源码仓库导出的 SDK（只有维护者/源码环境有）
<repo>/sdk/examples  <repo>/sdk/scripts
```

判据：`<SDK>/manifest.json` 与 `<SDK>/cmake/ShotPlugin.cmake` 同时存在。
然后**不要整包复制**：C++ 示例用脚手架只拷需要的工程；Lua 脚本示例直接拷
`<SDK>/scripts/<name>/` 整个目录（没有 CMake 工程，不需要脚手架）。

```bash
# C++ 示例（需要编译）
cmake -DEXAMPLE=action_archive -DDEST=<你的工程目录> -P <SDK>/tools/new_plugin.cmake
# Lua 脚本示例（零编译）：把目录拷进宿主 scripts/ 即可
cp -R <SDK>/scripts/example.timestamp_watermark <宿主目录>/scripts/
```

（`-DEXAMPLE` 与 `-DTEMPLATE` 二选一；示例是成品工程，没有占位符，原样拷贝。）
也可以直接 `cmake -S <SDK>/examples/<name> -B build -DSHOT_SDK_ROOT=<SDK>` 先编一遍看效果。

### 4.2 第二段：没有本地示例就运行 fetch

两个脚本在 `<SDK>/examples/`（仓库里是 `tools/plugin_sdk/examples/`），参数一致；
**C++ 示例和 Lua 脚本示例共用这一个入口**（两种都支持）：

```powershell
# Windows（PowerShell 5.1+；脚本是 UTF-8+BOM）
powershell -NoProfile -ExecutionPolicy Bypass -File <SDK>\examples\fetch.ps1 `
    -Name action_archive -Dest D:\work\action_archive
# Lua 脚本示例（同样一条命令，不用编译）
powershell -NoProfile -ExecutionPolicy Bypass -File <SDK>\examples\fetch.ps1 `
    -Name example.timestamp_watermark -Dest D:\work\scripts
```

```bash
# Linux / macOS / Git Bash
bash <SDK>/examples/fetch.sh -Name action_archive -Dest ./action_archive
bash <SDK>/examples/fetch.sh -Name example.timestamp_watermark -Dest ./scripts
```

| 参数 | 说明 |
| --- | --- |
| `-Name` | 示例名，或 `all` 取全部；可写多个：`-Name action_archive,example.timestamp_watermark`（Lua 脚本名见 §2.1） |
| `-Dest` | 目标目录；每个示例复制到 `<Dest>/<name>` |
| `-Version` | SDK 版本；缺省从 SDK `manifest.json` / 仓库 `CMakeLists.txt` 推断 |
| `-Source` | `release`（默认，从 GitHub Release 的 SDK zip 里取）或 `repo`（从 codeload 的 main tar.gz 只抽 `tools/plugin_sdk/examples/<name>/` 与 `tools/plugin_sdk/scripts/<name>/`） |
| `-Force` | 目标已存在且非空时覆盖 |
| `-Repo` / `-Ref` | 默认 `explorer-exe-bilibili/PlugFoundry` / `main` |
| 环境变量 | `PLUGFOUNDRY_FETCH_RELEASE_BASE` / `PLUGFOUNDRY_FETCH_CODELOAD_BASE` 可指向镜像（默认官方 GitHub） |

脚本行为：下载 → 校验 `sha256`（release 源）→ 只抽出目标示例 → 打印最终路径
（Lua 脚本会额外提示"拷进宿主 scripts/，不用编译"）。
脚本固定使用现行资产名 `plugfoundry-sdk-<ver>-win64.zip` 和现行环境变量
`PLUGFOUNDRY_FETCH_RELEASE_BASE` / `PLUGFOUNDRY_FETCH_CODELOAD_BASE`；
下载失败直接报错，不回退旧资产名或旧环境变量。
**离线时**会明确报错并提示"直接复制本机 SDK 的 `examples/<name>` 或 `scripts/<name>`"；
不会静默失败。如果 `release` 资产里的 SDK 还没有示例库（老版本 SDK），脚本会提示改用
`-Source repo`。

### 4.3 第三段：fetch 也不可用时用 raw / codeload

仓库是公开的，所以任何一段都能手工执行（把 `<name>` 换成示例名；C++ 示例在
`tools/plugin_sdk/examples/`，Lua 脚本示例在 `tools/plugin_sdk/scripts/`）：

```powershell
# PowerShell：下载 main 分支 zip，取出一个示例
$zip = Join-Path $env:TEMP "plugfoundry-main.zip"
Invoke-WebRequest "https://codeload.github.com/explorer-exe-bilibili/PlugFoundry/zip/refs/heads/main" -OutFile $zip
Expand-Archive $zip (Join-Path $env:TEMP "plugfoundry-main") -Force
# C++ 示例
Copy-Item (Join-Path $env:TEMP "plugfoundry-main\PlugFoundry-main\tools\plugin_sdk\examples\<name>") `
          -Destination "D:\work\<name>" -Recurse
# Lua 脚本示例：把 examples 换成 scripts 即可
Copy-Item (Join-Path $env:TEMP "plugfoundry-main\PlugFoundry-main\tools\plugin_sdk\scripts\<name>") `
          -Destination "D:\work\scripts\<name>" -Recurse
```

```bat
:: cmd + 系统自带 tar.exe：只抽一个示例目录（脚本示例把 examples 换成 scripts）
curl -L "https://codeload.github.com/explorer-exe-bilibili/PlugFoundry/tar.gz/refs/heads/main" -o %TEMP%\plugfoundry-main.tgz
tar -xzf %TEMP%\plugfoundry-main.tgz -C %TEMP% "*/tools/plugin_sdk/examples/<name>/*"
tar -xzf %TEMP%\plugfoundry-main.tgz -C %TEMP% "*/tools/plugin_sdk/scripts/<name>/*"
```

```bash
# 单文件 raw（例如只想要索引或某个 README）
curl -fsSL "https://raw.githubusercontent.com/explorer-exe-bilibili/PlugFoundry/main/tools/plugin_sdk/examples/index.json"
curl -fsSL "https://raw.githubusercontent.com/explorer-exe-bilibili/PlugFoundry/main/tools/plugin_sdk/examples/<name>/README.md"
curl -fsSL "https://raw.githubusercontent.com/explorer-exe-bilibili/PlugFoundry/main/tools/plugin_sdk/scripts/<name>/README.md"
```

> `tools/plugin_sdk/{examples,scripts}/` 是**仓库内路径**；SDK 解压后同一份内容在
> `<SDK>/{examples,scripts}/`。raw/codeload 取到的是仓库 main 分支，可能比手里的 SDK 新
> （契约只有在 `abi.major` 变化时才不兼容；`metadata.abi.major` 写 SDK 的 major 即可）。

### 4.4 Lua 脚本示例：安装与验证（不需要编译）

脚本示例没有 CMake 工程，取到后的使用链路与 C++ 示例完全不同：

```text
<Dest>/example.timestamp_watermark/     ← fetch 取到的脚本目录（metadata.json + main.lua + README.md）
        │  整个目录拷进脚本根（不要放进 plugins/，那是 DLL 插件目录）
        ▼
<宿主 exe 目录>/scripts/example.timestamp_watermark/
        │  重启宿主，或对运行中的宿主发重载
        ▼
PlugFoundry.exe --publish script_host.reload
        │  （v1 没有文件监听：改 main.lua / metadata.json 后必须 reload 或重启）
        ▼
设置页「插件」页签 →「脚本插件（script.host）」子组勾选启用；配置项在「常规」页签
```

脚本根解析顺序：环境变量 `PLUGFOUNDRY_SCRIPTS_DIR`（非空即用）→ `<exe 目录>/scripts`。

验证（真实宿主 + 隔离数据目录，同 `docs/SCRIPTING.md` §12.3）：

```bat
:: A) 加载/配置自检：五个脚本应全部 enabled，result=pass / exit 0
set PLUGFOUNDRY_SCRIPTS_DIR=<SDK 根>\scripts
PlugFoundry.exe --test-plugin <宿主目录>\plugins\script_host.dll ^
                --json-out report.json --keep-data

:: B) 真实截图：日志里出现 "timestamp_watermark: process #1 ..." 即脚本被执行
set PLUGFOUNDRY_DATA_DIR=<隔离数据目录>
PlugFoundry.exe --publish capture.request --expect capture.done --fail capture.failed --timeout-ms 60000

:: C) 动作脚本：直接触发它贡献的事件主题（等价于托盘点击/热键按下）
PlugFoundry.exe --publish example.tray_capture_action.capture --expect capture.done --timeout-ms 60000
PlugFoundry.exe --publish example.event_logger.ping --expect example.event_logger.pong --timeout-ms 15000
```

每个脚本示例 README 里都有可配置项表、日志锚点与更细的验证命令；完整脚本 API、线程
模型与限制以 `docs/SCRIPTING.md` 为准。

---

## 5. 拿到示例之后

1. **读 README**：一句话需求、类型、依赖、配置项、构建/自检命令、可改点、限制；
2. **Lua 脚本示例**（`scripts/<name>/`，`index.json` 里 `type` 是 `script_processor` /
   `script_action`）：**跳过编译**。把整个目录拷进宿主 `<exe 目录>/scripts/`（或
   `PLUGFOUNDRY_SCRIPTS_DIR` 指向的脚本根），重启宿主或 `--publish script_host.reload`；
   验证命令见 §4.4。改逻辑直接改 `main.lua`、改配置/文案改 `metadata.json`，不用重新构建。
3. **C++ 示例**（`examples/<name>/`）**编译 + 自检**（示例是 Release 就配 Release 宿主自检）：
   ```bat
   cmake -S <name> -B <name>\build -G Ninja -DCMAKE_BUILD_TYPE=Release -DSHOT_SDK_ROOT=<SDK>
   cmake --build <name>\build
   ```
   产物：`<name>\build\bin\plugins\<name>.dll`，然后：
   ```bat
   PlugFoundry.exe --test-plugin <name>\build\bin\plugins\<name>.dll --json-out report.json
   ```
   `结果: PASS（exit 0）` 且 `summary.fail == 0`；
4. **改成自己的**：按 README 的「可改点」改 `metadata.json` 的 id、语言表、配置项与业务
   逻辑；C++ 需要新 id 时用 `new_plugin.cmake -DTEMPLATE=<模板>` 重新生成更省事（Lua
   脚本直接改 `metadata.id` + 目录名，两者保持一致）。

---

## 6. 示例的目录约定（写新示例时照此）

```text
examples/<name>/
├── CMakeLists.txt     # 独立工程：定位 SHOT_SDK_ROOT + shot_add_plugin()
├── metadata.json      # id/name/version/interfaces/requires（与代码一致）
├── README.md          # 一句话需求/类型/依赖/构建/自检/可改点/限制
├── include/           # 可选：一个类一个头文件
└── src/
    ├── plugin_entry.cpp   # 唯一导出 shot_module_entry 的 TU
    └── <业务>.cpp          # 一个关注点一个文件
```

硬要求：

- **不依赖宿主源码**：只 include SDK 的 `plugin_api.h` / `shot_plugin_helpers.h` / 标准库 /
  SDK 内置第三方头（nlohmann、stb）；不 `find_package`、不 vcpkg。
- **能 `--test-plugin` PASS**；Windows-only 示例在非 Windows 上由 CMake 打印提示并跳过
  （`if(NOT WIN32)` + `return()`，与 `plugins/screen_capture` 的 macOS 分支同模式）。
- 加/删示例时同步 `examples/index.json` 与本文 §1、§2，并重跑
  `bash tools/verify/build.sh --target package_sdk`（打包门禁要求 `index.json` + ≥6 个
  非空示例目录）。

Lua 脚本示例（`scripts/<name>/`，零编译）的目录约定：

```text
scripts/<name>/
├── metadata.json      # schema/id/name/version/provides/scope/order/config/i18n
├── main.lua           # Lua 实现：process(img) / on_load / on_unload / host.on(...)
└── README.md          # 一句话需求/类型/metadata 字段/配置表/安装验证/限制/何时改用原生
```

- **目录名 = 脚本 id**（建议 `example.` 前缀避免与用户脚本冲突；只允许字母/数字/`_`/`.`/`-`）；
- `metadata.json` 合法 JSON，`config.default` 一律字符串，`provides` 只有
  `shot.image_processor` 真正生效（动作脚本留空）；
- **必须真机验证**：`PLUGFOUNDRY_SCRIPTS_DIR=<scripts 根>` +
  `--test-plugin <宿主>/plugins/script_host.dll` PASS，且真实 `/capture` 或 `--publish`
  能证明脚本执行（日志锚点写进 README）；
- README 写清平台/前置与限制（`host.http.request` 仅 Windows；无文件监听，改脚本要
  `script_host.reload`；单线程 Lua 锁，事件回调不要做重活）；
- 加/删脚本示例时同步 `examples/index.json`（`type` 用 `script_processor` /
  `script_action`、`path`/`doc` 指 `scripts/<name>`）、本文 §1 与 §2.1，并重跑
  `bash tools/verify/build.sh --target export_sdk` / `--target package_sdk`
  （scripts 门禁要求 ≥4 个脚本目录且每个都有 `metadata.json` + `main.lua`）。

---

## 7. 刻意不做的事

| 不做 | 原因 |
| --- | --- |
| 示例里 `find_package` / 装 vcpkg | 离线 SDK 的承诺就是"只要 CMake + Ninja + MSVC"；依赖已随 SDK 分发 |
| 示例实现 UI 窗口 | 需要平台窗口生命周期/热卸载规则，属于 `shot.ui_provider` 重活，不能"一句话"抄 |
| 示例覆盖全部能力组合 | 示例按"类型"各给一个最小完整样板；组合能力请看两类示例的并集与 `docs/AUTHORING.md` |
| 把示例做成模板（带占位符） | 模板负责"从零生成"，示例负责"能跑 + 按类型参考"；两者互补 |
| 用 Lua 脚本实现采集/保存/UI/流水线 | 脚本 v1 只提供 `shot.image_processor` 与"动作"能力；这些需求写原生 DLL（见 §1） |
| 脚本示例里做全图逐像素/大文件/同步网络重活 | 单线程 Lua 锁 + 解释执行会拖慢整条截图链路；性能敏感写原生插件 |

---

## 8. 检查清单（改示例/索引后）

- [ ] 每个示例 `metadata.json` 的 `id/interfaces/requires` 与代码、`kEntries[]` 一致
- [ ] 示例能在**解压出的 SDK zip** 上独立 configure + build（不能只在仓库 `sdk/` 上过）
- [ ] `PlugFoundry.exe --test-plugin <dll>` 与宿主**同配置**（Release 对 Release）且 PASS
- [ ] `examples/index.json` 是合法 JSON、字段齐全、`path/doc` 实际存在
- [ ] Lua 脚本示例：`scripts/<name>/` 有 `metadata.json` + `main.lua` + `README.md`，
      目录名 = 脚本 id；用 `PLUGFOUNDRY_SCRIPTS_DIR=<scripts 根>` + 真实宿主
      `--test-plugin`（全部 enabled）与一次真实 `--publish`/截图验证过（README 写日志锚点）
- [ ] 脚本示例在解压 SDK 的 `<SDK>/scripts/` 里存在，`index.json` 的
      `script_processor` / `script_action` 条目齐全，`fetch.ps1|fetch.sh -Name` 能取到
- [ ] 本文 §1/§2（含 §2.1 脚本清单）与索引同步
- [ ] SDK `README.md`、`docs/PLUGIN_TYPES.md` 与 `skill/plugfoundry-dev/` 的示例清单同步
- [ ] `bash tools/verify/build.sh --target export_sdk` 与 `--target package_sdk` exit 0
