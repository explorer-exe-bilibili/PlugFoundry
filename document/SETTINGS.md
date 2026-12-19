# 设置页与配置数据（`shot.host.plugin_lists` / `shot.host.plugin_registry`）

这份文档说明"设置页"这条链路：插件如何声明配置、宿主如何把配置聚成 `config_list` 快照、
设置窗口如何渲染、写值与提交如何走事件，以及禁用插件为什么必须热卸载。**改这条链路、
改 `plugins/settings_ui` 之前先读这里**；通用列表协议（读服务、事件负载、线程与信任模型）
见 `document/LISTS.md`。

## 1. 总体结构

宿主**没有主窗口**，设置窗口本身也是一个插件（`plugins/settings_ui`，实现
`shot.ui_provider`）。设置页这条链路只用到两个 append-only 宿主服务（列表服务 + 插件注册表）；
设置页不直接调用其他插件。

| 组件 | 位置 | 职责 |
| --- | --- | --- |
| 配置声明 | 各插件的 `shot.configurable` | 插件说自己有哪些配置项（`ShotConfigDesc`） |
| 宿主设置 | `core` 伪插件（宿主内部实现 `ShotConfigurableV1`） | 宿主自己的设置，和插件配置用同一套描述符 |
| 配置数据 | `shot.host.plugin_lists` → `config_list` | 把上面两者聚成**只读 JSON 快照**；写值 / 落盘走 `lists.update` / `lists.commit` 事件 |
| 插件清单 | `shot.host.plugin_lists` → `plugin_list` | 宿主把已安装记录 + metadata 投影成只读 JSON（name/description/version/state/provides/requires），给「插件」页签显示描述 |
| 插件注册表 | `shot.host.plugin_registry` → `ShotHostPluginRegistryV1` | 已安装插件清单 + 异步启停（热卸载/重新加载） |
| 设置窗口 | `plugins/settings_ui` | 读 `config_list` 渲染「常规」页、读 `plugin_list` + 注册表渲染「插件」页 + 应用/取消 |

数据流（设置页 UI 线程发起，宿主在 main 线程串行处理）：

```
settings_ui（自己的 UI 线程）                  宿主（main 线程）
  │ shot::PluginLists.json("config_list") ───▶ list_count/list_id/list_json（只读快照）
  │ shot::PluginLists.json("plugin_list") ───▶ 已安装记录 + metadata 的只读投影
  │ query_interface(plugin_registry) ────────▶ installed_count/info/is_enabled（快照）
  │ publish lists.update {tag, changes} ─────▶ 逐项 set_config → 重建 config_list
  │                                            → publish lists.updated（同 tag，逐项结果）
  │ publish lists.commit {tag} ──────────────▶ saveConfigFile
  │                                            → 成功 publish config.applied（空负载）
  │                                            → 失败 publish lists.updated + error
  │ publish plugin_registry.set_enabled(id, 0/1) ▶ 只登记 pending，立刻返回
  │                                            tick：依赖级联 → deinit/destroy → 卸载 DLL
  │                                            → 存禁用列表 → 清理列表贡献 → publish plugins.changed
  │ ◀──────────── 事件总线（宿主分发线程回调）─────────────────────┘
```

设置页的订阅回调**只做入队与唤醒自己的 UI 线程**；所有 ImGui 绘制都只在它自己的
UI 线程里发生（见 `document/EVENT_BUS.md` 的线程模型）。

## 2. 配置数据：`config_list` + `lists.*` 事件

`config_list` 是**宿主生成**的只读投影（不是插件贡献的列表）：宿主把 `core` 与**所有当前
已加载、实现了 `shot.configurable` 的实例**的配置项，按 `ShotConfigDesc` 聚成 JSON 条目。
完整条目 schema（`owner` / `owner_name` / `owner_name_key` / `id` / `label` / `kind` /
`value` / `default` / `options` / `min` / `max` / `step` / `tooltip`）与顺序规则见
`document/LISTS.md` §5.1。

| 操作 | 怎么做 |
| --- | --- |
| 读 | `shot.host.plugin_lists::list_json("config_list")`（两段式）；插件侧用 `shot::PluginLists::json()`。任意线程可读，拿到的是副本 |
| 写值 | 发布 `lists.update`：`{"list":"config_list","tag":"...","changes":[{"owner","id","value"}]}`；宿主逐项 `set_config` 并回 `lists.updated` |
| 落盘 | 发布 `lists.commit`：`{"list":"config_list","tag":"..."}`；成功回既有 `config.applied`（空负载），失败回 `lists.updated` + `error` |
| 刷新 | 订阅 `lists.changed`（`config_list` 重建、或 `i18n_list` 语言快照变化时）、`config.applied`、`plugins.changed`；打开设置页时再读一次 |

规则：

- **`label` / `tooltip` / ENUM 候选的显示名是 key 或字面量**：设置页统一按
  `display(owner, 值) = i18n_list[(owner,值)] ?? 值` 解析（`document/I18N.md` §2.3）。
  插件把 label 写成中文/英文原文也能工作，只是不随语言切换。
- **存盘键是 `<owner>/<id>`**（如 `example.invert/keep_alpha`、`core/language`），值一律
  字符串，落在宿主配置 JSON 的 `configItems` 里。插件只负责 `get_config` / `set_config`，
  **落盘归宿主**——插件不需要也不应该自己写配置文件。
- **插件管理的描述不在 `config_list` 里**：注册表结构体 `ShotPluginStatus` 没有
  description，按"数据形状不进 ABI"新增了宿主生成的只读列表 `plugin_list`
  （`document/LISTS.md` §5.6），条目带 metadata 的 name/description/version/
  provides/requires 与状态名。设置页「插件」页签以注册表为状态/启停权威、
  以 `plugin_list` 补描述；列表读不到时退回注册表，只少描述行。
- **启动时序**：`core::Config::init()` → 扫描并加载插件 → 宿主回灌已存值（没有已存值就用
  `default_value`，并记进配置）→ 重建 `config_list`。第一次运行后配置文件就是完整的。
- **写值与落盘分离**：`lists.update` 只改插件内存与宿主内存配置，`lists.commit` 才写
  `config.json`。设置页的"应用"因此是"先 update 等逐项结果，再 commit 等落盘"。
- **没有单独的 reload 调用**：值已经通过 `set_config` 推给插件了；`config.applied` 只是
  "这批值已提交"的通知，给缓存了派生状态的插件重算用。
- **热卸载后列表自动收缩**：插件被禁用/卸载后，它的条目在下一次重建时消失（值仍留在
  `config.json` 里）；设置页收到 `plugins.changed` / `lists.changed` 后必须整表重读，
  **不能继续用旧的 index 或旧声明里的字符串指针**。读一次 JSON 拿到的全是副本，天然安全。
- **插件在 `create` / `init` / `deinit` 里不要同步等待** `lists.update` / `lists.commit` 的
  结果，也不要调用会回调插件能力的宿主服务并阻塞——宿主的卸载路径持有同一把生命周期锁，
  互等会卡死宿主。只读的 `list_json` 可以在任意线程调用，不受这条限制。
- `plugins.disabled` 是宿主内部键（JSON 字符串数组，如 `["example.invert"]`），由宿主读写，
  插件不感知；它的值在插件扫描之前读取，所以"禁用 → 重启"仍然生效。
- `config.schema` 是宿主内部键（INT，当前 `2`）：记录**配置内容的结构版本**，只用于
  启动期一次性迁移，不出现在设置页。`setDefaultConfig()` 在插件扫描之前执行：schema
  缺失或 `< 2` 时把 `long_capture.main` 追加进现有 `plugins.disabled`（已存在不重复；
  值不是合法 JSON 数组时只 WARN、保持原值），然后写 `config.schema=2` 并立即落盘。
  为什么不用顶层 `version`：那个跟宿主版本走，补丁版升级也会变，不能表达"配置内容
  需要迁移到第几代"。

### 2.1 运行期动态配置项（以 `hotkey.main` 为例）

配置项不一定是静态数组：插件可以在 `get_config_count()` / `get_config_desc()` 里
按当前运行期状态现算（**不要缓存成固定表**），宿主每次重建 `config_list` 时会重新
枚举。当前唯一的内置例子是 `hotkey.main`：

- 固定项只有 `enabled`（BOOL）；
- 每条 `hotkey_list` 条目生成一个 STRING 项：`key = <entry.id>`、
  `label = <entry.label>`（缺省 id）、`default_value = <entry.combo>`、
  `options = "hotkey"`；设置页因此继续用现有的"当前组合键 + 录入…"控件，
  控件映射（§6）不需要增加新类型；
- 值仍然按既有约定存在宿主配置 `hotkey.main/<entry.id>`：`lists.update` →
  `set_config` → 宿主写内存配置，`lists.commit` 落盘；
- 列表变化（`lists.changed` → `hotkey_list`）后 provider 会重读快照并重注册热键；
  `get_config_count()` 枚举前也会主动重读一次快照，保证"宿主同一轮先处理 lists.add、
  再重建 config_list、最后才 flush lists.changed"时设置页就能看到新条目；
  但 `config_list` 是宿主快照，重建时机仍由宿主决定（启动、插件启停、
  `lists.update` / `lists.commit`、语言目录变化、`hotkey_list` 变化）。

**热键冲突与迁移**（`document/LISTS.md` §5.5 是完整 schema）：

- 同一组合键在进程内先到者注册（注册顺序 = `hotkey_list` 顺序），后者 WARN 跳过，
  不静默换键；
- 配置值为空串 = 设置页语义上的"清空/不设热键"，provider 不注册该项；
- 配置值非空但语法非法 → WARN 后回落到条目的 `combo`，`combo` 也非法才跳过；
- 旧版三个键（`hotkey.main/capture_hotkey` 等）在 start 时迁移到新条目 id
  （仅当新键不存在，幂等，旧键保留）。

## 3. 插件注册表：`shot.host.plugin_registry`

`ShotHostPluginRegistryV1`（版本 1），插件侧封装是 `shot::PluginRegistry`。
禁用不是配置项，而是**插件生命周期**，所以单独一个服务。

| 字段 | 语义 |
| --- | --- |
| `installed_count` / `installed_info` | 已安装插件（**含被禁用与加载失败的**）的状态：id / name / version / path / state / reason |
| `is_enabled` | 1 = 启用，0 = 禁用，-1 = 没有这个 id；**加载失败（FAILED）仍返回 1**——用户没有关它，只是这次没起来，界面用 `state` 显示失败原因 |
| `set_enabled` | **异步**登记启用/禁用；0 = 已登记，-1 = 参数非法/没有这个 id，-2 = 宿主不接受（预留） |

状态常量：`SHOT_PLUGIN_STATE_LOADED`(1) / `SHOT_PLUGIN_STATE_DISABLED`(2) /
`SHOT_PLUGIN_STATE_FAILED`(3)。加载失败也占一条记录（`reason` 里写原因），
这样用户能看到"为什么这个插件没出现"。

### 3.1 禁用 = 热卸载

勾选禁用并应用后，宿主必须在运行期真的把插件摘掉，而不是等下次启动：

```
已加载 ──set_enabled(id, 0)──▶ 待卸载（pending）
  ├─ 入口级联：先禁用目标本身，再逐个禁用它的阶段子插件（`consumes` 命中的、只被它使用的
  │    已加载提供者；设置页发请求前先弹确认框，见下方「入口禁用级联」）
  ├─ 子插件失败：WARN 带原因并继续其余子插件，最后本次请求返回失败（目标已禁用）
  ├─ UI 插件：先 post "host.shutdown" 再 deinit（插件返回前必须停线程、退订、销毁窗口）
  ├─ destroy 实例；同包还有别的已加载实例 → 只摘这个实例，DLL 留着
  ├─ 同包最后一个实例也没了 → module->shutdown() → 放掉最后一个 DLL 句柄（FreeLibrary）
  ├─ 写入禁用列表（`plugins.disabled`）→ publish plugins.changed
  └─ 清掉该 owner 在所有贡献列表里的条目 + 重建 config_list → lists.changed
```

重新启用走反方向：包 DLL 已卸载就重新 `LoadLibrary` + `module->init` + `create`，然后宿主
重新回灌已存配置（值来自 `config.json`），并把插件的配置项重新加回 `config_list`；包 DLL
还在就只重新 create 实例。

**启用级联**：启用一个插件前，宿主先递归启用它 `requires` 里的提供者（深度优先）：

- 跳过 `core`（宿主自身，没有实体可启用）；提供者按"插件 id"或 `metadata.provides`
  里的名字匹配，与加载期解析依赖用同一套规则；
- `visited` 跨整棵依赖树共享：既防元数据成环，也保证同一个提供者只启用一次；
- 提供者启用失败 → 整条启用失败，`reason` 形如
  `依赖 <providerId> 启用失败：<下层原因>`，设置页把原因显示在插件行上；
- 已经 LOADED 的提供者按幂等成功处理，不会重复 create；
- 找不到提供者不在这里判失败，交给单插件启用按现状尝试（与启动期"元数据只是声明"的
  宽松策略一致）；
- 部分成功不回滚：级联里已启用的 provider 保持启用，宿主按实际状态写回
  `plugins.disabled`（配置与运行时保持一致），只是本次请求返回失败。

**入口禁用级联（设置页先确认）**：`consumes` 表达的是"入口/父插件 → 阶段子插件"的父子
关系（`capture.pipeline` 是入口，`screen_capture` / 图像处理器 / `image_saver` 是它消费的
阶段子插件）。禁用方向按"入口 → 子插件"：

- **子插件判定**：已加载插件里 `interfaces` ∩ 目标的 `consumes` 非空，且**只被目标使用**
  （还被其它已加载插件 `consumes` 的提供者不算公共子插件）；`requires` 的提供者
  （`core` / `opencv` / 通用 lib_provider）不列入；**`role == "script_host"` 的运行时宿主
  也不列入**——它声明提供 `shot.image_processor` 等接口只是为了代理脚本能力，不是入口
  专用的阶段子插件，禁用入口不应连带关掉脚本宿主（否则用户的动作脚本 / 托盘 / 热键贡献
  会被一起关掉）；该排除只作用于这条级联与 `plugin_list.dependents` 投影，script_host 仍
  按普通插件参与加载顺序、逆序卸载与热重扫的消费者保护；只统计**加载中**的实例，按加载
  顺序稳定排序。
- **设置页（用户路径）**：把某行从"已勾选"改为"未勾选"、且它的 `dependents`
  （`plugin_list` 字段，见 [`LISTS.md`](LISTS.md) §5.6）非空时，先弹确认框（正文列出它的
  阶段子插件）：「禁用 X 会同时禁用依赖它的 N 个插件：A、B…。一并禁用还是回退？」
  - 「一并禁用」：保持该行取消勾选，正常点「应用」；宿主在 `set_enabled(id, 0)` 里
    **先禁用目标本身**（先走本节的热卸载流程），再逐个禁用它的阶段子插件，
    `plugins.changed` 会逐条到达，设置页按 §3.2 刷新；
  - 「回退」：把该行勾选恢复为原状、关闭弹窗，**不产生任何启停请求**，状态栏提示
    「已取消，插件保持启用」。
- **其它路径**（插件直接调 `shot.host.plugin_registry::set_enabled(id, 0)`）同样走级联——
  没有 ABI 变更。
- **反向不级联**：禁用子插件（如 `screen_capture.main`）不被拒绝、也不会连带禁用入口——
  这是**软依赖**，入口下次执行时按既有路径报 `capture.failed`（`no_capture_plugin` 等）。
  `disableOne` 里不再有"被依赖则拒绝"的检查，`plugin.error.required_by` 不再产生（宿主
  已删除该 i18n 键）。`requires` 的提供者同样不触发禁用级联/拒绝：`requires` 只影响加载期
  预筛与启用级联。
- 任一子插件禁用失败时，目标与之前成功的子插件保持已禁用、本次请求返回失败（原因带出是
  哪个插件），`plugins.disabled` 按实际状态统一写回。

**启动入口兜底**：常驻模式启动时，宿主检查注册表里 `tray.main` 是否为 LOADED；
不是（被禁用 / 加载失败 / 未安装）就自动发布一次 `settings.open`，并在日志里写
`tray.main 未加载（state=N / 未安装），自动发布 settings.open 作为入口兜底`。
这样把托盘禁用后重启，也不会既没有托盘、又看不到设置页；托盘正常时启动不会自动打开设置页
（`--settings` 仍可显式打开；两者同时命中只发布一次）。

硬性要求：

- **加载/卸载只在宿主 main 线程执行**（与事件分发同线程），设置页只发请求。
- 插件 `deinit` 必须自己停线程、退订事件总线、销毁窗口——热卸载让它从"建议"变成硬要求。
  `PluginType::Generic` 没有 `deinit`（见 §3.3）：订阅在 `create`、退订在 `destroy`；
  自己起后台线程的 Generic 插件必须在 `destroy` 里停线程并 `join`。
- **禁用入口插件时确认并一并禁用子插件**：走上面的「入口禁用级联」——设置页先弹确认框，
  确认后先禁用入口本身、再逐个禁用它的阶段子插件；**禁用子插件不被拒绝、也不级联**
  （软依赖，入口运行期报 `capture.failed`）。`disableOne` 里不再有"被依赖则拒绝"的检查，
  `plugin.error.required_by` 不再产生。
- **只有设置页自己不允许禁用**（`settings_ui.main`）：设置页把这一行置灰，宿主不为此
  增加特判。托盘 `tray.main` 是普通可启停插件——热卸载会注销托盘窗口类，重新加载时
  可以再注册，因此允许反复禁用/启用。
- 卸载后如果重新加载失败（`LoadLibrary`/`init`/`create` 任一失败），记录
  `SHOT_PLUGIN_STATE_FAILED` + 原因，禁用列表保留；用户可以再试一次。
- **生命周期锁不可重入**：插件的 `create` / `init` / `deinit` 回调里不要同步等待
  列表写路径（`lists.update` / `lists.commit`）的结果，也不要在这些回调里等待一个正在
  调用插件的线程——宿主的卸载路径持有同一把锁，互等会卡死宿主。只读的 `list_json`
  任意线程可调，不受这条限制。入口 UI 插件（`settings_ui.main`）正是设置页本身，
  不允许禁用。

### 3.2 `plugins.changed` 负载

`set_enabled` 真正执行完（成功或拒绝）后，宿主对**每个状态变化**各发布一条 JSON
（UTF-8，不含 NUL）。一次 `set_enabled` 可能产生多条（启用级联 / 入口禁用时的子插件级联各一条），
设置页不能假设一次点击只收到一条通知。

```json
{"plugin":"example.invert","enabled":false,"state":2,"reason":""}
```

| 字段 | 含义 |
| --- | --- |
| `plugin` | 插件 id |
| `enabled` | 处理后的状态（true = 已启用/已加载） |
| `state` | `SHOT_PLUGIN_STATE_*` 的数值 |
| `reason` | 拒绝/失败原因；成功时为空串 |

- 被拒绝 / 失败的请求即使状态没变，也会收到一条带 `reason` 的通知（否则设置页拿不到
  "为什么没生效"）；
- 状态没变、也没有拒绝/失败原因的请求不发通知（幂等请求不打扰设置页；设置页的
  "应用中…"有 5 秒超时兜底）；
- 设置页每收到一条通知就重新枚举注册表并重读 `config_list` / `plugin_list`；如果它正在
  "应用中…"，第一条通知就会结束等待，后续通知继续刷新列表。

### 3.3 `PluginType::Generic`：纯订阅者 / 纯配置项插件

宿主把「有具名能力」的插件按五个包装类分类（图像处理 / 库提供者 / UI / 采集 / 保存）。
**五种都认不出来、但 metadata 声明过它的插件**，按 `PluginType::Generic` 用基类包装
继续加载：

- 注册表照常列 LOADED，可以像其它插件一样启用/禁用/热卸载；
- `config_list` 照常用 `query_interface(shot.configurable)` 枚举它的配置项——
  "没有宿主可调用的能力"不等于"没有配置项"；
- 加载条件：**必须有 metadata**。没有 metadata 又没有宿主认识的任何具名能力时，宿主会
  销毁实例并跳过（`reason = "没有 metadata 且没有本宿主认识的任何能力"`），不把来源
  不明的 DLL 挂进宿主。这也是 metadata「加载前声明」价值的落点。
- **没有 `init` / `deinit` / `post_to_plugin`**：事件订阅必须在 `create(index, host)`
  里建立（这是唯一能拿到宿主服务表的时机），在 `destroy` 里退订。宿主热卸载/退出时先
  让实例走 `destroy`（插件自己收线程、退订），再 `module->shutdown`、最后放 DLL 句柄。
- 判定口径：**有没有 `shot.ui_provider` 只取决于"宿主是否需要给插件投 `post_to_plugin`"**。
  自己开线程/建隐藏窗口、但不需要宿主投递事件的插件（如 `plugins/notify`）仍然是
  Generic，不需要假装成 UI 插件。
- 现有例子：`plugins/clipboard`（只声明 `shot.configurable`，在 `create` 里订阅
  `capture.done`）、`plugins/notify`（`shot.configurable` + 订阅
  `capture.done` / `capture.failed` / `app.quit`，通知线程在 `create` 起、`destroy` 收）。

### 3.4 插件目录热重扫（0.3.0）

宿主常驻期间往 `plugins/` 里新增/删除/替换插件包，不必重启宿主（实现：
`include/host/hostRescan.h` + `src/host/hostRescan.cpp`）：

```
监视线程（每 1.5s stat 一次 plugins/*.dll 的 路径+大小+mtime）
  └─ 发现指纹变化 → 等 250ms 稳定窗口 → 再扫一次，两次一致才置"请求重扫"标志
       └─ requestMainThreadWork() 唤醒 main 循环（监视线程不碰 PluginManager / 不加载 DLL）
            └─ main 线程 tick 里 HostRescanController::applyPending()（持生命周期锁）
                 ├─ dropSnapshots()（放掉列表里的实例引用）
                 ├─ PluginManager::rescanPlugins()
                 ├─ 被卸载插件的列表贡献 removeOwner()
                 ├─ 新插件 applyStoredLocked() 回灌已存配置
                 ├─ rebuildConfigListLocked()（顺带重建 plugin_list）
                 ├─ 注册表 refresh()
                 └─ 逐条发布 plugins.changed（负载与 §3.2 完全一致）
```

变化处理规则（**安全优先**）：

| 变化 | 行为 |
| --- | --- |
| 新增 DLL | 走与启动相同的加载路径（metadata/依赖排序/`plugins.disabled`）；**新插件默认启用**，`plugins.disabled` 里命中的只登记不加载 |
| 删除 DLL | 卸载包内实例（`unloadPackage`）并发 `plugins.changed`；被删除插件的 `<id>/<key>` 配置与 `plugins.disabled` 条目**保留不主动删** |
| 修改（指纹变了） | 按"删除 + 新增"处理，重新 `LoadLibrary` + 校验 + `init` + `create` |
| 有已加载消费者 | 该包**整包跳过**并 WARN（消费者还加载时先卸提供者会踩悬空函数表，卸载方向要求消费者先死）；旧版本继续运行，提示"请先禁用消费者或重启宿主后再删除/替换"；跳过的包保留旧指纹基线，下次重扫/手动触发再试 |
| 失败 | 单个包/插件失败只记录 `FAILED` + reason，其它包与宿主照常；加载失败的文件也会更新指纹基线，避免同一个坏 DLL 每轮重试刷日志 |

- **手动入口**：`plugins.rescan` 事件，负载空或 `{"force":false}`（v1 两种都按普通重扫处理，
  `force` 留给以后"目录没变也重载"）。任意线程可 publish，宿主订阅后回调在 main 线程只置
  标志，与自动监视线程共用同一条 `applyPending` 路径（日志/通知一致）；CLI 可
  `PlugFoundry.exe --publish plugins.rescan` 触发。
- **线程纪律**：只有 main 线程会加载/卸载插件；与 `set_enabled` 共用生命周期锁，事件/列表
  回调不会与重扫并发。
- **退出顺序**：`HostRuntime` 析构先 `m_rescan.stop()`（停监视线程 + 退订 `plugins.rescan`），
  再 `unloadAll()`——保证没有监视线程在插件卸载之后发起重扫。
- **坏 DLL 不弹窗**：Windows 下宿主在 `main()` 最早期设置
  `SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX)`，无效 PE/损坏 DLL 让
  `LoadLibrary` 直接返回 NULL（只记 WARN + 跳过），不会弹 "Bad Image" 硬错误框把常驻进程
  卡在无交互桌面上。
- **设置页**：0.3.0 设置页没有"重新扫描"按钮（本轮只做事件与日志）；它靠 `plugins.changed`
  刷新插件树/配置区，与普通启停路径完全一致。

## 4. 应用 / 取消

设置页采用**本地编辑 + 应用/取消**：打开时把值读进本地副本，拖滑块只改副本，
点应用才写回，点取消直接丢弃（避免每帧调用 `set_config` 打断插件）。

```
点击"应用"：
  1. 脏配置项打包发布 `lists.update`（带本插件自增的 tag）
       {"list":"config_list","tag":"7","changes":[{"owner":..,"id":..,"value":..}, ...]}
  2. 宿主逐项 set_config → 重建 config_list → 发布 `lists.updated`（同 tag、逐项 ok/reason）
  3. `ok=false` 的项标红显示 reason 并保留脏标记；其余项以提交值为新基线
  4. 自动发布 `lists.commit`（同 tag）：{"list":"config_list","tag":"7"}
       ├─ 成功 → 宿主发布 config.applied（空负载，不回显 tag）
       └─ 失败 → 宿主发布 lists.updated（同 tag，results 为空、带 error）
  5. 配置阶段结束后再登记插件启停（shot.host.plugin_registry.set_enabled）
     等 plugins.changed（一次启用/禁用可能级联多条）
  6. 每一步都有 5 秒超时兜底；超时/失败都保留未应用的修改，可以重试
```

`config.applied` / `lists.updated` / `plugins.changed` 都是**通知**，不是"让插件重新读配置"
的命令——值在步骤 1 已经推给插件了。`lists.commit` 只负责**落盘**，不是事务：没有
begin/rollback，失败时以内存里的最新值为准（宿主下一轮 tick 还会尝试落盘）。

批量中间态：`lists.update` 会一条条到达插件，插件可能短暂看到半套值。约定：**插件只在
收到 `config.applied` 之后才做不可逆的全局重算**；单值级别的副作用就在 `set_config` 里做。
以后需要严格事务时再加 begin/commit，v1 不加。

**tag**：消费方自增的字符串，宿主在 `lists.updated` 里原样回显。`config.applied` 是既有
主题、负载为空、**不带 tag**，所以设置页约定"处于等待 commit 时收到 `config.applied`
即成功"。事件是广播的，其它消费者也可能收到别人的响应——按自己的 tag 过滤，不匹配就忽略。

### 4.1 相关主题

| 主题 | 方向 | 负载 |
| --- | --- | --- |
| `settings.open` | 托盘（`plugins/tray`）→ 设置页 | 空 |
| `hotkey.suspend` | 设置页 → hotkey | 空；开始"按组合键录入"时发布，hotkey 插件撤销全部全局注册（见 §6） |
| `hotkey.resume` | 设置页 → hotkey | 空；结束/取消录入时发布，hotkey 插件按当前配置恢复注册 |
| `lists.update` | 设置页 → 宿主 | JSON，见 §2 与 `document/LISTS.md` §3.3 |
| `lists.commit` | 设置页 → 宿主 | JSON，见 §2 与 `document/LISTS.md` §3.4 |
| `lists.updated` | 宿主 → 所有 | JSON：`{"list","tag","results":[{"owner","id","ok","reason"}],"error"?}` |
| `lists.changed` | 宿主 → 所有 | JSON：`{"list"}`；`config_list` 被重建时通知设置页刷新 |
| `config.applied` | 宿主 → 所有插件 | 空（`lists.commit` 成功后发布） |
| `plugins.changed` | 宿主 → 所有插件 | JSON，见 §3.2；一次 `set_enabled` 可能发多条（启用级联 / 入口禁用时的子插件级联） |

托盘菜单「打开设置」发布 `settings.open`；宿主不再在启动时自动打开设置页
（`--settings` 只是调试入口，见 `README.md`「运行」）。

## 5. 宿主自己的设置（`core` 伪插件）

宿主内部实现一个 `ShotConfigurableV1`（id `core`，显示名是 key `core.owner_name`，
version 来自 `version.h`），`config_list` 里 `owner = "core"` 的条目排在最前。于是
"宿主设置"不是特例：和插件配置一样被枚举、编辑、写值、提交，设置页只写一套渲染逻辑。

| key | kind | 默认 | 副作用 |
| --- | --- | --- | --- |
| `language` | ENUM `auto\|<语言目录 tag>`（当前内置 27 个 + 外部语言包声明） | `auto` | 立即切换界面语言；下一次 `HostRuntime::tick` 重建 `i18n_list` 并通知消费方（`document/I18N.md` §3）。当前仓库内置译文只有 zh-CN / en-US，其余按回退链落 en-US（zh-TW 落 zh 族简体）；外部语言包可补译文（`document/I18N.md` §3.3） |
| `logging.level` | ENUM `debug\|info\|warn\|error` | `info` | 立即 `spdlog::set_level`（host / plugin 两个 logger） |
| `debug.console` | BOOL | `1` | 立即开/关控制台 sink（文件日志不受影响） |
| `logging.file` | BOOL | `1` | 立即开/关文件 sink（`<dataPath>/logs/host.log`） |
| `theme_color` | STRING `#RRGGBB`，`options` 是 6 个预设色（`#4C9AFF\|#34C759\|#FF9F0A\|#FF453A\|#BF5AF2\|#8E8E93`） | `#4C9AFF` | 只保存运行期值（落盘由配置目录负责）；区域框选覆盖层每次显示时用 `shot.host.config` 读它画边框/折角，配置项本身不触发重绘 |

`language` 的 ENUM 候选与显示名都来自**语言目录**（内置注册表 ∪ `@language/` 声明，
`src/host/hostI18n.cpp`），不是硬编码在配置表里：

- 候选值 = `auto` + 目录顺序（内置在前，外部按 tag 排序），存盘仍是技术 tag；
- 每一项显示名按 `display("core", tag)` 从 `i18n_list` 取：语言包为 tag 提供的
  core 文本 > 声明里的显示名（`texts[tag]` / `@meta.name`）> 注册表原生名 > tag；
- 某个 tag 在合并表里没有任何精确匹配的非空译文时，显示名追加「（未翻译）」
  （英文 ` (untranslated)`），不隐藏候选；zh-TW 能回退到 zh-CN 的简体，但仍算未翻译；
- `@language/` 声明增删会翻目录版本号：`languageOptions()` 重算候选，
  `HostListCatalog` 标脏 `config_list`，下一轮 tick 重建，语言下拉与 `i18n_list`
  同步刷新（`document/I18N.md` §3.1、§3.3）。

外部语言包的目录、文件格式与优先级见 `document/I18N.md` §3.3
（官方 `<exe>/files/lang/`、用户 `%LOCALAPPDATA%\PlugFoundry\langs\`）。

**宿主设置里刻意没有 `output.*`**：输出目录/格式/质量/剪贴板这类"保存"相关的配置不在宿主
设置里，由实现保存/剪贴板能力的插件用 `shot.configurable` 自己声明
（`plugins/image_saver` 的 `directory` / `format` / `quality` / `filename`，
`plugins/clipboard` 的 `enabled` / `also_file_drop`）；设置页按 `config_list` 自动多出
对应小节，宿主代码不参与。

## 6. 设置页插件（`plugins/settings_ui`）

- **单窗口、单实例**：插件 `init` 时创建隐藏窗口并起自己的 UI 线程；收到 `settings.open`
  显示；关闭（X / Esc）只隐藏，不销毁线程；`deinit` 时停线程、销毁窗口。
- **窗口标题**：`PlugFoundry 设置` / `PlugFoundry Settings`（按界面语言取
  `settings_ui.window_title`，前面拼 `PlugFoundry `；0.3.0 改名后的标题）。
- **窗口图标（Windows）**：与托盘同一来源优先级（实现 `plugins/settings_ui/src/settings_icon.cpp`）：
  托盘的 `icon` 配置（宿主配置键 `tray.main/icon`）非空且能加载 → 该 `.ico` 文件；为空 /
  加载失败（记中文 WARN 回退）→ 宿主 exe 的命名资源 `IDI_ICON1`（兼容数字资源 ID 1）；
  宿主资源也失败（WARN）→ 系统默认图标 `IDI_APPLICATION`。窗口创建后应用一次，
  `settings.open` 显示前与 `config.applied` 后在 UI 线程重读配置，来源（种类 / 文件路径）
  变化时同时 `WM_SETICON` big / small 图标（标题栏、任务栏、Alt-Tab 一致），来源没变不重设。
  `LoadImageW` 从文件加载的图标归设置窗口所有，切换 / 销毁窗口时 `DestroyIcon`；`LoadIconW`
  返回的宿主 / 系统共享图标绝不释放。Linux / macOS 沿用 GLFW / 桌面主题的默认窗口图标，
  `tray.main/icon` 是 Windows 专用 `.ico` 配置，在这两个平台被忽略。
- **ImGui + GLFW + OpenGL3**：ImGui 静态编译进插件（vcpkg `imgui` 的
  `glfw-binding` + `opengl3-binding`），窗口/上下文/输入用 GLFW（跨平台）；宿主完全不依赖
  UI 库、也拿不到窗口句柄。Windows 默认静态混合布局下 GLFW / NFD / ImGui 全部静态链接进
  `settings_ui.dll`，`bin/` 根目录没有 `glfw3.dll` / `nfd.dll`；插件目录也不含这些基础依赖。
- **字体**：按平台候选加载系统中文字体（Windows 依次 msyh / msyhbd / simhei /
  simsun，macOS / Linux 各有候选）。ImGui 1.92 + OpenGL3 走动态字体图集按需烘焙，
  `GlyphRanges` 只影响不支持动态图集的 legacy 路径；代码仍显式补齐 3929 个码位，
  并在主字体缺字形时用 `ImFontConfig::MergeMode` 合并 Segoe UI（缺省 Arial）补
  Latin Extended / Greek / Cyrillic，启动日志打印字体与字形覆盖统计。全部候选都
  找不到时退回 ImGui 默认字体（显示降级，不影响功能）；非 Windows 字体路径未真机
  验证。详见 `document/I18N.md` §3.1。
- **布局**：顶部 `BeginTabBar` 分「常规 / 插件」两个页签，操作条（应用 / 取消 /
  恢复全部默认 / 状态文本）固定在页签上方、两页共用一个提交状态：
  1. 「常规」：按提供者分节的配置表单（`CollapsingHeader`，宿主 `core` 在最前）；
     宿主设置 → 每个可配置插件一节（`script.host` 的脚本配置项也在这里：按脚本 id
     前缀 `<脚本 id>/<配置键>` **再分一次组**，每组标题显示脚本名与脚本 id，
     见 §6.2；运行时自身无全局配置项）。
  2. 「插件」：**分组树**（pipeline 一级组 → 能力小节 → 提供者 + 「公共插件」），
     数据由 `plugin_list` 的 `role` / `consumes` / `interfaces` 现算，规则见 §6.2；
     没有 `pipeline_host` 行时回落成平铺表（与改造前一致）。原生插件行勾选后点
     「应用」生效，`script.host` 的脚本子项**即时生效**。
- **控件映射**（`ShotConfigDesc::kind`）：

| kind | 控件 | 值格式 |
| --- | --- | --- |
| BOOL | Checkbox | `"1"` / `"0"` |
| INT / FLOAT | Slider + Input（用 `min/max/step`，越界 clamp） | 十进制字符串 |
| ENUM | Combo（`options` 按 `\|` 切；显示名按 `display(owner, 候选值)` 解析，未命中回退候选值） | 选项 key（原样存回） |
| STRING | InputText；`options == "hotkey"` 时换成"当前组合键 + 录入…"（见下方热键约定）；`options` 以 `#` 开头时换成颜色控件（见下方颜色约定） | 原样 / 规范化组合键 / `#RRGGBB` |
| COLOR | ColorEdit4 + hex 输入 | `"#RRGGBB"` 或 `"R,G,B,A"`（统一成 `#RRGGBBAA` 存盘） |
| PATH | InputText + "浏览…"（对话框类型见下方约定） | 原样 |
| 未知 kind | 跳过并显示灰色"不支持的配置类型" | —— |

- **ENUM 的候选值是 i18n key（插件负责命名空间，如 `format.png` / `source.monitor`）**：
  设置页只 `display(owner, 候选值)` 解析显示，存储与写值都是原始 key，不做任何拼接/
  剥离；查不到译文时回退显示候选值本身。插件读配置时必须兼容旧版本存下的技术值
  （例如 `png` / `monitor`），不能假设配置里一定是新 key。

- **PATH 的对话框类型**：描述符的 `options` 用来声明该 PATH 指文件还是目录——
  `"directory"`（也接受 `"dir"` / `"folder"`）弹"选择文件夹"，`"file"` 弹"打开文件"，
  空或其它值则按当前值推断（当前值是已存在目录时选目录，否则选文件）。保存目录这类配置项
  必须写 `"directory"`，否则默认值为空时会弹成选文件。
- **热键组合的录入控件**：`kind == STRING` 且描述符 `options == "hotkey"`（大小写不敏感）时，
  设置页不再画文本框，而是显示当前组合键 + 「录入…」按钮。点按钮弹一个**模态窗**独占键盘
  （其它控件不响应），按下 `[Ctrl+][Alt+][Shift+][Win+]<A-Z|0-9|F1..F12|PrintScreen>` 就把**规范化文本**
  （修饰键固定顺序 `Ctrl+Alt+Shift+Win`；小键盘数字按 `0-9` 算）写回本地缓冲——仍然走
  §4 的"本地编辑 + 应用"流程，不会立刻写宿主。Esc 取消（值不变）；Backspace / Delete
  清空：空串的语义是**"这个动作不设热键"**，hotkey provider 注册时跳过该项（记 INFO，
  不报错、也不让插件失败）。该控件不关心描述符从哪来：`hotkey.main` 的条目由
  `hotkey_list` 动态生成（§2.1），控件行为与静态配置项完全一致。裸键（无修饰键，
  如 `F9` 或裸字母）语法合法、允许录入，但会拦截正常输入，界面用提示行说明（用户配置
  责任，设置页不擅自改）。录入期间设置页发布
  `hotkey.suspend`、结束/取消时发布 `hotkey.resume`，让 hotkey provider 撤掉/恢复全局注册，
  避免按下旧组合键先触发真实动作（比如立刻截一张图）；hotkey 插件未加载或宿主没有事件
  总线时安静降级（录入照常可用，只是不能避免触发已注册热键，日志记 WARN）。旧配置里的
  非法值**原样显示、不做语法校验**——解析仍归 hotkey provider，注册时非法值 WARN 后回落到
  列表条目的默认组合键，默认值也非法才跳过；重新录入一次即被规范化覆盖。录入中关窗/
  隐藏/宿主退出时，窗口层取消录入并补发
  `hotkey.resume`（漏发会让热键永久停在暂停状态）。**PrintScreen 的 Win11 系统拦截**：
  Windows 11 默认把裸按 PrintScreen 交给系统截图工具（设置→辅助功能→键盘→"使用
  Print Screen 键打开截图工具"），此时 `RegisterHotKey` 成功但 `WM_HOTKEY` 可能收不到；
  带修饰键的组合（如 `Ctrl+PrintScreen`）不受影响。要用裸 PrintScreen 需关闭该 Windows
  设置，hotkey provider 注册裸 PrintScreen 时会打 WARN 提示。
- **每项**：label + 悬停 `tooltip` + "恢复默认"小按钮（写 `default_value` 到本地副本）。
- **状态**：脏标记（没有脏项时"应用"置灰）；`lists.updated` 里 `ok=false` 的项标红
  "写入失败：reason"并保留脏标记；插件已被卸载 → 该节灰掉；窗口位置/大小存宿主配置的
  `settings_ui.window`（`"x,y,w,h"`），下次显示时恢复。
- **插件管理**：只有 `settings_ui.main` 自己那一行置灰（入口插件不能禁用自己）；禁用行
  显示原因；勾选只改本地状态，应用时才 `set_enabled`。**取消勾选一个 `dependents` 非空的
  行时先弹确认框**（「一并禁用」/「回退」）：确认则保持取消勾选（应用后宿主先禁用该插件、
  再一并禁用它的阶段子插件），回退则恢复勾选、不发启停请求；请求仍失败时在行上显示原因。
  表格数据 = 注册表快照（状态 / 启停 / 拒绝原因）+ `plugin_list`（description /
  `dependents`）；`plugin_list` 读不到时退回注册表，只少描述行、不显示级联确认（无法判断
  子插件，按普通禁用提交）。
- **插件页分组树（0.3.0）**：按作用域分组（pipeline → 能力小节 → 提供者，最后「公共插件」），
  共享提供者在多条 pipeline 下重复显示且勾选同步；`script.host` 的脚本子项以「脚本插件
  （script.host）」子组挂在对应小节/组/公共区末尾。**原生插件行仍走「应用」事务，脚本子项
  即时生效**；完整规则、降级路径与即时启停/重载语义见 §6.2。
- **插件名称/描述的多语言**：表格里插件名按 `display(插件id, "plugin.name")` 解析，
  结果等于 key（没有译文）时回退 `plugin_list.name`（metadata 原文），再为空则显示 id；
  描述按 `display(插件id, "plugin.description")` 解析，回退 `plugin_list.description`，
  仍为空就不显示描述行。两个 key 的 owner 都是插件 id，由插件或 `target=<插件id>` 的
  语言包贡献译文；metadata 本身仍是单语言原文。
- **配置分区标题的显示名**：优先 `resolve(owner, "plugin.name")`，没有译文时退回
  `resolve(owner, owner_name) ?? owner_name`；`config_list.owner_name_key` 固定为
  `plugin.name`（core 用 `core.owner_name`）。插件贡献 `target=自己, id=plugin.name`
  的译文即可本地化配置分区标题。

- **颜色控件的约定**：`kind == STRING` 且 `options` 以 `#` 开头时，设置页渲染成颜色控件
  （实现见 `plugins/settings_ui/src/settings_color.cpp`）：一行预设色块（`options` 按 `|`
  切、只保留合法 `#RRGGBB`，点击即选中，当前值与预设相同时画选中边框）+「自定义…」
  打开取色器（实时预览，取消回滚）+ 十六进制输入框（只认 `#RRGGBB`，非法输入不提交、
  可继续编辑）。修改只写本地配置项，仍然点「应用」才走 `lists.update` / `lists.commit`；
  宿主 `set_config` 会再次校验并统一存成大写。零 ABI 改动：`options` 本来就是"给设置页
  的交互提示"，老宿主把它当普通文本框显示，配置值本身不需要迁移。

### 6.1 DPI 与多显示器

宿主在启动最早期（任何窗口创建 / 屏幕采集之前、日志初始化之前调用，结果随后写日志）
显式声明 **per-monitor v2 DPI 感知**：`user32!SetProcessDpiAwarenessContext(PER_MONITOR_AWARE_V2)`
→ 回退 `shcore!SetProcessDpiAwareness(PROCESS_PER_MONITOR_DPI_AWARE)` → 回退
`SetProcessDPIAware()`，全部失败只 warn、不阻止启动。日志行是 `DPI awareness: <模式>`。
不声明的话，没有设置页的进程默认 DPI-unaware，采集会拿到逻辑坐标（150% 下
3584x1600 的虚拟桌面会变成 2389x1066 一类），设置页一初始化 GLFW 又"碰巧"改对——
必须由宿主统一声明。

设置窗口自己的 DPI 处理：

- **content scale 只用于字号，绝不用于坐标**：GLFW 报告的是物理像素坐标；代码把
  content scale 传给 `ScaleAllSizes` + `FontScaleMain` 放大字体，并且每帧从"未缩放的
  默认样式基线"重算，**乘法缩放不累积**。
- **跨屏拖动**：GLFW content scale 回调置脏标记，下一帧按新屏 DPI 重缩放；运行中
  150% ↔ 100% 拖动不会字体变大两次或变小两次。
- **几何恢复按目标显示器 DPI clamp**：`settings_ui.window` 保存的是内容区 `x,y,w,h`；
  恢复时先把（隐藏）窗口搬到目标显示器，再按**目标屏** DPI 取标题栏/边框尺寸，把外层
  矩形 clamp 进目标屏 `glfwGetMonitorWorkarea`（先夹尺寸、再夹位置），换分辨率 / 拔掉
  副屏后窗口不会跑到屏幕外或只露出标题栏。

**已验证**（本机 Windows 11，双屏混合 DPI）：主屏 150% 2560x1600 @(0,0) +
副屏 100% 1024x768 @(2560,0) 下——运行中跨屏拖动自动重缩放且不累积；几何恢复到
另一块屏时第一帧就按目标 DPI 正确；按目标屏工作区（含边框）clamp 通过。

**未验证**（代码按 GLFW content scale / 显示器矩形的通用逻辑写，不是硬编码 1.5/1.0，
但没有真机结论）：其它 DPI 组合（125% / 200% 等）、三屏及以上、多屏负 origin
（副屏在主屏左侧/上方）、POSIX 多屏。详见 `plugins/settings_ui/README.md` §2。

采集侧另有自己的兜底：`screen_capture` 在每次 `describe` / `capture` 进入平台层时
临时把调用线程的 DPI 上下文提升到 PMv2，返回前恢复；所以即使宿主线程原本是别的
上下文，截图尺寸与像素也仍是物理值（见 `document/CAPTURE.md` §2.1）。

### 6.2 插件页分组树与脚本子组（0.3.0）

「插件」页签从平铺表改成**按作用域分组的树**（实现：`plugins/settings_ui/src/settings_plugin_table.cpp`，
设计稿 `build/design/plugin-tree-ui.md` §2）。结构完全由 `plugin_list` 现算，**不改宿主、
不进 ABI**；展示位置是派生数据，**不是归属/权限**。

```
▾ 截图流水线（capture.pipeline，role=pipeline_host）
    ▾ 采集（shot.screen_capture）
          screen_capture.main
    ▾ 处理（shot.image_processor）
          water.timestamp
          example.invert
        ▾ 脚本插件（script.host）
              mosaic_blur            provides: shot.image_processor
    ▾ 保存（shot.image_saver）
          image_saver.main
    ▾ 脚本插件（script.host）
          upload_to_imgur        纯动作脚本，scope: capture.pipeline
▾ 公共插件
      设置页（settings_ui.main）
      托盘（tray.main） / 热键（hotkey.main） / 剪贴板 / 通知 / 区域框选 / 翻译
      script.host（脚本运行时本体，单独一行）
      opencv.provider（lib_provider）
    ▾ 脚本插件（script.host）
          archive                无 scope 的公共脚本
```

规则：

1. **一级组 = `role == "pipeline_host"` 的插件**（按 `plugin_list` 加载顺序），组头可展开/
   折叠（默认展开，展开状态按插件 id 记在内存）；组头右侧显示阶段插件数
   （`settings_ui.pipeline_stage_count`）。「公共插件」固定最后、平铺（不再细分类别）。
2. **能力小节 = pipeline 的 `consumes`**（去重、保持声明顺序）：标题 = 接口 id 的 i18n
   显示名（`settings_ui.iface.<接口 id>`；未知接口显示 id，悬停 `settings_ui.iface_tooltip`
   显示接口 id）；没有原生提供者也没有脚本的小节整节约掉。
3. **提供者归属**：插件 Q 出现在 pipeline P 的接口 I 小节 ⇔ `P.consumes` 含 I 且 Q 的
   `interfaces` 含 I（**已安装即参与，含已禁用/加载失败的**，位置稳定）。同一插件在同一条
   pipeline 组内只出现一次（命中多个小节时放第一个）。
4. **共享（方案 B）**：被多条 pipeline 命中的提供者在**每条** pipeline 的对应小节都显示，
   行尾灰字「共享」（`settings_ui.plugin_shared`）并悬停说明勾选状态同步
   （`settings_ui.plugin_shared_tooltip`）。树里存的是**同一个 `PluginRow`**，任意一处勾选
   只改这一行，所有显示位置天然同步；禁用共享提供者不会级联任何 pipeline。
5. **pipeline 本体不嵌套在别的组里**：若一个 pipeline 被另一个 pipeline `consumes`，它作为
   **提供者**出现在对方的对应小节（罕见），自身仍是一级组。
6. **`script.host` 本体固定在「公共插件」一行**（`role == "script_host"`），即使它声明提供
   `shot.image_processor` 也不进能力小节；行右侧显示脚本规模（`N 个脚本` / `N 个脚本（M 个
   加载失败）`）或「运行时未加载」。
7. **脚本子组**（数据来自 `script.host` 的 `plugin_children_list`，不是 `plugin_list`）：

   | 脚本 | 展示位置 |
   | --- | --- |
   | `provides` 命中某个能力小节 | 该小节末尾再缩进一层「脚本插件（script.host）」+ 脚本行；被多条 pipeline 消费时每条都列（方案 B，共享标记） |
   | 纯动作脚本（`provides` 为空）且 `scope == <pipeline id>` | 该 pipeline 组末尾（全部能力小节之后）的脚本子组 |
   | 其余（无 `scope` / `scope` 指向不存在的 pipeline / `provides` 没匹配到） | 「公共插件」区末尾的脚本子组 |

   脚本行 = 缩进 + 启用勾选 / 名称(id) + 描述 / 版本 / 状态（已运行、已禁用、加载中、
   加载失败 + `reason` 悬停）；失败行带「重新加载」按钮。同一脚本在同一条 pipeline 组内
   不重复（命中多个小节时放第一个）。
8. **降级**：没有任何 `pipeline_host` 行（老宿主 / 读不到 `plugin_list` / 条目缺
   `role`/`consumes`/`interfaces`）时树不可用，插件页回落成**平铺表**（位置与行为与改造前
   一致）；`plugin_children_list` 读不到/不是合法 JSON 时脚本子组不显示真实脚本，有
   `script.host` 本体行时公共区只显示「运行时未加载」占位行；`script.host` 被禁用/卸载后
   脚本列表被宿主清空，各 pipeline 的脚本子组消失、公共区显示同一个占位提示，重新启用后
   随 `plugin_list` / `plugin_children_list` 刷新自动恢复。

**启停语义**：

| 节点 | 行为 |
| --- | --- |
| pipeline 根 / 公共插件（原生） | 改本地 pending，点「应用」→ `plugin_registry::set_enabled`；勾掉 `dependents` 非空的行先弹确认框（§3.1） |
| 原生能力提供者（含共享提供者） | 同上；共享提供者在多处显示同一个 pending，任意一处勾选同步 |
| 脚本子项（托管子项） | **即时生效**，不进「应用」事务：勾选/取消 → 发 `plugin_children.set_enabled {owner:"script.host", id, enabled}` |

脚本即时启停的等待与失败处理（实现同 `settings_ui` 的脚本状态机）：

1. 发事件；等待期**所有脚本控件置灰**、目标行状态显示「处理中…」（同一时间只处理一个
   脚本操作）；
2. `script.host` 启停/重载后更新 `plugin_children_list`，宿主发 `lists.changed`；设置页收到
   后重读脚本列表并重建树，按列表里的 `enabled` / `state` 结算（状态条显示「脚本已启用 /
   已禁用 / 脚本已启用，但加载失败」等）；
3. **5 秒超时兜底**：等不到 `lists.changed` 就报「等待脚本启停超时」，控件恢复可点——状态
   以运行时列表为准，不假装成功；
4. 发布失败（总线不可用/队列满）、脚本已不存在、运行时未加载等都有单独的状态栏文案；
5. 「重新加载」按钮发布 `script_host.reload`（空负载 = 全部脚本）并提示「正在重新加载
   脚本…」，收到 `lists.changed` 后结算（仍失败的脚本继续显示失败原因）。

**多语言**：原生插件名/描述按 `display(插件id,"plugin.name"/"plugin.description")` 解析
（§6「插件名称/描述的多语言」）；脚本名/描述由 `script.host` 在投影
`plugin_children_list` 时就按当前语言解析好，设置页直接显示。

### 6.3 软件更新区块与通知动态开关（本轮新增）

**「常规」页顶部的「软件更新」只读状态区**（实现：`plugins/settings_ui/src/settings_update.cpp`）：

- 位于 `##settings_general_scroll` 内、所有配置节之前；每次渲染按当前配置表单宽度画。
- **数据源**：`update_status_list`（`auto_update.main` 贡献，schema 见
  [`LISTS.md`](LISTS.md) §5.11）。只在 `refresh()` / `settings.open` /
  `lists.changed(update_status_list)` 时读一次并解析成 `UpdateStatus` 本地模型，
  渲染循环不读列表服务、不解析 JSON。
- **解析与降级**：优先选 `id == "status"` 的对象，否则取首个 JSON 对象；空/读不到/
  非法 JSON/非数组/没有对象 → 整个区块不显示、不占布局、不报错（坏格式最多记一条中文
  WARN，恢复后复位）。字段缺失/类型错按默认值（当前版本「未知」、上次检查「从未检查」、
  未知 `state` 显示未知状态文案、未知 `action` 不显示动作按钮）。`last_checked_at` 为
  Unix 秒（0/越界/非整数 = 从未检查），显示为本地时间 `YYYY-MM-DD HH:mm`；
  0..9999 年范围外的值不会交给 `localtime_s`。`message` 原样显示；`state == "error"`
  且 `message` 非空时用 `settings_ui.update_error`（「更新失败：%s」）包裹。
- **状态文案与按钮**：标题「软件更新」；显示当前版本、上次检查、状态/进度/错误。
  按钮用 `BeginDisabled` 在 `checking` / `downloading` / `installing` 时置灰：
  - 「检查更新」：发事件总线 `update.check`（空负载）；除忙碌外一直可用（包括 ready）。
  - `action == "download"`：另显示「下载更新」，发 `update.action`（空负载）；
  - `action == "install"`：另显示「重启并安装更新」，发 `update.action`（空负载）；
  - 未知或 `none`：不显示动作按钮。
  点击只发布事件，**不改本地状态、不做 pending 标记、不假定成功**；按钮禁用/文案随
  `auto_update` 随后发布的 `update_status_list` 快照及 `lists.changed` 更新。无事件总线/
  队列满时记中文 WARN 并返回，不崩、不影响其它配置编辑与「应用」事务。
- **刷新边界**：`lists.changed(update_status_list)` 只刷新更新状态区，不重建插件表/
  配置区、不丢未应用的本地编辑。`auto_update.main` 被禁用/卸载后列表清空，区块消失；
  重新启用后随新快照恢复。无 `auto_update` 的宿主/平台完全不显示该区块。

**通知插件 `notify.main` 的配置投影（动态开关）**：

- 静态 4 项（顺序固定）：`enabled`（总开关，BOOL，默认 1）、`sound`（提示音，BOOL，
  默认 1）、`capture_title`（截屏通知标题模板，STRING，默认空 = 内建多语言标题）、
  `capture_click_action`（点击成功的截屏通知行为，ENUM `click.open_image` /
  `click.open_folder`，默认 `click.open_image`）。存盘键前缀 `notify.main/`。
  **不再有旧键** `show_on_success` / `show_on_error` / `title` / `click_action` 与旧
  ENUM 值 `open_image` / `open_folder`（不迁移、返回负值）。
- 动态 BOOL 开关由 `notify.main` 在 `get_config_count/get_config_desc` 里实时投影：
  内建截屏类型 `capture.success` / `capture.failed`（默认 1，由 `capture.done` /
  `capture.failed` 使用），以及每个外部 `notify_type_list` 类型生成一个
  `<owner>/<id>`（默认取注册项 `default_enabled`，label/tooltip 原样取自注册项，
  设置页按 `display("notify.main", ...)` 解析）。`auto_update.main` 注册三个类型，
  因而设置页「通知」分区默认显示「截屏成功时提示 / 截屏失败时提示 / 发现更新 /
  更新已就绪 / 更新失败」等独立勾选项。
- 外部类型开关存盘键是 `notify.main/<owner>/<id>`；首次出现先读已存值，读不到才用
  `default_enabled`。贡献方被禁用/卸载后类型从 `config_list` 消失、旧 key 返回负值；
  开关状态按 `(owner,id)` 跨重建复用（快照不可变 + 共享 `atomic<bool>` 状态）。
  `notify_type_list` 描述符实际变化后 notify 发布空 `lists.update` 请求宿主重建
  `config_list`，设置页收到 `lists.changed(config_list)` 刷新配置分区（保留未应用编辑），
  无需重启宿主。
- 这些开关与普通配置项走同一套设置页「应用 / 取消 / 恢复默认」事务；应用时
  `lists.update` 写 `config_list`（owner=`notify.main`，id=`<owner>/<id>` 或
  `capture.success` 等），随后 `lists.commit` 落盘。即时生效的通知侧与设置页之间仍以
  `config_list` 快照为准。

**自动更新插件 `auto_update.main` 的设置项**（Windows 专用，设置页自动多出「自动更新」节）：

| 配置键 | 类型 | 默认 | 语义 |
| --- | --- | --- | --- |
| `auto_check` | BOOL | `1` | 启动 30 秒后自动检查一次，此后每 24 小时检查；关闭后仍可用托盘/设置页/CLI 手动检查 |
| `auto_download` | BOOL | `1` | 发现更高版本后自动下载、校验并解压暂存；关闭后停在 available，用户点「下载更新」 |
| `auto_install_on_exit` | BOOL | `0` | 暂存就绪时普通 `app.quit` 由助手在退出后应用（不自动重启）；默认关，安装需用户点「重启并安装更新」 |

设置页的「检查更新 / 下载更新 / 重启并安装更新」不写这些配置，只发 `update.check` /
`update.action`；更新源、下载、哈希、解压与安装事务由 `plugins/auto_update` 与独立
`PlugFoundryUpdater.exe` 负责（详见该插件 README 与 [`document/EVENT_BUS.md`](EVENT_BUS.md) §4）。

## 7. 刻意不做的事

| 不做 | 原因 |
| --- | --- |
| 单独的 reload 调用 / 消息 | 值已经通过 `lists.update` → `set_config` 推给插件；再加一层"请重读"只会多一种状态不同步 |
| begin/commit 事务 | `lists.commit` 只负责落盘；v1 用 `config.applied` 兜底批量通知，插件各自在 `set_config` 里做单值副作用 |
| 在设置页安装/删除插件 | 只管理**已安装**插件的启停；安装属于另一个层（安装器） |
| 多个设置窗口 | 单实例足够；多实例会带来"两处同时改同一项"的冲突 |
| 把 `output.*` 塞进宿主设置 | 保存/剪贴板逻辑在各自插件里（`plugins/image_saver` / `plugins/clipboard`），配置跟着插件自己走 |

## 8. 检查清单

- [ ] 新增配置项只改插件自己的 `kConfig[]`，`config_list` 自动多一条，没有改宿主代码？
- [ ] 运行期动态配置项（如 `hotkey.main` 按 `hotkey_list` 生成）在
      `get_config_count` / `get_config_desc` 里每次现算，没有在 create 时缓存死？
- [ ] 新增的是**纯订阅者 / 纯配置项插件**？→ 确认它在 metadata 里声明过、订阅在 `create`
      建立 / `destroy` 退订，并且没有为了拿 `post_to_plugin` 而假装 `shot.ui_provider`（§3.3）
- [ ] 配置值一律用字符串，没有跨边界传结构体/数字？
- [ ] 不认识的 key / 不认识的 kind 是安静跳过，而不是报错崩溃？
- [ ] 读写配置只走 `lists.update` / `lists.commit` / `lists.changed` / `config.applied`，
      没有同步写接口？
- [ ] 改了列表协议（`config_list` 字段、`lists.*` 负载）？→ 同步 `document/LISTS.md`
      登记表与 §3、`document/EVENT_BUS.md` §4、本文件、相关插件 `README.md`
- [ ] 给 `ShotConfigDesc::options` 新增了语义（如 `"hotkey"`）？→ 同步 `document/LISTS.md`
      §5.1 与本文件 §6 的控件映射表，以及提供方/消费方插件的 `README.md`
- [ ] 改了两个宿主服务之一？→ 同步 `include/plugin_api.h`、`document/ABI_POLICY.md`
      登记表与布局锚点、`SHOT_ABI_MINOR`、各插件 `metadata.json` 的 `abi.minor`
- [ ] 新增 ENUM 候选值的文案时，i18n key 就是候选值本身（插件负责命名空间），
      设置页只解析显示、存储原 key；插件同时兼容旧配置里的技术值？
- [ ] 涉及插件卸载？→ 插件 `deinit` 里停线程、退订总线、销毁窗口了吗？
- [ ] 改了启停/级联/入口兜底或 `plugins.changed` 语义？→ 同步本文件 §3.1–§3.2 与 README
