# pipeline_lite —— 小型流水线（`role: pipeline_host`）

> **一句话需求**：「我要一条自己的流水线：收到我的请求就抓一张屏、保存、告诉我路径。」
>
> **类型**：`role: "pipeline_host"`（不实现任何具名能力，用 `shot.host.capabilities`
> 代理消费 `shot.screen_capture` 与 `shot.image_saver`）
>
> 需要 **宿主 0.2.0+（`shot.host.capabilities` broker 自 ABI 2.1 追加；当前契约 ABI 2.2 兼容）**；
> 只依赖核心 SDK，不需要 OpenCV / vcpkg。

## 1. 它做什么

```text
--publish example.pipeline_lite.request
        │（宿主 main 线程，回调只入队）
        ▼
   worker 线程
    ├─ broker.count/get(shot.screen_capture) → describe → 自己分配 BGRA8 缓冲 → capture
    ├─ broker.count/get(shot.image_saver)    → save（用保存插件自己的配置）
    └─ publish example.pipeline_lite.done {request_id,path,width,height}
        失败时 publish example.pipeline_lite.failed {request_id,stage,reason}
```

这就是宿主 0.2.0 截图流水线（`plugins/capture_pipeline`）的最小版本：**宿主完全不知道
这条流水线存在**，编排全在插件里；也不需要改宿主源码。

```bat
:: 触发一次（在宿主 bin\ 目录里；--publish 会自动等待结果并打印负载）
PlugFoundry.exe --publish example.pipeline_lite.request ^
                --data "{\"request_id\":\"r1\"}" ^
                --expect example.pipeline_lite.done ^
                --fail example.pipeline_lite.failed ^
                --timeout-ms 20000
```

成功时 stdout 会打印类似：

```json
{"height":1600,"path":"C:\\Users\\me\\Pictures\\shot_20261122_131500.png","request_id":"r1","width":2560}
```

失败时 `stage` 是 `"broker"` / `"capture"` / `"save"` / `"worker"`，`reason` 是英文短语。

## 2. 关键设计（照抄时逐条对应）

| # | 要点 | 代码位置 |
| --- | --- | --- |
| ① | metadata 声明 `role: "pipeline_host"` + `consumes`（加载顺序、禁用入口时级联禁用阶段子插件、卸载顺序） | `metadata.json` |
| ② | 事件回调只解析 + 入队（宿主 main 线程不能阻塞） | `onRequest()` / `enqueue()` |
| ③ | 有界队列 + worker 线程（满则丢弃并 WARN） | `workerLoop()` / `kQueueCapacity` |
| ④ | 每次请求重新 `count`/`get`，**不缓存能力表**（提供者可能被热禁用） | `borrowFirst()` |
| ⑤ | 调用能力表第一个参数是 broker 一并交回的 `self` | `captureOps->capture(captureRef.self, ...)` |
| ⑥ | 抓屏用 describe 的尺寸自己分配缓冲（采集插件从不分配图像内存） | `process()` 阶段 1 |
| ⑦ | 保存传 `directory/basename = nullptr` = 用保存插件配置 | `process()` 阶段 2 |
| ⑧ | 退出顺序：先退订 → 停线程 → join（正在处理的那一条会跑完） | `stop()` |

## 3. 能力 / 事件 / 插件形态

| 项 | 值 |
| --- | --- |
| 入口事件 | `example.pipeline_lite.request`（负载可带 `request_id` / `directory` / `basename`） |
| 结果事件 | `example.pipeline_lite.done`（`request_id` / `path` / `width` / `height`） |
| 失败事件 | `example.pipeline_lite.failed`（`request_id` / `stage` / `reason`） |
| `consumes` | `shot.screen_capture`、`shot.image_saver` |
| interfaces | 空数组（流水线插件不实现宿主具名能力） |
| metadata id | `example.pipeline_lite` |

> `consumes` 是**声明，不是权限**：它只影响加载顺序 / 禁用入口时的阶段子插件级联 /
> 卸载顺序；broker 不检查调用方是否声明过。软依赖语义：禁用子插件不级联、不被拒绝，
> 流水线运行期自己报 `capture`/`save` 阶段的失败。

## 4. 构建

```bat
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DSHOT_SDK_ROOT=<SDK 根>
cmake --build build
:: 产物：build/bin/plugins/pipeline_lite.dll
```

也可以从 SDK 里直接拷工程：`cmake -DEXAMPLE=pipeline_lite -DDEST=<目录> -P <SDK>/tools/new_plugin.cmake`。

## 5. 自检

```bat
<宿主安装目录>\PlugFoundry.exe --test-plugin build\bin\plugins\pipeline_lite.dll --json-out selfcheck.json
```

期望 `result = pass`、`summary.fail = 0`（流水线插件按 Generic 加载；自检不启动真实
流水线，只验证 metadata / 模块表 / 列表与事件框架）。

真正跑通要装进宿主 + 有采集/保存提供者（内置插件默认就有）：

```bat
PlugFoundry.exe --publish example.pipeline_lite.request --expect example.pipeline_lite.done ^
                --fail example.pipeline_lite.failed --timeout-ms 20000
```

## 6. 安装与手工验收

1. 关闭宿主，把 DLL 复制到宿主 `bin/plugins/`，启动宿主；
2. 先确认内置 `screen_capture` / `image_saver` 已启用（默认启用）；
3. 跑上面的 `--publish` 命令：exit 0、输出含 `path`；打开该 PNG 确认尺寸正确；
4. 禁用内置采集插件后再触发一次：应收到 `failed` 且 `stage="capture"`（软依赖行为）；
5. 设置页插件页能看到本插件（role `pipeline_host`）；禁用本插件时会先确认并一并禁用
   它的阶段子插件（采集/保存——若它们只被本插件使用）。

## 7. 可改点

- **加图像处理**：在 capture 与 save 之间按 `SHOT_IFACE_IMAGE_PROCESSOR` 枚举全部处理器
  依次 `process`（参考 `plugins/capture_pipeline/src/pipeline_stages.cpp`）；记得把它加进
  metadata `consumes`。
- **换入口**：用 `cli_command_list` / `tray_command_list` / `hotkey_list` 贡献触发入口
  （参考 `action_tray_hotkey`），不要改宿主 CLI；宿主 `--publish` 永远可用。
- **区域截图**：请求负载里加 `region`，capture 前按行裁剪（同样参考 `capture_pipeline`）。
- **自定义保存策略**：请求负载的 `directory`/`basename` 已经透传给保存插件。
- **多帧/录屏**：把单次 capture 换成循环 + 自己的编码器——这是新流水线，不是改本示例。
- **多入口 / 已合成图能力入口**：本示例只做事件入口；若要让别的插件把已拼好的整图交给
  你的公共末端，可像 `capture.pipeline` 的 `shot.image_pipeline` 那样提供自己的具名能力
  （或消费它的 `finalize(self, image, options_json, path, path_size, processors)`），见核心 SDK
  `docs/PIPELINE.md` §5.3 与 `docs/CAPTURE.md` §1.2。消费时 `options_json` 默认传 `nullptr`
  （运行全部处理器）；只有确实要跳过全部处理器时才按次传 `"{\"skip_processors\":true}"`（仍由同一
  worker 串行保存并只发一条事件，`processors=0`）；未知选项/错类型/超长等非法 JSON 会被严格拒绝并返回 `1`。

## 8. 已知限制 / 刻意不做

- 只抓整屏（不做区域裁剪、不做窗口目标选择）。
- 不做图像处理链（保持最小；见「可改点」）。
- 单次请求只抓一张；不排队合并、不去重。
- 失败原因用英文短语（不引入语言表），脚本按 `stage` 字段分类即可。
- 需要宿主 0.2.0+；更老的宿主没有 `shot.host.capabilities`，插件不会被加载
  （`requires: core>=0.2.0` 预筛）。
