# 更新日志

## 未发布 — 2026-12-20（`shot.image_pipeline::finalize` 增加 `options_json`，支持跳过处理器）

> 仍在 **0.3.0 / ABI 2.2** 内修订尚未随发布冻结的新接口：不新增 `finalize_ex`、不改结构体
> 布局/大小（仍 16 字节）、不提高 `SHOT_ABI_MINOR`、不改宿主代码；`capture.pipeline` 与
> 调用方（`long_capture` 及未来标注等来源）按下文新签名一起重建。

### 行为

- `ShotImagePipelineV1::finalize` 改为：
  `finalize(self, ShotImage* image, const char* options_json, char* path, uint32_t path_size, uint32_t* processors)`。
  `options_json` 为可 NULL 的 UTF-8 JSON 对象，**按次决定**是否运行处理器——不再为每加一个
  选项改 ABI 结构/升 minor；释放后不保留字符串指针（入队前解析，只把 bool 存进同步任务）。
- schema v1：`NULL`、空串、纯 ASCII 空白、`{}`、`{"skip_processors":false}` = 默认（跑全部
  `shot.image_processor`）；`{"skip_processors":true}` = **完全不枚举、不调用任何处理器**，
  `processors` 写回与 `capture.done.processors` 均为 `0`，像素不被处理器改写，也不产生处理器
  失败 WARN。其余流程不变：同一 worker 串行、仍调用第一个 `shot.image_saver`（目录/格式/
  质量/文件名服从其配置）、仍只发一条 `capture.done` 或 `capture.failed {stage:"save"}`；
  返回码仍 `0/1/2/3`，跳过不改变保存/失败/取消/不可用语义。
- **严格校验**：输入必须是 NUL 结尾、长度（不含 NUL）≤ **4096 字节**的 JSON 对象；仅允许
  key `skip_processors` 且值必须为 JSON boolean；未知 key、非对象、非 boolean、非法 JSON、
  BOM 前缀、尾随垃圾、超长一律返回 `1`（不入队、不执行、不发 `capture.*` 事件），并记一条
  只含固定原因（不回显输入）的 WARN——不静默忽略未知/错误选项，避免旧提供者悄悄跳过失败。
  同名重复 key 未单独拒绝，按 nlohmann-json 后者覆盖前者。
- `long_capture` 调用改传 `nullptr`（默认全部处理器），生产行为与上一提交一致；
  `capture.pipeline` 公共 `finalizeImage(..., bool skipProcessors)`：普通 `capture.request`
  恒传 `false`，仅同步入口按选项传值。`document/ABI_POLICY.md` §4.4 与相关 README、
  `CAPTURE/PIPELINE/README_SDK/AUTHORING/PLATFORMS`、SDK 文档、skills、根 README/AGENTS
  已同步（`PLUGIN_TEST.md` 无需改；`long_capture` 未来可按来源传 JSON 选项；标注等直接
  保存来源可传 skip）。

### 验证（本机）

- `bash tools/verify/build.sh --clean-first` 全量构建 **exit 0**；全部 15 个插件
  `--test-plugin` **PASS / fail 0 / warn 0**；WSL Ubuntu 24.04 默认配置增量构建 **exit 0**。
- 真实长截图默认回归（`long_capture` 传 NULL）：隔离宿主选窗 + Enter 保存，`image_saver`
  配置 JPEG/自定义目录/文件名 → `long_e2e_20261220_001628.jpg` 62,057 字节、`FF D8 FF E0`、
  `processors=2`、`capture.done` 正常；普通路径 `smoke_capture.ps1` **8/8**、
  `e2e_hotkey_capture.ps1` **6/6**。
- 临时调用方探针（放 `build/verify`、运行后已从宿主 plugins 移除，不入库）经
  `shot.host.capabilities` 取得 `capture.pipeline`（count=1、get=0）并真机调用新签名：
  - `NULL`、`{}`、空串、纯空白、`{"skip_processors":false}`：**6 次有效保存**全部 rc=0；
    默认/空对象/false/空串/空白的 5 次 `processors=2`，输出像素被 invert+grayscale 处理为
    `(233,233,233)`；`{"skip_processors":true}`（带首尾空白）rc=0、`processors=0`，输出像素
    保持原始 `(30,20,10)`（证明处理器未运行、像素未被改写且仍由 `image_saver` 落盘）；
  - 8 种非法输入（数值/字符串类型、未知 key、尾随垃圾、非对象、残缺 JSON、UTF-8 BOM、超
    4096 字节）全部 rc=1、`processors=0`、`path` 为空、无文件、无 `capture.done/failed`、
    日志各一条原因 WARN；有效案例共产生 6 条 `capture.done`（notify/clipboard 收到）、
    0 条 `capture.failed`，全部以 `image_saver` 的 PNG 配置/独立目录/文件名模板保存。
- 未重打 SDK/发布包（旧 `sdk/` 仍非当前文档/契约）；未做并发压力测试。

## 未发布 — 2026-12-19（ABI 2.2：`shot.image_pipeline` 与长截图接入统一流水线）

> 版本仍为 **0.3.0**；纯追加 ABI 2.2（`SHOT_ABI_MINOR` 1→2），不改已有结构体、宿主服务或
> 普通 `capture.request` 负载。本轮同步了宿主自检的已知接口表，宿主二进制按正式契约版本重建。

### 新增 / 行为

- **追加能力 `shot.image_pipeline`**（`include/plugin_api/image_pipeline.h`，`ShotImagePipelineV1`）：
  - 由 `plugins/capture_pipeline` 提供（metadata `interfaces` 增加该 id，`query_interface` 返回
    静态能力表）；`finalize(self, ShotImage* image, char* path, uint32_t path_size,
    uint32_t* processors)` 同步接收一张**已合成、已就绪的 BGRA8** 图像，不经过
    `screen_capture`、不做裁剪。
  - 同一 pipeline worker 串行执行全部 `shot.image_processor`（单个失败只 WARN 继续）→
    第一个 `shot.image_saver`（`directory=NULL, basename=NULL`，完全服从保存插件自己的目录/
    格式/质量/文件名配置）→ 发布 `capture.done {path,width,height,processors}` 或
    `capture.failed {stage:"save",reason:<本地化>}`。
  - 返回码：`0` 成功（已发 `capture.done`）；`1` 参数非法（不入队/不发事件）；`2` 流水线
    不可用、worker 未运行/正在停止/排队被取消（不执行/不发事件）；`3` 保存阶段失败（已发
    `capture.failed`）。处理器失败不算整体失败；保存器成功但空路径沿用 WARN+仍成功。
  - 线程/队列：同步任务与普通 `capture.request` 共用同一 worker 和公共末端（抽取
    `finalizeImage`），处理器/保存器同一实例不会并发调用；同步任务不占普通请求上限 4、
    不因队列满被丢弃；调用方必须保持图像内存在返回前有效，pipeline 不保留指针。`stop()`
    拒绝新提交、取消未执行的同步任务并唤醒为返回 2、在途同步任务走完后 join，再等活跃
    `finalize` 调用退出。日志前缀 `image_pipeline` 记录提交/开始/完成与处理器数。
  - ABI：`SHOT_IFACE_IMAGE_PIPELINE` 加入 `interfaces.h`，`plugin_api.h` 汇总头纳入新子头，
    `abi_layout.h` 增加 `sizeof(ShotImagePipelineV1)==16` / `offsetof(finalize)==8` 断言；
    `SHOT_ABI_MINOR=2`；`document/ABI_POLICY.md` 登记。宿主运行逻辑不需要认识该接口（broker
    只传表），但 `src/pluginTest/pluginTestChecks.cpp` 的 `isKnownInterface` 增加新 id，避免
    `--test-plugin` 对合法 metadata 报 WARN。
- **长截图最终保存交给统一 pipeline**（`plugins/long_capture`）：
  - 会话结束把内部 RGBA8 画布转为连续 BGRA8 `ShotImage`，经 `shot.host.capabilities` 每次
    实时取第一个 `shot.image_pipeline` 提供者并同步调用 `finalize`（会话线程，不阻塞宿主
    main）；成功路径取回写路径供 HUD/托盘/日志显示，失败按返回码显示本地化文案；
  - **删除 `long_image_saver.cpp/.h`、stb/ole32 依赖、固定 PNG 编码、`shot_long_*.png`
    文件名、`image_saver.main/directory` 读取与自有 `capture.done` 发布**；最终目录/格式/
    质量/文件名由 `image_saver` 配置决定，所有 `image_processor` 作用于长图一次，事件只由
    pipeline 发一条，`capture.done.processors` 为真实成功处理器数；
  - metadata 增加 `consumes: ["shot.image_pipeline"]`；`capture.pipeline` 未加载/被禁用时
    保存失败“截图流水线不可用，无法保存长图”（新增中/英 i18n key），不落盘、不静默回退；
  - 每帧仍由 `long_capture` 自带 GDI 采集在内存中连续抓帧与拼接，不经过 pipeline，也不
    每帧落盘/发事件；`region_selector` 选区握手、HUD 与主题色逻辑不变。

### 验证（本机）

- `bash tools/verify/build.sh --clean-first` 全量重建 **exit 0**（ABI 2.2、7 个已知能力、
  15 个 Windows 插件产物）；随后增加自检已知接口修正后增量构建 exit 0。
- 全部 15 个插件 `--test-plugin` **PASS**（fail 0；`capture.pipeline` 为 12 pass / 0 fail /
  3 skip / **0 warn**，`declaredInterfaces=["shot.image_pipeline"]`、Generic 加载）。
- 普通截图路径回归：`smoke_capture.ps1` **8/8**（`capture.done` 正常，processors=1）、
  `e2e_hotkey_capture.ps1` **6/6**、`smoke_region_window.ps1` **11/11**。
- 真实宿主隔离数据目录长截图保存探针（`capture.pipeline` 启用）：
  - 配置 `image_saver.main/format=format.jpeg`、独立输出目录、`filename=long_e2e_%Y%m%d_%H%M%S`；
    真实 `long_capture` 会话选窗 (882x591)，Enter 保存：日志
    `[capture.pipeline] 已保存 ...\long_e2e_20261219_232409.jpg（882x591，2 个处理器生效）`、
    `[long_capture] 截图流水线保存成功...（2 个处理器生效，提供者 capture.pipeline）`；
    文件 61,812 字节、魔数 `FF D8 FF E0`（JPEG），`clipboard` / `notify` 各收到一次
    `capture.done`；图像为经 invert+grayscale 处理后的灰度反色画面（两处理器确实生效）；
    HUD 显示保存 2 秒后退出；
  - 失败路径：隔离配置禁用 `capture.pipeline` 后再保存，日志
    `保存失败：没有可用的 shot.image_pipeline 提供者（count=0），请启用 capture.pipeline` /
    `会话失败：截图流水线不可用，无法保存长图`，输出目录无文件。
  - 保存阶段失败路径：隔离配置禁用 `image_saver.main` 后再保存，pipeline 发布
    `capture.failed（没有可用的图像保存插件）`，`finalize` 返回 3，`long_capture` 报
    “保存失败（详见日志）”，输出目录无文件。
- WSL Ubuntu 24.04 默认 Linux 配置（`SHOT_ENABLE_OPENCV=OFF`）重新 configure + 增量构建
  **exit 0**（`capture.pipeline` 等跨平台目标与宿主自检编译通过，已知能力 7 个）。
- 未重打 SDK zip / 发布包；未做多调用并发压测（stop 并发行为按代码与静态编译验证）。

### 文档

- 同步 `document/ABI_POLICY.md`（§4.4 完整语义/返回码/线程/生命周期与布局）、
  `document/CAPTURE.md`、`document/PIPELINE.md`、`document/PLATFORMS.md`、
  `document/PLUGIN_TEST.md`、`document/README_SDK.md`、`document/AUTHORING.md`、
  `tools/plugin_sdk/**/*.md`、两套 `skills/plugfoundry-dev` 副本、插件 README、
  根 README/README.en、`AGENTS.md`、本条目。文档按源码同步；`sdk/` 旧生成物仍是 ABI 2.1，
  发布前需重跑 `export_sdk`/`package_sdk`。

## 未发布 — 2026-12-19（主题色接入长截图 HUD 与设置页强调色）

> 版本仍为 **0.3.0**；本次不新增 ABI/宿主服务，只在第一方插件内补齐 `core/theme_color` 的使用。

### 新增 / 行为

- **长截图 HUD 跟随主题色**（`plugins/long_capture`）：
  - 会话在创建 HUD 与外框前只读取、解析一次 `core/theme_color`（缺失/非法回退 `#4C9AFF`），
    同一个 `0xRRGGBB` 用于选区外框、HUD 缩略图边框与「保存」按钮底色；
  - 「保存」按钮文字按背景 WCAG 相对亮度选黑/白（`#34C759` / `#FF9F0A` 等亮色自动用黑字），
    避免亮色主题上白字不可读；取消按钮、告警/状态文字、背景/面板等语义或中性色保持固定；
  - `Hud::start` 接口增加颜色参数，调用点/实现/README 已同步。
- **设置页交互强调色跟随主题色**（`plugins/settings_ui`）：
  - 主线程在 `start()` 与事件总线回调读取 `core/theme_color` 写入加锁快照，UI 线程只消费
    快照（不在 UI 线程直接读无锁的 `core::Config`）；`settings.open`、`lists.updated`、
    `config.applied` 等到达后刷新，点「应用」被宿主接受后强调色即时切换；
  - 调色板只改交互角色：勾选、滑块、输入光标/链接、页签选中/悬停、按钮、表头、选择态；
    指示色用主题原色（暗色自动提亮到 ≥4.5:1），交互表面用深色中性底薄染主题色并保证
    白色正文 ≥5:1；亮色预设/纯白/纯黑与任意 `#RRGGBB` 均保持可读；
  - 背景、普通文字与 `kToneSuccess`/`kToneWarning`/`kToneError` 语义状态色未改；DPI 变化
    从 `baseStyle` 重建样式后重放强调色；取消修改或未应用只改本地缓冲，不影响已生效颜色；
  - 更新 `plugins/settings_ui/README.md` 与 `plugins/long_capture/README.md`。

### 验证（本机）

- `bash tools/verify/build.sh --clean-first` 全量重建 **exit 0**；全部 15 个插件产物
  `--test-plugin` **PASS**（fail 0）。
- `smoke_settings.ps1` **8/8**、`smoke_settings_i18n.ps1` **13/13**（Windows PowerShell 5.1）。
- `smoke_region_window.ps1` 改为使用**非默认预设 `#BF5AF2`** 做像素抽检：**11/11** 通过
  （悬停吸附/单击截窗口/拖动选区/主题色边框与折角）。
- 真实宿主隔离配置（`#BF5AF2`）截图验收：
  - 设置页日志 `settings_ui：主题强调色 #BF5AF2`，截图
    `build/verify/theme_settings_purple.png` 中选中页签下划线、表头/勾选与预设色块选中态
    均为紫色，白字可读；`build/verify/theme_settings_iso` 为隔离数据目录；
  - 长截图真实会话日志 `HUD 位置…` / `HUD 已显示` / `选区边框…颜色 #BF5AF2`，
    截图 `build/verify/theme_long_hud_purple.png` 中选区外框、HUD 缩略图边框、保存按钮
    为紫色，「保存」为黑字、「取消」保持深灰底白字；会话以 Esc 取消，未落盘。

### 文档同步

- `README.md`、`README.en.md` 更新主题色适用界面；`document/SETTINGS.md` 更新 `theme_color`
  说明；`tools/verify/README.md`、`AGENTS.md` 同步区域冒烟的非默认主题色；
  `plugins/long_capture/README.md`、`plugins/settings_ui/README.md` 由实现轮同步。

## 清理轮 — 2026-12-19（P0 文档/死代码清理与 M-01..M-05 迁移层删除）

> 用户确认当前**没有真实用户、无迁移成本**并明确授权删除旧兼容迁移层。本轮不新增功能、
> 不改 ABI（仍 2.1）、版本仍 0.3.0、未重新打包 `dist/`。以下清理是一次性不兼容简化：
> 旧数据/旧键/旧裸值不再迁移、不再回退、不再读取。

### 删除的迁移兼容

- **M-01 旧数据目录与旧环境变量回退**：
  - 宿主 `src/host/base.cpp` / `include/host/base.h`：删除 `plugin-shot` / `.plugin-shot` 旧目录、
    `PLUGIN_SHOT_DATA_DIR` 回退、数据目录整体改名/复制迁移函数与 `dataPathNotice*` 提示；
    只认 `PLUGFOUNDRY_DATA_DIR` 与 `%LOCALAPPDATA%\PlugFoundry` / `~/.PlugFoundry`。
  - `plugins/script_host/src/script_paths.cpp`：删除 `PLUGIN_SHOT_SCRIPTS_DIR` /
    `PLUGIN_SHOT_DATA_DIR` 与旧 `.plugin-shot` 目录回退；只认 `PLUGFOUNDRY_SCRIPTS_DIR` /
    `PLUGFOUNDRY_DATA_DIR` 与现行默认布局。
  - `plugins/translator/src/pack_dirs.cpp`：删除 `legacyUserDirectory()` 与旧
    `plugin-shot/langs` 回退；用户语言包目录只扫当前 `%LOCALAPPDATA%\PlugFoundry\langs` /
    `~/.PlugFoundry/langs`（`pack_dirs` 配置覆盖/官方目录/priority 语义不变）。
- **M-02 删除 `config.schema` 1→2 迁移**：`src/host/setDefaultConfig.cpp` 不再读写 schema、
  不再迁移已有 `plugins.disabled`；`setifno` 仍只在键缺失时写入默认
  `["example.invert","example.grayscale","long_capture.main"]`（长截图仍默认禁用；已有键原样
  保留，不再自动补入 `long_capture.main`）。
- **M-03 删除旧热键配置键迁移**：`hotkey.main/{capture,region,settings}_hotkey` 到条目 id 的
  复制、`long_capture.main/hotkey` 到 `hotkey.main/start` 的复制全部删除；只认
  `hotkey.main/<条目 id>`（如 `capture` / `region` / `settings` / `start`）。同步
  `tools/verify/e2e_clipboard.ps1`、`e2e_hotkey_capture.ps1` 只读写新键。
- **M-04 删除裸 ENUM 旧值兼容**（只接受带命名空间的现行值；裸旧值被 set_config 返回 -1 并
  保留原值）：
  - `screen_capture.main/source` 仅 `source.monitor` / `source.window`；
  - `image_saver.main/format` 仅 `format.png` / `format.jpeg`；
  - `example.grayscale/mode` 仅 `mode.luma` / `mode.average`；
  - `long_capture.main/algorithm` 仅 `algorithm.hash` / `algorithm.correlate` / `algorithm.phase`；
    **保留 `auto` 与 `algorithm.auto` 预留值语义**（非旧别名，解析仍回落到 correlate；
    `stitch_estimator.cpp` 未删）；
  - SDK 内 `templates/image_saver`、`examples/action_archive`、`demos/archive` 删除裸
    `jpeg/jpg/bmp`、`copy` 旧值接受分支；未识别的 format 仍按原逻辑回退 PNG，未知 mode 仍
    按原逻辑回退 Move；`demos/archive` 目录保留。
- **M-05 删除 SDK fetch 旧回退**：`tools/plugin_sdk/examples/fetch.ps1` 与 `fetch.sh` 只认
  `PLUGFOUNDRY_FETCH_RELEASE_BASE` / `PLUGFOUNDRY_FETCH_CODELOAD_BASE`，只下载
  `plugfoundry-sdk-<版本>-win64.zip`（及 `.sha256`）；删除 `PLUGIN_SHOT_FETCH_*` 与旧
  `plugin-shot-sdk-*` 资产名回退，失败时直接报错并提示 `-Source repo` / 手动复制示例目录。
  两套技能副本同步为同一规则。

### P0 零运行行为清理

- `tools/verify/common.ps1`：删除无调用的 `Get-PrimaryScreenSize` / `Find-Window` /
  `Find-WindowByTitles`；把 `smoke_cursor_capture.ps1` 的健壮 `Set-ConfigValue`（单元素数组、
  缺文件/坏 JSON、保留其它项、UTF-8 无 BOM）合并为 `common.ps1` 唯一实现。
- 死代码：删除 `HostRescanController::monitoring()`、`I18n::findLanguage(std::string_view)`
  声明/定义与 SDK generic 模板无引用常量 `kTrayLabel`。
- 构建残骸：删除 `CMakeLists.txt` 的 `USE_MIXED_LINKING` / `static-dynamic-ffmpeg` 分支与
  `include/host/version.h.in` 的 `#cmakedefine USE_MIXED_LINKING`。
- `.github/workflows/cmake.yml`：版本读取不再静默回退 `0.1.0`，改为从 CMakeLists 的
  `project(... VERSION ...)` 解析变量/注释/引号，缺失或非法直接失败；清理过期 workflow 注释。
- IDE/忽略：`.vscode/setting.json` 纠正为 `settings.json`；`c_cpp_properties.json` 去掉写死的
  旧 VS2022 编译器路径；`launch.json` 清理 CodeLLDB 冲突字段；`tasks.json` 把
  `-DENABLE_KILL_RUNNING=OFF` 移到 configure 任务；删除已被 `CMakePresets.json` 取代的
  `CMakeSettings.json`；`.gitignore` 删除重复 `build/`。
- 验证脚本：`smoke_region_window.ps1` 在 `Backup-Config` 后设置 `core/theme_color=#4C9AFF`
  （与断言一致，避免真实配置是绿色时误失败）；`smoke_settings_i18n.ps1` 补 UTF-8 BOM
  （Windows PowerShell 5.1 可直接运行）。

### 文档、SDK 与语言包

- 清理过时 i18n/热键示例键（`config.capture_hotkey.label` 等），文档统一使用现行
  `config.<id>.label` key。
- `files/lang/zh-TW.json` 删除退休 core 键（`capture.request`、`region.capture`、
  `plugin.error.required_by`、`capture.error.host_shutting_down`），补齐
  `capture.pipeline` / `script.host` / `auto_update.main` / `settings_ui.main` 更新区块及
  notify 动态开关文案；当前 **18 个 owner / 418 条**，与各内置插件语言表 key 集对齐。
- SDK 文档去掉硬编码 `D:\src\cmake...` 本机路径、过期“13 个内置插件”数法与不完整许可证摘要
  （列明随包 15 份）；`README*.md` / `PLATFORMS.md` 区分历史 CI run 与当前待复跑状态，不把历史
  结果写成现状保证；`BUILD_LINUX.md` 统一默认 12 个 `.so`（显式 OpenCV 时 14 个）与
  Windows-only `export_sdk`/`package_sdk` 范围。
- 全部文档同步为迁移层删除后的语义；`skills/plugfoundry-dev/**` 与
  `dsh-plugin-plugfoundry-dev/skills/plugfoundry-dev/**` 9 个文件保持逐字节一致。

### 验证（清理轮本机）

- `bash tools/verify/build.sh --clean-first` 全量重建 **exit 0**（Windows Release；含清理后的
  CMake/工作流配置）。之后 `bash tools/verify/build.sh` **exit 0**。
- WSL Ubuntu 24.04 默认 Linux 配置（`SHOT_ENABLE_OPENCV=OFF`）清理后重新 configure + 增量构建
  **exit 0**（改动过的宿主/插件源重新编译；`build/Linux` 现有目录里上次 OpenCV 配置留下的
  `opencv_provider.so` / `example_processor.so` 属历史未清产物，不计入默认 12 个产物口径）。
- 全部 15 个 Windows 插件产物 `--test-plugin` **PASS**：pass 10–34 / fail 0 / skip 2–6 / warn 0
  （auto_update、notify、settings_ui 分别为 18/19/10 通过）。
- 真机冒烟/ e2e：`smoke_settings.ps1` **8/8**、`smoke_capture.ps1` **8/8**、
  `smoke_plugin_test.ps1` **6/6**（PowerShell 5.1）、`smoke_settings_i18n.ps1` **13/13**
  （PowerShell 5.1）、`smoke_cursor_capture.ps1` **13/13**、`smoke_region_window.ps1`
  **11/11**、`e2e_hotkey_capture.ps1` **6/6**、`e2e_clipboard.ps1` **5/5**、
  `smoke_i18n_translator.ps1` **20/20**（PowerShell 5.1）。
- 真实宿主隔离行为探针：
  - 空配置启动后 `plugins.disabled=["example.grayscale","example.invert","long_capture.main"]`、
    无 `config.schema`；
  - 旧热键键（`capture_hotkey` / `long_capture.main/hotkey`）不生效，注册回落默认
    `Ctrl+Alt+S` / `Ctrl+Alt+L`；新键 `hotkey.main/capture`、`hotkey.main/start` 生效
    （`Ctrl+Alt+F9` / `Ctrl+Alt+F10`）；
  - 经宿主 `lists.update` 实测 20 项：裸 `monitor/window/png/jpeg/luma/average/hash/correlate/phase`
    全部拒绝，命名空间新值全部接受，`auto` / `algorithm.auto` 仍接受；
  - `fetch.ps1` 只请求新环境变量基址与新资产名，旧 `PLUGIN_SHOT_FETCH_*` 被忽略，失败信息含
    `-Source repo` 提示；`fetch.sh` `bash -n` 通过；
  - `zh-TW.json` JSON 合法且 18 owner / 418 key；两套 skill 9 文件一致。
- 本轮没有重新运行真实 GitHub Actions；CI 文档状态来自审计/现有 run 记录，workflow 改动用
  PyYAML 解析与 PowerShell 5.1/7 提取步骤测试覆盖（当前版本解析为 `0.3.0`，6 类错误输入均报错）。

## 未发布 — 2026-12-19（Windows 自动更新 / 通用通知动态开关 / 设置页软件更新）

> 版本号仍为 **0.3.0**（本轮未改 CMake 版本、未打新发布包）；以下为本轮新增与明确的不兼容变更。

### 新增

- **Windows 自动更新插件 `plugins/auto_update/`**（id `auto_update.main`，Generic，仅 Windows；Windows 新插件工程导致插件工程数 15 → 16）：
  - 更新源默认 `https://alist.1class.top/PlugFoundry`，通过 Alist/OpenList API
    `POST /api/fs/list` + `POST /api/fs/get` 取 `raw_url`；选高于当前宿主版本的最高严格
    semver 版本目录，优先解析 `update.json`（`schema/version/published_at/notes/assets.win64
    {url,size,sha256}`），回退 zip + `.sha256`；默认 HTTPS（逐跳禁止降级），仅测试环境变量
    `PLUGFOUNDRY_UPDATE_FEED` 指向 loopback HTTP 时放宽；
  - 下载支持 `.part` Range 续传、200/206/416 处理、200 MiB 上限、SHA-256 校验；ZIP 用
    **vcpkg `miniz`** 解码/CRC 校验、`picosha2` 做 SHA-256、`libcurl`（系统 schannel）发
    HTTP/HTTPS；全部静态链入，`bin/` 根目录仍零第三方 DLL。严格解包校验路径穿越/绝对路径/
    符号链接/大小写重复/保留设备名/加密条目/单文件与总大小/条目数上限，兼容打包脚本生成的
    `PlugFoundry-<ver>-win64/` 单顶层目录，暂存到 `<data>/updates/<版本>/stage`；
  - 默认策略：`auto_check=1`（启动 30 秒后检查、此后每 24 小时）、`auto_download=1`、`auto_install_on_exit=0`；
    默认安装始终需用户点击托盘或设置页「重启并安装更新」（`update.action`），不做自动提权/UAC；
  - 独立助手 `PlugFoundryUpdater.exe`（目标 `PlugFoundryUpdater`）：插件复制助手到 `%TEMP%`、
    写 `plan.json` 启动并发布 `app.quit`；助手等待父进程退出（120s 上限）后预检 → 备份 →
    逐文件增量覆盖（保留用户额外文件）→ 失败逆序回滚 → 可选重启；结果写 `result.json`/
    `updater.log`/`backups/`，下次启动插件消费结果并只通知一次失败；
  - 贡献列表 `update_status_list`（单条 `id:"status"` 快照：`state/current_version/latest_version/
    last_checked_at/action` 等，见 `document/LISTS.md` §5.11）、`notify_type_list` 三个类型
    （`update.available/ready/failed`，6 个 `notify.auto_update.*` 文案以 `target:"notify.main"`
    贡献）、托盘固定「检查更新」与动态「下载更新/重启并安装更新」、CLI 别名 `--update-check`；
  - 事件 `update.check` / `update.action` / `update.checked` / `update.failed`；后台自动检查失败
    不弹通知，只更新状态/日志；手动检查失败、下载/校验/安装失败通知；
  - `tools/package/make_host_package.ps1` 强制要求并打包 `PlugFoundryUpdater.exe`，默认同时生成
    `update.json`（`assets.win64.url/size/sha256` 与 zip 一致）；`-Notes` 可写发布说明。
  - vcpkg 依赖新增 `curl`、`miniz`、`picosha2`（使用 vcpkg 实现，不手写 ZIP/哈希/HTTP 底层）。
- **设置页「软件更新」只读状态区**（`plugins/settings_ui/src/settings_update.cpp`）：
  「常规」页顶部显示当前版本、上次检查本地时间、状态/进度/错误与按状态显示的「检查更新 /
  下载更新 / 重启并安装更新」按钮；按钮只发布空负载事件 `update.check` / `update.action`，
  不碰其它配置的未应用编辑；列表坏/空时整块安静隐藏；`lists.changed(update_status_list)`
  只刷新状态区。见 `document/SETTINGS.md` §6.3。
- **通用通知与按类型动态开关**（`plugins/notify/`）：
  - 新增 `notify.request` 瞬态事件（`{owner,id,title,body}`）与 `notify_type_list` 类型注册表
    （贡献方 `lists.add`，owner 由宿主注入）；每个外部类型自动生成一个独立 BOOL 开关
    （config id `<owner>/<id>`，存盘 `notify.main/<owner>/<id>`），label/tooltip 原样取注册项
    并按 `display("notify.main", ...)` 解析；新类型首次出现读取已存值，读不到用
    `default_enabled`；
  - 静态配置改为 `enabled` / `sound` / `capture_title` / `capture_click_action`（ENUM 候选
    `click.open_image` / `click.open_folder`），内建动态开关 `capture.success` / `capture.failed`；
    截屏 `capture.done` / `capture.failed` 生产者不改，由 notify 保留桥接并走统一开关；
  - 类型描述符变化后 notify 发空 `lists.update` 请求宿主重建 `config_list`，贡献方被禁用/
    卸载时宿主清条目、对应动态开关自动消失；总开关/类型开关都开才显示；通用通知无点击动作。
- 官方 `files/lang/zh-TW.json` 的 `notify.main` 小节同步到新键名（`docs/I18N.md` 补充
  `target:"notify.main"` 的注册方 i18n 约定）。

### 变更 / 不兼容（已按最终方案全量删除旧键）

- `plugins/notify` **删除**旧配置 `show_on_success` / `show_on_error` / `title` / `click_action`
  与旧 ENUM 值 `open_image` / `open_folder`，不提供迁移兼容（老 `config.json` 里的旧键被忽略）；
  设置页、README、`document/LISTS.md`、`document/EVENT_BUS.md`、`document/SETTINGS.md`、
  `document/I18N.md`、`document/PLATFORMS.md`、中英文根 README、`AGENTS.md`、托盘 README 已同步。
- `plugins/settings_ui`：窗口图标仍与托盘同源（`tray.main/icon` → 宿主 `IDI_ICON1` → 默认），
  本轮新增更新状态区与 21 个中英文 key（zh-CN/en-US 对齐）。
- 宿主/ABI 不变（仍 ABI 2.1，未新增结构体/服务）；所有新数据形状均为 list id + JSON schema。

### 验证（本轮本机）

- `bash tools/verify/build.sh --clean-first` 全量重建 exit 0（Windows Release）；
  `build/Windows/bin/PlugFoundryUpdater.exe` 与全部插件产物就位，根目录无第三方 DLL；
  **注意**：改 `settings_panel_impl.h` 后增量 Ninja 因 `#deps 0` 未重编旧 TU，曾导致
  `--settings` 访问违例（0xC0000005），全量 `--clean-first` 后恢复；细节记入 AGENTS §7 第 18 条。
- 插件自检 `--test-plugin` 结果均为 PASS：`auto_update` 18 通过 / 0 失败 / 3 跳过 / 0 警告，
  `notify` 19 通过 / 0 失败 / 5 跳过 / 0 警告，`settings_ui` 10 通过 / 0 失败 / 5 跳过 / 0 警告。
- `smoke_settings.ps1` **8/8**（含新版设置页与更新区块渲染截图）、`smoke_capture.ps1` **8/8**、
  `smoke_plugin_test.ps1` **6/6**（仅 example_processor）、`smoke_settings_i18n.ps1` **13/13**
  （PowerShell 7 运行；英文/中文设置页与托盘标签）。
- 真实更新源：`--update-check` 输出 `{"current":"0.3.0","latest":"","status":"up_to_date"}` 且退出 0；
  开发期插件自检/宿主真机确认默认 Alist 更新源返回 up_to_date。
- 真实宿主 + 本地 mock OpenList/HTTP 源 + 隔离便携包 e2e（`build/verify/e2e_update/run_e2e.py`）：
  用户 `update.action` 路径（检查 → 发现 0.9.0 → 下载/校验/解包暂存 → 助手备份/增量安装 63 文件/重启
  新宿主，`result.json ok=true launched=true`）与 `auto_install_on_exit=1` 路径（退出时助手应用、
  不重启，`ok=true launched=false`）均通过；期间 `notify.request` 的 available/ready 通知提交
  Windows Shell；设置页截图确认 `notify.main` 动态开关与「发现更新/更新已就绪/更新失败」显示。
- 开发期 helper 回滚/缺文件预检/重启测试、插件状态机测试与下载/解压拒绝用例（原 update-dev
  验证记录，测试文件在 gitignored `build/verify/auto_update_tests/`，未入库）。
- 未验证：真实公网新版本整包的升级（当前版本仍 0.3.0、尚未发布 0.4.0 真实更新包）；无写权限
  目录的 UAC 路径（不实现）；Linux 未做真机复测（`notify` 与全量重编对象的 `settings_ui`
  在 WSL 编译链接通过，`auto_update` Linux 不构建；新通知路径无 Linux 真机证据）；macOS 未构建。

## 0.3.0 — 2026-12-19（脚本插件 / 插件页分组树 / 插件目录热重扫 / SDK 示例库）

> **改名**：本版本起产品更名为 **PlugFoundry**（中文「插件工坊」），旧名 **Plugin-shot**；可执行文件
> `PlugFoundry.exe`、配置目录 `%LOCALAPPDATA%\PlugFoundry`（Linux `~/.PlugFoundry`；首次启动自动迁移旧
> `%LOCALAPPDATA%\plugin-shot` / `~/.plugin-shot`）、环境变量 `PLUGFOUNDRY_*`（旧 `PLUGIN_SHOT_*` 仍兼容）、SDK /
> 便携包 / DSH bundle（`dsh-plugin-plugfoundry-dev`，技能 `plugfoundry-dev`）全部换新名；Linux `session_control` 的 D-Bus 总线名也从 `org.pluginshot.Control` 改为 `org.plugfoundry.Control`（旧名不再注册，桌面快捷键需同步更新）；契约里的
> `shot.*` interface id、`SHOT_*` 宏、`shot::` 命名空间与 `shot_module_entry` 是 **legacy 前缀**，
> 保留以兼容既有插件（ABI 仍为 2.1，插件 id 不变）。0.2.0 及更早的历史条目保留旧名。

"不编译也能加插件"版本：新增原生插件 `script_host`（内置 Lua 5.5 解释器，把 `scripts/`
下的脚本当插件加载），插件页改成按作用域分组的树，宿主支持运行期插件目录热重扫；离线 SDK
增加按类型索引的示例库。契约仍是 **ABI 2.1**（本版本不改 ABI），新增一个 vcpkg 依赖 `lua`。

### 新增

- **脚本插件宿主 `plugins/script_host/`**（id `script.host`，`role: "script_host"`，
  `interfaces: ["shot.image_processor", "shot.configurable"]`）：
  - 原生 Lua **5.5** 解释器（vcpkg `lua`），加载 `scripts/<id>/{metadata.json,main.lua}`；
    脚本**不需要编译**、不需要 SDK 工具链，改完发一次 `script_host.reload` 生效；
  - 对宿主只暴露**一张** `shot.image_processor` 表：内部按脚本 `order` 串起所有启用的
    processor 脚本，单个脚本失败只 WARN 并继续（与宿主处理器语义一致）；流水线通过 broker
    照常收集，不需要脚本专用代码；
  - 纯动作脚本：`host.on/off/emit`、`host.lists.add/remove`（托盘 / 热键 / CLI / i18n）、
    `host.config.*`、`host.settings.*`、`host.fs.*`（数据/图片/scripts 目录白名单）、
    `host.http.request`（仅 Windows）、`host.timer.*`、`host.paths.*`、`host.i18n.text`、
    `host.log`；processor 脚本另有 `img` 对象（`getPixel/setPixel`、`fill`、`drawRect`、
    `drawImage`、`drawText`、`mosaic`、`blur`；只能改像素，不能改尺寸/stride/格式）；
  - 状态机 `loading/enabled/disabled/failed(reason)` + 错误隔离（脚本失败只 WARN/禁用该脚本，
    不崩宿主）+ 运行期指令预算（每次调用约 4000 万条指令，防死循环）；
  - 新增只读列表 `plugin_children_list`（owner `script.host`，每脚本
    `{id,name,description?,version,state,reason?,provides?,scope?,order,enabled}`，
    变化后发 `lists.changed`）；新事件 `plugin_children.set_enabled`（托管子项即时启停）与
    `script_host.reload`（手动重载全部/单个脚本）；
  - 目录解析：`PLUGFOUNDRY_SCRIPTS_DIR` 优先，否则宿主 exe 旁 `/scripts`（插件 DLL 在
    `plugins/` 下时自动上跳一层）；脚本目录不存在只记 INFO。
- **设置页插件页分组树**（`plugins/settings_ui`）：
  - 一级组 = `role: "pipeline_host"` 的插件，组内按 `consumes` 分能力小节（采集/处理/保存…），
    其它插件归「公共插件」；没有 `pipeline_host` 行时回落平铺表；
  - 被多条 pipeline 命中的共享提供者在每条下都显示、灰字「共享」、勾选状态同步（方案 B）；
  - `role: "script_host"` 的本体固定在「公共插件」一行；脚本按 `provides` / `scope` 进入能力
    小节末尾、pipeline 组末尾或公共区末尾的「脚本插件（script.host）」子组；
  - 脚本子项**即时生效**（发 `plugin_children.set_enabled`，等 `lists.changed`，5 秒超时
    兜底），失败行提供「重新加载」（`script_host.reload`）；原生插件仍走「应用」事务。
- **插件目录热重扫**（宿主）：
  - 运行期每 **1.5s** 轮询 `plugins/*.dll` 的（路径, 大小, mtime）指纹，发现变化后等
    **250ms** 稳定窗口，再在 main 线程、持生命周期锁执行 `PluginManager::rescanPlugins`；
  - 新增 DLL → 加载并重建 `plugin_list` / `config_list`、发 `plugins.changed`；删除/修改 →
    只有在**没有已加载消费者**时才卸载/重载，否则整包 WARN 跳过（先禁用消费者或重启）；
    单个包/插件失败只影响自己；新插件默认启用（`plugins.disabled` 里只登记不加载）；
  - 手动入口事件 `plugins.rescan`（空或 `{"force":false}`，main 线程执行），由宿主订阅；
  - 退出顺序：先停监视线程、再 `unloadAll`；加载失败会更新指纹基线，避免同一个坏 DLL
    每轮重试刷日志；
  - Windows 下 `main()` 最早期设置 `SetErrorMode(SEM_FAILCRITICALERRORS |
    SEM_NOOPENFILEERRORBOX)`：坏 DLL 让 `LoadLibrary` 直接失败，不弹 "Bad Image" 框/不卡宿主。
- **离线 SDK 示例库**：`tools/plugin_sdk/examples/` 6 个按类型索引的完整示例工程
  （`action_archive` / `action_tray_hotkey` / `processor_mosaic` / `saver_custom` /
  `capture_gdi` / `pipeline_lite`）+ 机器可读 `index.json` + `fetch.ps1` / `fetch.sh` 自取脚本；
  `new_plugin.cmake -DEXAMPLE=<name>` 可直接拷一个示例开工；新增 `document/PLUGIN_TYPES.md`
  （需求→类型→示例索引、示例能力矩阵、DSH 自取三段式）。
- **Lua 脚本示例库**：`tools/plugin_sdk/scripts/` 5 个开箱示例（时间水印 / 敏感区域马赛克 /
  托盘+热键动作 / 按日期归档 / 事件日志），`metadata.json + main.lua + README.md`，零编译，
  拷进宿主 `scripts/` 即用；`examples/index.json` 新增 `script_processor` / `script_action`
  类型，`fetch.ps1|sh` 支持取脚本示例，`export_sdk` 导出到 `sdk/scripts/`、`package_sdk`
  增加脚本示例门禁（≥4 个、各含 metadata/main.lua）。
- **`script_host` 时间 API**：新增 `host.time.now()`（epoch 秒，毫秒精度）与
  `host.time.format(fmt[, epoch])`（本地时区 strftime，≤256 字节；白名单转换符，拒绝
  `%Z`/`%E`/`%O`/宽度等扩展；失败返回 `nil, err`）。为规避 MSVC `strftime` 遇非法转换符
  fail-fast、以及 Windows 窄字符 `strftime` 按系统 ANSI 代码页重编码导致中文格式失败，
  实现采用"白名单校验 + 逐段展开"（字面量原样保留，只把 `%X` 交给 CRT）。这使"时间水印 /
  按日期归档"这类简单需求可以用 Lua 完成，不必写原生插件。
- **DSH 技能（`skills/plugfoundry-dev` + `dsh-plugin-plugfoundry-dev` bundle 0.2.0）改为 Lua 优先**：
  简单像素/截图后动作先写零编译 Lua 脚本；只有换采集/保存、UI、新流水线、第三方库、
  性能敏感全图处理、OS API、改尺寸/格式才用 C++（或用户指定 Rust）。新增
  `references/lua-scripts.md`（脚本包/API/配置/事件/安装/验证/限制）与
  `references/toolchain.md`（编译环境检测与获取：**已有编译器（含 MSVC）直接使用、不下载**；
  确实没有才由 DSH 在目标机下载便携 w64devkit v1.23.0 zip，免安装/免管理员；给出
  MinGW Makefiles + 静态运行库构建与产物验收命令），bundle 版本 0.1.1 → 0.2.0。
- **文档**：新增 `document/SCRIPTING.md`（脚本包格式、metadata、`host.*`/`img` API、状态机、
  列表/事件契约、线程与错误处理、示例与 DSH 写脚本指引）；`LISTS.md` / `EVENT_BUS.md` /
  `SETTINGS.md` / `METADATA.md` / `PIPELINE.md` 同步登记脚本相关列表/事件/分组规则；
  `PLUGIN_TYPES.md` / `README_SDK.md` / `SDK_DOCS.md` 覆盖 Lua 示例与"先 Lua 后 C++"。

### 变更

- **Windows 默认运行时布局改为「静态混合」**（0.3.0 合并 `feature/static-hybrid`）：
  - 宿主与普通插件用主 vcpkg 树 `x64-windows-static-md` **静态链接**第三方库
    （spdlog/fmt/nlohmann/glfw3/nfd/imgui/lua…），`bin/` 根目录**零第三方 DLL**（只剩
    /MD 系统 CRT 依赖，宿主 exe 本身不再依赖 spdlog.dll / fmt.dll）；
  - 唯一动态库集合收敛到包目录 `plugins/opencv_provider/runtime/`（OpenCV 用独立
    `x64-windows` 动态树，`tools/opencv-dynamic/vcpkg.json`）；包目录插件加载前把
    `<pkg>/runtime` 加入 DLL 搜索路径，卸载/退出时移除；热重扫同样支持包目录增删；
  - `--test-plugin` 支持包目录插件；便携包与 SDK 叠加包同步新布局，根目录零 DLL 是
    构建期硬断言（`cmake/copy_runtime_deps.cmake`）；
  - 体积基本持平：旧动态布局根目录 25 个 DLL / 12.3MB → 0，exe +0.20MB、普通插件合计
    +0.29MB，`bin` 总字节略降；全量构建 146 targets / ~93s（18 核）。
  - `lua` 仍作为 vcpkg 依赖，但静态链接进 `script_host.dll`（`bin/` 不再有 `lua.dll`）；
    Linux/macOS 根清单无 OpenCV，OpenCV 插件默认 OFF（需要时 `-DSHOT_ENABLE_OPENCV=ON`）。
- **vcpkg 依赖新增 `lua`**（Lua 5.5 解释器，`script_host` 链接）。
- **插件工程数 14 → 15**（Windows 构建 14 个插件：13 个平铺 DLL + `opencv_provider`
  包目录；Linux 构建 13 → 14 个 `.so`，15 个工程除去仅 Windows 的 `long_capture`）。
- 设置页「插件」页签从平铺表变为分组树（原生插件启停语义不变，脚本子项即时生效）。

### 修复 / 小改动

- **入口禁用级联排除脚本运行时**：`getLoadedDependents` 跳过 `role == "script_host"`
  的提供者（按 metadata role、不写死插件 id）。禁用 `capture.pipeline` 的确认弹窗/级联
  不再带上 Script Host，避免连带禁用整个脚本运行时；script_host 仍按普通插件参与加载
  顺序、逆序卸载与热重扫消费者保护（真实宿主探针 3 轮验证）。
- **设置页窄窗口文本**：插件表在 760×620@150% 下名称(id)/状态/脚本计数/版本/阶段数/
  失败原因用 UTF-8 安全截断 + 省略号，悬停显示全文 tooltip；描述/失败原因最多 3/2 行；
  列宽微调、无横向滚动条，宽窗口行为不变。
- **宿主自检清理**：`--test-plugin` 不再依赖 `include/PluginInstances/` 里的 `ImageProcessor` / `ScreenCapture` / `ImageSaver` / `LibProvider` 实例包装类（它们是 0.2.0 流水线插件化后遗留的宿主侧包装）。宿主现在只记录 `PluginType`、为 UI 生命周期保留 `UIProvider` 包装；处理器/采集/保存/库提供者的能力检查改为在自检代码里直接 `query_interface` 查 ABI 表。`include/PluginInstances/` 只剩 `base.h` 与 `UIProvider.h`，`include/` 不再暴露流水线阶段相关的包装类。
- **配置页脚本配置按脚本分组**：`script.host` 的配置项 key 是 `<脚本 id>/<配置键>`，
  现在按前缀分组渲染，每组标题显示脚本显示名 + 灰字脚本 id；不再把多个脚本的「启用」
  等配置项平铺成一长串无归属的表单。脚本列表读不到时用 id 兜底；其它 provider 的配置页
  外观与行为不变（真机截图验证：5 个脚本分组/组内修改应用与恢复默认均 PASS）。

### 仓库整理（0.3.0）

- 宿主内部头集中到 `include/host/`（自检头在 `include/host/pluginTest/`），`include/` 根只保留契约与插件侧工具头；宿主实现移到 `src/host/`，自检实现移到 `src/pluginTest/`，`src/main.cpp` 保持入口位置。
- SDK 导出改为显式白名单并加门禁：核心包只带 `plugin_api*` 与 `shot_plugin_helpers*`，**不包含 `include/host/`**。
- 新增 `document/INDEX.md` 文档总索引与 `document/design/` 设计记录；新增 `tools/verify/clean.ps1` 清理 gitignored 产物；`tools/verify/build.sh` 修复 WSL/Git Bash 路径转换与参数透传。

### 验证（0.3.0 本地）

- `bash tools/verify/build.sh`：Windows（静态混合 Release，根目录零 DLL）/ Linux
  （WSL Ubuntu 24.04，14 个 `.so`）全量构建通过；Debug 配置同样全量构建通过
  （`opencv_provider/runtime` 使用 `d` 后缀变体）。
- `--test-plugin plugins/script_host.dll`：**PASS 13 / FAIL 0 / SKIP 5**（隔离数据目录）；
  带开发期脚本目录时 PASS 26 / FAIL 0 / SKIP 2（processor/动作/坏脚本/坏 metadata 全路径）。
- `--test-plugin plugins/opencv_provider/opencv_provider.dll`：PASS（包目录 + 动态
  OpenCV runtime 加载），`example_processor` 自检也验证了包目录依赖复制。
- 截图链路（HDR 桌面上 GDI 整屏）：`capture.request → capture.done` exit 0，PNG 2560×1600
  落盘；脚本 processor 生效时 `processors > 0`。
- 插件目录热重扫 e2e：平铺新增/替换/删除、包目录 `plugins/<pkg>/` 增删、消费者保护、
  `opencv_provider` 运行期加入/移除/放回（OpenCV 初始化 2 次）全部 PASS。
- 设置页真机（注入 `glfw3!SwapBuffers + glReadPixels` 截帧 + SendInput，规避 HDR 下
  GDI/DXGI 抓 GL 窗口问题）：插件页树/共享标记、脚本子组、脚本即时启停、失败脚本
  重载、禁用入口确认/回退、窄窗口省略号+tooltip 全部 PASS；依赖确认框不再列 Script Host。
- Lua 脚本示例（`tools/plugin_sdk/scripts/`）：`PLUGFOUNDRY_SCRIPTS_DIR` + `--test-plugin`
  PASS（script.host pass=41 fail=0），5 个脚本全部 enabled；真实截图 `processors=1`，
  日志含时间水印真实时间、马赛克区域/块大小、归档复制与 `capture.done` 事件；像素级验证
  水印文字像素、马赛克块标准差、归档文件与源图 sha256 一致；解压后的 SDK `<SDK>/scripts/`
  再跑一次同样 PASS。
- 便携包解压冒烟：根目录 0 DLL、13 平铺插件 + `opencv_provider/runtime`、`--help` /
  截图 / 三个 `--test-plugin` 全 PASS；SDK `export_sdk` / `package_sdk` 通过（core zip
  1,227,999 B，含 `scripts/` 5 示例、`examples/index.json`、docs 含 SCRIPTING/PLUGIN_TYPES）。

### 已知限制

1. 脚本 `host.http.request` 只在 **Windows** 实现（WinHTTP）；Linux/macOS 返回明确错误；
2. 脚本**没有文件自动监听**：改 `main.lua` / `metadata.json` 后必须发 `script_host.reload`
   （或重启宿主）；
3. `host.fs.*` 只做**词法**白名单（数据/图片/scripts 目录），不解析符号链接——是防手滑，
   不是安全沙箱；
4. 所有 Lua 调用共用**一把锁**（脚本单线程）：某个脚本在事件回调里做同步 HTTP 长请求会
   阻塞其它脚本与 `process(img)`（HTTP 有 30s 上限）；
5. processor 脚本只能改像素（v1 只支持 BGRA8），不能改尺寸/stride/格式；`provides` 里只有
   `shot.image_processor` 真正生效；
6. 热重扫遇到"仍被已加载消费者依赖"的删除/替换会安全跳过，需要先禁用消费者或重启宿主；
7. 设置页 0.3.0 没有"重新扫描插件"按钮：热重扫自动生效，手动触发用 `plugins.rescan` 事件；
8. **HDR 截图未实现**：HDR 开启时 `screen_capture` 走 GDI 整屏（输出 DWM 合成后的 SDR
   内容，内容正常但非高动态范围）；需要真正的 HDR 采集需新增 DXGI Desktop Duplication
   后端 + 色调映射（插件内部改动，见 backlog）；
9. **Linux/macOS 的 OpenCV 插件默认 OFF**：根 vcpkg 清单已无 `opencv4`，非 Windows 构建
   不期待 `opencv_provider` 报版本；需要时自行提供系统 OpenCV 并 `-DSHOT_ENABLE_OPENCV=ON`。

## 0.2.0 — 未单独发布（2026-11-18，流水线插件化；变更并入 0.3.0）

"宿主零流水线版本"：把截图编排从宿主搬进第一方插件，宿主只保留通用能力代理（broker）与
通用 CLI。之后新增录屏/连拍/OCR 流水线只需插件 + metadata，宿主不再改。

### Breaking

- **宿主移除内置采集流水线**：删除 `Host::CapturePipeline`（`include/capturePipeline.h` /
  `src/capturePipeline.cpp`）；宿主不再订阅 `capture.request`、不再做裁剪/处理/保存编排。
  行为等价迁移到新插件 `plugins/capture_pipeline`（id `capture.pipeline`）：
  - `capture.request` 三态语义、`capture.done` / `capture.failed` 负载与 `stage` 字符串
    **保持不变**，clipboard / notify / region_selector / long_capture 等消费方无需改；
  - 队列上限 4、worker 线程、"框选触发请求忽略不采集"等行为保持不变；日志前缀改为
    `[capture.pipeline]`。
- **`--capture` 不再是宿主内置命令**：它改为插件通过 `cli_command_list` 贡献的**别名**。
  `capture.pipeline` 提供 `--capture` / `--capture-region` / `--region` / `--window`，
  `long_capture` 提供 `--long-capture`。禁用/删除对应插件后，这些参数变成未知参数
  （退出码 2）——旧脚本请改用 `--publish capture.request --expect capture.done
  --fail capture.failed`（或确认插件已加载）。
- **CLI 通用化**：宿主新增 `--publish <topic> [--data <json>] [--expect <topic[,topic]>]
  [--fail <topic[,topic]>] [--timeout-ms N]`（发布事件并等待结果，命中 expect 打印该事件
  payload、退出码 0；fail/超时 1；未知参数 2，默认超时 60s）与 `--quit`；`--settings` /
  `--test-plugin` / `--help` 保留。
- **托盘 core 预置项从四项减到两项**（打开设置 / 退出）；截屏 / 区域截屏两条改由
  `capture.pipeline` 贡献（order 10/20，label 用插件自己的 i18n）。
- **契约 ABI 2.0 → 2.1**（append-only）：新增宿主服务 `shot.host.capabilities`
  （`ShotHostCapabilitiesV1`，`count`/`get`）；metadata 追加可选字段
  `plugins[].role` / `plugins[].consumes`。**旧 ABI 2.0 插件二进制仍可加载**（major 相同）。

### 新增

- **通用能力代理 `shot.host.capabilities`**（`include/hostCapabilityBroker.h` +
  `src/hostCapabilityBroker.cpp`）：按 interface id 枚举"加载顺序里真实实现了该接口"的
  插件，返回能力表；宿主不解释表内容、不做调用方身份校验。流水线插件靠它消费采集/处理/
  保存能力，新增可被消费的能力不需要改宿主。
- **第一方插件 `plugins/capture_pipeline/`**（`PluginType::Generic`）：`role:
  "pipeline_host"`，`consumes: ["shot.screen_capture", "shot.image_processor",
  "shot.image_saver"]`，`interfaces: []`，`abi.minor=1`，`requires core>=0.2.0`；
  worker 线程 + 队列 4、broker 取表、region 三态与失败语义、托盘两条命令、
  `cli_command_list` 四条别名、i18n（zh-CN / en-US）。
- **metadata `role` / `consumes` 语义**（`document/METADATA.md` §4.4、
  `document/PIPELINE.md`）：
  - 加载顺序：`consumes` 里的接口提供者先加载；
  - 禁用级联（入口 → 阶段子插件）：禁用**入口**插件时设置页先弹确认框（「一并禁用」/
    「回退」），确认后宿主先禁用入口本身、再一并禁用它的阶段子插件（`consumes` 命中的、
    只被它使用的已加载提供者）；反向禁用子插件不级联、不被拒绝（软依赖）；
    `plugin.error.required_by` 不再产生（宿主 i18n 删除该键）；
  - 卸载顺序：`PluginManager::unloadAll()` 改为**逆加载顺序**（消费者先销毁、提供者后销毁）；
  - `plugin_list` 条目追加 `role` / `consumes` / `interfaces` / `dependents` 字段
    （`dependents` = 该插件消费的、只被它使用的已加载提供者 = 它的阶段子插件）。
- **新列表 `cli_command_list`**（`document/LISTS.md` §5.7）：插件贡献命令行别名
  （`id` / `event` / `data` / `expect` / `fail` / `timeout_ms`），宿主只读快照。
- **新文档** `document/PIPELINE.md`：broker API、`role`/`consumes`、第三方接口命名空间、
  "零宿主改动新增一条流水线"（含录屏伪代码）、权限/信任模型、常见错误。
- **Pipeline SDK 叠加包** `plugin-shot-pipeline-sdk-<版本>-win64.zip`（`tools/plugin_sdk/
  pipeline/`，含可离线编译的 `pipeline_host` 模板）；`package_sdk` 现产出三个 zip
  （core / opencv / pipeline）。获取与构建见 `document/README_SDK.md`。

### 变更

- **依赖方向定为"入口流水线 → 阶段子插件"，禁用级联整体反转**：`capture.pipeline` 是入口/
  父插件，`screen_capture` / 图像处理器 / `image_saver` 是它消费的阶段子插件。禁用**入口**时
  设置页先弹确认框（「一并禁用」/「回退」）：确认后宿主先禁用入口本身、再一并禁用它的阶段
  子插件，回退则恢复勾选、不产生任何启停请求；直接调
  `shot.host.plugin_registry::set_enabled(id, 0)` 同样走级联。**禁用子插件不再级联、不再被
  拒绝**（软依赖：入口下次执行按既有路径报 `capture.failed`，如 `no_capture_plugin` /
  `no_saver_plugin`）。`plugin.error.required_by` 不再产生（宿主删除该 i18n 键）。
  `plugin_list` 条目追加只读 `interfaces` / `dependents` 字段：`dependents` 语义为"该插件
  消费的、只被它使用的已加载提供者（它的阶段子插件）"，设置页据它判断禁用时是否弹确认框。
  无 ABI 变更。
- 宿主 `src/`、`include/`（`plugin_api` 契约头除外）里不再有截图编排代码；`--capture`
  的实现只存在于插件与通用 CLI。
- `document/CAPTURE.md` 重写为"流水线插件"版；根 README / README.en / AGENTS 同步
  （架构图、插件列表、CLI、ABI 2.1、0.2.0 Breaking）；`document/PLATFORMS.md`、
  `document/EVENT_BUS.md`、`document/LISTS.md`、`document/METADATA.md` 同步。
- `tools/verify/` 脚本改用新 CLI：`smoke_capture.ps1` 用
  `--publish capture.request --expect capture.done --fail capture.failed` 并解析 stdout 的
  `capture.done` JSON（`path`/`width`/`height`）再校验 PNG；`smoke_cursor_capture.ps1` 用
  `--capture` 别名；`e2e_hotkey_capture.ps1` / `smoke_region_window.ps1` 的日志锚点改为
  `[capture.pipeline]` 的 `已保存`。
- `skills/plugin-shot-dev/` 与 `dsh-plugin-shot-dev/skills/plugin-shot-dev/` 同步更新
  `--capture` 相关命令，并加一句 pipeline SDK 指引。

### 验证（0.2.0 本地集成回归）

- **构建**：Windows Debug（`bash tools/verify/build.sh`）、Windows Release
  （`build/Windows-release`，窗口子系统）、WSL Ubuntu 24.04（`build/Linux`）均 exit 0；
  `--test-plugin capture_pipeline.dll` → PASS（12 pass / 0 fail / 3 skip，`consumes` 依赖
  `screen_capture` / `example_processor` / `water_timestamp` / `image_saver` /
  `opencv_provider` 一并拷入隔离目录）。
- **e2e（Windows 真机，全绿）**：`smoke_capture` 8/8（解析 stdout `capture.done` JSON，
  PNG 尺寸 = 物理桌面）、`smoke_plugin_test` 6/6、`e2e_hotkey_capture` 6/6、
  `e2e_clipboard` 5/5、`smoke_settings` 5/5、`smoke_settings_i18n` 13/13、
  `smoke_i18n_translator` 20/20、`smoke_cursor_capture` 13/13、`smoke_region_window` 11/11
  （区域框选链路 `region_selector` → `capture.request(region)` → 插件裁剪/保存/剪贴板/通知）。
- **手动边界**：`--capture` 别名 exit 0 且日志确认走 `cli_command_list`；禁用
  `capture.pipeline` 后 `--capture` exit 2、`--publish capture.request` 超时 exit 1；
  禁用 `screen_capture` 后失败事件 `{"stage":"capture","reason":...}` + exit 1；
  `{"mode":"region"}` 占位请求不采集（只超时、不落盘）；解压
  `dist/Plugin-shot-0.2.0-win64.zip` 后 `--help` / `--publish capture.request` 均正常。
- 旧 **ABI 2.0** 插件（其余 13 个插件工程）在 2.1 宿主上加载/运行正常。
- **依赖级联（入口 → 阶段子插件）**：宿主探针验证 `plugin_list` 里 `capture.pipeline` 的
  `dependents` = 它消费的已加载阶段子插件（`screen_capture.main` / `image_saver.main` /
  已加载的图像处理器）；调 `set_enabled("capture.pipeline", 0)` 后入口与这些子插件都
  `disabled`，日志含 `Plugin disabled by cascade: <child> (part of capture.pipeline)`，
  无 `plugin.error.required_by`。反向探针（新宿主进程）：调
  `set_enabled("screen_capture.main", 0)` 后 `capture.pipeline` 仍 `loaded`（不级联），
  再次采集得到 `capture.failed(stage=capture)`。设置页真机全流程（Windows）跑通：勾掉
  `capture.pipeline` → 弹窗列出它的阶段子插件 →「回退」恢复勾选且不发请求 → 再勾掉 →
  「一并禁用」+「应用」→ 宿主先禁用入口、再一并禁用子插件，`plugins.disabled` 写入这些
  id；`screen_capture.main` 这类子插件被单独禁用时不弹框、不影响入口。测试后 config 已恢复
  （sha256 与备份一致）。

### 兼容与升级

- 旧 ABI 2.0 插件二进制可直接加载；用到 `shot.host.capabilities` 的新插件在老宿主上必须
  判 `NULL` 降级。
- 用户侧升级：插件目录需要新增 `capture_pipeline.dll`（随 0.2.0 包提供）；旧版本的
  `--capture` 脚本建议改成通用 `--publish` 形式，或确认 `capture.pipeline` 已加载后继续用别名。
- 0.1.0 的发布资产保留在 Releases 历史里。

### 已知限制

- 0.2.0 预编译包仍只提供 Windows x64；Linux SDK / Linux 预编译包未发布（Linux 源码构建已验证）。
- 录屏、标注、OCR、上传仍未实现；录屏现在应按 `document/PIPELINE.md` §5 作为新插件加，
  不需要改宿主。
- 入口一并禁用阶段子插件后，被卸载插件的 `plugin.name` 译文随其语言表一起消失，设置页那一行会暂时
  回退成 metadata 英文名（功能无影响，重新启用/重启即恢复）。

## 0.1.0 — 2026-11-15（更新：插件开发链路）

"插件开发者版本"：把插件开发变成**不需要宿主源码**的离线流程，并让 AI 能"一句话写插件"。

### 新增

- **离线插件 SDK 拆分**：`export_sdk` 产出核心包（契约头、`shot_plugin_helpers`、构建模块、
  文档、模板、demo、技能，约 0.9 MB）+ 可选 OpenCV 叠加包（约 13 MB）；`package_sdk` 打成
  zip + sha256。SDK 自带 `third_party/include`（nlohmann-json 整树、stb），**不装 vcpkg、
  不 `find_package`** 即可编译；`ShotPlugin.cmake` 新增 SDK 模式，自动补第三方头与
  （叠加包存在时的）OpenCV 头/库路径，并按 Debug/Release 选择对应 lib。
- **插件离线自检** `Plugin-shot.exe --test-plugin <dll>`：走真实宿主加载/校验路径（`HostRuntime`），
  在隔离数据目录里检查加载状态、能力调用（处理器/保存器/采集器/lib provider）、配置回写回读、
  托盘/热键/i18n 列表贡献、事件派发，输出 PASS/FAIL/SKIP 与 `--json-out`；退出码 0/1/2。
  不构建整个宿主、不装进 `plugins/` 就能验收插件。文档：`document/PLUGIN_TEST.md`。
- **插件开发文档与模板**：`document/AUTHORING.md`（从零到安装的单一事实源）；
  `tools/plugin_sdk/templates/`（generic / image_processor / image_saver / lib_provider）+
  `tools/new_plugin.cmake` 脚手架；`tools/plugin_sdk/demos/` 两个"一句话需求"完整示例：
  **截图右下角时间水印**（image_processor）与**按日期归档**（capture.done 订阅者）。
- **DSH 技能 `plugin-shot-dev`**：`skills/plugin-shot-dev/`（SKILL.md + 6 份 references），
  并打包成可安装的 DSH 插件 bundle `dsh-plugin-shot-dev/`：下载 SDK → 生成工程 → 编译 →
  `--test-plugin` 自检 → 征得同意后安装。
- `PLUGIN_SHOT_DATA_DIR` 环境变量覆盖用户数据目录（自检/便携隔离用）；`Host::Logging::shutdown()`。
- 发布物料：`tools/package/make_host_package.ps1` 生成宿主便携包；发布资产：
  - `Plugin-shot-0.1.0-win64.zip`（6,803,044 B，sha256 `96485e014bf978849f0ad4ef736d4f6b29fb8a204bd84e762c77fe1fdc68aa91`）
  - `plugin-shot-sdk-0.1.0-win64.zip`（954,890 B，sha256 `cd9f6a239dd10a93c4f11df191224c2ec8de81176e4955e69995764c9394a0f6`）
  - `plugin-shot-sdk-0.1.0-win64-opencv.zip`（13,502,785 B，sha256 `22ff0ab921fbfd70ff8e8872ea4a9b2c8573425a400b1ee5194e528126096e30`）
- **GitHub Actions 构建产物上传**：三平台 CI 构建完成后上传 artifact：
  `plugin-shot-<platform>-release`（`build/<platform>/bin` 的 zip，保留 7 天）；Windows 额外上传
  `plugin-shot-windows-dist-<版本>`（宿主便携包 `Plugin-shot-<版本>-win64.zip` +
  `plugin-shot-sdk-<版本>-win64{,-opencv}.zip` 及 `.sha256`，来自
  `tools/package/make_host_package.ps1` 与 CMake 目标 `package_sdk`）。Windows 的宿主便携包
  解压即可运行；Linux / macOS 的 artifact 只是编译产物打包，依赖 vcpkg 动态库且 RPATH 指向
  构建目录，**不保证**下载后能直接运行。SDK 打包步骤是 best-effort（`continue-on-error`）：
  若 CI 日志提示 SDK 打包失败，可手动本地跑 `package_sdk`。

### 变更

- 根 `CMakeLists.txt` 尊重 `VCPKG_INSTALLED_DIR`（多构建目录可复用同一份 vcpkg 依赖；
  copy_dlls / 剪枝 / RPATH 不再写死 `build/<dir>/vcpkg_installed`）。
- `document/README_SDK.md` 全面重写（两包、manifest/ABI、SDK 模式构建、自检、Debug/Release、
  故障排查）；新增 `document/SDK_DOCS.md`（文档映射与防漂移）。
- 根 README / README.en / AGENTS 补充 SDK、`--test-plugin`、模板/demo/技能与发布流程。

### 修复

- 自检模式 `--test-plugin --help` 不再把 `--help` 当 DLL 路径（打印用法并退出 0）。
- 插件侧 `shot_i18n.h` 注释过时（SDK 已内置 nlohmann-json，无需 `find_package`）。

### 修复（2026-11-15 续）

- **Release 构建改为 Windows 窗口子系统**：`CMakeLists.txt` 新增 `if(WIN32 AND BUILD_RELEASE)` 段
  （`WIN32_EXECUTABLE TRUE` + `/ENTRY:mainCRTStartup` + `SHOT_GUI_SUBSYSTEM`），`Release` 宿主双击
  启动常驻、不弹控制台窗口；`Debug` 仍为控制台子系统，方便在终端看日志与断点调试。`Release` 从
  终端带参数启动（`--capture` / `--test-plugin` / `--help` / `--settings`）时，`src/main.cpp` 顶部
  的 `AttachConsole(ATTACH_PARENT_PROCESS)` 会附着父控制台，命令行输出仍可见；双击无参数常驻则
  完全无窗口。
- **配置落盘失败不再每秒刷屏**：`HostRuntime::tick` 对配置保存失败改为 **30 秒退避重试**；第一次
  失败打印一条完整 WARN（提示"受限环境/沙箱/权限"可能导致日志、截图保存、剪贴板一起失败，建议
  改用普通用户从资源管理器或系统终端启动），后续每次重试只打印"第 N 次失败"。根因是进程没有
  普通用户桌面与文件权限——典型症状：`File logging disabled`、`Failed to open config file for
  writing`、`Shell_NotifyIconW NIM_ADD` 失败、截图保存失败、剪贴板为空；**不是缺 OpenCV DLL，
  也不是发布包损坏**。普通用户从资源管理器或系统终端启动正常（本机已实测）。
- **插件元数据版本警告消除**：`plugins/long_capture/src/plugin_entry.cpp` 的 `.version` 由
  `"0.1.0"` 改为 `"0.2.1"`，与 `plugins/long_capture/metadata.json` 一致，"元数据与 get_info
  不一致"的警告不再出现。

### 已知限制

- 预编译包仍只提供 Windows x64；Linux SDK / Linux 预编译包未发布（Linux 宿主源码构建已验证）。
- `--test-plugin` 与宿主同进程：插件访问违例会带走自检进程（C++ 异常已兜底，SEH 未做）；
  GUI 类插件只做加载检查；事件试运行可能产生真实副作用（剪贴板/通知）。
- 自检必须与插件同构建配置（Debug 插件用 Debug 宿主）。
- 录屏、标注、OCR、上传仍未实现（见 `document/AUTHORING.md` §13 能力边界）。

## 0.1.0 — 2026-11-14（首发）

首个公开版本：Windows 10/11 x64 便携版；Linux（Ubuntu 24.04 X11 / Ubuntu 26 Wayland，单显示器）源码构建已验证。

### 新增

- 插件宿主：扫描、校验、依赖排序、加载、运行期启停与热卸载。
- 单入口 `shot_module_entry` + 自描述模块表，ABI 2.0（只追加）。
- 整屏截图与区域截图（物理虚拟桌面像素，混合 DPI 多屏）。
- 区域框选覆盖层：悬停窗口吸附、单击截窗、拖动选区，主题色折角。
- PNG / JPEG 保存，目录、格式、质量、文件名模板可配置。
- 截图后写入剪贴板（CF_DIB / 可选 CF_HDROP）与系统通知。
- 托盘入口、全局热键（可在设置页按组合键录入）、设置页。
- 设置页按插件声明自动生成表单；插件可启用/禁用，禁用即热卸载。
- 设置页新增「常规 / 插件」页签、插件名称与描述、任务栏闪烁提示；枚举值按 i18n key 显示，插件页文案随语言刷新。
- 默认保存目录改用系统图片库（Windows KnownFolder / Linux XDG user-dirs），不再硬编码 `Pictures`。
- 6 套主题色、27 个语言标签、外部语言包协议与翻译插件。
- 官方 zh-TW 语言包（`files/lang/zh-TW.json`，繁體中文，覆盖 core 与全部内置插件，启用 translator 后生效）；截图通知可点击打开图片 / 所在文件夹，并显示应用名短名。
- 长截图为实验特性：hash / correlate / phase 三种位移估计算法、缺口回滚恢复、50ms 送帧、高度上限 120000，默认禁用。
- 命令行 `--capture` / `--settings` / `--help`。
- 离线插件 SDK（`export_sdk` 目标）。
- 真机验证脚本：采集、光标合成、设置页、热键、剪贴板、区域框选、多语言。

### Linux（已实现，真机已验证）

0.1.0 的**预编译包**仍只提供 Windows 构建；Linux 已在上面的 Ubuntu 24.04（X11）与
Ubuntu 26（Wayland，单显示器）真机验证（采集 / 框选 / 保存 / 剪贴板 / 通知 / 热键（X11）/
D-Bus 触发（Wayland）/ 设置页 / 语言包 / 托盘），可按源码构建。

- 托盘插件新增 Linux 后端：StatusNotifierItem + `com.canonical.dbusmenu`（GDBus / 系统
  `gio-2.0`，Ubuntu 需 `libglib2.0-dev`，不新增 vcpkg 依赖）；Windows 后端不变，macOS 仍跳过。
  Ubuntu GNOME 需要 Ubuntu AppIndicators 扩展（Ubuntu 默认自带；纯净 GNOME 需手动安装）；
  找不到 `org.kde.StatusNotifierWatcher` 时只 WARN 一次、不崩不重试；菜单数据仍来自
  `tray_command_list`，`lists.changed` 后重建。
- 区域框选修复 Wayland 隐藏/编码时序：隐藏覆盖层后先 `glfwPollEvents` 再编码，PNG 编码/写盘
  移入工作线程；portal 超时 120s → 30s 并每 5s 打印进度；失败分级日志（用户取消静默、其它
  失败记 WARN）；显示后校验 `GLFW_VISIBLE`。已在 Ubuntu 26（Wayland）真机验证：拖选、确认后
  覆盖层立即消失、保存 + 剪贴板；Windows / X11 行为不变（X11 也补了隐藏后 poll）。
- Linux X11 三插件分支：`screen_capture`（XShm/XGetImage + XFixes）、`region_selector`
  （GLFW 覆盖层 + `XGetImage` / XComposite 背景快照）、`hotkey`（`XGrabKey`）；已在
  Ubuntu 24.04（X11，单显示器）真机验证（全屏采集、区域框选、热键）；多显示器 / 多 X screen /
  负坐标未验证。

### 变更

- 项目品牌统一为 **Plugin-shot**；配置与日志目录改为 `%LOCALAPPDATA%\plugin-shot`。
- 示例处理器（反色 / 灰度）默认禁用，避免首次运行截图被示例改写。
- 长截图（`long_capture`，Windows）作为实验特性随包分发，默认在插件列表里禁用（`plugins.disabled`），在设置页勾选启用后重启生效；已有配置在启动时自动迁移到 `config.schema=2`。
- 许可证确定为 **Apache-2.0**。

### 已知限制

- **预编译包仅提供 Windows x64**；Linux 已真机验证（单显示器）但本版本不提供预编译包，需按源码构建；macOS 未验证。
- 长截图（`long_capture`，Windows）为实验特性，真机完整交互已验证（选窗口 → 滚动 → HUD → 保存）；默认禁用，启用方式见上。
- 录屏、标注、OCR、上传尚未实现。
- 设置页文件名模板等少量文案仅提供中文/英文，其它语言回退到英文。
