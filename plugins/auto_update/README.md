# auto_update —— Windows x64 便携包自动更新插件（`shot.configurable`）

插件 id：`auto_update.main`；能力：仅 `shot.configurable`（Generic 插件，无
`ui_provider`）；平台：**仅 Windows**（HTTP 传输使用 libcurl/schannel；非 Windows 在
CMake 里用 `SHOT_PLUGIN_SKIPPED` 跳过，Linux/macOS 构建不受影响）；metadata
`requires: ["core>=0.3.0"]`。

用户方案：更新整个 Windows x64 便携包（宿主 exe + `plugins/` + `files/` + `scripts/`）。
默认自动检查、自动下载并校验暂存；用户点托盘或设置页的「重启并安装更新」后才安装；
`auto_install_on_exit` 默认关闭，开启时普通退出后由助手应用、不自动重启，下次启动生效。
更新源是用户自己的 Alist/OpenList（默认 `https://alist.1class.top/PlugFoundry`），
不做旧 0.3.0 包迁移；当前版本首次携带 `PlugFoundryUpdater.exe` 后，后续版本才能自更新。

## 1. 目录与职责

```text
plugins/auto_update/
├── CMakeLists.txt            # 插件 DLL + 独立 helper 可执行目标 + vcpkg 依赖
├── metadata.json             # auto_update.main / shot.configurable / core>=0.3.0
├── README.md
├── include/
│   ├── plugin_entry.h        # ABI 胶水用的 PluginEntry/PluginInstance/state_of
│   ├── auto_update_config.h  # 三个 BOOL 配置项声明与原子值
│   ├── auto_update_plugin.h  # 插件实例：start/stop、i18n、事件订阅
│   ├── update_engine.h       # 工作线程、状态机、持久化与通知去重
│   ├── update_status.h       # UpdatePhase/UpdateStatus 与 update_status_list 条目 JSON
│   ├── update_state_store.h  # state.json 模型、容错读取与原子写
│   ├── update_release.h      # 解析出的可更新版本（版本号/URL/大小/SHA-256）
│   ├── update_feed.h         # Alist/OpenList API 客户端（fs/list、fs/get、清单/回退）
│   ├── update_feed_internal.h# 查询内部操作 FeedOperations/DirEntry（仅插件内部）
│   ├── update_url.h          # HTTPS/loopback 策略与 URL 校验（libcurl CURLU）
│   ├── update_http.h         # libcurl 文本/文件下载（Range 续传、TLS 校验）
│   ├── update_http_internal.h# curl easy/响应头/取消/安全配置共用小工具
│   ├── update_downloader.h   # 下载 + SHA-256 校验 + 严格解包到 stage
│   ├── update_zip.h          # 更新包 ZIP 严格解包适配层（miniz）
│   ├── update_zip_paths.h    # ZipEntry 与 ZIP 条目路径安全规则 ZipPathRules
│   ├── update_helper.h       # 把助手复制到临时目录并写 plan.json 启动
│   ├── update_publisher.h    # 所有列表/事件/通知协议 JSON 发布
│   ├── update_lang.h         # zh-CN/en-US 语言表与 notify.main 文案
│   ├── update_version.h      # 严格 semver 解析/比较
│   ├── update_paths.h        # 数据目录、状态/暂存/备份路径、原子写与时间
│   └── update_text.h         # UTF-8/UTF-16 转换
├── src/
│   ├── plugin_entry.cpp      # 唯一导出 shot_module_entry + 配置回调 + ABI
│   ├── auto_update_plugin.cpp# 生命周期、事件订阅、配置转发
│   ├── auto_update_config.cpp
│   ├── update_engine*.cpp    # 核心 / 检查 / 下载 / 安装（按关注点拆分）
│   ├── update_feed.cpp       # 更新源版本选择入口（resolveLatest/resolveVersion）
│   ├── update_feed_ops.cpp   # 目录分页、fs/get、update.json/回退解析
│   ├── update_url.cpp        # CURLU 解析 + HTTPS/loopback/降级策略
│   ├── update_http.cpp       # libcurl 文本请求（POST/GET、逐跳重定向校验）
│   ├── update_http_download.cpp # 文件下载（Range/Content-Range/进度/取消）
│   ├── update_downloader.cpp # .part 续传/SHA-256/stage 替换
│   ├── update_zip.cpp        # miniz 解包 + 符号链接/上限/布局校验
│   ├── update_zip_paths.cpp  # 条目路径规范化/穿越/保留名/重复冲突规则
│   ├── update_helper.cpp     # 助手临时目录/计划文件/CreateProcessW
│   ├── update_publisher.cpp  # 协议发布（lists.add/remove、update.*、notify.request）
│   ├── update_lang.cpp       # 两张语言表 + target=notify.main 条目
│   ├── update_status.cpp / update_state_store.cpp / update_paths.cpp
│   ├── update_text.cpp / update_version.cpp
└── helper/
    ├── updater_main.cpp      # PlugFoundryUpdater.exe 入口（wmain）
    ├── updater_plan.h/.cpp   # plan.json 严格读取
    ├── updater_files.h/.cpp  # Win32 错误/路径/重试/命令行引号小工具
    └── updater_app.h/.cpp    # 等父进程退出→备份→增量覆盖→回滚→重启→日志/结果
```

第三方依赖全部来自 vcpkg（根 `vcpkg.json` 增加 `miniz` / `picosha2` / `curl`）：

| 依赖 | 用途 | 说明 |
| --- | --- | --- |
| `miniz` | ZIP 读取、DEFLATE 解压、CRC32 | 插件只保留路径/符号链接/大小/布局安全校验适配层，不手写解压 |
| `picosha2` | SHA-256 | header-only；下载包完整性校验、清单摘要格式确认 |
| `curl` | HTTPS/HTTP 传输 | Windows 默认 schannel（系统证书校验、主机名校验保持开启）、代理、Range；`CURLOPT_PROTOCOLS_STR` 限制协议；重定向由本插件逐跳解析 Location 并交给 `UrlPolicy` 校验，显式禁止 HTTPS→HTTP 降级 |
| `nlohmann-json` | JSON | 语言表、状态、API 响应、计划/结果文件 |

静态混合布局下根 `bin/` 仍然零第三方 DLL：curl/miniz/zlib/picosha2/nlohmann 全部静态
链进 `auto_update.dll`；`PlugFoundryUpdater.exe` 只依赖系统 CRT/Win32（不链接 curl/miniz）。
加载：`plugins/auto_update.dll` 平铺，助手 `PlugFoundryUpdater.exe` 与宿主 exe 同目录。

## 2. 构建与验证

```bash
# 宿主仓库内（Windows 默认静态混合布局）
cmake --preset release
bash tools/verify/build.sh --target PlugFoundryUpdater
bash tools/verify/build.sh --target auto_update
# 或全量 bash tools/verify/build.sh
```

单独打包校验（不覆盖 `dist/` 现有发布包）：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File tools\package\make_host_package.ps1 `
  -Version 0.3.0 -OutDir build\verify\package-test
```

产物：`build\Windows\bin\plugins\auto_update.dll` 与
`build\Windows\bin\PlugFoundryUpdater.exe`。`make_host_package.ps1` 把助手列为必需项，
并在 `-OutDir` 同时生成 `update.json`（字段见 `tools/package/README.md`）。

离线测试（不启动宿主）：

- mock Alist HTTP 服务器 + 临时 `PLUGFOUNDRY_DATA_DIR` 可验证检查/下载/续传/校验/解包；
- `PlugFoundryUpdater.exe <plan.json>` 可直接独立测试：`parent_pid=0` 跳过等父进程，
  用真实 `stage/` 与临时 `install_dir` 验证增量覆盖、失败回滚、日志与 `result.json`；
- 注意 shell 环境变量 `PLUGFOUNDRY_UPDATE_FEED` 只应为测试启动的宿主进程设置，不要
  写进用户环境变量；生产默认源为 HTTPS 且不可通过更新源内容降级为 HTTP。

## 3. 配置项（`shot.configurable`）

| key | kind | 默认 | 说明 |
| --- | --- | --- | --- |
| `auto_check` | BOOL | `"1"` | 启动 30 秒后自动检查一次，此后每 24 小时检查；关闭后仍可手动 `update.check` / 托盘「检查更新」 |
| `auto_download` | BOOL | `"1"` | 发现新版本后自动下载、SHA-256 校验并解包暂存；关闭时状态 `available`、action=`download`，用户点「下载更新」才下 |
| `auto_install_on_exit` | BOOL | `"0"` | 暂存就绪时普通 `app.quit` 由助手应用（relaunch=false），不自动重启、下次启动生效；默认关，因此默认路径始终需要用户点击「重启并安装更新」 |

- 所有值都是字符串：`"1"/"0"`（`"true"/"false"` 大小写不敏感也接受），存盘键
  `auto_update.main/<key>`（落盘/回灌归宿主）。
- `label` / `tooltip` 是文案 key：`config.<key>.label` / `config.<key>.tooltip`，
  宿主原样放进 `config_list`，设置页按 `display("auto_update.main", key)` 解析。

## 4. 列表与事件协议

### 4.1 `update_status_list`（插件贡献，唯一条目 `id:"status"`）

通过 `lists.add` 发布（owner 由宿主注入），**状态一变立即整条 upsert** 并触发宿主
`lists.changed`。JSON 数组快照里只有一条：

```json
{
  "id": "status",
  "state": "idle|checking|up_to_date|available|downloading|ready|installing|error",
  "current_version": "0.3.0",
  "latest_version": "0.4.0",
  "last_checked_at": 1790000000,
  "action": "none|download|install",
  "progress": 42,
  "message": "可选错误/详情文本"
}
```

- `current_version` 来自 CMake 注入的 `PLUGFOUNDRY_VERSION`（根工程 `PROJECT_VERSION_STRING`）；
- `last_checked_at` 每次检查结束（成功或失败）写当前 Unix 秒并持久化到 `state.json`，
  重启保留；从未检查为 0；
- `progress`（0..100）只在 `downloading`/`ready` 时出现；`message` 只在错误/详情非空时出现；
- `action` 是下一步可执行动作：`download`（available / 下载失败可重试，或暂存失效的 error）、
  `install`（ready；安装启动失败仍可重试的 error）；`none` 其余状态（含 `downloading`/`installing`）。

状态机要点：

- 检查中 `checking`（action=none）；检查失败：如果已有合法暂存 → 保持 `ready`/`install`，
  如果此前已知新版本 → `available`/`download`，否则 `error`/`none`，`message` 写原因；
- 下载/解包/校验失败 → `error`，保留 `latest_version` 且 action=`download` 可重试，
  `message` 写原因；`last_error`/`last_error_stage` 持久化；
- 安装助手启动失败 → `error`，暂存有效时 action=`install` 可重试；
- 助手应用失败会在下次启动由 `result.json` 读到，状态为 `error`、action 仍为 `install`
  （暂存未被破坏时）并通知一次 failed；
- 自动检查遇到 `ready` 状态且更新源有更高版本时，按新版本重新进入下载流程（旧 stage
  不匹配会被清除）。

### 4.2 事件

| 主题 | 方向 | 负载 | 说明 |
| --- | --- | --- | --- |
| `update.check` | 任意插件/托盘/CLI/用户 → auto_update | 空/任意（忽略） | 入队手动检查；检查成功发 `update.checked`，失败发 `update.failed` |
| `update.action` | 托盘/设置页/CLI → auto_update | 空 | 按当前 `status.action` 执行：`download` → 下载暂存；`install` → 启动助手并发布 `app.quit` 重启安装；`none` 忽略并记日志 |
| `update.checked` | auto_update → 所有 | `{"status":"up_to_date|available","current":"0.3.0","latest":"0.4.0或空串"}` | 检查完成（没有更新时 latest 为空串） |
| `update.failed` | auto_update → 所有 | `{"stage":"check|download|extract|install|...","reason":"..."}` | 任何阶段失败均发布（自动/手动检查都发；通知另按规则） |
| `notify.request` | auto_update → notify | `{"owner":"auto_update.main","id":"update.available|update.ready|update.failed","title":"最终文本","body":"最终文本"}` | 与 notify 的通用通知协议对齐 |
| `app.quit` | auto_update → 宿主（显式安装时） | 空 | 先启动助手成功，再发布；助手等待父进程退出后安装并重启 |

### 4.3 `cli_command_list` 别名

```json
{"list":"cli_command_list","owner":"auto_update.main","items":[
  {"id":"update-check","event":"update.check","data":"",
   "expect":["update.checked"],"fail":["update.failed"],"timeout_ms":60000}
]}
```

即 `PlugFoundry.exe --update-check`：发布 `update.check`，命中 `update.checked` 打印负载
并以 0 退出，命中 `update.failed` 以 1 退出，超时 60 秒。别名只在插件加载时存在；
一次性 CLI 模式在 `update.checked` 后立即退出，不依赖其后的自动下载完成。

### 4.4 `tray_command_list` 贡献

| id | label（i18n key） | event | order | 说明 |
| --- | --- | --- | --- | --- |
| `update.check` | `update.tray.check`（检查更新 / Check for updates） | `update.check` | 900 | 固定项 |
| `update.action` | `update.tray.download`（下载更新）或 `update.tray.install`（重启并安装更新） | `update.action` | 910 | 仅 `action` 为 `download`/`install` 时 upsert；`none` 时 `lists.remove` |

label 是文本 key，托盘按 `display("auto_update.main", label)` 解析（本插件自己的语言表）。

### 4.5 通知（与 notify-dev 对齐）

- `lists.add` 到 `notify_type_list`（owner `auto_update.main`）注册三种类型：

```json
{"list":"notify_type_list","owner":"auto_update.main","items":[
  {"id":"update.available","label":"notify.auto_update.available.label",
   "tooltip":"notify.auto_update.available.tooltip","default_enabled":true,"order":100},
  {"id":"update.ready","label":"notify.auto_update.ready.label",
   "tooltip":"notify.auto_update.ready.tooltip","default_enabled":true,"order":110},
  {"id":"update.failed","label":"notify.auto_update.failed.label",
   "tooltip":"notify.auto_update.failed.tooltip","default_enabled":true,"order":120}
]}
```

- label/tooltip 是文本 key，按 `notify.main` 的 `i18n_list` 解析；因为
  `shot::I18n::loadTables` 默认 `target` 是自己，插件还额外 `lists.add` 到
  `i18n_source_list`（owner=`auto_update.main`, `target:"notify.main"`）发布以下 6 个
  key 的 `zh-CN` / `en-US` 文本（每项 `{"id","texts":{"zh-CN":"...","en-US":"..."},"target":"notify.main"}`）：
  `notify.auto_update.available.label/.tooltip`、`notify.auto_update.ready.label/.tooltip`、
  `notify.auto_update.failed.label/.tooltip`；
- 运行时通过 `notify.request` 发布 `title`/`body` 的**当前语言最终文本**（自己的语言表
  提供 `update.notify.*` 模板，拼接版本号/原因，正文过长截断到安全长度并清洗 UTF-8）；
- 触发与防刷屏：
  - `update.available`：发现新版本，按版本在会话内只通知一次；
  - `update.ready`：下载、SHA-256、解包校验并替换 stage 完成后按版本只通知一次；
  - `update.failed`：手动 `update.check` 失败、下载/解压/校验失败、安装助手启动失败、
    更新助手上次安装失败（下次启动读 `result.json` 时通知一次）。**后台自动检查离线/失败
    不弹 failed 通知**，只更新状态 `message`/`last_error` 并记 WARN 日志。

## 5. 更新源与协议（Alist / OpenList）

- 默认 base URL：`https://alist.1class.top/PlugFoundry`；环境变量
  `PLUGFOUNDRY_UPDATE_FEED` 可覆盖（测试用
  `http://127.0.0.1:<port>/PlugFoundry` 或 `http://localhost:<port>/PlugFoundry`）。
  仅当 env 覆盖为 loopback HTTP 时允许 HTTP；默认与生产始终 HTTPS。URL 语法解析/校验
  使用 libcurl `curl_url` API；拒绝 userinfo、片段（`#`）、非 http(s) 协议。
- API 端点从更新源 origin 派生：`POST <origin>/api/fs/list`，body
  `{"path":"<basePath>","password":"","page":1,"per_page":100,"refresh":false}`（自动翻页，
  最多 20 页/5000 条）；`POST <origin>/api/fs/get`，body
  `{"path":"<版本目录>/<文件名>","password":""}`，取 `data.raw_url`。
- 所有 API 响应必须 `HTTP 200` + 合法 JSON 对象 + `code==200` + `data` 对象；返回 HTML、
  非 JSON、非 200、`code!=200`、空 `raw_url` 等都转成明确中文错误（错误里带 path 与
  响应开头片段，不把 HTML 猜成数据）。
- 版本选择：列出 basePath 根目录，只考虑 `is_dir=true` 且目录名为 `vX.Y.Z` 或 `X.Y.Z`
  （严格三位十进制 semver）的目录，取严格大于当前宿主版本的最高版本；非 semver 目录与
  旧版本目录（含 `v0.1.0`）忽略；没有更高版本 → `up_to_date`。
- 版本目录：先列目录，若存在 `update.json` 则经 `fs/get` 取 raw_url 并 GET 解析
  （上限 512 KiB）：
  ```json
  {"schema":1,"version":"0.4.0","published_at":"...","notes":"...",
   "assets":{"win64":{"url":"PlugFoundry-0.4.0-win64.zip","size":123,"sha256":"..."}}}
  ```
  校验 `schema==1`、`version` 严格等于目录版本、`size` 在 1..200 MiB、`sha256` 为 64 位
  hex。`assets.win64.url` 若是相对值，只允许安全单层文件名且必须存在于版本目录列表中；
  若是 http(s) URL 同样过 HTTPS/loopback 策略（生产只允许 HTTPS）。
- 回退（没有 `update.json`）：要求版本目录同时存在 `PlugFoundry-<版本>-win64.zip` 与
  同名 `.sha256`；zip 大小取目录条目 `size`（1..200 MiB），`.sha256` 经 `fs/get` 取
  raw_url 并 GET，解析第一段空白前 token 为 64 位 hex 摘要；zip 的 raw_url 同样经
  `fs/get` 获取并校验协议。缺任一文件或格式非法 → 明确报错。
- 重定向：libcurl 传输入口逐跳关闭自动跳转，每跳解析 `Location` 并交给
  `UrlPolicy::resolveRedirect`；最多 10 跳；任何 HTTPS→HTTP 降级都被拒绝（生产/测试均
  拒绝）。伪装、HTML 重定向等非法目标直接失败。
- 证书校验：libcurl + 系统 schannel，`CURLOPT_SSL_VERIFYPEER=1`、
  `CURLOPT_SSL_VERIFYHOST=2`，绝不设置忽略证书/主机名的选项；`CURLOPT_PROTOCOLS_STR`
  生产只允许 `https`（测试 loopback 才允许 `http,https`）；不设置 `CURLOPT_FOLLOWLOCATION`。
- 需要说明的历史现状：`raw_url` 可能指向 `https://gh-proxy.com/github.com/...` 之类
  代理地址（v0.1.0 旧资产），只要最终 URL 是合法 HTTPS 即可跟随；不依赖 `/d`、`/p`
  匿名下载端点（当前该站匿名会 401）。

## 6. 下载、校验与暂存

数据目录：环境变量 `PLUGFOUNDRY_DATA_DIR` 优先，否则 `%LOCALAPPDATA%\PlugFoundry`。

```text
<data>/updates/
├── state.json                  # last_checked_at/latest_version/staged_version/staged_sha256/
│                               # staged_size/last_error/last_error_stage/last_reported_result_at
├── result.json                 # 助手最近一次安装结果（助手写、下次启动插件读）
├── updater.log                 # 助手追加日志
├── backups/<version>-<时间戳>-<pid>/   # 覆盖前备份（回滚源）
└── <version>/
    ├── PlugFoundry-<ver>-win64.zip       # 校验通过的压缩包
    ├── PlugFoundry-<ver>-win64.zip.part  # 下载中/网络失败保留的续传文件
    ├── stage.tmp/                        # 解包临时目录（成功后改名 stage）
    └── stage/                            # 待安装目录（顶层 PlugFoundry.exe/PlugFoundryUpdater.exe/plugins/）
```

- 下载：`curl` 写 `.part`；若已有 `0 < size < expected` 的 `.part` 发送 `Range: bytes=<size>-`，
  206 且 `Content-Range` 起始匹配 → 追加；服务端忽略 Range 返回 200 → 截断从头下载；
  416 / Content-Range/Content-Length 与续传不匹配 → 删除 `.part` 整包重下一次；
  网络中断保留 `.part` 供下次续传。也支持 Manifest 的 `size`/`Content-Length` 校验与
  取消检查（每块检查）。
- 校验：完成大小必须等于预期且 >0、≤200 MiB；用 picosha2 流式计算 SHA-256 并与清单/
  `.sha256` 比较；续传拼接导致 hash 不匹配会删除 `.part` 从零重下一次，仍不匹配则失败。
  校验通过的 `.part` 改名为正式压缩包。
- 解包：使用 miniz 读取 ZIP/解压 DEFLATE/校验 CRC；适配层额外强制执行：
  - 只允许 stored(0)/deflate(8)、未加密（ZIP64 由 miniz 处理）、拒绝符号链接/特殊
    文件/Windows 重解析点；
  - 路径先把 `\` 统一成 `/`（兼容 Windows .NET 打包器的条目名）再拒绝绝对路径、盘符/ADS
    （`:`）、`..`/`.`、空组件、Windows 非法字符、保留设备名、组件尾点/尾空格；
    大小写不敏感拒绝重复路径与文件/目录冲突；
  - 上限：条目数 20000、单文件解压 256 MiB、总计 512 MiB；解压失败/超限/取消清理
    `stage.tmp`；
  - 兼容打包脚本的单顶层目录 `PlugFoundry-<ver>-win64/`（剥掉）与平铺布局；最终强制
    校验顶层存在 `PlugFoundry.exe`、`PlugFoundryUpdater.exe` 与 `plugins/` 目录。
- 成功后才替换旧 `stage/`，并把 `staged_version`/`staged_sha256`/`staged_size` 持久化；
  重启后插件会验证 `stage/` 结构并保留 ready 状态。

## 7. 更新助手 `PlugFoundryUpdater.exe`

独立控制台 exe（由插件以 `CREATE_NO_WINDOW` 启动），只做文件事务、不联网、不弹 UI、
不请求 UAC。

### 7.1 启动流程（`update_helper.cpp`）

1. 校验 `stage/` 结构；定位安装目录（`GetModuleFileNameW(nullptr)` 所在目录）；
2. 把 `<安装目录>\PlugFoundryUpdater.exe` 复制到
   `%TEMP%\PlugFoundryUpdater-<pid>-<tick>\PlugFoundryUpdater.exe`（避免覆盖自身被锁）；
3. 写 `plan.json`（UTF-8，字段见 §7.2）到同一临时目录；
4. `CreateProcessW(helperTemp, "helperTemp" "plan.json", ..., CREATE_NO_WINDOW)` 启动；
5. 成功后插件把状态置 `installing`/action=none 并持久化；显式安装再发布 `app.quit`
   触发宿主正常退出（`auto_install_on_exit` 路径直接在 `app.quit` 回调里同步启动，
   relaunch=false、不再发布 `app.quit`）。

### 7.2 计划文件 `plan.json`

```json
{
  "schema": 1,
  "parent_pid": 12345,
  "install_dir": "D:\\Apps\\PlugFoundry",
  "stage_dir": "C:\\Users\\me\\AppData\\Local\\PlugFoundry\\updates\\0.4.0\\stage",
  "backup_dir": "C:\\Users\\me\\AppData\\Local\\PlugFoundry\\updates\\backups\\0.4.0-20261219-180000-12345",
  "log_path": "C:\\Users\\me\\AppData\\Local\\PlugFoundry\\updates\\updater.log",
  "result_path": "C:\\Users\\me\\AppData\\Local\\PlugFoundry\\updates\\result.json",
  "relaunch": true,
  "wait_timeout_ms": 120000,
  "version": "0.4.0"
}
```

`parent_pid=0` 表示跳过等待父进程退出（独立测试入口）；`wait_timeout_ms=0` 时助手按
120000ms 处理；`relaunch=false` 不重启（退出时应用）。`version` 用于日志/结果。

### 7.3 助手事务（`helper/updater_app.cpp`）

1. **等待父进程退出**：`OpenProcess(SYNCHRONIZE)` + `WaitForSingleObject`（默认 120s，
   超时失败并写 `stage:"wait"`）。
2. **预检**：stage/安装目录存在、顶层结构完整、安装目录与 stage 不相同、stage 不包含
   符号链接/重解析点/非常规文件、目标文件路径安全；目标为目录/重解析点/只读文件或
   父路径不是目录时在修改前失败并写 `stage:"validate"`。
3. **备份**：把所有将覆盖的已存在目标文件复制到 `backup_dir/<相对路径>`（共享冲突
   短暂重试）；失败写 `stage:"backup"`，此时未修改任何安装文件。
4. **增量覆盖**：按 stage 文件逐个 `CopyFile` 到目标同目录临时文件再
   `MoveFileExW(MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)`（对文件锁重试 12 次
   × 150ms）；保留安装目录里不在 stage 中的用户额外文件/插件/脚本；不整目录删除。
5. **失败回滚**：任一步失败时逆序恢复已覆盖文件（从 backup 复制回）并删除本次新增
   文件、尝试删除本次创建的空目录；写 `result.json`（`ok:false, stage:"apply", reason`）
   与日志，退出码 1。
6. **成功**：`relaunch=true` 时以安装目录为工作目录启动
   `<install_dir>\PlugFoundry.exe`；重启失败不撤销文件事务，但记录 `launched:false`
   与 `warning`；`relaunch=false` 不重启。写 `result.json`（`ok:true`, `applied_files`,
   `backup_dir`, `finished_at`, `launched`, `warning`）与日志，退出码 0。
7. **日志**：`<data>/updates/updater.log` 追加 UTF-8 文本，记录每个阶段/失败原因/回滚结果。
   **结果**：`result.json` 原子写（临时文件 + MoveFileEx）；下次启动插件读取并日志/状态
   /通知（同一 `finished_at` 只处理一次）。

测试入口：直接 `PlugFoundryUpdater.exe <plan.json>`，`parent_pid=0` 跳过等待；可用临时
目录构造 stage/install 验证成功、回滚（例如锁定目标文件使替换失败）与重启。

## 8. 多语言（zh-CN / en-US）

- 自己的语言表 `kLangTables`（`update_lang.cpp`）：`plugin.name`、
  `plugin.description`、6 个配置 label/tooltip、3 个托盘 label、6 个 notify 类型
  label/tooltip、通知标题/正文模板（`update.notify.available.*` / `ready.*` / `failed.*`）；
- 额外 `i18n_source_list` 条目（`target:"notify.main"`）覆盖上述 6 个 `notify.auto_update.*`
  key，供 notify 插件的类型开关与设置页解析；
- 日志固定中文，报告/事件主题/配置键不翻译；`message` 中的错误原因以中文技术细节为主。

## 9. 线程、降级与安全检查

- 所有网络/哈希/解压/文件准备在工作线程执行；宿主事件回调（`update.check` /
  `update.action`）只入队/唤醒；`app.quit` 回调里的 `auto_install_on_exit` 只做少量
  文件复制与 `CreateProcessW`，不等待子进程、不联网。
- `stop()`：退订事件总线 → 置取消标记唤醒工作线程 → `join` → 释放发布器与语言表；
  curl 传输回调/进度回调、picosha2 分块循环、miniz 解包回调、等待锁重试都会检查取消；
  curl 的 connect(10s)/low-speed(30s) 超时保证阻塞网络调用的上界。
- 老宿主/缺失事件总线：`shot::EventBus`/`shot::I18n` 安静降级；函数返回 false 时记 WARN，
  不崩溃、不阻塞宿主加载。宿主未提供 `shot.configurable` 时使用默认值。
- 状态文件/temp/backup 路径均使用宽字符文件系统 API，支持中文用户名；
  `PLUGFOUNDRY_DATA_DIR` 用于测试隔离。
- 安全边界：TLS 证书/主机名验证保持开启；仅 loopback 测试源允许 HTTP；禁止 HTTPS→HTTP
  降级；更新包先大小+SHA-256 校验、再严格解包路径/符号链接/上限/布局校验；安装前备份、
  失败回滚；不做自动提权（无写权限时明确失败/回滚，不弹 UAC）；不执行更新清单里的
  任意命令/脚本。

## 10. 刻意不做的事

| 不做 | 原因 |
| --- | --- |
| 后台静默覆盖安装 | 用户方案要求安装由用户点击「重启并安装更新」确认；只有可选的 `auto_install_on_exit` 在退出时应用 |
| 自动提权 / UAC | 用户明确拒绝；安装目录无写权限时失败并回滚 |
| 增量二进制补丁 / 差分下载 | 更新包就是完整便携包，下载校验整包 SHA-256，简单可靠 |
| 支持旧 0.3.0 包无助手迁移 | 用户方案接受：第一版带 helper 的包安装后未来才能自更新 |
| 支持 HTTP 更新源/跳过证书校验 | 安全方案要求 HTTPS（仅 env loopback 测试例外） |
| 使用 `/d`、`/p` 下载端点 | 当前 Alist 匿名请求会 401，统一走 `fs/get raw_url` |
| 自动清理全部历史版本下载目录 | 仅保留必要文件便于排错/续传；备份目录保留供回滚排查 |
| 在全局 `host.log` 里记录完整 raw_url 查询参数 | raw_url 可能带签名；日志只记版本/大小/主机等 |
