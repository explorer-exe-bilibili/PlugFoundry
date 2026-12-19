# processor_mosaic —— 图像处理（`shot.image_processor`）

> **一句话需求**：「截图右下角那一块打马赛克，别让我自己去糊。」
>
> **类型**：`shot.image_processor` + `shot.configurable`
>
> 纯像素处理、不依赖字体或第三方库，是"改截图像素"类插件的最小完整样板。

## 1. 它做什么

对采集流水线里的每一张 BGRA8 图像，把**视觉右下角**的一块正方形区域按块取平均：

```text
┌──────────────────────────┐
│                          │
│                  ┌───────┤
│                  │ ░ ░ ░ │  ← side = min(w,h) × region_percent%
│                  │ ░ ░ ░ │     区域内按 block_size × block_size 取平均
│                  └───────┤
└──────────────────────────┘
```

两条图像能力硬规则（`docs/CAPTURE.md` §5.3，与 `include/plugin_api/image.h`）：

- **只改像素**：不碰 `ShotImage` 的 `width/height/stride/data` 等字段；
- **按 stride 逐行寻址**：`stride` 可为负（自底向上存储）或大于 `width*4`（行尾填充）。
  本示例把"右下角"定义在视觉坐标里：`stride < 0` 时行 0 是图像底部，区域从 `y = 0`
  开始；`stride > 0` 时行 0 是顶部，区域从 `y = height - side` 开始。

## 2. 能力 / 事件 / 插件形态

| 名 | 说明 |
| --- | --- |
| `shot.image_processor` | `process(self, ShotImage*)` 在采集 worker 线程上被调用 |
| `shot.configurable` | 3 个配置项，设置页自动渲染 |
| 依赖 | 仅核心 SDK（nlohmann 由 helper 带入）；不需要 OpenCV |
| metadata id | `example.processor_mosaic` |

## 3. 配置项

| key | kind | 默认 | 范围 | 说明 |
| --- | --- | --- | --- | --- |
| `enabled` | BOOL | `1` | — | 关 = 不处理任何图像 |
| `block_size` | INT | `8` | 2~64 | 每个马赛克块的边长（像素） |
| `region_percent` | INT | `33` | 10~100 | 右下角正方形边长占图像短边的百分比 |

## 4. 多语言 key

`plugin.name` / `plugin.description` / `config.enabled.*` / `config.block_size.*` /
`config.region_percent.*`，在 `src/mosaic_processor.cpp` 的 `kLangTables` 里，中英各一张。

## 5. 目录

```text
processor_mosaic/
├── CMakeLists.txt
├── metadata.json
├── include/
│   ├── plugin_entry.h        # ABI 胶水数据结构
│   └── mosaic_processor.h    # MosaicProcessor：配置快照 + process()
├── src/
│   ├── plugin_entry.cpp      # 唯一导出符号 + 模块表 + ABI 回调
│   └── mosaic_processor.cpp  # 语言表、区域计算、块平均算法
```

## 6. 构建

```bat
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DSHOT_SDK_ROOT=<SDK 根>
cmake --build build
:: 产物：build/bin/plugins/processor_mosaic.dll
```

也可以从 SDK 里直接拷工程：`cmake -DEXAMPLE=processor_mosaic -DDEST=<目录> -P <SDK>/tools/new_plugin.cmake`。

## 7. 自检

```bat
<宿主安装目录>\PlugFoundry.exe --test-plugin build\bin\plugins\processor_mosaic.dll --json-out selfcheck.json
```

期望 `result = pass`、`summary.fail = 0`；自检会对合成的 BGRA8 图像调用 `process`
并检查结构体字段没有被改。

## 8. 安装与手工验收

1. 关闭宿主，把 DLL 复制到宿主 `bin/plugins/`；
2. 启动宿主截图一次，打开保存的图片确认右下角区域变糊；
3. 设置页把「马赛克块大小」调大/调小、把「区域占比」调到 100，各截一张对比；
4. 把 `enabled` 关掉再截一张：应与原图一致。

## 9. 可改点

- 换区域：`process()` 里的 `side/startX/startY` 改成固定矩形、鼠标附近区域或整屏；
- 换算法：块平均可换成高斯模糊、像素化、纯色遮罩（注意保持纯 std 实现）；
- 加配置：区域位置（左下/右下/居中）用 ENUM 声明，候选值本身当 i18n key；
- 加保护：如果只想遮住角落的水印，可先做一次边缘检测再决定是否处理。

## 10. 已知限制 / 刻意不做

- 只支持 BGRA8；其它像素格式返回 1（宿主只记 warn，不中断流水线）。
- 块平均是 O(区域像素) 的两遍扫描；对 4K 截图 + 大区域仍在毫秒级，不做性能优化。
- 不改变 alpha，不做羽化/渐变边缘（马赛克边界是硬的）。
- 处理顺序由宿主决定：本插件和其他 `image_processor` 按加载顺序串行处理同一张图。
