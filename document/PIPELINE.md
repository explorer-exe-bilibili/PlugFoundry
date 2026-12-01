# 流水线插件与能力代理（`shot.host.capabilities`）

这份文档回答一个问题：**怎么在不改宿主的前提下，加一条新的"消费其它插件能力"的流水线**
（截图、录屏、连拍、OCR、上传……）。0.2.0 起截图流水线自己就是一个插件
（`plugins/capture_pipeline`），宿主里不再有任何截图编排代码——它就是按本文的规则工作的
第一个参考实现。

第一次读建议顺序：§1 为什么 → §2 broker 接口 → §3 metadata 的 `role`/`consumes` →
§5 写一条流水线（含录屏伪代码）→ §7 常见错误。

## 1. 为什么把流水线变成插件

| 0.1.0（宿主内置） | 0.2.0（插件 + broker） |
| --- | --- |
| 宿主 `Host::CapturePipeline` 订阅 `capture.request`，硬编码"采集 → 处理 → 保存"三步 | `plugins/capture_pipeline` 订阅 `capture.request`，自己决定怎么编排 |
| 宿主认识 `shot.screen_capture` / `shot.image_processor` / `shot.image_saver` 的语义 | 宿主只提供通用 broker：按 interface id 枚举"谁实现了它"，**不解释表内容** |
| 新增录屏/OCR 要改宿主、涨 ASI/走完整回归 | 新增一条流水线 = 一个插件包 + metadata 声明，宿主零改动 |
| `--capture` 是宿主内置 CLI | `--capture` 是流水线插件贡献的**别名**；宿主只有通用 `--publish/--expect/--fail` |

宿主的职责收敛为：扫描 → 校验 metadata → 按依赖/`consumes` 排序加载 → 提供 broker /
事件总线 / 列表 / 配置服务 → 分发事件、处理启停。**"谁消费谁、按什么顺序执行、失败怎么报"
由流水线插件自己决定。**

## 2. broker：`shot.host.capabilities`（ABI 2.1）

宿主服务 id：`SHOT_HOST_IFACE_CAPABILITIES = "shot.host.capabilities"`
（登记见 [`ABI_POLICY.md`](ABI_POLICY.md)，头文件在 `include/plugin_api/host_services.h`）。

```c
typedef struct ShotHostCapabilitiesV1 {
    uint32_t struct_size;   /* = 24 */
    uint32_t version;       /* = 1 */

    /* 某接口当前有几个"已加载且真实实现了该接口"的提供者；枚举顺序 = 宿主加载顺序。
       任意线程可调；min_version 传 1 表示请求 V1 表。没有提供者返回 0。 */
    uint32_t (*count)(void* ctx, const char* iface_id, uint32_t min_version);

    /* 取第 index 个提供者的能力表：成功 0；越界/无提供者/参数非法返回负数。
       *out_table = 提供者 query_interface(iface_id, min_version) 的返回值（非 NULL）；
       *out_owner = 插件 id 字符串，有效期到下一次 broker 调用，调用方必须立即拷走。
       任意线程可调。 */
    int32_t (*get)(void* ctx, const char* iface_id, uint32_t min_version, uint32_t index,
                   const void** out_table, const char** out_owner);
} ShotHostCapabilitiesV1;
```

获取方式（C）：

```c
const ShotHostCapabilitiesV1* broker = (const ShotHostCapabilitiesV1*)
    host->query_interface(host->host_context, SHOT_HOST_IFACE_CAPABILITIES, 1);
if (broker == NULL || !SHOT_HAS_FIELD(broker, ShotHostCapabilitiesV1, get)) {
    /* 老宿主（ABI 2.0）没有 broker：按"没有流水线能力"降级，不要假设有提供者 */
}
```

规则（全部是硬约定）：

- **枚举顺序 = 宿主插件加载顺序**（目录扫描 + 依赖拓扑排序后的创建顺序）。"第一个提供者
  生效、其余作为替补"是调用方的策略，broker 不替你做选择；`capture.pipeline` 对采集/保存
  取第 0 个、对处理器取全部。
- **`count`/`get` 任意线程可调**：流水线通常在自己的 worker 线程里取表，不需要回 main 线程。
  但 `get` 返回的是**提供者插件拥有的内存**：
  - `*out_table` 只在**该提供者加载期间**有效；提供者被禁用/卸载后立即失效；
  - `*out_owner` 字符串只在**下一次 broker 调用前**有效，要留就立刻 `strcpy` 到自己的缓冲。
- **不要缓存表**：每次执行都重新 `count`/`get`。缓存指针会在热卸载后变成悬空指针
  （同一个进程、没有保护页，表现是随机崩溃或读到垃圾函数指针）。
- **宿主不解释表内容、也不校验调用方身份**：broker 是"查谁实现了这个接口"的只读目录，
  不是安全边界（§6）。表里的函数指针是否完整（例如 `screen_capture` 缺 `describe`）
  由**调用方**自己判空。
- **`min_version`**：请求某接口的最低结构版本，传 `1` 拿 V1 表。老插件可能在表里没有新加的
  函数指针，调用前用 `SHOT_HAS_FIELD` 判空（例如老 `screen_capture` 没有可选的新函数）。
- **ABI 兼容**：broker 是 2.1 追加的服务，`SHOT_ABI_MAJOR` 仍是 2、`minor` 2.0→2.1；
  **旧 ABI 2.0 插件二进制仍可加载**（major 相同），只是拿不到 broker；新插件在 2.0 宿主上
  会看到 `query_interface` 返回 `NULL`，必须降级而不是崩。

> 实现位置（宿主侧，仅供维护者参考）：`include/host/hostCapabilityBroker.h` +
> `src/host/hostCapabilityBroker.cpp`，由 `HostRuntime` 持有；枚举走
> `PluginManager::getAllInstances()`，对每个实例 `queryInterface(iface, min_version)`，
> 非 `NULL` 即提供者。它**不认识任何具体能力**——新增一种可被消费的能力不需要改它。

> **脚本处理器也以 `shot.image_processor` 提供者参与**：`script_host`（id `script.host`，
> metadata `role: "script_host"`）自己实现 `shot.image_processor`，内部把 `scripts/` 下
> 启用的 Lua 处理器脚本按 `order` 串成一条链，对宿主只暴露**一张**表（见
> [`SCRIPTING.md`](SCRIPTING.md) §6.1）。所以流水线不需要为脚本做任何特殊处理：
> `count/get("shot.image_processor")` 照常枚举，`script.host` 就是一个普通提供者
> （按加载顺序通常排在原生处理器之后）；调用一次它会在内部串行跑完所有启用脚本，
> 单个脚本失败只 WARN 并继续（对宿主仍返回 0，流水线照常保存）。

## 3. metadata：`role` 与 `consumes`

流水线插件靠 metadata 把"我依赖哪些能力"声明给宿主，宿主据此做四件事
（字段定义见 [`METADATA.md`](METADATA.md) §4.4）：

```json
{
  "schema": 1,
  "abi": { "major": 2, "minor": 1 },
  "plugins": [
    {
      "id": "capture.pipeline",
      "name": "Capture Pipeline",
      "version": "1.0.0",
      "description": "把采集 / 处理 / 保存编排成一次截图（消费其它插件能力）",
      "role": "pipeline_host",
      "interfaces": [],
      "consumes": ["shot.screen_capture", "shot.image_processor", "shot.image_saver"],
      "requires": ["core>=0.2.0"],
      "provides": []
    }
  ]
}
```

> 第一方 `capture.pipeline` 的 `requires` 写 `core>=0.2.0`：它离不开 broker，老宿主上
> 直接不加载比"加载后每次截图失败"更清楚。新流水线同理，依赖 broker 就写 `core>=0.2.0`。

| 字段 | 语义 |
| --- | --- |
| `role` | 可选字符串，声明插件角色。已知值 `"pipeline_host"` = "我会代理消费其它插件能力"。宿主只用于展示（`plugin_list` 的 `role` 字段）与排查，不改变加载逻辑；第三方可自定义合法值（小写标识符） |
| `consumes` | 可选字符串数组，元素是**接口 id**（`shot.*` 或第三方前缀）。它**不是** `requires`：`requires` 是"缺了我不加载"，`consumes` 是"我运行时会去 broker 查这些接口的提供者，请在顺序/启停上配合我" |

### 3.1 加载顺序（拓扑边 provider → consumer）

若插件 A 的 `consumes` 包含接口 I，则**所有 metadata `interfaces` 里含 I 的插件**都排在
A 之前创建；多个提供者全部加边。这样流水线 `create()` 时所有可能的提供者都已加载，
第一条 `capture.request` 不会因为"采集插件还没起来"白失败一次。

### 3.2 禁用级联（入口 → 阶段子插件；设置页先确认）

插件之间的 `consumes` 表达的是**父子关系**：`capture.pipeline` 是入口/父插件，
`screen_capture` / 图像处理器 / `image_saver` 是它运行时消费的**阶段子插件**。一句话：
**禁用入口流水线时，设置页先确认，宿主先禁用入口再一并禁用它的阶段子插件；反之禁用
阶段子插件不级联、不被拒绝**（软依赖，入口运行时报 `capture.failed`）。禁用方向按
"入口 → 子插件"级联：

- **子插件集合**：已加载插件里 `interfaces` ∩ 目标插件 `consumes` 非空、且**只被目标使用**
  （还被其它已加载插件 `consumes` 的提供者不算公共子插件），`requires` 的提供者
  （`core` / `opencv` / 通用 lib_provider）不列入；**`role == "script_host"` 的运行时宿主
  也不列入**（即使它声明提供 `shot.image_processor`）——它代理脚本能力，不是入口专用的
  阶段子插件，禁用入口不应连带关掉脚本宿主（否则用户的动作脚本 / 托盘 / 热键贡献会被一起
  关掉）；该排除只作用于禁用级联与 `plugin_list.dependents`，script_host 仍按普通插件参与
  加载顺序、逆序卸载与热重扫的消费者保护；按加载顺序稳定排序，只统计加载中的实例。
- **用户路径（设置页）**：勾掉一个 `dependents` 非空的行时弹出确认框（正文列出它的阶段
  子插件）：「禁用 X 会同时禁用依赖它的 N 个插件：A、B…。一并禁用还是回退？」。选
  「一并禁用」保持取消勾选，点「应用」后由宿主执行；选「回退」恢复勾选、不发任何启停请求。
- **宿主路径**：`set_enabled(id, 0)` 内部**先禁用目标本身**，再逐个禁用它的阶段子插件
  （成功日志 `Plugin disabled by cascade: <child> (part of <P>)`；某个子插件失败则 WARN
  带原因、继续其余子插件，最后本次请求返回失败）。入口插件先走热卸载（`destroy` 退订、
  置停止、`join` 在途那张图），然后才轮到阶段子插件，所以不会出现"流水线还在、提供者
  已经没了"的半坏状态。
- **反向不再级联**：禁用阶段子插件（如 `screen_capture.main`）不被拒绝、也不会连带禁用
  入口——这是**软依赖**，入口下次执行时按既有路径报 `capture.failed`
  （`no_capture_plugin` / `no_saver_plugin` 等）。
- 这是**产品保护**，不是 ABI 强制：`disableOne` 里不再有"被依赖则拒绝"的检查，
  `plugin.error.required_by` 不再产生（宿主已删除该 i18n 键）。
- **级联启用不受影响**：启用 consumer 时宿主仍会先启用它 `requires` 的提供者（`requires`
  那条依赖图）。`requires` 的提供者只影响加载期预筛与启用级联；禁用它们同样不触发级联、
  不被拒绝，两者是两条不同的线。

### 3.3 卸载顺序（逆加载顺序）

宿主 `PluginManager::unloadAll()`（退出、以及批量热卸载）销毁实例改为**逆加载顺序**：

```
加载顺序：screen_capture → image_saver → capture.pipeline → clipboard → tray ...
卸载顺序：... tray → clipboard → capture.pipeline → image_saver → screen_capture
```

消费者先死、提供者后死。`capture.pipeline` 的 `destroy()` 会退订事件、置停止、丢弃未开始的
请求、`join` worker——正在执行的那张图走完才返回；此时三个提供者还活着，所以能力调用不会
落到已卸载的代码上。**这是"流水线执行期间插件不被卸掉"的真正机制**：插件自己拿不到宿主
生命周期锁，顺序是宿主给的，`consumes` 是顺序的依据。

> UI 插件的 `host.shutdown` / `deinit` 通知顺序保持 0.1.0 的行为不变（先通知 UI 收尾），
> 之后才按逆加载顺序销毁实例。

### 3.4 展示

`plugin_list` 每个条目追加四个字段（[`LISTS.md`](LISTS.md) §5.6）：`"role"`（没有则空串）、
`"consumes"`（数组）、`"interfaces"`（数组，本插件声明的能力接口）与 `"dependents"`
（数组，本插件消费的、只被它使用的已加载提供者——即它的**阶段子插件** id；字段名沿用旧
设计，语义是"子插件"；**`role == "script_host"` 的运行时宿主不列入**，见 §3.2）。设置页
插件页可以直接显示"流水线宿主 / 消费哪些接口"，并据 `dependents` 决定禁用该插件时是否弹
子插件确认框；不显示也不影响加载。**不要**为了展示新增 ABI 结构体或宿主服务。

## 4. 第三方接口命名空间

- **`shot.*` 是保留前缀**：`interfaces` 里的 `shot.*` id 必须是契约头里真实存在的能力；
  第三方插件想定义自己的新能力，用**自己的前缀**，例如 `acme.screen_recorder`、
  `acme.ocr_provider`。
- `cmake/ValidatePluginMeta.cmake` 的校验规则（构建期失败，不用等运行期）：
  - `shot.*`：必须能在契约头里找到对应 interface id 宏；
  - 其它前缀：匹配 `^[A-Za-z0-9_-]+(\.[A-Za-z0-9_-]+)+$`，且**不能以 `shot.` 开头**；
  - `consumes` 用同一套 id 规则；`role` 匹配 `^[a-z][a-z0-9_.-]*$`（空/缺省合法）。
- 第三方接口的**实现与消费都在插件之间**：提供者 `query_interface` 返回自己的表，消费者
  通过 broker 枚举。宿主不认识它，也不会替它做类型校验——**表结构由接口定义方自己发布**
  （建议在自己的 SDK/README 里写清 `struct_size`、返回值语义、线程模型）。
- 不要为了"新能力"改宿主：broker 是通用目录，只要双方语义一致就能工作。
- 事件主题同理：第三方用自己的前缀（`acme.recorder.*`），不要占用 `capture.*` /
  `lists.*` / `settings.*` 等宿主/第一方主题。

## 5. 零宿主改动新增一条流水线

以"录屏"为例（伪代码，真实模板见离线 SDK：核心 SDK + `plugfoundry-pipeline-sdk-<版本>-win64.zip`
叠加包里的 `pipeline/templates/pipeline_host/`，获取方式见 [`README_SDK.md`](README_SDK.md)；
最小可编译参考实现就是 `plugins/capture_pipeline`）。

### 5.1 步骤

1. **起插件包**：`metadata.json` 声明 `id`、`role: "pipeline_host"`、`interfaces: []`、
   `consumes: ["<要消费的接口 id>"...]`、`requires: ["core>=0.2.0"]`、`abi.minor: 1`；
2. **写入口**：唯一导出 `shot_module_entry`；`create()` 里取 `host`、订阅自己的触发主题、
   启动 worker 线程；`destroy()` 里退订 → 置停止 → 丢弃未开始请求 → `join`；
3. **取能力**：worker 里用 `shot.host.capabilities` 的 `count/get` 拿提供者表，**每次执行
   重新取**；判空（`SHOT_HAS_FIELD`）后调用；
4. **发结果**：用事件总线发布自己的结果主题；大对象（像素/帧）不放总线，写文件或走自己的
   frame 接口（负载上限 64 KiB，见 [`EVENT_BUS.md`](EVENT_BUS.md) §5）；
5. **贡献入口（可选，但推荐）**：
   - `cli_command_list` 一条别名（`id` 不能与 `--settings` / `--quit` / `--publish` 等宿主
     原生命令重名），让 `PlugFoundry --my-command` 可用；
   - `tray_command_list` 一条菜单项（`event` 指向自己的触发主题），托盘点击只发布事件；
   - `hotkey_list` 一条热键（`event` 指向自己的触发主题），注册由 hotkey provider 做；
   - i18n 语言表（插件名/描述/托盘 label/失败原因），见 [`I18N.md`](I18N.md)；
6. **自检**：`PlugFoundry.exe --test-plugin build/bin/plugins/<dll> --json-out report.json`；
   装进 `bin/plugins/` 后先用 `--publish <自己的触发主题> --expect <自己的结果主题>` 验收，
   再试托盘/热键/设置页。

**宿主一行都不用改。** 不存在"新流水线要加一个宿主服务/CLI 开关"的步骤——如果你发现必须
改宿主才能做，先回头看是不是把"数据形状"塞进了 ABI（[`LISTS.md`](LISTS.md) §1）。

### 5.2 录屏伪代码

```cpp
// metadata.json（关键字段）
// {"id":"acme.recorder","role":"pipeline_host","interfaces":[],
//  "consumes":["shot.screen_capture"],"requires":["core>=0.2.0"],"abi":{"major":2,"minor":1}}
// 插件贡献的别名（在 create() 里 publish）：
//   {"list":"cli_command_list","owner":"acme.recorder","items":[
//     {"id":"record","event":"acme.recorder.start","data":"{\"seconds\":3}",
//      "expect":["acme.recorder.done"],"fail":["acme.recorder.failed"],"timeout_ms":120000}]}

// create(index, host) ------------------------------------------------
auto* self = new Recorder(host);
self->bus.subscribe("acme.recorder.start", &Recorder::onStart, self);  // 回调只入队
self->broker = (const ShotHostCapabilitiesV1*)
    host->query_interface(host->host_context, SHOT_HOST_IFACE_CAPABILITIES, 1);
if (self->broker != nullptr) {
    self->worker = std::thread(&Recorder::workerLoop, self);           // 自己的线程
}
self->publishListsAdd(...);  // cli_command_list / tray_command_list / i18n_source_list

// workerLoop() -------------------------------------------------------
while (!stopping) {
    auto job = takeFromQueue();                    // 有界队列；满了在 onStart 里丢弃 + WARN
    if (!job) continue;
    // 1) 每次执行重新取能力表，不要缓存
    const void* table = nullptr; const char* owner = nullptr;
    if (broker->count(ctx, "shot.screen_capture", 1) == 0 ||
        broker->get(ctx, "shot.screen_capture", 1, 0, &table, &owner) != 0) {
        publishFailed("capture", "没有可用的屏幕采集插件"); continue;  // 自己的失败主题
    }
    const auto* capture = static_cast<const ShotScreenCaptureV1*>(table);
    if (!SHOT_HAS_FIELD(capture, ShotScreenCaptureV1, capture)) { /* 失败 */ continue; }
    // 2) 自己定义帧率/时长/编码策略（宿主不参与）
    for (int i = 0; i < frames && !stopping; ++i) {
        ShotCaptureInfo info{}; info.struct_size = sizeof(info);
        if (capture->describe(capture->self, &info) != 0) { /* 失败 */ break; }
        auto pixels = allocBgra8(info.width, info.height);
        ShotImage image = makeShotImage(pixels, info);
        if (capture->capture(capture->self, &image) != 0) { /* 失败 */ break; }
        appendFrame(encoder, image);               // 编码/落盘都在本线程
        std::this_thread::sleep_until(nextFrameTime());
    }
    // 3) 发布结果主题（订阅回调仍会在 main 线程执行）
    bus.publish("acme.recorder.done", R"({"path":"out.mp4","frames":72})");
}

// destroy() ----------------------------------------------------------
bus.unsubscribe(self);                    // 1. 先退订，之后不会再有新任务
stopping = true; queueCv.notify_all();    // 2. 置停止
discardQueued();                          // 3. 丢弃未开始的请求
worker.join();                            // 4. 正在录的那段走完再返回
```

注意几个刻意的点：

- **入口事件不要叫 `capture.request`**：那是截图流水线的主题；录屏用自己的前缀，否则两条
  流水线会同时消费同一条请求（事件总线是广播）。
- **失败要发自己的失败主题**（例如 `acme.recorder.failed`），别冒充 `capture.failed`
  （它的 `stage` 只有 `capture`/`save` 两个值，语义属于截图流水线）。
- **`--expect` 只等你自己发的主题**：CLI 别名表里的 `expect`/`fail` 必须指向本插件发布的
  主题，宿主不解释主题含义。
- 录屏要持续占着采集插件：采集插件是录屏入口**消费的阶段子插件** —— 用户禁用**录屏入口**
  时设置页先弹确认框，确认后宿主会**先禁用本插件**（连带在途的录制收尾）、再一并禁用采集
  插件（§3.2），不会出现"采集没了、录屏还在跑"的半坏状态。**反向是软依赖**：用户单独禁用
  采集插件不被拒绝、也不连带禁用入口，录屏插件下次启动时按自己的失败路径报错。这是声明
  `consumes` 的第二个好处。

## 6. 权限与信任模型（必须写清）

- **同一个进程、没有沙箱**：插件 DLL 直接跑在宿主地址空间里，能读写宿主与其它插件的内存。
  broker、事件总线、列表协议都**没有调用方身份校验**（事件负载里没有 sender 字段），
  它们防的是"正常插件写错参数"，不是恶意代码。
- **`consumes` 是声明，不是权限**：它只影响加载顺序、入口禁用时的阶段子插件级联和卸载
  顺序；broker 不检查 "你声明了吗"——任何插件都能 `count/get` 任何接口。同理，没有声明
  `consumes` 的插件也能调 broker，只是宿主不会为它排序/级联。
- **装插件 = 完全信任**。宿主不签名、不校验哈希、不隔离进程；只根据 metadata 做兼容性
  （`abi`）与依赖检查。**不要加载来路不明的 DLL/SO**；发布方自己负责完整性校验。
- **禁用级联不是安全机制**：它只是让用户禁用入口时一并摘掉它消费的阶段子插件，避免留下
  "没有入口、子插件孤零零加载"的无意义状态；恶意插件想绕过完全可以自己调能力（或者直接
  崩掉进程）。真正的边界是"别装不信任的插件"。
- **ABI 兼容是硬边界**：`abi_major` 不同（例如 2.x 插件装进 3.0 宿主）宿主拒绝加载；
  `abi_minor` 偏大只 INFO 并只请求宿主认识的版本。老 2.0 插件在 2.1 宿主上照常工作，
  只是没有 broker（用到 broker 的新插件必须判 `NULL` 降级）。

## 7. 常见错误

| 现象 | 根因 | 改法 |
| --- | --- | --- |
| 构建期报 `interfaces` 里的 id 不存在 | `shot.*` 拼错，或用了第三方前缀却写成 `shot.acme_xxx` | 契约里有的用 `shot.*`；自己的新能力用作者前缀（`acme.*`） |
| 构建期报 id 格式非法 | 用了下划线以外的分隔、单段 id、或以 `shot.` 开头的第三方 id | 改成 `^[A-Za-z0-9_-]+(\.[A-Za-z0-9_-]+)+$` 且不以 `shot.` 开头 |
| 流水线第一个请求偶发"没有提供者" | 没写 `consumes`，提供者排在流水线之后加载；或插件在 `init`/模块级提前取表 | 把接口 id 写进 `consumes`，让宿主拓扑排序；`create()` 之后再取表 |
| 禁用入口流水线时设置页弹「一并禁用」确认框 | 该插件的 `dependents` 非空（它消费的阶段子插件还在加载） | 这是期望行为：确认后宿主先禁用入口本身、再一并禁用它的阶段子插件；不想动就点「回退」。直接调 `set_enabled(id, 0)` 同样级联。**反向**：禁用子插件不弹框、不被拒绝，入口下次执行报 `capture.failed` |
| 热卸载后流水线崩溃 / 读到垃圾函数指针 | 缓存了 broker 返回的能力表 | 每次执行重新 `count`/`get`；不要跨请求保存 `*out_table`/`*out_owner` |
| `--my-command` 是"未知参数"（exit 2） | 别名没登记：`cli_command_list` 的 `owner` 不是自己的插件 id / 插件没加载 / 与宿主原生命令重名 | 检查 `lists.add` 的 owner、插件状态与 `--help`；别名在插件加载后才存在 |
| 两条流水线互相抢请求 | 两条流水线订阅了同一个入口主题（事件总线是广播，不是队列） | 各自用自己前缀的入口/结果主题 |
| 流水线回调里卡住整个 UI | 在事件订阅回调里做了采集/编码等耗时工作 | 回调只拷贝 + 入队，执行放自己的 worker 线程 |
| 像素数据发事件失败/被丢 | 单条负载上限 64 KiB | 像素落文件或走自己的 frame 接口，事件只带路径/元数据 |
| 卸载时崩 / 宿主退出卡住 | `destroy()` 没退订、没 `join`，或 worker 在等一个不会来的任务 | `destroy` 顺序：退订 → 置停止 → 丢弃未开始 → `join` |
| 老宿主上插件显示降级 | 宿主 ABI 2.0 没有 broker / 某些新服务 | `query_interface` 返回 `NULL` 时按"没有该能力"处理，不要解引用 |

## 8. 检查清单（提交新流水线前）

- [ ] `metadata.json`：`role: "pipeline_host"`、`consumes` 覆盖全部要消费的接口、
      `interfaces: []`（或列出自己真正实现的具名能力）、`abi.major` 与契约头一致、
      `requires: ["core>=0.2.0"]`。
- [ ] 插件 id 全局唯一、不是宿主保留名；接口/主题用自己前缀，不占用 `shot.*`、`capture.*`。
- [ ] `create` 里订阅、`destroy` 里退订并 `join` 线程；回调只入队。
- [ ] 每次执行重新 `count/get` broker，调用前 `SHOT_HAS_FIELD` 判空，不缓存表。
- [ ] 失败有明确的失败主题/日志（不要冒用 `capture.failed` 的 `stage` 语义）。
- [ ] 事件负载 < 64 KiB；像素走文件/frame 服务。
- [ ] CLI 别名 / 托盘 / 热键贡献都登记在 [`LISTS.md`](LISTS.md) 对应 schema 里且 owner 正确。
- [ ] `--test-plugin` PASS；装进真实宿主后 `--publish ... --expect ...` 与托盘/热键各跑一次。
- [ ] 没有为了这条流水线改宿主 `src/`、`include/`（`plugin_api` 契约头除外）或 CMake 插件清单。
