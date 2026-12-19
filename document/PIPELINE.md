# 流水线插件与能力代理（`shot.host.capabilities`）

这份文档回答一个问题：**怎么在不改宿主的前提下，加一条新的"消费其它插件能力"的流水线**
（截图、录屏、连拍、OCR、上传……）。0.2.0 起截图流水线自己就是一个插件
（`plugins/capture_pipeline`），宿主里不再有任何截图编排代码——它就是按本文的规则工作的
第一个参考实现。

第一次读建议顺序：§1 为什么 → §2 broker 接口 → §3 metadata 的 `role`/`consumes` →
§5 写一条流水线（含录屏伪代码）→ §7 常见错误。

> **版本坐标**：当前契约是 **ABI 2.2**。broker `shot.host.capabilities` 是 **ABI 2.1 追加**
> 的宿主服务（历史事实，仍是流水线借能力的唯一入口）；ABI 2.2 只追加了插件提供的能力
> `shot.image_pipeline`（由 `capture.pipeline` 实现、经同一个 broker 枚举/借用），
> **没有新增宿主服务**。一条流水线可以有多个入口：事件入口（异步）+ 外部插件带入已合成图
> 的能力入口（同步，如 `capture.pipeline` 的 `shot.image_pipeline`，见 §5.3）。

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

## 2. broker：`shot.host.capabilities`（ABI 2.1 追加的宿主服务）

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

> broker 是**通用代理**：按 id 枚举"加载顺序里实现了该接口的已加载插件"，把提供者的
> `query_interface` 返回值原样交回；它**不解释任何能力表**，也不硬编码
> `shot.image_pipeline`（后者与 `shot.screen_capture` / `shot.image_processor` /
> `shot.image_saver` 一样，只是某个插件在 `query_interface` 里回答的具名能力表）。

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
  取第 0 个、对处理器取全部；`long_capture` 等消费方对 `shot.image_pipeline` 取第一个可用
  提供者（ABI 2.2）。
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
- **ABI 兼容**：broker 是 **2.1 追加**的宿主服务（当前契约 2.2；2.2 追加的是插件能力
  `shot.image_pipeline`，没有新增宿主服务），`SHOT_ABI_MAJOR` 仍是 2、`minor`
  2.0→2.1→2.2；**旧 ABI 2.0 / 2.1 插件二进制仍可加载**（major 相同），只是 2.0 插件拿不到
  broker、2.1 及更老宿主上没有 `shot.image_pipeline`。新插件在 2.0 宿主上会看到
  `query_interface` 返回 `NULL`，必须降级而不是崩；用到 `shot.image_pipeline` 的入口在
  2.1 及更老宿主上按 §3.2/§5.3 的不可用路径处理。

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
  "abi": { "major": 2, "minor": 2 },
  "plugins": [
    {
      "id": "capture.pipeline",
      "name": "Capture Pipeline",
      "version": "0.2.0",
      "description": "截图流水线：订阅 capture.request，并通过 shot.image_pipeline 同步接受已合成图像",
      "role": "pipeline_host",
      "interfaces": ["shot.image_pipeline"],
      "consumes": ["shot.screen_capture", "shot.image_processor", "shot.image_saver"],
      "requires": ["core>=0.2.0"],
      "provides": []
    }
  ]
}
```

> 第一方 `capture.pipeline` 的 `requires` 写 `core>=0.2.0`：它离不开 broker，老宿主上
> 直接不加载比"加载后每次截图失败"更清楚。新流水线同理，依赖 broker 就写 `core>=0.2.0`。
> 它自己的 `interfaces` 声明 ABI 2.2 追加的 `shot.image_pipeline`（作为提供者，供长截图等
> 已合成图像入口同步提交整图，见 §5.3）；`consumes` 仍是它借用的三类阶段能力，`abi.minor`
> 写当前契约的 2。消费方 `plugins/long_capture` 在自己的 metadata 写
> `consumes: ["shot.image_pipeline"]`。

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
- **消费方不是阶段子插件**：`long_capture` 声明 `consumes: ["shot.image_pipeline"]` 是为了让
  提供者 `capture.pipeline` 先加载、自己先销毁；它不提供 `capture.pipeline` 所消费的接口，
  因此禁用 `capture.pipeline` 时不会级联禁用 `long_capture`。后者留在已加载列表里，最终
  保存经 broker 找不到可用提供者，按本地化"截图流水线不可用，无法保存长图"报错、不落盘、
  不发 `capture.*` 事件（见 [`CAPTURE.md`](CAPTURE.md) §1.2 与 `plugins/long_capture/README.md`）。
- 这是**产品保护**，不是 ABI 强制：`disableOne` 里不再有"被依赖则拒绝"的检查，
  `plugin.error.required_by` 不再产生（宿主已删除该 i18n 键）。
- **级联启用不受影响**：启用 consumer 时宿主仍会先启用它 `requires` 的提供者（`requires`
  那条依赖图）。`requires` 的提供者只影响加载期预筛与启用级联；禁用它们同样不触发级联、
  不被拒绝，两者是两条不同的线。

### 3.3 卸载顺序（逆加载顺序）

宿主 `PluginManager::unloadAll()`（退出、以及批量热卸载）销毁实例改为**逆加载顺序**：

```
加载顺序：screen_capture → image_saver → capture.pipeline → long_capture → clipboard → tray ...
卸载顺序：... tray → clipboard → long_capture → capture.pipeline → image_saver → screen_capture
```

消费者先死、提供者后死。`capture.pipeline` 的 `destroy()` 会退订事件、置停止、丢弃未开始的
请求、取消排队同步任务、`join` worker，并等所有在途 `finalize` 调用离开对象——正在执行的
那张图/同步任务走完才返回；此时三个提供者还活着，所以能力调用不会落到已卸载的代码上。
`long_capture` 等 `shot.image_pipeline` 消费者先于 `capture.pipeline` 销毁（其 `consumes`
让提供者排在它之前创建）。**这是"流水线执行期间插件不被卸掉"的真正机制**：插件自己拿不到
宿主生命周期锁，顺序是宿主给的，`consumes` 是顺序的依据；处理器/保存器同一实例由
`capture.pipeline` 自己的同一个 worker 串行调用，不会并发。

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
- **插件提供的能力也在同一个 broker 里**：`shot.image_pipeline`（ABI 2.2，契约
  `include/plugin_api/image_pipeline.h`）就是第一方例子——它**不是宿主服务**，而是
  `capture.pipeline` 在自己的能力目录/`query_interface` 里回答、并在 metadata `interfaces`
  声明的能力表；宿主不硬编码它的语义，broker 只按 id 枚举并把表与 `self` 交给调用方。
  消费方 `long_capture` 声明 `consumes: ["shot.image_pipeline"]`，保存时经 broker 实时取表
  调用 `ShotImagePipelineV1::finalize`（见 [`CAPTURE.md`](CAPTURE.md) §1.2）。
- **第三方接口的提供者与消费者都在插件之间**，机制完全相同：提供者用自己前缀的 interface id
  回答 `query_interface`，消费者把它写进 `consumes` 并经 broker 取表；宿主不认识它，也不做
  类型校验，表结构由接口定义方自己发布（在 README/SDK 里写清 `struct_size`、版本、返回码、
  线程模型）。不要因为要加新能力就新增宿主服务或改 broker。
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

一条流水线**可以有多个入口**：除了事件主题入口（异步、回调只入队），还可以暴露自己的
具名能力，让外部插件把**已经就绪的数据**同步交进来。第一方 `capture.pipeline` 就是两入口
样板：入口 A 是 `capture.request` 事件，入口 B 是 ABI 2.2 的 `shot.image_pipeline`
（`ShotImagePipelineV1::finalize`，见 §5.3 与 [`CAPTURE.md`](CAPTURE.md) §1.2）。是否共用
worker/末端、是否提供能力入口，都由流水线插件自己决定；宿主与 broker 不规定也不解释。

### 5.1 步骤

1. **起插件包**：`metadata.json` 声明 `id`、`role: "pipeline_host"`、`interfaces: []`
   （只在你自己提供具名能力时才列，例如 `capture.pipeline` 在 2.2 写 `["shot.image_pipeline"]`）、
   `consumes: ["<要消费的接口 id>"...]`、`requires: ["core>=0.2.0"]`、`abi.minor: 1`（最低：
   broker 自 ABI 2.1 起；当前契约 ABI 2.2，写最低需要即可，仅实现 2.2 新增的
   `shot.image_pipeline` 时才需要写 2）；
2. **写入口**：唯一导出 `shot_module_entry`；`create()` 里取 `host`、订阅自己的触发主题、
   启动 worker 线程；`destroy()` 里退订 → 置停止 → 丢弃未开始请求 → `join`（有同步能力
   入口时还要取消未执行的同步任务、唤醒等待者并等在途调用离开，见 §5.3）；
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
//  ↑ 录屏只用 broker 借采集，abi.minor 写最低需要 1（broker 自 ABI 2.1 起）；当前契约为 2.2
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
- **录屏/连拍不要改走 `shot.image_pipeline`**：每帧需要原始像素的流水线直接循环借
  `shot.screen_capture`（本伪代码就是如此）并在自己的 worker 编码；`shot.image_pipeline`
  只接收"已经拼好、已经就绪"的整张 BGRA8 图交给公共末端，不用于每帧采集，也不是录屏的
  必经通道。

### 5.3 多入口示例：事件入口 + `shot.image_pipeline`（已合成图提交）

`capture.pipeline` 同时有两条入口，二者都**不需要宿主为它们加代码**：

| 入口 | 触发者/调用者 | 形态 | 交给流水线的内容 | 实现位置 |
| --- | --- | --- | --- | --- |
| A：`capture.request` | 托盘/热键/`region_selector`/CLI 别名/`--publish` → 事件总线 | 异步事件；回调只拷贝负载入队 | 空（整屏）或 `region` 负载；流水线自己借 `shot.screen_capture` 采集并裁剪 | `plugins/capture_pipeline` |
| B：`shot.image_pipeline` | 外部插件（`long_capture` 等）的 worker/会话线程 → broker 取表 | 同步能力调用 `finalize`；阻塞到完成/取消 | 调用方已拼好、已就绪的 BGRA8 `ShotImage` 与可选 `options_json`（默认全部处理器，可按次跳过处理器）；流水线不采集、不裁剪、不转格式 | `plugins/capture_pipeline` 的 `ShotImagePipelineV1` |

入口 B 的调用方（示意，完整返回码/缓冲语义见 [`CAPTURE.md`](CAPTURE.md) §1.2）：

```cpp
// metadata.json: "consumes": ["shot.image_pipeline"]（提供者先加载、消费者先销毁）
// 每次保存都重新经 broker 取表；capability 来自 ShotHostCapabilitiesV1::get
const auto* ops = static_cast<const ShotImagePipelineV1*>(capability.table);
if (ops != nullptr && SHOT_HAS_FIELD(ops, ShotImagePipelineV1, finalize) &&
    ops->finalize != nullptr) {
    char path[1024] = {};
    std::uint32_t processors = 0;
    // options_json（JSON 选项 v1）：NULL / "" / 纯 ASCII 空白 / {} / {"skip_processors":false}
    // = 默认运行全部处理器；{"skip_processors":true} 只跳过全部处理器（不枚举、不调用，
    // processors=0），仍由同一 worker 串行交给首个 image_saver 保存并只发一条 capture.done/failed。
    // 是否跳过只按来源按次选择，不要默认跳；options_json 只在本次调用期间有效（入队前解析，
    // 返回后无需保留该字符串）。这里传 nullptr 即默认全处理器；确实要跳过时才传对应 JSON。
    const std::int32_t rc =
        ops->finalize(capability.self, &image, nullptr, path, sizeof(path), &processors);
    // rc：0 = 成功且已发 capture.done（跳过处理器时 processors=0）；3 = 保存失败且已发 capture.failed(stage=save)
    // 1 = 参数/options_json 非法、2 = 不可用/停止/排队取消：不入队或未执行，不发任何 capture.* 事件
} else {
    // 老宿主没有 shot.image_pipeline（ABI 2.2 追加）或提供者缺失：按不可用降级，不要崩
}
```

入口 B 的 `options_json`（JSON 选项 v1，`image` 之后、`path` 之前的第三个参数）：可为 `NULL`；空串、纯 ASCII
空白（空格/`\t`/`\n`/`\r`/`\v`/`\f`）、`{}` 或 `{"skip_processors":false}` = 默认运行全部
`shot.image_processor`；仅 `{"skip_processors":true}` = 跳过全部处理器（不枚举、不调用，`processors=0`），
但**不跳过**首个 `shot.image_saver`（`directory=NULL`、`basename=NULL`，格式/目录/质量/文件名服从保存器配置）、
同一个 worker 串行，并只发唯一一条 `capture.done` / `capture.failed`。非 `NULL` 时必须是 NUL 结尾、≤ **4096**
字节（不含 NUL）的 UTF-8 JSON **对象**，只支持 `skip_processors` 且值必须是 JSON boolean；未知 key、错类型、
非对象、非法 JSON（含 UTF-8 BOM）、尾随垃圾、超长一律严格拒绝并返回 `1`（不入队、不执行、不发事件），不会
静默忽略；与 `2`（不可用/停止/取消，未执行、不发事件）、`3`（已执行到保存失败且已发 `capture.failed`）区分，
`0` 成功且已发 `capture.done`（跳过时 `processors=0`）。解析在调用线程、入队前完成，只保留 bool，返回后
无需保留该字符串；选项只影响本次调用，由调用来源按次选择，默认传 `nullptr` 运行全部处理器，不要默认跳过
（`long_capture` 即传 `nullptr`）。

提供者一侧要做的只是像任何插件能力一样：在自己的 `ShotIfaceEntry kIfaces[]` 里回答
`SHOT_IFACE_IMAGE_PIPELINE`（`ShotImagePipelineV1`，v1）、在 metadata `interfaces` 声明它，
并在 `create` 时把能力回调要用到的状态准备好（`self` 是提供者不透明实例指针）。宿主
`PluginManager`/broker 不认识这个具体接口：`count/get("shot.image_pipeline", 1, i)` 只是
枚举在 `query_interface` 里回答了该 id 的已加载插件，把它给的 `table` 与 `self` 原样转交。

第一方实现里，入口 A 与入口 B **共用同一个 worker、同一个 FIFO 队列和同一个公共末端**
（默认全部 `image_processor` → 第一个 `image_saver` → 发布唯一一条 `capture.done`/`capture.failed`；
入口 B 仅显式传 `{"skip_processors":true}` 时整步跳过处理器，仍由同一 worker 保存并只发一条事件，
`processors=0`），所以同一处理器/保存器实例不会并发调用；同步任务不占异步队列上限 4、绝不因满丢弃，`stop()`
取消未执行同步任务并唤醒调用者，等在途 `finalize` 离开对象后才返回（细节见
[`CAPTURE.md`](CAPTURE.md) §8.1）。这些**是 `capture.pipeline` 的实现选择**；新的流水线
可以只有一个事件入口，也可以按需再提供自己的具名能力入口（第三方接口用作者前缀，例如
`acme.recorder.frame_source`），不要求照搬两入口或共用 worker。

`shot.image_pipeline` 的定位只有"已就绪 BGRA8 整图的公共末端"：长截图的每帧采集/拼接仍在
`long_capture` 自己线程与内存里完成（自带 GDI 采集），只在最终保存提交一次整图；录屏/连拍
每帧也不经过它。若需求是"每帧都走同一处理/保存链"，那是另一条流水线/另一项设计，不是
ABI 2.2 这个能力的语义。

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
  `abi_minor` 偏大只 INFO 并只请求宿主认识的版本。当前契约为 2.2：老 2.0 插件在 2.2 宿主
  上照常工作（只是没有 broker）；只用 broker 的 2.1 插件在 2.2 宿主照常工作，但没有
  `shot.image_pipeline`（ABI 2.2 追加、由 `capture.pipeline` 提供）——用到该能力的入口
  （如长截图最终保存）在老宿主上必须按"不可用/未取到表"降级，不能假设一定有提供者。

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
| 卸载时崩 / 宿主退出卡住 | `destroy()` 没退订、没 `join`，或 worker 在等一个不会来的任务；有同步能力入口时没唤醒被取消的调用者/没等在途调用离开 | `destroy` 顺序：退订 → 置停止 → 丢弃未开始 → `join`；同步入口再取消未执行任务、唤醒等待者并等在途 `finalize` 归还（[`CAPTURE.md`](CAPTURE.md) §8.1） |
| 老宿主上插件显示降级 | 宿主 ABI 2.0 没有 broker，或 ABI 2.1 及更老没有 `shot.image_pipeline` / 某些新服务 | `query_interface`/broker 找不到时按"没有该能力"处理，不要解引用；长截图保存报本地化不可用错误、不落盘不发事件 |
| `finalize` 卡住 / 死锁 / 返回后崩 | 在宿主 main 线程同步调用，或在流水线 worker/处理器/保存器回调里重入；或把只在调用期间有效的 `options_json` 当成长期字符串 | 只在外部插件自己的非 main 线程调用；`image`/`data` 保持有效到返回；`options_json` 入队前已解析为 bool、返回后无需保留；不同时在回调里重入；同步任务不占异步上限 4、不丢弃，`stop` 会取消未执行任务（返回 2）并等在途调用离开 |
| `options_json` 传了未知选项/错类型被静默当作默认，或以为跳过处理器连保存也跳过 | JSON 选项 v1 严格校验：未知 key、错类型、非对象、非法 JSON（含 BOM）、尾随垃圾、超长返回 1；`{"skip_processors":true}` 只省处理器，仍由同一个 worker 串行保存并只发一条事件（`processors=0`） | 默认传 `NULL`/`nullptr` 运行全部处理器；仅确实要跳过全部处理器时按次传 `{"skip_processors":true}`；按 1（参数/选项非法）、2（不可用/停止/取消）、3（保存失败且已发事件）区分处理 |
| 长截图最终保存仍落成固定 PNG / 处理器不生效 / 收到两条 `capture.done` | 还在用自写保存器、自读 `image_saver.main/directory` 或自发布 `capture.*` | 改用 `shot.image_pipeline::finalize` 公共末端：`directory/basename=NULL` 服从保存器配置，默认（`options_json` 传 `nullptr`）执行全部处理器并发布唯一一条事件；仅来源按次显式 `{"skip_processors":true}` 才跳过处理器（仍照常保存并只发唯一一条事件）；`capture.pipeline` 缺失/禁用时只报不可用错误、不再回退自写 |

## 8. 检查清单（提交新流水线前）

- [ ] `metadata.json`：`role: "pipeline_host"`、`consumes` 覆盖全部要消费的接口、
      `interfaces: []`（或列出自己真正实现的具名能力）、`abi.major` 与契约头一致、
      `requires: ["core>=0.2.0"]`。
- [ ] 插件 id 全局唯一、不是宿主保留名；接口/主题用自己前缀，不占用 `shot.*`、`capture.*`。
- [ ] `create` 里订阅、`destroy` 里退订并 `join` 线程；回调只入队。
- [ ] 每次执行重新 `count/get` broker，调用前 `SHOT_HAS_FIELD` 判空，不缓存表。
- [ ] 消费 `shot.image_pipeline` 的入口在 `consumes` 声明它、只在非 main 线程同步调用
      `finalize(self, image, options_json, path, path_size, processors)`、按返回码 0/1/2/3 处理并保持
      `image`/`data` 到返回；`options_json` 默认传 `nullptr`（全部处理器），仅在需要时按次传
      `{"skip_processors":true}`（只省处理器，不省 saver/事件/串行，`processors=0`），返回后无需保留
      该字符串；不把每帧采集或录屏接进 `shot.image_pipeline`。
- [ ] 若你自己提供具名能力入口（例如 `shot.image_pipeline`，需要 `abi.minor` 至少 2）：
      metadata `interfaces` 声明它、能力目录回答它；同步任务与 `stop()` 的取消/唤醒/等在途
      调用离开语义写清并自测（可参考 `plugins/capture_pipeline`）。
- [ ] 失败有明确的失败主题/日志（不要冒用 `capture.failed` 的 `stage` 语义）。
- [ ] 事件负载 < 64 KiB；像素走文件/frame 服务。
- [ ] CLI 别名 / 托盘 / 热键贡献都登记在 [`LISTS.md`](LISTS.md) 对应 schema 里且 owner 正确。
- [ ] `--test-plugin` PASS；装进真实宿主后 `--publish ... --expect ...` 与托盘/热键各跑一次。
- [ ] 没有为了这条流水线改宿主 `src/`、`include/`（`plugin_api` 契约头除外）或 CMake 插件清单。
