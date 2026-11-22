# saver_custom —— 图像保存（`shot.image_saver`）

> **一句话需求**：「截图想存到自己的目录，文件名按日期 + 时间自动生成，PNG 格式。」
>
> **类型**：`shot.image_saver` + `shot.configurable`
>
> 用 SDK 自带的 stb_image_write 编码 PNG，不需要 vcpkg / OpenCV；是"换保存策略"
> 类插件的最小完整样板。

## 1. 它做什么

把采集流水线处理完的 BGRA8 图像保存成 PNG：

```text
capture.request → 采集 → 图像处理链 → save()
                                      ├─ 目录：配置项 directory（空 = 当前目录）
                                      ├─ 文件名：配置项 filename_pattern 展开本地时间
                                      ├─ 同名自动加 _1/_2，绝不覆盖
                                      └─ PNG（RGBA，stb_image_write）
```

实现要点：

- **按 stride 逐行**把 BGRA8 转成连续 RGBA（负 stride / 行尾填充都正确），再交给 stb；
- 写文件用 `std::ofstream` + stb 的 `_to_func` 回调：MSVC 的 ofstream 支持宽字符路径，
  非 ASCII 目录不会失败（stb 的 from-file 接口在 Windows 上走 ANSI 代码页）；
- `directory`/`basename` 是契约里的**本次覆盖参数**：宿主传空时用插件配置；
- 成功时把**最终绝对路径**写回 `path`；缓冲不足返回 2（不截断）。

## 2. 能力 / 事件 / 插件形态

| 名 | 说明 |
| --- | --- |
| `shot.image_saver` | `save(self, image, directory, basename, path, path_size)` 在采集 worker 线程调用 |
| `shot.configurable` | 2 个配置项，设置页自动渲染 |
| 依赖 | 仅核心 SDK（stb 在 `third_party/include`），不需要 OpenCV |
| metadata id | `example.saver_custom` |

> **与内置保存插件的关系**：宿主 `image_saver` 插件先加载，流水线按加载顺序取第一个
> 可用的 `shot.image_saver`。要让本示例的保存策略生效，需要在设置页禁用内置保存插件
> （`image_saver.main`），否则截图仍走内置保存器。

## 3. 配置项

| key | kind | 默认 | 说明 |
| --- | --- | --- | --- |
| `directory` | PATH | 空 | 输出目录；空 = 当前工作目录；目录不存在时自动创建 |
| `filename_pattern` | STRING | `shot_{yyyy}{MM}{dd}_{HH}{mm}{ss}` | 文件名模板（**不含扩展名**，扩展名固定 `.png`） |

模板记号（在保存时展开成本地时间）：

| 记号 | 含义 | 例 |
| --- | --- | --- |
| `{yyyy}` | 四位年份 | 2026 |
| `{MM}` | 两位月份 | 11 |
| `{dd}` | 两位日期 | 22 |
| `{HH}` | 两位小时（24 小时制） | 13 |
| `{mm}` | 两位分钟 | 05 |
| `{ss}` | 两位秒 | 42 |

未知记号原样保留（可以当分隔符）；模板为空时回退成 `shot`。
例模板：`{yyyy}-{MM}-{dd}/shot_{HH}{mm}{ss}` 会生成 `2026-11-22/shot_130542.png`
（`/` 会被当成目录分隔符，`create_directories` 自动建多级目录）。

## 4. 多语言 key

`plugin.name` / `plugin.description` / `config.directory.*` / `config.filename_pattern.*`，
在 `src/custom_saver_plugin.cpp` 的 `kLangTables` 里，中英各一张。

## 5. 目录

```text
saver_custom/
├── CMakeLists.txt
├── metadata.json
├── include/
│   ├── plugin_entry.h           # ABI 胶水数据结构
│   └── custom_saver_plugin.h    # CustomSaverPlugin：配置快照 + save()
├── src/
│   ├── plugin_entry.cpp         # 唯一导出符号 + 模块表 + ABI 回调
│   └── custom_saver_plugin.cpp  # 语言表、路径/模板展开、stb PNG 编码
```

## 6. 构建

```bat
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DSHOT_SDK_ROOT=<SDK 根>
cmake --build build
:: 产物：build/bin/plugins/saver_custom.dll
```

也可以从 SDK 里直接拷工程：`cmake -DEXAMPLE=saver_custom -DDEST=<目录> -P <SDK>/tools/new_plugin.cmake`。

## 7. 自检

```bat
<宿主安装目录>\Plugin-shot.exe --test-plugin build\bin\plugins\saver_custom.dll --json-out selfcheck.json
```

期望 `result = pass`、`summary.fail = 0`；自检会在隔离目录里真实调用一次 `save`，
并检查 PNG 落盘、路径回写与配置项读回。

## 8. 安装与手工验收

1. 关闭宿主，把 DLL 复制到宿主 `bin/plugins/`；
2. 设置页把内置保存插件（`image_saver.main`）禁用，重启宿主；
3. 在本插件的配置里选一个空目录、把模板改成 `{yyyy}{MM}{dd}_{HH}{mm}{ss}`；
4. 截一张图，确认目录里出现对应命名的 PNG，且尺寸/内容正常；
5. 连续截两张验证同名时出现 `_1` 后缀（不覆盖）。

## 9. 可改点

- 再加格式：把 `encodePng` 换成按配置选 `stbi_write_png/jpg/bmp`（参考 `templates/image_saver`）；
- 文件名模板：增加 `{index}`（需要自己维护计数器）或 `{title}`（从事件/配置取）；
- 保存后动作：在 `save` 末尾把路径发布到自己的事件主题（订阅方做上传/索引）；
- 目录模板：允许 `directory` 里也写 `{yyyy}`，保存时一起展开。

## 10. 已知限制 / 刻意不做

- 只输出 PNG；JPEG/BMP 见 `templates/image_saver`。
- 不实现"另存为"UI；契约只传 directory/basename 覆盖参数。
- 不处理并发：`save` 由宿主串行调用，同一实例不会重入。
- 不做图片去重/哈希；同名检测只按文件名。
