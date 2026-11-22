# example.tray_capture_action —— 托盘 / 热键截图入口（Lua 动作脚本）

> 一句话需求：**给截图加一个托盘菜单项和一个全局热键，点一下/按一下就截一张图。**

- **类型**：动作脚本（`provides: []`，不碰图像；只贡献列表 + 发事件）
- **运行方式**：宿主原生插件 `script.host` 加载，**零编译、不需要 C++ SDK**
- **文件**：`metadata.json` + `main.lua`
- **依赖**：`script_host` 插件；托盘项由 `tray` 插件消费、热键由 `hotkey` 插件消费
  （没装这两个插件时脚本照常加载，只是入口不显示/不注册）

## 它是怎么工作的（数据形状不进 ABI）

```text
on_load()
  └─ host.lists.add("tray_command_list", [{id:"capture", label:"…",
                                           event:"example.tray_capture_action.capture"}])
  └─ host.lists.add("hotkey_list",        [{id:"capture", combo:"Ctrl+Alt+F9",
                                           event:"example.tray_capture_action.capture"}])
用户在托盘点击 / 按下热键
  └─ 宿主 publish 条目里的 event
       └─ 本脚本的 handler → host.emit("capture.request", …)
            └─ capture.pipeline 截图 → capture.done
```

脚本不直接调用其它插件、不注册 Win32/X11 热键、不改宿主 CLI——全部通过列表贡献 +
事件总线，这是脚本插件参与协作的标准姿势。脚本停用/重载时运行时自动撤回条目
（托盘项消失、热键撤销），不需要手写 `lists.remove`。

## metadata.json 字段

| 字段 | 值 | 说明 |
| --- | --- | --- |
| `id` | `example.tray_capture_action` | 脚本 id = 目录名；条目 id 会变成 `example.tray_capture_action.capture` |
| `provides` | `[]` | 动作脚本不提供契约能力 |
| `scope` | `capture.pipeline` | 设置页分组用；只影响展示 |
| `config` | 4 项 | 见下表 |
| `i18n` | zh-CN / en-US | 脚本名/描述/配置项显示名 |

## 可配置项

| key | 类型 | 默认值 | 说明 |
| --- | --- | --- | --- |
| `enabled` | bool | `1` | 运行时统一开关 |
| `tray` | bool | `1` | 是否贡献托盘命令「截图（脚本示例）」 |
| `hotkey` | bool | `1` | 是否贡献全局热键（默认 `Ctrl+Alt+F9`，用户可在设置页改） |
| `capture_mode` | enum | `fullscreen` | `fullscreen` = 整屏截图；`region` = 发空的 region 请求让 `region_selector` 弹框选 |

> v1 **没有配置热更新**：改 `tray` / `hotkey` 后要 `--publish script_host.reload`
> 或重启宿主；`capture_mode` 在下一次触发时生效。

热键条目 id 带脚本前缀（`example.tray_capture_action.capture`），用户在设置页看到/
配置的就是这个 id；脚本之间不会撞。

## 安装

```text
<宿主 exe 目录>/scripts/example.tray_capture_action/
```

装好后重启宿主，或 `Plugin-shot.exe --publish script_host.reload`。托盘菜单里会出现
「截图（脚本示例）」；设置页热键分区出现「脚本截图热键」。脚本 id 不会被宿主当 DLL
扫描——`scripts/` 是独立目录，不要放进 `plugins/`。

## 验证

**A. 加载/列表贡献自检**

```bash
PLUGIN_SHOT_SCRIPTS_DIR="<脚本根>" \
  Plugin-shot.exe --test-plugin <宿主目录>/plugins/script_host.dll \
                  --json-out build/verify/lua-examples/tray_capture_action.json --keep-data
```

保留的隔离日志里应有 `脚本已启用: 托盘/热键截图入口…`、`贡献 tray_command_list 1 条`、
`贡献 hotkey_list 1 条`。

**B. 模拟点击/按键 → 真实截图（同一进程内验证事件链路）**

```bash
PLUGIN_SHOT_DATA_DIR=<隔离数据目录> PLUGIN_SHOT_SCRIPTS_DIR="<脚本根>" \
  Plugin-shot.exe --publish example.tray_capture_action.capture \
                  --expect capture.done --fail capture.failed --timeout-ms 60000
```

日志锚点：`tray_capture_action: 来源=托盘/热键，已发布 capture.request（mode=fullscreen）`
→ `已保存 <path>（N 个处理器生效）`。托盘的鼠标点击/热键按键本身需要交互桌面，
不在自动化验证范围内（事件链路已覆盖）。

## 限制（v1 脚本运行时）

1. **不能自己注册热键**：只能贡献 `hotkey_list`，实际注册由 `hotkey` 插件做
   （Windows `RegisterHotKey`；纯 Wayland 运行期不注册，见 `hotkey` 插件文档）。
2. **托盘 label 直接写中文**：脚本贡献条目的 i18n 解析 target 固定为 `script.host`，
   跨 target 的键容易查不到；需要完整多语言托盘文案时写原生插件（`action_tray_hotkey`）。
3. **配置变化不热更新贡献**（见上）；`enabled` 是唯一的即时开关。
4. **事件回调在脚本线程串行执行**：这里只发一个事件，不做重活；不要在这里同步 HTTP
   或大文件 IO，否则会卡住其它脚本与 `process(img)`。
5. 脚本不能直接调用 `capture.pipeline` 的能力：用 `capture.request` 事件（流水线或
   其它订阅者处理）；`capture.done` 的 `processors` 计数只统计 processor 提供者。

## 什么时候改用原生插件

| 情况 | 建议 |
| --- | --- |
| 托盘/热键触发一次截图、发个自有事件 | **本脚本** |
| 需要托盘动态菜单（读状态、勾选项、图标）、常驻后台线程 | 原生插件（`shot.configurable` + 列表贡献） |
| 要自定义采集/框选交互、覆盖层 UI | 原生 `shot.ui_provider` / `region_selector` 类插件 |
| 多语言托盘文案、复杂配置校验 | 原生插件 |

更多对照见 SDK `docs/PLUGIN_TYPES.md` §1「先 Lua 后 C++」。
