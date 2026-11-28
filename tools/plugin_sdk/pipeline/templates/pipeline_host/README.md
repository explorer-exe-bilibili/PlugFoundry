# {{PLUGIN_NAME}} —— pipeline_host 模板

> 模板作者：{{OWNER}}
>
> 这是 **pipeline SDK 叠加包**（`plugfoundry-pipeline-sdk-<版本>-win64.zip`）里的
> `pipeline_host` 模板：一条"什么都不依赖宿主私有头"的最小流水线插件。
> 更完整的说明见叠加包根目录的 `README.md`。

这个模板演示一条流水线插件的最小闭环，**宿主完全不知道这条流水线存在**：

| # | 演示内容 | 代码位置 |
| --- | --- | --- |
| ① | 订阅自己的请求事件（默认 `<plugin-id>.pipeline.request`） | `src/pipeline_host.cpp` 的 `start()` / `onRequest()` |
| ② | 用 `shot.host.capabilities` 的 `count`/`get` 借子插件能力表 | `runChildWorkers()` |
| ③ | worker 线程 + 有界队列（回调只入队，满则丢弃并 WARN） | `enqueue()` / `workerLoop()` |
| ④ | 发布结果事件（`.pipeline.done` / `.pipeline.failed`） | `publishDone()` / `publishFailed()` |
| ⑤ | `destroy` 停线程 + 退订事件总线（可重复调用） | `stop()` / `plugin_entry.cpp` |

它不实现宿主的任何具名能力（`metadata.json` 里 `interfaces: []`），而是声明
`role: "pipeline_host"` + `consumes: ["<plugin-id>.worker"]`：宿主据此把子插件排在
本插件之前加载，并在运行期通过 broker 把子插件的能力表和实例指针交过来。
"子插件"是谁由你决定 —— 模板假设它实现 `{{PLUGIN_ID}}.worker` 接口（示例 ABI 见
`include/pipeline_host.h` 的 `ChildWorkerV1`，约定函数第一个参数是 `self`）。

---

## 1. 生成工程

用核心 SDK 的脚手架生成（模板不在 `<SDK>/templates/` 里，要显式给 `-DTEMPLATES_DIR`）：

```bat
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"

"D:\src\cmake\bin\cmake.exe" ^
    -DTEMPLATE=pipeline_host ^
    -DTEMPLATES_DIR=C:\sdk\plugfoundry-sdk-0.3.0-win64\pipeline\templates ^
    -DDEST=%USERPROFILE%\src\acme_pipeline ^
    -DPLUGIN_ID=acme.pipeline ^
    -DPLUGIN_NAME="ACME 流水线" ^
    -DPLUGIN_DESCRIPTION="演示一条事件驱动的流水线插件" ^
    -DVERSION=1.0.0 ^
    -DOWNER="ACME" ^
    -P C:\sdk\plugfoundry-sdk-0.3.0-win64\tools\new_plugin.cmake
```

也可以直接拷本目录（不改占位符会被 CMake 提前拦下并提示）；手工拷时把
`CMakeLists.txt` / `metadata.json` / 源码里的 `{{TARGET}}`、`{{PLUGIN_ID}}`、
`{{PLUGIN_NAME}}`、`{{VERSION}}` 全改成实际值。

## 2. 构建

```bat
:: Release（Debug 把 CMAKE_BUILD_TYPE 换成 Debug、换一个构建目录）
"D:\src\cmake\bin\cmake.exe" -S %USERPROFILE%\src\acme_pipeline ^
    -B %USERPROFILE%\src\acme_pipeline\build ^
    -G Ninja -DCMAKE_BUILD_TYPE=Release ^
    -DSHOT_SDK_ROOT=C:\sdk\plugfoundry-sdk-0.3.0-win64
"D:\src\cmake\bin\cmake.exe" --build %USERPROFILE%\src\acme_pipeline\build
```

产物：`build\bin\plugins\acme_pipeline.dll`（Linux 为 `.so`），metadata 已贴在 DLL 尾部。
构建失败先看输出里 `ValidatePluginMeta` 的报错（abi / consumes 语法 / requires 版本）。

## 3. 装进宿主

1. 关掉宿主；
2. 把 `build\bin\plugins\acme_pipeline.dll` 复制到宿主的 `plugins\` 目录
   （开发机是 `build\Windows\bin\plugins\`，发布包是 `bin\plugins\`）；
3. 启动宿主。插件管理页里能看到 `{{PLUGIN_NAME}}`（id `{{PLUGIN_ID}}`，role
   `pipeline_host`）；
4. 用宿主日志确认这一行：`[{{TARGET}}] 流水线就绪：...`。

> 只装本插件、没有子插件时流水线也能跑：`providers` 会是 0，`result` 为 0。
> 要看到真正的"借表调用"，需要再写一个实现 `{{PLUGIN_ID}}.worker` 的子插件
> （把它的接口表函数第一个参数接 `self`、第二个参数接 `input`）。

## 4. 触发：`--publish` / `--expect`

宿主自 0.2.0 起带通用 CLI：`--publish <topic> [--data <json>] [--expect <topic>]`。
流水线插件的典型验证（在宿主 `bin\` 目录里执行）：

```bat
:: 发一条请求，等结果事件打印 JSON（默认超时 60000 ms）
PlugFoundry.exe --publish acme.pipeline.pipeline.request ^
               --data "{\"request_id\":\"r1\",\"value\":3}" ^
               --expect acme.pipeline.pipeline.done ^
               --timeout-ms 10000

:: 期望失败事件（把子插件故意写成返回负数时用）
PlugFoundry.exe --publish acme.pipeline.pipeline.request ^
               --data "{\"request_id\":\"r2\",\"value\":-1}" ^
               --expect acme.pipeline.pipeline.failed --timeout-ms 10000
```

> 主题名 = `{{PLUGIN_ID}}` + `.pipeline.request/.done/.failed`。生成工程后先确认
> `src/pipeline_host.cpp` 顶部的三个主题常量与 metadata 的 id 对得上。

成功时 `--publish` 会打印一行结果事件负载并 exit 0，例如：

```json
{"owners":"","providers":0,"request_id":"r1","result":0,"value":3}
```

（装了子插件后 `providers`/`owners`/`result` 会有实际值。）

## 5. 改成你自己的流水线

按这个顺序改，基本不会漏：

1. **身份**：`metadata.json` 的 `id` / `name` / `version` / `requires`，以及
   `src/plugin_entry.cpp` 里 `kPipelineHost` 的 `id` / `name` / `version`（两处必须一致）；
2. **事件契约**：`src/pipeline_host.cpp` 顶部的 `kRequestTopic` / `kDoneTopic` /
   `kFailedTopic`，以及 `handleRequestEvent()` 解析的字段（模板只用 `request_id` /
   `value`；真实流水线换成自己的请求字段）；
3. **子插件接口**：`include/pipeline_host.h` 的 `kChildIfaceId` / `ChildWorkerV1`。
   **这份头要在你的流水线插件和子插件之间共享**（子插件实现它并在 metadata
   `interfaces` 里声明；本插件在 metadata `consumes` 里声明同一个 id）；
4. **处理逻辑**：`process()` / `runChildWorkers()`。真实流水线里这里换成
   "借采集插件抓图 → 借处理器插件处理 → 借保存插件落盘"之类的步骤 ——
   每一步都是 `count` + `get` + 用 `ref.self` 调用能力表，与模板一致；
5. **失败语义**：`capture`/`save` 这类阶段名按你的流水线定义；结果事件负载保持
   "一行 JSON、字段稳定"，调用方（托盘命令 / `--expect` 脚本）才能解析；
6. **多语言（可选）**：流水线插件的名字/描述/失败原因若要跟宿主语言切换，按
   核心 SDK 的 `docs/I18N.md` 用 `shot::I18n` 发布语言表（模板为了离线编译最小化，
   没有引入语言表，失败原因是英文短语）。

新写一条流水线（而不是改模板）时，建议直接复制整个生成后的工程，把第 1、2 步换成
新流水线的身份/主题，再实现第 4 步。一个 DLL 里也可以放多条流水线：`kEntries[]` 加一项、
`metadata.plugins[]` 加一条，`create(index)` 按索引区分（见 `include/plugin_entry.h`）。

## 6. 注意事项

- **不要**通过 broker 缓存能力表：子插件可能被热禁用/热启用，缓存会拿到失效的
  `self`/`table`。模板每条请求现查，开销很小。
- **不要**在事件回调里做重活：回调跑在宿主 main 线程，阻塞会拖住所有插件。按模板
  只做"拷贝 + 入队"。
- `destroy` / `stop()` 必须**先退订、再停线程、最后 join**，并且可重复调用 ——
  宿主在禁用/卸载插件时会走这条路径，顺序错了会踩悬空回调。
- `metadata.consumes` 只是**声明与展示**：它让宿主保证加载顺序，并在**禁用本插件（入口）**
  时先确认、一并禁用它的阶段子插件（`consumes` 命中的、只被它使用的已加载提供者）；
  反向禁用子插件不级联、不被拒绝（软依赖，本插件运行期要自己报失败）；
  但不会阻止你越权访问 —— 同进程插件本来就共享地址空间，安全边界不在这里。
- 本模板只用 `plugin_api.h` + `shot_plugin_helpers.h` + 标准库 + SDK 内置的
  nlohmann-json，**不需要 vcpkg / OpenCV**。要抓屏/落盘时，借子插件（`shot.screen_capture`
  等）即可，不要在流水线插件里直接调平台 API。
