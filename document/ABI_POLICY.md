# ABI 政策与登记表

这份文档是契约头（`include/plugin_api.h` 汇总头 + `include/plugin_api/*.h` 子头）的
人读部分：契约为什么这么写、什么能改、什么绝对不能改，以及所有跨边界标识符的登记表。
**改契约之前先读这里。**

> **产品更名与 legacy 前缀（0.3.0）**：宿主产品由 **Plugin-shot** 更名为 **PlugFoundry**
> （中文「插件工坊」）。契约里的 `shot.*` interface id / 宿主服务 id、`SHOT_*` 宏、`shot::`
> C++ 命名空间与唯一导出符号 `shot_module_entry` **全部保持不变**——它们是 **legacy 前缀**，
> 只为兼容既有插件与已发布的 ABI（当前 2.2）。新增能力沿用同一前缀即可，**不要**为品牌改名
> 动契约；插件 id 前缀、配置键 `<owner>/<id>` 同理不改。

## 0. 契约头的结构

`include/plugin_api.h` 现在只是**汇总头，只做 include**；正文按主题拆在同目录的
`plugin_api/` 下（与 `include/shot_plugin_helpers.h` + `shot_plugin_helpers/` 同一套组织方式）。
子头之间用 `#include "plugin_api/xxx.h"` 显式声明依赖，每个子头各自 `#pragma once`（不用
include guard）；插件源码照旧只写 `#include "plugin_api.h"`，子头位置对插件透明。

| 文件 | 负责什么 |
| --- | --- |
| `plugin_api/basics.h` | 契约 banner 与三条纪律、`SHOT_ABI_MAJOR` / `SHOT_ABI_MINOR`、前向 typedef、`struct_size` 读取规则（`SHOT_REQUIRES` / `SHOT_HAS_FIELD` / `SHOT_STATIC_ASSERT`）、`SHOT_LOG_*` |
| `plugin_api/interfaces.h` | 全部 interface id 宏（`SHOT_IFACE_*` 与 `SHOT_HOST_IFACE_*`），本文档 §4 登记表在代码里的副本 |
| `plugin_api/image.h` | `ShotImage` 与 `SHOT_PIXEL_FORMAT_*`（图像数据契约） |
| `plugin_api/plugin_info.h` | `ShotPluginInfo` 与 `PLUGIN_META_START_MARKER` / `PLUGIN_META_END_MARKER` |
| `plugin_api/image_processor.h` | `shot.image_processor` 函数表 |
| `plugin_api/lib_provider.h` | `shot.lib_provider` 函数表 |
| `plugin_api/configurable.h` | `SHOT_CONFIG_KIND_*`、`ShotConfigDesc`、`shot.configurable` 函数表 |
| `plugin_api/ui_provider.h` | `ShotEvent` 与 `shot.ui_provider` 函数表 |
| `plugin_api/screen_capture.h` | `ShotCaptureInfo` 与 `shot.screen_capture` 函数表 |
| `plugin_api/image_saver.h` | `shot.image_saver` 函数表 |
| `plugin_api/image_pipeline.h` | `shot.image_pipeline` 函数表（ABI 2.2，尚未发布；由 `capture.pipeline` 提供，提交已合成图像，可用 `options_json` 跳过处理器） |
| `plugin_api/host_services.h` | `ShotHostServices` 与六个宿主服务结构体（config / board_msg / event_bus / plugin_lists / plugin_registry / capabilities，含 `ShotPluginStatus`、`SHOT_PLUGIN_STATE_*` 与能力代理包装结构 `ShotHostCapabilityV1`） |
| `plugin_api/module.h` | `ShotModule` 与唯一导出 `shot_module_entry()` |
| `plugin_api/abi_layout.h` | 全部 `static_assert` 布局锚点（§6 的机器可读副本），汇总头里**最后** include |

构建期按文本读契约的脚本（`cmake/ValidatePluginMeta.cmake`、`cmake/AppendPluginMeta.cmake`）
经 `cmake/ReadContractHeader.cmake` 把汇总头与全部子头拼成整份文本再匹配，
所以别把宏或结构体放回汇总头，也别在 `plugin_api/` 下再嵌套子目录。

## 1. 版本规则

| 版本 | 含义 | 什么时候递增 |
| --- | --- | --- |
| `SHOT_ABI_MAJOR` | 布局或语义不兼容 | 改了已有字段的顺序 / 类型 / 含义，或改了导出符号 |
| `SHOT_ABI_MINOR` | 只追加了能力 | 新增能力结构体、新增可选字段、新增 interface id |

宿主的判定：`abi_major` 必须相等；`abi_minor` 大于宿主时照常加载，但只会请求
宿主自己认识的接口版本（插件必须能在"较老的宿主"上降级运行）。

当前版本 `SHOT_ABI_MAJOR = 2` / `SHOT_ABI_MINOR = 2`。

2.2 追加了 `shot.image_pipeline`（`ShotImagePipelineV1`，由 `capture.pipeline` 插件提供）：
长截图等已经自己合成好 BGRA8 整图的入口不必再伪造 `capture.request` 或经过
`shot.screen_capture`，而是把整图同步提交给流水线自己的 worker；流水线按与普通截图
完全相同的顺序执行公共末端——默认运行全部 `shot.image_processor` → 第一个
`shot.image_saver` → 发布 `capture.done` / `capture.failed`；`finalize` 的 `options_json`
可传 `{"skip_processors":true}` 跳过全部处理器直接保存（详见 §4.4 与
`plugins/capture_pipeline/README.md`）。
仍为纯追加：老插件不认识该能力，旧宿主与旧流水线也不会回答它；**没有新增宿主服务，
没有改动任何已有结构体或宿主导入表字段**，`SHOT_ABI_MAJOR` 保持 2。

> **ABI 2.2 发布前修订**：`shot.image_pipeline` 随 0.3.0 新增，ABI 2.2 尚未发布。发布前
> 直接在 `finalize` 的入参中加入 `options_json`（`const char*`，位于 `image` 之后、`path`
> 之前），不新增 `finalize_ex`、不改接口 id / 表版本 / 结构体布局，也不提高
> `SHOT_ABI_MINOR`（仍为 2）。发布后签名冻结；选项的后续扩展只能走 `options_json` 的
> 向后兼容 schema 演进（新增可选 key）或新的能力版本。

2.1 追加了宿主能力代理 `shot.host.capabilities`（`ShotHostCapabilitiesV1` +
`ShotHostCapabilityV1`）：插件可以枚举并借用其它插件的能力表与实例指针，截图流水线
因此从宿主搬到 `plugins/capture_pipeline`，宿主不再内置采集编排（见 §4.2、
`document/CAPTURE.md`）。仍为纯追加：老插件不认识该服务，安静降级。

2.0 删除了 `shot.host.plugin_config`（配置目录），改为通用列表服务
`shot.host.plugin_lists`：列表数据是 JSON 快照，注册、写值、提交全部走 `lists.*` 事件
（见 `document/LISTS.md`）。删除已发布的服务属于破坏性变更，所以 major 涨到 2。
**从 2.0 起，新增一种 UI/宿主数据不再改 ABI**：新 list id + JSON schema 即可。

## 2. 只追加规则（违反任意一条都是破坏 ABI）

1. 结构体只能**在末尾追加**字段。永不重排、永不改类型、永不删除。
2. 作废字段改名成 `retired_xxx`，用等宽类型占位，**永远不再使用**。
3. 每个跨边界结构体第一个字段必须是 `uint32_t struct_size`，由构造方填自己的 `sizeof`。
4. 读取方读任何字段前都要过 `SHOT_HAS_FIELD(ptr, type, field)`；字段的函数指针还可能为
   `NULL`（= 该实现不提供这个能力），调用前另行判空。
5. 跨边界只用定宽类型：`uint32_t` / `int32_t` / `int64_t` / `double` / 指针。
   禁止 `int`、`long`、`size_t`、`bool`、位域、C 枚举、`std::string`、STL 容器、带虚函数的类。
6. 异常绝不跨越 DLL 边界：每个 `extern "C"` 函数内部兜底，错误用返回值表达。
7. 谁分配谁释放：插件分配的对象只能由插件的 `destroy` 释放，宿主绝不 `delete`。
8. 通过追加加入的字段**必须允许"永远不被调用"**：老宿主不会调它。需要"必须执行"的语义
   只能靠已有的 `destroy` 或版本化的新结构体表达。

## 3. 加东西的正确姿势

| 想加什么 | 做法 | 需要动 `abi_major` 吗 |
| --- | --- | --- |
| 一类新插件（同一种能力的新实现） | 新写一个插件工程，复用已有能力结构体 | 不需要 |
| 纯订阅者 / 纯配置项插件（没有具名能力） | 有 metadata 声明即可按 `PluginType::Generic` 加载；订阅在 `create`、退订在 `destroy`（见 `document/SETTINGS.md` §3.3） | 不需要 |
| 一种新能力 | 新 interface id + 新结构体 + 在 `query_interface` 里回答它 | 不需要 |
| 给 UI/宿主提供一种新数据（菜单项、配置项、目标列表…） | 新 list id + JSON schema + `lists.add` 事件（见 `document/LISTS.md`），**不新增 ABI 结构体** | 不需要 |
| 插件想消费另一个插件的能力（流水线 / 组合） | metadata 声明 `consumes` + 运行期通过 `shot.host.capabilities` 借 `{self, table, owner}`；插件之间不直接互调 | 不需要 |
| 给已有能力加一个可选操作 | 该结构体**末尾**追加一个函数指针字段 | 不需要 |
| 改已有字段的类型 / 含义 | 出 `...V2` 结构体，旧结构体永久冻结 | 不需要（但 minor 要涨） |
| 改导出符号本身 | —— | **必须涨** |

## 4. interface id 登记表

新加 id 必须在这里登记一行，否则半年后没人知道哪个字符串才是对的。

| id | 结构体 | 版本 | 说明 |
| --- | --- | --- | --- |
| `shot.image_processor` | `ShotImageProcessorV1` | 1 | 处理一张 `ShotImage`，返回 0 = 成功 |
| `shot.configurable` | `ShotConfigurableV1` | 1 | 声明并读写配置项（值一律字符串） |
| `shot.lib_provider` | `ShotLibProviderV1` | 1 | 声明「我是运行库提供者」，报告库名与版本；宿主按 `PluginType::Lib` 登记 |
| `shot.ui_provider` | `ShotUIProviderV1` | 1 | 窗口/托盘由插件自己创建和管理，宿主只调 `init` / `deinit` / `post_to_plugin` |
| `shot.screen_capture` | `ShotScreenCaptureV1` | 1 | 屏幕采集：`describe` 报虚拟桌面几何，`capture` 把像素写进宿主分配的 `ShotImage`（BGRA8），见 `document/CAPTURE.md` |
| `shot.image_saver` | `ShotImageSaverV1` | 1 | 图像保存：把 `ShotImage` 落盘并写回最终路径；格式/质量/目录来自插件配置项，见 `document/CAPTURE.md` |
| `shot.image_pipeline` | `ShotImagePipelineV1` | 1 | 图像流水线（ABI 2.2，尚未发布；由 `capture.pipeline` 提供，不是宿主服务）：`finalize(self, image, options_json, path, path_size, processors)` 提交一张已拼好、已就绪的 BGRA8 `ShotImage`；默认运行全部处理器，`{"skip_processors":true}` 跳过全部处理器直接交给第一个保存器；在流水线自己的 worker 上串行执行并发布唯一一条 `capture.done` / `capture.failed`；同步阻塞、返回码 0/1/2/3，见 §4.4 |
| `shot.host.config` | `ShotHostConfigV1` | 1 | 宿主提供的配置读写接口 |
| `shot.host.board_msg` | `ShotHostBoardEventV1` | 1 | 宿主提供的广播事件接口 |
| `shot.host.event_bus` | `ShotHostEventBusV1` | 1 | 宿主提供的进程内主题发布/订阅（通配、深拷贝、main 线程分发），见 `document/EVENT_BUS.md` |
| `shot.host.plugin_lists` | `ShotHostPluginListsV1` | 1 | 宿主提供的通用列表服务：按 list id 返回 JSON 快照（`config_list` / `tray_command_list` …）；注册/写值/提交走 `lists.*` 事件，见 `document/LISTS.md` |
| `shot.host.plugin_registry` | `ShotHostPluginRegistryV1` | 1 | 宿主提供的插件注册表：已安装插件状态（已加载/禁用/失败）+ 异步启停（热卸载），见 `document/SETTINGS.md` |
| `shot.host.capabilities` | `ShotHostCapabilitiesV1`（`get` 填 `ShotHostCapabilityV1`） | 1 | 宿主提供的能力代理：按接口 id 枚举「已加载且真实实现了该接口」的提供者，借出 `{self, table, owner}`；供流水线/组合类插件使用，见 §4.2 |

### 4.1 命名空间规则

- `shot.*` 是**宿主契约保留命名空间**，只由契约头定义。metadata 里声明 `shot.*`
  时构建期要求它真实存在（拼错会被 `cmake/ValidatePluginMeta.cmake` 拒绝）；
  插件不得发明 `shot.xxx`。
- 第三方能力用 **`<vendor>.<domain>.*`**（如 `acme.recorder.frame_source`）：
  构建期只校验格式 `^[A-Za-z0-9_-]+(\.[A-Za-z0-9_-]+)+$`，且不允许占用 `shot.`
  前缀。这类 id 不进契约头，结构体由提供方与消费方自行约定；broker 一视同仁
  （只透传 `query_interface` 的结果，不解释表内容）。
- 命名约定：全小写，点分隔，多词段用下划线分隔（`shot.screen_capture`、`acme.sharpen`）。

### 4.2 能力代理（`shot.host.capabilities`）语义

- `count(iface_id, 1)` 返回"已加载且 `query_interface(iface_id, min_version)` 返回非 NULL"
  的提供者个数（按宿主加载顺序）；`get(iface_id, 1, index, &out)` 填充
  `ShotHostCapabilityV1{struct_size, version, self, table, owner}`。
  成功返回 0；`out->struct_size` 太短返回 1；越界/无提供者/参数非法返回负数。
- `table` 是提供者的能力表（消费方转型成对应的 `...V1` 结构体）；`self` 是提供者的
  实例指针（`create()` 的返回值），必须原样作为能力函数的第一个参数。宿主不解释
  表内容、也不代替调用——判定提供者只看插件自己的 `query_interface`。
- **有效期**：`table` / `self` 只在提供者加载期间有效；`owner` 只保证到下一次 broker
  调用前有效，调用方必须立即拷贝。提供者被禁用/卸载后在途指针立刻作废，消费方要能
  重新 `count`/`get`。
- 任意线程可调。不做调用方身份校验：同进程插件本就可以做任何事；`consumes` 是
  声明与展示，不是权限控制。

### 4.3 metadata `role` / `consumes`（schema 1 可选字段）

- `plugins[].role`：可选字符串，已知值 `pipeline_host`（声明"我会代理消费其它插件
  能力"）；空/缺省合法，格式 `^[a-z][a-z0-9_.-]*$`。
- `plugins[].consumes`：可选接口 id 数组（id 规则同 §4.1），声明"我的功能依赖这些
  能力"。宿主用它：
  1. **加载顺序**：所有 metadata `interfaces` 含该接口的插件排在消费者之前（提供者
     先加载；多个提供者全部加边）。没有提供者**不阻塞加载**——`consumes` 不是硬依赖。
  2. **禁用级联（入口 → 阶段子插件）**：`consumes` 表达"入口/父插件 → 它消费的阶段子
     插件"。禁用插件 P 时，宿主先禁用 P 本身，再一并禁用它的阶段子插件（已加载插件里
     `interfaces` ∩ P 的 `consumes` 非空、且只被 P 使用的提供者；`requires` 的提供者不
     列入；**`role == "script_host"` 的运行时宿主即使提供了这些接口也不列入**——它代理
     脚本能力、不是入口专用阶段子插件，避免禁用入口时连带关掉脚本宿主）；设置页先弹
     确认框，确认后执行，直接调 `set_enabled(id, 0)` 也走级联。
     **反向不级联**：禁用这些子插件不被拒绝、也不连带禁用 P（软依赖，P 运行期报
     `capture.failed`）；`plugin.error.required_by` 不再产生（宿主已删除该 i18n 键）。
  3. **卸载顺序**：`PluginManager::unloadAll()` 按逆加载顺序销毁实例，保证消费者先于
     提供者析构；UI 的 `host.shutdown` / `deinit` 通知顺序不变。
  4. **展示**：`plugin_list` 每个条目带 `role`（空串=无）、`consumes`（数组）、
     `interfaces`（数组）与 `dependents`（数组，该插件消费的、只被它使用的已加载提供者
     ——它的阶段子插件 id；`role == "script_host"` 的运行时宿主不列入）。该排除只影响
     级联与展示；加载顺序、逆序卸载、热重扫的消费者保护不变。
- 与 `requires` 的区别：`requires` 是加载期硬依赖（提供者缺失/版本不满足 → 插件
  加载失败）；`consumes` 是运行期声明式依赖（只影响顺序、入口禁用时的阶段子插件级联与
  展示）。

### 4.4 `shot.image_pipeline`（ABI 2.2，尚未发布；`finalize` 入参已在发布前修订）

`capture.pipeline` 插件实现并回答该 id（`metadata.interfaces` 含 `shot.image_pipeline`），
能力表只有一个操作：

```c
int32_t (*finalize)(void* self, ShotImage* image, const char* options_json,
                    char* path, uint32_t path_size, uint32_t* processors);
```

`self` 是提供者的不透明实例指针（宿主 broker 的 `ShotHostCapabilityV1::self`），调用方必须
原样回传，不得解引用或替换；`ShotImagePipelineV1` 的 `struct_size` / `version` 由提供方用
`SHOT_OPS` 填好，调用方读函数指针前先用 `SHOT_HAS_FIELD(ops, ShotImagePipelineV1, finalize)`
并判空。

> **2.2 尚未发布、发布前直接修订**：`shot.image_pipeline` 随 0.3.0 新增，ABI 2.2 尚未
> 发布。初版 `finalize` 没有选项参数；发布前直接把签名改为上面的六参数形式（`options_json`
> 位于 `image` 之后、`path` 之前）。**不新增 `finalize_ex`、不提高 `SHOT_ABI_MINOR`（仍为
> 2）、ABI 仍为 2.2**；`ShotImagePipelineV1` 布局不变（`sizeof == 16`、`finalize` 偏移 8）。
> 发布后该签名冻结：新增选项走 `options_json` 的向后兼容 schema 演进，而不是改函数指针
> 签名。

- **提交内容**：一张**已经拼好、已经就绪**的 BGRA8 `ShotImage`。调用方必须提供
  `struct_size`（至少覆盖到 `channels` 字段）、`pixel_format = SHOT_PIXEL_FORMAT_BGRA8`、
  `channels = 4`、非 NULL 的 `data`、`width/height > 0`；`stride` 按 `ShotImage` 契约允许
  负值（自底向上）或带行尾填充，但绝对值至少容纳一行有效像素（`width*4`）。
  `finalize` **不经过 `shot.screen_capture`、不做裁剪、不转换像素格式**。
- **`options_json`（JSON 选项 v1 schema）**：
  - 可为 `NULL`；可为空串或纯 ASCII 空白（空格、`\t`、`\n`、`\r`、`\v`、`\f`，即字节
    0x20 / 0x09 / 0x0A / 0x0D / 0x0B / 0x0C，按 `unsigned char` 判定）= 默认行为。
  - 否则必须是以 NUL 结尾的 UTF-8 **JSON 对象**，字节长度（不含结尾 NUL）**上限 4096**；
    超过 4096 字节返回 `1`。
  - 只支持一个 key：`skip_processors`，值必须是 JSON boolean（`true` / `false`，字符串
    `"true"`、数字 `1`、`null` 等都不接受）。`{}` 与 `{"skip_processors":false}` = 默认：
    运行全部 `shot.image_processor`；`{"skip_processors":true}` = 不调用任何处理器，直接取
    第一个 `shot.image_saver` 保存。
  - **严格校验**：未知 key、`skip_processors` 非 boolean、JSON 非法（含以 UTF-8 BOM 开头）、
    不是对象、尾随垃圾（JSON 值之后还有非空白内容）、超长，一律返回 `1`（参数非法）；不会静默忽略未知或
    错误选项。返回 `1` 时不入队、不执行、不发任何 `capture.*` 事件。
  - **解析时机与所有权**：解析发生在 `finalize` **调用线程、入队前**，只把解析出的 bool
    存进同步任务；不保留 `options_json` 指针。`options_json` 只需在调用期间有效且以 NUL
    结尾，`finalize` 返回后调用方不需要再保留该字符串。
  - **日志**：非法 options 记一条简洁 WARN（只含键名/原因，不输出完整输入）；跳过时记 INFO
    注明 `skip_processors=true`；成功日志的 `processors` 为 `0`。
- **公共末端**（与普通 `capture.request` 共用同一份实现与同一个 worker）：默认按 broker
  加载顺序调用全部 `shot.image_processor`（原地改像素；单个失败只 WARN 并继续，不算整体
  失败）→ 取第一个 `shot.image_saver` 以 `directory=NULL, basename=NULL` 保存（格式、目录、
  质量、文件名全部服从保存插件自己的配置）→ 发布 `capture.done {path,width,height,processors}`；
  保存阶段失败（没有可用保存器或 `save` 返回非 0）发布
  `capture.failed {stage:"save",reason:<当前界面语言的本地化文案>}`。事件格式与语义与普通
  截图的末端完全一致；同步路径的 `stage` 只会是 `"save"`。
- **跳过处理器（`{"skip_processors":true}`）**：只省略处理器阶段——完全**不再枚举、不再
  调用**任何 `shot.image_processor`（因此不会产生处理器失败 WARN），`processors` 保持 `0`；
  仍由 `capture.pipeline` 的**同一个 worker** 串行执行，仍取**第一个** `shot.image_saver`
  以 `directory=NULL, basename=NULL` 保存（保存格式/目录/质量/文件名服从 `image_saver` 配置），
  仍只发布**一条** `capture.done {path,width,height,processors}`（`processors=0`：写回调用方
  的值与事件字段都是 0）或 `capture.failed {stage:"save",reason}`。返回码 `0/2/3` 的语义与
  默认路径完全一致。
- **路径缓冲**：`path` 必须非 NULL 且 `path_size > 0`；入口先写 `path[0] = '\0'`。成功时把
  保存器写回的路径复制给调用方：必要时截断到 `path_size-1` 并保证 NUL 结尾。保存器返回成功
  但路径为空时沿用现有流水线规则：WARN、仍返回 0（成功），`path` 为空串。
- **`processors`**：可为 NULL；非 NULL 时写入成功处理的处理器个数（默认路径成功为 0..N；
  `skip_processors=true` 时恒为 0；保存阶段失败时也写入已成功数；参数非法时为 0）。
- **返回码**：
  - `0` = 成功且已发布 `capture.done`（跳过处理器时同样照常保存并发布，`processors=0`）；
  - `1` = 参数非法（`image`/`path` 为空、`path_size == 0`、`struct_size` 不够、非 BGRA8、
    通道数不是 4、`data` 为空、宽高 <= 0、`|stride| < width*4`，或 `options_json` 不合规/
    超长/未知 key/错类型/尾随垃圾），不入队、不执行、不发事件；
  - `2` = 流水线不可用（宿主能力代理缺失）/ 正在停止 / worker 未运行 / 排队阶段被取消
    （或入队分配失败）：未入队或未执行，**不发任何 `capture.*` 事件**；
  - `3` = 已执行到保存阶段失败，流水线已发布 `capture.failed`。处理器失败不算整体失败。
- **线程与生命周期**：`finalize` **同步阻塞调用方线程**，直到该次任务完成（0/3）或排队
  阶段被取消（2）。只能在非宿主 main 线程调用（典型是外部插件的 worker 线程），不得在
  流水线自己的 worker、处理器回调或保存器回调中重入调用。允许排队多个调用，但由同一个
  worker 串行执行；它与普通 `capture.request` 共用队列与 worker，因此处理器/保存器同一
  实例不会被并发调用，普通 `capture.request` 的事件发布仍是非阻塞入队。同步任务**不占**
  普通 `capture.request` 的 4 条队列上限、不设上限、绝不因队列满被丢弃。
  `options_json` 只借用至 `finalize` 返回（入队前解析完）；`image` 必须在整个调用返回前
  保持有效；处理器可原地修改像素；流水线不在返回后保留 `image`/`data` 或 `options_json`
  指针，也不负责释放调用方内存。
- **停止与卸载**：`stop()` 拒绝新提交；尚未执行的排队同步任务立即被取消，等待者被唤醒并
  返回 `2`（不执行、不发事件）；正在执行的同步任务先走完（发布事件、写回结果并唤醒调用方），
  worker 才退出并被 join；`stop()` 还要等所有 `finalize` 调用离开对象后才返回，避免调用方
  醒来时访问已释放状态。调用方只等 worker 完成或取消，worker 永不等待宿主 main，所以禁用
  或卸载流水线既不会死锁，也不会让调用方永久阻塞。普通 `capture.request` 的队列上限与
  丢弃 WARN 语义不变。使用该能力的入口插件应在自己的 `consumes` 中声明
  `shot.image_pipeline`，以获得"提供者先加载、消费者先销毁"的宿主顺序保护。

## 5. 配置 key 约定

- 每个插件内的 `key` 唯一，全小写 + 下划线（`keep_alpha`、`strength`）。
- `key` 一旦发布不要改名（它是存盘的标识）；要换语义就换个新 key。
- 插件遇到不认识的 key 必须返回负值并保持可用状态：宿主升级后可能多传未知项。
- **持久化键是 `<owner>/<id>`**（如 `example.invert/keep_alpha`、
  `core/logging.level`）：插件只负责 get/set，落盘与启动回灌由宿主做
  （`config_list` 的条目 schema 与写值/提交协议见 `document/LISTS.md` §5.1、
  `document/SETTINGS.md`）。`core` 是宿主自己的配置提供者 id，插件不要占用。

## 6. 布局锚点（改这里 = 改 ABI）

`plugin_api/abi_layout.h` 里的 `static_assert` 是 ABI 的机器可读副本（汇总头最后 include 它）。当前值：

| 结构体 | `sizeof` | 关键偏移 |
| --- | --- | --- |
| `ShotImage` | 32 | `data`=8, `channels`=28 |
| `ShotEvent` | 32 | `name`=8, `data`=16, `data_len`=24 |
| `ShotPluginInfo` | 32 | `id`=8 |
| `ShotImageProcessorV1` | 16 | `process`=8 |
| `ShotLibProviderV1` | 24 | `get_library_version`=16 |
| `ShotConfigDesc` | 72 | `min`=40 |
| `ShotConfigurableV1` | 40 | `set_config`=32 |
| `ShotUIProviderV1` | 32 | `init`=8, `deinit`=16, `post_to_plugin`=24 |
| `ShotCaptureInfo` | 24 | `width`=4, `origin_x`=12, `pixel_format`=20 |
| `ShotScreenCaptureV1` | 24 | `describe`=8, `capture`=16 |
| `ShotImageSaverV1` | 16 | `save`=8 |
| `ShotImagePipelineV1` | 16 | `finalize`=8 |
| `ShotHostServices` | 48 | `log`=24, `query_interface`=32, `post_to_host`=40 |
| `ShotHostEventBusV1` | 32 | `publish`=8, `subscribe`=16, `unsubscribe`=24 |
| `ShotPluginStatus` | 56 | `id`=8, `state`=40, `reason`=48 |
| `ShotHostPluginRegistryV1` | 40 | `installed_count`=8, `set_enabled`=32 |
| `ShotHostPluginListsV1` | 32 | `list_count`=8, `list_id`=16, `list_json`=24 |
| `ShotHostCapabilityV1` | 32 | `self`=8, `table`=16, `owner`=24 |
| `ShotHostCapabilitiesV1` | 24 | `count`=8, `get`=16 |
| `ShotHostConfigV1` | 32 | `get_config`=8, `set_config`=16, `save_config`=24 |
| `ShotHostBoardEventV1` | 16 | `broadcast_event`=8 |
| `ShotModule` | 64 | `destroy`=48, `query_interface`=56 |

追加字段时你会被迫更新这张表与那几行 `static_assert` —— 这正是它们存在的意义：
让"改布局"成为一个必须被看见的动作。

## 7. 改契约前的检查清单

- [ ] 我只在结构体**末尾**加了字段？（没有重排、没有改类型）
- [ ] 我改的是 `plugin_api/*.h` 里的子头，没有把内容塞回只做 include 的汇总头？
- [ ] 新字段在"老宿主不调用它"的情况下语义仍然正确？
- [ ] 新能力用的是新的 interface id，而不是往老 id 里塞不相关的东西？
- [ ] `struct_size` 由构造方填好了（插件用 `SHOT_OPS` 宏就不会漏）？
- [ ] `plugin_api/abi_layout.h` 的 `static_assert` 与上面的布局表同步更新了？
- [ ] `abi_minor`（或 major）按规则递增了？
- [ ] 新增的 id / key 登记进本文档了？
- [ ] 涉及跨插件借用能力时，metadata 是否声明了 `consumes`，且按 §4.2 的
      `self` 传递与有效期语义使用？
- [ ] `document/README_SDK.md` 里的约定与实现一致？
