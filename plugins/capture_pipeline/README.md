# capture_pipeline —— 截图流水线插件

> 0.2.0 起，截图流水线从宿主搬到这个插件；宿主不再订阅 `capture.request`、不再有
> `Host::CapturePipeline`，`--capture` 等命令变成插件贡献的 CLI 别名。行为（事件负载、
> region 三态、队列上限、失败阶段）与旧宿主实现逐条一致，迁移只换了"能力从哪来"。

本插件是 **Generic 插件**（`metadata.interfaces` 为空，宿主按 `PluginType::Generic` 包装），
`metadata.role = "pipeline_host"`，`metadata.consumes` 声明它要借用的三类能力：

```json
"consumes": ["shot.screen_capture", "shot.image_processor", "shot.image_saver"]
```

## 1. 它做什么

```text
capture.request（事件；回调只拷贝负载 + 入队，非阻塞）
      │
      ▼
[有界队列，上限 4] ──► worker 线程（串行）：
      │                  broker 取第一个 shot.screen_capture → describe 后分配整屏 BGRA8
      │                  缓冲 → capture 写像素
      │                  → 按 region 裁剪（可选）
      │                  → broker 枚举全部 shot.image_processor，逐个 process（单个失败只 WARN）
      │                  → broker 取第一个 shot.image_saver → save 落盘
      ▼
capture.done {path,width,height,processors}
capture.failed {stage:"capture"|"save", reason:<当前界面语言>}
```

- 抓屏/处理/保存都通过宿主的通用能力代理 `shot.host.capabilities` 借到"能力表 + self"，
  插件之间不直接互调（见 `document/PIPELINE.md`）。
- 每次执行都重新 `count/get`，不缓存提供者指针：提供者可能被热启停，缓存会踩到已卸载的 DLL。
- `capture.done.path` 是保存插件写回的最终路径（绝对路径由保存插件决定）。

## 2. `capture.request` 负载三态（别改）

| 负载 | 语义 | 流水线行为 |
| --- | --- | --- |
| 空 / 非 `region` | 整屏采集 | 抓整屏、不裁剪 |
| `{"mode":"region","region":{x,y,width,height}}` | 区域截屏（物理虚拟桌面像素） | 抓整屏后按行裁剪；越界夹取，裁剪失败退回整屏 |
| `{"mode":"region"}`（无 region） | "请开始框选"的占位请求 | **直接忽略**：不抓、不存、不发任何 `capture.*` 事件（`region_selector` 消费） |

第三种必须忽略：以前回退成整屏采集时，用户每次区域截屏都会额外多存一张全屏图（用户可感知的 bug）。

## 3. 线程与队列

- `create` 里订阅 `capture.request`、加载语言表、贡献托盘/CLI 列表、起 worker 线程；
- 事件回调只把负载拷进 `std::string` 并 `push_back`，抓屏/编码都在 worker 上跑，不会卡住
  宿主 main 线程；
- 队列上限 **4**：worker 串行执行，一张 4K 图要几百毫秒，队列再长只会让用户觉得"点了很多次
  怎么现在才截"。满了打 WARN 丢弃本次请求；
- `destroy`：退订事件总线 → 置停止 → 丢弃未开始的排队请求 → `join` worker（正在跑的那张图
  会先走完）；之后才由插件释放实例。**截图进行中禁用/卸载插件不会崩**。

## 4. 依赖安全（为什么不用自己加锁）

本插件拿不到宿主的生命周期锁，提供者 DLL 的存活改由宿主的 `consumes` 语义保证：

1. 加载顺序：`metadata.interfaces` 含这些 id 的插件一定排在本插件之前加载；
2. 禁用级联（入口 → 阶段子插件）：用户禁用**本插件**（入口）时，设置页先弹确认框
   （「一并禁用」/「回退」）；确认后宿主先禁用本插件，再一并禁用它消费的阶段子插件
   （`screen_capture` / 图像处理器 / `image_saver`）——不会出现"流水线还在、提供者没了"
   的半坏状态。**反向不级联**：禁用这些子插件不被拒绝、也不会连累本插件，下次执行按
   既有路径报 `capture.failed`（`no_capture_plugin` / `no_saver_plugin` 等，软依赖）；
   `plugin.error.required_by` 不再产生。
3. 卸载顺序：`unloadAll` 先销毁消费者（本插件），再销毁提供者。

因此 worker 借到的 `self/table` 在本次流水线执行期间是有效的；本插件不做额外加锁。

## 5. 失败原因（capture.failed.reason）

文案由插件自己的语言表提供（zh-CN / en-US，key 延续旧宿主的 `capture.error.*` 命名）：

| stage | key | 触发条件 |
| --- | --- | --- |
| capture | `capture.error.capabilities_unavailable` | 宿主没有 `shot.host.capabilities`（旧宿主），无法借能力 |
| capture | `capture.error.no_capture_plugin` | 没有可用的 `shot.screen_capture` 提供者 |
| capture | `capture.error.describe_failed` | `describe` 返回非 0 |
| capture | `capture.error.invalid_size` | `describe` 报的宽高 <= 0 |
| capture | `capture.error.unsupported_pixel_format` | 不是 `SHOT_PIXEL_FORMAT_BGRA8` |
| capture | `capture.error.too_large` | 单张图超过 1 GiB |
| capture | `capture.error.capture_failed` | `capture` 返回非 0 |
| save | `capture.error.no_saver_plugin` | 没有可用的 `shot.image_saver` 提供者 |
| save | `capture.error.save_failed` | `save` 返回非 0 |

日志固定中文（e2e 按中文日志断言），前缀统一 `[capture.pipeline]`；`capture.failed.reason`
随当前界面语言走。

## 6. 对外贡献的数据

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

## 7. 构建与自检

```bash
# 宿主仓库内（根 CMakeLists 自动收编 plugins/*）
bash tools/verify/build.sh --target capture_pipeline

# 离线插件自检（隔离数据目录，不碰用户配置）
build/Windows/bin/Plugin-shot.exe --test-plugin build/Windows/bin/plugins/capture_pipeline.dll \
    --json-out report.json
```

跨平台：只用标准库 + `plugin_api.h` + `shot_plugin_helpers.h` + nlohmann-json，Windows /
Linux 都能编译；不含任何平台 API。

## 8. 刻意不做的事

- **不读宿主配置、不写宿主配置**：保存目录/格式仍归保存插件的配置项所有，本插件只传 NULL。
- **不提供配置项**：行为参数（队列上限、内存上限、超时）都是旧实现里验证过的常量，没有用户
  可调项；要给用户开关请在新插件里做。
- **不依赖 UI / 不直接调用其它插件**：入口只有事件，能力只经 broker。
- **不缓存提供者表**：见 §1 最后一条。
- **不做同步等待接口**：旧宿主的 `captureOnce()` 是给宿主 `--capture` 用的；0.2.0 的一次性
  CLI 走"发事件 + 等 `capture.done`"，不需要这个入口。

## 9. 检查清单

- [ ] `metadata.json` 的 `id` / `role` / `consumes` / `requires` 与实际行为一致
- [ ] `create` 里订阅、`destroy` 里退订 + join（热卸载不崩）
- [ ] 三态负载语义没变，`capture.done/failed` 字段没变
- [ ] 日志前缀 `[capture.pipeline]`、失败原因走插件语言表
- [ ] 托盘/CLI 数据贡献的 owner 与插件 id 一致
