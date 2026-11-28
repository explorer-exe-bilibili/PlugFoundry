# example.timestamp_watermark —— 时间戳水印（Lua processor 脚本）

> 一句话需求：**截图落盘前，在角落画一条半透明背景条和当前时间。**

- **类型**：processor 脚本（`provides: ["shot.image_processor"]`，`scope: capture.pipeline`）
- **运行方式**：宿主原生插件 `script.host` 加载，**不需要编译、不需要 C++ SDK**
- **文件**：`metadata.json`（身份/配置/i18n）+ `main.lua`（实现）；整个目录拷进脚本根即可
- **依赖**：`script_host` 插件 + 时间 API `host.time.*`（见「限制」第 1 条；旧宿主自动回落）

## metadata.json 字段

| 字段 | 值 | 说明 |
| --- | --- | --- |
| `id` | `example.timestamp_watermark` | 脚本 id = 目录名；会进配置键/列表条目 id/i18n key，发布后不要改 |
| `provides` | `["shot.image_processor"]` | 声明后必须定义全局 `process(img)`，否则脚本加载失败 |
| `scope` | `capture.pipeline` | 只影响设置页插件树分组，不影响执行顺序 |
| `order` | `50` | 同一流水线里多个 processor 脚本的执行顺序（小者先跑） |
| `config` | 10 项 | 见下表；`enabled` 由运行时统一加，不要自己写进脚本配置 |
| `i18n` | zh-CN / en-US | 脚本名、描述与配置项显示名；查不到时回退 metadata 原文 |

## 可配置项

| key | 类型 | 默认值 | 说明 |
| --- | --- | --- | --- |
| `enabled` | bool | `1` | 运行时统一开关（停用 = 不加载该脚本） |
| `position` | enum | `bottom-right` | `top-left` / `top-right` / `bottom-left` / `bottom-right` / `custom` |
| `x` / `y` | int | `24` / `24` | `position=custom` 时背景条左上角坐标（像素，原点=图片左上） |
| `margin` | int | `24` | 四角位置距图片边缘的像素数 |
| `font_size` | int | `32` | 文字像素高度（8..256） |
| `format` | string | `%Y-%m-%d %H:%M:%S` | `host.time.format` 的格式串（strftime 风格），不要含换行 |
| `background` | bool | `1` | 是否画半透明背景条（关掉时文字直接画在图上，白字在浅色截图上可能看不清） |
| `background_alpha` | int | `150` | 背景条不透明度 0..255（0 = 全透明，255 = 纯黑） |
| `fallback_text` | string | `PlugFoundry` | 宿主没有 `host.time` 时画它占位（日志会 WARN 一次） |

配置存盘键：`script.host/example.timestamp_watermark/<key>`，重启宿主后保持。

## 安装

把整个目录拷进用户的**脚本根**（不是 `plugins/`）：

```text
<宿主 exe 目录>/scripts/example.timestamp_watermark/
```

脚本根按以下顺序确定：`PLUGFOUNDRY_SCRIPTS_DIR` 环境变量 → `<exe 目录>/scripts`。
装好后重启宿主，或对已在运行的宿主发一次重载：

```bash
PlugFoundry.exe --publish script_host.reload
```

设置页「插件」页签的「脚本插件（script.host）」子组里会出现本脚本，勾选即启用；
配置项出现在「常规」页签的 `script.host` 分区。

## 验证

**A. 加载/配置自检（不启动常驻宿主，隔离数据目录）**

```bash
PLUGFOUNDRY_SCRIPTS_DIR="<脚本根>" \
  PlugFoundry.exe --test-plugin <宿主目录>/plugins/script_host.dll \
                  --json-out build/verify/lua-examples/timestamp_watermark.json --keep-data
```

看 `result=pass` / `exit 0`；隔离目录的 `logs/host.log` 里应有
`脚本已启用: 时间戳水印（example.timestamp_watermark v1.0.0）` 与
`timestamp_watermark: host.time 可用…`（旧宿主则是 WARN + fallback）。

**B. 真实截图（隔离数据目录）**

```bash
PLUGFOUNDRY_DATA_DIR=<隔离数据目录> PLUGFOUNDRY_SCRIPTS_DIR="<脚本根>" \
  PlugFoundry.exe --publish capture.request --expect capture.done --fail capture.failed \
                  --timeout-ms 60000
```

日志锚点：`timestamp_watermark: process #1 <宽>x<高> position=... text=...`，
以及流水线的 `已保存 ...（N 个处理器生效）`；打开 `capture.done` 里的 `path`
能看到右下角的时间戳与半透明背景条。

## 限制（v1 脚本运行时）

1. **时间 API 是新增能力**：`host.time.now()` / `host.time.format(fmt[, epoch])`。
   `script_host` 较旧（没有 `host.time`）时脚本不报错，但只画 `fallback_text`
   占位并在日志 WARN —— 要真实时间请升级宿主（或按「何时改用原生插件」处理）。
2. **没有文字测量 API**：背景条宽度按字宽估算（ASCII ≈ 0.58em，CJK ≈ 1em），
   极端字体/长文本可能文字贴边或略超条宽；像素级排版请写原生插件。
3. **`process` 在流水线 worker 线程同步执行**：只画一小块区域（本脚本），不要在
   `process` 里做全图循环或同步 HTTP，否则拖慢整条截图链路。
4. **没有文件监听**：改 `main.lua` / `metadata.json` 后要 `script_host.reload` 或重启。
5. `img` 对象只在 `process(img)` 期间有效，不能存到全局下次用。
6. 关闭背景条时文字颜色固定白色，浅色截图上对比度不足；需要描边/阴影等效果
   请改用原生 `image_processor`（可完全控制像素）。

## 什么时候改用原生插件

| 情况 | 建议 |
| --- | --- |
| 只是想加一行时间/日期水印 | **本脚本**（改 `format` 即可） |
| 需要描边、阴影、渐变、任意角度旋转、精确排版/字体 | 原生 `image_processor`（SDK `demos/watermark` / `templates/image_processor`） |
| 要在全图逐像素调色、降噪、缩放、换像素格式/尺寸 | 原生插件（脚本不能改图像结构） |
| 需要在保存前写文件/编码、或临时文件名参与水印 | 原生 saver/processor |

更多对照见 SDK `docs/PLUGIN_TYPES.md` §1「先 Lua 后 C++」。
