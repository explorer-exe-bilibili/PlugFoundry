# tools/package —— 发行物料打包

只放"把构建产物变成可发布 zip"的脚本；构建与验证脚本在 `tools/verify/`。

| 脚本 | 产物 |
| --- | --- |
| `make_host_package.ps1` | `dist/PlugFoundry-<版本>-win64.zip` + `.sha256` + `update.json`（宿主便携包与自动更新版本清单） |

SDK 的三个 zip（核心包 / OpenCV 叠加包 / Pipeline 叠加包）由 CMake 目标 `package_sdk` 生成，见
`cmake/package_sdk.cmake` 与 `document/README_SDK.md`。

## 1. 便携包新增内容（自动更新）

`make_host_package.ps1` 把 `bin/` 根目录的 **`PlugFoundryUpdater.exe`** 作为必需项打进
便携包顶层（与 `PlugFoundry.exe` 同目录）。它由 `plugins/auto_update/CMakeLists.txt`
里的独立可执行目标 `PlugFoundryUpdater` 生成，不是插件 DLL，不注册进
`metadata.json`；缺少它时脚本直接报错拒绝打包。

为什么必需：自动更新安装时，插件先把助手复制到 `%TEMP%`，再退出宿主；助手从临时
目录运行，执行"等待父进程退出 → 备份 → 增量覆盖 `stage/` 文件 → 失败回滚 → 可选
重启"。这样安装目录里的旧版助手自身也能被新版覆盖。更新包为完整 Windows x64
便携包（宿主 exe + `plugins/` + `files/` + `scripts/`），采用增量覆盖保留用户额外
放进安装目录的文件，不整目录删除。

`update.json` 与 zip 同目录生成（UTF-8 无 BOM，字段固定）：

```json
{
  "schema": 1,
  "version": "0.3.0",
  "published_at": "2026-12-19T10:00:00Z",
  "notes": "",
  "assets": {
    "win64": {
      "url": "PlugFoundry-0.3.0-win64.zip",
      "size": 7358192,
      "sha256": "<64 位小写 hex>"
    }
  }
}
```

- `notes` 可用 `-Notes "..."` 传入（默认空串）；
- `assets.win64.url` 是版本目录内的 zip 文件名（相对于版本目录），也可由发布方改为
  HTTPS 绝对 URL；`size` 是 zip 字节数，`sha256` 与 `.sha256` 文件第一段一致；
- 脚本不改 `dist/` 里其它既有发布物；验证时请用 `-OutDir build/verify/...` 指向
  gitignored 目录，避免覆盖现有 `dist/` 包。

## 2. 自动更新更新源发布布局

默认更新源根：`https://alist.1class.top/PlugFoundry`（测试时可用环境变量
`PLUGFOUNDRY_UPDATE_FEED` 指向 `http://127.0.0.1:<port>/PlugFoundry` 或
`http://localhost:<port>/PlugFoundry`；只有环境变量覆盖且为 loopback 时才允许 HTTP，
生产默认强制 HTTPS）。更新源部署为 Alist/OpenList，其 API：

- `POST <origin>/api/fs/list`（body：`{"path":"<basePath>","password":"","page":1,"per_page":100,"refresh":false}`）；
- `POST <origin>/api/fs/get`（body：`{"path":"<版本目录>/<文件名>","password":""}`，取 `data.raw_url`）。

每次发布把以下文件放进更新源根 `PlugFoundry/` 下的一个版本目录：

```text
PlugFoundry/
├── v0.3.0/                    # 目录名可以是 v0.3.0 或 0.3.0（严格 semver，取高于当前宿主版本的最高目录）
│   ├── PlugFoundry-0.3.0-win64.zip
│   ├── PlugFoundry-0.3.0-win64.zip.sha256
│   └── update.json            # 首选清单；缺失时插件回退找 zip + 同名 .sha256
└── v0.4.0/
    ├── ...
    └── update.json
```

发布步骤（本地 Windows 示例）：

```bat
:: 1. Release 构建（含更新助手与 auto_update 插件；Windows 默认静态混合布局）
cmake --preset release
bash tools/verify/build.sh

:: 2. 在临时目录试打并校验（不覆盖 dist 现有发布物）
powershell -NoProfile -ExecutionPolicy Bypass -File tools\package\make_host_package.ps1 ^
  -Version 0.3.0 -Notes "自动更新首个版本" -OutDir build\verify\package-test

:: 3. 正式打包
powershell -NoProfile -ExecutionPolicy Bypass -File tools\package\make_host_package.ps1 ^
  -Version 0.3.0 -Notes "自动更新首个版本"

:: 4. SDK 三个 zip（core / opencv / pipeline）
cmake --build build\Windows --target package_sdk
```

把第 3 步的 zip、`.sha256`、`update.json` 上传到更新源的版本目录（如
`PlugFoundry/v0.3.0/`）。`update.json` 里的 `assets.win64.url` 默认就是 zip 文件名，
无需改写；若改用 CDN 绝对 HTTPS URL，需同步改清单并保证下载大小/SHA-256 一致。

更新源校验：插件只接受 HTTPS 的 API 与 `raw_url`（测试 loopback 例外），逐跳禁止
HTTPS→HTTP 降级；APIs 返回 HTML/非 JSON/`code!=200`/空 `raw_url`、清单 `version` 与
目录版本不一致、大小超过 200 MiB、SHA-256 不匹配、ZIP 含路径穿越/符号链接等都会
作为明确错误进入状态与日志。打包脚本只生成物料，不负责上传更新源。

## 3. 发布前检查

- `dist/` 下三个 SDK zip 都有对应 `.sha256`；宿主便携包同时有 `.zip`、`.zip.sha256`
  与 `update.json`；
- 便携包解压到**干净目录**后能 `PlugFoundry.exe --publish capture.request --expect capture.done
  --fail capture.failed` 落盘（或插件齐全时用 `--capture` 别名；不依赖构建目录）；
- 便携包顶层存在 `PlugFoundry.exe`、`PlugFoundryUpdater.exe`、`plugins/`、`files/`、
  `scripts/`，且 `bin/` 根目录零第三方 DLL；
- `--update-check` 别名在测试更新源下返回 `update.checked`，失败时返回 `update.failed`；
- SDK 核心包在没有 vcpkg 的机器上能 `cmake` 构建 `templates/generic`；
- `document/PLUGIN_TEST.md` 里的自检命令在新包上跑通。
