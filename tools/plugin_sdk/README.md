# tools/plugin_sdk —— 离线 SDK 的模板、示例库与脚手架

> 这份文件给**维护者**看：`tools/plugin_sdk/` 是离线插件 SDK 的**模板、示例库与脚手架**
> 的内容源，会被 `cmake/export_sdk.cmake` 原样导出到 `<SDK>/templates/`、`<SDK>/demos/`、
> `<SDK>/examples/` 与 `<SDK>/tools/new_plugin.cmake`；其中 `pipeline/` 单独导出成
> **Pipeline SDK 叠加包**
> （`<SDK>/pipeline/`，再打成 `plugfoundry-pipeline-sdk-<版本>-win64.zip`）。
> 插件作者看的是导出后的 `<SDK>/README.md` 与 `<SDK>/docs/AUTHORING.md`，**不是**本文件。

> **当前契约 ABI 2.2**：文档与仓库契约头同步（2.1 追加 broker `shot.host.capabilities`；
> 2.2 追加由 `capture.pipeline` 提供的 `shot.image_pipeline`，供长截图等已合成 BGRA8 整图
> 同步走公共末端；其 `finalize(self, image, options_json, path, path_size, processors)` 的
> `options_json`（JSON 选项 v1）默认运行全部处理器，仅 `{"skip_processors":true}` 按次跳过处理器，
> 仍照常保存并只发一条事件、`processors=0`）。SDK 包版本仍 `0.3.0`；已打包的 SDK zip 不会随文档改动自动重建，
> 发布前需重跑 `package_sdk`。§8 是各时间点的历史验证记录，不代表当前 zip 已按 2.2 重打。

## 1. 目录

```text
tools/plugin_sdk/
├── templates/              # 工程模板：占位符 + 骨架代码，插件作者用它起步
│   ├── generic/            #   configurable + 事件订阅 + 托盘命令（DSH 默认起点）
│   ├── image_processor/    #   shot.image_processor + configurable（反色示例）
│   ├── image_saver/        #   shot.image_saver + configurable（PNG/JPEG/BMP，用内置 stb）
│   └── lib_provider/       #   shot.lib_provider（带库插件的最小骨架）
├── pipeline/               # Pipeline SDK 叠加包（流水线插件专用，单独打 zip）
│   ├── README.md           #   叠加包说明：broker / role / consumes / 与核心 SDK 的关系
│   └── templates/
│       └── pipeline_host/  #   最小流水线插件模板（事件订阅 + broker 取表 + worker 线程）
├── demos/                  # 更早的两个"一句话 demo"：完整、可直接编译、不依赖 OpenCV
│   ├── watermark/          #   "每次截图后，在图片右下角加上拍摄时间水印。"
│   └── archive/            #   "截图保存后自动按日期归档到「年-月-日」文件夹。"
├── examples/               # ★ 按类型索引的示例库（进核心 SDK，DSH 按类型自取）
│   ├── index.json          #   机器可读索引：name/type/description/provides/...
│   ├── fetch.ps1 fetch.sh  #   只取一个示例（release / repo 两种源，支持镜像环境变量）
│   ├── action_archive/     #   Generic：事件动作 + 配置项 + worker 线程
│   ├── action_tray_hotkey/ #   Generic（零能力）：托盘/热键/CLI 数据贡献
│   ├── processor_mosaic/   #   image_processor：右下角马赛克
│   ├── saver_custom/       #   image_saver：目录 + 文件名模板 + PNG
│   ├── capture_gdi/        #   screen_capture：Windows GDI（非 Windows 跳过）
│   └── pipeline_lite/      #   pipeline_host：broker 借采集/保存能力的小流水线
├── scripts/                # ★ Lua 脚本插件示例（零编译，进核心 SDK 的 scripts/）
│   ├── example.timestamp_watermark/  #   时间戳水印（processor，host.time + drawRect/drawText）
│   ├── example.mosaic_sensitive/     #   敏感区域马赛克（processor，img.mosaic）
│   ├── example.tray_capture_action/  #   托盘命令 + 全局热键触发截图（action）
│   ├── example.archive_by_date/      #   按日期归档截图（action，fs 复制/移动 + host.time）
│   └── example.event_logger/         #   事件日志助手（action，配置 + i18n + 托盘自测）
├── licenses/               # 随 SDK 分发的 15 份第三方许可证全文（nlohmann-json / stb / OpenCV / spdlog / fmt / GLFW / Dear ImGui / Lua / NFD / zlib / libpng / libjpeg-turbo / libwebp / libtiff / liblzma；清单见 NOTICE）
└── new_plugin.cmake        # 脚手架：拷模板/示例 + 替换占位符（SDK 线维护）
```

五类内容的区别：

| | 模板（templates/） | demo（demos/） | 示例库（examples/） | 脚本示例（scripts/） | 流水线模板（pipeline/templates/） |
| --- | --- | --- | --- | --- | --- |
| 定位 | 骨架：作者要改名字/配置/文案 | 早期"一句话 demo" | 成品：按类型参考、能直接跑 | **零编译** Lua 脚本插件成品 | 骨架：一条"宿主不知道"的流水线 |
| 占位符 | 有（`{{TARGET}}` 等） | 无，直接可编译 | 无，直接可编译 | 无，拷进宿主 `scripts/` 即生效 | 有（同一套占位符） |
| 目标名 / 插件 id | 由 `new_plugin.cmake` 生成 | 固定（`watermark` / `"demo.watermark"`） | 固定（如 `processor_mosaic` / `"example.processor_mosaic"`） | 固定（目录名 = 脚本 id，如 `example.timestamp_watermark`） | 由 `new_plugin.cmake` 生成 |
| 随 SDK 发布 | ✅ `<SDK>/templates/` | ✅ `<SDK>/demos/` | ✅ `<SDK>/examples/`（核心包） | ✅ `<SDK>/scripts/`（核心包） | ✅ 单独 zip 的 `<SDK>/pipeline/templates/` |
| metadata 特点 | 具名能力 + `requires` | 同左 | 覆盖 generic / processor / saver / capture / pipeline_host | `provides`（processor 脚本）或空（动作脚本）+ `config` / `i18n` | `role: pipeline_host` + `consumes`、`interfaces: []` |

> **简单需求先写 Lua**：只改像素或截图后做动作的插件优先用 `scripts/` 下的脚本示例
> （不需要编译器/SDK，改完拷进宿主 `<exe>/scripts/` 并 `script_host.reload` 即可）；
> 需要换采集/保存、做 UI、写流水线、第三方库、性能敏感时再用 templates/examples 的
> C++ 路线。判断表与脚本示例清单见 `document/PLUGIN_TYPES.md` §1。

## 2. 占位符

模板里的占位符在**文件内容**与**文件名**中都可以出现，由 `new_plugin.cmake` 统一替换：

| 占位符 | 含义 | 例 |
| --- | --- | --- |
| `{{TARGET}}` | CMake 目标名 / DLL 名（小写、下划线） | `acme_foo` |
| `{{PLUGIN_ID}}` | 全局唯一插件 id（`作者.名字`） | `acme.foo` |
| `{{PLUGIN_NAME}}` | 界面显示名（可以是中文） | `ACME Foo` |
| `{{PLUGIN_DESCRIPTION}}` | 一行说明（写进 metadata + 语言表） | `把截图画成油画效果` |
| `{{VERSION}}` | 插件语义化版本 | `1.0.0` |
| `{{OWNER}}` | 作者 / 组织（只用于注释与文档） | `ACME` |

不认识的多余占位符（`{{SOMETHING}}`）会被替换成空串，所以模板里可以写"可选占位符"。
**不要**在模板里留下没有替换却会被 C++ 编译的裸 `{{...}}`——那会变成非法标识符。

## 3. 生成一个插件工程

```bat
:: 1) 在"开发者命令提示"里准备 MSVC 环境（新终端执行一次）
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"

:: 2) 脚手架：拷贝模板 + 替换占位符（DEST 已存在且非空时加 -DFORCE=ON）
cmake -DTEMPLATE=generic ^
      -DDEST=D:\work\acme_foo ^
      -DPLUGIN_ID=acme.foo ^
      -DPLUGIN_NAME="ACME Foo" ^
      -DPLUGIN_DESCRIPTION="演示一个 Generic 插件" ^
      -DVERSION=1.0.0 ^
      -DOWNER=ACME ^
      -DTEMPLATES_DIR=D:\work\sdk\templates ^
      -P D:\work\sdk\tools\new_plugin.cmake

:: 3) configure + build（SDK 根用 -DSHOT_SDK_ROOT 指定）
cmake -S D:\work\acme_foo -B D:\work\acme_foo\build -G Ninja ^
      -DCMAKE_BUILD_TYPE=Release ^
      -DSHOT_SDK_ROOT=D:\work\sdk
cmake --build D:\work\acme_foo\build
```

可用模板：`generic` / `image_processor` / `image_saver` / `lib_provider`。
流水线插件用 Pipeline 叠加包里的 `pipeline_host` 模板（不在核心 SDK 的 `templates/`，
脚手架要加 `-DTEMPLATES_DIR=<SDK>/pipeline/templates`，见 `pipeline/README.md`）。

也可直接拷一个现成示例（`-DEXAMPLE` 与 `-DTEMPLATE` 二选一；示例没有占位符，原样复制）：

```bat
cmake -DEXAMPLE=action_archive -DDEST=D:\\work\\acme_archive ^
      -P D:\\work\\sdk\\tools\\new_plugin.cmake
```

可用示例名 = `examples/index.json` 里的 `name`；需求→类型→示例的对照表、示例能力矩阵
与 **DSH 自取示例的三段式流程**见 `document/PLUGIN_TYPES.md`（导出后 `docs/PLUGIN_TYPES.md`）。

产物（`shot_add_plugin()` 的默认布局）：

| 文件 | 路径 |
| --- | --- |
| 插件 DLL | `<build>/bin/plugins/<target>.dll` |
| 符号 | `<build>/pdb/plugins/<target>.pdb`（Debug 有，Release 默认不生成） |
| 导入库 | `<build>/lib/<target>.lib`（随剪枝删除，一般用不到） |

`ShotPlugin.cmake` 还会在链接后自动**校验 metadata 并贴到 DLL 尾部**，所以构建通过
= metadata 的 abi / interface id / requires 语法已经过校验。

### 3.1 Debug 构建

SDK 包同时带 `bin/debug` 与 `lib/debug`；Debug 必须**单独一个构建目录**（Ninja 是
单配置生成器）：

```bat
cmake -S D:\work\acme_foo -B D:\work\acme_foo\build-debug -G Ninja ^
      -DCMAKE_BUILD_TYPE=Debug -DSHOT_SDK_ROOT=D:\work\sdk
cmake --build D:\work\acme_foo\build-debug
```

不要用 `RelWithDebInfo` 混搭：OpenCV 叠加包按 Release/Debug 选库，混用会在链接期
报 `LNK2019 cv::debug_build_guard::...`。

### 3.2 Linux

当前发布的 SDK 包是 **win64**（`plugfoundry-sdk-<ver>-win64.zip`），Linux 版 SDK
尚未导出。模板的 CMakeLists 本身是跨平台的（不需要 vcpkg），拿到 Linux SDK 后
命令相同（GCC ≥ 13 / Clang ≥ 16，`-G Ninja`）：

```bash
cmake -S acme_foo -B acme_foo/build -G Ninja \
      -DCMAKE_BUILD_TYPE=Release -DSHOT_SDK_ROOT=<SDK 根>
cmake --build acme_foo/build
# 产物：acme_foo/build/bin/plugins/acme_foo.so
```

## 4. 手工改模板要改哪几处

不用脚手架、直接把模板目录拷走也行，但要保证下面四处**同名同值**（否则宿主会在
加载后给一条"metadata 与真实回答不一致"的警告）：

| 位置 | 要改什么 |
| --- | --- |
| `CMakeLists.txt` | `project()` 与 `shot_add_plugin()` 里的 `{{TARGET}}`；顺手检查 `if(PROJECT_NAME MATCHES "\\{\\{")` 那段可以删掉 |
| `metadata.json` | `id` / `name` / `version` / `description` / `interfaces` / `requires` / `provides` |
| `src/plugin_entry.cpp` | 静态描述 `kXxx` 里的 `id` / `name` / `version`（必须与 metadata 一致） |
| 业务源文件 | 配置项 key、语言表（`plugin.name` / `plugin.description` / `config.*`）、默认值 |

## 5. 自检（`--test-plugin`）

宿主支持"用真实加载路径检查一个插件然后退出"，不启动常驻宿主、不碰用户配置
（隔离数据目录在临时目录里）：

```bat
build\Windows\bin\PlugFoundry.exe --test-plugin D:\work\acme_foo\build\bin\plugins\acme_foo.dll ^
                                  --json-out D:\work\acme_foo\selfcheck.json
```

- 退出码：`0` = 全部检查通过；`1` = 至少一条 FAIL；`2` = 用法 / IO / 超时。
- 人类摘要最后一行是 `结果: PASS（exit 0）`；JSON 里有 `result` 与逐插件的 `checks[]`。
- 检查覆盖：metadata 可解析、ABI 可加载、能力与声明一致、配置项能读回、i18n 快照、
  列表贡献、一次 `capture.done` / `capture.failed` 事件试运行。
- **注意构建配置**：宿主是 Debug 时，插件最好也用 Debug 构建（Release 通常也能加载，
  但跨 CRT 分配有风险；自检输出的 abiComment 会把这条说明打出来）。

## 6. 安装到宿主

1. 关闭宿主；
2. 把 `<build>/bin/plugins/<target>.dll` 复制到宿主的插件目录
   （开发机是 `build\Windows\bin\plugins\`，发布包是 `bin\plugins\`）；
3. 重新启动宿主，插件会出现在设置页的插件列表里；
4. 配置项落盘在 `%LOCALAPPDATA%\PlugFoundry\config.json` 的 `<plugin-id>/<key>`。

不要把插件依赖的库 DLL 放进 `plugins/`：那个目录只放插件自己的动态库，基础依赖
属于宿主运行环境（详见 SDK `docs/PLATFORMS.md`）。

## 7. 一句话需求 → 该抄哪个

> **先看 Lua 脚本示例（`scripts/`，零编译）**：只改像素或截图后做动作的需求，直接拷
> 脚本目录进宿主 `<exe>/scripts/` 就能用，不需要编译环境；下表的 C++ 示例留给需要
> 换能力/UI/流水线/第三方库/性能敏感的场景。

| 一句话需求 | 起点（完整示例优先） | 用到的能力 / 数据 |
| --- | --- | --- |
| "每次截图后，在图片右下角加上拍摄时间水印。"（Lua） | `scripts/example.timestamp_watermark/` | processor 脚本；`host.time.*` + `img.drawRect/drawText` |
| "把截图的敏感区域打码/马赛克"（Lua） | `scripts/example.mosaic_sensitive/` | processor 脚本；`img.mosaic` |
| "截图保存后自动按日期归档"（Lua） | `scripts/example.archive_by_date/` | 动作脚本；`capture.done` + `host.fs.*` + `host.time.format` |
| "加一个托盘命令 / 全局热键触发截图"（Lua） | `scripts/example.tray_capture_action/` | 动作脚本；`host.lists.add`（托盘/热键）+ `host.emit` |
| "只订阅事件、加配置项、记录日志"（Lua） | `scripts/example.event_logger/` | 动作脚本；事件 + `metadata.config` + `metadata.i18n` |
| "每次截图后，在图片右下角加上拍摄时间水印。"（C++） | `demos/watermark/` | `shot.image_processor` + `shot.configurable`；内置 5x7 点阵字体 |
| "截图保存后自动按日期归档到「年-月-日」文件夹。"（C++） | `examples/action_archive/` | `shot.configurable` + 订阅 `capture.done` + 自己的 worker 线程 |
| "给截图加个滤镜 / 调亮度 / 打马赛克" | `examples/processor_mosaic/` | `shot.image_processor` + `shot.configurable` |
| "换个保存格式 / 目录 / 文件名规则" | `examples/saver_custom/` | `shot.image_saver` + `shot.configurable` + stb |
| "只订阅事件、加配置项、给托盘加命令" | `examples/action_tray_hotkey/` | `lists.add`（托盘/热键/CLI）+ `capture.done` |
| "替换抓屏 / 自定义采集" | `examples/capture_gdi/`（仅 Windows） | `shot.screen_capture` + GDI |
| "我这个插件只是把某个库带进进程" | `templates/lib_provider/` | `shot.lib_provider` + metadata `provides` |
| "新增一条流水线（录屏/连拍/OCR…），宿主零改动" | `examples/pipeline_lite/` 或 `pipeline/templates/pipeline_host/` | `shot.host.capabilities` broker + `role: pipeline_host` + `consumes` + 事件总线 + worker 线程 |

更多示例（屏幕采集、UI 提供者、OpenCV 叠加包）见 SDK `docs/AUTHORING.md`。

## 8. 验证现状（2026-11-14，Windows 开发机）

> **历史记录说明**：本节是 0.3.0 开发过程陆续做的验证记录；下文资产名统一按现行
> `plugfoundry-*` 书写，版本号保留当时的（记录中的 ABI 2.1 等是当时契约/模板的值，当前
> 契约为 ABI 2.2）。当前正式资产名与获取方式见 `skills/` 里的 sdk-acquire 与
> `examples/fetch.ps1|fetch.sh`（固定使用现行名，不回退旧资产名或旧环境变量）。文档同步
> 不等于 SDK zip 已重新打包；发布前重跑 `package_sdk`。

用 `dist/plugfoundry-sdk-0.1.0-win64.zip` 解压出的 SDK、MSVC 19.51 + CMake 4.4.0-rc1
+ Ninja 实测：

| 工程 | Release | Debug | `--test-plugin` |
| --- | --- | --- | --- |
| `templates/generic`（经脚手架生成 `acme_generic`） | ✅ exit 0 | —— | ✅ PASS |
| `templates/image_processor`（`acme_image_processor`） | ✅ exit 0 | —— | ✅ PASS |
| `templates/image_saver`（`acme_image_saver`） | ✅ exit 0 | —— | ✅ PASS |
| `templates/lib_provider`（`acme_lib_provider`） | ✅ exit 0 | —— | ✅ PASS |
| `demos/watermark` | ✅ exit 0 | ✅ exit 0 | ✅ PASS（15/15 插件检查） |
| `demos/archive` | ✅ exit 0 | ✅ exit 0 | ✅ PASS（真实归档了自检生成的截图） |

产物都在 `<build>/bin/plugins/*.dll`，metadata 已贴尾（构建日志里的
`AppendPluginMeta: 已贴元数据`）。

2026-11-17 追加 **Pipeline SDK 叠加包**验证（最终资产是
`dist/plugfoundry-pipeline-sdk-0.2.0-win64.zip`）：

- 解压核心包 `plugfoundry-sdk-0.2.0-win64.zip` + 把 pipeline zip 里的 `pipeline/`
  放进 SDK 根，用 `new_plugin.cmake -DTEMPLATE=pipeline_host
  -DTEMPLATES_DIR=<SDK>/pipeline/templates` 生成 `acme_pipeline`；
- MSVC 19.51 + CMake 4.4.0-rc1 + Ninja Release 构建 **exit 0**（`BUILD_OK`）；
- `ValidatePluginMeta` 通过（abi 2.1 / 1 个插件），metadata（`role: pipeline_host`、
  `consumes`、`requires: core>=0.2.0`）已贴到 DLL 尾部；产物
  `build/bin/plugins/acme_pipeline.dll` 127949 字节。
- 该次验证只覆盖离线编译（宿主二进制由 Lead 在集成阶段构建），`--test-plugin` 由
  Lead 在 0.2.0 宿主集成后统一跑。

2026-11-22 追加 **示例库（`examples/`）**验证（最终资产是本次重建的
`dist/plugfoundry-sdk-0.2.0-win64.zip`）：

- `export_sdk` / `package_sdk` exit 0；核心包 273 个文件，`examples/index.json` +
  6 个示例目录 + `fetch.ps1`（UTF-8+BOM+CRLF）/ `fetch.sh`（LF）都在 zip 里，
  `docs/PLUGIN_TYPES.md` 已导出；
- 用**解压出的 SDK zip**（不是仓库 `sdk/`）离线构建 `action_archive` /
  `processor_mosaic` / `pipeline_lite`：三工程 Release 构建 exit 0，产物
  `<build>/bin/plugins/<target>.dll`；
- 同一批 DLL 用 Release 宿主
  `build/Windows/bin/PlugFoundry.exe --test-plugin` 自检：三个都 exit 0
  （`result=pass`，`summary.fail=0`；action_archive 15 pass / processor_mosaic 20 pass /
  pipeline_lite 9 pass）；
- 其余三个示例（`action_tray_hotkey` / `saver_custom` / `capture_gdi`）也在同一份
  解压 SDK 上离线构建 + 自检通过（六个示例全部 `result=pass`，`fail=0`）；
- `<SDK>/tools/new_plugin.cmake -DEXAMPLE=saver_custom -DDEST=<目录>` 在解压出的
  SDK 上生成成功（自动探测 `<SDK>/../examples`）；
- `examples/fetch.ps1` / `fetch.sh` 的 release 与 repo 两条路径用本机镜像服务验证
  （同一份代码路径；`-Name`、`-Dest`、`-Source release|repo`、sha256 校验、tar 只抽
  目标目录、zip 回退都跑通）。真实 GitHub 上 v0.2.0 还没有 release 资产、main 分支
  也还不含示例库目录（示例是本次未提交改动），所以默认源当前会给出可行动的报错；
  维护者提交/发布后即可直接使用。

2026-11-23 追加 **Lua 脚本示例库（`scripts/`）**验证（与 `host.time.*` 脚本 API 同期）：

- `export_sdk` / `package_sdk` exit 0；核心 zip 含 `scripts/` 下 5 个脚本目录
  （`example.timestamp_watermark` / `mosaic_sensitive` / `tray_capture_action` /
  `archive_by_date` / `event_logger`），`examples/index.json` 新增
  `script_processor` / `script_action` 两类条目并指向 `scripts/<name>`；
- 真实宿主（Release，隔离数据目录）`--test-plugin <宿主>/plugins/script_host.dll`
  + `PLUGFOUNDRY_SCRIPTS_DIR=<scripts 根>`：5 个脚本全部 `enabled`，PASS；
- 真实截图 `--publish capture.request --expect capture.done`：日志出现
  `timestamp_watermark: process #1 2560x1600 ... text=2026-11-23 01:30:03` 与
  `mosaic_sensitive: process #1 ... rect=2140,1440 420x160`；图片右下角马赛克块内
  像素标准差 0.00（已打码）、水印条内检出白色文字像素 739 个（已画字）；
- 动作脚本：`--publish example.tray_capture_action.capture` 触发 `capture.done`；
  `example.archive_by_date` 在真实截图后把图片复制到 `<数据目录>/archive/2026-11-23/`
  （sha256 与源图一致）；手动事件能等到 `example.archive_by_date.archived`；
  `example.event_logger.ping` → `example.event_logger.pong`；
- `examples/fetch.ps1` / `fetch.sh` 的 release 与 repo 两条源、C++ + Lua 混合目标
  用本机镜像验证通过（`-Name example.timestamp_watermark`、`-Name all` 都正确落到
  `<Dest>/<name>` 并提示脚本不用编译）。

## 9. 已知限制

- **模板/ demo 只覆盖"核心包"能编译的东西**：`shot.screen_capture`、`shot.ui_provider`
  需要平台 API（GDI/Win32/GLFW…），不在核心 SDK 的模板范围内。
- **Linux SDK 尚未发布**（宿主支持 Linux，但 SDK 导出目前只有 win64）；详见
  `docs/PLATFORMS.md` 与 `docs/AUTHORING.md`。
- **`--test-plugin` 是编译期/加载期自检**：不做像素级断言（例如水印画得对不对），
  这类验证要真实截一张图看，或不启动宿主的离线单测。
- demo 的字体只有 ASCII 数字/字母与 `: - . / _ 空格`；中文水印需要换点阵表或接
  FreeType（不在 demo 范围）。
- `new_plugin.cmake` 不校验 metadata 的 abi：模板写错时由构建期
  `ValidatePluginMeta.cmake` 报错（这样脚手架不重复实现一遍规则）。

## 10. 维护检查清单

- [ ] 改了模板/ demo 的 CMakeLists 路径约定后，同步改本文件 §3 与各 README 的构建命令
- [ ] 改了占位符集合后，同步改 `new_plugin.cmake` 与本文件 §2
- [ ] 新增模板/ demo / 示例后，同步改本文件 §1、§7、`examples/index.json`、
      `document/PLUGIN_TYPES.md` 与 `cmake/export_sdk.cmake` 的导出/打包门禁
- [ ] 新增/改名 `scripts/` 下的脚本示例后，同步改本文件 §1、§7、`examples/index.json`
      （`type` 用 `script_processor` / `script_action`，`path` 指 `scripts/<name>`）、
      `document/PLUGIN_TYPES.md` 的脚本清单、`examples/fetch.ps1|fetch.sh`（脚本名自动
      从 `scripts/` 同级目录发现，一般不用改代码）与 `cmake/package_sdk.cmake` 的
      scripts 门禁（≥4 个、每个有 metadata.json + main.lua）
- [ ] 改脚本相关文档后重跑 `bash tools/verify/build.sh --target export_sdk` 与
      `--target package_sdk`，确认核心 zip 里有 `scripts/` 与 docs（见 §8）
- [ ] 改了 `pipeline/` 后，同步改 `document/README_SDK.md` §6.5、`document/SDK_DOCS.md`
      映射表与 `cmake/package_sdk.cmake` 的 Pipeline 门禁，并重跑 `package_sdk` 验证第三个 zip
- [ ] 每次改完至少用 SDK zip 跑一次 §8 的六工程编译 + 两个 demo 自检 + pipeline 模板离线编译
- [ ] 改了契约/能力/只改文档时：不要声称尚未重新打包的 SDK zip 已包含新 ABI；发布前重跑
      `export_sdk` / `package_sdk`，并把内嵌 `skills/` 与 `dsh-plugin-plugfoundry-dev/` 的副本保持逐字节一致
- [ ] 未完成项写成代码里的 `// TODO:`，不要写在本文件
