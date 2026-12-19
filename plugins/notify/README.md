# notify —— 通用系统通知插件（`shot.configurable`）

无主窗口架构下的系统通知提供者：本插件不采集、不保存、不弹自己的窗口，只负责按平台
显示系统通知。两类通知共用同一套开关检查和平台后端：

- **内建截屏通知**：订阅 `capture.done` / `capture.failed`，显示保存路径或失败原因；
  成功的截屏通知支持点击打开图片或打开所在文件夹。**截屏结果提示统一由本插件负责**，
  托盘插件只管图标与菜单。
- **通用通知**：其它插件用 `lists.add` 贡献 `notify_type_list` 注册通知类型（每个类型
  自动得到一个独立 BOOL 开关），再发布 `notify.request` 事件（标题 / 正文）。本插件按
  总开关与类型开关决定是否显示；通用通知**不响应点击**。

| 平台 | 通知后端 | 线程/窗口 |
| --- | --- | --- |
| Windows | 隐藏占位托盘图标 + `Shell_NotifyIconW(NIF_INFO)` 气泡（Win10/11 上是系统通知） | 插件自己的通知线程 + 隐藏消息窗口 |
| Linux | `libnotify`（`org.freedesktop.Notifications` 的 D-Bus 客户端） | 无窗口；通知在宿主 main 线程同步提交，另有一个只跑 GLib 主循环的后台线程分发点击动作 |
| macOS | 未实现，CMake 跳过 | —— |

本插件只声明 `shot.configurable`（没有 `ui_provider`）：宿主调 `create(index, host)`
创建实例、`destroy` 卸载实例，中间没有 `init/deinit/post_to_plugin`。因此语言表、
类型注册表、事件订阅与通知后端都在 `create` 路径建立、在 `destroy` 路径收尾。

## 1. 目录

```
plugins/notify/
├── CMakeLists.txt                  # 平台源文件/库选择 + shot_add_plugin + nlohmann-json
├── metadata.json                   # 插件清单（id notify.main，接口 shot.configurable）
├── README.md
├── include/
│   ├── plugin_entry.h              # PluginEntry / PluginInstance / state_of（插件样板）
│   ├── notify_config.h             # NotifyConfig：静态项 + 动态开关快照/状态/描述符
│   ├── notify_topics.h             # 内部头：事件主题常量（两个平台、注册表共用）
│   ├── notify_types.h              # 内部头：notify_type_list 解析/同步/重建请求
│   ├── notify_request.h            # 内部头：notify.request 负载校验
│   ├── notify_title.h              # 内部头：截屏通知标题模板的 {path}/{width}/{height} 展开
│   ├── notify_toast.h              # NotifyToast 公共接口（PIMPL，不含平台类型）
│   ├── notify_toast_impl.h         # 内部头：Windows 的隐藏窗口/图标/事件队列/点击处理
│   └── notify_toast_linux_impl.h   # 内部头：Linux 的 libnotify + GLib 主循环状态
└── src/
    ├── plugin_entry.cpp            # 唯一导出符号 shot_module_entry + ABI 胶水 + 语言表
    ├── notify_config.cpp           # 配置声明表 / 静态值 / 动态开关快照与读写
    ├── notify_types.cpp            # notify_type_list 校验、重建动态开关、请求重建 config_list
    ├── notify_request.cpp          # notify.request 负载校验（两平台共用）
    ├── notify_title.cpp            # 标题模板展开（单趟扫描替换，不引入模板引擎）
    ├── notify_toast.cpp            # Windows 生命周期：订阅事件 / app.quit，起停通知线程
    ├── notify_toast_window.cpp     # Windows 隐藏窗口 + 消息循环 + 占位图标 + 事件出队
    ├── notify_toast_balloon.cpp    # Windows 气泡文本（截屏内建 / 通用通知）与发送
    ├── notify_toast_click.cpp      # Windows 点击截屏成功通知：打开图片 / explorer /select
    └── notify_toast_linux.cpp      # Linux libnotify：截屏与通用通知、点击动作、GLib 主循环
```

公共头 `notify_toast.h` 不包含 `<windows.h>` 或 `<libnotify/notify.h>`：`HWND` /
`HICON` / `NotifyNotification` 等类型只出现在内部头与对应平台的 `.cpp` 里
（STYLE.md §6.8）。`notify_config.h` / `notify_types.h` / `notify_request.h` 里的
类型与函数只供本插件各 `.cpp` 使用，不是对外 ABI。

## 2. 构建

宿主仓库内构建（`shot_add_plugin()` 由根工程提供）：

```bash
# Windows
bash tools/verify/build.sh --target notify
# Linux
cmake --build build/Linux --target notify
```

或直接走 CMake：

```bash
cmake --build build/Windows --target notify
```

离线 SDK 独立构建：

```bash
cmake -S plugins/notify -B build -DCMAKE_MODULE_PATH=<SDK>/cmake
cmake --build build
```

产物：`<构建树>/bin/plugins/notify.dll` 或 `notify.so`。依赖：

| 平台 | 依赖 | 用途 / 系统包 |
| --- | --- | --- |
| 通用 | `nlohmann-json` | 解析 `capture.done` / `capture.failed` / `notify.request` 负载、`notify_type_list` 快照与 `lists.changed`；header-only |
| Windows | `user32` | 隐藏消息窗口 / 消息循环 |
| Windows | `shell32` | `Shell_NotifyIconW`（通知气泡）+ `ShellExecuteW`（点击打开图片/文件夹） |
| Linux | `libnotify`（pkg-config 包名 `libnotify`） | 桌面通知客户端；Ubuntu 24.04：`sudo apt install libnotify-dev` |
| Linux | `pkg-config` | CMake 用 `find_package(PkgConfig REQUIRED)` + `pkg_check_modules` 探测上述库 |

Linux 用系统包而不是 vcpkg：libnotify 是桌面会话的一部分，必须和当前发行版的
glib / D-Bus 版本一致（`CMakeLists.txt` 里 `pkg_check_modules(LIBNOTIFY REQUIRED
libnotify)`，缺包时 configure 直接失败）。

## 3. 架构与协议

### 3.1 通知派发与开关（两条路径共用一套检查）

```
其它插件 ──lists.add notify_type_list──▶ 宿主列表目录 ──lists.changed──▶ notify 类型注册表
                                                                               │
                                                                       动态 BOOL 开关
                                                                               ▼
其它插件 ──publish notify.request──────────────┐                     NotifyConfig 快照
capture.pipeline ──capture.done / capture.failed─┴─▶ notify 事件回调 ──▶ 开关检查 ──▶ 平台后端
```

- **开关检查只有一处**：`NotifyConfig::notificationAllowed(typeConfigId)` = 总开关
  `enabled` 打开 **且** 该类型的动态开关打开。两个内建截屏类型映射到
  `capture.success`、`capture.failed`；通用通知映射到 `<owner>/<id>`。
- 截屏成功通知用 `capture.success`；截屏失败通知用 `capture.failed`；两者仍然受
  `enabled` 总开关约束。`sound` 控制提示音，不参与是否显示的判断。
- 通用通知先按 `(owner,id)` 查外部注册表：**未注册**记中文 WARN 丢弃；已注册但总开关
  或类型开关为关只记 debug 丢弃；两者都开才进平台后端。
- 显示风格：截屏成功为普通信息样式、截屏失败为警告样式；通用通知为普通信息样式。
  通用通知**没有点击动作**：Windows 会清掉最近一次成功截屏留下的可点击路径（点它不做
  任何事），Linux 不添加 `"default"` 动作。
- 事件回调在宿主 main 线程；Windows 的通知类事件只做"拷进队列 + `PostMessage` 唤醒"，
  由通知线程出队显示；Linux 直接在 main 线程提交 D-Bus 通知。`lists.changed` 在事件
  回调里就地（宿主 main 线程）处理，不经过 Windows 通知线程。

### 3.2 注册协议：`notify_type_list`

其它插件用 `lists.add` 向宿主贡献自己的通知类型（列表协议见 `document/LISTS.md`）：

```json
{
  "list": "notify_type_list",
  "owner": "auto_update.main",
  "items": [
    {"id": "update.available", "label": "notify.auto_update.available.label",
     "tooltip": "notify.auto_update.available.tooltip", "default_enabled": true, "order": 100},
    {"id": "update.ready", "label": "notify.auto_update.ready.label",
     "tooltip": "notify.auto_update.ready.tooltip", "default_enabled": true, "order": 110},
    {"id": "update.failed", "label": "notify.auto_update.failed.label",
     "tooltip": "notify.auto_update.failed.tooltip", "default_enabled": true, "order": 120}
  ]
}
```

```cpp
shot::EventBus(host).publish("lists.add", R"json({
  "list": "notify_type_list",
  "owner": "auto_update.main",
  "items": [
    {"id": "update.available", "label": "notify.auto_update.available.label",
     "tooltip": "notify.auto_update.available.tooltip", "default_enabled": true, "order": 100}
  ]
})json");
```

条目 schema（`owner` 由宿主注入，插件不要自己写）：

| 字段 | 类型 | 必填 | 含义 |
| --- | --- | --- | --- |
| `id` | string | ✅ | 通知类型 id：非空、长度 ≤128、只含 `[A-Za-z0-9_.-]`；成为动态开关 config id 的 `<id>` 部分 |
| `owner` | string | 宿主注入 | 贡献插件 id。宿主把列表级 `owner` 写进每个条目；notify 校验非空、长度 ≤128、只含 `[A-Za-z0-9_.-]`，且拒绝 `core` / `notify.main`（忽略自身） |
| `label` | string | 否 | 设置页显示名：**字面量或文本 key**。缺省或空串时回退成 `id`；出现但非字符串 → WARN 跳过整项 |
| `tooltip` | string | 否 | 悬停提示：字面量或文本 key；缺省为空串；出现但非字符串 → WARN 跳过整项 |
| `default_enabled` | bool | 否 | 该类型开关的初始默认值，缺省 `true`；出现但非布尔 → WARN 跳过整项 |
| `order` | number | 否 | 宿主排序键（升序、缺省 1000）；notify 不解释它，只保留宿主快照的顺序 |

每个通过校验的类型生成一个 **BOOL 动态开关**：

| 项 | 值 |
| --- | --- |
| config id（`get/set_config` 的 key） | `<owner>/<id>`，例如 `auto_update.main/update.available` |
| 存盘键（宿主配置） | `notify.main/<owner>/<id>`，例如 `notify.main/auto_update.main/update.available` |
| kind / 默认值 | `BOOL` / `1` 或 `0`，取注册项 `default_enabled` |
| label / tooltip | 直接使用注册项的字符串；设置页按 `display("notify.main", label)` 解析 |
| 顺序 | 内建 `capture.success` / `capture.failed` 之后，按 `notify_type_list` 快照顺序 |

**注册方的 i18n 规则**：设置页固定以 `notify.main` 为 owner 解析动态开关的 label /
tooltip。所以注册项若写 i18n key，必须把译文**target 到 `notify.main`**；否则设置页会
原样显示 key。`shot::I18n::loadTables` 默认只把文本挂在自己的 owner 下，不够用；需要按
`document/LISTS.md` §5.3 直接贡献带 `target:"notify.main"` 的 `i18n_source_list` 条目
（也可以直接写中文字面量）：

```json
{
  "list": "i18n_source_list",
  "owner": "auto_update.main",
  "items": [
    {"id": "notify.auto_update.available.label", "target": "notify.main",
     "texts": {"zh-CN": "发现更新", "en-US": "Update available"}},
    {"id": "notify.auto_update.available.tooltip", "target": "notify.main",
     "texts": {"zh-CN": "检查到可用于当前 Windows 便携包的新版本时通知", "en-US": "Notify when a newer Windows portable release is available"}}
  ]
}
```

（`auto_update` 实际还注册 `update.ready` / `update.failed` 及各自的文本，写法相同。）

校验与生命周期：

- notify 在 `start` 与收到 `lists.changed`（`{"list":"notify_type_list"}`）时用
  `shot::PluginLists` 读取全量快照并重建注册表；`lists.changed` 的其他列表（例如
  `config_list` / `i18n_list`）直接忽略。
- 空串（列表尚未注册 / 老宿主没有列表服务）表示没有外部类型；非法 JSON / 非数组记
  WARN 并按空注册表处理。非法条目逐项记中文 WARN 跳过，不影响同列表其它条目；同一
  `(owner,id)` 重复出现只保留第一条并 WARN。
- **注册项移除**（贡献方被禁用/卸载，宿主 `removeOwner` 自动清掉条目并发布
  `lists.changed`）后，notify 重读快照，对应动态开关从 `config_list` 消失；旧 key 的
  `get_config` / `set_config` 返回负值。贡献方重新启用后重新注册，开关重新出现。
- 描述符集合（增删、顺序、label/tooltip/default_enabled）发生变化后，notify 请求宿主
  重建 `config_list`（见 §3.3），设置页「通知」分区自动出现/消失独立开关。
- 开关值：仍存在的类型跨重建复用当前内存值；**新出现的类型**先用
  `shot::Config` 读宿主配置 `notify.main/<config id>` 作为初值（上次运行存过的值），
  读不到才用 `default_enabled`。这弥补了启动时宿主 `apply_stored` 可能还不知道这些
  动态项的时序差。
- **写入**：贡献方只 `lists.add` / `lists.remove` 自己的条目；notify 只读快照，不修改
  别人的贡献；`lists.update` 不支持 `notify_type_list`（写值只走 `config_list`）。

### 3.3 请求宿主重建 `config_list`

宿主没有公开的"请重建 `config_list`"接口。notify 在注册表描述符集合变化后发布一条
空写请求：

```json
{"list": "config_list", "tag": "notify-types-refresh", "changes": []}
```

宿主处理 `lists.update` 的末尾会调用 `rebuildConfigListLocked()`，空 `changes` 恰好只
触发重建、不写任何值；宿主随后广播 `lists.updated`（tag 原样回显），notify 不订阅它。
tag 用独立的 `notify-types-refresh`，不会与设置页或其它 provider（例如 `script_host`
的 `script-host-refresh`）的请求混淆。这条绕行的说明与移除条件写在
`notify_types.cpp` 的 `requestConfigListRebuild()` 旁。

### 3.4 通用通知事件：`notify.request`

注册方在运行期发布事件总线主题 `notify.request`，负载是 JSON 对象：

```json
{
  "owner": "auto_update.main",
  "id": "update.available",
  "title": "发现新版本 0.4.0",
  "body": "可在设置页的「更新」中查看并安装。"
}
```

```cpp
shot::EventBus(host).publish("notify.request", R"json({
  "owner": "auto_update.main", "id": "update.available",
  "title": "发现新版本 0.4.0", "body": "可在设置页的「更新」中查看并安装。"
})json");
```

| 字段 | 类型 | 必填 | 含义 |
| --- | --- | --- | --- |
| `owner` | string | ✅ | 注册方插件 id，非空；必须与 `notify_type_list` 条目的 owner 一致 |
| `id` | string | ✅ | 在 `owner` 下注册的类型 id，非空 |
| `title` | string | ✅ | 标题：**最终 UTF-8 文本**（调用方按当前语言自己本地化），可为空串 |
| `body` | string | ✅ | 正文：**最终 UTF-8 文本**，可为空串；**title 与 body 不能同时为空** |

校验与派发规则：

- 负载必须是 JSON 对象；不是合法 JSON / 非对象、`owner`/`id` 缺失或为空串、
  `title`/`body` 缺失或不是字符串、两者同时为空 → 记中文 WARN 丢弃。
  `title`/`body` 两个字段都必须出现（可为空串）。
- 负载大小由事件总线统一限制（单条 ≤ 64 KiB，超限 publish 返回失败），本插件不再另设
  上限。
- 按 `(owner,id)` 查当前外部注册表：**未注册**记中文 WARN 丢弃；总开关 `enabled=0`
  或该类型开关为 0 只记 debug 丢弃。
- 允许显示时：`title` / `body` 原样展示，不做二次翻译、不补前缀。Windows 正文保留
  头尾、中间用 `…` 截断到 200 字符（`szInfo` 是定长缓冲），标题由 `wcsncpy_s(_TRUNCATE)`
  安全截断到 `szInfoTitle` 上限；Linux 交给桌面通知服务自行折行/截断。
- 通用通知不挂点击动作；`sound=0` 时仍按 §4.3 处理提示音。
- 类型被注销后，再发同 `(owner,id)` 的请求按"未注册"WARN 丢弃。
- 注册表刷新跟随 `lists.changed`（宿主在下一次 tick 统一 flush）：贡献方刚 `lists.add`、
  `lists.changed` 尚未到达的窗口内发出的请求会按"未注册"WARN 丢弃；请在自己的注册项
  生效之后（或正常业务时机）再发布 `notify.request`。

### 3.5 内建截屏通知

| 主题 | 负载（生产方不变） | 显示 |
| --- | --- | --- |
| `capture.done` | `{"path","width","height","processors"}` | 标题：`capture_title` 模板展开，空/展开为空则用多语言默认标题「截屏成功」；正文：「已保存到 `<path>`」；路径缺失显示「已保存（保存插件未回报路径）」；Windows 长路径保留头尾、中间用 `…` 截断，Linux 交给桌面通知服务 |
| `capture.failed` | `{"stage","reason"}` | 标题：`capture_title` 模板展开（无路径/宽高，占位符展开成空串），空则用默认标题「截屏失败」；正文：「截图失败：`<reason>`」；`reason` 缺失时补「原因未知」 |
| `app.quit` | 空 | 仅 Windows 订阅：通知线程退出（`destroy` 的 `stop()` 仍是兜底） |

`capture.done` 的 `path` 与 `capture.failed` 的 `reason` 是宿主/保存插件的原文（`reason`
已由宿主本地化），本插件原样展示，不做二次翻译。开关分别看 `capture.success` /
`capture.failed`；总开关 `enabled=0` 时两者都不弹。

**点击行为（只对成功的截屏通知）**：

| `capture_click_action` | Windows | Linux |
| --- | --- | --- |
| `click.open_image`（默认） | `ShellExecuteW(L"open", <图片路径>)`：交给系统默认看图程序 | `xdg-open <图片>` |
| `click.open_folder` | `ShellExecuteW(L"explorer.exe", L"/select,\"<图片路径>\"")`：打开父目录并选中文件 | `xdg-open <父目录>` |

Windows：隐藏占位图标在 `NIM_ADD` 时注册 `NIF_MESSAGE` + `uCallbackMessage`
（`kMsgNotifyIconEvent`），Shell 在用户点击气泡时投 `NIN_BALLOONUSERCLICK`。通知线程
记住**最近一次成功截屏通知**的图片路径，点击时按当前配置执行；失败通知与通用通知会
清空它，点它们不做任何事。图片已被删除只记 WARN，不弹错误框；`ShellExecuteW` 返回
值 ≤ 32 记 WARN。

Linux：`notify_notification_add_action(notification, "default", <动作文案>, ...)`，点击后
由 `g_spawn_async` 执行 `xdg-open`（不经过 shell、子进程由 GLib 回收）。只有带图片
路径的成功截屏通知会加动作；动作回调由 **GLib 主上下文**分发，而宿主主循环不是
GLib 的，所以插件起一个只跑 `GMainLoop` 的后台线程；`stop()` 先 quit + join，再释放
还挂着动作的通知对象，DLL 卸载后不会留下指向本插件的回调。图片不存在只 WARN；
桌面没有 `xdg-open` 只 WARN。

## 4. 配置项

宿主 `config_list` 的投影顺序：4 个静态项 → 2 个内建动态开关 → 当前外部注册类型。

### 4.1 配置表

**静态项（固定存在）**

| key | kind | 默认 | 说明 |
| --- | --- | --- | --- |
| `enabled` | BOOL | `1` | 所有通知的总开关；关掉后截屏结果与其它插件发出的通知都不显示 |
| `sound` | BOOL | `1` | 提示音：Windows 用 `NIIF_NOSOUND` 静音；Linux 只传 hint，见 §4.3 |
| `capture_title` | STRING | 空串 | 截屏内建通知的标题模板：留空 = 默认多语言标题；支持 `{path}` / `{width}` / `{height}`，见 §4.5 |
| `capture_click_action` | ENUM | `click.open_image` | 点击成功的截屏通知时：`click.open_image` 打开图片 / `click.open_folder` 打开所在文件夹；只接受这两个候选值 |

**内建动态开关（固定存在，label/tooltip 是本插件的 i18n key）**

| config id | kind | 默认 | 存盘键 | 说明 |
| --- | --- | --- | --- | --- |
| `capture.success` | BOOL | `1` | `notify.main/capture.success` | 截屏成功时是否提示；关掉后成功通知不弹 |
| `capture.failed` | BOOL | `1` | `notify.main/capture.failed` | 截屏失败时是否提示；关掉后失败通知不弹 |

**外部注册类型（随 `notify_type_list` 增删）**

| config id | kind | 默认 | 存盘键 | 说明 |
| --- | --- | --- | --- | --- |
| `<owner>/<id>` | BOOL | 注册项 `default_enabled`（缺省 `1`） | `notify.main/<owner>/<id>` | 每个通过校验的外部通知类型一个独立开关；label/tooltip 来自注册项，见 §3.2 |

所有值一律字符串（BOOL 是 `"1"` / `"0"`，ENUM 是候选键）。本插件只负责 get/set，
存盘与回灌归宿主（`document/SETTINGS.md` §2、`document/LISTS.md` §3.3）：`set_config`
只改内存；宿主处理 `lists.update` 成功后会写 `core::Config` 的 `notify.main/<key>`，
`lists.commit` 再落盘。只把 `"0"` / `"false"` 当关，其它写法按开处理（与 tray / clipboard
的约定一致）；ENUM 只接受上表两个正式候选值，其它取值返回 `-1` 并保留原值；不认识的
key（包括已被注销的外部类型）返回负值且不改变任何状态。

当前配置模型不保留旧配置键，也不做迁移兼容；配置文件名下的旧键即使残留也不会被读取。

**持久化时序**：静态项与两个内建开关始终出现在 `get_config_desc` 里，宿主启动的
`apply_stored` 会直接回灌已存值 / 默认值。外部类型的动态开关通常要等宿主处理完
`lists.add`、发出 `lists.changed` 后才出现在注册表里；notify 在首次注册该类型时自己
用 `shot::Config` 读 `notify.main/<owner>/<id>`（上次运行 `lists.commit` 存下的值），
读不到才用 `default_enabled`；因此重启后用户改过的外部类型开关仍然生效。

配置项的 `label` / `tooltip` 不是最终显示文本：静态项与内建开关的 label/tooltip 是
notify.main 的 i18n key（`config.<配置键>.label` / `config.<配置键>.tooltip` / 内建开关
用各自的 key）；宿主把字符串原样放进 `config_list`，设置页用 `i18n_list` 解析成当前
语言，查不到时显示原字符串。外部类型的 label/tooltip 由注册方给，设置页固定按
`display("notify.main", ...)` 解析（见 §3.2 的 i18n 规则）。

**与托盘的分工**：截屏结果提示（`capture.done` / `capture.failed`）**全部由本插件
负责**——成功、失败都在这里弹系统通知；托盘插件只管托盘图标与右键菜单，不订阅截屏
结果、也不弹“截屏成功/失败”气泡。

### 4.2 多语言（i18n）

> 语言表同时包含插件自身的 `plugin.name` / `plugin.description`：设置页的插件分区标题按
> `display(插件 id, "plugin.name")` 解析（查不到时回退成 key 本身）。

用户可见文案全部走 `shot::I18n`（`include/shot_plugin_helpers/shot_i18n.h`），
代码里只保留中文 fallback，不再把中文当作唯一显示文本：

- **语言表**：`src/plugin_entry.cpp` 的 `kLangTables`，目前 `zh-CN` / `en-US` 两张
  JSON，每张表用 `@meta` 标语言；两表 key 集必须一致（每个 key 两种语言齐全）。
- **生命周期**：`create(index, host)` 是唯一能拿到宿主服务表的时机，在这里
  `std::make_unique<shot::I18n>(host, "notify.main")` 并 `loadTables(...)`；通知后端
  启动前加载完，`destroy` 里先 `stop()` 再 `i18n.reset()`（析构会退订 `lists.changed`）。
- **取值**：通知在提交时调 `i18n.tr(key, 中文原文)`。没有语言表（旧宿主 / 初始化
  失败）时返回 fallback，界面保持中文；语言切换后，下一条通知按新语言显示。
- **不翻译**：`shot::Logger` 日志固定中文（e2e 按中文日志断言）；事件主题、配置键、
  `NIF_INFO` / `NIIF_NOSOUND` 等技术值保持原样；`capture.done` 的 `path` 与
  `capture.failed` 的 `reason` 原样展示（`reason` 已由宿主本地化），只有 `reason`
  整个缺失时才用 `toast.reason_unknown` 补一句；`notify.request` 的 title/body 也原样
  展示。

语言表 key 一览（共 23 个，`zh-CN` / `en-US` 一一对应；不含 `plugin.name` /
`plugin.description`）：

| key | zh-CN | en-US |
| --- | --- | --- |
| `config.enabled.label` | 消息提示 | Notifications |
| `config.enabled.tooltip` | 所有通知的总开关：关闭后截屏结果与其它插件发出的通知都不显示 | Master switch for all notifications: off hides capture results and notifications from other plugins |
| `config.sound.label` | 提示音 | Sound |
| `config.sound.tooltip` | 通知是否播放系统提示音；关闭后 Windows 使用 NIIF_NOSOUND 静音，Linux 只传 suppress-sound 建议 | Play the system sound for notifications; off uses NIIF_NOSOUND on Windows and only a suppress-sound hint on Linux |
| `config.capture_title.label` | 截屏通知标题 | Capture notification title |
| `config.capture_title.tooltip` | 留空使用默认标题（按界面语言显示"截屏成功/截屏失败"）；支持占位符 `{path}`（图片路径）、`{width}` / `{height}`（图片宽高，像素） | Leave empty for the default title ("Capture saved" / "Capture failed" in the UI language); supports {path} (image path), {width} and {height} (pixels) |
| `config.capture_click_action.label` | 点击截屏通知 | On capture click |
| `config.capture_click_action.tooltip` | 点击成功的截屏通知时打开图片，或在文件管理器里定位该文件；失败通知与其它插件的通知不响应点击 | Open the image or reveal it in the file manager when a successful capture notification is clicked; failure and plugin notifications ignore clicks |
| `config.capture.success.label` | 截屏成功时提示 | Notify on capture success |
| `config.capture.success.tooltip` | 成功时显示"已保存到 <文件路径>"（路径过长会截断中间部分） | Show "Saved to <path>" on success (long paths are truncated) |
| `config.capture.failed.label` | 截屏失败时提示 | Notify on capture failure |
| `config.capture.failed.tooltip` | 失败时显示"截图失败：<原因>" | Show "Capture failed: <reason>" on failure |
| `click.open_image` | 打开图片 | Open image |
| `click.open_folder` | 打开所在文件夹 | Open containing folder |
| `toast.success_title` | 截屏成功 | Capture saved |
| `toast.failed_title` | 截屏失败 | Capture failed |
| `toast.saved_prefix` | `"已保存到 "`（末尾空格） | `"Saved to "` |
| `toast.failed_prefix` | `"截图失败："` | `"Capture failed: "` |
| `toast.no_path` | 已保存（保存插件未回报路径） | Saved (the saver did not report a path) |
| `toast.path_unavailable` | （路径无法显示） | (path unavailable) |
| `toast.reason_unknown` | 原因未知 | Unknown reason |
| `toast.window_title` | PlugFoundry 消息提示 | PlugFoundry notifications |
| `toast.icon_tooltip` | PlugFoundry 消息提示（隐藏占位） | PlugFoundry notifications (hidden placeholder) |

`toast.window_title` / `toast.icon_tooltip` 只用于 Windows 隐藏消息窗口和隐藏占位
图标的排障，用户正常情况下看不到；Linux 不使用这两个 key，但仍保留在语言表里，
避免按平台裁剪 key 集导致两表不一致。

### 4.3 Linux 上的 `sound`：无效 / 只是 hint

libnotify **没有播放声音的接口**，本插件也**不 spawn** `paplay` / `canberra-gtk-play`
等外部播放器。Linux 上：

- `sound=1`：附加 `sound-name` hint（警告样式 `dialog-warning`、普通样式
  `message-new-instant`）；
- `sound=0`：附加 `suppress-sound` hint；
- 两个 hint 都只是 freedesktop 通知规范里的**建议**，是否播放、播什么由桌面通知
  守护进程决定（GNOME/KDE 可能播放，dunst 等可能直接忽略）。所以 **Linux 上不保证
  有声，也不保证静音**；README 与设置页 tooltip 里的 `NIIF_NOSOUND` 是 Windows 说法。

### 4.4 Linux 通知头部的应用名（乱码修复）

用户报过 Ubuntu 24 的通知**头部应用名**显示 `PlugFoundry è®¾ç½®`（标题与正文都正常）：
`è®¾ç½®` 是 UTF-8 的「设置」被按 Latin-1 渲染的结果，来源不是本插件拼的字符串，而是
桌面通知服务在缺少 `.desktop` 关联时把**应用名回退成窗口标题**——我们的设置窗口标题
是本地化的「PlugFoundry 设置」。修法（`notify_toast_linux.cpp`）：

1. 每条通知 `notify_notification_set_app_name(notification, "PlugFoundry")`：显式给
   ASCII 应用名，不再依赖回退；
2. `desktop-entry = plugfoundry` hint：桌面上有 `plugfoundry.desktop` 时 GNOME/KDE
   用它取图标与显示名，没有也不影响通知；
3. `g_set_application_name("PlugFoundry")`：GLib 全局兜底，给只认 GLib 应用名的守护
   进程一个 ASCII 名字（`notify_init("PlugFoundry")` 的 app name 仍然保留）。

标题/正文走 `toast.*` / 配置模板 / `notify.request` 的正常 UTF-8 路径，不受影响。

### 4.5 编码自检与标题模板

Windows 的完整链路是：语言表 / 配置值 / `notify.request` 的文本是 UTF-8（源文件用
`/utf-8` 编译）→ `toWide()`（`MultiByteToWideChar(CP_UTF8, ...)`）→ `NOTIFYICONDATAW` +
`Shell_NotifyIconW`，全程没有 ANSI/GBK 转换，也没有 `char*` 直接塞进宽字符缓冲的路径。
`showBalloon()` 每次会记一行：

`[notify] 气泡标题自检：<字符数> 个 UTF-16 单元，首字符 U+XXXX`

- 首字符是预期汉字码点（如 `U+622A`「截」）→ 送进 Shell 的文本正确，乱码只可能来自
  显示侧（系统通知中心缓存、旧构建、用 ANSI 编辑器看 UTF-8 的 `host.log`）；
- 0 个字符 → `toWide` 失败（输入不是合法 UTF-8），气泡会退化成空标题；
- 首字符 `U+FFFD` → 转换过程中出现了替换字符。

`capture_title` 的模板展开规则（`notify_title.cpp`）：一次从左到右的单趟扫描，把
`{path}` / `{width}` / `{height}` 换成实际值，替换结果不再参与匹配（路径里含 `{path}`
也不会死循环）；不解析嵌套、不递归、不引入模板引擎。失败通知没有路径与宽高，对应
占位符展开成空串；展开结果为空时回落到默认多语言标题。Windows 上单条气泡正文保留
头尾、中间截断到 200 字符，标题由 `wcsncpy_s(_TRUNCATE)` 截到 `szInfoTitle` 上限。

## 5. 生命周期与线程

| 时机 | Windows | Linux |
| --- | --- | --- |
| `create(index, host)` → `start()` | 分配状态、加载语言表、读一次 `notify_type_list` 建动态开关、订阅 `capture.done` / `capture.failed` / `notify.request` / `lists.changed` / `app.quit`、起通知线程；线程就绪前到达的通知事件先入队 | 分配状态、加载语言表、读一次 `notify_type_list` 建动态开关、`notify_init`、订阅 `capture.done` / `capture.failed` / `notify.request` / `lists.changed`、起 GLib 主循环线程（只用于分发点击动作） |
| 事件到达（事件总线回调，宿主 main 线程） | `lists.changed`：解析 list id，是 `notify_type_list` 就地重读注册表、必要时请求重建 `config_list`；通知类事件：只「拷负载 + `PostMessage` 唤醒」通知线程 | 在 main 线程直接处理：`lists.changed` 重读注册表；`capture.*` / `notify.request` 校验、开关检查并同步提交 D-Bus 通知；没有跨线程事件队列 |
| 内建截屏通知 | 通知线程出队，检查 `enabled` + `capture.success` / `capture.failed`，拼标题/正文后 `Shell_NotifyIconW`；成功通知记下路径供点击使用 | main 线程检查同样的开关，拼标题/正文后提交 D-Bus 通知；成功通知挂 `"default"` 动作 |
| 通用 `notify.request` | 通知线程出队，校验负载 → 查外部注册表 → 检查 `enabled` + `<owner>/<id>` → 清空可点击路径 → 普通信息样式 `NIF_INFO` 气泡 | main 线程做同样的校验/开关检查 → 普通样式 libnotify 通知，不挂动作 |
| `lists.changed`（`notify_type_list`） | 事件回调线程（宿主 main）读取 `shot::PluginLists` 快照并重建 `NotifyConfig` 动态开关，必要时发布 `lists.update` 空写请求 | 同左（回调本来就在 main 线程） |
| 点击通知 | 通知线程处理 `NIN_BALLOONUSERCLICK`，按 `capture_click_action` 用 `ShellExecuteW` 打开图片 / `explorer /select`；最近一次通知是失败或通用通知时不做任何事 | GLib 主循环线程执行动作回调，`g_spawn_async` 调 `xdg-open`（图片或其父目录）；只有成功截屏通知带动作 |
| `app.quit` | 通知线程退出消息循环、删隐藏图标、销毁窗口、注销窗口类 | 不订阅（点击动作的 GLib 线程在 `destroy` 里收） |
| `destroy` | 先退订事件总线，再让通知线程退出并 `join`，然后 `reset` 语言表、释放状态（释放全部历史描述符快照）；重复调用是空操作 | 先退订事件总线，再 quit GLib 主循环并 `join`、释放还挂动作的通知对象，然后 `notify_uninit`、`reset` 语言表；重复调用是空操作 |

**配置存储的线程边界**：宿主可能在任意线程调 `get_config` / `set_config`
（`apply_stored`、设置页 `lists.update`），Windows 通知线程也会读开关。静态开关与枚举
用 `std::atomic`；`capture_title` 用互斥量保护、读侧拿拷贝；动态开关是"不可变描述符
快照 + `shared_ptr<std::atomic<bool>>` 状态"：快照替换时旧快照进入永不释放的退休表，
`get_config_desc` 返回的 `key` / `label` / `default_value` / `tooltip` 指针在本对象
存活期间始终有效；同一 config id 跨重建复用同一个状态对象，注册表刷新不会重置用户
刚改的开关值。`notify_type_list` 的读取、校验与 `lists.update` 发布只在 start 与
`lists.changed` 回调（宿主 main 线程）做。

**Windows 线程边界**：事件总线回调运行在宿主分发线程，通知类事件只做拷贝与唤醒；
`Shell_NotifyIconW`、窗口创建与消息循环全部在插件自己的通知线程上执行（Shell 通知
不是线程安全的）。窗口类属于进程、不随 DLL 卸载消失，退出前显式 `UnregisterClassW`，
避免下次（禁用→启用）重新加载时窗口过程指针悬空（tray 插件踩过的 `0xC000041D` 教训）。

**Linux 线程边界**：libnotify 的 `notify_notification_show` 是一次短 D-Bus 调用，不依赖
窗口类或线程亲和性，所以**显示通知不需要线程**（截屏通知、通用通知与注册表刷新都在
宿主 main 线程上执行）。但点击动作（`ActionInvoked`）是 GLib 主上下文分发的信号，
宿主主循环不是 GLib 的，因此插件起了一个只跑 `GMainLoop` 的后台线程——这是 Linux 侧
唯一的后台线程。带动作的通知对象会保留创建时的引用，直到收到 `closed` 信号才
`g_object_unref`；`stop()` 先 quit + join，再把还没关闭的通知统一释放，保证 `destroy`
之后没有指向本 DLL 的回调或全局对象。

## 6. 降级行为

| 情况 | 行为 |
| --- | --- |
| 宿主没有事件总线（老宿主） | 记一条 WARN，不初始化后端、不订阅；插件照常加载，消息提示不可用；`config_list` 仍有 4 个静态项 + 2 个内建开关 |
| 宿主没有 `shot.host.plugin_lists`（老宿主） | 读不到 `notify_type_list`，外部类型为空（只有 4 + 2 个内建配置项）；内建截屏通知不受影响；未注册类型的 `notify.request` 按"未注册"WARN 丢弃 |
| `notify_type_list` 快照不是合法 JSON / 非数组 | 记 WARN，本次按空注册表处理；已注册开关随下次有效快照恢复 |
| `notify_type_list` 条目非法（非对象 / owner 非法 / id 非法 / 可选字段类型错 / 重复） | 逐项记中文 WARN 跳过，其它合法条目照常注册 |
| 外部贡献方被禁用/卸载 | 宿主 `removeOwner` 清掉它的 `notify_type_list` 条目并发 `lists.changed`；notify 重读后对应动态开关消失、旧 key `get/set` 返回负值；该类型的 `notify.request` 之后按"未注册"WARN 丢弃 |
| 请求宿主重建 `config_list` 的 `lists.update` 发布失败 | 记 WARN；动态开关的内存状态仍已更新，设置页可能延后到下一次 config_list 重建才看到新增/消失的项 |
| `notify.request` 负载不是合法 JSON 对象 / 缺字段 / 类型不对 / title 与 body 同时为空 | 记中文 WARN 丢弃 |
| `notify.request` 的 `(owner,id)` 未注册 | 记中文 WARN 丢弃 |
| 总开关 `enabled=0` 或该类型开关为 0 | 丢弃对应通知，只记 debug 日志（不刷 WARN） |
| `notify.request` 的 title/body 不是合法 UTF-8 | Windows 的 `toWide` 得到空串时记 WARN 丢弃（nlohmann 解析通常会先把非法 UTF-8 判成坏负载） |
| `capture.done` / `capture.failed` 负载不是合法 JSON / 缺字段 | `capture.done` 缺 `path` 显示通用「已保存（保存插件未回报路径）」；`capture.failed` 缺 `reason` 显示「截图失败：原因未知」；解析失败只记 WARN |
| Windows：隐藏占位图标添加失败（Shell 忙等） | `start` 路径返回失败（本插件通知后端不可用，宿主继续运行）；`TaskbarCreated` 重加失败只 WARN，等下一次 Shell 重启再试 |
| Windows：`Shell_NotifyIconW(NIM_MODIFY)` 失败 | 记一条 WARN，不中断宿主/下一次通知 |
| Windows：用户开了系统“专注助手” | `NIIF_RESPECT_QUIET_TIME` 让系统决定不打扰；Shell 仍返回成功 |
| Windows：系统通知被用户关闭 / 任务栏浮层在前台 | Shell 仍返回成功但用户可能看不到（实测：任务栏溢出浮层在前台时 toast 不显示）；插件只记日志，不改系统设置 |
| Linux：没有 D-Bus 会话 / `notify_init` 失败 | WARN 一次，插件保留但通知后端不可用；动态开关仍会建立（start 开头已读注册表），截屏与其它插件不受影响 |
| Linux：没有通知守护进程 / 用户关了通知 / `notify_notification_show` 失败 | 记 WARN（带 `GError` 文案），释放 `GError` 与通知对象；不影响下一次截图/通知 |
| Linux：桌面忽略 `sound-name` / `suppress-sound` | 通知照常显示，只是声音行为由桌面决定（§4.3） |
| Windows：点击通知但图片已不存在 | 只记 WARN，不打开、不弹任何错误框 |
| Windows：`ShellExecuteW` 返回 ≤ 32 | 记 WARN（错误码原样进日志），不影响下一次通知 |
| Linux：点击通知但图片已不存在 | 只记 WARN（`g_file_test`），不打开 |
| Linux：桌面没有 `xdg-open` | `g_spawn_async` 失败只记 WARN，通知与截屏不受影响 |
| Linux：GLib 主循环线程起不来 | 通知照常显示，只是点击没有反应；记 WARN |
| 配置的 `capture_title` 不是合法 UTF-8 | 回退默认多语言标题并记 WARN |
| 配置关闭（`enabled` / `capture.success` / `capture.failed` / 外部类型开关） | 跳过对应通知，只记 debug 日志 |
| 宿主没提供 `shot.configurable` 的渲染/回灌 | 配置用默认值（全开），插件功能不受影响 |
| 旧宿主 / 没有 `i18n_list` | `shot::I18n` 安静降级：`tr` 用第一张表（zh-CN），界面保持中文，通知不受影响；外部注册类型若用 key 作 label，设置页会原样显示 key |
| 语言表加载失败 / 非法 JSON | 只记 WARN，`tr` 返回中文 fallback，通知照常显示 |
| 当前语言缺某个 key | 按回退链取另一种语言，最终返回 fallback（中文原文）；两表 key 数不一致只 WARN |
| 宿主没有 `shot.host.config` 或读不到已存值 | 外部类型用 `default_enabled` 作为初值（开关只在本次运行内生效） |

## 7. 平台支持

| 平台 | 状态 |
| --- | --- |
| Windows（MSVC x64） | ✅ 本轮重构后 `--target notify` 构建通过（/W4 无警告）；隐藏占位图标 + `NIF_INFO` 气泡的路径沿用已在 Windows 11 26H2 真机验证过的实现（探针 + 假宿主 harness 截图证据在本地 `build/verify/notify_*`）；本轮重构新增的 `notify.request` / 动态开关链路尚未单独跑真机通知验证 |
| Linux（Wayland / X11 会话） | ✅ 构建接入 libnotify（`pkg_check_modules(LIBNOTIFY REQUIRED libnotify)`）；本轮重构后在 WSL 的 `build/Linux` 重新配置并编译链接 `notify.so` 通过（无警告）；通知标题 / 正文 / 应用名与点击动作（`xdg-open`）的路径沿用已在 Ubuntu 24.04（X11）与 Ubuntu 26（Wayland）真机验证过的实现，本轮重构后的真机通知需在 Linux 上复验；构建需要安装 `libnotify-dev`；多显示器未验证 |
| macOS | **未实现**：CMake 在 APPLE 上跳过整个插件；候选方案记在 `CMakeLists.txt` 的 `# TODO:`（`UNUserNotificationCenter`），当前本插件没有 macOS 实现 |

## 8. 刻意不做的事

| 不做 | 原因 |
| --- | --- |
| 自己采集/保存/处理图像 | 那是 `screen_capture` / `image_saver` / image_processor 的职责；本插件只读结果事件 |
| 用 Windows Toast（WinRT） | 需要 COM/WinRT 初始化与打包身份（AppUserModelID），复杂度远高于 `NIF_INFO`；实测隐藏占位图标方案在本机可用 |
| 在通知里放缩略图/按钮组 | 像素不进事件总线（`document/CAPTURE.md` §3）；Windows `NIF_INFO` 只支持标题+正文，Linux 只用一个 `"default"` 动作（点通知本身），不做多按钮 UI |
| 通用通知的点击动作 | `notify.request` 只带标题/正文，不携带目标路径；打开任意程序或 URL 会越过"只展示"的职责边界（截屏成功通知的打开图片/文件夹是内建特例） |
| 为通知类型注册 ABI 结构体/宿主服务 | 数据形状不进 ABI（`document/LISTS.md` §1）：注册表用 `notify_type_list`，请求用事件总线 `notify.request`，通知类型是纯数据 |
| 点击时 spawn 任意程序 | 只做 `xdg-open`（Linux）/ Shell 默认关联（Windows），不读配置拼命令行；失败只记日志 |
| 常驻可见托盘图标 | 用户已经有托盘插件；Windows 只需要一个不可见的挂载点，Linux 完全不需要 |
| 队列/去重/节流 | 截屏一次只发一条 `capture.done` 或 `capture.failed`；通用通知由发布方决定频率，本插件不额外节流；连发多次时的系统通知叠层由平台自己处理 |
| Linux 自己 spawn 声音播放器 | 桌面通知服务负责声音；插件只传 hint，避免多一个外部进程依赖与生命周期问题 |
| 本插件读写宿主全局配置（除初始值只读） | 配置项走 `shot.configurable`，由宿主统一存盘与回灌；读 `notify.main/<config id>` 只用于动态项首次注册时补回已存值 |

## 9. 检查清单

- [ ] 只声明了 `shot.configurable`，没有偷偷调其它插件/宿主私有接口？
- [ ] 配置值一律用字符串、静态项/内建开关/外部类型 key 不与其它插件冲突？
- [ ] 新增的配置项/开关文案在 `zh-CN` / `en-US` 两张语言表里都补齐，且 `tr` 的 fallback 是中文原文？
- [ ] 旧配置键与旧枚举别名没有残留？新的 `capture_title` / `capture_click_action` / 动态开关只在 notify 自己的 README 与代码里定义？
- [ ] `notify_type_list` 的校验覆盖：非对象、owner 为空/core/notify.main/非法字符、id 为空/非法字符/过长、字段类型错、重复项？
- [ ] 描述符 label/tooltip 用的是注册项原字符串（未擅自翻译/改写）？文档写清 i18n 必须 target 到 `notify.main`？
- [ ] `get_config_desc` 返回的字符串指针有稳定归属（快照退休表保活），不是临时 `std::string::c_str()`？
- [ ] 动态开关首次注册时读了 `notify.main/<config id>`？`set_config` 只改内存、没有自己写宿主配置？
- [ ] 动态注册表变化后发布了独立的 `lists.update` 空写请求（tag 不冲突）？
- [ ] 外部类型移除后动态开关消失、旧 key 返回负值？`notify.request` 未注册 WARN、关闭 debug？
- [ ] 截屏通知与通用通知共用 `notificationAllowed`（总开关 + 类型开关），没有各自一套判断？
- [ ] 通用通知没有设置/沿用可点击目标（Windows 清空 `lastImagePath`，Linux 不加动作）？
- [ ] Windows 事件总线回调里只做入队/唤醒（`lists.changed` 的注册表刷新除外且仍在 main 线程），没有在回调线程碰 `Shell_NotifyIconW`？
- [ ] Windows `destroy` 返回前退订、停线程、删隐藏图标、注销窗口类？
- [ ] Linux 订阅了 `capture.done` / `capture.failed` / `notify.request` / `lists.changed` 四条，而不是只订其中几条？
- [ ] Linux 每个 `NotifyNotification*` 都 `g_object_unref`、每个 `GError*` 都 `g_error_free`？
- [ ] Linux `destroy` 返回前退订事件总线并 `notify_uninit`，没有留下 D-Bus 回调？
- [ ] 负载缺字段 / 不是合法 JSON 时安静降级，不崩？
- [ ] 平台类型仍然只出现在内部头与对应平台 `.cpp` 里（公共头不含 `<windows.h>` / `<libnotify/notify.h>`）？
- [ ] Windows 气泡文案超长时截断，不溢出 `NOTIFYICONDATAW` 的定长缓冲？
- [ ] Linux 的 `sound` 只作为 hint 处理，README 写清“不保证有声/静音”？
- [ ] Windows 隐藏图标注册了 `NIF_MESSAGE` + `uCallbackMessage`，点击能进 `NIN_BALLOONUSERCLICK` 分支？
- [ ] 点击打开的目标只来自最近一次**成功截屏**通知，失败通知与通用通知已清空路径？
- [ ] 图片不存在时只 WARN、不弹错误框？
- [ ] Linux 动作回调不依赖 `NotifyToast::Impl` 生命周期（目标拷进 `ClickTarget`）？
- [ ] Linux `stop()` 先 quit + join GLib 主循环，再释放带动作的通知对象？
- [ ] 日志、事件主题、配置键没有跟着翻译？
- [ ] 改了事件主题/负载或列表协议？→ 同步 `document/CAPTURE.md` §3、`document/EVENT_BUS.md` §4、`document/LISTS.md` §5
