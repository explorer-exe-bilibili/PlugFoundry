# 采集流水线（`capture.request` / `capture.done` / `capture.failed`）

这份文档说明"截一张图"从事件到落盘的完整链路：`plugins/capture_pipeline` 流水线插件如何
通过宿主能力代理（broker）驱动屏幕采集插件、图像处理插件与图像保存插件，`capture.request`
的整屏 / 区域 / 框选三态，事件主题与 JSON 负载，以及线程模型与失败语义。
**改 `plugins/capture_pipeline`、改三个能力插件、改 `--capture` 之前先读这里。**

> **0.2.0 起流水线是插件，不再是宿主的一部分。** 宿主删除了 `Host::CapturePipeline`
> （`include/capturePipeline.h` / `src/capturePipeline.cpp`），也不再订阅 `capture.request`；
> 它只保留通用能力代理 `shot.host.capabilities`（ABI 2.1，见 [`PIPELINE.md`](PIPELINE.md)）。
> `--capture` 也不再是宿主内置命令，而是 `capture.pipeline` 通过 `cli_command_list` 贡献的
> **别名**（§7）。旧 ABI 2.0 插件二进制仍可加载。

## 1. 总体结构

宿主自己**不做**任何采集、处理、保存算法，也不认识 `capture.*` 主题：它只按加载顺序把
插件实例暴露给 broker，并分发事件。所有编排逻辑都在 `plugins/capture_pipeline` 里。

| 组件 | 位置 | 职责 |
| --- | --- | --- |
| 流水线 | `plugins/capture_pipeline`（插件 id `capture.pipeline`，`PluginType::Generic`） | 订阅 `capture.request`、自建 worker 线程与有界队列、经 broker 取三类能力、整屏抓取后按区域裁剪、发 `capture.done` / `capture.failed` |
| 屏幕采集 | `shot.screen_capture`（`ShotScreenCaptureV1`） | `describe` 报告虚拟桌面几何（物理像素），`capture` 往分配好的缓冲里写整屏像素 |
| 图像处理 | `shot.image_processor`（`ShotImageProcessorV1`） | 原地处理像素（可能 0 个，也可能多个） |
| 图像保存 | `shot.image_saver`（`ShotImageSaverV1`） | 把处理完的图像写成文件，格式/目录由插件自己决定 |
| 区域选择 | `plugins/region_selector`（`shot.ui_provider`） | 用户框选/悬停选窗后，再发一条**带 `region`** 的 `capture.request`；不参与流水线执行 |
| 能力代理 | 宿主服务 `shot.host.capabilities`（`ShotHostCapabilitiesV1`） | **通用**：按 interface id 枚举"加载顺序里真实实现了该接口的实例"，不解释表内容；见 [`PIPELINE.md`](PIPELINE.md) |
| 事件总线 | `shot.host.event_bus`（[`EVENT_BUS.md`](EVENT_BUS.md)） | 主题发布/订阅；订阅回调在宿主 main 线程执行 |
| 一次性 CLI | 宿主 `--publish` / `--expect` / `--fail`；`--capture` 是插件贡献的别名 | `cli_command_list` 别名表 + 通用发布/等待（§7） |

一次采集的数据流（请求在 main 线程入队，执行在流水线插件的工作线程）：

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
  ├─ broker count("shot.image_processor") → 按加载顺序逐个 process()（单个失败只 warn）
  └─ broker get("shot.image_saver", 1, 0) → 加载顺序第一个保存插件
       save() → 插件落盘并写回最终路径
        ├─ 成功：发布 capture.done {path,width,height,processors}
        └─ 失败：发布 capture.failed {stage,reason}
```

`capture.done` / `capture.failed` 由**流水线插件的 worker 线程**发布，但事件总线只负责入队，
**订阅回调仍然在宿主 main 线程执行**；所以消费方（通知、剪贴板等）没有线程安全问题。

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
  `capture.request`（`PluginType::Generic` 没有 `init/deinit`）。回调只做"拷贝负载 + 入队"，
  不阻塞 main 线程。
- **队列**：上限 **4** 条（串行执行，一张 4K 图几百毫秒，队列再长只会让用户觉得点了很久
  才响应）。满了**丢弃该请求并 WARN**（日志写明上限）；被丢弃的请求不会产生任何
  `capture.*` 事件。
- **线程**：插件自建一个 worker 线程，一次只处理一张、先进先出；插件**不持有**宿主生命周期
  锁，靠"消费方先于提供者卸载"的顺序保证执行期间提供者还在（§6）。
- **能力获取**：每次执行都经 broker 重新 `count/get`，不缓存表指针；"加载顺序"就是 broker
  的枚举顺序（宿主插件加载顺序，含依赖拓扑排序）。
- **处理器**：同一张 `ShotImage` 上按加载顺序原地处理，顺序会影响结果；v1 不做并行处理。
- **日志**：插件统一用 `[capture.pipeline]` 前缀（成功时 `已保存 <path>（WxH，N 个处理器生效）`），
  便于脚本与排错按前缀过滤。
- **i18n**：插件名/描述、托盘文案、失败原因（zh-CN / en-US）由插件自己的语言表提供；
  失败原因的 key 沿用旧宿主的 `capture.error.*` 命名（便于旧语言包继续命中），
  但**这些 key 现在归 `capture.pipeline` 所有**，宿主 i18n 已删除它们。

## 4. 事件主题与负载

| 主题 | 方向 | 负载 |
| --- | --- | --- |
| `capture.request` | 任意插件/UI（托盘、热键、region_selector、CLI 别名、`--publish`）→ `capture.pipeline` | 空 = 整屏；或 JSON：`{"mode":"region","region":{"x":0,"y":0,"width":800,"height":600}}`，语义见 §2 |
| `capture.done` | `capture.pipeline`（worker 线程）→ 所有订阅者 | JSON：`{"path":"...","width":1920,"height":1080,"processors":2}`；`width/height` 是**最终图像**尺寸（区域截图时是裁剪后的） |
| `capture.failed` | `capture.pipeline`（worker 线程）→ 所有订阅者 | JSON：`{"stage":"capture","reason":"没有可用的屏幕采集插件"}` |
| `app.quit` | 任意插件 / 宿主 `--quit` → 宿主 | 空；宿主收到后退出主循环 |

`capture.failed` 的 `stage` 只有两个值：

- `"capture"`：没有采集插件、`describe`/`capture` 失败、尺寸/像素格式非法；
- `"save"`：没有保存插件、`save` 返回非 0。

`capture.done` 的 `processors` 是**成功处理过这张图**的处理器个数（失败的只记 warn，
不计入）。`path` 可能为空（保存插件返回成功但没写回路径，只记 warn，不判失败）。
两个负载都是纯通知：没有"确认/重试"机制，队列满时事件会丢
（见 [`EVENT_BUS.md`](EVENT_BUS.md) §5），但文件已经落盘。

**像素不进总线**：`capture.done` 只带路径与尺寸。需要画面数据的功能（剪贴板、
通知缩略图）从文件读，不靠事件总线传大对象。

> 主题的所有者从宿主换成了 `plugins/capture_pipeline`，但**负载 schema 与 stage 字符串与
> 0.1.0 完全一致**，所以 clipboard / notify / long_capture 等消费方无需改动。

## 5. 三个能力的职责边界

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
- 与采集一样，`save` 在流水线插件的 worker 线程上被调用。

## 6. 执行顺序、失败语义与启停保护

| 阶段 | 取哪些实例 | 失败语义 |
| --- | --- | --- |
| 解析 region（三态） | —— | 空 / 非 region：整屏；合法 region：裁剪；**mode=region 但无 region / region 非法：整条请求被忽略**（不算失败，不抓屏、不落盘、不发事件） |
| 采集 | broker 枚举顺序里的**第一个** `screen_capture` | 直接发布 `capture.failed(stage=capture)`，不进入后续阶段 |
| 裁剪 | `capture.pipeline` 自己（不调插件） | 越界夹取；裁剪不出有效像素（内部防御路径）warn 后按整屏继续，不算失败 |
| 处理 | broker 枚举顺序里的**所有** `image_processor` | 单个处理器失败：warn 后**继续**用当前图像往下走；0 个处理器也照常保存 |
| 保存 | broker 枚举顺序里的**第一个** `image_saver` | 直接发布 `capture.failed(stage=save)` |

- "broker 枚举顺序"= 宿主插件加载顺序（目录扫描 + 依赖拓扑排序后的创建顺序）；同一类型内
  就是注册顺序。**新增/替换提供者不需要改宿主**，第一个生效、其余作为热禁用后的替补。
- 处理器原地修改同一张 `ShotImage`，顺序会影响结果；v1 不做并行处理。
- 任何阶段失败都只影响**这一次采集**：插件继续运行，等下一次 `capture.request`。
- 保存成功但插件没写回路径（空串）只警告，不把这次采集判失败；`capture.done`
  的 `path` 可能为空。

**启停保护与入口级联（`consumes` 语义的落点）**：`plugins/capture_pipeline` 的 metadata 声明

```json
{"id":"capture.pipeline","role":"pipeline_host",
 "interfaces":[],
 "consumes":["shot.screen_capture","shot.image_processor","shot.image_saver"],
 "requires":["core>=0.2.0"]}
```

> `capture.pipeline` 依赖 0.2.0 才有的 `shot.host.capabilities`，所以 `requires` 写
> `core>=0.2.0`：宿主太旧时整插件不加载，而不是加载后每次截图都失败。新写的流水线插件
> 同理，离不开 broker 就写 `core>=0.2.0`。

于是宿主保证（完整语义见 [`PIPELINE.md`](PIPELINE.md) §3、[`METADATA.md`](METADATA.md) §4.4）：

1. **加载顺序**：三个提供者插件（metadata `interfaces` 含这些 id 的）一定排在
   `capture.pipeline` 之前创建；
2. **入口禁用级联**：`capture.pipeline` 是入口/父插件，`screen_capture` / 图像处理器 /
   `image_saver` 是它消费的**阶段子插件**。用户禁用 `capture.pipeline` 本身时，设置页先弹
   确认框（「一并禁用」/「回退」）；确认后宿主**先禁用入口**——它先走 `destroy`（退订、
   置停止、`join` 在途那张图）——再一并禁用它的阶段子插件，不会出现"流水线还在、采集插件
   已经没了"的半坏状态。**`script.host`（`role == "script_host"`）即使声明提供
   `shot.image_processor` 也不在阶段子插件集合里**——禁用入口不会连带关掉脚本宿主，用户的
   动作脚本 / 托盘 / 热键贡献照常保留（该排除只作用于级联与 `dependents` 展示，script_host
   仍按普通插件参与加载顺序、逆序卸载与热重扫的消费者保护）。直接调
   `shot.host.plugin_registry::set_enabled("capture.pipeline", 0)` 同样级联。**反向是软
   依赖**：禁用 `screen_capture` / 处理器 / `image_saver` 不被拒绝、也不连带禁用入口，
   下次采集由入口发布 `capture.failed`（`no_capture_plugin` / `no_saver_plugin` 等）；
   `plugin.error.required_by` 不再产生。级联启用不受影响；
3. **卸载顺序**：宿主退出 / 热卸载时按**逆加载顺序**销毁实例——消费者先死（`capture.pipeline`
   的 `destroy` 退订、置停止、丢弃未开始的请求、`join` worker，正在执行的那张走完再返回），
   提供者后死。所以采集执行期间用到的能力表不会在脚下被卸掉。

**降级路径**：

- `capture.pipeline` 没加载 / 被禁用：没有任何插件订阅 `capture.request`，截图功能整体消失；
  `--capture` 别名也随之消失（宿主查不到 `cli_command_list` 条目 → 未知参数 exit 2）；
  `--publish capture.request --expect capture.done` 会**超时**（exit 1）。
- 没有采集插件 / 没有保存插件：流水线发布 `capture.failed` 并写日志，**插件不崩、宿主不退出**。
- 热禁用"第一个"采集/保存插件：禁用子插件**不会被拒绝、也不连带禁用入口**（软依赖）；
  加载顺序里的下一个同类插件顶上，没有替补就按"没有插件"失败（`capture.failed`）。
- `region_selector` 被禁用：第 3 态请求无人响应，不会误采集。
- 事件订阅在插件 `create` 建立、`destroy` 第一步退订：保证回调不会再落到已卸载的插件上。

## 7. 一次性采集 CLI

宿主保留**通用**的一次性通道（零截图知识）；截图相关的命令由插件贡献。

### 7.1 宿主原生命令

```
Plugin-shot --settings                                          打开设置页后常驻
Plugin-shot --quit                                              发布 app.quit 后退出
Plugin-shot --publish <topic> [--data <json>] [--expect <topic[,topic]>]
           [--fail <topic[,topic]>] [--timeout-ms N]            发布并等待
Plugin-shot --test-plugin <dll> ...                             插件自检（见 PLUGIN_TEST.md）
Plugin-shot --help / -h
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
`capture.done` / `capture.failed`，超时 300000ms）。

**重要差异**：`--capture` 等别名只在该插件**已加载且启用**时存在。禁用 `capture.pipeline`
或删掉插件后，`Plugin-shot --capture` 就是"未知参数"（退出码 `2`），不会像 0.1.0 那样
返回采集失败的 `1`；脚本/用户此时应改用 `--publish`（超时 `1`）或先检查插件状态。

### 7.3 常用写法

```bash
cd build/Windows/bin

# 整屏截一张：打印 capture.done 的 JSON（{"path":...,"width":...,"height":...,"processors":...}）后退出
./Plugin-shot.exe --publish capture.request --expect capture.done --fail capture.failed

# 区域截图（region 由 region_selector 提供时用不带 region 的三态请求）
./Plugin-shot.exe --publish capture.request --data '{"mode":"region"}' --expect capture.done --fail capture.failed

# 按指定物理像素区域截（跳过框选；x/y/width/height 是虚拟桌面坐标）
./Plugin-shot.exe --publish capture.request --data '{"mode":"region","region":{"x":0,"y":0,"width":800,"height":600}}' \
  --expect capture.done --fail capture.failed --timeout-ms 30000

# 别名（需要 capture.pipeline 已加载）
./Plugin-shot.exe --capture          # 整屏
./Plugin-shot.exe --capture-region   # 框选
./Plugin-shot.exe --window           # 悬停选窗
./Plugin-shot.exe --long-capture     # 长截图（Windows，需 long_capture 启用）
./Plugin-shot.exe --quit             # 让正在常驻的宿主退出
```

解析 `--publish` 的 stdout 时**只取最后一行非空输出**（日志走 stderr / host.log，不进 stdout
的 payload 行）。失败排查看 `%LOCALAPPDATA%\plugin-shot\logs\host.log` 里 `[capture.pipeline]`
前缀的行。

## 8. 线程模型

```
main 线程                                            capture.pipeline worker 线程
  capture.request 回调（插件 create 时注册）            等待队列条件变量
    └─ 拷贝负载 + 入队（上限 4，满了丢弃） ──────────▶ 取一条请求
  --publish / 别名：CLI 已订阅 expect/fail              broker 取表 → 采集 → 裁剪 → 处理 → 保存
    主循环 dispatchEvents + tick + waitForActivity        发布 capture.done/failed（只入队）
  dispatchEvents()（订阅回调仍在这里：剪贴板/通知/CLI）      └─ notify（若有等待方）
  退出：宿主 unloadAll（逆序）→ 先销毁 capture.pipeline
    destroy：退订 → 置停止 → 丢弃未开始的请求 → join worker
```

- **main 线程**：事件分发、`tick`（插件启停、配置落盘）、等待活动。所有订阅回调只在
  main 线程执行。
- **worker 线程**：属于 `capture.pipeline` 插件；一次只处理一张、先进先出；期间不等待
  main 线程（发布事件只入队、结果通知只 `notify`），所以"main 等 worker"（退出/禁用时的
  `join`）不会形成环。
- **宿主不持锁回调插件**：broker 的 `count/get` 只读实例句柄，能力调用由流水线插件
  在 worker 线程发起；生命周期锁仍保护插件加载/卸载与 `HostRuntime` 的状态。
- **停止**：`destroy` 先退订 `capture.request`，再标记停止并丢弃**未开始**的请求，然后
  `join`；正在执行的那张图会走完再退出。正常退出路径不会卡死；队列里被丢弃的请求对应的
  `--capture` 别名调用会以超时（exit 1）结束。
- **插件回调线程**：`screen_capture` / `image_processor` / `image_saver` 的能力回调在
  capture.pipeline 的 worker 线程上执行；`shot.configurable` 的 `set_config` 仍在 main 线程
  （启动回灌、设置页应用）。插件若有跨线程共享状态必须自己同步。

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
| 给 `capture.request` 加命令行截图参数 | 区域参数走负载；命令行只保留通用 `--publish` 与插件贡献的别名 |

## 10. 检查清单

- [ ] 改的是 `plugins/capture_pipeline`（不是宿主）？`git grep` 宿主 `src/` 里不应再出现
      `capturePipeline` / `--capture` 的截图实现（`plugin_api` 契约头除外）。
- [ ] 新增/修改能力？→ 改契约头并同步 [`ABI_POLICY.md`](ABI_POLICY.md) 与 `SHOT_ABI_MINOR`，
      再改本文 §5；broker 是通用服务，不需要为每种能力加宿主代码。
- [ ] 改了流水线的阶段顺序 / 线程模型 / 队列语义？→ 同步本文 §3、§6、§8。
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
