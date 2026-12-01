# Plugin-shot 0.2.0 流水线重构：实现规格（Lead 冻结）

> 本轮把截图流水线从宿主搬成插件；宿主只保留通用能力代理（broker）。之后新增流
> 水线（录屏/连拍/OCR）只需插件 + 自己的 SDK，宿主不再改。
> 目标：宿主 `src/`、`include/`（`plugin_api` 契约头除外）里不再有截图编排代码。

## 0. 版本与兼容

- 项目版本 0.1.0 → **0.2.0**（Lead 在集成阶段改 CMakeLists，子代理不要改版本号）。
- ABI：`SHOT_ABI_MAJOR=2` 不变，`SHOT_ABI_MINOR` **0 → 1**（append-only）。
- 旧 2.0 插件二进制仍可加载（major 相同；minor 偏大宿主只 INFO）。
- 破坏性变更：移除 `--capture` 的宿主实现（改为插件贡献的别名）；宿主不再内置流水线。

## 1. 新宿主服务：`shot.host.capabilities`

`include/plugin_api/interfaces.h` 追加：

```c
#define SHOT_HOST_IFACE_CAPABILITIES "shot.host.capabilities"
```

`include/plugin_api/host_services.h` 末尾追加（C 结构体，POD，`struct_size` 先行）：

```c
/* 一个"借来的能力"：函数表 + 调用它必须传的 self（provider 的实例指针）。 */
typedef struct ShotHostCapabilityV1 {
    uint32_t struct_size;   /* = 32；调用方填 sizeof */
    uint32_t version;       /* = 1 */
    void* self;             /* 传给能力函数表第一个参数（provider 的实例指针） */
    const void* table;      /* provider query_interface(iface_id, min_version) 返回的表（非 NULL） */
    const char* owner;      /* 插件 id；有效期到下一次 broker 调用，调用方立即拷走 */
} ShotHostCapabilityV1;

typedef struct ShotHostCapabilitiesV1 {
    uint32_t struct_size;   /* = 24 */
    uint32_t version;       /* = 1 */
    /* 某接口当前有几个"已加载且真实实现了该接口"的提供者；按宿主加载顺序。
       任意线程可调。min_version 传 1 表示请求 V1 表。 */
    uint32_t (*count)(void* ctx, const char* iface_id, uint32_t min_version);
    /* 取第 index 个提供者：成功 0；越界/无提供者/参数非法返回负数；out->struct_size 太短返回 1。
       out->self 必须原样作为能力函数表第一个参数；out->owner 立即拷贝。
       任意线程可调。 */
    int32_t (*get)(void* ctx, const char* iface_id, uint32_t min_version, uint32_t index,
                   ShotHostCapabilityV1* out);
} ShotHostCapabilitiesV1;
```

- 宿主实现放在新 `Host::HostCapabilityBroker`（`include/hostCapabilityBroker.h` +
  `src/hostCapabilityBroker.cpp`），由 `HostRuntime` 持有；构造时登记静态服务、绑定
  `Plugin::PluginManager*`；`HostServices::hostQueryInterface` 路由该服务。
- 枚举用 `PluginManager::getAllInstances()`（加载顺序），对每个实例调
  `PluginBase::queryInterface(iface, min_version)`，非 NULL 即提供者；宿主**不解释**
  表内容。
- 不做调用方身份校验（同进程插件本就可做任何事；元数据 `consumes` 是声明与展示）。
- `abi_layout.h` 追加两个结构体的 sizeof/offset 断言：`ShotHostCapabilityV1` 32 / self@8 / table@16 / owner@24；`ShotHostCapabilitiesV1` 24 / count@8 / get@16。
- `document/ABI_POLICY.md` §6 登记服务 id（由子代理 A 改）。

## 2. 元数据扩展（schema 1，可选字段，不破坏旧 metadata）

`plugins[].role`：可选字符串。已知值 `pipeline_host`（声明“我会代理消费其它插件能力”）。
`plugins[].consumes`：可选字符串数组，元素是接口 id（`shot.*` 或第三方前缀）。

语义（宿主实现）：
1. **加载顺序**：若插件 A 的 `consumes` 包含接口 I，则所有 metadata `interfaces`
   包含 I 的插件必须排在 A 之前（拓扑边 provider→consumer；多个提供者全部加边）。
2. **禁用保护**：当一个已加载插件的 `interfaces` 中任一 id 出现在另一个已加载插件的
   `consumes` 里时，禁止禁用前者（复用 `plugin.error.required_by`）；级联启用不受影响。
3. **卸载顺序**：`PluginManager::unloadAll()` 的实例销毁改为**逆加载顺序**（消费者先死，
   提供者后死）；UI 的 `host.shutdown`/`deinit` 通知保持现有顺序。
4. **展示**：`plugin_list` 条目追加 `"role"`（空串=无）与 `"consumes"`（数组）字段。

校验（`cmake/ValidatePluginMeta.cmake`）：
- `interfaces`：`shot.*` 必须真实存在；其它前缀只校验 `^[A-Za-z0-9_-]+(\.[A-Za-z0-9_-]+)+$`
  且不能以 `shot.` 开头；
- `consumes`：同样的 id 规则；
- `role`：`^[a-z][a-z0-9_.-]*$`（空/缺省合法）。

## 3. 通用 CLI（宿主，零截图知识）

宿主原生选项：

```
--help / -h
--settings                       打开设置页后常驻（保留）
--quit                           发布 app.quit 后正常退出
--publish <topic> [--data <json>] [--expect <topic[,topic]>]
            [--fail <topic[,topic]>] [--timeout-ms N]
--test-plugin <dll> ...          （保留）
--<alias>                        插件贡献的别名（见 cli_command_list）
```

`--publish` 语义：init 宿主 → 订阅 expect/fail 主题 → publish → 主循环
`dispatchEvents + tick + waitForActivity` → 任一 expect 命中即打印该事件 payload（原样
JSON，一行）并 exit 0；fail 命中 exit 1；超时 exit 1；参数/未知别名 exit 2。
默认超时 60000ms。不进入常驻。

**别名机制（宿主零截图知识的关键）**：新增插件贡献列表 `cli_command_list`
（登记进 `document/LISTS.md` §5.7；宿主只读快照，不硬编码任何 topic）：

```json
{"list":"cli_command_list","owner":"capture.pipeline","items":[
  {"id":"capture","event":"capture.request","data":"",
   "expect":["capture.done"],"fail":["capture.failed"],"timeout_ms":60000},
  {"id":"capture-region","event":"capture.request","data":"{\"mode\":\"region\"}",
   "expect":["capture.done"],"fail":["capture.failed"],"timeout_ms":120000}
]}
```

宿主遇到未知 `--<name>`：init 宿主 → 读 `cli_command_list` 快照找 `item.id == name`
→ 按 item 的 event/data/expect/fail/timeout_ms 执行；找不到则报错 exit 2。
`--settings`/`--quit`/`--publish` 不走别名表。

**插件需要贡献的别名**（验收清单）：
- `capture.pipeline`：`capture`（整屏）、`capture-region`、`region`、`window`
  （后三个都发 `capture.request` + `{"mode":"region"}`；窗口截图靠 region_selector 悬停吸附）；
- `long_capture`：`long-capture`（发 `long_capture.start`，expect capture.done，
  fail capture.failed，timeout_ms 300000）。

## 4. 第一方插件 `plugins/capture_pipeline/`

- id `capture.pipeline`，`role: "pipeline_host"`，
  `consumes: ["shot.screen_capture","shot.image_processor","shot.image_saver"]`，
  `interfaces: []`（Generic 加载；必须带 metadata），`abi.minor=1`，`requires:["core>=0.2.0"]`。
- 从 `src/capturePipeline.cpp` + `include/capturePipeline.h`（768 行）移植全部行为：
  - 订阅 `capture.request`（回调只入队）；自建 worker 线程；队列上限 4，满则 WARN 丢弃；
  - `capture.request` 三态：空/非 region=整屏；合法 region=抓整屏后裁剪；`{"mode":"region"}`
    无 region=占位请求，直接忽略（不抓、不存、不发事件）；
  - 采集：broker `get("shot.screen_capture",1,0)`；`describe` 后分配整屏缓冲；
    `capture` 写入；失败按旧语义发 `capture.failed {stage:"capture", reason:<本地化文案>}`；
  - 处理：broker 枚举全部 `shot.image_processor`（加载顺序），逐个 `process`；单个失败 WARN 继续；
  - 保存：broker `get("shot.image_saver",1,0)`；`save` 落盘；失败发
    `capture.failed {stage:"save", reason:...}`；
  - 成功发 `capture.done {path,width,height,processors}`（字段与旧契约完全一致）；
  - 日志前缀 `[capture.pipeline]`；i18n：插件名/描述、托盘文案、失败原因（zh-CN/en-US）。
- 托盘命令：贡献 `tray_command_list` 两条（顺序 10/20）：截屏（`capture.request`）、
  区域截屏（`capture.request` + `{"mode":"region"}`）；label 用自己 i18n 的 key。
- `cli_command_list` 别名贡献见 §3。
- `destroy`：退订事件总线 → 置停止 → 排空/丢弃队列 → join worker。
- 不读配置、不写宿主配置；不依赖 UI。
- 跨平台：只用 `plugin_api.h` + `shot_plugin_helpers.h` + 标准库（Windows/Linux 都要编过）。
- 旧的文件删除由子代理 C 在插件移植完成后做；B 负责先读旧实现。

## 5. 宿主剥离清单（子代理 C）

- 删 `include/capturePipeline.h`、`src/capturePipeline.cpp`。
- `HostRuntime`：删 `CapturePipeline` 成员/构造/`start`/`stop`/`capturePipeline()` 访问器；
  dtor 顺序改为 broker.unbind → 列表/注册表 unbind → 退订 → `manager.unloadAll()`。
- `src/main.cpp`：删 `--capture` 实现；实现 §3 的通用 CLI/别名；`--settings/--quit/--help`
  保留；用法文本更新。
- `src/pluginTest*.cpp`：去掉 `--capture` 相关互斥/提示；依赖拷贝同时解析 `requires` 与
  `consumes`（把 consumes 提供者 DLL 一并拷进隔离目录，便于自检 capture_pipeline）。
- `src/hostI18nText.cpp`：删除只被旧流水线使用的 `capture.error.*` 文案（插件已自带）；
  核心托盘预置的截图/区域项已由子代理 A 移除，检查剩余引用。
- 确保宿主 `src/`（不含 `plugin_api` 契约头）`git grep -i "capturePipeline|--capture"` 为空
  （`--capture` 字样只允许出现在文档/CLI 别名表/插件里）。

## 6. 文档/脚本/技能（子代理 D）

- `document/CAPTURE.md` 重写：流水线现在是 `plugins/capture_pipeline`，宿主不再订阅；
  保留事件负载/阶段/队列/线程/失败语义、region 三态、`--publish` 示例、`--capture` 别名说明。
- 新增 `document/PIPELINE.md`：broker API、`role/consumes`、第三方接口命名空间、
  "零宿主改动加一条新流水线"的步骤（录屏示例伪代码）、权限/信任说明。
- `document/LISTS.md`：登记 `cli_command_list` schema 与示例。
- `document/METADATA.md`：role/consumes。
- `document/EVENT_BUS.md`：capture.* 主题的所有者说明（事件负载不变）。
- `document/PLATFORMS.md`、`README.md`、`README.en.md`、`AGENTS.md`、`CHANGELOG.md`（0.2.0
  Breaking：宿主移除内置流水线、`--capture` 变为插件别名、ABI 2.1）。
- `tools/verify/*.ps1` 与 `tools/verify/README.md`：所有 `--capture` 调用改为新 CLI
  （`--capture` 别名仍可用，但脚本优先 `--publish/--expect/--fail` 或别名并验证）；
  `smoke_capture.ps1` 解析 stdout JSON 取 path/宽高；`smoke_cursor_capture.ps1`、
  `e2e_clipboard.ps1`、`e2e_hotkey_capture.ps1`、`smoke_region_window.ps1` 同步。
- `skills/plugin-shot-dev/**` 与 `dsh-plugin-shot-dev/skills/plugin-shot-dev/**`（两份同步）
  里 `--capture` 相关命令改新 CLI；新增一句 pipeline SDK 指引。
- `tools/package/README.md`、`STYLE.md` 等零散 `--capture` 引用清理。

## 7. Pipeline SDK 包（子代理 E）

- 新增 `tools/plugin_sdk/pipeline/`：
  - `README.md`（pipeline SDK 说明：broker、role/consumes、和 core SDK 的关系）；
  - `templates/pipeline_host/`：可离线编译的最小 pipeline 插件模板
    （CMakeLists + metadata.json + include/ + src/plugin_entry.cpp + src/pipeline_host.cpp/h
    + README.md），演示：订阅自定义事件、broker 取表、worker 线程、发布结果事件；
    metadata 示例 `role:"pipeline_host"`、`consumes:[...]`、`interfaces:[]`。
- `cmake/export_sdk.cmake`：把 `tools/plugin_sdk/pipeline/` 导出到 `sdk/pipeline/`；
  `sdk/docs/` 追加 `PIPELINE.md`；manifest 记录 pipeline 支持。
- `cmake/package_sdk.cmake`：新增第三个 zip
  `plugin-shot-pipeline-sdk-<ver>-win64.zip`（叠加包，解压后把 `pipeline/` 放进核心 SDK 根，
  与 opencv 叠加包同风格）+ `.sha256`；门禁：`pipeline/templates/pipeline_host` 存在。
- `document/README_SDK.md`：新增 pipeline SDK 章节（获取/解压/模板构建/写新流水线）；
  `document/SDK_DOCS.md` 映射表补 pipeline 行；`tools/plugin_sdk/README.md` 总览更新。
- 模板必须用**核心 SDK**离线编译通过（无 vcpkg；`-DSHOT_SDK_ROOT`）。
- CI workflow 的 Windows dist artifact 已经 `dist/*.zip` 全量上传，无需改动；
  确认新 zip 会被带上。

## 8. 不变量（所有子代理必须遵守）

- ABI 只追加：不改已有结构体字段/顺序/类型/语义；只允许新增服务/结构体/可选元数据字段。
- `capture.request/done/failed` 负载 schema 与 `stage` 字符串保持与旧实现一致。
- 插件不直接调用其它插件（只能通过 broker）；跨线程只走事件总线。
- 中文注释解释“为什么”；STYLE.md（4 空格、K&R、`if (`、≤120 列、UTF-8+LF、Doxygen、
  成员函数在 .h 声明、.cpp 按职责拆分）。
- 不执行 git 写操作；不跑宿主 e2e（Lead 统一串行跑）；构建一律
  `bash tools/verify/build.sh`（带构建锁，超时给 600000ms）。
- 不自行改版本号、不改 `build_number.txt`、不改 `plugins/` 之外别人的作用域。

## 9. 验收（Lead 集成）

1. Win Debug/Release、WSL Ubuntu 24.04 构建 exit 0。
2. `--publish capture.request --expect capture.done --fail capture.failed` 落盘尺寸正确；
   `--capture`/`--capture-region`/`--window`/`--long-capture` 别名可用。
3. 剪贴板/通知/热键/托盘/设置页 e2e；`capture.pipeline` 在插件页可见、可禁用；
   禁用 `screen_capture` 被拒绝（consumes 保护）；禁用 `capture.pipeline` 后截图不可用。
4. 截图进行中退出/禁用/卸载不崩。
5. `--test-plugin` 对 capture_pipeline 与旧 2.0 插件 DLL 通过。
6. 宿主零截图证据：`git grep` 宿主 `src/`（`plugin_api` 除外）无流水线/capture CLI 实现。
7. SDK 三个包（core/opencv/pipeline）离线编译/解压验证；CI 全绿 + 4 个 artifact。
8. 版本 0.2.0；打 `v0.2.0` Release（v0.1.0 保留）。
