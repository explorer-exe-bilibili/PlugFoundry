# PlugFoundry 插件开发 SDK

离线插件 SDK：**不装 vcpkg、不装 OpenCV、没有宿主源码**也能编译 PlugFoundry 插件。
当前只覆盖 **Windows / x64**（MSVC + Ninja；宿主本身支持 Linux，但 SDK 导出目前只有 Windows）。

> **改名提示（0.3.0）**：本 SDK 属于 **PlugFoundry**（旧名 **Plugin-shot**，中文「插件工坊」）。
> 包名、宿主 exe、配置目录都换新名；契约头、CMake 变量（`SHOT_SDK_ROOT` 等）与 `shot.*`
> interface id 仍是 **legacy 前缀**，插件作者照常使用即可。

> 这份文档是 SDK 说明的**唯一源文件**（仓库内 `document/README_SDK.md`）。`export_sdk`
> 导出时把它复制为 `<SDK>/README.md`，同时在 `<SDK>/docs/README_SDK.md` 留一份。
> 文中所有 `docs/xxx.md`、`cmake/xxx.cmake`、`templates/xxx` 路径都相对 SDK 根目录。

---

## 0. 30 秒上手

```bat
:: 1) 解压核心包（例：C:\sdk\plugfoundry-sdk-0.3.0-win64\）
:: 2) 需要 OpenCV 的插件才叠加：把 opencv 包里的 opencv\ 整个放进核心 SDK 根
::    写"流水线插件"再叠加 Pipeline SDK：把 pipeline 包里的 pipeline\ 放进核心 SDK 根
:: 3) 从模板生成一个插件工程
cmake -DTEMPLATE=generic ^
    -DDEST=%USERPROFILE%\src\acme_foo ^
    -DPLUGIN_ID=acme.foo -DPLUGIN_NAME="ACME Foo" ^
    -P C:\sdk\plugfoundry-sdk-0.3.0-win64\tools\new_plugin.cmake

:: 4) 构建（Release；Debug 换 -DCMAKE_BUILD_TYPE=Debug）
cmake -S %USERPROFILE%\src\acme_foo -B %USERPROFILE%\src\acme_foo\build ^
    -G Ninja -DCMAKE_BUILD_TYPE=Release -DSHOT_SDK_ROOT=C:\sdk\plugfoundry-sdk-0.3.0-win64
cmake --build %USERPROFILE%\src\acme_foo\build

:: 5) 产物：acme_foo\build\bin\plugins\acme_foo.dll
```

:: 或者直接拷一个能跑的示例工程（不需要宿主源码，见 §6.4.1）
cmake -DEXAMPLE=action_archive ^
    -DDEST=%USERPROFILE%\\src\\acme_archive ^
    -P C:\\sdk\\plugfoundry-sdk-0.3.0-win64\\tools\\new_plugin.cmake

不需要 vcpkg、不需要网络、不需要 Python / PowerShell 脚本——只有 CMake + Ninja + MSVC。

> **简单需求先写 Lua（零编译）**：只改像素（水印 / 马赛克 / 边框 / 文字）或截图后做件事
> （归档 / 日志 / 托盘 / 热键 / 发事件）优先用**脚本插件**——SDK 的 `<SDK>/scripts/` 自带
> 5 个现成示例，整个目录拷进宿主 `<exe>/scripts/` 即生效，**不需要 CMake、编译器或 SDK
> 工具链**。需要换采集/保存、做 UI、写流水线、用第三方库或性能敏感时再走本文的 C++ 路线；
> 判断表见 `docs/PLUGIN_TYPES.md` §1、脚本 API 见 `docs/SCRIPTING.md`。本节以下讲 C++ 插件。

---

## 1. 三个发布包：核心包 + 可选 OpenCV / Pipeline 叠加包

SDK 拆成三个可独立下载的 zip（同一版本、同一次发布）：

| 包 | 文件 | 内容 | 什么时候需要 |
| --- | --- | --- | --- |
| **核心包** | `plugfoundry-sdk-<版本>-<平台>.zip`（约 1.2 MB，含示例库） | 契约头、插件侧工具头、第三方头（nlohmann-json / stb）、CMake 构建模块、文档、模板、**示例库（`examples/` + Lua 脚本示例 `scripts/`）**、脚手架、许可证 | **所有插件**（Generic / 配置 / 订阅者 / 图像处理/保存不含 OpenCV 时） |
| **OpenCV 叠加包** | `plugfoundry-sdk-<版本>-<平台>-opencv.zip`（约 13 MB） | `opencv/` 目录：OpenCV 4.12 头 + 白名单导入库（Release/Debug）+ 运行时 DLL（Release/Debug） | 插件源码里 `#include <opencv2/...>` 或链接 `opencv_*` 时 |
| **Pipeline SDK 叠加包** | `plugfoundry-pipeline-sdk-<版本>-<平台>.zip`（约 30 KB） | `pipeline/` 目录：pipeline_host 模板 + 流水线 SDK 说明 | 要写**流水线插件**（`role: "pipeline_host"`，通过 broker 编排其它插件）时 |

拆包的原因：大多数插件根本不需要 OpenCV，也不写流水线，不应该被迫下载全部 56 MB 的
OpenCV 头/库/DLL、或带着自己用不到的模板。核心包只保证"契约 + 构建 + 模板"可用；
OpenCV 与 Pipeline SDK 都是**可选叠加**，不叠加时 `ShotPlugin.cmake` 连 `opencv/`、
`pipeline/` 都不会看。

本 SDK 版本：**sdk_version = 0.3.0**（SDK 包版本未变），契约 **ABI 2.2**
（`major=2` / `minor=2`）：ABI 2.1 追加了宿主能力代理 `shot.host.capabilities`（历史事实，
仍是流水线借能力的入口），ABI 2.2 追加了插件提供的具名能力 `shot.image_pipeline`
（`ShotImagePipelineV1`，由 `capture.pipeline` 提供，供长截图等已合成整图同步提交公共末端；
`finalize` 的 `options_json` 默认运行全部处理器，仅按次 `{"skip_processors":true}` 跳过处理器，
仍照常保存并只发一条事件、`processors=0`）。
宿主最低版本字段仍为 **0.2.0**。这些值以 `<SDK>/manifest.json` 为准（字段说明见 §10）。

> **文档与源码同步说明**：本文按仓库当前源码契约（ABI 2.2）同步；SDK 版本号仍为 0.3.0，
> 已生成/已发布的 SDK zip 不会随文档改动自动更新，发布前维护者需重跑 `package_sdk`
> 重新导出（`manifest.json` 的 `abi` 以下次导出时的契约头为准）。在重新打包之前，旧 zip
> 里的契约头/文档仍是旧内容，不要当作 ABI 2.2 包。

---

## 2. 下载与校验

发布资产共 6 个文件（每个 zip 配一个 `.zip.sha256`）：

```text
plugfoundry-sdk-0.3.0-win64.zip
plugfoundry-sdk-0.3.0-win64.zip.sha256
plugfoundry-sdk-0.3.0-win64-opencv.zip
plugfoundry-sdk-0.3.0-win64-opencv.zip.sha256
plugfoundry-pipeline-sdk-0.3.0-win64.zip
plugfoundry-pipeline-sdk-0.3.0-win64.zip.sha256
```

`.zip.sha256` 是标准 `sha256sum` 格式（`<64 位 hex><两个空格><文件名>`），任选一种校验：

```bat
:: Windows PowerShell
Get-FileHash .\plugfoundry-sdk-0.3.0-win64.zip -Algorithm SHA256

:: Windows cmd（老机器 / 无 PowerShell 7）
certutil -hashfile plugfoundry-sdk-0.3.0-win64.zip SHA256

:: Git Bash / Linux / macOS
sha256sum -c plugfoundry-sdk-0.3.0-win64.zip.sha256
```

拿输出和 `.zip.sha256` 里的第一列比较，一致才解压。

> **注意**：zip 本身**不可复现**（同一棵树两次打包，zip 的 sha256 不同，因为归档里带时间戳）。
> 所以发布以"实际上传的 zip"的 sha256 为准；SDK **内容**的完整性另由 `manifest.json`
> 的 `files[]`（每个文件的 sha256）保证，不依赖 zip 哈希。

---

## 3. 解压与可选叠加

三个包都是**单根目录** zip（解压不会把文件撒到当前目录）：

```text
plugfoundry-sdk-0.3.0-win64\              ← 核心包解压后 = SDK 根目录
plugfoundry-sdk-0.3.0-win64-opencv\       ← OpenCV 叠加包解压后
    opencv\                               ← 只有这一个目录，把它整个移进 SDK 根
    README-OPENCV.txt
plugfoundry-pipeline-sdk-0.3.0-win64\     ← Pipeline SDK 叠加包解压后
    pipeline\                             ← 只有这一个目录，把它整个移进 SDK 根
    README-PIPELINE.txt
```

叠加完成后的结构（与核心包自己的目录同级）：

```text
plugfoundry-sdk-0.3.0-win64\
├── manifest.json                         # "opencv_overlay" / "pipeline_sdk" 标记
├── ...
├── pipeline\                             ← 叠加 Pipeline SDK 后才有（写流水线插件用）
│   ├── README.md
│   └── templates\pipeline_host\
└── opencv\                               ← 叠加 OpenCV 后才有
    ├── manifest.json
    ├── include\opencv4\...
    ├── lib\*.lib          lib\debug\*.lib
    └── bin\*.dll          bin\debug\*.dll
```

两个叠加包互不依赖、可同时叠加。`ShotPlugin.cmake` 的 SDK 模式按
**`<SDK>/opencv/manifest.json` 是否存在**判断要不要补 OpenCV 头/库路径：没叠加的 SDK
构建 OpenCV 插件会直接报 `C1083: opencv2/core.hpp`——那说明你确实需要叠加包，不是
SDK 坏了（见 §15 故障排查）。`pipeline/` 不参与编译路径，只有脚手架/文档会用到它。

---

## 4. SDK 目录树（核心包）

```text
plugfoundry-sdk-0.3.0-win64/
├── manifest.json                 # 机器可读清单：版本 / ABI / 契约哈希 / 文件哈希（§10）
├── README.md                     # 本文档
├── LICENSE                       # 宿主许可证（Apache License 2.0 全文）
├── NOTICE                        # 第三方组件清单
├── THIRD_PARTY_LICENSES/         # 15 份第三方许可证全文（与 NOTICE 的组件清单对应；见 §14）
├── include/                      # ★ 契约头 + 插件侧工具头（导出即契约，勿手改；不含宿主内部头）
│   ├── plugin_api.h              #   契约汇总头（只 include，插件只包含它）
│   ├── plugin_api/               #   契约正文，按主题一个子头（14 个；含 image_pipeline.h）
│   ├── plugin_api_export.h       #   跨边界导出宏 SCREENSHOT_API
│   ├── shot_plugin_helpers.h     #   插件侧工具汇总头
│   └── shot_plugin_helpers/      #   Logger / Config / EventBus / PluginLists / I18n …（7 个）
├── third_party/include/          # ★ SDK 内置的 header-only 依赖（§8）
│   ├── nlohmann/                 #   nlohmann-json 3.12.0 完整多文件树
│   └── stb_*.h                   #   stb（扁平文件名，源码写 "stb_image_write.h"）
├── cmake/                        # ★ 插件构建模块（宿主仓库同一份，SDK 模式内置）
│   ├── ShotPlugin.cmake          #   shot_add_plugin()：/MD、隐藏符号、贴元数据、剪枝
│   ├── AppendPluginMeta.cmake
│   ├── ValidatePluginMeta.cmake
│   ├── ReadContractHeader.cmake
│   └── prune_output_dir.cmake
├── docs/                         # 插件作者文档（§9）
│   ├── README_SDK.md             #   本文档副本
│   ├── AUTHORING.md              #   SDK 专用入门手册（建议先读）
│   ├── SCRIPTING.md              #   脚本插件（Lua，零编译）指南
│   ├── METADATA.md  LISTS.md  EVENT_BUS.md  CAPTURE.md  PIPELINE.md
│   ├── ABI_POLICY.md  I18N.md  SETTINGS.md  PLATFORMS.md  PLUGIN_TYPES.md  PLUGIN_TEST.md
├── templates/                    # 可直接编译的工程模板（§6.4）
│   ├── generic/  image_processor/  image_saver/  lib_provider/
├── examples/                     # 按类型索引的完整示例库（§6.4.1）
│   ├── index.json                #   机器可读索引：类型/一句话/能力/平台/路径
│   ├── fetch.ps1  fetch.sh       #   按需只取一个示例（release / repo 两种源，含脚本示例）
│   └── action_archive/ action_tray_hotkey/ processor_mosaic/
│       saver_custom/ capture_gdi/ pipeline_lite/
├── scripts/                      # ★ Lua 脚本插件示例（零编译，不需要 CMake/编译器；§6.4.2）
│   ├── example.timestamp_watermark/   #   时间戳水印（processor）
│   ├── example.mosaic_sensitive/      #   敏感区域马赛克（processor）
│   ├── example.tray_capture_action/   #   托盘/热键触发截图（action）
│   ├── example.archive_by_date/       #   按日期归档截图（action）
│   └── example.event_logger/          #   事件日志助手（action，配置 + i18n）
├── demos/                        # 更早的两个"一句话 demo"（watermark / archive）
├── skill/plugfoundry-dev/        # DSH skill（让 AI 助手按 SDK 约定写插件）
└── tools/
    └── new_plugin.cmake          # 脚手架：模板 + 占位符替换（§6.1）

叠加 OpenCV 后另有一个目录：opencv/（include/lib/bin/manifest.json，见 §3）；
叠加 Pipeline SDK 后另有：pipeline/（流水线模板与说明，见 §6.5）。
```

---

## 5. 环境要求

| 项 | 要求 | 说明 |
| --- | --- | --- |
| 操作系统 | Windows 10/11 x64 | 当前 SDK 只导出 Windows（`win64` / `x64`） |
| 编译器 | MSVC v143 及以上（VS 2022/2026） | 宿主与插件都用 `/MD` 动态 CRT |
| CMake | **≥ 3.20**（建议 3.24+） | 构建模块与模板按 3.20 写；`cmake -E tar` 打 zip 也在 3.20+ |
| 生成器 | **Ninja**（推荐）或单配置 Makefiles | 多配置生成器（Visual Studio）请为 Debug/Release 各配一个构建目录 |
| Windows SDK | 随 VS 安装即可 | — |
| C++ 标准 | C++23 | 模板里已设 `CMAKE_CXX_STANDARD 23` |

**不需要**：vcpkg、OpenCV 安装、Python、PowerShell 执行策略、git、网络。
Debug 构建额外需要 OpenCV 叠加包里的 `opencv/lib/debug` 与 `opencv/bin/debug`。

---

## 6. 构建第一个插件（5 分钟）

### 6.1 用脚手架从模板生成

`tools/new_plugin.cmake` 是纯 CMake 脚本（不依赖 Python / PowerShell），用 `cmake -P` 运行：

```bat
cmake ^
    -DTEMPLATE=generic ^
    -DDEST=%USERPROFILE%\src\acme_foo ^
    -DPLUGIN_ID=acme.foo ^
    -DPLUGIN_NAME="ACME Foo" ^
    -DPLUGIN_DESCRIPTION="我的第一个 PlugFoundry 插件" ^
    -DVERSION=1.0.0 ^
    -DOWNER="ACME" ^
    -P <SDK 根>\tools\new_plugin.cmake
```

参数：

| 参数 | 必填 | 缺省 | 说明 |
| --- | --- | --- | --- |
| `TEMPLATE` | ✔ | — | 模板名（`templates/` 下的子目录，如 `generic`）或模板绝对路径 |
| `DEST` | ✔ | — | 生成目录；已存在且非空时报错（`-DFORCE=ON` 才覆盖） |
| `PLUGIN_ID` | ✔ | — | 插件 id（全局唯一，建议 `domain.name`；会写进 `metadata.json`） |
| `PLUGIN_NAME` | — | = `PLUGIN_ID` | 界面显示名 |
| `PLUGIN_DESCRIPTION` | — | 空 | 描述 |
| `VERSION` | — | `1.0.0` | 插件版本 |
| `OWNER` | — | 空 | 作者 / 组织 |
| `TEMPLATES_DIR` | — | 自动探测 | 模板根目录。核心模板不用传（`<SDK>/templates` 会被自动找到）；用 Pipeline 叠加包里的模板时传 `<SDK>/pipeline/templates`（§6.5） |
| `FORCE` | — | `OFF` | `ON` = 允许写入非空 `DEST` |

脚手架把模板里的占位符 `{{TARGET}}` `{{PLUGIN_ID}}` `{{PLUGIN_NAME}}`
`{{PLUGIN_DESCRIPTION}}` `{{VERSION}}` `{{OWNER}}` 替换成实际值（文件内容与文件名都会替换；
模板里多写的 `{{别的}}` 通配替换为空串，不会让生成失败）。

### 6.2 构建

```bat
:: Release
cmake -S %USERPROFILE%\src\acme_foo -B %USERPROFILE%\src\acme_foo\build ^
    -G Ninja -DCMAKE_BUILD_TYPE=Release -DSHOT_SDK_ROOT=C:\sdk\plugfoundry-sdk-0.3.0-win64
cmake --build %USERPROFILE%\src\acme_foo\build

:: Debug（换构建目录，别和 Release 混）
cmake -S %USERPROFILE%\src\acme_foo -B %USERPROFILE%\src\acme_foo\build-debug ^
    -G Ninja -DCMAKE_BUILD_TYPE=Debug -DSHOT_SDK_ROOT=C:\sdk\plugfoundry-sdk-0.3.0-win64
cmake --build %USERPROFILE%\src\acme_foo\build-debug
```

> 需要 MSVC 环境（`cl.exe` / `link.exe` 在 PATH 上）。从普通 cmd 里构建前先执行
> `"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"`
> （或从 "x64 Native Tools Command Prompt" 打开）。SDK 本身不捆绑编译器。
>
> `-DSHOT_SDK_ROOT` 也可以用环境变量 `SHOT_SDK_ROOT` 代替；工程模板会依次尝试
> `-D` 参数 → 环境变量 → （模板还留在 SDK 内时的）`../../manifest.json`。

### 6.3 产物与验证

- 插件 DLL：`<构建目录>/bin/plugins/<目标名>.dll`
- 插件导入库：`<构建目录>/lib/`；pdb 已被构建脚本剪枝（不随产物发布）
- 构建成功后 DLL 尾部会带 `metadata.json` 全文（`---PLUGIN_META_START---` /
  `---PLUGIN_META_END---` 标记），宿主扫描时**不加载 DLL** 就能读出插件清单。
- 构建期还会跑 `ValidatePluginMeta`：`abi.major` 必须与 SDK 契约头一致、`abi.minor`
  不得比 SDK 新、`interfaces` 里的能力 id 必须真实存在——写错了在链接后立刻失败。

### 6.4 模板清单

| 模板 | 用途 | 额外依赖 |
| --- | --- | --- |
| `generic` | 纯配置项 + 事件订阅 + 托盘命令（Generic 插件，无具名能力） | 无 |
| `image_processor` | `shot.image_processor`（逐像素滤镜 / 水印） | 无（纯 std 实现） |
| `image_saver` | `shot.image_saver`（PNG/JPEG 落盘） | 内置 stb |
| `lib_provider` | `shot.lib_provider`（把 OpenCV 之类运行库带进进程） | 可选 OpenCV 叠加包 |

每个模板目录里都有 `CMakeLists.txt` + `metadata.json` + `src/`（+ 可选 `include/`），
模板文件开头注释写明"哪些名字要改"。手工拷贝模板时，把 `{{TARGET}}` 等占位符改成实际值即可。

SDK 还附带两个**完整示例**（`demos/`，不是模板、没有占位符，可直接编译）：

| 示例 | 内容 |
| --- | --- |
| `demos/watermark` | 截图右下角加拍摄时间水印（`shot.image_processor` + 配置项，纯标准库、不用 OpenCV） |
| `demos/archive` | 按日期归档截图（Generic 插件 + 订阅 `capture.done`，含"防把自己归档走"） |

```bat
:: 直接编译示例（不用脚手架）
cmake -S <SDK 根>\demos\watermark -B %TEMP%\wm-build ^
    -G Ninja -DCMAKE_BUILD_TYPE=Release -DSHOT_SDK_ROOT=<SDK 根>
cmake --build %TEMP%\wm-build
```

### 6.4.1 完整示例库（`examples/`，按类型参考）

`examples/` 是"能直接编译、按类型参考"的成品工程：清单在 `examples/index.json`
（机器可读：类型/一句话/能力矩阵/平台/路径），需求→示例的对照表与 **DSH 自取示例的
三段式流程**见 `docs/PLUGIN_TYPES.md`。

| 示例 | 类型 | 一句话用途 | 平台 |
| --- | --- | --- | --- |
| `action_archive` | Generic | 订阅 `capture.done`，按日期目录移动/复制截图（含配置项与 worker 线程） | all |
| `action_tray_hotkey` | Generic（零能力） | 只贡献托盘命令 / 热键 / CLI 别名，事件回调只打日志 | all |
| `processor_mosaic` | `shot.image_processor` | 截图右下角打马赛克（纯像素处理，正负 stride 都处理） | all |
| `saver_custom` | `shot.image_saver` | 自定义目录 + 文件名模板，PNG（stb_image_write） | all |
| `capture_gdi` | `shot.screen_capture` | Windows GDI 虚拟桌面抓屏 + describe/capture | windows |
| `pipeline_lite` | `pipeline_host` | 订阅请求 → broker 借采集/保存能力 → 发布结果（能跑的小流水线） | all |

两种用法（都不需要宿主源码）：

```bat
:: A) 用脚手架只拷一个示例（示例没有占位符，原样复制）
cmake -DEXAMPLE=processor_mosaic ^
    -DDEST=%USERPROFILE%\\src\\acme_mosaic ^
    -P <SDK 根>\\tools\\new_plugin.cmake

:: B) 只取示例（release 缺 examples 时自动提示改用 repo 源）
powershell -NoProfile -ExecutionPolicy Bypass -File <SDK 根>\\examples\\fetch.ps1 ^
    -Name processor_mosaic -Dest %USERPROFILE%\\src\\acme_mosaic
:: Linux/macOS/Git Bash：bash <SDK 根>/examples/fetch.sh -Name processor_mosaic -Dest ./acme_mosaic
```

构建与普通插件相同（§6.2）；示例的 README 里写了自检命令、配置项与可改点。
非 Windows 平台构建 `capture_gdi` 时 CMake 会打印提示并跳过（不产生产物）。

### 6.4.2 Lua 脚本示例库（`scripts/`，零编译）

`examples/` 是需要编译的 C++ 示例；`scripts/` 是**不需要编译**的 Lua 脚本插件示例。
每个目录 = 一个脚本插件（`metadata.json` + `main.lua` + `README.md`），由宿主的原生
插件 `script_host`（`script.host`）加载：把整个目录拷进宿主 `<exe 目录>/scripts/`
（或 `PLUGFOUNDRY_SCRIPTS_DIR` 指向的目录），重启宿主或发一次
`--publish script_host.reload` 即生效——**不需要 CMake、MSVC 或本 SDK**。

| 示例 | 类型（`index.json`） | 一句话用途 | 用到的脚本 API |
| --- | --- | --- | --- |
| `example.timestamp_watermark` | `script_processor` | 截图角落半透明背景条 + 当前时间，位置/字号/时间格式/不透明度可配置 | `host.time.*`、`img.drawRect/drawText` |
| `example.mosaic_sensitive` | `script_processor` | 右下角 / 底部整条 / 自定义矩形打马赛克，块大小可配置 | `img.mosaic` |
| `example.tray_capture_action` | `script_action` | 贡献托盘命令 + 全局热键，触发后发 `capture.request` 截图 | `host.lists.add`、`host.emit` |
| `example.archive_by_date` | `script_action` | 截图后按日期目录复制/移动图片（fs 无 copy：`read`+`write` 复制、`move` 移动） | `host.fs.*`、`host.time.format`、`host.on` |
| `example.event_logger` | `script_action` | 订阅 `capture.done/failed/lists.changed` 写日志 + 托盘命令自测 | `host.on`、`host.settings`、`host.i18n` |

两种取法（与 C++ 示例共用 `fetch` 脚本，`-Name` 直接写脚本目录名）：

```bat
:: A) 本地 SDK 直接拷（最省事）
xcopy <SDK 根>\scripts\example.timestamp_watermark <宿主目录>\scripts\example.timestamp_watermark /E /I

:: B) fetch（-Source release 缺 scripts/ 时会提示改用 repo 源）
powershell -NoProfile -ExecutionPolicy Bypass -File <SDK 根>\examples\fetch.ps1 ^
    -Name example.timestamp_watermark -Dest %USERPROFILE%\src\scripts
:: Linux/macOS/Git Bash：bash <SDK 根>/examples/fetch.sh -Name example.timestamp_watermark -Dest ./scripts
```

验证（不需要编译，命令与 `docs/SCRIPTING.md` §12.3 一致）：

```bat
:: 加载/配置自检：真实宿主 + 隔离数据目录；PLUGFOUNDRY_SCRIPTS_DIR 指向脚本根
set PLUGFOUNDRY_SCRIPTS_DIR=<脚本根目录，其下有 <name> 子目录>
PlugFoundry.exe --test-plugin <宿主目录>\plugins\script_host.dll --json-out report.json --keep-data

:: 真实截图：日志里应出现 "timestamp_watermark: process #1 <宽>x<高> ..."
PlugFoundry.exe --publish capture.request --expect capture.done --fail capture.failed --timeout-ms 60000
```

脚本包格式 / `host.*` 与 `img` API / 状态机 / 权限边界见 `docs/SCRIPTING.md`；
每个脚本示例的 README 有配置项表、安装/验证命令和"什么时候改用原生插件"。

### 6.5 Pipeline SDK 叠加包（写流水线插件）

宿主 0.2.0 起把截图流水线从宿主搬成了插件：宿主只保留**通用能力代理（broker，
`shot.host.capabilities`）**，"订阅事件 → 抓屏 → 处理 → 保存 → 发结果事件"这套编排
是插件自己的实现。要新增一条流水线（录屏 / 连拍 / OCR / 上传），**不需要改宿主**，
只需要一个 `role: "pipeline_host"` 的插件 + 它消费的子插件。Pipeline SDK 叠加包就是
写这类插件的起点：

> **ABI 2.2 起还多了"能力入口"这种多入口形态**：流水线除了订阅事件，也可以在自己的
> `ShotModule` 能力目录里回答具名能力，让外部插件把已就绪数据同步交进来。第一方
> `capture.pipeline` 的 `shot.image_pipeline`（`ShotImagePipelineV1::finalize`）就是例子：
> 它把已拼好的 BGRA8 整图同步交给截图流水线自己的 worker，与 `capture.request` 共用公共
> 末端（默认全部处理器 → 首个 `image_saver` → 发布一条 `capture.done`/`capture.failed`，保存器
> 配置决定格式/目录/文件名）。`finalize(self, image, options_json, path, path_size, processors)`
> 的 `options_json`（JSON 选项 v1）默认传 `NULL`/`nullptr` 运行全部处理器；仅按次传
> `{"skip_processors":true}` 时跳过全部处理器（不枚举、不调用，`processors=0`），但仍取首个
> `image_saver`、同 worker 串行并只发一条事件。这是插件提供的能力、不是宿主服务，也不需要改
> 宿主；不用于每帧采集或录屏，且是否多入口/共用 worker 由各流水线自行决定（详见 `docs/PIPELINE.md`
> §5.3 与 `docs/CAPTURE.md` §1.2/§1.3）。

```text
plugfoundry-pipeline-sdk-0.3.0-win64\     ← 解压（单根目录）
    pipeline\                             ← 整个放进核心 SDK 根
    README-PIPELINE.txt
```

叠加后 `<SDK>/pipeline/` 里是 `README.md` + `templates/pipeline_host/`（最小流水线插件
模板：事件订阅 / broker 取表 / worker 线程 + 有界队列 / 结果事件 / destroy 收尾）。
模板**不在**核心包的 `templates/` 里，所以脚手架要显式给 `-DTEMPLATES_DIR`：

```bat
:: 1) 从 Pipeline 模板生成工程（注意 TEMPLATES_DIR 指向叠加包）
cmake ^
    -DTEMPLATE=pipeline_host ^
    -DTEMPLATES_DIR=C:\sdk\plugfoundry-sdk-0.3.0-win64\pipeline\templates ^
    -DDEST=%USERPROFILE%\src\acme_pipeline ^
    -DPLUGIN_ID=acme.pipeline -DPLUGIN_NAME="ACME 流水线" ^
    -DPLUGIN_DESCRIPTION="演示一条事件驱动的流水线插件" ^
    -DVERSION=1.0.0 -DOWNER=ACME ^
    -P C:\sdk\plugfoundry-sdk-0.3.0-win64\tools\new_plugin.cmake

:: 2) 构建（与普通插件完全相同；不需要 OpenCV/vcpkg）
cmake -S %USERPROFILE%\src\acme_pipeline ^
    -B %USERPROFILE%\src\acme_pipeline\build ^
    -G Ninja -DCMAKE_BUILD_TYPE=Release ^
    -DSHOT_SDK_ROOT=C:\sdk\plugfoundry-sdk-0.3.0-win64
cmake --build %USERPROFILE%\src\acme_pipeline\build

:: 3) 装进宿主：build\bin\plugins\acme_pipeline.dll -> 宿主 plugins\ 目录

:: 4) 用宿主通用 CLI 触发（宿主 0.2.0+；主题见模板 README）
PlugFoundry.exe --publish acme.pipeline.pipeline.request ^
               --data "{\"request_id\":\"r1\",\"value\":3}" ^
               --expect acme.pipeline.pipeline.done --timeout-ms 10000
```

写一条新产品级流水线的步骤（模板 `templates/pipeline_host/README.md` §5 有逐项清单）：

1. **声明身份**：`metadata.json` 写 `role: "pipeline_host"`、`interfaces: []`、
   `consumes: [<你消费的接口 id>...]`、`requires: ["core>=0.2.0"]`；`abi.minor` 至少
   `1`（`shot.host.capabilities` 自 ABI 2.1 起；当前契约 ABI 2.2，写最低需要即可；只有
   提供 ABI 2.2 新增的 `shot.image_pipeline` 时才需写 `2`）。
2. **定事件契约**：请求/结果/失败三个主题用你自己的插件命名空间（如
   `acme.pipeline.request/.done/.failed`；`--publish`/`--expect` 直接可用）。
3. **定义子插件接口**（可选）：跨插件能力用非 `shot.*` 前缀的接口 id（如
   `acme.recorder.frame_source`），接口头由流水线插件与子插件**共享**；子插件在
   metadata `interfaces` 声明它，流水线插件在 `consumes` 声明同一个 id —— 宿主会
   保证子插件先加载，并在**禁用入口（本插件）**时先确认、一并禁用它的阶段子插件；
   反向禁用子插件不级联、不被拒绝（软依赖，流水线运行期自己报失败）。
4. **借能力**：运行期 `count` + `get` 枚举提供者，用 `ShotHostCapabilityV1` 里的
   `table` 转型成接口结构体、`self` 原样作为能力函数第一个参数；**不要缓存**表
   （子插件可能被热禁用/启用）。
5. **线程模型**：事件回调只做"拷贝 + 入队"，重活在自己的 worker 线程 + 有界队列；
   队列满就丢弃并 WARN，绝不阻塞宿主分发线程。
6. **收尾**：`destroy` 里先退订事件总线、再停线程并 join；顺序错了会踩悬空回调。

消费已合成图公共末端（如长截图最终保存）时，在 metadata `consumes` 声明
`shot.image_pipeline`，每次保存经 broker 取第一个可用提供者并同步调用
`finalize(self, image, options_json, path, path_size, processors)`。`options_json`（JSON 选项 v1，
`image` 之后、`path` 之前的第三个参数）：`NULL`、空串、纯 ASCII 空白、`{}` 或
`{"skip_processors":false}` = 默认运行全部处理器；仅 `{"skip_processors":true}` = 跳过全部
`shot.image_processor`（不枚举、不调用，`processors=0`），但仍由同一个 worker 串行交给首个
`shot.image_saver`（`directory`/`basename` 为 `NULL`，格式/目录/质量/文件名服从保存器配置）保存，
并照常只发一条 `capture.done` / `capture.failed {stage:"save"}`——跳过只省处理器阶段，不省 saver、
事件或串行语义。非 `NULL` 时必须是 NUL 结尾、≤ 4096 字节（不含 NUL）的 UTF-8 JSON **对象**，只接受
`skip_processors` 且值必须是 JSON boolean；未知 key、错类型、非对象、非法 JSON（含 UTF-8 BOM）、
尾随垃圾、超长一律严格拒绝并返回 `1`（不入队、不执行、不发事件），不静默忽略。
`options_json` 只在本次调用期间借用（调用线程入队前解析，只保留 bool），`finalize` 返回后调用方
无需再保留该字符串；选项只影响本次调用，由调用来源按次选择，默认传 `NULL`/`nullptr` 运行全部
处理器，不要默认跳过。返回码：`0` 成功（已发 `capture.done`，跳过时 `processors=0`）；`1` 参数/
`options_json` 非法（未入队、未执行、不发事件）；`2` 不可用/停止/取消（未执行、不发事件）；
`3` 保存失败（已发 `capture.failed {stage:"save"}`）。`image`/`data` 在返回前保持有效，不在流水线
回调中重入（完整细节见 `docs/CAPTURE.md` §1.2）。要自己提供能力入口时按 `docs/PIPELINE.md` §4/§5.3：
能力目录回答对应 id、metadata `interfaces` 声明它；契约已登记的 `shot.image_pipeline` 已包含在自检的
7 个已知能力中，自定义前缀接口的契约由提供方与消费方自行发布。

与其它两个包的关系：

| 问题 | 答案 |
| --- | --- |
| 不叠加 Pipeline SDK 能写普通插件吗？ | 能。核心包完整可用；`pipeline/` 只是流水线模板与文档，不参与编译路径 |
| 写流水线必须叠加 OpenCV 吗？ | 不必。抓屏/落盘都借子插件（`shot.screen_capture` / `shot.image_saver`）；流水线插件自身只用契约头 + 标准库 + 内置 nlohmann-json |
| 三个包版本必须一致吗？ | 必须。同一版本发布；`pipeline/` 依赖核心包提供的契约头与 `tools/new_plugin.cmake`（流水线模板最低要求 ABI 2.1，因为 broker 自 2.1 起；当前契约 ABI 2.2） |
| 老宿主（0.1.x / ABI 2.0）能用吗？ | 不能加载流水线插件（`requires: core>=0.2.0` 会在加载前被预筛），这是预期行为 |

更完整的 broker / `role` / `consumes` / 第三方接口命名空间说明见 `docs/PIPELINE.md`
与 `<SDK>/pipeline/README.md`。

---

## 7. `shot_add_plugin()` 与 SDK 模式

插件工程侧只需要两行接入（之后所有路径都由 SDK 自己算）：

```cmake
list(APPEND CMAKE_MODULE_PATH "${SHOT_SDK_ROOT}/cmake")
include(ShotPlugin)
shot_add_plugin(acme_foo
    METADATA     metadata.json
    SOURCES      src/plugin_entry.cpp src/foo.cpp
    INCLUDE_DIRS include                              # 可选
    LINK_LIBRARIES opencv_core4                       # 可选；Debug 见下
)
```

`ShotPlugin.cmake` 会统一处理：产物名 = 目标名、隐藏符号（只导出
`shot_module_entry`）、MSVC `/MD`、动态库落 `<build>/bin/plugins`、导入库落
`<build>/lib`、构建后校验 metadata 并贴到 DLL 尾部、剪枝 pdb/ilk/exp。

**SDK 模式**（判据：`<ShotPlugin.cmake 所在目录>/../manifest.json` 是否存在）在本 SDK
里自动补三件事：

1. `<SDK>/third_party/include` 进 include 路径 —— nlohmann-json / stb 开箱即用（§8）；
2. 若叠加了 OpenCV：`<SDK>/opencv/include/opencv4` 进 include 路径；
3. 若叠加了 OpenCV：按配置给**链接目录**（per-target，不用全局 `link_directories`）：
   `Debug → <SDK>/opencv/lib/debug`，其余 → `<SDK>/opencv/lib`。

所以工程里**不要**再写死 `<SDK>/lib` 或 `include/opencv4`，也不要 `find_package(OpenCV)`。
链接 OpenCV 库时**库名要按配置切换**（SDK 只给目录，库名是插件自己的选择）：

```cmake
shot_add_plugin(acme_cv
    METADATA metadata.json
    SOURCES  src/plugin_entry.cpp
    LINK_LIBRARIES
        "$<$<CONFIG:Debug>:opencv_core4d>"
        "$<$<NOT:$<CONFIG:Debug>>:opencv_core4>"
)
```

同一个 `ShotPlugin.cmake` 也服务宿主仓库内的构建：宿主仓库根没有 `manifest.json`，
SDK 模式判为关，宿主仓库自身的内置插件构建行为完全不变。

---

## 8. 第三方依赖：已内置，不要自己装

`shot_plugin_helpers.h` 的 `shot::I18n` 无条件包含 `<nlohmann/json.hpp>`；写 PNG/JPEG
的插件（`image_saver` 类）用 stb。这两个库**已经随核心包分发**，并且 SDK 模式自动加
include 路径，插件工程**不要**再 `find_package(nlohmann_json)` / `find_package(Stb)`：

| 库 | 版本 | 位置 | 源码里的写法 | 许可证 |
| --- | --- | --- | --- | --- |
| nlohmann-json | 3.12.0 | `third_party/include/nlohmann/`（完整多文件树） | `#include <nlohmann/json.hpp>` | MIT（`THIRD_PARTY_LICENSES/nlohmann-json.MIT.txt`） |
| stb | 2024-07-29 | `third_party/include/stb_*.h`（**扁平**文件名） | `#include "stb_image_write.h"` | MIT / public domain 双许可（`THIRD_PARTY_LICENSES/stb.LICENSE`） |

不要只拷 `json.hpp` 一个文件：vcpkg 的 `json.hpp` 是多文件入口，单独拷会报
`C1083: 无法打开 "nlohmann/adl_serializer.hpp"`。也不要给 stb 建 `stb/` 子目录：
stb 的头是按扁平文件名互相引用的。

插件要引入**别的** header-only 库时：自己放进插件工程（例如 `third_party/` 目录 +
`INCLUDE_DIRS`），不要往 SDK 的 `include/` 里塞——`include/` 是"导出即契约"，只放
宿主发布的契约头。

---

## 9. 文档索引（`docs/`）

SDK 自带插件作者需要的设计文档（完整列表见 §4 目录树）：

| 文档 | 什么时候读 |
| --- | --- |
| `docs/AUTHORING.md` | **先读这个**：SDK 专用入门手册，从模板到能力实现的全流程 |
| `docs/SCRIPTING.md` | **简单需求先写 Lua**：脚本插件包格式、`host.*`/`img` API、安装验证与限制（不需要编译） |
| `docs/PLUGIN_TYPES.md` | 需求→类型→示例索引（含 Lua 脚本示例）；示例能力矩阵；**DSH 自取示例的三段式流程** |
| `docs/PLUGIN_TEST.md` | 宿主 `--test-plugin` 自检手册：检查项、JSON、退出码、局限 |
| `docs/METADATA.md` | `metadata.json` 每个字段的语义与校验规则 |
| `docs/ABI_POLICY.md` | interface id / 配置 key 登记表；什么算破坏性变更 |
| `docs/LISTS.md` | 给宿主/设置页/托盘提供数据：list id + JSON schema + `lists.*` 事件（"数据形状不进 ABI"铁律） |
| `docs/EVENT_BUS.md` | 事件主题、线程模型（订阅回调只在宿主 main 线程执行） |
| `docs/CAPTURE.md` | 采集/处理/保存流水线与线程语义：两条入口（`capture.request` 事件入口、`shot.image_pipeline` 已合成图提交）、公共末端、同步队列/停止与返回码；相关能力插件必读 |
| `docs/PIPELINE.md` | 流水线插件化：`shot.host.capabilities` broker（ABI 2.1 追加）、`role`/`consumes`、第三方接口、多入口（事件 + `shot.image_pipeline`）、"零宿主改动加一条流水线" |
| `docs/I18N.md` | 多语言：语言表、`i18n_list`、`shot::I18n` |
| `docs/SETTINGS.md` | `shot.configurable` 在设置页的渲染与应用语义 |
| `docs/PLATFORMS.md` | 宿主支持矩阵（写平台守卫前先看） |

---

## 10. `manifest.json` 与版本 / ABI 兼容

`<SDK>/manifest.json` 是 SDK 的机器可读身份，主要字段：

| 字段 | 例 | 含义 |
| --- | --- | --- |
| `schema` | `1` | 清单格式版本 |
| `kind` | `"core"` | `core` = 核心包；`opencv` = OpenCV 叠加包自己的清单（Pipeline 叠加包不含自己的清单，由核心 manifest 的 `pipeline_sdk` 标记） |
| `sdk_version` | `"0.3.0"` | SDK 包版本（与宿主版本同步） |
| `host_min_version` | `"0.2.0"` | 首次携带该 ABI 的宿主版本，插件 README 可据此写要求 |
| `abi.major` / `abi.minor` | `2` / `2` | 契约头里的 `SHOT_ABI_MAJOR` / `SHOT_ABI_MINOR`（当前 ABI 2.2；2.1 追加 broker，2.2 追加 `shot.image_pipeline`） |
| `contract_sha256` | 64 位 hex | 契约头整份文本（汇总头 + 全部子头）的 SHA256 |
| `platform` / `arch` | `win64` / `x64` | 目标平台 |
| `opencv_overlay` | `true`/`false` | 导出时是否带了 OpenCV 叠加包 |
| `pipeline_sdk` | `true`/`false` | 导出时是否带了 Pipeline SDK 叠加包（对应第三个 zip） |
| `generated_at` | `2026-11-14T15:23:56Z` | 导出时间（UTC） |
| `files[]` | `[{path, sha256}, …]` | 关键文件（include / cmake / third_party / docs / templates / examples / tools …）的相对路径与哈希 |

`opencv/manifest.json` 额外有 `version`（OpenCV 版本，如 `4.12.0`）。

> SDK 版本（`sdk_version`，当前仍 `0.3.0`）与契约 ABI（当前 `2.2`）是两个版本轴：
> 本次契约头升到 2.2 不改变 SDK 包版本号；下次 `export_sdk`/`package_sdk` 时
> `manifest.abi` 会按当时契约头写入 2.2，`host_min_version` 仍为 0.2.0。

### ABI 兼容规则

1. **加载硬条件**：宿主要求插件的 `abi_major` 与自己的 `SHOT_ABI_MAJOR` **相等**，
   否则整包拒绝加载。**2.0 与 2.x 之间可以加载**（append-only 契约）。
2. **minor 只增不改**：契约只在结构体末尾追加字段；新 minor 的能力要先用
   `SHOT_HAS_FIELD` / `query_interface` 判空，不能假设老宿主有。
3. **metadata.abi 建议写"实际需要的最低版本"**：`abi.major` 必须 = SDK 头 major，
   `abi.minor` ≤ SDK 头 minor。盲目追新会让插件在老宿主上更脆弱。
4. **`contract_sha256` 是"新旧头混用"的报警器**：插件工程若引用了与 SDK 不一致的
   契约头（例如从别处拷了旧头），哈希对不上；排查 ABI 相关怪问题时先对一下它。
5. **升级 SDK = 整体替换 SDK 目录 + 重新编译插件**，不要新旧头混用。
   旧 SDK 编的插件在新宿主上仍能加载（major 相同即可），反之亦然（新插件在老宿主上
   能力降级，不会崩）。

> 当前契约是 ABI 2.2（`SHOT_ABI_MAJOR=2` / `SHOT_ABI_MINOR=2`）：2.1 追加了宿主服务
> `shot.host.capabilities`（broker）；2.2 追加了插件提供的能力 `shot.image_pipeline`
> （由 `capture.pipeline` 提供，经 broker 借用）。旧 2.0/2.1 插件在 2.2 宿主上按 major
> 相同仍可加载；用到 `shot.image_pipeline` 的新入口在 2.1 及更老宿主上必须按
> "取不到能力/不可用"降级。

---

## 11. 离线自检：`--test-plugin`

SDK 本身只保证"能编译 + 产物结构正确"。要验证宿主**真的会怎么加载它**，用宿主可执行
文件（与 SDK 同版本；从宿主发布包获取，SDK 不包含 `PlugFoundry.exe`）的自检模式：

```bat
PlugFoundry.exe --test-plugin C:\path\to\acme_foo.dll --json-out report.json
```

它会走**真实宿主加载路径**：扫描 metadata、校验 ABI/依赖、加载 DLL、创建实例、逐项
检查能力/配置/列表/事件，跑完把宿主卸载掉；配置、日志、插件贡献都隔离在临时目录，
**不会**读写你正在用的 PlugFoundry 配置。

| 选项 | 说明 |
| --- | --- |
| `--test-plugin <dll>` | 被测插件（必填） |
| `--json-out <file>` | 把完整报告写成 JSON（CI / AI 助手解析用） |
| `--json` | stdout 只输出 JSON（人类摘要进日志） |
| `--keep-data` | 保留隔离数据目录（排错用） |
| `--timeout-ms <n>` | 整体超时，默认 30000；插件挂起时硬退出 |
| `--language <tag>` | i18n 快照使用的语言，默认 `en-US` |
| `--verbose` | 人类摘要里连 PASS/SKIP 明细一起打印 |

退出码：`0` = 没有失败；`1` = 至少一条检查失败（插件不符合契约）；`2` = 用法 / IO
错误或超时。`--json-out` 的报告里有 `result`（`pass`/`fail`）、`checks[]`
（`id` / `status` / `detail`）和按插件分组的 `plugins[]`，`status` 取
`pass` / `fail` / `skip` / `warn`。

典型 CI/skill 用法：

```bat
PlugFoundry.exe --test-plugin build\bin\plugins\acme_foo.dll --json-out build\selftest.json
if errorlevel 1 exit /b 1
```

没有宿主 exe 时，"编译期自检"的最小集合是：构建 exit 0 + DLL 尾部有
`---PLUGIN_META_START---` 标记 + `--test-plugin` 报告里的 `abi` 说明与 SDK 一致。

---

## 12. 安装到宿主

1. 把 `<构建目录>/bin/plugins/<目标名>.dll` 拷进宿主安装目录的 `plugins\`（与
   `PlugFoundry.exe` 同级的那个目录）。
2. 启动宿主，或对运行中的宿主热启用插件（设置页 / 托盘插件列表；宿主会重新扫描）。
3. 插件目录里**只放插件自己的 DLL**：不要拷 `opencv_*.dll`、VC 运行库或 SDK 里的
   任何基础依赖——Windows 宿主默认是静态混合布局，`bin\` 根目录零第三方 DLL；
   OpenCV 运行库在宿主自己的 `plugins\opencv_provider\runtime\` 里。
   插件再带一份裸依赖到插件根目录会造成"同一进程加载两个 OpenCV 实例"，
   类型信息/全局状态/内存分配器全部割裂，表现为莫名崩溃。
4. **如果插件确实需要私有动态依赖**（例如 SDK 叠加包里的 OpenCV 导入库以动态方式
   链接），按**包目录**部署：`plugins\<pkg>\<pkg>.dll` + `plugins\<pkg>\runtime\*.dll`。
   宿主加载包目录插件前会把 `<pkg>\runtime` 加进 DLL 搜索路径；`--test-plugin` 与
   便携包脚本都支持这种布局。不要把依赖 DLL 散放在 `plugins\` 顶层或 `bin\` 根目录。
5. Debug 插件只能进 Debug 宿主，Release 同理（见 §13）。
6. 插件用 `/MD` 动态 CRT；目标机器需要 VC++ 运行库（宿主本身也依赖，装机通常已有）。

---

## 13. Debug / Release 与 DLL 依赖

- SDK 的 OpenCV 叠加包里有**两套完整变体**：
  `opencv/lib` + `opencv/bin`（Release）与 `opencv/lib/debug` + `opencv/bin/debug`（Debug）。
  Debug 的库名通常带 `d` 后缀（`opencv_core4d.lib`），但也有**文件名与 Release 完全相同**
  的依赖（`jpeg62.dll`、`turbojpeg.dll`、`liblzma.dll` …）——所以两套**绝对不能合并到
  同一个目录**，会静默互相覆盖。
- `ShotPlugin.cmake` 的 SDK 模式按 `$<CONFIG:Debug>` 自动选链接目录：单配置 Ninja
  （看 `CMAKE_BUILD_TYPE`）与多配置生成器都能得到正确结果。库名由插件工程按配置选
  （§7 的生成器表达式），混用会链接期报
  `LNK2019: cv::debug_build_guard::_InputArray ...`。
- 运行期：Windows 静态混合布局下，宿主 `bin\` 根目录没有第三方 DLL；OpenCV 运行库在
  `bin\plugins\opencv_provider\runtime\`（由宿主构建时按配置布置：Debug 是 `*4d.dll` 变体）。
  Debug 插件配 Debug 宿主、Release 插件配 Release 宿主，否则会出现"找不到
  `opencv_core4d.dll`"或行为异常；SDK 插件自己的私有动态依赖放包目录 `runtime/`（§12）。
- 多配置生成器（Visual Studio）下 `CMAKE_BUILD_TYPE` 无效、Debug/Release 输出同目录；
  **建议用 Ninja 单配置**，或给每个配置各一个构建目录（§6.2）。
- 需要把运行库带进进程的能力（典型：OpenCV）应实现 `shot.lib_provider`（`lib_provider`
  模板），并在 `metadata.json` 里写 `requires` / `provides`；**不要让普通插件自己
  `LoadLibrary` 基础库**，也不要假定 provider 一定在——依赖不满足时宿主根本不会创建消费者。

---

## 14. 许可证

PlugFoundry 宿主与契约（SDK 的 `include/`、`cmake/`、`docs/`、`templates/`）以
Apache License 2.0 发布（`LICENSE`）。核心包随附 `NOTICE` 与 `THIRD_PARTY_LICENSES/`
下的 **15 份**第三方许可证全文（与仓库 `tools/plugin_sdk/licenses/` 同步）：

| 文件（`THIRD_PARTY_LICENSES/`） | 组件 | 许可证 |
| --- | --- | --- |
| `nlohmann-json.MIT.txt` | nlohmann-json 3.12.0（`third_party/include/nlohmann/`） | MIT |
| `stb.LICENSE` | stb 2024-07-29（`third_party/include/stb_*.h`） | MIT / Public Domain 双许可 |
| `OpenCV.Apache-2.0.txt` | OpenCV 4.12.0（可选 `opencv/` 叠加包） | Apache License 2.0 |
| `spdlog.MIT.txt` | spdlog | MIT |
| `fmt.MIT.txt` | {fmt}（spdlog 内置） | MIT |
| `DearImGui.MIT.txt` | Dear ImGui | MIT |
| `glfw.zlib-libpng.txt` | GLFW | zlib/libpng |
| `lua.MIT.txt` | Lua 5.5 | MIT |
| `nativefiledialog-extended.zlib.txt` | nativefiledialog-extended | zlib |
| `zlib.txt` | zlib | zlib License |
| `libpng.txt` | libpng | libpng License |
| `libjpeg-turbo.txt` | libjpeg-turbo | BSD-3-Clause / Zlib |
| `libwebp.txt` | libwebp | BSD-3-Clause |
| `libtiff.txt` | libtiff | libtiff License |
| `liblzma.txt` | xz / liblzma | public domain（见全文） |

核心 SDK 的 `third_party/include` 只内置 nlohmann-json / stb 两个 header-only 依赖，
OpenCV 头与运行库来自可选 `opencv/` 叠加包；`NOTICE` 是完整组件清单，`THIRD_PARTY_LICENSES/`
的 15 份全文覆盖宿主、插件与 SDK 分发的组件，具体以各上游许可证原文为准。

`NOTICE` 是随 SDK 分发的第三方组件清单；再分发 SDK 或把 SDK 内容打进你的发布物时，
请保留 `LICENSE`、`NOTICE` 与 `THIRD_PARTY_LICENSES/` 三处。

---

## 15. 故障排查

| 报错 / 现象 | 原因 | 修法 |
| --- | --- | --- |
| `C1083: 无法打开包括文件: "nlohmann/json.hpp"` 或 `"nlohmann/adl_serializer.hpp"` | 没用 `shot_add_plugin()`（SDK 模式没生效），或 third_party 头缺失 | 确认工程 `include(ShotPlugin)` 且 `SHOT_SDK_ROOT` 指向含 `manifest.json` 的 SDK 根；不要自己 `find_package` |
| `C1083: 无法打开包括文件: "opencv2/core.hpp"` | 没有叠加 OpenCV 包，或 SDK 模式没生效 | 把 opencv 包的 `opencv/` 放进 SDK 根（§3），然后重新 configure |
| `LNK1181: 无法打开输入文件 "opencv_core4.lib"` | 同上（链接目录没进） | 同上；另外别自己写 `link_directories` 覆盖 SDK 模式 |
| `LNK2019: 无法解析的外部符号 ... cv::debug_build_guard::_InputArray` | Debug 插件链了 Release 库（或反之） | 库名用 §7 的 `$<CONFIG>` 生成器表达式；检查 `CMAKE_BUILD_TYPE` |
| 宿主日志说 ABI 不匹配、插件被跳过 | 插件 `metadata.abi.major` 与宿主契约不一致，或用了别处的旧契约头 | 用本 SDK 整体替换旧 SDK 后重新编译；`abi.major` 写 `2` |
| 构建报 `找不到 ShotPlugin` / `include could not find requested file: ShotPlugin` | 没设 `CMAKE_MODULE_PATH` 或 `SHOT_SDK_ROOT` 不对 | 照 §6.2 传 `-DSHOT_SDK_ROOT=<SDK 根>` |
| 构建报"这个工程还是模板：..." | 直接编了 `templates/` 里的模板，没替换占位符 | 用 `tools/new_plugin.cmake` 生成（§6.1） |
| Debug 宿主提示找不到 `opencv_core4d.dll` / `zd.dll` | Debug 插件配了 Release 宿主（或宿主 `plugins\opencv_provider\runtime\` 里只有一套 DLL） | Debug 插件只进 Debug 宿主；宿主构建时确认 runtime 目录是 debug 变体（`*4d.dll`） |
| 插件加载后崩溃/异常 | 插件自带了基础依赖（两份 OpenCV），或 CRT 不是 `/MD` | 插件目录只放自己的 DLL；`shot_add_plugin()` 已统一 `/MD`，不要覆盖 `MSVC_RUNTIME_LIBRARY` |
| `--test-plugin` 退出码 2 | 用法/IO 错误或超时 | 看 `--json-out` 报告与宿主日志；必要时加 `--verbose` / `--timeout-ms` |

---

## 16. 平台支持

| 平台 | SDK 编译插件 | 说明 |
| --- | --- | --- |
| Windows 10/11 x64 | ✅ 已验证 | 当前唯一的 SDK 导出目标（`win64`/`x64`） |
| Linux | ❌ 暂无 SDK | 宿主本身支持 Linux 构建；SDK 的 `.so`/RPATH 导出是后续计划，别拿 Windows SDK 跨平台 |
| macOS | ❌ 未支持 | 宿主无真机验证 |

本文档与 `manifest.json` 描述的是 **Windows SDK**。换平台时需要重新导出的 SDK，不要
把 Windows 的 `opencv/lib/*.lib` 与 `.dll` 拿去 Linux 用。

`examples/` 里只有 `capture_gdi` 声明 `platform: windows`（GDI 平台 API）；其余示例是
纯标准库/契约实现，随 SDK 平台一起构建即可。

---

## 17. 反馈与版本

- 版本 / ABI / 契约哈希以 `<SDK>/manifest.json` 为准；插件 README 建议写上
  "本插件用 SDK x.y.z（ABI 2.2）构建，需要宿主 ≥ 0.2.0"。
- SDK 内容由宿主的 `cmake/export_sdk.cmake` 生成，**不要手改** SDK 里的
  `include/`、`cmake/`、`manifest.json`（改了就和新包对不上；需要什么能力请提给宿主）。
- 模板与文档的更新随宿主发布；升级时整体替换 SDK 目录，再重新编译插件。
