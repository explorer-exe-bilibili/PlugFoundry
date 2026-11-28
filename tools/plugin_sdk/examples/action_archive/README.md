# action_archive —— 事件动作 + 配置项（Generic 插件）

> **一句话需求**：「截图保存后，按日期目录把图片移动/复制归档。」
>
> **类型**：Generic（`shot.configurable` + 订阅 `capture.done`，不实现任何具名能力）
>
> 这是 `examples/` 里**纯数据/事件动作**的完整样板：零图像能力、零第三方依赖，
> 事件回调只入队，真正的文件操作在自己的 worker 线程里做。

## 1. 它做什么

每次截图落盘后，把保存插件写回的文件移进（或复制到）`<归档根>/YYYY-MM-DD/`：

```text
截图.png ──capture.done──► 事件回调（只入队）
                              │
                              ▼
                       归档 worker 线程
                         ├─ 建 <根>/2026-11-14/
                         ├─ 重名 → 截图_1.png、截图_2.png
                         ├─ move：rename 优先；失败回退 copy + 删除源文件
                         └─ copy：只复制，原文件保留
```

设计要点：

- **事件回调不做文件 IO**：宿主事件分发线程被阻塞会拖慢所有插件；回调只解析
  `capture.done` 的 `path`、拷进入队缓冲并唤醒 worker（队列上限 64，满了丢新并 WARN）。
- **默认根为空 = 源文件所在目录**：不配置时行为是"就地按日期整理"，不会把用户文件
  移到意外位置。
- **不覆盖同名文件**：依次尝试 `name`、`name_1`、`name_2`……最多 1000 次。
- **move 优先 rename**（同卷原子且快）；跨卷/被占用时回退 `copy_file + remove`；
  任何一步失败都只 WARN 并**保留原文件**。
- **停止顺序**：先退订（不再有新任务）→ 置停止标记并唤醒 worker → 等已入队任务做完
  → join。这样"截图刚落盘就被禁用插件"时不会丢那张图的归档。

## 2. 能力 / 事件 / 插件形态

| 名 | 说明 |
| --- | --- |
| `shot.configurable` | 2 个配置项（根目录、move/copy） |
| `capture.done` | 订阅主题；负载 `{"path","width","height","processors"}`，本插件只读 `path` |
| metadata id | `example.action_archive` |
| 宿主包装 | 只声明 `shot.configurable` 的纯订阅者，靠 metadata 才按 `PluginType::Generic` 加载 |

## 3. 配置项

| key | kind | 默认 | 说明 |
| --- | --- | --- | --- |
| `directory` | PATH | 空 | 归档根目录；空 = 源文件所在目录；`options = "directory"` 让设置页弹"选目录" |
| `mode` | ENUM | `mode.move` | 候选值 `mode.move｜mode.copy`（候选值本身是 i18n key） |

## 4. 多语言 key

`plugin.name`（日期归档示例）/ `plugin.description` / `config.directory.*` /
`config.mode.*` / `mode.move` / `mode.copy`，在 `src/action_archive_plugin.cpp` 的
`kLangTables` 里，中英各一张。

## 5. 目录

```text
action_archive/
├── CMakeLists.txt
├── metadata.json
├── include/
│   ├── plugin_entry.h            # ABI 胶水数据结构
│   └── action_archive_plugin.h   # 插件状态：配置 + 队列 + worker 线程
└── src/
    ├── plugin_entry.cpp          # 唯一导出符号 + 模块表 + ABI 回调
    └── action_archive_plugin.cpp # 语言表、capture.done 解析、worker 归档逻辑
```

## 6. 构建

```bat
:: 在 vcvars64.bat 环境里；SDK 根用 -DSHOT_SDK_ROOT 指定
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DSHOT_SDK_ROOT=<SDK 根>
cmake --build build
:: 产物：build/bin/plugins/action_archive.dll
```

也可以从 SDK 里直接拷工程：`cmake -DEXAMPLE=action_archive -DDEST=<目录> -P <SDK>/tools/new_plugin.cmake`
（`examples/fetch.ps1 -Name action_archive` 只取这一个示例）。

## 7. 自检

```bat
<宿主安装目录>\PlugFoundry.exe --test-plugin build\bin\plugins\action_archive.dll --json-out selfcheck.json
```

期望 `result = pass`、`summary.fail = 0`，插件类型 `generic`。自检会真实发布一条
`capture.done`，隔离数据目录的日志里能看到归档确实发生。

## 8. 安装与手工验收

1. 关闭宿主，把 `build/bin/plugins/action_archive.dll` 复制到宿主 `bin/plugins/`；
2. 启动宿主，设置页把「归档根目录」选到一个空目录（或留空用源目录）；
3. 截一张图，确认 `<根>/<今天日期>/` 里出现该文件；
4. 把 `mode` 改成 `mode.copy` 再截一张：原位置与新目录各有一份；
5. 对同一秒内连续两张截图检查是否出现 `_1` 后缀（不覆盖）。

## 9. 可改点

- 目录策略：把 `currentDateFolder()` 换成 `YYYY/MM/DD` 多级、按星期或按应用名分目录；
- 归档动作：`archiveOne()` 里改成"复制 + 生成缩略图 + 写 CSV 索引"；
- 触发条件：除 `capture.done` 外再订阅自己的热键/托盘事件（见 `action_tray_hotkey`）；
- 配置项：加一个"保留天数"INT，在 worker 里顺带清理旧目录（注意只删自己建的目录）。

## 10. 已知限制 / 刻意不做

- 日期取"处理时刻"的本地时间（`localtime_s` / `localtime_r`），不是文件系统的
  创建时间；截图刚落盘就到，误差在秒级。
- 跨卷 move 是 `copy + 删除`，不是原子操作；复制成功但删源失败时保留两份并 WARN。
- 不做内容去重/哈希、不按星期/月份分多级目录、不做保留期清理：都是策略问题，
  需要时在 `archiveOne()` 里加。
- 只依赖 `capture.done`：没有保存插件时根本不会有这个事件，本插件安静待着。
- 队列上限 64 条，极端情况下会丢任务并 WARN（正常一次截图只有一条事件）。
