# capture_pipeline —— 截图流水线插件

> 0.2.0 起，截图流水线从宿主搬到这个插件；宿主不再订阅 `capture.request`、不再有
> `Host::CapturePipeline`，`--capture` 等命令变成插件贡献的 CLI 别名。行为（事件负载、
> region 三态、队列上限、失败阶段）与旧宿主实现逐条一致，迁移只换了"能力从哪来"。
> **ABI 2.2** 起本插件还提供 `shot.image_pipeline`：长截图等已经自己拼好整图的入口
> 同步提交整图，由同一个 worker 串行执行公共末端；`finalize` 的 `options_json` 可选
> `{"skip_processors":true}` 跳过全部处理器直接保存（JSON 选项 v1，见 §3）。

本插件是 **Generic 插件**（宿主按 `PluginType::Generic` 包装），`metadata.role = "pipeline_host"`，
`metadata.interfaces = ["shot.image_pipeline"]`（对外的具名能力，ABI 2.2），
`metadata.consumes` 声明它要借用的三类能力：

```json
"consumes": ["shot.screen_capture", "shot.image_processor", "shot.image_saver"]
```

## 1. 它做什么

```text
入口 A：capture.request（事件；回调只拷贝负载 + 入队，非阻塞）
      │
入口 B：shot.image_pipeline::finalize（外部插件同步调用；提交已合成 BGRA8 整图）
      │  调用线程先严格解析 options_json + 参数校验，只把 skipProcessors bool 存进
      │  同步任务并挂进同一队列，调用线程阻塞直到完成/被取消
      ▼
[同一队列：普通异步请求上限 4（满了 WARN 丢弃）；同步任务不占上限、不丢弃]
      │
      ▼
worker 线程（串行，按入队顺序）：
      普通请求：broker 取第一个 shot.screen_capture → describe 后分配整屏 BGRA8
                缓冲 → capture 写像素 → 按 region 裁剪（可选）→ 公共末端
      同步任务：调用方提交的已就绪整图（不采集、不裁剪、不转格式）→ 公共末端
      公共末端 finalizeImage：默认 broker 枚举全部 shot.image_processor，逐个 process
                （原地改像素；单个失败只 WARN 并继续）；skip_processors=true 时整步跳过
                （不枚举/不调用任何处理器，不产生处理器失败 WARN，processors 保持 0）
                → broker 取第一个 shot.image_saver → save（directory/basename = NULL）
      ▼
capture.done {path,width,height,processors}
capture.failed {stage:"capture"|"save", reason:<当前界面语言>}
```

- 抓屏/处理/保存都通过宿主的通用能力代理 `shot.host.capabilities` 借到"能力表 + self"，
  插件之间不直接互调（见 `document/PIPELINE.md`）。
- 每次执行都重新 `count/get`，不缓存提供者指针：提供者可能被热启停，缓存会踩到已卸载的 DLL。
- `capture.done.path` 是保存插件写回的最终路径（绝对路径由保存插件决定）。
- **普通 `capture.request` 仍然只走 `screen_capture`**（抓屏 → 按 region 裁剪），这条路径的
  三态与事件语义没有改变；长截图等**已经自己拼好整图**的入口走 §3 的同步入口，不再伪造
  `capture.request`，也不经过 `screen_capture` 或裁剪。

## 2. `capture.request` 负载三态（别改）

| 负载 | 语义 | 流水线行为 |
| --- | --- | --- |
| 空 / 非 `region` | 整屏采集 | 抓整屏、不裁剪 |
| `{"mode":"region","region":{x,y,width,height}}` | 区域截屏（物理虚拟桌面像素） | 抓整屏后按行裁剪；越界夹取，裁剪失败退回整屏 |
| `{"mode":"region"}`（无 region） | "请开始框选"的占位请求 | **直接忽略**：不抓、不存、不发任何 `capture.*` 事件（`region_selector` 消费） |

第三种必须忽略：以前回退成整屏采集时，用户每次区域截屏都会额外多存一张全屏图（用户可感知的 bug）。

## 3. `shot.image_pipeline`：提交已合成图像（ABI 2.2）

普通 `capture.request` 仍然只走 `screen_capture`（抓屏 → 按 region 裁剪）；长截图等已经
自己拼好整图的入口**不要伪造 `capture.request`**，而是通过本插件提供的能力表
`ShotImagePipelineV1`（interface id `shot.image_pipeline`，版本 1）把整图交给公共末端。
完整契约见 `include/plugin_api/image_pipeline.h` 与 `document/ABI_POLICY.md` §4.4。

### 3.1 语义

调用 `finalize(self, image, options_json, path, path_size, processors)` 提交一张**已拼好、
已就绪**的 BGRA8 `ShotImage`（`options_json` 的 schema 与严格校验见 §3.2；传 `NULL`、空串、
纯空白、`{}` 或 `{"skip_processors":false}` 均为默认选项，运行全部处理器）：

- **不经过 `screen_capture`**，**不做裁剪**，不做像素格式转换；
- 流水线在自己的 worker 上串行执行与普通截图**同一段公共末端** `finalizeImage`：
  1. 默认按 broker 加载顺序调用**全部** `shot.image_processor`（原地改像素；单个失败只 WARN
     并继续，不算整体失败）；`options_json` 为 `{"skip_processors":true}` 时整步跳过：不枚举、
     不调用任何处理器，也不产生处理器失败 WARN，`processors` 保持 0；
  2. 取**第一个** `shot.image_saver`，以 `directory=NULL, basename=NULL` 保存——格式、
     目录、质量、文件名全部服从保存插件自己的配置；
  3. 成功发布 `capture.done {path,width,height,processors}`；保存阶段失败发布
     `capture.failed {stage:"save",reason:<当前界面语言的本地化文案>}`。与普通截图的事件
     格式/语义完全一致；同步路径的 `stage` 只会是 `"save"`（没有可用保存器 →
     `no_saver_plugin`，`save` 返回非 0 → `save_failed`）。即使跳过处理器，仍照常保存并只
     发布**一条**事件；跳过时写回调用方与事件里的 `processors` 都是 `0`。
- `finalize` **同步阻塞调用方线程**直到本次任务完成（返回 0/3）或排队阶段被取消（返回 2）；
  事件由 worker 发布，调用方不再另发 `capture.done/failed`。

### 3.2 `options_json`（JSON 选项 v1）：跳过处理器

`options_json` 是 `finalize` 的第三个入参（`const char*`，位于 `image` 之后、`path` 之前）：

| `options_json` 取值 | 语义 |
| --- | --- |
| `NULL`、空串 `""`、纯 ASCII 空白（空格 / `\t` / `\n` / `\r` / `\v` / `\f`）、`{}`、`{"skip_processors":false}` | 默认：运行全部 `shot.image_processor` |
| `{"skip_processors":true}` | 跳过全部处理器：不枚举、不调用任何 `shot.image_processor`，直接交给第一个 `shot.image_saver` 保存；`processors=0` |

校验规则（全部在 `finalize` **调用线程、入队前**完成）：

- `options_json` 可为 `NULL`；非 NULL 时必须是**以 NUL 结尾的 UTF-8 JSON 对象**，字节长度
  （不含结尾 NUL）**上限 4096**；超过 4096 字节返回 `1`。纯空白判定按 `unsigned char` 显式
  比较上述 6 个 ASCII 空白字节，不依赖 locale。
- 仅支持一个 key：`skip_processors`，值必须是 JSON boolean（`true` / `false`）。
- **严格拒绝**（返回 `1`，不入队、不执行、不发任何 `capture.*` 事件；不会静默忽略）：
  - 未知 key（如 `{"foo":true}`；只认识 `skip_processors`）；
  - `skip_processors` 不是 boolean（`"true"`、`1`、`0`、`null`、`[]`、`{}` 等都不接受）；
  - JSON 非法（语法错误、非法 UTF-8、以 UTF-8 BOM 开头等）或顶层不是对象（数组、布尔、
    数字、字符串、`null`）；
  - 尾随垃圾（对象之后还有非空白内容，如 `{"skip_processors":true} x`）或超过 4096 字节。
- JSON 对象前后的空白允许（如 ` { "skip_processors" : true } `）；`{}` 等价于默认。
- **只借用、不保留**：解析在 `finalize` 调用线程、入队前完成，同步任务里只存解析后的
  `bool skipProcessors`，不保留 `options_json` 指针；`options_json` 只需在调用期间有效且
  以 NUL 结尾，`finalize` 返回后调用方不需要再保留该字符串。
- **跳过只省略处理器阶段**：仍由 `capture.pipeline` 的同一个 worker 串行执行；仍取第一个
  `shot.image_saver` 以 `directory=NULL, basename=NULL` 保存（格式、目录、质量、文件名仍
  服从 `image_saver` 配置）；仍只发布一条 `capture.done {path,width,height,processors}`
  （写回与事件里的 `processors` 都是 0）或 `capture.failed {stage:"save",reason}`；返回码
  `0/2/3` 的语义与默认路径一致。
- **日志**：非法 options 记一条简洁 WARN（只含 key/原因，不刷完整输入）；跳过时 worker 记
  INFO 注明 `skip_processors=true`；成功日志的 `processors` 为 `0`（`已保存 ...，0 个处理器生效`）。

### 3.3 调用示例

调用方（外部插件的 worker 线程）通过宿主 `shot.host.capabilities` broker 按
`shot.image_pipeline` 借能力表；`capability.self` 是提供者的不透明实例指针，原样回传：

```cpp
// 示意：省略 broker 判空/计数/日志；image 是调用方已拼好、已就绪的 BGRA8 整图。
const auto* ops = static_cast<const ShotImagePipelineV1*>(capability.table);
if (ops == nullptr || !SHOT_HAS_FIELD(ops, ShotImagePipelineV1, finalize) ||
    ops->finalize == nullptr) {
    // 流水线不可用/老版本不认识：按"没有 image_pipeline 提供者"降级或报错。
}
char path[1024] = {0};
std::uint32_t processors = 0;
// 默认：运行全部处理器（options_json 传 NULL / 空串 / {} / {"skip_processors":false} 等价）
const std::int32_t rc =
    ops->finalize(capability.self, &image, nullptr, path, sizeof(path), &processors);
// 可选：传 JSON 选项跳过全部处理器、直接交给 image_saver 保存（写回与事件里的 processors=0）
// const std::int32_t rc =
//     ops->finalize(capability.self, &image, "{\"skip_processors\":true}", path, sizeof(path),
//                   &processors);
// rc == 0：已落盘，path 是最终路径，processors 是成功处理的处理器数，capture.done 已发布
// rc == 3：保存阶段失败，capture.failed {stage:"save"} 已发布，processors 是失败前已成功数
// rc == 2：流水线不可用/正在停止/未运行/排队被取消——未执行，没有任何 capture.* 事件
// rc == 1：参数非法（image/path/格式/尺寸/stride 或 options_json 不合规/超长）——未入队、
//          不执行，没有任何 capture.* 事件
```

`self` 必须原样传入从 broker / `query_interface` 拿到的实例指针，不能解引用、不能替换、
不能为 NULL。

### 3.4 返回码

| 返回码 | 含义 | 事件 |
| --- | --- | --- |
| `0` | 成功：已处理（或按选项跳过处理器）并保存，路径已写回 | 已发布 `capture.done {path,width,height,processors}`（跳过时 `processors=0`） |
| `1` | 参数非法：`image`/`path` 为空、`path_size==0`、`struct_size` 不够、非 BGRA8、通道数≠4、`data==NULL`、宽高≤0、`\|stride\| < width*4`，或 `options_json` 超长/非法 JSON/非对象/尾随垃圾/未知 key/非 boolean | 不入队、不执行、不发任何事件 |
| `2` | 流水线不可用（能力代理缺失）、正在停止、worker 未运行、排队阶段被取消，或入队分配失败 | 未入队或未执行、不发任何 `capture.*` 事件 |
| `3` | 已执行到保存阶段失败（没有保存器或 `save` 返回非 0） | 已发布 `capture.failed {stage:"save",reason}` |

默认路径下处理器返回非 0 只 WARN 并继续，**不算整体失败**（也不计入 `processors`）；跳过
处理器时完全不枚举/不调用处理器，也不产生这类 WARN。

### 3.5 缓冲区、图像与 `processors`

- `path` 必须非 NULL 且 `path_size > 0`；入口先写 `path[0] = '\0'`。
- 成功时把保存器写回的路径复制给调用方：超过 `path_size-1` 字节时**截断**并保证 NUL 结尾
  （打 WARN）；保存器返回成功但路径为空时沿用现有流水线规则——WARN、仍返回 0、`path`
  为空串。
- `image` 必须在整个 `finalize` 调用返回前保持有效；处理器可原地修改像素；流水线不持有
  `image`/`data` 指针（返回后不再访问），也不负责释放调用方内存。
- 调用方必须提供：`struct_size`（至少覆盖到 `channels` 字段）、
  `pixel_format = SHOT_PIXEL_FORMAT_BGRA8`、`channels = 4`、非 NULL 的 `data`、
  `width/height > 0`；`stride` 按 `ShotImage` 契约允许负值（自底向上）或大于 `width*4`
  （行尾填充），但绝对值至少容纳一行有效像素（`width*4`）。
- `processors` 可为 NULL；非 NULL 时写入成功处理的处理器个数：默认路径成功 0..N；跳过处理器
  （`skip_processors=true`）时恒为 0；保存失败时也写入已成功数；参数非法时先归零。
- `options_json` 不保留指针：入队前解析完毕并只把 bool 存进同步任务，返回后调用方不必保留。

### 3.6 线程与生命周期

- `finalize` 同步阻塞调用方线程，**只能在非宿主 main 线程调用**（典型是外部插件的 worker
  线程）；不得在流水线自己的 worker、处理器回调或保存器回调中重入调用（会自己等自己）。
- `options_json` 的解析发生在进入等待前的调用方线程上（与参数校验同一阶段），只把解析后的
  `bool skipProcessors` 挂进同步任务；`options_json` 只需在 `finalize` 返回前有效。
- 允许排队多个调用，但由同一个 worker 串行执行：与普通 `capture.request` 共用队列与
  worker，因此处理器/保存器同一实例不会被并发调用；普通 `capture.request` 的事件发布
  仍是非阻塞入队。
- 同步任务不占普通 `capture.request` 的 4 条队列上限、不设上限、绝不会因为队列满被丢弃。
- `stop()`（宿主 main 线程在禁用/卸载/退出时调用）：
  - **拒绝新提交**（返回 2）；
  - 尚未执行的排队同步任务立即被取消：等待者被唤醒并返回 2，不执行、不发事件；
  - 正在执行的同步任务会先走完（发布事件、写回结果并唤醒调用方），worker 才退出并被 join；
  - `stop()` 等所有 `finalize` 调用离开本对象后才返回（避免调用方醒来时访问已释放状态）。
- 死锁边界：调用方只等 worker 完成或取消，不等宿主 main；worker 只执行任务并非阻塞发布
  事件，永不等待 main；`stop()` 只等 worker 退出与调用方归还计数。三者不会环等。
- 使用本能力的入口插件应在自己的 `consumes` 中声明 `shot.image_pipeline`，以获得宿主
  "提供者先加载、消费者先销毁"的顺序保护（同 §5）。

## 4. 线程、队列与停止

- `create` 里订阅 `capture.request`、加载语言表、贡献托盘/CLI 列表、起 worker 线程；
- 事件回调只把负载拷进 `std::string` 并 `push_back`，抓屏/编码都在 worker 上跑，不会卡住
  宿主 main 线程；
- 队列同时容纳两种任务（同一个 FIFO，由 worker 串行执行）：
  - 普通异步 `capture.request`：上限 **4**。worker 串行执行，一张 4K 图要几百毫秒，队列再长
    只会让用户觉得"点了很多次怎么现在才截"。满了打 WARN 丢弃本次请求（语义不变）；
  - 同步 `finalize` 任务：不占这 4 条、不设上限、不丢弃；调用线程在条件变量上等自己的任务
    完成或排队阶段被取消（见 §3.6）。
- `destroy`/`stop`：退订事件总线 → 置停止 → 取消尚未执行的同步任务并唤醒等待者 → 丢弃
  未开始的异步请求 → `join` worker（正在跑的那个任务会先走完并唤醒调用方）→ 等所有
  `finalize` 调用离开对象；之后才由插件释放实例。**截图 / 同步提交进行中禁用或卸载插件
  不会崩，也不会让调用方永久阻塞**。
- 死锁边界：worker 只做"执行任务 + 非阻塞发布事件"，**永不等待宿主 main**；`finalize`
  调用方只等 worker 或取消，不等 main；`stop()` 由宿主 main 调用，只等 worker 与调用方
  归还计数（`m_activeFinalizers` 归零）。

## 5. 依赖安全（为什么不用自己加锁）

本插件拿不到宿主的生命周期锁，提供者 DLL 的存活改由宿主的 `consumes` 语义保证：

1. 加载顺序：`metadata.interfaces` 含这些 id 的插件一定排在本插件之前加载；反过来，使用
   `shot.image_pipeline` 的入口插件（长截图等）在 `consumes` 里声明该 id 时，宿主会让
   本插件先于它加载、后于它销毁；
2. 禁用级联（入口 → 阶段子插件）：用户禁用**本插件**（入口）时，设置页先弹确认框
   （「一并禁用」/「回退」）；确认后宿主先禁用本插件，再一并禁用它消费的阶段子插件
   （`screen_capture` / 图像处理器 / `image_saver`）——不会出现"流水线还在、提供者没了"
   的半坏状态。**反向不级联**：禁用这些子插件不被拒绝、也不会连累本插件，下次执行按
   既有路径报 `capture.failed`（`no_capture_plugin` / `no_saver_plugin` 等，软依赖）；
   `plugin.error.required_by` 不再产生。
3. 卸载顺序：`unloadAll` 先销毁消费者（本插件），再销毁提供者。

因此 worker 借到的 `self/table` 在本次流水线执行期间是有效的；本插件不做额外加锁。

## 6. 失败原因（capture.failed.reason）

文案由插件自己的语言表提供（zh-CN / en-US，key 延续旧宿主的 `capture.error.*` 命名）：

| stage | key | 触发条件 |
| --- | --- | --- |
| capture | `capture.error.capabilities_unavailable` | 宿主没有 `shot.host.capabilities`（旧宿主），无法借能力（仅普通 `capture.request`） |
| capture | `capture.error.no_capture_plugin` | 没有可用的 `shot.screen_capture` 提供者（仅普通 `capture.request`） |
| capture | `capture.error.describe_failed` | `describe` 返回非 0（仅普通 `capture.request`） |
| capture | `capture.error.invalid_size` | `describe` 报的宽高 <= 0（仅普通 `capture.request`） |
| capture | `capture.error.unsupported_pixel_format` | 不是 `SHOT_PIXEL_FORMAT_BGRA8`（仅普通 `capture.request`） |
| capture | `capture.error.too_large` | 单张图超过 1 GiB（仅普通 `capture.request`） |
| capture | `capture.error.capture_failed` | `capture` 返回非 0（仅普通 `capture.request`） |
| save | `capture.error.no_saver_plugin` | 没有可用的 `shot.image_saver` 提供者（两条入口共用） |
| save | `capture.error.save_failed` | `save` 返回非 0（两条入口共用） |

同步 `finalize` 只可能失败在 `save` 阶段（返回 3 并发布上表两条 save 失败之一）；能力代理
不可用时它直接返回 2、不发事件，不产生 `capture.failed`。

日志固定中文（e2e 按中文日志断言），前缀统一 `[capture.pipeline]`；`capture.failed.reason`
随当前界面语言走。

## 7. 对外贡献的数据

都是 `lists.add` 事件（数据形状不进 ABI）：

```json
{"list":"tray_command_list","owner":"capture.pipeline","items":[
  {"id":"capture.screen","label":"tray.capture.fullscreen","event":"capture.request","data":"","order":10},
  {"id":"capture.region","label":"tray.capture.region","event":"capture.request",
   "data":"{\"mode\":\"region\"}","order":20}
]}

{"list":"cli_command_list","owner":"capture.pipeline","items":[
  {"id":"capture","event":"capture.request","data":"","expect":["capture.done"],
   "fail":["capture.failed"],"timeout_ms":60000},
  {"id":"capture-region","event":"capture.request","data":"{\"mode\":\"region\"}",
   "expect":["capture.done"],"fail":["capture.failed"],"timeout_ms":120000},
  {"id":"region", "...": "同上（区域截屏）"},
  {"id":"window", "...": "同上（窗口截图，由 region_selector 悬停吸附实现）"}
]}
```

托盘 label 是 i18n key（托盘按 `display(owner,label)` 解析）；`cli_command_list` 让宿主在
遇到未知 `--<name>` 时按条目执行，宿主零截图知识。插件卸载时宿主自动清掉这些贡献。

## 8. 构建与自检

```bash
# 宿主仓库内（根 CMakeLists 自动收编 plugins/*）
bash tools/verify/build.sh --target capture_pipeline

# 离线插件自检（隔离数据目录，不碰用户配置）
build/Windows/bin/PlugFoundry.exe --test-plugin build/Windows/bin/plugins/capture_pipeline.dll \
    --json-out report.json
```

跨平台：只用标准库 + `plugin_api.h` + `shot_plugin_helpers.h` + nlohmann-json，Windows /
Linux 都能编译；不含任何平台 API。

## 9. 刻意不做的事

- **不读宿主配置、不写宿主配置**：保存目录/格式仍归保存插件的配置项所有，本插件只传 NULL。
- **不提供配置项**：行为参数（队列上限、内存上限、超时）都是旧实现里验证过的常量，没有用户
  可调项；要给用户开关请在新插件里做。
- **不提供除 `skip_processors` 外的选项**：`options_json` v1 只有"跳过全部处理器直接保存"
  一个开关；不支持按 key 挑选/禁用单个处理器，也不能覆盖保存目录/文件名/格式（仍服从
  `image_saver` 配置）；未知 key 严格拒绝而不是忽略。
- **不依赖 UI / 不直接调用其它插件**：入口只有事件与 `shot.image_pipeline` 能力，能力只经 broker。
- **不缓存提供者表**：见 §1 最后一条。
- **不做同步抓屏接口**：`finalize` 只接受调用方已拼好、已就绪的整图，不替调用方采集、拼接、
  缩放、裁剪或转换格式；普通截图仍走 `capture.request` 事件（非阻塞）。
- **不提供异步/回调式提交**：`shot.image_pipeline::finalize` 同步阻塞调用方线程；提交者本来
  就有自己的 worker，在本线程等结果最简单，不需要额外的任务句柄或完成回调。
- **不持有调用方图像**：`image`/`data` 只在本次调用期间借用，不复制、不释放，返回后不再访问。

## 10. 检查清单

- [ ] `metadata.json` 的 `id` / `role` / `consumes` / `requires` / `interfaces`（含 `shot.image_pipeline`）与实际行为一致
- [ ] `create` 里订阅、`destroy` 里退订 + join（热卸载不崩）；`shot.image_pipeline` 的静态能力表经 `query_interface` 可查
- [ ] 三态负载语义没变，`capture.done/failed` 字段没变；两条入口共用 `finalizeImage`，不重复实现处理器/保存器逻辑
- [ ] 同步入口返回码 0/1/2/3、路径截断与空路径规则、`processors` 计数、stop 取消/等待语义与 §3 一致
- [ ] `options_json` 严格校验（NULL/空/空白/`{}`/false/true、4096 上限、未知 key/错类型/尾随垃圾→1）、
      调用线程入队前只解析出 bool、跳过时 processors 写回与事件都是 0、仍保存并只发一条事件
- [ ] 日志前缀 `[capture.pipeline]`、失败原因走插件语言表
- [ ] 托盘/CLI 数据贡献的 owner 与插件 id 一致
