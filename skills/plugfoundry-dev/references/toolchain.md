# 编译器获取与构建环境（只在写原生插件时需要）

> **先看这里**：Lua 脚本插件**零编译**，不需要本文任何东西（见 [lua-scripts.md](lua-scripts.md)）。
> 只有必须写原生 DLL、且目标机**没有任何可用编译器**时，才按本文下载便携 GCC。

## 0. 适用范围与诚实声明

- 目标机是**使用 DSH 技能的那台 Windows 机器**，不是 PlugFoundry 仓库开发机；下载/解压/构建
  都在目标机由 DSH 执行。
- 检测顺序：**① 缓存里的便携 GCC → ② PATH 上的 gcc/g++ → ③ 已安装的 MSVC → ④ 都没有才下载**。
- **已有编译器就直接用，不下载、不安装任何东西**（尤其不要为了插件重装/升级 VS）。
- **MSVC 构建路径**：PlugFoundry 仓库的构建与 `--test-plugin` 自检按 MSVC + Ninja 实测
  （见仓库 `AGENTS.md` §6.1）；本文的 MSVC 命令与该路径一致。
- **gcc 构建路径**：以下是"在目标机执行"的配方；PlugFoundry 仓库机器**没有安装 gcc、也没有
  实际下载验证过 gcc 构建**（维护者要求不在仓库机器下载编译器）。契约是纯 C ABI，理论上
  MinGW DLL 可被 MSVC 宿主加载，但**必须**按 §6 用 `--test-plugin` + 真实截图验收；
  验收失败就回退 MSVC（§4）或让用户装 VS Build Tools（需用户同意）。

## 1. 检测：先 PowerShell 一条龙判断

在 PowerShell（不是 Git Bash）里执行；把结果记下来：

```powershell
$cache = Join-Path $env:LOCALAPPDATA 'PlugFoundry-buildtools'
$kit   = Join-Path $cache 'w64devkit'
$gxx   = Join-Path $kit 'bin\g++.exe'
$cmake = Get-Command cmake.exe -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty Source
$pathg = Get-Command g++.exe  -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty Source

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = $null
if (Test-Path $vswhere) {
    $vs = & $vswhere -latest -products * `
            -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
            -property installationPath
}

"缓存 gcc : $(if (Test-Path $gxx) { $gxx } else { '无' })"
"PATH gcc : $(if ($pathg) { $pathg } else { '无' })"
"MSVC     : $(if ($vs) { $vs } else { '无' })"
"CMake    : $(if ($cmake) { $cmake } else { '无' })"
```

按顺序决策：

| 情况 | 做法 |
| --- | --- |
| 缓存 `$gxx` 存在 | 直接用（§3） |
| PATH 有 `g++` | 直接用（§3） |
| `$vs` 非空 | 直接用 MSVC（§4），**不下载** |
| 都没有 | 告诉用户要下载约 **77 MB** 的便携 GCC，得到同意后走 §5 |

## 2. 工具要求

| 项 | 要求 | 说明 |
| --- | --- | --- |
| CMake | **≥ 3.20**（SDK 模板 `cmake_minimum_required(VERSION 3.20)`） | 已有就用（含 VS 自带 CMake）；没有见 §5.3 |
| 编译器 | GCC 14+（w64devkit v1.23.0 = GCC 14.1.0）或 MSVC v143+ | 插件模板按 C++23 配置；GCC 13 可试但非首选 |
| make | GNU Make（w64devkit 自带 4.4.1） | `-G "MinGW Makefiles"` 需要 `make.exe` |
| Ninja | 可选（MSVC 路线用；w64devkit v1.23.0 不带 Ninja） | 有就用 `-G Ninja` |
| 磁盘 | ≥ 1 GB（SDK + 构建产物） | SDK 核心包约 3–5 MB zip |
| 运行库 | gcc 产物建议 `-static -static-libgcc -static-libstdc++` | 避免依赖 `libstdc++-6.dll` 等 |
| 不要 | vcpkg、`find_package(opencv)`、宿主源码 | OpenCV 才需要 SDK 叠加包 |

## 3. 路线 A：已有 gcc/g++（含缓存里的 w64devkit）

### 3.1 验证编译器

```powershell
# 若用缓存 kit，先只把它的 bin 加到【当前会话】PATH（不写系统环境变量）
$kit = Join-Path $env:LOCALAPPDATA 'PlugFoundry-buildtools\w64devkit'
if ((Test-Path (Join-Path $kit 'bin\g++.exe')) -and -not (Get-Command g++.exe -ErrorAction SilentlyContinue)) {
    $env:PATH = (Join-Path $kit 'bin') + ';' + $env:PATH
}
g++ --version    # 期望 GCC 14.x 或更新；MSYS2/LLVM-MinGW 等也行
make --version   # MinGW Makefiles 生成器需要；w64devkit 自带 GNU Make 4.4.1
```

注意：

- **从 PowerShell / cmd 运行 CMake**，不要在 Git Bash / MSYS 里跑 `-G "MinGW Makefiles"`：
  PATH 里有 `sh.exe` 时该生成器容易失败（CMake 会拒绝或行为异常）；
- 如果 `g++` 来自 MSYS2，默认可能链接 `libstdc++-6.dll` / `libwinpthread-1.dll`，
  必须按 §6 加静态链接参数并检查产物导入表；
- 不要混用两套工具链（一次构建里只用一个 `g++`/`make`）。

### 3.2 MSYS2 / 其他 gcc 的补充

- MSYS2 的 `mingw64` 环境（`C:\msys64\mingw64\bin`）可用，同样从 PowerShell 调用；
- 不要从 MSYS2 的 `/usr/bin`（POSIX 环境）里调用 CMake 生成 MinGW Makefiles；
- 编译器不在 PATH 时，直接用绝对路径传给 CMake（§6 命令里的 `-DCMAKE_*_COMPILER`）。

## 4. 路线 B：已有 MSVC（VS 2022/2026 或 Build Tools）

`cl.exe` 平时不在 PATH 是正常的；用 vswhere 找到 VS 的安装路径：

```powershell
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$vs = & $vswhere -latest -products * `
        -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
        -property installationPath
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
"VS:    $vs"
"vcvars: $vcvars"
Test-Path $vcvars    # 必须为 True，否则是没有装 C++ 工作负载
```

构建：**在「x64 Native Tools Command Prompt for VS」里执行**最省事；在普通 PowerShell 里
可以先写一个临时 `.bat` 再调用（避免 `cmd /c` 多层引号踩坑）：

```bat
:: D:\work\acme_timestamp\build-msvc.bat（把 <VS>/<SDK> 换成实际路径）
@echo off
call "<VS>\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
cd /d "D:\work\acme_timestamp"
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DSHOT_SDK_ROOT="<SDK 根>"
cmake --build build
```

```powershell
cmd /c "D:\work\acme_timestamp\build-msvc.bat"; $LASTEXITCODE
```

- 没有 Ninja 时改用 VS 生成器（多配置）：`-G "Visual Studio 17 2022" -A x64`，
  构建 `cmake --build build --config Release`，产物在
  `build/bin/plugins/Release/<target>.dll`（多配置生成器会加配置子目录）；
- **Debug/Release 不能混**：Debug 插件只能用 Debug 宿主自检（/MD 与 /MDd 不匹配会加载失败），
  见仓库 `AGENTS.md` §7.22；给用户的便携宿主是 Release，所以交付默认用 Release 构建；
- MSVC 路径不需要下载任何东西——已有环境直接用（这是本仓库实测过的构建路径）。

## 5. 路线 C：没有任何编译器 → 下载便携 GCC（w64devkit）

### 5.1 先告知用户（下载前一次）

说清楚三件事即可，不要反复确认：

> 目标机上没有找到可用编译器。我打算下载免安装的便携 GCC（w64devkit v1.23.0，约 **77 MB**，
> 纯 zip），解压到 `%LOCALAPPDATA%\PlugFoundry-buildtools\w64devkit\`，只对当前构建会话生效；
> 不写注册表、不需要管理员权限，删除该目录即卸载。可以吗？

用户不同意就停：改为让用户自己提供编译器/已装 VS 的机器，不要静默安装 MSVC/大包。

### 5.2 下载、解压、验证（PowerShell，可复制）

```powershell
$ErrorActionPreference = 'Stop'
$cache = Join-Path $env:LOCALAPPDATA 'PlugFoundry-buildtools'
$kit   = Join-Path $cache 'w64devkit'          # zip 解压后自带 w64devkit\ 顶层目录
$zip   = Join-Path $cache 'w64devkit-1.23.0.zip'
$url   = 'https://github.com/skeeto/w64devkit/releases/download/v1.23.0/w64devkit-1.23.0.zip'

New-Item -ItemType Directory -Force -Path $cache | Out-Null
if (-not (Test-Path $zip) -or (Get-Item $zip).Length -ne 76798128) {
    Invoke-WebRequest -Uri $url -OutFile $zip -UseBasicParsing
}
# 完整性校验：官方未提供 sha256，用"字节数 == 76798128"做传输完整性检查
$size = (Get-Item $zip).Length
if ($size -ne 76798128) { throw "下载不完整：$size 字节（期望 76798128）" }

if (-not (Test-Path (Join-Path $kit 'bin\g++.exe'))) {
    # zip 顶层是 w64devkit\，解压到 $cache 即得到 $cache\w64devkit\bin\g++.exe
    Expand-Archive -LiteralPath $zip -DestinationPath $cache -Force
}
$bin = Join-Path $kit 'bin'
if (-not (Test-Path (Join-Path $bin 'g++.exe'))) {
    throw "解压后找不到 $kit\bin\g++.exe —— 删除缓存后重试，或改用手动解压"
}

# 只对当前会话生效；不影响系统环境变量
$env:PATH = $bin + ';' + $env:PATH
g++ --version      # 期望 GCC 14.1.0（或同大版本）
make --version     # 期望 GNU Make 4.4.1
```

版本说明：

- **推荐 v1.23.0 的纯 zip**（最后一个提供 `.zip` 的版本；含 GCC 14.1.0 / GNU Make 4.4.1 /
  GDB 14.2 / binutils 2.42 / Mingw-w64 11.0.1，满足 C++23，`Expand-Archive` 可自动解压）。
- w64devkit **v2.x 起只发布 `.7z.exe`**（自解压 7-Zip：自动化解压需要 7-Zip 或可能弹 GUI），
  自动化场景**不要**选 v2.x；用户明确要新版时按 §5.4 处理。
- 缓存目录约定：`%LOCALAPPDATA%\PlugFoundry-buildtools\`，其中 `w64devkit\` 是工具链、
  下载的 zip 可留在同级；**删除整个 `PlugFoundry-buildtools\` 即卸载**。

### 5.3 CMake 缺失时

w64devkit v1.23.0 **不带 CMake**。先看 `cmake --version`：

- 已有（PATH / VS 自带）→ 直接用它；
- 没有 → 从 CMake 官方 release 下便携 zip（约 50–60 MB，免安装）：

```powershell
$cache = Join-Path $env:LOCALAPPDATA 'PlugFoundry-buildtools'
$ver   = '3.31.6'          # 换成 ≥3.20 的稳定版本；以 https://cmake.org/download/ 为准，别猜
$name  = "cmake-$ver-windows-x86_64"
$url   = "https://github.com/Kitware/CMake/releases/download/v$ver/$name.zip"
New-Item -ItemType Directory -Force -Path $cache | Out-Null
$zip = Join-Path $cache "$name.zip"
Invoke-WebRequest -Uri $url -OutFile $zip -UseBasicParsing
Expand-Archive -LiteralPath $zip -DestinationPath $cache -Force
$env:PATH = (Join-Path $cache "$name\bin") + ';' + $env:PATH
cmake --version    # 期望 ≥ 3.20
```

- 用户已有的 CMake 版本低于 3.20 → 说明 SDK 模板要求，建议升级或用上面的便携版；
- 下载 CMake 同样**先告知用户**；都失败就回退 §7。

### 5.4 如果用户坚持用 w64devkit v2.x

v2.x 资产是 `w64devkit-x64-<ver>.7z.exe`（自解压 7-Zip，约 60–69 MB）：

- 有 7-Zip：`7z x w64devkit-x64-2.11.0.7z.exe -o<缓存目录> -y`；
- 没有 7-Zip：直接运行该 exe，按 GUI 解压到 `%LOCALAPPDATA%\PlugFoundry-buildtools\`；
  自解压 exe 通常也支持 `-o<目录> -y`，但行为随版本变化，**不作为自动化首选**；
- v2.x 自带 CMake/Ninja，可以省掉 §5.3。

## 6. 用 gcc 构建 SDK 插件（必须照抄参数）

先按 §2 获取 SDK（`<SDK>` 是含 `manifest.json` 的根目录），工程用
`tools/new_plugin.cmake` 生成（见 [templates.md](templates.md)）。然后在**工程目录**、从
PowerShell/cmd 执行：

```powershell
$kit   = Join-Path $env:LOCALAPPDATA 'PlugFoundry-buildtools\w64devkit'
$env:PATH = (Join-Path $kit 'bin') + ';' + $env:PATH

cmake -S . -B build `
    -G "MinGW Makefiles" `
    -DCMAKE_BUILD_TYPE=Release `
    -DSHOT_SDK_ROOT="<SDK 根>" `
    -DCMAKE_C_COMPILER="$kit\bin\gcc.exe" `
    -DCMAKE_CXX_COMPILER="$kit\bin\g++.exe" `
    -DCMAKE_MAKE_PROGRAM="$kit\bin\make.exe" `
    -DCMAKE_SHARED_LINKER_FLAGS="-static -static-libgcc -static-libstdc++"

cmake --build build
```

要点：

- `-DCMAKE_MAKE_PROGRAM`：CMake 的 MinGW Makefiles 生成器只自动找 `mingw32-make.exe`，
  而 w64devkit 提供的是 `make.exe`；不传会报找不到 make。用系统 MinGW 时若已有
  `mingw32-make` 可省略；
- `-DCMAKE_C_COMPILER` / `-DCMAKE_CXX_COMPILER` 用绝对路径，避免 CMake 误选 MSVC 或
  其它 gcc；
- `-DCMAKE_SHARED_LINKER_FLAGS` 必须带 `-static -static-libgcc -static-libstdc++`：
  插件是 DLL，要避免运行期依赖 `libstdc++-6.dll` / `libgcc_s_seh-1.dll` /
  `libwinpthread-1.dll`（w64devkit 本身是纯静态运行时，但系统 MinGW/MSYS2 默认可能是动态，
  统一加参数最稳）；
- 确认走 SDK 模式：configure 输出应有 `ShotPlugin: SDK 模式（根 ...）`；
- 产物：`build/bin/plugins/<target>.dll`（与 MSVC 路径一致）；
- 不要 `find_package` / vcpkg；SDK 自带 `third_party/include` 的 nlohmann/stb。

## 7. gcc 产物验收（三层，缺一不可）

### 7.1 检查导入表：不能依赖 MinGW 运行时 DLL

```powershell
$kit = Join-Path $env:LOCALAPPDATA 'PlugFoundry-buildtools\w64devkit'
$dll = 'build\bin\plugins\<target>.dll'
& (Join-Path $kit 'bin\objdump.exe') -p $dll | Select-String 'DLL Name'
```

要求：输出里**没有** `libstdc++-6.dll`、`libgcc_s_seh-1.dll`、`libwinpthread-1.dll`
（允许系统 DLL：`KERNEL32.dll`、`USER32.dll`、`msvcrt.dll` / `ucrtbase.dll` 等）。
出现了就回到 §6 检查链接参数；仍有问题就删 `build/` 重新 configure。

### 7.2 检查导出：只导出唯一入口

```powershell
& (Join-Path $kit 'bin\objdump.exe') -p $dll | Select-String 'shot_module_entry'
# 只应看到 shot_module_entry；不要导出其它 C++ 符号（模板已隐藏符号）
```

### 7.3 用同配置宿主自检 + 真实截图

```powershell
$hostDir = '<宿主目录>'          # 便携包解压目录；源码构建是 build\Windows\bin
& (Join-Path $hostDir 'PlugFoundry.exe') --test-plugin $dll --json-out report.json
# 退出码 0 = 无 FAIL；1 = 有 FAIL；2 = 用法/IO/超时
Get-Content report.json | Select-String '"result"|"fail"'
```

- 用**与插件同配置的 Release 宿主**自检（仓库 §7.22：Debug 插件只能配 Debug 宿主；
  gcc 插件没有 MSVC CRT 依赖，但交付/自检统一用 Release 宿主）；
- 自检 PASS 不等于真机可用：再跑一次真实采集，确认插件确实被调用、效果出现：

```powershell
Push-Location $hostDir
.\PlugFoundry.exe --publish capture.request --expect capture.done --fail capture.failed
Pop-Location
# exit 0 + stdout 的 capture.done JSON；PNG 里能看到插件效果；host.log 有其插件 id、无 error
```

- 若宿主加载失败/崩溃：先移除该 DLL，确认宿主恢复，再按日志
  （`%LOCALAPPDATA%\PlugFoundry\logs\host.log` 的 `plugin.error.*`）定位。gcc 路径未在仓库
  实测，遇到加载问题**优先回退 MSVC 构建**并把现象告诉用户。

## 8. 下载失败 / 离线兜底

| 情况 | 处理 |
| --- | --- |
| GitHub 下载失败/超时 | 重试一次；换可达镜像；仍失败 → 用 WinLibs 便携 zip（下一条） |
| 需要纯 zip 的替代工具链 | WinLibs：<https://winlibs.com/>（release 在 GitHub `brechtsanders/winlibs_mingw`），取 `x86_64`、UCRT、`posix` 线程模型的 `winlibs-x86_64-posix-seh-gcc-*.zip`，`Expand-Archive` 到 `%LOCALAPPDATA%\PlugFoundry-buildtools\winlibs\`，把其 `bin` 加 PATH；版本命名随发布变化，以页面为准 |
| 无法联网且本机无编译器 | 告诉用户只能：① 提供已装编译器的机器；② 在有网机器按本文下载后把 `w64devkit\` 目录拷来；不要伪造构建环境 |
| 用户同意装 VS Build Tools | 才走安装路线（VS Build Tools + C++ 桌面开发，约 2–4 GB，需管理员）；这是最后的兜底，**不要静默安装** |
| 用户指定 Rust | 走 Rust 原生路线（`rustc`/cargo 需用户自备；导出 `shot_module_entry` C ABI）；SDK 模板不覆盖，风险自负 |

## 9. 缓存、清理与环境影响

| 项 | 值 |
| --- | --- |
| 缓存根 | `%LOCALAPPDATA%\PlugFoundry-buildtools\`（用户级，无管理员权限） |
| 工具链 | `...\PlugFoundry-buildtools\w64devkit\`（解压后 `bin\g++.exe`） |
| CMake（可选） | `...\PlugFoundry-buildtools\cmake-<ver>-windows-x86_64\` |
| PATH | **只改当前构建会话**（`$env:PATH`），不写系统/用户环境变量 |
| 注册表 / 服务 | 不写、不注册 |
| 卸载 | 关闭宿主/构建 → 删除 `%LOCALAPPDATA%\PlugFoundry-buildtools\` → 完成 |
| 升级 | 删除旧目录重下；不同版本不要混用（头/库版本不一致会报错） |

## 10. 常见错误

| 现象 | 原因 | 修法 |
| --- | --- | --- |
| `CMAKE_MAKE_PROGRAM is not set` / 找不到 make | MinGW Makefiles 只找 `mingw32-make.exe`，w64devkit 是 `make.exe` | 加 `-DCMAKE_MAKE_PROGRAM="$kit\bin\make.exe"` |
| CMake 报 `sh.exe was found in your PATH` 或行为异常 | 在 Git Bash/MSYS 里生成 MinGW Makefiles | 换 PowerShell/cmd 重新 configure（必要时删 `build/`） |
| `The C compiler identification is unknown` | `-DCMAKE_C_COMPILER` 路径错/工具链没解压完整 | 检查 `$kit\bin\gcc.exe` 存在、路径含空格时加引号 |
| `cannot execute 'cc1plus'` / `as: not found` | 只把 g++ 拷进 PATH，缺同目录工具 | 用整个 `w64devkit\bin` 加 PATH，或在同一会话里用绝对路径 |
| 链接报缺 `-lstdc++` 等 | 混用了不完整 MinGW | 用 w64devkit 完整目录；不要手工拷单个 exe |
| 产物依赖 `libstdc++-6.dll` / `libwinpthread-1.dll` | 没加静态链接参数（MSYS2 常见） | 加 `-DCMAKE_SHARED_LINKER_FLAGS="-static -static-libgcc -static-libstdc++"` 后重配 |
| 宿主加载失败/崩溃 | gcc 产物与 MSVC 宿主组合未经本仓库实测 | 先按 §7.3 自检；仍失败回退 §4 MSVC |
| `--test-plugin` 报配置不匹配 | Debug 插件配 Release 宿主（或反向） | 用同配置宿主（§7.3） |
| `metadata` 校验失败 | abi/interfaces/id 写错 | 按构建报错改 metadata，不碰契约头 |
| CMake 版本太低 | < 3.20 | 升级 / 用 §5.3 便携 CMake |

## 11. 相关文档

- [lua-scripts.md](lua-scripts.md)：Lua 脚本路线（**优先**，零编译，不需要本文）
- [sdk-acquire.md](sdk-acquire.md)：SDK 下载/校验/缓存
- [templates.md](templates.md)：从模板生成工程（`-DTEMPLATE` / `-DEXAMPLE`）
- [build-and-test.md](build-and-test.md)：构建命令、错误分类、`--test-plugin` 报告
- [deliver.md](deliver.md)：安装、验证、卸载与交付话术
- 仓库 `AGENTS.md` §6.1/§7.22/§8：MSVC + Ninja 构建、同配置自检、本机路径
