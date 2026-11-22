# example.archive_by_date —— 按日期归档截图（Lua 动作脚本）

> 一句话需求：**每次截图保存后，把图片复制（或移动）到「归档目录/日期」子目录里。**

- **类型**：动作脚本（`provides: []`，订阅 `capture.done`）
- **运行方式**：宿主原生插件 `script.host` 加载，**零编译、不需要 C++ SDK**
- **文件**：`metadata.json` + `main.lua`
- **依赖**：`script_host` 插件；日期来自 `host.time.*`（较旧宿主回退解析文件名）

## 为什么选"归档"而不是 webhook

`host.fs.*` 实测提供 `read` / `write` / `exists` / `move` / `mkdir` / `list`
（没有 `copy`，复制用 `read + write` 实现）；而 `host.http.request` 目前**只在
Windows 实现**。归档用纯 fs 能力，Windows/Linux 都能跑，所以本示例选归档分支。
确实需要上传时：用 `host.fs.read` 读图 + `host.http.request("POST", url, headers, body)`
（仅 Windows），或者直接写原生插件（SDK `examples/action_archive` 有上传骨架）。

## 工作流程

```text
capture.pipeline 保存截图后 publish capture.done {path,width,height,processors}
  └─ 本脚本取 path（JSON 反转义）
       ├─ 日期子目录：host.time.format("%Y-%m-%d")     ← 正常路径
       │                 └ 旧宿主无 host.time 时：从文件名 shot_%Y%m%d_%H%M%S 解析
       ├─ host.fs.mkdir(<归档根>/<日期>)
       ├─ copy：host.fs.read(path) → host.fs.write(<归档根>/<日期>/<文件名>)
       │  move：host.fs.move(path, 目标)
       └─ publish example.archive_by_date.archived {ok,mode,source,dest}
```

重名时自动追加 `_1`、`_2`…（`fs.move` 目标存在会失败，所以先挑唯一名字）。

## metadata.json 字段

| 字段 | 值 | 说明 |
| --- | --- | --- |
| `id` | `example.archive_by_date` | 脚本 id = 目录名；发布后不要改 |
| `provides` | `[]` | 动作脚本 |
| `scope` | `capture.pipeline` | 设置页分组用（不影响执行） |
| `config` | 4 项 | 见下表 |
| `i18n` | zh-CN / en-US | 名称/描述/配置项显示名 |

## 可配置项

| key | 类型 | 默认值 | 说明 |
| --- | --- | --- | --- |
| `enabled` | bool | `1` | 运行时统一开关 |
| `mode` | enum | `copy` | `copy` = 原图保留；`move` = 移动（原图删除，仍会受 fs 白名单约束） |
| `destination` | path | 空 | 归档根目录；空 = `<宿主数据目录>/archive`；相对路径以数据目录为基准 |
| `folder_format` | string | `%Y-%m-%d` | 日期子目录格式（`host.time.format` 的格式串）；回退文件名日期时忽略 |

配置存盘键：`script.host/example.archive_by_date/<key>`。

## 安装

```text
<宿主 exe 目录>/scripts/example.archive_by_date/
```

装好后重启宿主，或 `Plugin-shot.exe --publish script_host.reload`。默认会在数据目录下
建 `archive/<日期>/`，可在设置页把「归档根目录」改到别处（必须在 `host.fs.*` 白名单
内：数据目录 / 系统图片目录 / 脚本目录）。

## 验证

**A. 加载/配置自检**

```bash
PLUGIN_SHOT_SCRIPTS_DIR="<脚本根>" \
  Plugin-shot.exe --test-plugin <宿主目录>/plugins/script_host.dll \
                  --json-out build/verify/lua-examples/archive_by_date.json --keep-data
```

**B. 手动触发归档（隔离数据目录，可断言事件与落盘）**

```bash
# 在隔离数据目录里放一张测试图（文件名带日期，方便旧宿主回退分支也能定位日期）
cp <任意 PNG> <隔离数据目录>/shot_20260102_030405.png

PLUGIN_SHOT_DATA_DIR=<隔离数据目录> PLUGIN_SHOT_SCRIPTS_DIR="<脚本根>" \
  Plugin-shot.exe --publish example.archive_by_date.archive_now \
                  --data '{"path":"shot_20260102_030405.png"}' \
                  --expect example.archive_by_date.archived --timeout-ms 15000
```

日志锚点：`archive_by_date: 已复制 … -> <数据目录>/archive/<日期>/shot_20260102_030405.png`；
归档目录里能看到文件，CLI 打印 `archived` 的 JSON（含 `dest`）。

**C. 真实截图链路**

```bash
PLUGIN_SHOT_DATA_DIR=<隔离数据目录> PLUGIN_SHOT_SCRIPTS_DIR="<脚本根>" \
  Plugin-shot.exe --publish capture.request --expect capture.done --fail capture.failed \
                  --timeout-ms 60000
```

截图落盘后会自动复制一份到归档目录（`capture.done` 之后执行）。

## 限制 / 平台与前置

1. **`capture.done` 的 path 不保证在 fs 白名单内**：image_saver 默认存系统图片目录
   （白名单内），用户把保存目录改到别处时 `host.fs.read/move` 会被拒绝——日志 WARN，
   截图本身不受影响。需要处理任意路径请写原生插件。
2. **复制是"读进内存再写盘"**：`host.fs.read` 单次上限 32 MiB，超大截图/批量任务
   不适合；需要流式复制写原生插件。
3. **`host.time.*` 是新增能力**：旧宿主没有时间 API 时，回退从 image_saver 默认文件名
   `shot_%Y%m%d_%H%M%S` 解析日期；文件名模板被用户改过则归档到 `unknown-date/`。
4. **`move` 会真的删原图**：默认 `copy` 更安全；改 `move` 前确认保存目录也在白名单内。
5. **事件回调同步执行**：归档小图（几 MB）可以接受；大文件/慢磁盘会拖住脚本线程，
   进而拖慢其它脚本和 `process(img)`（同一把 Lua 锁）。
6. **没有文件监听**：改脚本后 `script_host.reload` 或重启宿主。
7. `host.http.request` 仅 Windows（Linux/macOS 明确报错）——本示例不依赖它。

## 什么时候改用原生插件

| 情况 | 建议 |
| --- | --- |
| 按日期复制/移动，目录简单、图片不大 | **本脚本** |
| 大文件流式复制、批量整理、失败重试队列 | 原生插件（worker 线程 + 标准文件 API） |
| 需要上传/Webhook/HTTP 重试、跨平台网络 | 原生插件（C++/Rust；脚本 HTTP 仅 Windows） |
| 需要按 EXIF/截图元数据（窗口标题、坐标）命名 | 原生插件（脚本拿不到这些元数据） |

更多对照见 SDK `docs/PLUGIN_TYPES.md` §1「先 Lua 后 C++」。
