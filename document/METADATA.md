# 插件元数据（metadata.json）

每个插件工程根目录有一个 `metadata.json`，构建期由 `cmake/AppendPluginMeta.cmake`
追加到 DLL/SO 尾部（纯文本标记，见 `plugin_api.h` 的 `PLUGIN_META_START_MARKER`）。
它跟着文件走：复制、改名都不会出现「清单与 DLL 分家」。

> **前缀是 legacy 兼容面（0.3.0 改名）**：产品现名 **PlugFoundry**（旧名 **Plugin-shot**，
> 中文「插件工坊」），但 metadata 与契约里的名字不变：`shot.*` interface id 前缀、`SHOT_*`
> 宏、插件 id 前缀都保持原样，以保证已发布插件、`<id>/<key>` 配置键与用户配置继续可用。

## 1. 它是什么级别的事实

**metadata 只是声明，不是权威。** 宿主里唯一的权威是插件自己：

| 用途 | 用 metadata | 用插件真实回答 |
| --- | --- | --- |
| 加载前预筛（这个包值不值得 `LoadLibrary`） | ✅ | —— |
| 插件列表 / 搜索 / 依赖提示界面 | ✅ | —— |
| abi 是否兼容的**最终判定** | ❌ | `ShotModule::abi_major` |
| 插件 id / 名称 / 版本的**最终值** | ❌ | `ShotModule::get_info()` |
| 有哪些配置项 | ❌ | `shot.configurable` |
| 运行期给 UI 的列表贡献（菜单项、目标列表条目……） | ❌ | `lists.add` 事件（见 `document/LISTS.md`） |
| 到底会哪些能力 | ❌ | `query_interface()` |

理由很实在：文件尾那段 JSON 谁都能用记事本改，不能当安全边界。
**加载后以真实回答为准；metadata 与它不一致时只警告，不拒绝加载。**

**运行期贡献也不进 metadata**：列表条目是"插件运行时做什么"，不是"插件是什么"。它们由插件
在运行期用 `lists.add` 声明（owner 是插件 id），宿主在插件被禁用/卸载时按 owner 自动清理；
写进 metadata 会变成第二份真相，而且 metadata 表达不了 owner、排序与生命周期（见
`document/LISTS.md`）。

## 2. 字段

```json
{
  "schema": 1,
  "abi": { "major": 2, "minor": 1 },
  "plugins": [
    {
      "id": "example.invert",
      "name": "Invert (keep alpha)",
      "version": "1.0.0",
      "description": "把 B/G/R 逐字节取反，alpha 可选保留",
      "interfaces": ["shot.image_processor", "shot.configurable"],
      "role": "",
      "consumes": [],
      "requires": ["core>=0.1.0"],
      "provides": []
    }
  ]
}
```

| 字段 | 必填 | 含义 |
| --- | --- | --- |
| `schema` | ✅ | **元数据格式**的版本（与 ABI 无关）。字段增删时递增，宿主遇到不认识的 schema 只提示、不解析 |
| `abi.major` / `abi.minor` | ✅ | 本包实现的契约版本，与 `plugin_api.h` 的 `SHOT_ABI_*` 一致；用于**加载前**把不兼容的包灰掉 |

| `plugins[].id` | ✅ | 与 `get_info().id` 一致；**全局唯一**，格式 `作者.名字`。宿主的配置键就用它（`<id>/<key>`） |
| `plugins[].name` | ✅ | 界面显示名 |
| `plugins[].version` | ✅ | 插件自己的语义化版本 |
| `plugins[].description` | 可选 | 一行说明，显示在插件列表里 |
| `plugins[].interfaces` | ✅（可为空数组） | 本插件打算实现的能力 id 列表，用于预筛；必须与 `query_interface` 的实际回答一致 |
| `plugins[].role` | 可选 | 插件角色声明：`"pipeline_host"`（说明"我会代理消费其它插件能力"）、`"script_host"`（脚本运行时宿主，不参与入口禁用级联，见 §4.4）。展示/排查用、不影响加载逻辑，但 `script_host` 有上述运行时宿主语义；第三方可自定义合法值 |
| `plugins[].consumes` | 可选 | 本插件运行时会去 broker 查这些**接口 id** 的提供者；宿主据此做加载顺序、**禁用本插件（入口）时的阶段子插件级联**与卸载顺序，见 §4.4 |
| `plugins[].requires` | ✅（可为空数组） | 依赖什么：`name` 或 `name>=x.y.z`，见下一节 |
| `plugins[].provides` | ✅（可为空数组） | 向进程提供什么名字（**只有名字，不带版本**），见下一节 |

**`plugins[]` 的顺序必须与 `create(index)` 的索引一一对应** —— 这是唯一的硬要求，
来自契约本身，不是元数据的附加约定。

## 3. 刻意不写的东西

| 不写 | 原因 |
| --- | --- |
| 配置项 schema（`config`） | 真实 schema 在 `shot.configurable` 里，写两遍必然漂移；要浏览配置项就加载插件 |
| 运行期列表贡献（托盘命令、目标列表条目、热更新数据……） | 这是运行期数据、不是加载前的身份/依赖声明；写进 metadata 会有第二份真相，且表达不了 owner / 排序 / 生命周期。运行期用 `lists.add`，卸载时宿主按 owner 自动清理，见 `document/LISTS.md` |
| 插件在哪个 DLL / 导出符号名 | 一台机器上就是一个文件一个包，元数据本身就贴在这个文件上 |
| 依赖的 `^1.2` / `~1.2.3` 这类区间简写 | 要下上界就写两行 `>=` / `<`，不必再定义一套运算符语义 |
| 提供者的版本 | 版本只由运行时 `shot.lib_provider` 报告，避免和 vcpkg 升级不同步 |
| `package`（包名） | 与目标 DLL 名重复；配置键用全局唯一的 `plugins[].id` 更稳（改名、换目录都不受影响） |
| 哈希 / 签名 | 想做完整性校验时再说，那时属于另一个层（安装器/签名），不属于契约 |

## 4. 依赖与加载顺序

依赖写在**插件级**（不是包级）：因为"这个插件用不用得上 opencv"本来就是每个插件自己的事，
一个包里两个插件需求可以完全不同。

```json
{ "id": "example.sharpen", "requires": ["core>=0.1.0", "opencv>=4.12"], "provides": [] }
{ "id": "opencv.provider",                "requires": ["core>=0.1.0"], "provides": ["opencv"] }
```

### 4.1 语法

`requires` 的每一项是 `name` 或 `name<op>version`：

| 写法 | 含义 |
| --- | --- |
| `"opencv"` | 有提供者就行，版本不限 |
| `"opencv>=4.12"` / `">4.12"` / `"<=5.0"` / `"<5.0"` / `"==4.12.0"` | 版本比较，按数字段，缺的段按 0 |
| 同一名字写多条 | 按 **AND** 组合成区间：`["opencv>=4.0", "opencv<5.0"]` |

**`core` 是宿主自己**，它的版本来自 CMake 生成的 `version.h`（`VERSION_MAJOR.MINOR.PATCH`）。
插件写 `"core>=0.2.0"` 就是"宿主低于 0.2.0 我不用"，这样宿主太老时插件不会被加载。

### 4.2 名字从哪来（谁能满足一条依赖）

| 提供者 | 名字 | 版本来源 |
| --- | --- | --- |
| 宿主 | `core` | `version.h` |
| 另一个插件 | 它的 `id` | 该插件注册后 `get_info().version` |
| 另一个插件的库 | 它 `provides` 里的名字 | 该插件注册后 `shot.lib_provider` 报告的库版本 |

注意 `provides` **不写版本**：库版本由 `shot.lib_provider` 在运行时报告（`get_library_version`）。
如果也写进 metadata，vcpkg 一升级 OpenCV 就得同步改两份，而运行时那份永远不会撒谎。
同一包里"插件 A 依赖插件 B"也走这里 —— 写 B 的 `id` 即可，宿主会保证 B 先创建。

### 4.3 宿主怎么用这些声明

1. 扫目录，**先读每个 DLL 尾部的 metadata**（不加载），得到"插件 → 依赖/提供"的图；
2. 建 `提供者名字 → 插件` 索引（插件 id 与它 provides 的名字都算提供者）；
3. 拓扑排序，**提供者先加载**；
4. 逐个插件检查依赖：`core` 比 `version.h`，其它比提供者**运行期**报告的版本；
5. 不满足就**只跳过这个插件**（同包里其它插件和整个宿主继续跑），日志写明原因；
6. 插件注册成功后再拿 `get_info()` 的 id / name / version 与元数据比对，不一致**只警告**
   （以 `get_info` 为准）—— 这是"元数据只是声明"在代码里的落点。
7. 运行期重新启用一个插件时，宿主按同一张依赖图**先启用它的提供者**（深度优先、跳过
   `core`、visited 防环）；提供者启用失败则整条启用失败。禁用方向是**入口 → 阶段子插件**：
   禁用插件 P 时先禁用 P 本身，再一并禁用它的**阶段子插件**（P 的 `consumes` 命中的、只被
   P 使用的已加载提供者）；设置页在用户取消勾选时先弹确认框（一并禁用 / 回退）。反向禁用
   子插件**不级联、不被拒绝**（软依赖，入口运行期报 `capture.failed`）。见
   `document/SETTINGS.md` §3.1 与 §4.4 第 2 条。
8. **没有具名能力的插件**（只声明 `shot.configurable`、在 `create` 里订阅事件）也必须有
   metadata 才会被加载：宿主对"五种具名能力都认不出来"的实例，只有 metadata 声明过它时
   才按 `PluginType::Generic` 兜底包装（见 `document/SETTINGS.md` §3.3）；没有 metadata
   又认不出能力就销毁实例并跳过。所以纯订阅者/纯配置项插件的 metadata 不是可选项。

兜底策略都是"往回退一步，不炸整个宿主"：缺提供者 → 跳过；提供者被跳过 → 连带跳过；
成环 → 打印警告后按发现顺序继续；某个 DLL **没有元数据** → 失败开放，最后加载、不做依赖检查
（一个包不能因为少了一段 JSON 就让宿主打不开）。

### 4.4 `role` 与 `consumes`（0.2.0 追加，可选字段）

`requires` 回答"**缺了它我能不能加载**"（缺 → 跳过），`consumes` 回答"**我运行时要去
broker 查这些接口的提供者**"（不阻止加载，但要求宿主在顺序与启停上配合）。两者互补，
不要混用。完整设计见 [`PIPELINE.md`](PIPELINE.md) §3。

```json
{
  "id": "capture.pipeline",
  "role": "pipeline_host",
  "interfaces": [],
  "consumes": ["shot.screen_capture", "shot.image_processor", "shot.image_saver"],
  "requires": ["core>=0.2.0"]
}
```

> 这里用第一方 `capture.pipeline` 的真实值：它离不开 0.2.0 新增的 broker，所以 `requires`
> 写 `core>=0.2.0`，老宿主上整插件不加载（避免加载后每次截图失败）。

宿主的四件事：

1. **加载顺序**：若插件 A 的 `consumes` 包含接口 I，则所有 metadata `interfaces` 含 I 的
   插件都必须排在 A **之前**（拓扑边 provider → consumer；多个提供者全部加边）。这样流水线
   `create()` 时提供者都已就绪。
2. **禁用级联（入口 → 阶段子插件；设置页先确认）**：`consumes` 表达的是**入口/父插件 →
   阶段子插件**的父子关系（`capture.pipeline` 是入口，`screen_capture` / 图像处理器 /
   `image_saver` 是它消费的阶段子插件）。禁用插件 P 时，宿主先算出 P 的阶段子插件——已加载
   插件的 `interfaces` ∩ P 的 `consumes` 非空，且**只被 P 使用**（还被其它已加载插件
   `consumes` 的提供者不算），`requires` 的提供者（`core` / `opencv` / 通用 lib_provider）
   不列入；**`role == "script_host"` 的运行时宿主也不列入**——它声明提供
   `shot.image_processor` 等接口是为了代理脚本提供的能力，不是入口专用的阶段子插件，
   禁用入口不应连带关掉脚本宿主（否则用户的动作脚本 / 托盘 / 热键贡献会被一起关掉）。
   该排除只作用于这条级联与 `plugin_list.dependents` 投影；script_host 仍按普通插件参与
   加载顺序、逆序卸载与热重扫的消费者保护——然后：
   - 用户路径：设置页在用户取消勾选 P（它的 `dependents` 非空）时弹出确认框，正文列出
     P 的阶段子插件：「禁用 X 会同时禁用依赖它的 N 个插件：A、B…。一并禁用还是回退？」；
   - 用户确认「一并禁用」：宿主**先禁用 P 本身**，再逐个禁用它的阶段子插件（直接调
     `shot.host.plugin_registry::set_enabled(id, 0)` 同样走这条路径；成功日志为
     `Plugin disabled by cascade: <child> (part of <P>)`）；
   - 用户选择「回退」：设置页恢复勾选，不产生任何启停请求；
   - **反向不级联**：禁用子插件（如 `screen_capture.main`）不被拒绝、也不会连带禁用 P——
     这是**软依赖**，P 下次执行时按既有路径报 `capture.failed`（`no_capture_plugin` 等）。
     `disableOne` 里不再有"被依赖则拒绝"的检查，`plugin.error.required_by` 不再产生
     （宿主已删除该 i18n 键）。

   `requires` 的提供者只参与加载期预筛与启用级联；禁用它们同样不触发级联、不被拒绝——
   `requires` 与 `consumes` 是两条不同的线。级联启用（启用 consumer 时先启用它 `requires`
   的提供者）不受影响。
3. **卸载顺序**：`PluginManager::unloadAll()` 的实例销毁改为**逆加载顺序**（消费者先死、
   提供者后死）。流水线插件的 `destroy()` 会 `join` 自己的 worker，所以正在执行的这一张图
   走完时提供者还活着；这是"执行期间能力表不被卸载"的机制，见 [`PIPELINE.md`](PIPELINE.md) §3.3。
4. **展示**：`plugin_list` 每条追加 `"role"`（空串 = 无）、`"consumes"`（数组）、
   `"interfaces"`（数组，metadata 原文）与 `"dependents"`（数组，该插件消费的、只被它使用
   的已加载提供者——它的阶段子插件 id；**`role == "script_host"` 的运行时宿主不列入**）
   字段，设置页插件页可据此显示/决定禁用该插件时是否弹子插件确认框；其它消费方忽略即可。
   - `role == "pipeline_host"` → 设置页插件树的**一级组**（组内按 `consumes` 分能力小节）；
   - `role == "script_host"` → **脚本运行时宿主**：设置页把它固定在「公共插件」一行（即使
     它声明了某个能力接口也不进能力小节），它的运行期子项（脚本）走独立列表
     `plugin_children_list`（不是注册表插件，见 [`SCRIPTING.md`](SCRIPTING.md) §8、
     [`LISTS.md`](LISTS.md) §5.8）。分组/展示规则见 [`SETTINGS.md`](SETTINGS.md) §6.2。

字段规则与校验（构建期）：

| 字段 | 规则 |
| --- | --- |
| `role` | 可选；`^[a-z][a-z0-9_.-]*$`（空/缺省合法）。已知值 `"pipeline_host"`（流水线宿主）、`"script_host"`（脚本运行时宿主，见 `plugins/script_host`） |
| `consumes[]` | 可选；与 `interfaces` 同一套 id 规则（`shot.*` 必须是契约里真实存在的 interface id；第三方前缀不能以 `shot.` 开头） |

**注意**：`consumes` 是**声明，不是权限**——broker 不检查调用方是否声明过，它只影响排序 /
入口禁用时的阶段子插件级联 / 卸载顺序；恶意或写错的插件仍可以调任何接口。装插件即完全信任（§3、PIPELINE §6）。

## 5. 构建期校验（cmake/ValidatePluginMeta.cmake）

`shot_add_plugin()` 在**链接之后、贴尾之前**跑一次校验，写错就让构建失败 ——
这些都是"不改就要到宿主运行期才发现"的问题：

| 检查 | 抓的是 |
| --- | --- |
| `plugins[]` 非空 | 忘了写插件清单 |
| `id` 唯一 | 复制粘贴后忘了改 id |
| `interfaces` 里的 id 都在契约头里有定义（或第三方前缀格式合法） | 拼错一个字母，宿主预筛就永远认不出这个插件；第三方接口误用 `shot.` 前缀 |
| `role` / `consumes` 格式合法（0.2.0 追加） | `role` 不是小写标识符、`consumes` 里 id 格式非法或占用 `shot.*` 却不存在 |
| `abi.major` / `abi.minor` 与 `plugin_api.h` 一致 | 契约升级了但忘了同步 metadata |
| `requires` 每条都是 `name[op version]` | 少个 `>`、版本写成 `x.y.z-beta` 之类，依赖会静默永不满足 |
| `provides` 只是名字、且不能是 `core` | 把版本写进 provides（会和运行期打架），或占用宿主的保留名字 |

**刻意不做 JSON 语法校验**：CMake 没有 JSON 解析器，硬写正则解析器既脆又长；
语法错误留给宿主读取时报告，这里只抓语义漂移。

## 6. 与 ABI 版本的关系

- `abi.major` 不同 = 这个包根本不可能工作，宿主可以据此**不加载**它。
- `abi.minor` 大于宿主 = 可能用到宿主不认识的新字段，宿主照常加载，但只请求自己认识的接口版本。
- `schema` 变了 **不代表** ABI 变了：前者只影响"宿主怎么读这段 JSON"，后者影响"宿主怎么调用这些函数"。
  两者独立递增，不要混用。

## 7. 改这个格式时的检查清单

- [ ] 新增字段要么可选、要么同时递增 `schema`（老宿主遇到新字段必须能忽略）
- [ ] 没有把"权威信息"搬进 metadata（配置项、能力实现情况、运行期列表贡献都不行）
- [ ] `plugins[]` 的顺序仍然等于 `create(index)` 的顺序
- [ ] `document/ABI_POLICY.md` 的登记表不需要跟着改（metadata 里没有能力定义）
