# 构建、自检与宿主冒烟

> 本文件随 Plugin-shot 离线 SDK 分发。命令按 SDK 模板工程（Ninja / MinGW Makefiles）验证。
> **Lua 脚本插件不需要本文件**：脚本零编译，直接看 [lua-scripts.md](lua-scripts.md)，
> 用 `--test-plugin plugins/script_host.dll` + `PLUGIN_SHOT_SCRIPTS_DIR` 验证。

## 1. 前提

| 项 | 要求 |
| --- | --- |
| CMake | ≥ 3.20（SDK/宿主同口径；建议 3.28+）；缺失时可用便携 CMake，见 [toolchain.md](toolchain.md) §5.3 |
| 生成器 | Ninja（推荐）或 MinGW Makefiles；多配置生成器请每配置一个 build 目录 |
| 编译器 | **已有就用**：gcc/g++ 14+（w64devkit 14.1）或 MSVC v143+（VS2022/VS18，C++23）；都没有时才下载便携 GCC（[toolchain.md](toolchain.md) §5） |
| 运行库 | MSVC 必须 `/MD`（`shot_add_plugin` 已强制）；gcc 插件加 `-static -static-libgcc -static-libstdc++`，不能依赖 `libstdc++-6.dll` 等 |
| 不要 | vcpkg、`find_package(opencv)`、宿主源码；OpenCV 才需要叠加包 |
| 磁盘 | ≥ 1.5 GB（SDK + 构建产物 + 可选 OpenCV） |

Windows 下 `cl` 不在 PATH 是正常的：先在 cmd 里执行一次 `vcvars64.bat`，再跑 cmake。
PowerShell 可 `cmd /c "call vcvars64.bat && cmake ..."`。
用 gcc 时**从 PowerShell/cmd 构建**，不要在 Git Bash/MSYS 里用 `-G "MinGW Makefiles"`
（PATH 里的 `sh.exe` 会干扰生成器）。

## 2. 构建命令

```bat
:: Windows + 已装 MSVC（先 vcvars64，再执行；仓库实测路径）
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DSHOT_SDK_ROOT="<SDK>"
cmake --build build
```

```powershell
# Windows + 已有 gcc（含缓存的 w64devkit）；从 PowerShell/cmd 执行
$kit = Join-Path $env:LOCALAPPDATA 'plugin-shot-buildtools\w64devkit'
$env:PATH = (Join-Path $kit 'bin') + ';' + $env:PATH
cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release `
    -DSHOT_SDK_ROOT="<SDK>" `
    -DCMAKE_C_COMPILER="$kit\bin\gcc.exe" `
    -DCMAKE_CXX_COMPILER="$kit\bin\g++.exe" `
    -DCMAKE_MAKE_PROGRAM="$kit\bin\make.exe" `
    -DCMAKE_SHARED_LINKER_FLAGS="-static -static-libgcc -static-libstdc++"
cmake --build build
# 校验导入表：不能出现 libstdc++-6.dll / libgcc_s_seh-1.dll / libwinpthread-1.dll
& "$kit\bin\objdump.exe" -p build\bin\plugins\<target>.dll | Select-String 'DLL Name'
```

```bash
# Linux/macOS（官方离线 SDK 目前只发布 win64，见 sdk-acquire.md §6）
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DSHOT_SDK_ROOT="$SDK"
cmake --build build -j
```

- 产物：`build/bin/plugins/<target>.dll`（Linux `.so`）；导入库/pdb 已剪枝。
- Debug：`-DCMAKE_BUILD_TYPE=Debug`；Debug 宿主必须配 Debug 插件，OpenCV 链接
  `opencv_*d` 变体（SDK 模块按 `$<CONFIG>` 自动选目录）。
- 重新配置：改 `CMakeLists.txt` 后 `cmake -S . -B build` 会增量重配；SDK 版本换目录
  时给新的 `-DSHOT_SDK_ROOT` 并删旧 build 目录。
- LNK1104 / 文件被占用：宿主正在运行或杀毒在扫；确认并关闭宿主后重试一次，不要删别人目录。
- 确认走的是 SDK 模式：configure 日志应有 `ShotPlugin: SDK 模式（根 ...）`。
- gcc 专有参数（`-DCMAKE_MAKE_PROGRAM`、静态链接、导入表检查）与下载/回退见
  [toolchain.md](toolchain.md) §6/§7；**gcc 路径未在 Plugin-shot 仓库实测**，
  必须用 `--test-plugin` + 真实截图验收，失败就回退 MSVC。

## 3. 构建失败分类

| 现象（原文关键词） | 原因 | 修法 |
| --- | --- | --- |
| `fatal error C1083: 无法打开包括文件: "nlohmann/json.hpp"` | 没走 SDK 模式，`third_party/include` 没进 include | 传 `-DSHOT_SDK_ROOT`；检查 SDK 是否完整；不要手工拷头 |
| `fatal error C1083: ... "stb_image_write.h"` | 同上（stb 未进 include） | 同上；stb 是扁平文件名，不要放到子目录 |
| `fatal error C1083: ... "opencv2/core.hpp"` | 没解压 OpenCV 叠加包 | 把 `opencv/` 解压进 SDK 根 |
| `LNK1181: 无法打开输入文件"opencv_core4.lib"` | 只给了头没给库目录 / 没解压叠加包 | 解压叠加包；模板不用手写 link 目录 |
| `LNK2019: 无法解析的外部符号 ... cv::debug_build_guard::...` | Release/Debug 变体混用 | Debug 用 `opencv_*d` + `lib/debug`，整工程重配 |
| `LNK2019: 无法解析的外部符号 shot_module_entry` | 导出宏丢失 / 定义了 `SCREENSHOT_HOST_EXPORTS` / 没写 `extern "C"` | 照模板恢复；只导出这一个符号 |
| `LNK4098: 默认库"MSVCRT"与其他库的使用冲突` | `/MT` 与 `/MD` 混用 | 用 `shot_add_plugin`，它会设 `/MD`；删掉工程里的 `/MT` |
| configure 报 `ShotPlugin: SDK 模式` 缺失 / 找不到 `ShotPlugin.cmake` | 没用模板的 SDK 定位逻辑 | 传 `-DSHOT_SDK_ROOT=<含 manifest.json 的目录>` |
| `ValidatePluginMeta: ... id(...) 重复` / `interfaces 里的 id 不在契约里` | metadata 写错 | 按报错改 metadata，不改契约头 |
| `abi.major(1) 与契约头(2) 不一致` | metadata 用了旧 ABI | 改成 SDK `manifest.abi` |
| `这个工程还是模板` | 占位符没替换 | 用 `new_plugin.cmake` 生成，或手工替换 `{{TARGET}}` |
| `unknown pool name 'shot_link'` | 极旧 SDK / 手工拼的 CMake | 用 SDK 自带 `ShotPlugin.cmake` |
| `prune_output_dir ... 清理后仍存在违规文件` | 产物目录被外部占用 | 关掉占用程序重试 |
| gcc：`CMAKE_MAKE_PROGRAM is not set` / 找不到 make | MinGW Makefiles 只找 `mingw32-make.exe`，w64devkit 是 `make.exe` | 传 `-DCMAKE_MAKE_PROGRAM="$kit\bin\make.exe"` |
| gcc：CMake 在 Git Bash/MSYS 里报 `sh.exe` 相关错误 | PATH 里的 `sh.exe` 干扰 MinGW Makefiles | 换 PowerShell/cmd，删 `build/` 重配 |
| gcc：`cc1plus` / `as` not found | 只把 g++ 加进 PATH，缺同目录工具 | 把整个 `w64devkit\bin` 加 PATH |
| gcc：产物依赖 `libstdc++-6.dll` / `libwinpthread-1.dll` | 没加静态链接参数（MSYS2 常见） | 加 `-DCMAKE_SHARED_LINKER_FLAGS="-static -static-libgcc -static-libstdc++"` 重配 |
| 宿主加载 gcc 产物失败/崩溃 | gcc 构建路径未在仓库实测 | 先按 [toolchain.md](toolchain.md) §7 验收；仍失败回退 MSVC |

## 4. 自检：`--test-plugin`

```bash
"<宿主安装目录>/Plugin-shot.exe" --test-plugin "build/bin/plugins/<target>.dll" \
    --json-out report.json
```

选项：`--json`（stdout 只输出 JSON，人类摘要进日志）、`--json-out <file>`、
`--keep-data`（保留隔离数据目录）、`--timeout-ms <n>`（默认 30000）、
`--language <tag>`（i18n 快照语言，默认 `en-US`）、`--verbose`。

退出码：**0 = 没有 FAIL；1 = 至少一条 FAIL；2 = 用法/IO 错误或超时**。

自检以真实宿主运行时加载被测 DLL：拷贝到隔离插件目录 → `PLUGIN_SHOT_DATA_DIR` 指向临时
目录 → 真实 HostRuntime 扫描/校验/依赖/加载 → 逐插件检查能力、配置项回写、列表、i18n、
事件 → 真实卸载并重载一次。**不读写用户真实配置/日志。**

**必须用与插件同配置的宿主**：Release 插件配 Release 宿主，Debug 插件只能配 Debug 宿主
（`/MD` 与 `/MDd` 不匹配会加载失败；JSON 里 `build.type` 会写明配置，跨配置失败不是插件 bug）。
给用户的 Windows 便携包是 Release，所以交付默认用 Release 构建 + Release 宿主自检。

**Lua 脚本**没有 DLL，用脚本宿主自检（详见 [lua-scripts.md](lua-scripts.md) §8.2）：

```bat
set PLUGIN_SHOT_SCRIPTS_DIR=D:\work\my-scripts
Plugin-shot.exe --test-plugin plugins\script_host.dll --json-out script_host-report.json --keep-data
```

### 4.1 读 JSON

```json
{
  "dll": "...", "copiedDll": "...", "dataDir": "...",
  "result": "pass",
  "summary": { "pass": 42, "fail": 0, "skip": 3, "warn": 1 },
  "checks": [ { "id": "host.init", "status": "pass", "detail": "..." } ],
  "plugins": [
    { "id": "acme.timestamp", "name": "...", "state": "loaded", "type": "image_processor",
      "declaredInterfaces": ["shot.image_processor"],
      "checks": [ { "id": "capability.image_processor.process", "status": "pass" } ] }
  ]
}
```

判定：`result` 或 `exitCode`；失败项取 `plugins[].checks[]` / `checks[]` 里
`status == "fail"` 的 `detail` 与检查 id，按 id 定位问题（如
`capability.image_processor.process`、`config.readback`、`lists.i18n_source`、
`module.export`）。`skip` 表示不适用（无显示器/UI 插件/GUI 副作用），不是失败；
`warn` 应修但不阻断，交付说明里列出。

### 4.2 常见 FAIL 与处理

检查 id 由自检工具生成，按前缀定位（以 `report.json` 实际 id 为准）：
`metadata.*`、`host.*`、`capability.*`、`config.*`、`list.*`、`events.*`。

| 检查（id 关键词） | 原因 | 修法 |
| --- | --- | --- |
| `metadata.*` | 缺 metadata / JSON 不合法 / abi 不匹配 | 修 `metadata.json`，重新构建（贴尾在 POST_BUILD） |
| `host.init` / `host.*` | 宿主在隔离目录里初始化失败 / 被测 DLL 让加载崩溃 | 看 detail 与 `--keep-data` 留下的日志 |
| `capability.image_processor.*` | process 返回非 0 / 改结构体字段 / 越界写填充 | 只改像素、按 stride 写、返回 0 |
| `capability.image_saver.*` | 未落盘 / path 未写回 / 返回码不对 | 返回最终绝对路径；path 不足返回 2 |
| `capability.screen_capture.*` | describe/capture 返回非 0 / 越界 / 全黑 | 无桌面的机器会 SKIP；检查 stride 与几何 |
| `capability.lib_provider.*` | 库名/版本为空或不可解析 | 返回静态字符串的真实版本 |
| `config.*` | desc 的 key/label/kind 非法、get/set 不回读、未知 key 没返回负值 | 对齐 `ShotConfigDesc` 规则 |
| `list.*` | `lists.add` 的 owner 不是自己 / 条目缺 `id` / 写宿主生成列表 | owner = 插件 id；只写自己的 list 条目；不写 config/i18n list |
| `events.*` | `capture.done/failed` 试运行时插件回调崩溃 | 回调里不要阻塞/越界；异常自行兜底 |

自检修 3 轮仍无进展：停止，把 `report.json` 里 FAIL 条目与已尝试修改告诉用户。

## 5. 宿主冒烟（安装后）

```bat
cd /d "<宿主目录>"
:: 0.2.0 通用 CLI：发布采集事件并等待结果，命中后把 capture.done 的 JSON 打到 stdout
Plugin-shot.exe --publish capture.request --expect capture.done --fail capture.failed
:: 等价别名（capture.pipeline 已加载时；被禁用则变成未知参数 exit 2）
Plugin-shot.exe --capture
```

验收：exit 0；stdout 有 `{"path":...}`；日志出现 `[capture.pipeline] 已保存 <路径>`；`%LOCALAPPDATA%\plugin-shot\logs\host.log`
里出现插件 id、没有 `error`；`--settings` 能看到插件行与配置项。也可用宿主自带
`--test-plugin` 在安装前验收（推荐先自检再安装）。

Lua 脚本的"安装后冒烟"不同：脚本目录放进 `<宿主目录>/scripts/`（或设
`PLUGIN_SHOT_SCRIPTS_DIR`）→ 发 `Plugin-shot.exe --publish script_host.reload` →
真实截一张图看效果 → `--settings` 的「插件」页签能看到 `script.host` 脚本子组。
不需要 DLL、不需要构建；详见 [lua-scripts.md](lua-scripts.md) §8。

## 6. 环境与编码注意

- Windows 控制台默认不是 UTF-8，宿主已设 UTF-8 代码页；日志文件是 UTF-8。
- 路径含中文/空格时整个 `-D` 参数加引号；不要用 PowerShell 的 `&&`（5.1 不支持）。
- 不要并行跑多个宿主实例：`config.json` 会被整文件覆盖、热键与托盘抢焦点。
- **不要在 Git Bash / MSYS2 的 POSIX shell 里用 `-G "MinGW Makefiles"` 构建**：PATH 里的
  `sh.exe` 会干扰 CMake 生成器；改用 PowerShell 或 cmd（Lua 脚本路线与此无关）。
- 构建/自检产物（`build/`、`report.json`）不要提交进用户工程仓库。
