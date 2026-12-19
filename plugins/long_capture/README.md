# long_capture —— 手动滚动长截图（Windows P1）

用户先从托盘/热键触发，在 `region_selector` 覆盖层里点选目标窗口或拖出区域；插件用
**自带的 GDI 采集层**按目标区域连续抓帧、在线拼接，HUD 实时显示缩略图与「保存」
「取消」按钮；Enter 保存 / Esc 取消。最终保存交给统一截图流水线 `shot.image_pipeline`
的公共末端：由流水线执行全部 `image_processor`、调用首个 `image_saver` 落盘，并发布
**唯一一条** `capture.done`（失败为 `capture.failed`）；long_capture 自己不再编码文件、
不再解析保存目录，也不再发布 `capture.*` 事件。

> **平台**：仅 Windows。GDI 采集、GDI HUD、`RegisterHotKey` / 低级键盘钩子都是
> Win32 实现；`CMakeLists.txt` 在非 Windows 上 `SHOT_PLUGIN_SKIPPED` 并 `return()`，
> 不产出伪实现。核心算法（画布 / 位移估计）保持平台无关。

## 1. 触发方式

| 方式 | 说明 |
| --- | --- |
| 托盘菜单 | `long.capture`（label key `capture.long`，event `long_capture.start`，order 5） |
| 全局热键 | 插件在 create 时向 `hotkey_list` 贡献 `start`（默认 `Ctrl+Alt+L`，event `long_capture.start`）；注册/改键/停用由 hotkey 插件统一管理 |

一次只能有一个会话；会话期间再次触发会被忽略。

## 2. 一次会话做什么

1. 发布 `region.select.request`，负载 `{"purpose":"long_capture"}`，等 `region_selector`
   进入选择模式。用户点选窗口（悬停吸附）或拖出区域后，收到 `region.selected`：
   `{"purpose":"long_capture","region":{x,y,width,height}}`（物理虚拟桌面像素）。
   60 秒没选、用户 Esc/右键（`cancelled:true`）或宿主退出都会回到空闲并提示。
2. 把 region 加回虚拟桌面原点，得到绝对屏幕坐标的目标内容区。**先读取并解析一次**
   宿主配置 `core/theme_color`（`#RRGGBB`，`#` 可省略；缺失/非法时回退 `#4C9AFF`，
   与 `region_selector` 同一解析规则），同一个 0xRRGGBB 同时用于：
   - 选区外框：在内容区**外侧**画一圈 2px 的主题色边框，不占内容区、不参与抓取，
     抓帧结束时立即销毁，让用户看清"正在截哪一块"；
   - HUD 主强调元素：缩略图边框与「保存」按钮底色；「保存」按钮文字按背景相对亮度
     选黑/白（`#34C759` / `#FF9F0A` 等亮色用黑字），避免亮色主题上白字看不清。
   每个会话只读、只解析这一次，外框、缩略图边框、保存按钮三处同色；HUD 的取消按钮
   （固定深灰底白字）、告警与状态文字、背景与面板保持现有的固定中性/语义色，不跟随
   主题色。同时在内容区外摆 HUD（右 → 左 → 下 → 上，与内容区留 12px、完全落在
   工作区内）；四周都放不下就不建窗口，降级为托盘气泡提示。
3. 注册会话按键 Enter / Esc（失败退回 `WH_KEYBOARD_LL`），开始循环：
   - `ScreenGrabber` 用 `GetDC(NULL)` + `BitBlt` 直接抓目标区域，BGRA → RGBA 进内存；
   - **每帧只留在内存**：不落盘、不发 `capture.request`，也不发任何 `capture.*` 事件；
   - 交给 `ScrollStitcher` 做位移估计（算法由配置项 `algorithm` 选择，默认
     `algorithm.correlate`；三种算法的取舍见 §3.1），正位移追加、负位移前插；
   - 相邻两帧至少间隔 60ms；HUD 以 5Hz 刷新缩略图与状态行（缩略图由自带采集的帧
     拼出的画布生成）。
4. Enter / HUD「保存」：把最终画布（内部 RGBA8 转成契约要求的 BGRA8 `ShotImage`）提交给
   `shot.image_pipeline`（`options_json` 传 `nullptr` = 默认选项）；统一流水线依次执行全部
   `image_processor`、调用首个 `image_saver` 落盘，然后由流水线发布**唯一一条**
   `capture.done`（失败发布 `capture.failed`）。成功后 HUD 显示「已保存：路径」2 秒后关闭，
   路径取 `finalize` 写回的最终文件路径（用于 HUD / 日志 / 托盘提示）。
5. Esc / HUD「取消」：丢弃画布，不调用流水线、不落盘、不发事件。

拼接规则：三种算法都输出 0..1 的匹配分数，`< 0.90`、参与打分的重叠行不足 64 行，
或重叠不足视口高度 30% 记为缺口（不硬拼）；完全相同的帧按重复丢弃；画布达到
`max_height` 后停止追加/前插，但保留 HUD 等用户保存或取消。固定条（标题栏/状态栏）
在第一次出现非零位移时锁定并裁掉，之后不再重新判定。

**回滚恢复**：快速滚动（触控板惯性）时相邻两帧重叠不足 30% 会记缺口，此时基准
坐标只能按"接在画布末尾"估一个值。拼接器会把缺口前那一帧（行哈希 + 当时的内容
坐标 + 固定条）留作一份**备用基准**；有效期内每一帧都会再和它比一次，若分数
≥ 0.90 且信息行足够，就采纳 `altRefTop + delta`，本帧按"回到已知内容"处理
（画布只在超出已有范围时追加/前插，不重复贴），日志会记一行
`已通过备用基准恢复坐标：refTop=...`。备用基准最多保留 8 秒 / 300 帧，超时丢弃；
出现坐标可信的新缺口时会替换它，避免把缺口猜出来的坐标当成回滚锚点。
恢复时会把画布**截断回缺口前的可信高度**：缺口期间按"接在末尾"追加的行位置不可信，
先丢掉；用户重新滚下来时会按真实坐标重新追加，效果就是"回滚后把缺掉的内容重新填上"。
注意这不会凭空补出缺口内容——没拍到的像素仍然缺失，只是不再把错位的行留在图里。

## 3. 配置

| key | 类型 | 默认 | 说明 |
| --- | --- | --- | --- |
| `algorithm` | ENUM | `algorithm.correlate` | 位移估计算法：`algorithm.hash` / `algorithm.correlate` / `algorithm.phase`（见 §3.1）。候选值本身就是文案 key；只接受带命名空间的现行值，以及预留的 `auto` / `algorithm.auto`（不是设置页候选，见 §3.1） |
| `max_height` | INT | `30000` | 长图高度上限（像素，范围 1000~120000）；达到后停止拼接，仍需手动保存。画布内存约 宽×高×4 字节：30000 高、1020 宽约 122MB，120000 约 490MB |

### 3.1 如何选算法

| 算法 | 判据 | 适用场景 | 代价 |
| --- | --- | --- | --- |
| `hash` | 逐行 64 位哈希，按"信息行相等比例"打分 | 旧版基线；普通文本/代码页面，逐像素稳定、滚动步长小 | `O(H²)` 次行比较（800 行视口约 50 万次） |
| `correlate` | 每帧 64 列块均值矩阵，重叠区 2D 归一化互相关；粗搜（步长 4）+ 候选 ±4 精搜 | **默认**；代码编辑器、网页、聊天记录这类有相似行/重复块的页面 | 粗搜 `O((H/4)·(H/4)·64)` + 精搜 `O(候选数·9·H·64)`（普通内容约 3M 次乘加，重复内容最多 24 个候选） |
| `phase` | 逐行全宽平均亮度做 1D FFT，互功率谱逆变换取整数峰 | 大面积纯文本、行距稳定、对比度会变（滚动时反光/压缩差异） | `O(N log N)`，800 行视口 N≈2048 |

- **默认 `correlate`**：真实编辑器里重复行、相同代码块很常见，逐行哈希会把"差几行
  的相似行"判成精确相等，选错位移后拼出成段重复；块均值 NCC 要求整块灰度结构对
  齐，抗相似行能力最好。
- **换成 `hash`**：内容逐像素稳定、几乎没有相似行（纯图片、设计稿），或想回到旧版
  行为时；实现最简单，但最容易被重复内容带偏。
- **换成 `phase`**：长文本页（行结构强、横向内容不重要）或采集画质有轻微抖动时；
  只保留逐行亮度，代价最低，但对"整页均匀"的内容（大片纯色）没有信息可用，对重复
  内容也最容易选到周期别名。
- **周期性内容**（每 33 行重复的图案等）在数学上无法仅凭两帧唯一确定位移：三个
  算法都可能选中"周期别名"并给出高分。实测三种失败方式不同：`hash` 倾向选更大的
  |位移| 别名，`correlate`/`phase` 倾向选更小的别名；画面信息不足时也可能记缺口。
  缓解办法是让目标窗口里出现可见的、非周期内容（行号、滚动条位置、图片）。
- 配置值 `auto` / `algorithm.auto` 是多算法融合的预留值：当前只被解析并回落到
  `correlate`，**不在设置页候选里**；融合逻辑留待后续。

> **实验特性**：本插件在新配置下默认禁用（宿主在 `plugins.disabled` 缺失时的默认列表含
> `long_capture.main`）；在设置页勾选启用并重启宿主后，托盘命令与热键才会出现。

触发热键不再是本插件的配置项：`hotkey_list` 贡献里的 `combo` 只是默认值，用户改键后
由 hotkey 插件持久化（`hotkey.main/...`），本插件不读写、也不注册长期热键。

保存相关的配置不在本插件：保存目录、格式、质量、文件名模板完全由 `image_saver` 插件的
配置决定（见 §6），本插件只声明消费 `shot.image_pipeline`、自身不提供该能力；最终保存
依赖 `capture.pipeline` 插件。

## 4. HUD

- 无边框置顶工具窗：`WS_POPUP` + `WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE`；
  点击按钮不抢焦点，目标窗口保持前台，用户可以继续滚动。
- 自绘：标题、缩略图（`StretchBlt` + `HALFTONE`）、状态行/告警行、「保存」「取消」。
- 配色：主强调元素跟随宿主 `core/theme_color`——缩略图边框与「保存」按钮底色都用
  **会话开始时解析一次**的主题色（缺失/非法回退 `#4C9AFF`，与选区外框同一个
  0xRRGGBB）；「保存」按钮文字按背景 WCAG 相对亮度选黑/白，亮色主题（如 `#34C759`、
  `#FF9F0A`）用黑字。取消按钮保持固定深灰底白字，告警行、状态文字、背景与面板色
  是固定中性/语义色，不随主题色变化。
- 拖动：背景区域按下后手动搬窗口；每一步都钳制在内容区外且完全落在工作区内。
- 选择结果只有区域、没有窗口句柄，所以 HUD 的滚轮转发自动跳过（`targetHwnd = 0`）；
  HUD 本来就在内容区外，用户滚动时鼠标应在内容上。
- 内容区四周都放不下时不建 HUD，只用托盘气泡提示「滚动内容，Enter 保存 / Esc 取消」。

## 5. 会话按键

- 会话期间 `RegisterHotKey(NULL, id, 0, VK_RETURN / VK_ESCAPE)`；会话结束立即注销。
- 任一注册失败则整体退回 `WH_KEYBOARD_LL`（同样只在会话期间安装，回调只置原子标志）。
- **已知代价**：会话期间 Enter 被全局吃掉，任何程序里的 Enter 都不会再到达它们自己。
  这是「Enter 保存」这个交互的必然代价；想避免只能改用带修饰键的组合。

## 6. 保存位置与事件

- **保存完全交给统一流水线**：long_capture 在会话线程上把最终画布（内部是 RGBA8）转换成
  连续的 BGRA8 `ShotImage`（`pixel_format=SHOT_PIXEL_FORMAT_BGRA8`、`stride=width*4`、
  `channels=4`），再通过 `shot.host.capabilities` 能力代理实时取第一个可用的
  `shot.image_pipeline` 提供者（每次保存重新枚举，不缓存表/`self`），调用
  `finalize(self, &image, nullptr, pathBuffer, sizeof(pathBuffer), &processors)`。
  `options_json` 传 `nullptr` 表示**默认选项：运行全部 `image_processor`**（不跳过）。
  `finalize` 期间 `ShotImage.data` 保持有效，返回后 long_capture 不再使用流水线持有的
  任何指针，也不再发布事件。`options_json` 只在调用期间借用，流水线入队前解析完毕，
  long_capture 无需在返回后保留任何选项字符串；将来可按长截图来源选择传 JSON 选项
  （如 `{"skip_processors":true}`），当前一律保持默认、不跳过处理器。
- **保存目录、格式、质量、文件名模板全部由 `image_saver` 插件配置决定**：调用
  `finalize` 时目录/文件名传 `NULL`，不传 `shot_long_*` 文件名、不固定 PNG、不假设扩展名。
  以仓库自带的 `image_saver.main` 为例，可在设置页配置 `directory`（空 = 系统图片目录）、
  `format`（`format.png` / `format.jpeg`）、`quality`（JPEG 1–100）、`filename`（模板，
  如 `shot_%Y%m%d_%H%M%S`），详见 `plugins/image_saver/README.md`。成功路径取
  `finalize` 写回的 `path`，仅用于 HUD「已保存：路径」、日志与托盘提示。
- **事件由流水线发布**：保存成功后由流水线发布唯一一条 `capture.done`（long_capture
  自己不发布任何 `capture.*` 事件）：

```json
{"path":"<image_saver 写回的最终路径>",
 "width":1920,"height":8400,"processors":2}
```

  - `processors` 是流水线实际成功执行的处理器个数（失败/跳过的处理器不计入；由
    `finalize` 写回，long_capture 只记日志）。long_capture 传 `nullptr` 选项，因此默认
    路径会运行全部处理器；若将来按来源传 `{"skip_processors":true}`，这里会是 `0`。
  - `width` / `height` 是流水线处理并实际保存的图像尺寸；long_capture 日志里的画布
    尺寸是提交给流水线时的尺寸。
- **失败与取消**：
  - 依赖 `capture.pipeline` 提供的 `shot.image_pipeline`。`capture.pipeline` 未加载、
    被禁用，或宿主没有能力代理 / 没有可用的提供者（含函数表缺 `finalize`）时，保存报
    「截图流水线不可用，无法保存长图」（英文界面显示对应译文），画布直接丢弃，**不会
    回退到自己写文件**；日志 WARN 记录原因。
  - `finalize` 返回 `1`（参数非法）显示「长图参数无效，保存失败」；返回 `2`（流水线
    不可用/已停止/排队取消）显示「截图流水线不可用，无法保存长图」；返回 `3`（保存阶段
    失败，流水线已发布 `capture.failed`）或其他非 0 值显示「保存失败（详见日志）」。
    long_capture 记录 WARN（含返回码与提供者），不重复发布事件；失败提示期间 HUD 显示
    「保存失败：原因」约 2.5 秒，HUD 不可用时退化为托盘气泡。
  - 用户按 Esc / 点「取消」或宿主退出：丢弃画布，不调用流水线、不落盘、不发布事件；
    HUD 显示「已取消」。会话内抓帧连续失败、目标宽度变化等中止：同样丢弃画布、不调用
    流水线、不落盘、不发事件，HUD/托盘显示原因。保存成功后若在提示展示期间取消，仅提前
    关闭提示，已落盘的文件保留。

## 7. 选择握手（与 region_selector）

| 主题 | 方向 | 负载 |
| --- | --- | --- |
| `region.select.request` | long_capture → region_selector | `{"purpose":"long_capture"}` |
| `region.selected` | region_selector → long_capture | `{"purpose":"long_capture","region":{x,y,width,height}}` |
| `region.selected` | region_selector → long_capture | `{"purpose":"long_capture","cancelled":true}` |

`purpose` 不匹配的 `region.selected` 安静忽略（共享总线上可能有别的消费者）。由
`capture.request` 触发的普通区域截屏完全不受影响，仍然走 `capture.pipeline` 流水线并
发布 `capture.done`。

## 8. 已知问题 / 取舍

1. **Enter 抢占**：见 §5。
2. **非 Windows 未实现**：CMake 直接跳过；`metadata.json` 仍保留，便于将来补平台实现。
3. **HUD 不显示**：内容区四周放不下时降级为托盘气泡；explorer 未运行时气泡也可能失败，
   只能看日志。
4. **高度上限**：达到 `max_height` 后停止拼接，但不会自动保存，仍等用户按 Enter / 点保存。
5. **会话期间目标区域不要移动/缩放**：宽度变化会中止会话；位置变化不会被检测到，
   后续帧仍按开始时的 region 抓取，可能拼进错误内容。
6. **目标区域被别的窗口遮挡时**：GDI BitBlt 抓的是屏幕像素，遮挡物会被一起截进去；
   长截图期间请让目标窗口保持在最前面。
7. **选择超时后覆盖层不会自动关闭**：60 秒超时本插件回到空闲，但 region_selector 的
   覆盖层仍等用户 Esc/右键；用户取消后不会再启动会话。
8. **周期性/重复内容**：每 33 行重复的图案这类内容仅凭两帧无法唯一确定位移，三个
   算法都可能选中周期别名（§3.1 最后一节）。日志里每帧都带 `alg=<算法名>` 和分数，
   会话开始时也会记录本次选中的算法，可据此判断是哪种判据出的问题。
9. **依赖统一截图流水线**：最终保存依赖 `shot.image_pipeline`（当前由 `capture.pipeline`
   提供）。`capture.pipeline` 缺失、被禁用或没有可用提供者时，保存会报错并丢弃画布，
   **不会回退到自己编码/写文件**；启用/恢复该插件后再次保存即可。普通截图与长截图共用
   同一个流水线末端：在 `capture.pipeline` 里启用的 `image_processor` 会同样作用于长图，
   `image_saver` 的目录/格式/质量/文件名配置也同时决定普通截图与长图的落盘结果。
   long_capture 调用 `finalize` 时 `options_json` 固定传 `nullptr`（默认选项），因此
   长图仍会经过全部已启用的 `image_processor`；将来若按来源传入
   `{"skip_processors":true}` 才会跳过处理器，保存器与事件语义不变。
10. **提交时多一份 BGRA8 转换缓冲**：画布内部是 RGBA8，提交前要生成一份同尺寸的连续
    BGRA8 缓冲，保存期间峰值内存约为画布的两倍（见 §3 的 `max_height` 内存说明）；这是
    `ShotImage` 要求 BGRA8、而画布沿用 RGBA8 的取舍。`finalize` 返回后该缓冲即释放。

## 9. 构建

```bash
bash tools/verify/build.sh --target long_capture
```

产物：`build/Windows/bin/plugins/long_capture.dll`。插件提供 `shot.configurable`（不提供
`shot.image_pipeline`），并在 `metadata.json` 的 `consumes` 里声明消费
`shot.image_pipeline`：宿主据此让提供者（`capture.pipeline`）先加载、本消费者先销毁。
宿主按 Generic 插件加载；托盘命令、hotkey_list 贡献、HUD、会话按键都从
`create(index, host)` 建立，`destroy` 里停会话、销毁并 `UnregisterClassW`、退订事件
总线、join 全部线程。

## 10. 源码布局

| 文件 | 职责 |
| --- | --- |
| `src/plugin_entry.cpp` | 唯一导出符号、能力目录、配置转发、create/destroy |
| `src/long_capture.cpp` | 生命周期、配置、事件订阅、命令标志、会话调度、选择握手 |
| `src/long_capture_session.cpp` | 一次会话：等选择 → HUD/气泡 → 自带采集 → 拼接 → 保存/取消 |
| `src/long_capture_output.cpp` | 把最终画布（RGBA8→BGRA8）提交给 `shot.image_pipeline`（`finalize`，`options_json=nullptr` = 默认运行全部处理器）、文案与托盘气泡 |
| `src/long_capture_i18n.cpp` | 中英文语言表（含保存失败原因） |
| `src/capture_windows.cpp` | Windows GDI 采集层（BitBlt 目标区域、BGRA→RGBA、DPI 兜底） |
| `src/stitch_canvas.cpp` | 定宽可双端生长的 RGBA8 画布 |
| `src/stitch_estimator.cpp` | 共享帧指纹（逐行哈希）、候选范围、算法名解析与分派 |
| `src/stitch_hash.cpp` | `hash` 算法：行哈希 + 高频行过滤 + 带符号全量搜索 |
| `src/stitch_correlate.cpp` | `correlate` 算法：64 列块均值 + 2D NCC（粗搜 + 精搜） |
| `src/stitch_phase.cpp` | `phase` 算法：行亮度 1D 相位相关（radix-2 FFT 在匿名命名空间） |
| `src/scroll_stitcher.cpp` | 画布坐标、固定条锁定、去重、缺口判定、备用基准回滚恢复（算法可插拔） |
| `src/long_capture_config.cpp` | `algorithm` / `max_height` 配置项 |
| `src/border_window_windows.cpp` | 选区外圈的主题色边框（置顶、点击穿透、`SetWindowRgn` 只留 2px 描边） |
| `src/hud_windows.cpp` | HUD 窗口线程、GDI 绘制（主题色强调 + 固定语义色）、按钮/拖动/滚轮 |
| `src/global_keys_windows.cpp` | 会话内 RegisterHotKey、低级键盘钩子 |
| `src/tray_hint_windows.cpp` | 托盘气泡提示 |
