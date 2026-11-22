# example.mosaic_sensitive —— 敏感区域马赛克（Lua processor 脚本）

> 一句话需求：**截图落盘前，把右下角（或指定矩形）的敏感信息打成马赛克。**

- **类型**：processor 脚本（`provides: ["shot.image_processor"]`，`scope: capture.pipeline`）
- **运行方式**：宿主原生插件 `script.host` 加载，**零编译、不需要 C++ SDK**
- **文件**：`metadata.json` + `main.lua`；整个目录拷进脚本根即可
- **依赖**：只需要 `script_host` 插件（v1 的基础能力，无额外 API）

## metadata.json 字段

| 字段 | 值 | 说明 |
| --- | --- | --- |
| `id` | `example.mosaic_sensitive` | 脚本 id = 目录名；发布后不要改 |
| `provides` | `["shot.image_processor"]` | 必须定义全局 `process(img)` |
| `scope` | `capture.pipeline` | 设置页插件树分组（不影响执行顺序） |
| `order` | `100` | 处理器链顺序：比时间戳水印（50）晚跑 |
| `config` | 7 项 | 见下表 |
| `i18n` | zh-CN / en-US | 名称、描述、配置项显示名 |

## 可配置项

| key | 类型 | 默认值 | 说明 |
| --- | --- | --- | --- |
| `enabled` | bool | `1` | 运行时统一开关 |
| `region` | enum | `bottom-right` | `bottom-right`（右下角矩形）/ `bottom-strip`（底部整条）/ `custom`（自定义矩形） |
| `width` | int | `420` | 区域宽（右下角 / 自定义） |
| `height` | int | `160` | 区域高（全部模式） |
| `x` / `y` | int | `0` / `0` | `region=custom` 时的区域左上角（像素） |
| `block` | int | `16` | 马赛克色块边长（2..128，越大越糊） |

区域会被**夹到图片边界内**（右下角模式在小图上自动缩小；自定义模式越界部分裁掉），
所以配置改大也不会让脚本报错。配置存盘键：`script.host/example.mosaic_sensitive/<key>`。

## 安装

```text
<宿主 exe 目录>/scripts/example.mosaic_sensitive/
```

装好后重启宿主，或对运行中的宿主发 `Plugin-shot.exe --publish script_host.reload`。
设置页「插件」页签的「脚本插件（script.host）」子组勾选启用，配置在「常规」页签的
`script.host` 分区。

## 验证

**A. 加载/配置自检**

```bash
PLUGIN_SHOT_SCRIPTS_DIR="<脚本根>" \
  Plugin-shot.exe --test-plugin <宿主目录>/plugins/script_host.dll \
                  --json-out build/verify/lua-examples/mosaic_sensitive.json --keep-data
```

**B. 真实截图**

```bash
PLUGIN_SHOT_DATA_DIR=<隔离数据目录> PLUGIN_SHOT_SCRIPTS_DIR="<脚本根>" \
  Plugin-shot.exe --publish capture.request --expect capture.done --fail capture.failed \
                  --timeout-ms 60000
```

日志锚点：`mosaic_sensitive: process #1 <宽>x<高> region=bottom-right rect=... block=16`；
打开 `capture.done` 的 `path`，右下角区域应是明显色块（默认 420×160、块 16）。

## 限制（v1 脚本运行时）

1. **只能改像素**：不能缩放/裁剪/换格式；马赛克块基于现有像素，不做解码再编码。
2. **区域必须落在图内**：脚本自己夹边界，`img:mosaic` 本身越界会返回失败。
3. **`block` 的语义**：块边长大于区域边长时按区域边长处理（宿主原语行为）。
4. **同步执行**：`process` 在流水线 worker 线程跑；全屏马赛克会明显拉长截图耗时，
   本示例默认只处理右下角一小块。
5. **没有文件监听**：改脚本后 `script_host.reload` 或重启；`img` 不能存到全局。
6. 脚本只做"矩形马赛克"，不做人脸/OCR 识别——需要识别请写原生插件或串外部工具。

## 什么时候改用原生插件

| 情况 | 建议 |
| --- | --- |
| 固定区域打码/隐私遮蔽 | **本脚本**（改 `region`/`block` 即可） |
| 需要自动识别人脸/文字/证件区域再打码 | 原生插件（第三方库/模型，脚本没有网络/库能力） |
| 全图重滤镜、降噪、缩放、旋转、换像素格式 | 原生 `image_processor` |
| 需要把打码后的图另存/上传到别处 | 脚本可发事件交给动作脚本/原生插件，或直接写原生 saver |

更多对照见 SDK `docs/PLUGIN_TYPES.md` §1「先 Lua 后 C++」。
