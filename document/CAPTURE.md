# 采集流水线（`capture.request` / `shot.image_pipeline` / `capture.done` / `capture.failed`）

这份文档说明"截一张图"从事件或已合成图到落盘的完整链路：`plugins/capture_pipeline` 流水线
插件如何通过宿主能力代理（broker）驱动屏幕采集插件、图像处理插件与图像保存插件。
常规截图走 `capture.request`（整屏 / 区域 / 框选三态）；长截图等**已经自己拼好整图**的
入口通过 `shot.image_pipeline`（ABI 2.2）把已就绪的 BGRA8 整图同步提交给同一条流水线的
公共末端，两条入口共用同一个 worker、处理链与保存器，事件负载与失败语义一致；入口 B 的
`options_json` 默认运行全部处理器，仅按次传 `{"skip_processors":true}` 时跳过处理器（仍照常保存并只发一条事件）。
**改 `plugins/capture_pipeline`、改三个能力插件、改 `--capture` 之前先读这里。**

> **0.2.0 起流水线是插件，不再是宿主的一部分。** 宿主删除了 `Host::CapturePipeline`
> （`include/capturePipeline.h` / `src/capturePipeline.cpp`），也不再订阅 `capture.request`；
> 它只保留通用能力代理 `shot.host.capabilities`（**ABI 2.1 追加**，见 [`PIPELINE.md`](PIPELINE.md)）。
> `--capture` 也不再是宿主内置命令，而是 `capture.pipeline` 通过 `cli_command_list` 贡献的
> **别名**（§7）。旧 ABI 2.0 插件二进制仍可加载。
>
> **当前契约是 ABI 2.2**（`SHOT_ABI_MAJOR=2` / `SHOT_ABI_MINOR=2`）：2.2 只追加了插件提供的
> 能力 `shot.image_pipeline`（`ShotImagePipelineV1`，仍由 `capture.pipeline` 实现），
> **没有新增宿主服务**，也没有改动已有结构体或宿主导入表；宿主运行逻辑不需要认识这个接口
> （broker 只按 id 枚举并回传能力表与 `self`，见 §1.2）。

## 1. 总体结构

宿主自己**不做**任何采集、处理、保存算法，也不认识 `capture.*` 主题：它只按加载顺序把
插件实例暴露给 broker，并分发事件。所有编排逻辑都在 `plugins/capture_pipeline` 里。

| 组件 | 位置 | 职责 |
| --- | --- | --- |
| 流水线 | `plugins/capture_pipeline`（插件 id `capture.pipeline`，`PluginType::Generic`） | 订阅 `capture.request`、自建 worker 线程与队列、经 broker 取三类能力、整屏抓取后按区域裁剪；同时实现 `shot.image_pipeline`，用 `finalize` 同步接受已合成 BGRA8 整图（`options_json` 可按次跳过处理器）并串行执行公共末端；两条入口共用同一个 worker，发布 `capture.done` / `capture.failed` |
| 屏幕采集 | `shot.screen_capture`（`ShotScreenCaptureV1`） | `describe` 报告虚拟桌面几何（物理像素），`capture` 往分配好的缓冲里写整屏像素 |
| 图像处理 | `shot.image_processor`（`ShotImageProcessorV1`） | 原地处理像素（可能 0 个，也可能多个；两条入口共用同一处理链，入口 B 可按次跳过） |
| 图像保存 | `shot.image_saver`（`ShotImageSaverV1`） | 把处理完的图像写成文件，格式/目录/质量/文件名由插件自己的配置决定（两条入口共用） |
| 区域选择 | `plugins/region_selector`（`shot.ui_provider`） | 用户框选/悬停选窗后，再发一条**带 `region`** 的 `capture.request`；不参与流水线执行 |
| 已合成图像入口 | 例如 `plugins/long_capture`（`PluginType::Generic`，`shot.configurable`） | 自己完成选区 / 抓帧 / 拼接与 BGRA8 准备，只在最终保存时经 broker 取 `shot.image_pipeline` 并同步调用 `finalize`（`options_json` 传 `nullptr`=默认全处理器）提交整图；不经过 `screen_capture`、不直接读保存器配置、不自写文件、不发 `capture.*` 事件 |
| 能力代理 | 宿主服务 `shot.host.capabilities`（`ShotHostCapabilitiesV1`） | **通用**：按 interface id 枚举"加载顺序里真实实现了该接口的实例"，不解释表内容；见 [`PIPELINE.md`](PIPELINE.md) |
| 事件总线 | `shot.host.event_bus`（[`EVENT_BUS.md`](EVENT_BUS.md)） | 主题发布/订阅；订阅回调在宿主 main 线程执行 |
| 一次性 CLI | 宿主 `--publish` / `--expect` / `--fail`；`--capture` 是插件贡献的别名 | `cli_command_list` 别名表 + 通用发布/等待（§7） |

流水线有两条入口：**入口 A 是事件入口（异步）**，请求在 main 线程入队；
**入口 B 是能力入口（同步）**，外部插件在自己的非 main 线程把已合成整图交给流水线的
同一个 worker。执行都在 `capture.pipeline` 自己的工作线程上串行发生。

### 1.1 入口 A：`capture.request`（事件入口，异步）

```
capture.request（托盘菜单 / 热键 / region_selector / --capture 别名 / --publish）
        │
        ▼ main 线程分发回调（capture.pipeline 的回调只做：拷贝负载 + 入队，上限 4，满了 warn 丢弃）
capture.pipeline 工作线程（自己线程，一次只处理一张，先进先出）
  ├─ 解析负载（三态，见 §2）
  │    ├─ 整屏请求（空负载 / 非 region 负载）→ 继续抓整屏
  │    ├─ 带合法 region → 抓整屏后按物理像素裁剪（越界夹取）
  │    └─ mode=region 但无 region / region 非法 → 直接忽略：不抓屏、不落盘、不发事件
  ├─ broker count/get("shot.screen_capture", 1, 0) → 加载顺序第一个采集插件
  │    describe() → 按 width/height 分配 BGRA8 缓冲 → capture()
  ├─ 若是带合法 region 的请求：按物理像素从整屏图里裁剪
  └─ 公共末端（§1.3，与入口 B 共用同一份 finalizeImage）
       ├─ broker 枚举全部 shot.image_processor → 按加载顺序逐个 process()（单个失败只 warn）
       └─ broker get("shot.image_saver", 1, 0) → 加载顺序第一个保存插件
            save(directory=NULL, basename=NULL) → 插件按自己的配置落盘并写回最终路径
            ├─ 成功：发布 capture.done {path,width,height,processors}
            └─ 失败：发布 capture.failed {stage:"save",reason}
```

### 1.2 入口 B：`shot.image_pipeline`（已合成图像提交，ABI 2.2）

长截图等入口**已经自己完成采样、拼接和格式准备**，需要的只是截图流水线的公共末端
（默认全部处理器 → 首个保存器 → 发布结果；可按次跳过处理器）。它们不再伪造 `capture.request`，也不再自写
PNG / 自读保存器配置，而是走 `capture.pipeline` 在 ABI 2.2 新增的具名能力
`shot.image_pipeline`（契约见 `include/plugin_api/image_pipeline.h`，登记见
[`ABI_POLICY.md`](ABI_POLICY.md) §4.4）：

- **提供者与获取方式**：`SHOT_IFACE_IMAGE_PIPELINE = "shot.image_pipeline"`，函数表
  `ShotImagePipelineV1`（`struct_size`、`version = 1`、`finalize`）。提供者是
  `capture.pipeline` 插件，**不是宿主服务**：它的 metadata 现在为
  `interfaces: ["shot.image_pipeline"]`、`abi: {major: 2, minor: 2}`，仍是
  `role: "pipeline_host"`、`consumes: ["shot.screen_capture", "shot.image_processor",
  "shot.image_saver"]`。调用方在 metadata `consumes` 中声明 `shot.image_pipeline`
  以获得加载/卸载顺序保护（宿主保证提供者先加载、消费者先销毁），每次保存经
  `shot.host.capabilities` 的 `count`/`get` 实时取第一个可用提供者的表与 `self`
  （不缓存；`self` 原样回传，不得解引用或替换）。broker 只做通用代理，宿主不解释
  `ShotImagePipelineV1` 的内容。
- **调用形态**：`finalize(self, image, options_json, path, path_size, processors)`，**同步阻塞调用方线程**，
  直到本次任务完成（返回 `0`/`3`）或排队阶段被取消（返回 `2`）。`options_json` 是第三个参数
  （`const char*`，在 `image` 之后、`path` 之前），可为 `NULL`；只能在非宿主 main 线程调用
  （典型是外部插件自己的 worker/会话线程）；不得在流水线自己的 worker、处理器回调或保存器
  回调中重入。
- **选项 `options_json`（JSON 选项 v1）**：
  - 可为 `NULL`；空串或纯 ASCII 空白（空格、`\t`、`\n`、`\r`、`\v`、`\f`，即字节
    0x20 / 0x09 / 0x0A / 0x0D / 0x0B / 0x0C）按默认处理。否则必须是以 NUL 结尾的 UTF-8
    **JSON 对象**，字节长度（不含结尾 NUL）上限 **4096**；超过 4096 字节返回 `1`。
  - 仅支持一个 key：`skip_processors`，值必须是 JSON boolean（`true` / `false`；字符串
    `"true"`、数字 `1`、`null` 等都不接受）。`{}` 与 `{"skip_processors":false}` = 默认：
    运行全部 `shot.image_processor`；`{"skip_processors":true}` = 跳过全部处理器（不枚举、
    不调用，`processors=0`，也不产生处理器失败 WARN）。
  - **严格校验**：未知 key、`skip_processors` 非 boolean、非法 JSON（含以 UTF-8 BOM 开头）、
    不是对象、尾随垃圾（JSON 值之后还有非空白内容）、超长，一律按参数非法返回 `1`，**不会
    静默忽略**未知或错误选项；返回 `1` 时不入队、不执行、不发任何 `capture.*` 事件。非法
    options 记一条 WARN（原因，不回显完整输入）；跳过时记 INFO 注明 `skip_processors=true`。
  - **跳过只省略处理器阶段**：仍由同一个 worker 串行执行，仍取**第一个** `shot.image_saver`
    （`directory=NULL`、`basename=NULL`，格式/目录/质量/文件名服从保存器配置）保存，仍只发布
    **一条** `capture.done {path,width,height,processors}`（写回调用方与事件字段的 `processors`
    都是 `0`）或 `capture.failed {stage:"save",reason}`；返回码 `0/2/3` 的语义不变。
  - **所有权与按次选择**：解析在 `finalize` 调用线程、入队前完成，只把解析出的 bool 存进同步
    任务，不保留 `options_json` 指针；该字符串只需在本次调用期间有效，`finalize` 返回后调用方
    无需再保留。选项只影响本次调用、不是全局开关；由调用来源按次决定，默认传 `NULL`（C++
    可写 `nullptr`）运行全部处理器，不要默认跳过。入口 A（`capture.request`）恒运行全部处理器，
    `long_capture` 调用时传 `nullptr`。
- **提交内容**：一张**已拼好、已就绪**的 BGRA8 `ShotImage`。调用方必须提供
  `struct_size`（至少覆盖到 `channels` 字段）、`pixel_format = SHOT_PIXEL_FORMAT_BGRA8`、
  `channels = 4`、非 NULL 的 `data`、`width/height > 0`；`stride` 按 `ShotImage` 契约可为负
  （自底向上）或带行尾填充，但绝对值至少容纳一行有效像素（`width*4`）。`image` 在
  `finalize` 返回前必须保持有效；处理器可原地改像素；流水线不在返回后保留 `image`/`data`/
  `options_json` 指针，也不释放调用方内存。
- **不做的事**：`finalize` **不经过 `shot.screen_capture`、不做裁剪、不做像素格式转换或
  缩放**，只把整图直接交给公共末端（§1.3）。因此它**不用于长截图每帧采集**，也不用于
  录屏逐帧——那些入口自己采样/拼接，只在最终保存时提交一次整图；`long_capture` 每帧仍由
  自带 GDI 采集层 `BitBlt` 抓取并在内存拼接。
- **输出缓冲**：`path` 必须非 NULL 且 `path_size > 0`；入口先写 `path[0] = '\0'`。成功时
  把保存器写回的最终路径拷贝给调用方，必要时截断到 `path_size-1` 并保证 NUL 结尾（打
  WARN）；保存器返回成功但路径为空时沿用现有流水线规则——WARN、仍返回 `0`、`path` 为空串。
  `processors` 可为 NULL；非 NULL 时写入**成功处理的处理器个数**（默认成功为 `0..N`；
  `{"skip_processors":true}` 时恒为 `0`，保存阶段失败时也写入已成功数；参数非法时为 `0`）。
- **返回码与事件**：

| 返回码 | 含义 | 事件 / 副作用 |
| --- | --- | --- |
| `0` | 成功：已执行完处理（或按选项跳过处理器）并保存，最终路径已写回调用方缓冲 | worker 已发布 `capture.done {path,width,height,processors}`；跳过处理器时 `processors=0` |
| `1` | 参数非法：`image`/`path` 为空、`path_size == 0`、`struct_size` 不够、非 BGRA8、通道数 ≠ 4、`data` 为空、宽高 ≤ 0、`\|stride\| < width*4`，或 `options_json` 不合规/超长（未知 key、错类型、非对象、非法 JSON/BOM、尾随垃圾）等 | 不入队、不执行、不发任何事件；`path` 为空串、`processors` 为 0 |
| `2` | 流水线不可用（宿主能力代理缺失）/ 正在停止 / worker 未运行 / 排队阶段被取消 / 入队分配失败 | 未入队或未执行、**不发任何 `capture.*` 事件**；`path` 为空串 |
| `3` | 已执行到保存阶段失败（没有可用保存器或 `save` 返回非 0） | worker 已发布 `capture.failed {stage:"save",reason}`；`processors` 为失败前已成功数 |

  `finalize` 只可能失败在 `save` 阶段：没有可用保存器对应 `capture.error.no_saver_plugin`，
  `save` 返回非 0 对应 `capture.error.save_failed`；`reason` 是当前界面语言的本地化文案。
  处理器返回非 0 只 WARN 并继续，**不算整体失败**、也不计入 `processors`。
  `capture.failed.stage` 仍只有 `"capture"` / `"save"` 两个值：`"capture"` 只来自入口 A 的
  采集阶段，入口 B 不可能产生；能力代理缺失、停止或取消直接返回 `2`，**不发布事件**。
  区分三者：`1` 是调用参数/`options_json` 非法（未入队、未执行），`2` 是流水线不可用/停止/取消
  （未入队或未执行、均不发事件），`3` 是已执行到保存阶段失败（已发 `capture.failed {stage:"save"}`）；
  `0` 成功且已发 `capture.done`（跳过处理器时同样保存并发布，`processors=0`）。

`long_capture` 是入口 B 的第一个消费者：用户按 Enter / 点「保存」后，它在会话线程上把内部
RGBA8 画布转成 BGRA8 `ShotImage`，经 broker 实时取 `shot.image_pipeline` 并调用一次
`finalize`（`options_json` 传 `nullptr`，默认运行全部处理器）；格式（PNG/JPEG）、目录、质量、
文件名全部由当前 `image_saver` 插件的配置决定（`directory`/`basename` 传 NULL），全部
`image_processor` 对最终长图生效，流水线发布唯一一条 `capture.done`（失败时
`capture.failed {stage:"save"}`）。`long_capture` 已删除自有
PNG 保存器与 `stb` 依赖，不再自读 `image_saver` 的目录配置、不再自定固定 PNG 文件名、
不再自发布 `capture.*` 事件。`capture.pipeline` 缺失/禁用时，保存显示本地化
「截图流水线不可用，无法保存长图」，画布丢弃、不落盘、不发事件，没有内置保存器回退。
详见 `plugins/long_capture/README.md` §6。

### 1.3 公共末端（两条入口共用）

入口 A 在采集/裁剪之后（恒按默认运行全部处理器）、入口 B 在调用线程严格校验参数并解析
`options_json`（只把解析出的 `skipProcessors` bool 入队）之后，都进入 `capture.pipeline` 自己的
**同一份** `finalizeImage`（`pipeline_stages.cpp`），由同一个 worker 线程串行执行：

1. **处理**：入口 A 与入口 B 的默认选项（`NULL` / 空串 / 纯 ASCII 空白 / `{}` /
   `{"skip_processors":false}`）都经 broker `count/get("shot.image_processor")`，按加载顺序对同一张
   `ShotImage` 调用**全部**提供者的 `process`（原地改像素；单个返回非 0 只 WARN 并继续；成功个数
   累计到 `processors`）。入口 B 传 `{"skip_processors":true}` 时**整步跳过**：不枚举、不调用任何
   `shot.image_processor`（不产生处理器失败 WARN），`processors=0`；跳过只省这一步，仍进入保存与
   结果发布。0 个处理器也照常保存。
2. **保存**：无论是否跳过处理器，都经 broker 取**第一个** `shot.image_saver`，以 `directory = NULL`、
   `basename = NULL` 调用 `save`——格式、扩展名、保存目录、质量、文件名完全服从保存插件
   自己的配置，`capture.pipeline` 不硬编码 PNG、前缀或目录。
3. **结果**：成功发布 `capture.done {path,width,height,processors}`（跳过处理器时写回调用方与事件
   字段的 `processors` 均为 `0`）；保存阶段失败（没有保存器或 `save` 返回非 0）发布
   `capture.failed {stage:"save",reason}`（文案走插件语言表，key 沿用 `capture.error.*`）。

两条入口共享**同一个 worker 与同一个队列**，因此同一个 `image_processor` / `image_saver`
实例不会被两条入口并发调用；事件格式与语义完全一致。跳过处理器不会绕过队列、换 worker、
跳过保存或减少事件：仍由同一个 worker 串行保存并只发一条 `capture.done` / `capture.failed`。
`capture.done` / `capture.failed`
由**流水线插件的 worker 线程**发布，但事件总线只负责入队，**订阅回调仍然在宿主 main
线程执行**；所以消费方（通知、剪贴板等）没有线程安全问题——入口 B 的调用方也不要自己
再发一条 `capture.done`。

## 2. `capture.request` 的三种负载语义

```json
{"mode":"region","region":{"x":100,"y":200,"width":800,"height":600}}
```

`capture.request` 按负载分成**三态**（与 0.1.0 完全一致，**别改**）：

1. **整屏请求**：空负载，或任何"非 region"的负载（没有 `mode`、`mode` 是其它值、
   JSON 非法等）→ 整屏采集。托盘「截屏」、热键的 `capture`、`--capture` 别名、
   `--publish capture.request` 都是空负载。
2. **区域采集请求**：`mode = "region"` 且 `region` 是**合法对象** → 先抓整屏，再按区域裁剪。
   坐标语义（**与 `screen_capture` 的 `describe` 同一坐标系**）：
   - 单位是**物理像素**，原点 = **虚拟桌面左上角**（不是某块显示器、也不受 DPI 缩放影响）；
   - `x/y/width/height` 必须是**整数**，`width/height` 必须 ≥ 1；
   - **越界夹取**：`x/y` 夹进画面，`width/height` 不超过剩余范围；
   - `capture.done` 的 `width/height` 是**裁剪后**的尺寸，不是虚拟桌面尺寸；
   - 带合法 `region` 的请求不会再被 region_selector 当作框选触发（防自触发循环），
     它只负责采集。
3. **区域框选请求**：`mode = "region"` 但**没有 `region` 对象**，或 `region` 字段非法
   （不是对象、`x/y/width/height` 缺失或非整数、`width/height` ≤ 0）→ **流水线直接忽略**：
   **不抓屏、不落盘、不发 `capture.done` / `capture.failed`**，只记一条 debug 日志
   （"交给 region_selector"）。**事件本身照常分发给其它订阅者**——`plugins/region_selector`
   就是靠它弹出框选覆盖层的；用户确认后它再发一条**带合法 `region`** 的请求，进入第 2 态。
   - 这是"两段式区域截屏"：第 3 态是"请开始框选"，第 2 态才是"按这个区域采集"。
   - 以前缺 `region` 时流水线会把它当成整屏采集（用户可感知：每次区域截屏多存一张
     全屏图）；现在按第 3 态直接忽略，这个 bug 已经修掉。
   - `region_selector` 没加载 / 被禁用时，第 3 态请求只是没人弹框选（不会误采集）。

`mode` 是其它值：info 日志 + 按第 1 态（整屏）处理，向前兼容（以后加新 mode 时老流水线
不报错）。负载不是合法 JSON 对象：warn + 按第 1 态（整屏）处理。

`region_selector` 发布的区域也是物理虚拟桌面像素：`region.x = 覆盖窗口屏幕位置 +
窗口内光标位置 − 虚拟桌面原点`（详见 `plugins/region_selector/README.md` §4）。

**悬停窗口与单击截窗**：覆盖层显示后用 `EnumWindows` + `GetTopWindow/GW_HWNDNEXT` 的真实
Z 序找光标下的顶层窗口（排除覆盖层自身、不可见、最小化、DWM cloaked、`WS_EX_TOOLWINDOW`、
完全在虚拟桌面外的窗口），矩形优先 `DwmGetWindowAttribute(DWMWA_EXTENDED_FRAME_BOUNDS)`
（去掉 Win10/11 的不可见边框）；坐标是物理像素。鼠标移到别的窗口时预选框用约 100ms 的
指数平滑跟过去，显示首帧直接等于目标；**单击**（位移 ≤4px 且按住 ≤400ms）把该窗口矩形
作为 region 发起采集（进入上面第 2 态）；**拖动**超过阈值后改为普通选区，不做窗口吸附、
不做动画。四角用主题色（`core/theme_color`）画折角。**不做子控件级命中**（UIA）。

## 3. 流水线插件的执行细节

- **入口**：`plugins/capture_pipeline` 在 `create()` / `destroy()` 里订阅 / 退订
  `capture.request`（`PluginType::Generic` 没有 `init/deinit`）。普通请求的回调只做
  "拷贝负载 + 入队"，不阻塞 main 线程。同时它在 `shot_module_entry` 的能力目录里暴露
  `shot.image_pipeline` 的静态 `ShotImagePipelineV1` 表（`finalize`），供外部插件经 broker
  同步提交已合成整图（§1.2）；这条路径在调用方自己的线程上严格校验参数与 `options_json`（只把
  解析出的 bool 挂进任务，不保留字符串指针）、入队并等待。
- **队列**：普通异步 `capture.request` 上限 **4** 条（串行执行，一张 4K 图几百毫秒，队列
  再长只会让用户觉得点了很久才响应）。满了**丢弃该请求并 WARN**（日志写明上限）；被丢弃
  的请求不会产生任何 `capture.*` 事件。**同步 `finalize` 任务也在同一个队列里，但不占这
  4 条上限、不设上限、绝不因队列满被丢弃**（入队分配失败按不可用返回 `2`）。两种任务按
  入队顺序在同一个 worker 上串行执行。
- **线程**：插件自建一个 worker 线程，一次只处理一个任务（普通请求或同步任务）、先进先出；
  插件**不持有**宿主生命周期锁，靠"消费方先于提供者卸载"的顺序保证执行期间提供者还在
  （§6、§8）。
- **能力获取**：每次执行都经 broker 重新 `count/get`，不缓存表指针；"加载顺序"就是 broker
  的枚举顺序（宿主插件加载顺序，含依赖拓扑排序）。
- **处理器**：两条入口共用 §1.3 的处理器阶段；入口 A 恒运行全部处理器，入口 B 默认
  （`options_json` 为 `NULL`/空串/纯 ASCII 空白/`{}`/`{"skip_processors":false}`）也运行全部，
  只有 `{"skip_processors":true}` 整步跳过（不枚举、不调用、`processors=0`）。同一张 `ShotImage`
  上按加载顺序原地处理，顺序会影响结果；v1 不做并行处理，同一处理器实例不会被并发调用。
- **保存**：两条入口（包括跳过处理器时）共用 §1.3 的保存阶段：仍由同一个 worker 串行取第一个
  保存器、`directory/basename` 均传 `NULL`，不覆盖保存器配置并只发一条结果事件；同步入口的
  返回码与保存失败事件见 §1.2。
- **同步任务返回码**：`0` 成功且已发 `capture.done`（跳过时 `processors=0`）、`1` 参数或
  `options_json` 非法（未入队、未执行、不发事件）、`2` 流水线不可用/停止/取消（未执行、不发事件）、
  `3` 保存阶段失败（已发 `capture.failed`）。完整语义见 §1.2；队列/等待/停止细节见 §8.1。
- **日志**：插件统一用 `[capture.pipeline]` 前缀（成功时 `已保存 <path>（WxH，N 个处理器生效）`），
  同步路径另有 `image_pipeline` 入队/完成日志；非法 `options_json` 记 WARN（原因，不回显输入），
  跳过处理器记 INFO 注明 `skip_processors=true`，成功日志的 `processors` 为 `0`；同样使用该前缀，
  便于脚本与排错按前缀过滤。
- **i18n**：插件名/描述、托盘文案、失败原因（zh-CN / en-US）由插件自己的语言表提供；
  失败原因的 key 沿用旧宿主的 `capture.error.*` 命名（便于旧语言包继续命中），
  但**这些 key 现在归 `capture.pipeline` 所有**，宿主 i18n 已删除它们。两条入口的
  `capture.failed.reason` 都按当前界面语言解析。

## 4. 事件主题与负载

| 主题 | 方向 | 负载 |
| --- | --- | --- |
| `capture.request` | 任意插件/UI（托盘、热键、region_selector、CLI 别名、`--publish`）→ `capture.pipeline` | 空 = 整屏；或 JSON：`{"mode":"region","region":{"x":0,"y":0,"width":800,"height":600}}`，语义见 §2 |
| `capture.done` | `capture.pipeline`（worker 线程）→ 所有订阅者（普通 `capture.request` 与 `shot.image_pipeline::finalize` 两条入口共用） | JSON：`{"path":"...","width":1920,"height":1080,"processors":2}`；`width/height` 是**最终图像**尺寸（区域截图时是裁剪后的；长截图是提交给公共末端的整图尺寸） |
| `capture.failed` | `capture.pipeline`（worker 线程）→ 所有订阅者（两条入口共用；同步入口只可能报 `stage:"save"`） | JSON：`{"stage":"capture","reason":"没有可用的屏幕采集插件"}` 或 `{"stage":"save","reason":"..."}` |
| `app.quit` | 任意插件 / 宿主 `--quit` → 宿主 | 空；宿主收到后退出主循环 |

`capture.failed` 的 `stage` 只有两个值（**仍只有两个，不要新增**）：

- `"capture"`：**仅入口 A**——没有采集插件、`describe`/`capture` 失败、尺寸/像素格式非法等；
- `"save"`：**两条入口共用**——没有保存插件、`save` 返回非 0。`shot.image_pipeline::finalize`
  只在保存阶段失败（返回 `3` 并发布该事件）；流水线不可用/正在停止/worker 未运行/排队被
  取消（返回 `2`）或参数非法（含 `options_json` 非法/超长，返回 `1`）时**不发任何 `capture.*` 事件**。

`capture.done` 的 `processors` 是**成功处理过这张图**的处理器个数（失败的只记 warn，
不计入）；普通截图与默认同步提交的整图用同一规则计数，因此长图的 `processors` 也可能是
`0..N`；同步入口显式传 `{"skip_processors":true}` 时处理器整步跳过，写回调用方与事件字段的
`processors` 都是 `0`。`path` 可能为空（保存插件返回成功但没写回路径，只记 warn，不判失败；
同步入口此时仍返回 `0`、`path` 为空串）。
两个负载都是纯通知：没有"确认/重试"机制，队列满时事件会丢
（见 [`EVENT_BUS.md`](EVENT_BUS.md) §5），但文件已经落盘。

**像素不进总线**：`capture.done` 只带路径与尺寸。需要画面数据的功能（剪贴板、
通知缩略图）从文件读，不靠事件总线传大对象。

> 主题的所有者从宿主换成了 `plugins/capture_pipeline`，但**负载 schema 与 stage 字符串与
> 0.1.0 完全一致**，所以 clipboard / notify 等消费方无需改动。`long_capture` 自 ABI 2.2 起
> 只消费流水线发布的 `capture.done` / `capture.failed`，不再自己发布这两条事件。

## 5. 相关能力的职责边界

### 5.1 屏幕采集：`shot.screen_capture`

两段式设计：**插件从不分配图像内存**。

| 函数 | 流水线插件做什么 | 采集插件做什么 |
| --- | --- | --- |
| `describe(self, out)` | 提供填好 `struct_size` 的输出结构 | 填 `width` / `height` / `origin_x` / `origin_y` / `pixel_format` |
| `capture(self, dst)` | 按 `pixel_format` 分配缓冲并填好 `ShotImage` | 只写像素；不得改结构体字段、不得保存 `dst`/`data` |

- v1 只定义 `SHOT_PIXEL_FORMAT_BGRA8`（4 字节/像素）。流水线把 `stride` 填成
  `width*4`、`channels` 填成 4，插件必须**按行寻址**（`stride` 可能是负值，表示自底向上）。
- **几何与像素都是物理像素**：`width/height` 是多显示器合成的虚拟桌面总尺寸，
  `origin_x/origin_y` 是内容左上角在系统坐标里的位置（多显示器时可能为负）。
  流水线不按 `origin` 二次平移——区域坐标本身就定义在"虚拟桌面左上角"这个原点上（见 §2）。
- 混合 DPI 实测（本机 150% 主屏 2560x1600 @0,0 + 100% 副屏 1024x768 @2560,0）：
  虚拟桌面是 **3584x1600 物理像素**；DPI-unaware 线程会看到 3584x1067 这类逻辑尺寸。
  采集插件在平台层入口临时把**调用线程**的 DPI 上下文提升到
  `PER_MONITOR_AWARE_V2`（运行期解析，失败只 warn、按原上下文继续，返回前恢复），
  所以不依赖宿主进程的 DPI 声明；宿主自己也已在最早阶段声明 per-monitor v2（见
  [`SETTINGS.md`](SETTINGS.md) §6.1）。
- **负 origin 未实机验证**：公式全程有符号（`GetSystemMetrics` → 契约 `int32_t` →
  `BitBlt` 的 `int` 源坐标），本机两块屏都在主屏右侧，origin 为 `(0,0)`。
- **光标合成（可选）**：`plugins/screen_capture` 同时实现 `shot.configurable`，配置项
  `include_cursor`（BOOL，默认 `"1"`）。开启时插件在 `BitBlt` 之后、读回像素之前用
  `GetCursorInfo` + `GetIconInfo` + `DrawIconEx` 把**当前**鼠标光标画进整屏位图：屏幕坐标
  先减 `origin_x/origin_y` 换算成图像坐标、再减图标热点；光标此刻不可见
  （`CURSOR_SHOWING` 未置位）就不画，部分落在虚拟桌面外时由 `DrawIconEx` 自然裁剪。
  取光标信息 / 绘制失败只 WARN，**抓屏仍算成功**（`capture` 返回 0，只是没有光标）。
  配置值在每次抓屏前读一次快照，抓屏期间改设置只影响下一张图。
- 返回码：`0` 成功；`1` 当前没有可采集的屏幕；`2` 参数非法；`3` 系统调用失败。
  流水线对任何非 0 都发布 `capture.failed`，不会使用 `dst` 的内容。
- 缺 `describe` 或 `capture` 的实例**不会被 broker 当作采集提供者**（`query_interface`
  返回的不完整表由插件侧判空，宿主不解释表内容）。
- **能力回调运行在流水线插件的 worker 线程上**（不是 main 线程）：插件实现不要再假设
  "永远在宿主主线程"，不要直接碰 UI；与 `set_config`（main 线程）共享状态时要自己做同步。

### 5.2 图像保存：`shot.image_saver`

保存策略全部在插件侧，宿主与流水线都不硬编码格式、扩展名、目录布局：

- `directory` / `basename` 是**本次调用的覆盖参数**：传 `NULL` 表示"用插件自己的
  配置"（流水线与 `--capture` 别名都传 `NULL`）；设置页"另存为"这类功能才传非空值。
- `basename` 不含扩展名；扩展名由保存插件按自己的格式追加。
- `path` 由调用方（流水线插件）提供（v1 固定 1024 字节，NUL 结尾）；插件成功时把最终
  路径写进去，长度不够返回 `2`。路径只用于日志与事件负载，流水线不解析它。
- 返回码：`0` 成功；`1` 参数非法；`2` path 缓冲不足；`3` 保存失败。
- 与采集一样，`save` 在流水线插件的 worker 线程上被调用（普通 `capture.request` 与
  `shot.image_pipeline::finalize` 两条入口都在该线程调用同一个保存器实例）。

### 5.3 图像处理：`shot.image_processor`

处理插件只负责**原地修改像素**，不决定采集范围、保存位置或是否保存：

- 两条入口共用 §1.3 的处理器阶段，都在 `capture.pipeline` 的 worker 线程上串行执行：入口 A 与
  入口 B 的默认选项按 broker 加载顺序调用**全部**提供者；仅入口 B 传 `{"skip_processors":true}`
  时整步跳过（不枚举、不调用任何处理器，`processors=0`，见 §1.2/§1.3）。每个处理器收到的都是
  同一张 BGRA8 `ShotImage`，不得修改 `width/height/stride/data/channels/pixel_format` 等结构体
  字段，只能改 `data` 指向的像素。
- 必须按 `stride` 逐行寻址：像素格式 BGRA8、`channels == 4`；`stride` 可为负（自底向上）
  或大于 `width*4`（行尾填充），但一行的有效像素只有 `width*4` 字节；不得假定 `data`
  是紧凑连续缓冲，也不得写入行尾填充或越界。
- 返回 `0` = 处理成功、`processors` 计数加一；返回非 0 只 WARN 并继续用当前图像往下走，
  **不算整体失败**、不计入 `processors`。0 个处理器、或全部处理器都失败时仍照常进入保存阶段。
- 处理器在流水线 worker 上同步执行，不做 UI / 不做长阻塞；与 `set_config`（宿主 main 线程）
  共享的状态要自行同步。处理器失败不影响长图/普通截图是否保存，只影响 `processors` 计数。
- 长截图的最终整图默认经过这条处理链（`long_capture` 调 `finalize` 时 `options_json` 传 `nullptr`，
  运行全部处理器）；只有调用来源确实需要时才按次传 `{"skip_processors":true}` 跳过处理器（仍照常
  保存并只发一条事件，`processors=0`）。每帧采集/拼接不经过处理器，只有最终保存一次。

### 5.4 图像流水线：`shot.image_pipeline`

`shot.image_pipeline`（`ShotImagePipelineV1`，ABI 2.2 追加）是 `capture.pipeline` 提供给
其它插件的能力表，**不是宿主服务**；它只做"已就绪 BGRA8 整图 → 公共末端"这一段：

- 唯一操作 `finalize(self, image, options_json, path, path_size, processors)` 同步阻塞调用方线程，
  经 broker 借到提供者后调用；`self` 原样回传，函数表/`self` 每次保存重新取，不缓存。
- `options_json`（JSON 选项 v1，`image` 之后、`path` 之前的第三个参数）：可为 `NULL`；空串、纯 ASCII
  空白、`{}` 或 `{"skip_processors":false}` = 默认运行全部 `shot.image_processor`；仅
  `{"skip_processors":true}` = 跳过全部处理器（不枚举、不调用，`processors=0`），但仍由同一个 worker
  串行取首个 `shot.image_saver`（`directory=NULL`、`basename=NULL`，格式/目录/质量/文件名服从保存器
  配置）保存，并照常只发一条 `capture.done` 或 `capture.failed {stage:"save"}`。跳过只省处理器阶段，
  不省 saver、事件或串行语义。
- 非 `NULL` 的 `options_json` 必须是以 NUL 结尾、≤ **4096** 字节（不含结尾 NUL）的 UTF-8 JSON
  **对象**，只支持 `skip_processors` 且值必须是 JSON boolean；未知 key、错类型、非对象、非法 JSON
  （含以 UTF-8 BOM 开头）、尾随垃圾、超长一律严格拒绝：返回 `1`，不静默忽略。
- 入参校验（BGRA8、4 通道、非空 `data`、宽高 > 0、`|stride| >= width*4`、`path` 非 NULL 且
  `path_size > 0`、`struct_size` 足够，以及 `options_json` 合规）失败返回 `1`，不入队、不执行、不发
  事件。校验通过后进入与入口 A 相同的队列/worker 和 §1.3 的公共末端；不采集、不裁剪、不转换格式、
  不缩放。
- 返回码与事件：`0` = 成功且已发 `capture.done`（跳过处理器时同样保存并发布，`processors=0`）；
  `1` = 参数/`options_json` 非法（未入队、未执行、不发事件）；`2` = 流水线不可用/正在停止/未运行/
  排队被取消（未入队或未执行、不发 `capture.*` 事件）；`3` = 已执行到保存阶段失败且已发
  `capture.failed {stage:"save"}`。处理器单个失败不算整体失败。
- 返回前把最终路径写入调用方缓冲（可能截断并保证 NUL）；成功但保存器未写回路径时 `path` 为空串、
  仍返回 `0`；`processors` 写入成功处理的处理器个数（默认成功 `0..N`；`skip_processors=true` 恒为
  `0`；失败时也写已成功数；参数非法时为 `0`）。
- `options_json` 只在本次调用期间借用：解析在调用线程、入队前完成，流水线只保留解析出的 bool，
  `finalize` 返回后调用方无需再保留该字符串。选项只影响本次调用，由调用来源按次决定，默认传
  `NULL`/`nullptr` 运行全部处理器，不要默认跳过。
- 调用方必须保证 `image`/`data` 在 `finalize` 返回前有效；流水线不保留 `image`/`data`/`options_json`
  指针、不释放调用方内存、不负责把 RGBA8 转成 BGRA8（调用方自行准备，如 `long_capture` 把最终画布
  转 BGRA8 连续缓冲后提交）。
- 线程/停止语义见 §8.1；完整契约见 `include/plugin_api/image_pipeline.h` 与
  [`ABI_POLICY.md`](ABI_POLICY.md) §4.4。

## 6. 执行顺序、失败语义与启停保护

| 阶段 | 取哪些实例 | 失败语义 |
| --- | --- | --- |
| 入口校验 | 入口 A：事件回调（main）；入口 B：`finalize`（调用方线程） | A 只拷贝负载入队（满 4 条 WARN 丢弃，无事件）；B 参数或 `options_json` 非法直接返回 1（不入队、不执行、无事件；`path` 空串、`processors=0`），不可用/停止/取消返回 2（无事件） |
| 解析 region（三态，仅入口 A） | —— | 空 / 非 region：整屏；合法 region：裁剪；**mode=region 但无 region / region 非法：整条请求被忽略**（不算失败，不抓屏、不落盘、不发事件） |
| 采集（仅入口 A） | broker 枚举顺序里的**第一个** `screen_capture` | 直接发布 `capture.failed(stage="capture")`，不进入后续阶段；入口 B 提交的是已合成整图，**不经过此阶段** |
| 裁剪（仅入口 A） | `capture.pipeline` 自己（不调插件） | 越界夹取；裁剪不出有效像素（内部防御路径）warn 后按整屏继续，不算失败；入口 B **不裁剪** |
| 处理（两条入口共用） | broker 枚举顺序里的**所有** `image_processor`（入口 A 恒全部；入口 B 默认全部，仅 `{"skip_processors":true}` 整步跳过：不枚举、不调用、`processors=0`） | 单个处理器失败：warn 后**继续**用当前图像往下走，不计入 `processors`，不算整体失败；0 个处理器也照常保存；跳过处理器仍照常保存（§1.3） |
| 保存（两条入口共用，包括跳过处理器时） | broker 枚举顺序里的**第一个** `image_saver`（`directory`/`basename` 均为 `NULL`） | 发布 `capture.failed(stage="save")`；入口 A 结束本次采集，入口 B 令 `finalize` 返回 `3` |

- "broker 枚举顺序"= 宿主插件加载顺序（目录扫描 + 依赖拓扑排序后的创建顺序）；同一类型内
  就是注册顺序。**新增/替换提供者不需要改宿主**，第一个生效、其余作为热禁用后的替补。
- 两条入口共用同一份公共末端（`finalizeImage`）与同一个 worker；处理器/保存器的同一实例
  不会被常规请求和同步提交并发调用。处理器原地修改同一张 `ShotImage`，顺序会影响结果；
  v1 不做并行处理。
- 跳过选项只省略处理阶段：仍由同一个 worker 串行执行、仍取第一个保存器、仍只发一条
  `capture.done`（跳过时 `processors=0`）或 `capture.failed`；`options_json` 只对本次 `finalize`
  生效，由调用来源按次选择，默认 `NULL`/`nullptr` 运行全部处理器，不要默认跳过（`long_capture`
  即传 `nullptr`）。
- 任何阶段失败都只影响**这一次采集/提交**：插件继续运行，等下一次 `capture.request` 或
  `finalize` 调用。
- 保存成功但插件没写回路径（空串）只警告，不把这次采集判失败；`capture.done`
  的 `path` 可能为空（入口 B 仍返回 `0`）。
- `capture.failed.stage` 仍只有 `capture` / `save`：入口 B 只在 `save` 阶段失败（返回 `3`）；
  流水线不可用/正在停止/排队取消在 `finalize` 里直接返回 `2`，不入队执行、不发事件。
- 普通 `capture.request` 的失败语义（三态、采集阶段、裁剪回退、队列满丢弃）与 0.2.0 一致。

**启停保护与入口级联（`consumes` 语义的落点）**：`plugins/capture_pipeline` 的 metadata 声明

```json
{"id":"capture.pipeline","role":"pipeline_host",
 "interfaces":["shot.image_pipeline"],
 "consumes":["shot.screen_capture","shot.image_processor","shot.image_saver"],
 "requires":["core>=0.2.0"],
 "provides":[]}
```

> `capture.pipeline` 依赖 0.2.0 才有的 `shot.host.capabilities`，所以 `requires` 写
> `core>=0.2.0`：宿主太旧时整插件不加载，而不是加载后每次截图都失败。新写的流水线插件
> 同理，离不开 broker 就写 `core>=0.2.0`。它自己的 `interfaces` 现在声明 ABI 2.2 追加的
> `shot.image_pipeline`（供外部插件同步提交整图）；`consumes` 仍是它借用的三类阶段能力，
> 不变；metadata 顶层 `abi` 写 `{major: 2, minor: 2}`（当前契约）。消费方
> `plugins/long_capture` 在自己的 metadata 里
> 声明 `consumes: ["shot.image_pipeline"]`。

于是宿主保证（完整语义见 [`PIPELINE.md`](PIPELINE.md) §3、[`METADATA.md`](METADATA.md) §4.4）：

1. **加载顺序**：三个提供者插件（metadata `interfaces` 含这些 id 的）一定排在
   `capture.pipeline` 之前创建；
2. **入口禁用级联**：`capture.pipeline` 是入口/父插件，`screen_capture` / 图像处理器 /
   `image_saver` 是它消费的**阶段子插件**。用户禁用 `capture.pipeline` 本身时，设置页先弹
  确认框（「一并禁用」/「回退」）；确认后宿主**先禁用入口**——它先走 `destroy`（退订、
   置停止、取消未执行的同步任务并唤醒等待者、`join` 在途任务、等所有 `finalize` 调用离开
   ——见 §8.1）——再一并禁用它的阶段子插件，不会出现"流水线还在、采集插件已经没了"的
   半坏状态。**`script.host`（`role == "script_host"`）即使声明提供
   `shot.image_processor` 也不在阶段子插件集合里**——禁用入口不会连带关掉脚本宿主，用户的
   动作脚本 / 托盘 / 热键贡献照常保留（该排除只作用于级联与 `dependents` 展示，script_host
   仍按普通插件参与加载顺序、逆序卸载与热重扫的消费者保护）。直接调
   `shot.host.plugin_registry::set_enabled("capture.pipeline", 0)` 同样级联。**反向是软
   依赖**：禁用 `screen_capture` / 处理器 / `image_saver` 不被拒绝、也不连带禁用入口，
   下次采集由入口发布 `capture.failed`（`no_capture_plugin` / `no_saver_plugin` 等）；
   `plugin.error.required_by` 不再产生。级联启用不受影响。`long_capture` 等 `shot.image_pipeline`
   的消费方不是 `capture.pipeline` 的阶段子插件（它们不提供 `capture.pipeline` 所消费的
   接口），禁用 `capture.pipeline` 不会级联禁用它们；它们留在已加载列表里，最终保存按
   "不可用"报本地化错误，不落盘、不发事件；
3. **卸载顺序**：宿主退出 / 热卸载时按**逆加载顺序**销毁实例——消费者先死（`capture.pipeline`
   的 `destroy` 退订、置停止、取消排队同步任务、丢弃未开始的请求、`join` worker，正在执行的
   那张/那个同步任务走完并唤醒调用方再返回，且等所有 `finalize` 调用离开对象），提供者后死。
   所以采集执行期间用到的能力表不会在脚下被卸掉。`long_capture` 用 `consumes:
   ["shot.image_pipeline"]` 声明消费 `capture.pipeline` 提供的能力：提供者先加载、消费者先
   销毁，最终保存的 `finalize` 执行期间 `capture.pipeline` 不会先被卸掉。

**降级路径**：

- `capture.pipeline` 没加载 / 被禁用：没有任何插件订阅 `capture.request`，截图功能整体消失；
  `--capture` 别名也随之消失（宿主查不到 `cli_command_list` 条目 → 未知参数 exit 2）；
  `--publish capture.request --expect capture.done` 会**超时**（exit 1）。`long_capture`
  仍可启动选择与滚动会话，但最终保存显示本地化「截图流水线不可用，无法保存长图」（英文界面
  显示对应译文），画布丢弃、**不落盘、不发 `capture.*` 事件**，不回退自写 PNG。
- 没有采集插件 / 没有保存插件：流水线发布 `capture.failed` 并写日志，**插件不崩、宿主不退出**。
  没有保存器时入口 B 的 `finalize` 返回 `3` 并已发布 `capture.failed {stage:"save"}`；
  能力代理缺失时返回 `2`、不发事件。
- 热禁用"第一个"采集/保存插件：禁用子插件**不会被拒绝、也不连带禁用入口**（软依赖）；
  加载顺序里的下一个同类插件顶上，没有替补就按"没有插件"失败（`capture.failed`）。
- `region_selector` 被禁用：第 3 态请求无人响应，不会误采集。
- 事件订阅在插件 `create` 建立、`destroy` 第一步退订：保证回调不会再落到已卸载的插件上。

## 7. 一次性采集 CLI

宿主保留**通用**的一次性通道（零截图知识）；截图相关的命令由插件贡献。

### 7.1 宿主原生命令

```
PlugFoundry --settings                                          打开设置页后常驻
PlugFoundry --quit                                              发布 app.quit 后退出
PlugFoundry --publish <topic> [--data <json>] [--expect <topic[,topic]>]
           [--fail <topic[,topic]>] [--timeout-ms N]            发布并等待
PlugFoundry --test-plugin <dll> ...                             插件自检（见 PLUGIN_TEST.md）
PlugFoundry --help / -h
```

`--publish` 语义：初始化宿主（含加载插件）→ 订阅 `--expect` / `--fail` 主题 → 发布
`--publish` 指定的主题（`--data` 原样作为负载，缺省空）→ 主循环
`dispatchEvents + tick + waitForActivity`：

- 任一 `--expect` 主题命中：把该事件 payload **原样 JSON 一行**打印到 stdout，退出码 `0`；
- `--fail` 主题命中：退出码 `1`（错误原因由订阅方/插件日志给出）；
- 超时（`--timeout-ms`，默认 **60000**）：退出码 `1`；
- 参数非法 / 未知别名：退出码 `2`；`--help` 退出码 `0`。

一次性模式**不进入常驻**，但和 0.1.0 的 `--capture` 一样会**派发本轮事件**：clipboard /
notify 这类订阅者在同一个分发轮次里照常收到 `capture.done`，所以"截一张 → 写剪贴板/发通知"
仍然成立。要多主题就逗号分隔（`--expect capture.done,other.topic`）。

### 7.2 别名：`--capture` 是插件贡献的，不是宿主内置

宿主遇到不认识的 `--<name>` 时，读插件贡献的列表 `cli_command_list`（[`LISTS.md`](LISTS.md)
§5.7）找 `id == name` 的条目，按条目里的 `event` / `data` / `expect` / `fail` / `timeout_ms`
执行（等价于 `--publish`）。`--settings` / `--quit` / `--publish` / `--test-plugin` / `--help`
不走别名表。

`plugins/capture_pipeline` 贡献（`data` 是 JSON 文本）：

| 别名 | 发布 | 负载 | 等待 |
| --- | --- | --- | --- |
| `--capture` | `capture.request` | 空 | `capture.done` / 失败 `capture.failed`，默认超时 |
| `--capture-region` | `capture.request` | `{"mode":"region"}` | 同上，超时 120000ms |
| `--region` | 同上（别名） | 同上 | 同上 |
| `--window` | 同上（别名；窗口截图靠 region_selector 悬停吸附） | 同上 | 同上 |

`plugins/long_capture` 另贡献 `--long-capture`（发布 `long_capture.start`，等待
`capture.done` / `capture.failed`，超时 300000ms）。长截图的最终保存经 `shot.image_pipeline`
（§1.2）：需要 `capture.pipeline` 已加载且启用；它缺失/禁用时 `long_capture` 不落盘、
不发 `capture.*` 事件（别名等待会超时），HUD 显示本地化错误。

**重要差异**：`--capture` 等别名只在该插件**已加载且启用**时存在。禁用 `capture.pipeline`
或删掉插件后，`PlugFoundry --capture` 就是"未知参数"（退出码 `2`），不会像 0.1.0 那样
返回采集失败的 `1`；脚本/用户此时应改用 `--publish`（超时 `1`）或先检查插件状态。

### 7.3 常用写法

```bash
cd build/Windows/bin

# 整屏截一张：打印 capture.done 的 JSON（{"path":...,"width":...,"height":...,"processors":...}）后退出
./PlugFoundry.exe --publish capture.request --expect capture.done --fail capture.failed

# 区域截图（region 由 region_selector 提供时用不带 region 的三态请求）
./PlugFoundry.exe --publish capture.request --data '{"mode":"region"}' --expect capture.done --fail capture.failed

# 按指定物理像素区域截（跳过框选；x/y/width/height 是虚拟桌面坐标）
./PlugFoundry.exe --publish capture.request --data '{"mode":"region","region":{"x":0,"y":0,"width":800,"height":600}}' \
  --expect capture.done --fail capture.failed --timeout-ms 30000

# 别名（需要 capture.pipeline 已加载）
./PlugFoundry.exe --capture          # 整屏
./PlugFoundry.exe --capture-region   # 框选
./PlugFoundry.exe --window           # 悬停选窗
./PlugFoundry.exe --long-capture     # 长截图（Windows，需 long_capture 启用；最终保存依赖 capture.pipeline）
./PlugFoundry.exe --quit             # 让正在常驻的宿主退出
```

解析 `--publish` 的 stdout 时**只取最后一行非空输出**（日志走 stderr / host.log，不进 stdout
的 payload 行）。失败排查看 `%LOCALAPPDATA%\PlugFoundry\logs\host.log` 里 `[capture.pipeline]`
前缀的行。

## 8. 线程模型

```
main 线程                                              capture.pipeline worker 线程
  capture.request 回调（插件 create 时注册）              等待队列条件变量
    └─ 拷贝负载 + 入队（异步请求上限 4，满了丢弃） ────▶ 取一个任务（与同步任务同一 FIFO，串行）
  --publish / 别名：CLI 已订阅 expect/fail                 ├─ 入口 A：broker 取表 → 采集 → 裁剪 → 公共末端
    主循环 dispatchEvents + tick + waitForActivity         ├─ 入口 B：调用方提交的已就绪整图 → 公共末端
  dispatchEvents()（订阅回调仍在这里：剪贴板/通知/CLI）       └─ 发布 capture.done/failed（只入队）
  --test-plugin 等一次性模式同样走 main 分发                  → 写回结果，notify 等待的 finalize 调用方

外部插件 worker/会话线程（如 long_capture 最终保存）
  broker 取表 → 严格校验参数/options_json（只留 bool）→ finalize(self, image, options_json, path, size, &processors)
    └─ 校验/解析在调用线程入队前完成，在锁内挂入同一个队列（不占异步上限 4、不丢弃）──▶ 同上

退出：宿主 unloadAll（逆序）→ 先销毁 long_capture 等消费者，再销毁 capture.pipeline
  destroy/stop：退订 → 置停止 → 取消未执行的排队同步任务并唤醒等待者 → 丢弃未开始的异步请求
                → join worker（在途的同步任务走完、发布事件并唤醒调用方）
                → 等所有 finalize 调用离开对象（m_activeFinalizers 归零）→ 释放状态
```

- **main 线程**：事件分发、`tick`（插件启停、配置落盘）、等待活动。所有订阅回调只在
  main 线程执行。
- **worker 线程**：属于 `capture.pipeline` 插件；一次只处理一个任务（普通 `capture.request`
  或同步 `finalize`），按入队顺序先进先出；期间不等待 main 线程（发布事件只入队、日志
  非阻塞），所以"main 等 worker"（退出/禁用时的 `join`）不会形成环。
- **宿主不持锁回调插件**：broker 的 `count/get` 只读实例句柄，能力调用由流水线插件
  在 worker 线程发起；生命周期锁仍保护插件加载/卸载与 `HostRuntime` 的状态。
- **插件回调线程**：`screen_capture` / `image_processor` / `image_saver` 的能力回调在
  capture.pipeline 的 worker 线程上执行（两条入口都如此）；`shot.configurable` 的
  `set_config` 仍在 main 线程（启动回灌、设置页应用）。插件若有跨线程共享状态必须自己同步。
- **同步调用方线程**：`finalize` 由外部插件自己的 worker/会话线程调用（不得是宿主 main
  线程，也不得在流水线 worker、处理器/保存器回调里重入）；它只等待本次任务完成或排队阶段
  被取消，不等待宿主 main。

### 8.1 同步任务的入队、等待与停止

- **普通异步请求**：main 线程回调只拷贝负载 + 入队；队列里异步请求上限 **4**，满则 WARN
  丢弃、不产生 `capture.*` 事件；被丢弃/未开始的请求对应的 `--capture` 等别名调用会超时
  （exit 1）。
- **同步 `finalize` 任务**：调用方线程先做参数校验并严格解析 `options_json`（非法直接返回 `1`，
  不入队、不执行、不发事件），只保留解析后的 `skipProcessors` bool；然后在锁内检查 `worker
  正在运行且未停止`（否则返回 `2`），把调用方栈上的任务挂进**同一个队列**、递增活跃调用计数
  并唤醒 worker，随后在条件变量上等待本次任务 `done` 或 `cancelled`。同步任务**不占**普通请求的
  4 条上限、**不设上限**、绝不因队列满被丢弃（入队分配失败等同不可用，返回 `2`）。多个同步调用/
  与异步请求混合时都由同一个 worker 串行执行；调用方各自只等自己的任务。
- **执行**：worker 取到同步任务——若能力代理不可用，不执行处理器/保存器、不发事件，记
  返回码 `2`；否则调用与入口 A 相同的 `finalizeImage`（`skipProcessors=true` 时只跳过处理器阶段，
  仍照常保存并只发一条事件，成功计数为 `0`），成功发布 `capture.done` 并记 `0`，保存失败发布
  `capture.failed {stage:"save"}` 并记 `3`。结果、已成功处理器数与路径在锁内写回任务并唤醒调用方；
  调用方醒来读取后递减活跃计数再返回（worker 在 `done` 置位并唤醒调用方后不再解引用调用方栈上的
  任务，后续日志只用局部变量）。
- **`stop()` / `destroy`（宿主 main 线程在禁用、卸载、退出时调用）**：
  1. 退订 `capture.request`（不会再有新的异步回调）；
  2. 置停止；**取消尚未执行的排队同步任务**（标记 `cancelled`），唤醒其等待者——它们立即
     返回 `2`，任务不执行、不发任何 `capture.*` 事件；同时丢弃未开始的异步请求（产生的
     别名调用按超时结束）；置停止后新来的 `finalize` 提交也直接返回 `2`；
  3. `join` worker：**正在执行的同步任务会先走完**（执行公共末端、发布事件、写回结果并
     唤醒调用方），worker 才退出；正在执行的普通请求同样走完；
  4. `join` 之后等待所有已进入的 `finalize` 调用离开对象（`m_activeFinalizers` 归零）才
     返回，避免调用方醒来时对象/插件状态已被释放。`destroy` 随后才释放实例；`stop()` 可
     重复调用。
- **不会死锁**：worker 只执行任务并**非阻塞**发布事件，永不等待宿主 main；`finalize` 调用方
  只等 worker 完成或取消，不等 main；`stop()` 只等 worker 退出与调用方归还计数。三者不会
  互相环等。唯一禁止的是在 worker/处理器/保存器回调里重入 `finalize`（自己等自己），以及
  在宿主 main 线程上同步调用 `finalize`（会阻塞事件分发）。
- **队列满/异常**：ordinary 异步请求满仍 WARN 丢弃（行为不变）；同步任务不丢，执行中抛异常
  会被吞在 worker 边界内并按保存阶段失败（`3`）唤醒调用方。

## 9. 刻意不做的事（v1 边界）

| 不做 | 原因 |
| --- | --- |
| 插件侧的"区域采集 / 单显示器采集" | 契约只描述整个虚拟桌面；流水线先抓整屏再按 region 裁剪，采集插件不感知取景范围 |
| 宿主侧截图编排 / `--capture` 实现 | 0.2.0 起流水线是插件；宿主只提供通用 broker 与 `--publish`，新增流水线不需要改宿主（[`PIPELINE.md`](PIPELINE.md)） |
| 多帧动画 / 录屏 | 单帧截图之外的东西不在 v1 契约里定义；录屏属于另一条流水线插件（见 [`PIPELINE.md`](PIPELINE.md) §5 的示例） |
| 剪贴板 / 直接复制 | 属于独立插件（`plugins/clipboard`）消费 `capture.done`，和"落盘"是两件事 |
| 内置图像编辑器 | 编辑器应当是独立插件，通过 `capture.done` + frame 服务取图 |
| 多 worker / 流水线内并行处理 | 一次只处理一张：内存峰值可控、处理器顺序稳定；并发收益小于复杂度 |
| 采集中途取消 | v1 没有取消事件；正在执行的那张图会走完（几百毫秒），排队请求可被 `destroy` 丢弃 |
| 长截图/录屏每帧经过 `shot.image_pipeline` | `shot.image_pipeline` 只做已就绪 BGRA8 整图的公共末端；`long_capture` 每帧仍用自带 GDI 采集在内存拼接，只在最终保存时提交一次整图，不经过 `screen_capture`、不裁剪；录屏/连拍逐帧也直接借 `shot.screen_capture`，不走该入口 |
| 接受未拼好/非 BGRA8/未就绪的图像 | `finalize` 参数校验严格：要求调用方提供已拼好的 BGRA8 4 通道整图（`\|stride\| >= width*4`）；不缩放、不转格式、不裁剪、不替调用方拼接；调用方自行完成转换（如 `long_capture` 的 RGBA8→BGRA8 连续缓冲） |
| 异步/回调式提交或单个排队任务取消 | `finalize` 同步阻塞调用方线程直到完成或被 `stop()` 取消；没有任务句柄、完成回调或逐个任务取消；排队取消只发生在 `stop()` |
| 用 `options_json` 跳过保存/发事件或改变全局行为 | JSON 选项 v1 只有 `skip_processors`：只省略处理器阶段，仍串行保存并只发一条事件；是否跳过只由调用来源按次决定，默认 `NULL` 运行全部，不为某类来源默认开启 |
| 在 `finalize` 中覆盖保存目录/文件名/格式 | `capture.pipeline` 传 `directory=NULL`、`basename=NULL`，完全服从 `image_saver` 配置；要换保存策略请换/配置 `image_saver` 插件 |
| 给 `capture.request` 加命令行截图参数 | 区域参数走负载；命令行只保留通用 `--publish` 与插件贡献的别名 |

## 10. 检查清单

- [ ] 改的是 `plugins/capture_pipeline`（不是宿主）？`git grep` 宿主 `src/` 里不应再出现
      `capturePipeline` / `--capture` 的截图实现（`plugin_api` 契约头除外）。
- [ ] 新增/修改能力？→ 改契约头并同步 [`ABI_POLICY.md`](ABI_POLICY.md) 与 `SHOT_ABI_MINOR`
      （当前 ABI 2.2；2.1 追加 broker、2.2 追加 `shot.image_pipeline`），再改本文 §5；broker
      是通用服务，不需要为每种能力加宿主代码。
- [ ] 改了 `capture.pipeline` 的 metadata？→ 确认 `role: "pipeline_host"`、
      `interfaces: ["shot.image_pipeline"]`、`consumes` 三类、`abi.minor: 2`、
      `requires: ["core>=0.2.0"]` 与本文 §6 一致。
- [ ] 改了流水线的阶段顺序 / 线程模型 / 队列语义？→ 同步本文 §3、§6、§8（含 §8.1 的同步
      任务取消/等待/in-flight 语义）。
- [ ] 改了 `shot.image_pipeline` 参数校验、`options_json`（schema/严格校验/所有权/跳过只省处理器）、
      返回码、路径/处理器写回或 `capture.failed` 语义？
      → 同步 `include/plugin_api/image_pipeline.h`、[`ABI_POLICY.md`](ABI_POLICY.md) §4.4、
      本文 §1.2/§1.3/§4/§5.4 与 `plugins/capture_pipeline/README.md` §3。
- [ ] 改了 `long_capture` 的最终保存？→ 保持它经 broker 调 `shot.image_pipeline::finalize`，
      调用时 `options_json` 传 `nullptr`（默认全处理器，不默认跳过），不在插件里自写 PNG /
      自读 `image_saver.main/directory` / 自发 `capture.done`；`capture.pipeline` 缺失/禁用时
      本地化报错、不落盘、不发事件。
- [ ] 改了 `capture.request` 负载或 region 的坐标语义？→ 同步本文 §2、
      [`EVENT_BUS.md`](EVENT_BUS.md) §4、`plugins/region_selector/README.md`。
- [ ] 新增事件主题或改负载字段？→ 同步本文 §4 **和** [`EVENT_BUS.md`](EVENT_BUS.md) §4。
- [ ] 新增/改名 CLI 别名？→ 同步 `cli_command_list` 贡献、本文 §7.2、
      [`LISTS.md`](LISTS.md) §5.7 与 `--help` 文案（宿主不硬编码别名）。
- [ ] 采集插件返回的图像按 `stride` 逐行访问了吗？`stride` 可以为负/大于
      `width*channels` 吗？
- [ ] 保存插件写回 `path` 了吗？路径缓冲不够时返回 `2` 了吗？
- [ ] 插件 `destroy` 里退订了自己订阅的主题、停掉后台线程并 `join` 了吗？
- [ ] 能力回调在 worker 线程上被调用这件事，插件实现考虑线程安全了吗？
- [ ] 改了 metadata 的 `consumes`？→ 同步 [`PIPELINE.md`](PIPELINE.md) §2、
      [`METADATA.md`](METADATA.md) §4.4，并确认入口禁用级联/卸载顺序仍然成立。
