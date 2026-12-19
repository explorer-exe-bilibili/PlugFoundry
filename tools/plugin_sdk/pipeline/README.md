# Pipeline SDK（pipeline SDK 叠加包）

> 这份文件是 **pipeline SDK 叠加包**的说明（解压后位于 `<核心 SDK 根>/pipeline/README.md`）。
>
> 它是**核心插件 SDK 的叠加包**，不是独立 SDK：先解压核心包
> `plugfoundry-sdk-<版本>-win64.zip`，再把本包里的 `pipeline/` 目录整个放进核心 SDK
> 根（与 `opencv/` 叠加包同一套用法）。

## 1. 这是什么

宿主 0.2.0 起把截图流水线从宿主搬成了插件：宿主只保留**通用能力代理（broker）**，
"订阅事件 → 抓屏 → 处理 → 保存 → 发结果事件"这套编排现在是 `plugins/capture_pipeline`
插件自己的实现。之后新增流水线（录屏 / 连拍 / OCR / 上传）**不需要改宿主**，只需要：

1. 一个实现 `role: "pipeline_host"` 的插件（本 SDK 的模板就是它的骨架）；
2. 它消费的子插件（`shot.screen_capture`、`shot.image_processor`、`shot.image_saver`，
   或你自己的第三方接口）。

一条流水线也可以有**多个入口**：除了事件入口，还可提供自己的具名能力让外部插件把已就绪
数据交进来。第一方 `capture.pipeline` 在 ABI 2.2 就同时提供 `capture.request` 事件入口与
`shot.image_pipeline`（`ShotImagePipelineV1::finalize`，已合成 BGRA8 整图同步提交）能力
入口；这是插件自己的能力，不是宿主服务，也不要求每条流水线都这样做（详见核心 SDK
`docs/CAPTURE.md` 与 `docs/PIPELINE.md` §5.3）。

> `shot.image_pipeline` 的调用签名为 `finalize(self, image, options_json, path, path_size, processors)`。
> `options_json`（JSON 选项 v1，第三个参数）：`NULL`、空串、纯 ASCII 空白、`{}` 或
> `{"skip_processors":false}` = 默认运行全部 `shot.image_processor`；仅 `{"skip_processors":true}` =
> 跳过全部处理器（不枚举、不调用，`processors=0`）——仍由同一个 worker 串行交给首个
> `shot.image_saver`（`directory`/`basename` 为 `NULL`，格式/目录/质量/文件名服从保存器配置）保存并只发
> 一条 `capture.done` / `capture.failed {stage:"save"}`。非 `NULL` 时必须是 NUL 结尾、≤ 4096 字节
> （不含 NUL）的 UTF-8 JSON **对象**，只接受 `skip_processors` 且值必须是 JSON boolean；未知 key、
> 错类型、非对象、非法 JSON（含 UTF-8 BOM）、尾随垃圾、超长一律严格拒绝并返回 `1`（不入队、不执行、
> 不发事件），不静默忽略。`0` = 成功且已发 `capture.done`（跳过时 `processors=0`）；`2` = 不可用/
> 停止/取消（未执行、不发事件）；`3` = 保存失败且已发 `capture.failed`。`options_json` 在调用线程入队前
> 解析，只保留 bool，返回后调用方无需保留该字符串；选项只影响本次调用，由来源按次选择，默认传
> `NULL`/`nullptr` 运行全部处理器，不要默认跳过（详见核心 SDK `docs/CAPTURE.md` §1.2 与
> `docs/ABI_POLICY.md` §4.4）。

本叠加包提供写这类插件所需的全部内容：

```text
pipeline/
├── README.md                          # 本文件
└── templates/
    └── pipeline_host/                 # 可离线编译的最小流水线插件模板
        ├── CMakeLists.txt             # -DSHOT_SDK_ROOT + include(ShotPlugin) + shot_add_plugin
        ├── metadata.json              # role/consumes/interfaces/requires 示例
        ├── README.md                  # 怎么改、怎么构建、怎么装、怎么触发
        ├── include/
        │   ├── pipeline_host.h        # 流水线状态 + 示例子插件接口
        │   └── plugin_entry.h         # ABI 胶水描述
        └── src/
            ├── pipeline_host.cpp      # 事件订阅 / broker 取表 / worker 线程 / 结果事件
            └── plugin_entry.cpp       # shot_module_entry 唯一导出符号
```

模板只依赖核心 SDK（契约头 + `shot_plugin_helpers` + 内置 nlohmann-json + 标准库），
**不需要 vcpkg、不需要 OpenCV、不需要宿主源码**。

## 2. 与核心 SDK 的关系

| 项 | 值 |
| --- | --- |
| 叠加位置 | `<核心 SDK 根>/pipeline/`（与 `include/`、`cmake/`、`templates/` 同级） |
| 最低 SDK / 宿主版本 | `sdk_version >= 0.2.0`，宿主 `>= 0.2.0`（`manifest.host_min_version = 0.2.0`） |
| 契约 ABI（当前） | **2.2**（`SHOT_ABI_MAJOR=2` / `SHOT_ABI_MINOR=2`），只追加。本模板/叠加包的最低要求是 ABI 2.1（broker 自 2.1 起） |
| broker（ABI 2.1 追加的宿主服务） | `shot.host.capabilities`（`ShotHostCapabilitiesV1` + `ShotHostCapabilityV1`）；当前 ABI 2.2 没有新增宿主服务 |
| ABI 2.2 追加的插件能力 | `shot.image_pipeline`（`ShotImagePipelineV1`，由 `capture.pipeline` 提供、经 broker 借用；不是宿主服务；见核心 `docs/CAPTURE.md` §1.2 与 `docs/ABI_POLICY.md` §4.4） |
| 新增的 metadata 字段 | `plugins[].role`（如 `pipeline_host`）、`plugins[].consumes`（接口 id 数组） |
| 构建方式 | 完全复用核心 SDK 的 `cmake/ShotPlugin.cmake` 与 `tools/new_plugin.cmake` |
| 版本校验 | 叠加包与核心包必须**同版本**；核心 SDK 的 `manifest.json` 里有 `"pipeline_sdk": true` 标记 |

> 为什么是叠加包而不是并进核心包：流水线插件是"高级用法"，大多数插件（滤镜/水印/
  配置/订阅者）用不到 broker；把模板、示例与文档单独一个 zip，核心包保持精简，
> 用法上与 OpenCV 叠加包一致（解压 → 把目录放进 SDK 根）。

## 3. 解压与叠加

```text
plugfoundry-pipeline-sdk-0.3.0-win64\        ← 解压本包得到
    pipeline\                                ← 整个目录移动/复制到核心 SDK 根
    README-PIPELINE.txt
```

叠加完成后的核心 SDK：

```text
plugfoundry-sdk-0.3.0-win64\
├── manifest.json                # 其中 "pipeline_sdk": true
├── README.md                    # 核心 SDK 文档（含「Pipeline SDK」章节）
├── docs\                        # 含 PIPELINE.md（broker/role/consumes/新流水线步骤）
├── include\  cmake\  third_party\  templates\  demos\  tools\
└── pipeline\                    # ← 本叠加包
    ├── README.md                # 本文件
    └── templates\pipeline_host\
```

`pipeline/` 不覆盖核心 SDK 的任何文件，卸载时删掉它即可。`pipeline/` 里的模板不是
核心 SDK 的 `templates/`（骨架不同），脚手架要用 `-DTEMPLATES_DIR=<SDK>/pipeline/templates`
显式指定模板根。

## 4. 写一条流水线：五分钟上手

```bat
:: 1) 从模板生成工程（模板在叠加包里，要显式给 TEMPLATES_DIR）
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"
cmake ^
    -DTEMPLATE=pipeline_host ^
    -DTEMPLATES_DIR=C:\sdk\plugfoundry-sdk-0.3.0-win64\pipeline\templates ^
    -DDEST=%USERPROFILE%\src\acme_pipeline ^
    -DPLUGIN_ID=acme.pipeline -DPLUGIN_NAME="ACME 流水线" ^
    -DPLUGIN_DESCRIPTION="演示一条事件驱动的流水线插件" ^
    -DVERSION=1.0.0 -DOWNER=ACME ^
    -P C:\sdk\plugfoundry-sdk-0.3.0-win64\tools\new_plugin.cmake

:: 2) 构建
cmake -S %USERPROFILE%\src\acme_pipeline ^
    -B %USERPROFILE%\src\acme_pipeline\build -G Ninja -DCMAKE_BUILD_TYPE=Release ^
    -DSHOT_SDK_ROOT=C:\sdk\plugfoundry-sdk-0.3.0-win64
cmake --build %USERPROFILE%\src\acme_pipeline\build

:: 3) 装进宿主：build\bin\plugins\acme_pipeline.dll -> 宿主 plugins\ 目录

:: 4) 用通用 CLI 触发（宿主 0.2.0+）
PlugFoundry.exe --publish acme.pipeline.pipeline.request ^
               --data "{\"request_id\":\"r1\",\"value\":3}" ^
               --expect acme.pipeline.pipeline.done --timeout-ms 10000
```

写新产品级流水线的完整步骤（改动点清单、子插件共享接口、多语言、失败语义）见
`templates/pipeline_host/README.md` §5；broker API 与 `role`/`consumes` 的正式语义见
核心 SDK 的 `docs/PIPELINE.md`。

## 5. 核心概念速查

| 概念 | 一句话 | 细节 |
| --- | --- | --- |
| `shot.host.capabilities` | 插件在运行期向宿主索取"别的插件的能力表 + 实例指针" | `docs/PIPELINE.md` §2 |
| `role: "pipeline_host"` | 声明"我会代理消费其它插件能力"（展示 + 加载顺序语义） | `docs/METADATA.md` |
| `consumes: ["shot.image_processor", ...]` | 声明消费哪些接口：提供者先加载；**禁用本插件（入口）时**设置页先确认，确认后宿主先禁用入口、再一并禁用它的阶段子插件；反向禁用子插件不级联、不被拒绝（软依赖，入口运行期报 `capture.failed`） | `docs/METADATA.md` §4 |
| 第三方接口 | 非 `shot.*` 前缀的 id 用于作者自己的子插件（如 `acme.recorder.frame_source`） | `docs/PIPELINE.md` §3 |
| 多入口 | 事件入口（异步通知）+ 插件能力入口（外部插件经 broker 借用你的能力表，如 `capture.pipeline` 的 `shot.image_pipeline`）；是否共用 worker/末端由流水线自己决定 | `docs/PIPELINE.md` §5.3、`docs/CAPTURE.md` §1 |
| 事件驱动 | 请求走事件总线；回调只入队，重活在自己的 worker 线程 | `docs/EVENT_BUS.md` |

仲裁 broker 调用示例（模板 `runChildWorkers()` 的等价片段）：

```cpp
const ShotHostCapabilitiesV1* caps = /* host->query_interface(..., SHOT_HOST_IFACE_CAPABILITIES, 1) */;
const uint32_t n = caps->count(ctx, "acme.recorder.frame_source", 1);
for (uint32_t i = 0; i < n; ++i) {
    ShotHostCapabilityV1 ref{};
    ref.struct_size = sizeof(ref);
    if (caps->get(ctx, "acme.recorder.frame_source", 1, i, &ref) != 0) {
        continue;
    }
    const auto* ops = static_cast<const AcmeFrameSourceV1*>(ref.table);
    ops->acquire(ref.self, &frame);   // self 必须作为能力表函数的第一个参数
}
```

## 6. 验证现状

- 本模板与核心 SDK 一起在 Windows 开发机上做过**离线编译**验证：解压核心包 +
  叠加 `pipeline/`，用 `new_plugin.cmake` 生成工程，MSVC + Ninja Release 构建 exit 0
  （详见 `document/README_SDK.md` 的「验证」小节与发布记录）。
- 模板的 `metadata.json` 写 `abi 2.1` / `requires: ["core>=0.2.0"]`：这是模板的**最低**
  ABI 要求（broker 自 ABI 2.1 起）；当前契约头为 ABI 2.2，校验允许 minor ≤ 头 minor，
  模板写 2.1 仍可编译加载。ABI 2.0 的旧宿主不会加载它（宿主按 `requires` 预筛），这是预期行为。
- 叠加包不含 `PlugFoundry.exe`：插件要真跑起来仍需要与 SDK 同版本（0.2.0+）的宿主；
  离线自检用宿主的 `--test-plugin <dll>`。
- 本文档已按当前契约 ABI 2.2 同步（包含 `shot.image_pipeline` 的多入口说明）；文档同步
  不会自动重建 SDK zip，发布前维护者需重跑 `package_sdk` 重新导出。

## 7. 已知限制

- **只覆盖 Windows SDK**（核心 SDK 目前只导出 win64；模板的 CMake 是跨平台的，
  Linux SDK 落地后命令不变）。
- 模板不绑定任何截图/录屏语义：它是一条"空流水线"骨架，真实业务（抓屏、编码、
  上传）由你借子插件或在自己的 worker 里实现。
- 模板的失败原因是英文短语（不引入语言表以保持最小可编译）；产品插件应按
  `docs/I18N.md` 自带语言表。
- `--publish`/`--expect` 是宿主 0.2.0 的通用 CLI；更老宿主只能用托盘/热键等方式
  触发，且不会加载本模板（`requires: core>=0.2.0`）。
