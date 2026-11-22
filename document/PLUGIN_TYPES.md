# 插件类型、示例库与自取指南

**目的**：写插件时先按需求确定**类型**，再拿对应的**完整示例**当起点。本文同时给
DSH（AI 助手）一份**可执行的示例获取流程**：优先用本地 SDK，其次用 `examples/fetch`
脚本，最后才用 raw/codeload 命令手工取。

**事实源**：示例清单以 `<SDK>/examples/index.json` 为准；类型与能力语义以
`docs/AUTHORING.md`、`docs/CAPTURE.md`、`docs/PIPELINE.md` 为准；SDK 版本/ABI 以
`manifest.json` 为准。本文里的 `<SDK>` 指解压后的 `plugin-shot-sdk-<ver>-win64` 根目录。

---

## 1. 需求 → 类型 → 示例（先看这张表）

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

判断顺序（与 `docs/AUTHORING.md` §2 一致）：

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

**另外**：若需求只是改像素效果 / 截图后做件事，还可以走**零编译脚本插件**（`scripts/` +
`script_host`，不需要 SDK、不需要编译；见 `document/SCRIPTING.md` §1/§13，SDK 内为
`docs/SCRIPTING.md`）——本表与示例库只覆盖需要编译的 DLL 插件。

---

## 2. 示例能力矩阵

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

| 字段 | 含义 |
| --- | --- |
| `name` | 示例名 = 目录名 = `new_plugin.cmake -DEXAMPLE=` 的取值 |
| `type` | `generic` / `image_processor` / `image_saver` / `screen_capture` / `pipeline_host` / `lib_provider` |
| `description` | 一句话用途（中文，便于按关键字挑） |
| `provides` | 示例**提供**的能力 id / 列表 id / 事件主题 |
| `requires` | 示例**依赖**的能力 id / 宿主服务 / 其它插件 / 事件主题 |
| `platform` | `all` 或 `windows`（`windows` 的示例在非 Windows 上构建会被 CMake 跳过） |
| `path` / `doc` | 相对 SDK 根的目录与 README |
| `test` | 自检命令模板；`<dll>` 换成实际产物路径 |

---

## 4. DSH 自取示例：三段式

### 4.1 第一段：先看本地 SDK（零网络）

DSH 在写插件前先按顺序找一个可用的 SDK：

```bash
# 1) 用户/环境变量显式指定
echo "$PLUGIN_SHOT_SDK"            # Windows: %PLUGIN_SHOT_SDK%
# 2) 本机缓存
#    Windows %USERPROFILE%\.plugin-shot-sdk\<ver>\examples
#    Linux/macOS ~/.plugin-shot-sdk/<ver>/examples
# 3) 从宿主源码仓库导出的 SDK（只有维护者/源码环境有）
<repo>/sdk/examples
```

判据：`<SDK>/manifest.json` 与 `<SDK>/cmake/ShotPlugin.cmake` 同时存在。
然后**不要整包复制**，用脚手架只拷需要的示例：

```bash
cmake -DEXAMPLE=action_archive -DDEST=<你的工程目录> -P <SDK>/tools/new_plugin.cmake
```

（`-DEXAMPLE` 与 `-DTEMPLATE` 二选一；示例是成品工程，没有占位符，原样拷贝。）
也可以直接 `cmake -S <SDK>/examples/<name> -B build -DSHOT_SDK_ROOT=<SDK>` 先编一遍看效果。

### 4.2 第二段：没有本地示例就运行 fetch

两个脚本在 `<SDK>/examples/`（仓库里是 `tools/plugin_sdk/examples/`），参数一致：

```powershell
# Windows（PowerShell 5.1+；脚本是 UTF-8+BOM）
powershell -NoProfile -ExecutionPolicy Bypass -File <SDK>\examples\fetch.ps1 `
    -Name action_archive -Dest D:\work\action_archive
```

```bash
# Linux / macOS / Git Bash
bash <SDK>/examples/fetch.sh -Name action_archive -Dest ./action_archive
```

| 参数 | 说明 |
| --- | --- |
| `-Name` | 示例名，或 `all` 取全部；可写多个：`-Name action_archive,processor_mosaic` |
| `-Dest` | 目标目录；每个示例复制到 `<Dest>/<name>` |
| `-Version` | SDK 版本；缺省从 SDK `manifest.json` / 仓库 `CMakeLists.txt` 推断 |
| `-Source` | `release`（默认，从 GitHub Release 的 SDK zip 里取）或 `repo`（从 codeload 的 main tar.gz 只抽 `tools/plugin_sdk/examples/<name>/`） |
| `-Force` | 目标已存在且非空时覆盖 |
| `-Repo` / `-Ref` | 默认 `explorer-exe-bilibili/Plugin-shot` / `main` |
| 环境变量 | `PLUGIN_SHOT_FETCH_RELEASE_BASE` / `PLUGIN_SHOT_FETCH_CODELOAD_BASE` 可指向镜像（默认官方 GitHub） |

脚本行为：下载 → 校验 `sha256`（release 源）→ 只抽出目标示例 → 打印最终路径。
**离线时**会明确报错并提示"直接复制本机 SDK 的 `examples/<name>`"；不会静默失败。
如果 `release` 资产里的 SDK 还没有 `examples/`（老版本 SDK），脚本会提示改用 `-Source repo`。

### 4.3 第三段：fetch 也不可用时用 raw / codeload

仓库是公开的，所以任何一段都能手工执行（把 `<name>` 换成示例名）：

```powershell
# PowerShell：下载 main 分支 zip，取出一个示例
$zip = Join-Path $env:TEMP "plugin-shot-main.zip"
Invoke-WebRequest "https://codeload.github.com/explorer-exe-bilibili/Plugin-shot/zip/refs/heads/main" -OutFile $zip
Expand-Archive $zip (Join-Path $env:TEMP "plugin-shot-main") -Force
Copy-Item (Join-Path $env:TEMP "plugin-shot-main\Plugin-shot-main\tools\plugin_sdk\examples\<name>") `
          -Destination "D:\work\<name>" -Recurse
```

```bat
:: cmd + 系统自带 tar.exe：只抽一个示例目录
curl -L "https://codeload.github.com/explorer-exe-bilibili/Plugin-shot/tar.gz/refs/heads/main" -o %TEMP%\ps-main.tgz
tar -xzf %TEMP%\ps-main.tgz -C %TEMP% "*/tools/plugin_sdk/examples/<name>/*"
```

```bash
# 单文件 raw（例如只想要索引或某个 README）
curl -fsSL "https://raw.githubusercontent.com/explorer-exe-bilibili/Plugin-shot/main/tools/plugin_sdk/examples/index.json"
curl -fsSL "https://raw.githubusercontent.com/explorer-exe-bilibili/Plugin-shot/main/tools/plugin_sdk/examples/<name>/README.md"
```

> `tools/plugin_sdk/examples/` 是**仓库内路径**；SDK 解压后同一份内容在 `<SDK>/examples/`。
> raw/codeload 取到的是仓库 main 分支，可能比手里的 SDK 新（契约只有在 `abi.major`
> 变化时才不兼容；`metadata.abi.major` 写 SDK 的 major 即可）。

---

## 5. 拿到示例之后

1. **读 README**：一句话需求、类型、依赖、配置项、构建/自检命令、可改点、限制；
2. **编译**（示例是 Release 就配 Release 宿主自检）：
   ```bat
   cmake -S <name> -B <name>\build -G Ninja -DCMAKE_BUILD_TYPE=Release -DSHOT_SDK_ROOT=<SDK>
   cmake --build <name>\build
   ```
   产物：`<name>\build\bin\plugins\<name>.dll`；
3. **自检**：
   ```bat
   Plugin-shot.exe --test-plugin <name>\build\bin\plugins\<name>.dll --json-out report.json
   ```
   `结果: PASS（exit 0）` 且 `summary.fail == 0`；
4. **改成自己的**：按 README 的「可改点」改 `metadata.json` 的 id、语言表、配置项与业务
   逻辑；需要新 id 时用 `new_plugin.cmake -DTEMPLATE=<模板>` 重新生成更省事。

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

---

## 7. 刻意不做的事

| 不做 | 原因 |
| --- | --- |
| 示例里 `find_package` / 装 vcpkg | 离线 SDK 的承诺就是"只要 CMake + Ninja + MSVC"；依赖已随 SDK 分发 |
| 示例实现 UI 窗口 | 需要平台窗口生命周期/热卸载规则，属于 `shot.ui_provider` 重活，不能"一句话"抄 |
| 示例覆盖全部能力组合 | 示例按"类型"各给一个最小完整样板；组合能力请看两类示例的并集与 `docs/AUTHORING.md` |
| 把示例做成模板（带占位符） | 模板负责"从零生成"，示例负责"能跑 + 按类型参考"；两者互补 |

---

## 8. 检查清单（改示例/索引后）

- [ ] 每个示例 `metadata.json` 的 `id/interfaces/requires` 与代码、`kEntries[]` 一致
- [ ] 示例能在**解压出的 SDK zip** 上独立 configure + build（不能只在仓库 `sdk/` 上过）
- [ ] `Plugin-shot.exe --test-plugin <dll>` 与宿主**同配置**（Release 对 Release）且 PASS
- [ ] `examples/index.json` 是合法 JSON、字段齐全、`path/doc` 实际存在
- [ ] 本文 §1/§2 与索引同步
- [ ] SDK `README.md`、`docs/PLUGIN_TYPES.md` 与 `skill/plugin-shot-dev/` 的示例清单同步
- [ ] `bash tools/verify/build.sh --target export_sdk` 与 `--target package_sdk` exit 0
