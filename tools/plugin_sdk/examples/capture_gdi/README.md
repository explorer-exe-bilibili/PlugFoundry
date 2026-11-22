# capture_gdi —— 屏幕采集示例（仅 Windows）

> **一句话需求**：「用 Windows GDI 把整个虚拟桌面抓下来，把像素交给宿主。」
>
> **类型**：`shot.screen_capture`（describe + capture 两段式能力）
>
> **平台**：仅 Windows 10/11（GDI）。非 Windows 构建时 CMake 直接跳过整个工程
> （打印提示、exit 0、不产生产物），与 `plugins/screen_capture` 的 macOS 分支同模式。

## 1. 它做什么

```text
describe() ──► ShotCaptureInfo{width,height,origin_x,origin_y,pixel_format=BGRA8}
                    │ 宿主按这个尺寸自己分配缓冲
                    ▼
capture(dst) ──► GetDC → CreateCompatibleDC/Bitmap → BitBlt(SRCCOPY|CAPTUREBLT)
                 → GetDIBits(top-down 32bpp) → 按 dst->stride 逐行写 → alpha=255
```

实现要点（每一条都对应一个真机踩过的坑）：

- **两段式**：插件从不分配图像内存，宿主分配 + 传 `ShotImage`，没有跨 DLL 所有权问题。
- **DPI**：每次 describe/capture 都临时把**当前线程** DPI 上下文提到
  `PER_MONITOR_AWARE_V2`，返回前恢复。混合 DPI 下 DPI-unaware 线程拿到的
  `GetSystemMetrics` 是 DWM 虚拟化后的逻辑尺寸，与 BitBlt 的物理像素对不上。
  用 `GetProcAddress` 动态解析该 API，老系统上缺失时安静降级。
- **负 origin**：主屏左上角不一定是 `(0,0)`，左侧/上方的副屏会让 origin 为负；
  BitBlt 的源坐标就是系统坐标，负坐标照常工作。
- **CAPTUREBLT**：把分层窗口一起抓进来（否则被遮挡的层窗口内容会丢）。
- **alpha 置 255**：屏幕 DC 没有 alpha，留 0 会让 PNG 整张透明。
- **stride**：`GetDIBits` 只会写紧密连续的行；`stride` 为负或大于 `width*4` 时先落
  临时缓冲再逐行拷贝。`stride` 绝对值小于 `width*4` 直接拒绝，绝不越界写。
- **资源释放**：`DeleteObject` / `DeleteDC` / `ReleaseDC` 每条失败路径都成对释放。

## 2. 能力 / 平台 / 插件形态

| 项 | 值 |
| --- | --- |
| interface | `shot.screen_capture`（v1，`describe` + `capture` 都必需） |
| 平台守卫 | `CMakeLists.txt` 里 `if(NOT WIN32) → 跳过`（宿主根工程构建时 `SHOT_PLUGIN_SKIPPED`） |
| metadata id | `example.capture_gdi` |
| 依赖 | 仅核心 SDK + 系统库 `gdi32` / `user32`；不需要 OpenCV |

**和内置采集插件的关系**：宿主 `screen_capture` 插件先加载，流水线按加载顺序取
**第一个可用**的 `shot.screen_capture`。要让本示例真正参与截图，需在设置页禁用
内置采集插件（`screen_capture.main`）；否则它只是"多了一个可用的采集提供者"。
自检模式不启动流水线，会直接对 `describe`/`capture` 做行为检查。

## 3. 构建（Windows）

```bat
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DSHOT_SDK_ROOT=<SDK 根>
cmake --build build
:: 产物：build/bin/plugins/capture_gdi.dll
```

也可以从 SDK 里直接拷工程：`cmake -DEXAMPLE=capture_gdi -DDEST=<目录> -P <SDK>/tools/new_plugin.cmake`。

非 Windows 上 configure 不会失败：会打印 `capture_gdi：示例依赖 Windows GDI，当前平台跳过`
并结束（没有 DLL 产物）。

## 4. 自检

```bat
<宿主安装目录>\Plugin-shot.exe --test-plugin build\bin\plugins\capture_gdi.dll --json-out selfcheck.json
```

期望 `result = pass`、`summary.fail = 0`。自检会真实调用 `describe`（尺寸 = 物理虚拟
桌面）与 `capture`（写满缓冲、结构体字段未变、像素有内容）。**无交互桌面/远程会话
断开**时 `describe` 返回 1，相关检查会 SKIP 而不是 FAIL。

## 5. 安装与手工验收

1. 关闭宿主，把 DLL 复制到宿主 `bin/plugins/`；
2. 在设置页临时禁用内置采集插件（`screen_capture.main`，禁用入口 `capture.pipeline`
   时会先确认并级联禁用采集/保存子插件）；
3. 用 `Plugin-shot.exe --publish capture.request --expect capture.done --fail capture.failed`
   截一张图，确认落盘 PNG 尺寸 = 物理虚拟桌面；
4. 在多显示器（最好混合 DPI）机器上重复一次，确认截图完整、没有黑边/错位。

## 6. 可改点

- **光标合成**：BitBlt 之后、GetDIBits 之前用 `GetCursorInfo` + `DrawIconEx` 把光标画进
  位图（`plugins/screen_capture/src/gdi_desktop_capture.cpp` 有完整实现，注意释放
  `GetIconInfo` 返回的 `hbmMask`/`hbmColor`）。
- **只抓主屏**：`describe` 返回 `GetSystemMetrics(SM_CXSCREEN/SM_CYSCREEN)` 与 `(0,0)`。
- **区域采集**：契约 v1 只描述整个虚拟桌面；区域裁剪由流水线做（见 `pipeline_lite`）。
- **配置项**：加回 `shot.configurable`（例如 `include_cursor` BOOL），metadata 的
  `interfaces` 同步加 `"shot.configurable"`。

## 7. 已知限制 / 刻意不做

- **仅 Windows**：Linux 需要 Wayland 门户 + PipeWire 或 X11 XShm（参考
  `plugins/screen_capture` 的 Linux 后端），不在本示例范围。
- 不含光标合成、不含配置项，保持"最小可编译的 GDI 主路径"。
- 不处理 DPI 感知清单：只改线程上下文，进程级 DPI 策略仍由宿主决定。
- 不缓存虚拟桌面矩形：每次 describe 现读；分辨率变化时 capture 会检测到尺寸不匹配并
  返回 3（系统调用失败）而不是越界写。
- GDI 对 layered/透明窗口的抓取不可靠（已知系统行为，用 Ctrl+PrintScreen 之外的
  截图工具验证时要注意）。
