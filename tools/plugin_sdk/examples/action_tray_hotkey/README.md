# action_tray_hotkey —— 纯数据贡献（零能力插件）

> **一句话需求**：「加一个托盘菜单项、一个功能热键，再给命令行一个别名——但不需要
> 任何图像/保存能力。」
>
> **类型**：Generic，且 **`metadata.interfaces` 为空数组**（不实现任何具名能力）
>
> 这个示例证明：插件不需要"会处理图像/会保存/会采集"也能有用——只贡献数据、只订阅
> 事件，宿主按 metadata 把实例包装成 `PluginType::Generic` 正常加载。

## 1. 它贡献了什么

| 列表 | 贡献 | 点击/按下后发生什么 |
| --- | --- | --- |
| `tray_command_list` | 2 条托盘命令：「发一条 ping」「关于本示例」 | 宿主托盘发布对应事件 |
| `hotkey_list` | 1 个默认组合键 `Ctrl+Alt+F9` | `hotkey.main` 注册；按下发布 ping |
| `cli_command_list` | 1 个别名 `--examples-ping` | 宿主发布 ping 并等 pong、打印负载、exit 0 |

插件自己订阅三个主题：

| 主题 | 来源 | 处理 |
| --- | --- | --- |
| `example.action_tray_hotkey.ping` | 托盘 / 热键 / CLI | 记日志 + 发布 `...pong`（CLI 的 expect 主题） |
| `example.action_tray_hotkey.about` | 托盘 | 只记日志 |
| `capture.done` | 宿主 | 只记日志（演示纯订阅者） |

**没有 worker 线程、没有文件 IO、没有窗口**：回调里只要做重活就必须转线程，这里刻意
不做重活，保持最小。

## 2. 为什么"零能力"也能加载

宿主加载插件时用 `query_interface` 逐个问能力表；一个都认不出来时：

- 如果 DLL 尾部有 metadata → 按 `PluginType::Generic` 兜底包装，照常 LOADED，
  配置项 / 事件订阅 / 列表贡献全部有效；
- 如果连 metadata 都没有 → 按"来源不明"销毁并跳过。

所以 **metadata 不是可选项**，它是这类插件的"身份证"（`docs/METADATA.md` §4.3）。

## 3. 关键代码位置

| 事情 | 位置 |
| --- | --- |
| 发布三张列表 | `src/tray_hotkey_plugin.cpp` 的 `publishContributions()` |
| 订阅/退订 | `start()` / `stop()` |
| ping → pong | `handlePing()` |
| 能力目录（只有哨兵） | `src/plugin_entry.cpp` 的 `kIfaces[]` |

列表负载用 `nlohmann::json` 构造再 `dump()`，比手写 raw 字符串更不容易把 CLI 别名的
`data`（必须是 JSON **文本**）转义写错。

## 4. 构建

```bat
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DSHOT_SDK_ROOT=<SDK 根>
cmake --build build
:: 产物：build/bin/plugins/action_tray_hotkey.dll
```

也可以从 SDK 里直接拷工程：`cmake -DEXAMPLE=action_tray_hotkey -DDEST=<目录> -P <SDK>/tools/new_plugin.cmake`。

## 5. 自检

```bat
<宿主安装目录>\PlugFoundry.exe --test-plugin build\bin\plugins\action_tray_hotkey.dll --json-out selfcheck.json
```

期望 `result = pass`、`summary.fail = 0`；报告里能看到 `metadata.type=generic`、
`list.tray_command_list` 与 `list.hotkey_list` 的贡献检查通过。

## 6. 安装与手工验收

1. 关闭宿主，把 DLL 复制到宿主 `bin/plugins/`；
2. 启动宿主：托盘菜单出现「发一条 ping」「关于本示例」；设置页热键区出现
   `example.action_tray_hotkey.hotkey.ping`（默认 `Ctrl+Alt+F9`）；
3. 点托盘「发一条 ping」→ `host.log` 出现「收到 ping（来源 tray）」与 pong 日志；
4. 按 `Ctrl+Alt+F9` → 出现「来源 hotkey」；
5. 在宿主 `bin/` 里执行：

   ```bat
   PlugFoundry.exe --examples-ping
   ```

   → stdout 打印 `{"from":"cli",...}` 的 pong 负载并 exit 0
   （实际负载以报告为准；`--examples-ping` 是插件贡献的别名，不是宿主内建命令）。

## 7. 可改点

- 把 `publishContributions()` 里的三条数据换成你自己的命令/热键/别名；
- 托盘命令的 `data` 可以带参数（JSON 对象），点击后在自己的事件里解析；
- CLI 别名的 `expect`/`fail`/`timeout_ms` 可以指向任何主题（不一定是本插件的）；
- 需要配置项时加回 `shot.configurable`（参考 `templates/generic`）——那就不再是
  "零能力"，但仍然是 Generic 插件。

## 8. 已知限制 / 刻意不做

- 热键/托盘由 `hotkey` / `tray` 插件渲染，本示例只提供数据；这两个插件没加载时数据
  只是列表里的条目，没有实际入口。
- CLI 别名在插件加载后才有；插件被禁用时 `--examples-ping` 会变成未知参数（exit 2）。
- 示例使用固定组合键 `Ctrl+Alt+F9`；设置页可以改，改后的值存
  `hotkey.main/example.action_tray_hotkey.hotkey.ping`。
- 没有 UI 反馈：ping/pong 只写日志，避免把示例做成"又一个通知插件"。
