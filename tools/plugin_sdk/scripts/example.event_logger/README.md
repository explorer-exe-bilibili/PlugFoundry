# example.event_logger —— 事件日志助手（Lua 动作脚本）

> 一句话需求：**把截图/失败/列表变化等宿主事件写进日志，并提供一个托盘命令自测。**

- **类型**：动作脚本（`provides: []`）
- **运行方式**：宿主原生插件 `script.host` 加载，**零编译、不需要 C++ SDK**
- **文件**：`metadata.json` + `main.lua`
- **依赖**：`script_host` 插件；托盘项由 `tray` 插件消费（没有托盘插件也能加载）

## 演示了什么

| 能力 | 脚本里的写法 |
| --- | --- |
| 订阅事件 | `host.on("capture.done"/"capture.failed"/"lists.changed", fn)` |
| 发布事件 | `host.emit("example.event_logger.pong", json)` |
| 读本脚本配置 | `metadata.config` + `host.settings.get(key)`（按声明类型返回） |
| 当前语言文本 | `metadata.i18n` + `host.i18n.text("name", fallback)` |
| 贡献托盘命令 | `host.lists.add("tray_command_list", …)`（停用自动撤回） |

它适合当**调试脚本**用：想确认"截图后到底发生了什么事件、payload 长什么样"，把本
脚本放进脚本根、看宿主日志即可；也可以把它当动作脚本的起点，删掉不需要的订阅。

## metadata.json 字段

| 字段 | 值 | 说明 |
| --- | --- | --- |
| `id` | `example.event_logger` | 脚本 id = 目录名；托盘条目 id 会带前缀 |
| `provides` | `[]` | 动作脚本，不提供契约能力 |
| `scope` | `capture.pipeline` | 设置页插件树分组（只影响展示） |
| `config` | 4 项 | 见下表 |
| `i18n` | zh-CN / en-US | 脚本名/描述/配置项显示名；`host.i18n.text` 按当前语言解析 |

## 可配置项

| key | 类型 | 默认值 | 说明 |
| --- | --- | --- | --- |
| `enabled` | bool | `1` | 运行时统一开关，停用即不订阅、不贡献托盘 |
| `level` | enum | `info` | 常规事件日志级别：`debug` / `info` / `warn` |
| `prefix` | string | `event_logger` | 日志前缀（多脚本时方便 grep） |
| `log_lists` | bool | `0` | 打开后 `lists.changed` 也写日志（调试列表贡献时有用，略吵） |

## 安装

```text
<宿主 exe 目录>/scripts/example.event_logger/
```

装好后重启宿主，或 `Plugin-shot.exe --publish script_host.reload`。托盘菜单出现
「记录一次测试事件」，设置页「插件」页签脚本子组里可勾选/配置。

## 验证

**A. 加载/配置自检**

```bash
PLUGIN_SHOT_SCRIPTS_DIR="<脚本根>" \
  Plugin-shot.exe --test-plugin <宿主目录>/plugins/script_host.dll \
                  --json-out build/verify/lua-examples/event_logger.json --keep-data
```

隔离日志里应有 `脚本已启用: 事件日志助手（example.event_logger v1.0.0）` 和
`event_logger: on_load（脚本名=…）`。

**B. 事件往返（同一进程）**

```bash
PLUGIN_SHOT_DATA_DIR=<隔离数据目录> PLUGIN_SHOT_SCRIPTS_DIR="<脚本根>" \
  Plugin-shot.exe --publish example.event_logger.ping --data '{"from":"test"}' \
                  --expect example.event_logger.pong --timeout-ms 15000
```

日志锚点：`event_logger: 收到 ping #1: {"from":"test"}…`；CLI 会打印 `pong` 的 JSON
（含 `count` 与当前语言的脚本名）。

## 限制（v1 脚本运行时）

1. **事件回调在脚本线程串行执行**：这里只写日志/发事件；不要在这里同步 HTTP 或
   大文件 IO，否则卡住其它脚本与截图流水线。
2. **事件队列上限 2048**：脚本卡住时新事件会被丢弃（只 WARN 一次）；日志本身在
   宿主侧异步落盘。
3. **日志级别过滤**：宿主日志的级别设置可能过滤 `debug`；用 `info`/`warn` 更稳。
4. **订阅的是进程内事件总线**：脚本之间、插件之间都通过主题通信；主题名要写全
   （脚本贡献的列表条目事件不会自动加前缀，事件主题由脚本自己决定）。
5. **没有文件监听**：改脚本后 `script_host.reload` 或重启宿主。

## 什么时候改用原生插件

| 情况 | 建议 |
| --- | --- |
| 调试/观察事件、简单日志、轻量通知 | **本脚本** |
| 需要长期后台线程、队列、结构化日志落盘 | 原生插件 |
| 需要直接把事件转发到网络/系统通知中心 | 原生插件（HTTP 仅 Windows、通知走 `notify` 插件） |
| 需要自定义 UI 查看事件历史 | 原生 `shot.ui_provider` 插件 |

更多对照见 SDK `docs/PLUGIN_TYPES.md` §1「先 Lua 后 C++」。
