---
name: plugfoundry-dev
description: Use when the user wants to add a feature to PlugFoundry (the plugin-based screenshot tool) or to write, build, debug or package a PlugFoundry add-on. Prefer a zero-compile Lua script plugin (scripts/<id>/metadata.json + main.lua loaded by script_host) for one-off pixel effects (watermark, mosaic, blur, border, text) and post-capture actions (archive, log, upload, tray command, hotkey); use a native C++ (or user-requested Rust) plugin only for capture/saver replacement, UI or overlays, new pipelines, third-party libraries, performance-critical full-image work or OS APIs. Covers SDK download, scaffolding, MinGW-gcc or MSVC build, --test-plugin self-test and install.
---

# PlugFoundry 插件开发（Lua 脚本优先，复杂才编译）

把一句话需求做成一个可安装的插件：**先判断能不能用零编译的 Lua 脚本插件**（`scripts/<id>/`，
不需要 SDK、不需要编译器）；只有 Lua 做不到时才走原生 DLL 路线（下载离线 SDK → 模板生成 →
写代码 → 编译 → `--test-plugin` 自检 → 征得同意后安装）。

默认假设本机**没有宿主源码**，但**已有编译器时绝不下载/安装编译器**；确实没有任何编译器时
才下载免安装的便携 GCC（w64devkit v1.23.0 zip 约 77 MB；若连 CMake 也没有再加约 50–60 MB，
下载前告知用户一次），见 [toolchain.md](references/toolchain.md)。
插件/脚本与宿主**同进程**、拥有当前用户全部权限：生成代码前说明风险，安装进真实宿主前
**必须**得到用户确认。

## 0. 先判断要不要编译（30 秒）—— 能用 Lua 就用 Lua

### 0.1 零编译路线：Lua 脚本插件（优先）

一次性像素效果、或截图后做件事，写成 `<脚本根>/<脚本 id>/{metadata.json,main.lua}`，由原生
插件 `script_host`（`script.host`）加载：**不编译、不装 SDK、不需要编译器、不改宿主**。

| 用户想要 | 写成 | 要点 |
| --- | --- | --- |
| 截图后改像素：时间/文字水印、打码、马赛克、模糊、边框、简单调色 | processor 脚本 | `provides: ["shot.image_processor"]` + 全局 `process(img)`；`img.*` 只能改像素；实时时间戳需宿主提供 `host.time`（见 [lua-scripts.md](references/lua-scripts.md) §5.5），否则用配置文字 |
| 截图后做动作：写日志、按日期归档、复制、上传、跑命令、托盘命令、热键动作、CLI 别名 | 动作脚本 | `host.on("capture.done", ...)`；托盘/热键/CLI 用 `host.lists.add` 贡献 |
| 加设置项 / 中英文案 | 任意脚本 | `metadata.config` + `host.settings.*`；`metadata.i18n` |
| 定时动作 | 任意脚本 | `host.timer.after/every`（脚本线程） |

- 完整 API、`metadata` schema、安装/验证、两份可抄的完整示例：
  **[lua-scripts.md](references/lua-scripts.md)**；
- 现成示例：仓库 `tools/plugin_sdk/scripts/<name>/`（打包进 SDK 后是 `<SDK>/scripts/<name>/`）；
  只想取一个时用 `<SDK>/examples/fetch.ps1|fetch.sh -Name example.timestamp_watermark -Dest <目录>`；
- 事实源：宿主仓库 `document/SCRIPTING.md`（SDK 内 `docs/SCRIPTING.md`）；
- 改完脚本要手动生效：`PlugFoundry.exe --publish script_host.reload`（v1 没有文件监听）；
- **只为这类需求不要下载 SDK、不要下载/安装编译器、不要写 DLL。**

### 0.2 只有这些才写原生插件（C++；用户指定 Rust 时同理）

| 需求 | 为什么 Lua 不行 | 能力 / 模板 |
| --- | --- | --- |
| 换采集实现（GDI → 别的 API、多屏/光标） | 脚本不能提供采集能力 | `shot.screen_capture` / 无模板 |
| 换保存实现（格式/目录/命名/质量、编码文件） | 脚本只能改内存像素，不能写文件 | `shot.image_saver` / `image_saver` |
| UI 窗口、覆盖层、托盘本体、标注编辑器 | 脚本没有窗口/消息循环 | `shot.ui_provider` / 无模板 |
| 新增一条流水线（录屏/连拍/批处理编排） | 脚本不能消费其它插件能力 | `role: "pipeline_host"` / `pipeline_host` |
| 需要第三方库（OpenCV 等） | 脚本没有 link/包管理 | `shot.lib_provider` / `lib_provider` |
| 性能敏感：全图逐像素、大图缩放/降噪/复杂滤镜 | Lua 解释执行，全屏处理几十~上百 ms | `shot.image_processor` / `image_processor` |
| 需要操作系统 API（Win32/DBus、注册表、窗口、剪贴板） | 脚本无 `os`/`io`/FFI | 对应能力或 Generic 插件 |
| 需要改图片尺寸/stride/像素格式 | v1 脚本只能改像素 | saver 或原生 processor |

其余"截图后改像素/做动作"需求都先按 §0.1 写脚本。

### 0.3 从脚本升级到原生的判断清单

出现任意一条就从 Lua 升级到原生插件（其余情况继续用脚本）：

- [ ] 要**改尺寸 / stride / 像素格式**，或要**输出/编码/移动文件**（processor 不能改结构、不能写文件）；
- [ ] 要**替换采集或保存**、做 **UI/覆盖层**、**新增流水线**；
- [ ] 需要**第三方库**（OpenCV 等）或**操作系统 API**（窗口、注册表、剪贴板、DBus；实时时间先确认宿主有 `host.time`）；
- [ ] 性能不达标：区域处理仍卡、需要全图逐像素/大图缩放（脚本全屏模糊约 100 ms 量级）；
- [ ] 要**提供新能力接口**给别的插件用（脚本 v1 只代理 `shot.image_processor`）；
- [ ] 需要长期后台线程/复杂状态（脚本只有一把 Lua 锁、单脚本线程）。
升级时保持需求不变、先跑通 SDK 模板，再把脚本里的配置项/文案搬进原生插件的 `config`/i18n。

### 0.4 原生插件能力表（Lua 可做 / 必须原生）

| 用户想要 | 用哪种能力/机制 | Lua 脚本? | 模板 |
| --- | --- | --- | --- |
| 截图后改像素：水印/打码/模糊/调色/加边框 | `shot.image_processor`（原地改像素） | ✅ 可做（小区域） | `image_processor` |
| 截图后做别的事：归档/复制/上传/跑命令/托盘命令 | 脚本订阅 `capture.done`；或 Generic 插件 | ✅ 可做（动作脚本，写文件受 `host.fs` 白名单限制） | `generic` |
| 截图后弹通知 / 缩图另存 / 写剪贴板 | 原生 Generic：调用通知、stb 缩放、剪贴板 API | ❌ 脚本没有这些系统 API | `generic` |
| 换保存格式/目录/命名（替换内置保存器） | `shot.image_saver` | ❌ 必须原生 | `image_saver` |
| 加托盘菜单项、功能热键、CLI 别名 | `lists.add`（`tray_command_list` / `hotkey_list` / `cli_command_list`） | ✅ 可做 | `generic` 片段 |
| 加设置项（自动出现在设置页） | `shot.configurable` | ✅ 可做（`metadata.config`） | 任意模板 |
| 把 OpenCV 等运行库带进进程 | `shot.lib_provider` | ❌ 必须原生 | `lib_provider` |
| 新增一条流水线（录屏/连拍/批处理/OCR 编排） | `role: "pipeline_host"` + `consumes` + 能力代理 `shot.host.capabilities` | ❌ 必须原生 | `pipeline_host` |
| 自定义窗口/覆盖层/托盘本体、替换抓屏 | `shot.ui_provider` / `shot.screen_capture` | ❌ 必须原生 | 无模板，默认劝退 |

### 0.5 先抄一个能跑的

- **Lua 路线**：照 [lua-scripts.md](references/lua-scripts.md) 的两份完整示例改；要看更多就翻
  仓库 `tools/plugin_sdk/scripts/`（SDK 内 `scripts/`，5 个带 README 的示例：
  `example.timestamp_watermark` / `example.mosaic_sensitive` / `example.archive_by_date` /
  `example.event_logger` / `example.tray_capture_action`）。
- **原生路线**：SDK 的 `examples/index.json` 是按类型的完整示例索引（Generic /
  image_processor / image_saver / screen_capture / pipeline_host；同一文件也索引 `scripts/`
  下的零编译脚本示例）。需求→示例对照与**自取示例的三段式流程**见 SDK `docs/PLUGIN_TYPES.md`。
  没有本地示例时按"本地 SDK → `examples/fetch.ps1|fetch.sh` → raw/codeload"三段取，
  不要凭记忆重写一个。

### 0.6 做不了 / 要改宿主源码的（不要写代码，按话术向用户解释）

| 需求 | 结论 |
| --- | --- |
| 录屏/动图/多帧 | ⚠️ 0.2.0 起可以写成一条新的**流水线插件**（`pipeline_host` 模板 + `shot.host.capabilities`，循环调用 `shot.screen_capture` 自取帧），但帧率/编码/交互/性能都要自己实现，不是"一句话"；不要向用户承诺"已支持录屏" |
| OCR / 人脸识别 / 标注编辑器 | ❌ 需要模型或重型 UI，离线 SDK 不含；属于定制 |
| 上传到图床/网盘 | ⚠️ Lua 可用 `host.http.request`（仅 Windows）做简单上传；但需要地址/凭据/重试策略，且以用户权限联网 |
| 改采集/区域/多屏/热键注册逻辑、新增能力/改 ABI | ❌ 必须改宿主源码并重编宿主（流水线插件除外：那只是一个插件） |

拿不准先读 [能力决策表](references/capability-decision.md)（含事件 payload 与边界话术）。
需求含糊（存到哪？要不要界面？）只问**阻塞性**问题，最多 2 个；其余给默认值并在交付说明写清。

**成功标准**（按路线二选一，全部满足才算完成）：

- Lua：`metadata.json`/`main.lua` 合法；`--test-plugin plugins/script_host.dll`（带
  `PLUGFOUNDRY_SCRIPTS_DIR`）无 FAIL；真实截图能看到效果（processor）或动作生效；
  交付说明含安装（拷目录）、验证、卸载（删目录）、限制。
- 原生：编译 exit 0；`--test-plugin` 无 FAIL；DLL 只导出 `shot_module_entry`；
  宿主冒烟 exit 0 且能看到插件效果（`PlugFoundry.exe --publish capture.request --expect capture.done
  --fail capture.failed`，插件齐全时也可用 `--capture` 别名）；交付说明含安装/验证/卸载/限制。

## 1. 环境检查（不通过就停）

**Lua 路线跳过本节**：脚本不需要 CMake、编译器或 SDK，只要宿主里有 `script_host`。

原生路线按以下顺序选编译器（**已有就用，绝不先下载/安装**）：

1. 缓存里的便携 GCC：`%LOCALAPPDATA%\PlugFoundry-buildtools\w64devkit\bin\g++.exe`；
2. PATH 上的 `g++` / `gcc`（`g++ --version`；建议 GCC 14+）；
3. **已安装的 MSVC**（`cl` 在 PATH，或用 `vswhere.exe` 找到 VS 的 `vcvars64.bat`）；
4. 以上都没有 → 告知用户后下载便携 GCC w64devkit v1.23.0 zip（约 77 MB，免安装、免管理员；
   若还缺 CMake 再加约 50–60 MB），见 [toolchain.md](references/toolchain.md) §5；
5. 下载失败 → WinLibs 便携 zip / 用户提供编译器 / 用户同意后装 VS Build Tools（最后兜底）。

```powershell
cmake --version          # 需要 >= 3.20（SDK 与宿主同口径；建议 3.28+）
g++ --version            # 路线 1/2：GCC 14.x 最佳
# 路线 3：在 vcvars64 环境里 cl 可用（cl 平时不在 PATH 是正常的）
```

磁盘至少留 1 GB（SDK 核心包约 3–5 MB，OpenCV 叠加包解压后约 58 MB，再加构建产物）。
**不要**静默安装 MSVC/大包，也不要为了插件升级用户已有的编译器。

## 2. 获取并校验 SDK（只原生路线需要）

```bash
# 优先用环境变量指定的 SDK；其次本地缓存；最后从 GitHub Releases 下载
# Windows: %PLUGFOUNDRY_SDK_ROOT%          Linux/macOS: $PLUGFOUNDRY_SDK_ROOT
# 缓存目录: Windows %USERPROFILE%\.plugfoundry-sdk\<ver>\   Linux ~/.plugfoundry-sdk/<ver>/
# 资产: plugfoundry-sdk-<ver>-win64.zip (+ .sha256)
#       plugfoundry-sdk-<ver>-win64-opencv.zip (+ .sha256)      ← 只有用 OpenCV 才要
#       plugfoundry-pipeline-sdk-<ver>-win64.zip (+ .sha256)    ← 只有写流水线插件才要
# URL:  https://github.com/explorer-exe-bilibili/PlugFoundry/releases/download/v<ver>/plugfoundry-sdk-<ver>-win64.zip
```

> 环境变量新名 `PLUGFOUNDRY_SDK_ROOT` / `PLUGFOUNDRY_SCRIPTS_DIR` / `PLUGFOUNDRY_DATA_DIR`；
> 0.3.0 前的旧名 `PLUGIN_SHOT_SDK` / `PLUGIN_SHOT_SCRIPTS_DIR` / `PLUGIN_SHOT_DATA_DIR`
> 过渡期仍被宿主识别，但新脚本、新配置一律写 `PLUGFOUNDRY_*`。
> 资产名以 0.3.0 为界：更早 release 上的 `plugin-shot-sdk-*` 旧资产名不再使用，
> `examples/fetch.ps1|fetch.sh` 会在新名失败时回退旧名。

1. 解析版本：`manifest.json` 的 `sdk_version`，或用户指定版本；**不要猜文件名**。
2. 下载后**先校验 sha256 再解压**（Windows `Get-FileHash -Algorithm SHA256`，Linux
   `sha256sum -c`）；校验失败删包重下一次，仍失败就停并报告 URL/哈希。
3. 解压后检查 `<SDK>/manifest.json` 存在、`abi.major == 2`，把 `sdk_version` / `abi` /
   `host_min_version` / `contract_sha256` 记进交付信息。SDK 根目录应含
   `include/ third_party/ cmake/ docs/ tools/ README.md manifest.json`（以及脚本示例
   `scripts/`；**脚本路线不需要 SDK**）。
4. 需要 OpenCV 时：把 `plugfoundry-sdk-<ver>-win64-opencv.zip` **解压到核心 SDK 根**
   （与 `include/` 同级出现 `opencv/`），`ShotPlugin.cmake` 会自动补头/库路径。
   需要写**流水线插件**时：把 `plugfoundry-pipeline-sdk-<ver>-win64.zip` 解压到核心 SDK 根
   （得到 `pipeline/`：说明 + `pipeline_host` 模板），用 `-DTEMPLATE=pipeline_host` 生成工程。
5. 解压到缓存目录，不要污染用户工程。下载/校验/离线回退的完整阶梯见
   [SDK 获取](references/sdk-acquire.md)。
6. **只要示例时不必下载整包**：`<SDK>/examples/fetch.ps1|fetch.sh -Name <示例> -Dest <目录>`
   会从 release 的 SDK zip（默认）或仓库 codeload tar.gz（`-Source repo`）里只抽出目标
   示例；离线就复制本机 SDK 的 `examples/<name>`。三段式与 raw/codeload 命令见
   `docs/PLUGIN_TYPES.md` §4。

## 3. 生成工程（原生路线）

```bash
cmake -DTEMPLATE=generic \
      -DDEST="$WORK/acme_timestamp" \
      -DPLUGIN_ID=acme.timestamp \
      -DPLUGIN_NAME="ACME Timestamp" \
      -DPLUGIN_DESCRIPTION="在截图右下角加时间水印" \
      -DVERSION=1.0.0 \
      -DOWNER="ACME" \
      -P "<SDK>/tools/new_plugin.cmake"
```

- `TEMPLATE` ∈ `generic` / `image_processor` / `image_saver` / `lib_provider` /
  `pipeline_host`（最后这个来自 pipeline 叠加包）；
  `DEST` 必须不存在或为空（覆盖要 `-DFORCE=ON`）。
- 想直接抄一个**能跑的完整示例**时用 `-DEXAMPLE=<name>`（与 `-DTEMPLATE` 二选一）：
  `cmake -DEXAMPLE=action_archive -DDEST=<工程目录> -P <SDK>/tools/new_plugin.cmake`；
  可用 name 见 `examples/index.json`，示例没有占位符、原样拷贝。
- 占位符 `{{TARGET}} {{PLUGIN_ID}} {{PLUGIN_NAME}} {{PLUGIN_DESCRIPTION}} {{VERSION}} {{OWNER}}`
  由脚手架替换；`PLUGIN_ID` 含 `.` 时目标名自动变成下划线（`acme_timestamp`）。
- **先定 id 再写代码**：owner、i18n key、lists 贡献、配置 key 全部用它。
- 模板文件清单与"改哪里"见 [模板说明](references/templates.md)。

## 4. 实现（原生路线，改这些文件）

| 文件 | 改什么 |
| --- | --- |
| `metadata.json` | `plugins[]` 顺序 = `create(index)` 顺序；`id/name/version`；`interfaces` 与 `query_interface` 实际回答一致；`requires` 写 `core>=<host_min>`，用 OpenCV 才加 `opencv>=4.12`；**流水线插件**再写 `role: "pipeline_host"` 与 `consumes: [<消费的接口 id>...]`（影响加载顺序/卸载顺序；**禁用本插件（入口）**时设置页先确认、一并禁用它的阶段子插件；反向禁用子插件不级联、不被拒绝（软依赖），见 SDK `docs/PIPELINE.md`） |
| `src/plugin_entry.cpp` | **唯一导出 `shot_module_entry`**：模块表、能力目录、`create/destroy`；ABI 胶水只放这里 |
| `src/*.cpp` | 业务实现；图像按 `stride` 逐行写 `width*channels` 字节，不碰结构体字段 |
| `src/lang_tables.cpp` | 每语言一张单行 JSON（`@meta` 必填）；至少 `plugin.name` / `plugin.description` / `config.<key>.label` / `.tooltip` |
| `README.md` | 功能、构建、配置表、验证步骤、限制（交付时原样给用户） |

**线程与生命周期（硬要求）**：能力回调在采集 worker 线程；`set_config` 与事件回调在
main 线程；订阅在 `create`、退订在 `destroy`；自起线程必须 `join`；异常绝不跨 DLL 边界；
UI 插件 `deinit` 前必须停线程、销毁窗口并 `UnregisterClassW`。详见
[Authoring 速查](references/authoring.md) 与 SDK `docs/AUTHORING.md`。

## 5. 编译（原生路线）

**先用已有编译器，不要先下载**；三条路线任选（完整脚本见
[编译器获取](references/toolchain.md)）：

**A. 已有 gcc/g++（含缓存的 w64devkit）** —— 从 PowerShell/cmd 执行，不要用 Git Bash：

```powershell
$kit = Join-Path $env:LOCALAPPDATA 'PlugFoundry-buildtools\w64devkit'
$env:PATH = (Join-Path $kit 'bin') + ';' + $env:PATH

cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release `
    -DSHOT_SDK_ROOT="<SDK 根>" `
    -DCMAKE_C_COMPILER="$kit\bin\gcc.exe" `
    -DCMAKE_CXX_COMPILER="$kit\bin\g++.exe" `
    -DCMAKE_MAKE_PROGRAM="$kit\bin\make.exe" `
    -DCMAKE_SHARED_LINKER_FLAGS="-static -static-libgcc -static-libstdc++"
cmake --build build
```

用系统 MinGW 时把 `$kit` 换成其安装目录；`-DCMAKE_MAKE_PROGRAM` 只在 CMake 找不到
make 时必需。**必须**加静态链接参数并检查产物不依赖 `libstdc++-6.dll` /
`libgcc_s_seh-1.dll` / `libwinpthread-1.dll`（[toolchain.md](references/toolchain.md) §6/§7）。

**B. 已有 MSVC**（仓库实测路径）：先 `vcvars64.bat`，再

```bat
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DSHOT_SDK_ROOT="<SDK 根>"
cmake --build build
```

**C. 没有任何编译器**：按 [toolchain.md](references/toolchain.md) §5 告知用户后下载
w64devkit v1.23.0 zip，再按 A 构建；下载失败的回退阶梯也在那里。

**Linux**（**当前官方离线 SDK 只发布 win64**；在宿主源码仓库或自建 Linux SDK 时才可用）：

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DSHOT_SDK_ROOT="$SDK"
cmake --build build -j
```

- 产物：`build/bin/plugins/<target>.dll`（Linux `.so`）；metadata 已贴到文件尾。
- `SHOT_SDK_ROOT` 也可用环境变量；不传时模板按 `../../manifest.json` 自动探测。
- 不要 `find_package(opencv)`、不要 vcpkg：SDK 自带 `third_party/include`（nlohmann / stb），
  OpenCV 走叠加包。
- 常见错误（C1083 / LNK2019 / metadata 校验失败 / LNK1104 / MinGW make 问题）见
  [构建与自检](references/build-and-test.md#3-构建失败分类) 与
  [toolchain.md](references/toolchain.md#10-常见错误)。

## 6. 自检（原生路线必须做）

```bash
"<宿主安装目录>/PlugFoundry.exe" --test-plugin "build/bin/plugins/acme_timestamp.dll" \
    --json-out report.json
# 退出码：0 = 无 FAIL；1 = 至少一条 FAIL；2 = 用法/IO 错误或超时
```

读 `report.json`：`result`（`pass`/`fail`）、`plugins[].checks[]`（`status` 为
`pass`/`fail`/`skip`/`warn` + `detail`）、`summary.{pass,fail,skip,warn}`。

- FAIL：按 `detail` 指向的原因改代码/元数据后重跑；同一问题 3 轮没进展就停下问用户。
- SKIP：不适用（如无显示器的机器测屏幕采集、UI 插件不做 UI 检查），不是失败。
- WARN：可容忍但应修（字段缺失、版本号不可解析等），交付说明里写清。
- 自检使用**隔离数据目录**，不碰用户真实配置；加 `--keep-data` 可保留目录排错。
- **必须用与插件同配置的宿主**自检（Release 插件配 Release 宿主；Debug 插件只能配 Debug
  宿主，见 AGENTS §7.22）。
- 选项与检查含义见 SDK `docs/AUTHORING.md`「自检」一节；`PlugFoundry.exe --test-plugin --help`
  可看完整用法。

**Lua 脚本**没有 DLL，自检命令不同（详见 [lua-scripts.md](references/lua-scripts.md) §8.2）：

```bat
set PLUGFOUNDRY_SCRIPTS_DIR=D:\work\my-scripts
PlugFoundry.exe --test-plugin plugins\script_host.dll --json-out script_host-report.json --keep-data
```

## 7. 迭代修错

| 现象 | 先查 | 处理 |
| --- | --- | --- |
| configure 失败 | `SHOT_SDK_ROOT` 是否传、SDK 是否解压完整 | 修正路径；重新解压 |
| C1083 找不到 `nlohmann/json.hpp` | 是否真的走 SDK 模式（日志有 `ShotPlugin: SDK 模式`） | 传 `-DSHOT_SDK_ROOT`，不要自己拷头文件 |
| C1083 找不到 `opencv2/...` | 是否解压了 OpenCV 叠加包 | 解压 `opencv/` 到 SDK 根，或去掉 OpenCV 依赖 |
| LNK2019 `shot_module_entry` | 导出宏/`extern "C"` 丢失、定义了 `SCREENSHOT_HOST_EXPORTS` | 照模板恢复 |
| metadata 校验失败 | id 重复、`interfaces` 拼错、abi 不匹配、`requires` 语法 | 按报错改 metadata，不改契约 |
| 宿主没加载 | ABI major 不符、无 metadata、依赖缺失、架构不对 | 看 `host.log` 里 `plugin.error.*` / 失败原因行 |
| 加载了但没效果 | 主题拼错、订阅晚于发布、返回非 0、路径不可写 | 加 `shot::Logger` 日志；用 `--publish capture.request --expect capture.done --fail capture.failed`（或 `--capture` 别名）单次复现 |
| 宿主崩溃 | 像素越界、异常跨边界、UI 窗口类未注销 | 立即移除该 DLL；按排错章节修 |
| gcc：找不到 make / `CMAKE_MAKE_PROGRAM` | w64devkit 提供的是 `make.exe` 不是 `mingw32-make` | 传 `-DCMAKE_MAKE_PROGRAM="$kit\bin\make.exe"` |
| gcc：产物依赖 `libstdc++-6.dll` 等 | 没加静态链接参数 | 加 `-DCMAKE_SHARED_LINKER_FLAGS="-static -static-libgcc -static-libstdc++"` 重配 |
| gcc：CMake 在 Git Bash 里行为异常 | PATH 里的 `sh.exe` 干扰 MinGW Makefiles | 换 PowerShell/cmd，删 `build/` 重配 |
| 脚本 failed | JSON 不合法、缺 `process(img)`、`on_load` 抛错、运行期错误 | 看 `plugin_children_list.reason` / 日志；修好发 `script_host.reload` |

## 8. 安装到真实宿主（可选，先征得同意）

**Lua 脚本**（不需要 DLL，也不需要 SDK）：

1. 把整个 `<脚本 id>/` 目录拷进宿主的脚本根：便携包 `<宿主目录>/scripts/`，
   源码构建 `build/Windows/bin/scripts/`（开发期用 `PLUGFOUNDRY_SCRIPTS_DIR`）；
2. 重启宿主或发 `PlugFoundry.exe --publish script_host.reload`；设置页「插件」页签的
   `script.host` 子组可即时启停；
3. 验证：截一张图看效果/日志；4. 卸载：关宿主 → 删目录 → 重启。

**原生 DLL**：

1. 备份目标 `plugins/`（只新增；必须覆盖同名 DLL 时先备份原文件）。
2. 复制 DLL 到**宿主 exe 所在目录的 `plugins/`**（不是 `bin/`；不要带任何 `opencv_*.dll`
   等基础依赖 DLL）。
3. 从宿主目录启动并冒烟：`PlugFoundry.exe --publish capture.request --expect capture.done --fail capture.failed`
   → exit 0，stdout 打印 `capture.done` JSON（`path`/`width`/`height`），日志有
   `[capture.pipeline] 已保存`（插件齐全时 `--capture` 别名等价）。
4. 验收：`%LOCALAPPDATA%\PlugFoundry\logs\host.log` 出现插件 id 与效果；`--settings` 能看到
   插件与配置项；新插件默认启用（只有 `plugins.disabled` 里的才禁用）。
5. 卸载：关闭宿主 → 删除该 DLL → 重启（必要时清理 `config.json` 里该插件的配置项）。

安装/验证/卸载与回滚话术见 [交付](references/deliver.md)。

## 9. 安全与硬约束

- Lua 脚本与原生插件都是**用户自己的代码、同进程完全互信**：`host.fs` 白名单与 HTTP 只做
  防手滑，不是安全沙箱；不要执行不可信来源的脚本。
- 每个 DLL **只导出 `shot_module_entry`**；同一 DLL 可装多个插件，入口表顺序必须与
  metadata `plugins[]` 一致。
- **不打包** `opencv_*.dll`、`fmt`、`spdlog`、`glfw3` 等基础依赖——宿主 `bin/` 已有；
  需要 OpenCV 就声明 `requires`，依赖宿主已加载的 provider。
- 插件间**不直接互调**；跨插件/跨线程只走事件总线，跨插件数据走列表协议。
- 脚本侧：不把 `img` 存到全局（`process` 返回后失效）；事件回调里不做同步 HTTP/大文件/
  全图循环；热键/托盘/CLI 条目 id 发布后不改；用户数据写 `host.paths.data()` 之下。
- 不写死本机路径/用户名；不偷偷联网、不读凭据、不写注册表、不修改宿主文件、不杀无关进程。
- 不把 ABI 结构体/宿主服务当扩展点：新数据形状 = 新 list id + JSON schema；新能力要改
  宿主（明确告诉用户）。
- `/MD` 且 Debug/Release 与宿主一致；不要 `/MT`，不要混用 release/debug 库（gcc 路线用
  `-static -static-libgcc -static-libstdc++` 并检查导入表）。
- 破坏性操作（移动/覆盖/删除文件、上传）默认关闭且可配置。

## 10. 参考文件

- [Lua 脚本插件](references/lua-scripts.md) — **优先路线**：包格式、`host.*`/`img.*` API、
  配置/列表/i18n、安装验证、限制、两个完整示例
- [编译器获取](references/toolchain.md) — 检测顺序、已有编译器直接用、缺环境时下载便携
  w64devkit（命令/缓存/校验/回退）、gcc 构建参数与产物验收
- [能力决策表](references/capability-decision.md) — 需求→脚本/能力/事件/列表 + 边界话术
- [SDK 获取](references/sdk-acquire.md) — 版本/URL/缓存/sha256/离线回退
- [模板说明](references/templates.md) — 5 个模板 + 6 个完整示例、占位符、改哪里
- [Authoring 速查](references/authoring.md) — 骨架/metadata/config/i18n/lists/线程
- [构建与自检](references/build-and-test.md) — 命令、错误分类、`--test-plugin` 输出
- [交付](references/deliver.md) — 安装/验证/卸载、交付模板、风险提示
- **示例库 / 自取**：Lua 脚本示例在仓库 `tools/plugin_sdk/scripts/<name>/`（SDK `scripts/`）；
  原生示例看 SDK `examples/index.json` 与 `docs/PLUGIN_TYPES.md`（需求→类型→示例、能力矩阵、
  fetch 与 raw/codeload 三段式）；`examples/` 里有 action_archive / action_tray_hotkey /
  processor_mosaic / saver_custom / capture_gdi / pipeline_lite 六个完整工程。
- **流水线插件（0.2.0+）**：SDK 叠加包 `plugfoundry-pipeline-sdk-<ver>-win64.zip` 的
  `pipeline/README.md` 与模板 `pipeline/templates/pipeline_host/`；宿主侧完整说明见 SDK
  `docs/PIPELINE.md`（能力代理 `shot.host.capabilities`、`role`/`consumes`、录屏伪代码、常见错误）。

技能来源与安装：本文件随 PlugFoundry 仓库与离线 SDK 分发（仓库 `skills/plugfoundry-dev/`，SDK
`skill/plugfoundry-dev/`）。推荐安装方式是装仓库里的 DSH 插件 bundle **`dsh-plugin-plugfoundry-dev/`**
（设置 → 插件 → 添加插件 → 选择该目录，或按 DSH 的插件安装入口），它在
`skills/plugfoundry-dev/` 里带有同一份正文并注册技能 `plugfoundry-dev`；禁用/卸载插件即移除技能。
若你的 DSH 版本支持用户级技能目录，也可把整个 `plugfoundry-dev/` 目录放进去
（`%USERPROFILE%\.dsh\skills\`、`~/.dsh/skills/` 或工作区 `<workspace>/.dsh/skills/`），
重载 DSH 后技能列表出现 `plugfoundry-dev`。
