# script_host v1（Lua 解释器插件）—— Lead 冻结草案

状态：2026-11-22 冻结。0.3.0 功能；不改宿主 ABI；不影响 0.2.0 发布物料。
运行时选择：**Lua 5.5（vcpkg `lua` port）**。脚本 API 与运行时解耦，后续可加 QuickJS/JS。

## 1. 形态

```
plugins/script_host/          ← 原生插件（Lua 解释器宿主）
scripts/<脚本 id>/            ← 用户脚本书写目录（发行时随包提供示例）
    metadata.json
    main.lua
```

- `script_host` 是一个普通原生插件：`id = script.host`，`role = script_host`，
  metadata `interfaces: ["shot.image_processor"]`（提供处理器能力），`consumes: []`，
  `requires: ["core>=0.2.0"]`，`abi 2.1`。
- 它在 `create` 里扫描 `scripts/`（相对宿主 exe 的 `scripts`，或 `PLUGIN_SHOT_SCRIPTS_DIR`
  覆盖，便于测试），加载脚本、贡献列表/配置；`destroy` 停掉全部脚本。
- 脚本处理器：`script_host` 对宿主只暴露**一个** `shot.image_processor` 表；内部按脚本
  `order` 依次调用，单个脚本失败 WARN 并继续（返回 0，与宿主处理器语义一致）。

## 2. 脚本包格式（v1）

`scripts/<id>/metadata.json`：

```json
{
  "schema": 1,
  "id": "upload_to_imgur",
  "name": "上传图床",
  "version": "1.0.0",
  "description": "截图后上传到图床并复制链接",
  "provides": ["shot.image_processor"],
  "scope": "capture.pipeline",
  "order": 100,
  "config": [
    { "key": "endpoint", "label": "图床地址", "type": "string", "default": "" },
    { "key": "api_key",  "label": "API Key",  "type": "string", "default": "" },
    { "key": "enabled",  "label": "启用",     "type": "bool",   "default": "1" }
  ]
}
```

- `provides`：能力接口 id 数组。v1 支持 `shot.image_processor`；纯事件/动作脚本留空。
- `scope`：可选，归属的 pipeline id（UI 分组用）；空 = 公共脚本。
- `order`：处理器链执行顺序（小的先跑）。
- `config`：脚本自己的配置项（v1 只支持 string/bool/int/float；`enabled` 由运行时统一加）。
- `main.lua` 里可以定义：
  - `function process(img) ... end`（`provides` 含 image_processor 时必须）
  - `function on_load() end` / `function on_unload() end`（可选）
  - 顶层注册：`host.on("capture.done", function(payload) ... end)` 等。

## 3. 脚本 API（v1，全局 `host` 表）

| API | 语义 |
| --- | --- |
| `host.on(topic, fn)` / `host.off(topic, fn)` | 订阅/退订事件（脚本卸载时运行时自动退订） |
| `host.emit(topic, payload)` | 发布事件（payload = 字符串，可空） |
| `host.log(level, msg)` | 日志（info/warn/error） |
| `host.lists.add(list, itemsJson)` / `host.lists.remove(list, idsJson)` | 托盘/热键/CLI/i18n 列表贡献（owner 由运行时统一填 `script.host`，item id 运行时加 `<脚本 id>.` 前缀避免冲突） |
| `host.config.get(key)` / `host.config.set(key, value)` | 宿主普通配置（低频） |
| `host.settings.get(key)` / `host.settings.set(key, value)` | 本脚本自己的配置项（对应 metadata.config） |
| `host.fs.read(path)` / `write(path, data)` / `exists(path)` / `move(src,dst)` / `mkdir(path)` / `list(dir)` | 受控文件操作：路径必须落在「数据目录 / 图片目录 / scripts 目录」内，否则返回 nil+err |
| `host.http.request(method, url, headersTable, body, timeoutMs)` → `{status, body}` | 上传/调 API；同步但运行在脚本线程，不能用于长轮询（v1 限 30s） |
| `host.timer.after(ms, fn)` → id / `host.timer.every(ms, fn)` → id / `host.timer.cancel(id)` | 定时任务（脚本卸载/重载时自动取消） |
| `host.paths.data()` / `host.paths.pictures()` / `host.paths.scripts()` | 常用目录 |
| `host.i18n.text(key, fallback)` | 取当前语言文本 |
| `host.version()` | 脚本 API 版本号（整数，v1 = 1） |

处理器脚本额外有 `img` 对象（只在 `process(img)` 调用期间有效）：

| API | 说明 |
| --- | --- |
| `img:width()` / `img:height()` / `img:stride()` / `img:channels()` | 尺寸（不可修改，宿主结构体字段只读） |
| `img:getPixel(x, y)` / `img:setPixel(x, y, argb)` | ARGB32；越界返回 nil/false |
| `img:fill(argb)` | 整图填充 |
| `img:drawRect(x, y, w, h, argb, filled)` | 矩形/边框 |
| `img:drawText(x, y, text, argb, fontSize)` | 文字（stb_truetype；中文依赖系统字体，失败返回 false+err） |
| `img:drawImage(path, x, y, w, h)` | 叠加图片（png/jpg，w/h<=0 用原尺寸） |
| `img:mosaic(x, y, w, h, block)` / `img:blur(x, y, w, h, radius)` | 马赛克/模糊（区域） |

**不支持**：修改图像尺寸/stride/格式（ABI 规定处理器只能改像素，不能改结构体字段）；
需要缩放/裁剪/换格式的，属于 saver/pipeline 职责或原生 processor。

## 4. 宿主交互（不新增 ABI）

1. **`plugin_children_list` 新只读列表**（LISTS.md 登记）：`script_host` 贡献，owner=`script.host`，
   每脚本一条：
   `{id, name, description?, version, state: loading|enabled|disabled|failed, reason?, provides?, scope?, order?}`。
   脚本加载/启停/失败/重载后更新并发 `lists.changed`。
2. **`plugin_children.set_enabled` 新事件**（EVENT_BUS.md 登记）：`{owner, id, enabled}`；
   只有 `script_host` 订阅处理（启停单个脚本），其它 owner 的条目不是它的职责。
3. **配置项**：`script_host` 动态声明 `config_list` 项（owner=`script.host`）：
   每脚本 `enabled`（BOOL）+ metadata.config 里声明的项；脚本集合变化时重建。
4. **i18n**：脚本名/描述/配置项 label 通过 `i18n_source_list`（owner=`script.host`，
   target=`script.host`）贡献，脚本可选 `i18n.json`；缺省直接用 metadata 原文。
5. **线程模型**：脚本运行时只在自己的 worker 线程跑（事件回调入队→worker 执行？）
   ——v1 简化为：事件回调在宿主 main 线程分发时**入队**，由 script_host 的脚本线程串行执行；
   `process()` 由流水线 worker 线程直接调用，内部加锁串行执行脚本处理器（与宿主"单 worker
   串行"一致）。定时器在脚本线程运行。

## 5. 文件/接口所有权（并行开发契约）

Lead 已创建：
- `plugins/script_host/CMakeLists.txt`、`metadata.json`、README（stub）
- `include/script_image.h`（ScriptImage 契约，S3 实现）
- `include/script_processor.h`（ScriptProcessor 契约，S3 实现）
- 全部源文件 stub（可编译）

**S2（核心）** 拥有：
`src/plugin_entry.cpp`（ABI 胶水：module 表、create/destroy/query_interface→ScriptProcessor）、
`src/script_host.cpp`（脚本扫描/注册/启停/热重载/错误隔离/列表与配置投影）、
`src/runtime_lua.cpp`（Lua 解释器、host API 绑定、事件/timer/配置/处理器注册）、
`include/plugin_entry.h`、`include/script_host.h`、`include/lua_runtime.h`（如需）。
可以新增 include/ 头；如需新增 .cpp 就改 CMakeLists（只加自己文件）。

**S3（处理器/图像）** 拥有：
`src/script_image.cpp`（ScriptImage 实现：像素/BGRA 处理）、
`src/image_ops.cpp`（内部图像算法：stb_image 叠加、模糊/马赛克等）、
`src/script_processor.cpp`（ShotImageProcessorV1 表 + 处理器链迭代 + 失败 WARN）。
不得改 CMakeLists/metadata/其它文件。

**接口约定**：S2 在 plugin_entry 里持有一个 `ScriptProcessor` 成员并在 create 里注册；
`query_interface` 返回 `processor.queryInterface(...)`；每次脚本集合变化后调用
`processor.setProcessors({ScriptProcessorEntry{id,label,invoke}})`（invoke 闭包调用 Lua
`process(img)`，捕获脚本 id 与 Lua 状态）。`ScriptImage` 由 S3 在 process 回调里构造并传入
闭包，闭包只在本次调用内使用。

## 6. 验收（Lead）

- `bash tools/verify/build.sh` exit 0（含 script_host target，Windows/Linux 都能编）。
- 全量构建后：`--test-plugin script_host.dll` PASS（metadata/lists/config/events 检查）。
- 真机：放一个示例脚本（如"按时间命名后移动文件"或"马赛克右下角"），设置页出现
  「脚本插件」列表与配置；启用/禁用即时生效；语法错误显示 failed+reason；重载生效。
- 回归：0.2.0 e2e 全绿；不打包（用户测试后再打）。
