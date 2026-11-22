// Windows GDI 抓屏示例实现：只做系统调用，返回码由本文件翻译。
//
// 抓整个虚拟桌面的流水线：
//   SetThreadDpiAwarenessContext  入口先把线程 DPI 上下文提到 PER_MONITOR_AWARE_V2
//   GetSystemMetrics(SM_*VIRTUALSCREEN)  虚拟桌面矩形（物理像素）
//   GetDC(nullptr)                屏幕 DC
//   CreateCompatibleDC/Bitmap     内存 DC + 与屏幕同格式的位图
//   BitBlt(SRCCOPY|CAPTUREBLT)    把屏幕像素拷到位图（源坐标 = 虚拟桌面左上角）
//   GetDIBits(32bpp, biHeight<0)  按 top-down BGRA 读回像素
//   alpha 置 255                  屏幕 DC 没有 alpha，留 0 会让 PNG 整张透明
//   按 dst->stride 逐行写          stride 可负 / 可大于 width*4，绝不假设连续
//
// DPI 为什么必须自己处理：宿主未必在进程清单里声明 DPI aware（也可能是从别的入口
// 被拉起的），插件不能信任宿主的 DPI 状态。混合 DPI 下 DPI-unaware 线程拿到的
// GetSystemMetrics 是 DWM 虚拟化后的逻辑尺寸，和 BitBlt 的物理像素对不上。
// 这里只改**当前线程**的上下文，返回前恢复，不影响宿主其它窗口。
//
// 与 plugins/screen_capture 的关系：那份是产品实现（多后端 + 光标合成 + 配置项），
// 本示例只保留 Windows GDI 主路径，便于"按类型抄"。光标合成见 README「可改点」。

#include "gdi_capture.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <new>

#include <windows.h>

#include "plugin_entry.h"

// 老 SDK 的 winuser.h 里可能还没有 PER_MONITOR_AWARE_V2 这个上下文（Win10 1703 才有）：
// 它的值固定是 -4，运行期由系统解释，这里补一个定义，别让 SDK 版本卡住编译。
#ifndef DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
#define DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 \
    reinterpret_cast<DPI_AWARENESS_CONTEXT>(static_cast<INT_PTR>(-4))
#endif

namespace capture_gdi {
namespace {

// SetThreadDpiAwarenessContext 是 Win10 1607 之后才有的导出函数。静态导入它会让插件
// 在更老的系统上连 DLL 都加载不起来，所以运行期从 user32 解析；指针为空就退化成
// "不改变线程 DPI 上下文"，采集继续。
using SetThreadDpiAwarenessContextFn = DPI_AWARENESS_CONTEXT(WINAPI*)(DPI_AWARENESS_CONTEXT);

SetThreadDpiAwarenessContextFn setThreadDpiAwarenessContextFn() {
    // user32 一定已经随本 DLL 的静态导入（GetDC/GetSystemMetrics）加载，不会碰磁盘。
    static const auto fn = reinterpret_cast<SetThreadDpiAwarenessContextFn>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetThreadDpiAwarenessContext"));
    return fn;
}

/**
 * @brief 采集期间的线程 DPI 上下文守卫：构造时提到 PMv2，析构时恢复原值。
 *
 * 这个 RAII 小工具只服务本文件的系统调用，属于实现细节，所以放匿名命名空间。
 */
class ScopedThreadDpiAwareness {
public:
    ScopedThreadDpiAwareness() : m_set(setThreadDpiAwarenessContextFn()) {
        if (m_set == nullptr) {
            return;  // Win10 1607 之前没有这个函数：保持原上下文
        }
        const DPI_AWARENESS_CONTEXT previous = m_set(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        m_previous = previous;  // 失败（1607 上 PMv2 还不被接受）时保持原上下文
    }

    ~ScopedThreadDpiAwareness() {
        if (m_set != nullptr && m_previous != nullptr) {
            m_set(m_previous);
        }
    }

    ScopedThreadDpiAwareness(const ScopedThreadDpiAwareness&) = delete;
    ScopedThreadDpiAwareness& operator=(const ScopedThreadDpiAwareness&) = delete;

private:
    SetThreadDpiAwarenessContextFn m_set = nullptr;
    DPI_AWARENESS_CONTEXT m_previous = nullptr;
};

/** @brief 虚拟桌面矩形的物理像素坐标（每次调用现读，不缓存）。 */
struct VirtualDesktop {
    int originX = 0;
    int originY = 0;
    int width = 0;
    int height = 0;
};

/** @brief 读虚拟桌面矩形；没有显示器/远程会话断开时宽高 <= 0。 */
VirtualDesktop queryVirtualDesktop() {
    VirtualDesktop desktop;
    desktop.originX = GetSystemMetrics(SM_XVIRTUALSCREEN);
    desktop.originY = GetSystemMetrics(SM_YVIRTUALSCREEN);
    desktop.width = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    desktop.height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    return desktop;
}

/**
 * @brief 记录一条系统调用失败日志。
 *
 * 固定缓冲 + snprintf：系统调用已经失败时，不再引入一次可能抛异常的字符串分配。
 *
 * @param[in] log   日志器。
 * @param[in] step  失败的系统调用名（编译期静态字符串）。
 * @param[in] error GetLastError()。
 */
void logFailure(shot::Logger log, const char* step, DWORD error) {
    char message[160] = {};
    std::snprintf(message, sizeof(message), "capture_gdi: GDI %s 失败（GetLastError=%lu）", step,
                  static_cast<unsigned long>(error));
    log.error(message);
}

/** @brief 把整张图的 alpha 通道置 255（屏幕 DC 没有 alpha）。 */
void setAlphaOpaque(std::uint8_t* data, std::int32_t width, std::int32_t height,
                    std::ptrdiff_t stride) {
    for (std::int32_t y = 0; y < height; ++y) {
        std::uint8_t* row = data + stride * y;
        for (std::int32_t x = 0; x < width; ++x) {
            row[x * 4 + 3] = 255;  // BGRA8 的第 4 字节是 A
        }
    }
}

/**
 * @brief GetDIBits 读回像素并写进 dst（按 dst->stride 逐行；正负 stride 都支持）。
 * @param[in]  deviceDc 已经选好位图之外的内存 DC（必须没有位图被选中）。
 * @param[in]  bitmap   屏幕位图。
 * @param[in]  dst      目标图像。
 * @param[in]  log      日志器。
 * @return true = 成功；false = GetDIBits 或内存分配失败。
 */
bool copyPixels(HDC deviceDc, HBITMAP bitmap, const ShotImage* dst, shot::Logger log) {
    const std::int32_t width = dst->width;
    const std::int32_t height = dst->height;
    const std::int64_t rowBytes = static_cast<std::int64_t>(width) * 4;

    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = width;
    // 负高度 = top-down DIB：读回的第一行就是屏幕最上面一行，与 ShotImage 的行序
    // 一致（第 0 行在 data），这样正向 stride 不用再翻转一次。
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;  // 32bpp；BI_RGB 下内存顺序就是 B、G、R、A
    info.bmiHeader.biCompression = BI_RGB;

    if (dst->stride == rowBytes) {
        // 宿主最常见的就是紧密缓冲（stride = width*4）：GetDIBits 直接写进 dst->data，
        // 省掉一次整屏拷贝。
        if (GetDIBits(deviceDc, bitmap, 0, static_cast<UINT>(height), dst->data, &info,
                      DIB_RGB_COLORS) == 0) {
            logFailure(log, "GetDIBits", GetLastError());
            return false;
        }
        setAlphaOpaque(dst->data, width, height, dst->stride);
        return true;
    }

    // 其它 stride（负 = 自底向上，或大于 width*4 = 行尾填充）：GetDIBits 只写紧密
    // 连续的行，所以先落到临时缓冲，再按 dst->stride 逐行拷贝。
    const std::size_t bufferBytes =
        static_cast<std::size_t>(rowBytes) * static_cast<std::size_t>(height);
    // 抓屏期间抛 bad_alloc 会越过 ABI 边界，所以这里用 nothrow 分配 + 判空。
    std::unique_ptr<std::uint8_t[]> scratch(new (std::nothrow) std::uint8_t[bufferBytes]);
    if (!scratch) {
        log.error("capture_gdi: 分配行拷贝缓冲失败");
        return false;
    }
    if (GetDIBits(deviceDc, bitmap, 0, static_cast<UINT>(height), scratch.get(), &info,
                  DIB_RGB_COLORS) == 0) {
        logFailure(log, "GetDIBits", GetLastError());
        return false;
    }
    for (std::int32_t y = 0; y < height; ++y) {
        std::uint8_t* row = dst->data + static_cast<std::ptrdiff_t>(y) * dst->stride;
        const std::uint8_t* source =
            scratch.get() + static_cast<std::ptrdiff_t>(y) * rowBytes;
        std::memcpy(row, source, static_cast<std::size_t>(rowBytes));
    }
    setAlphaOpaque(dst->data, width, height, dst->stride);
    return true;
}

}  // namespace

bool GdiCapture::start(const ShotHostServices* host) {
    m_host = host;
    shot::Logger(host).info("[capture_gdi] GDI 虚拟桌面采集就绪");
    return true;
}

void GdiCapture::stop() {
    m_host = nullptr;
}

std::int32_t GdiCapture::describe(ShotCaptureInfo* out) const {
    if (out == nullptr || out->struct_size < sizeof(ShotCaptureInfo)) {
        return 2;
    }
    // 必须在第一次 GetSystemMetrics 之前提升 DPI 上下文，否则拿到虚拟化后的逻辑值。
    const ScopedThreadDpiAwareness dpiAwareness;
    const VirtualDesktop desktop = queryVirtualDesktop();
    // 远程会话断开 / 没有任何显示器时宽或高为 0：这是"没有可采集的屏幕"，不是失败。
    if (desktop.width <= 0 || desktop.height <= 0) {
        return 1;
    }
    out->width = desktop.width;
    out->height = desktop.height;
    out->origin_x = desktop.originX;
    out->origin_y = desktop.originY;
    out->pixel_format = SHOT_PIXEL_FORMAT_BGRA8;
    return 0;
}

std::int32_t GdiCapture::capture(ShotImage* dst) const {
    if (dst == nullptr || dst->data == nullptr || dst->width < 1 || dst->height < 1) {
        return 2;
    }
    // 老宿主的 ShotImage 可能没有 pixel_format 字段：先 SHOT_HAS_FIELD 再读。
    if (!SHOT_HAS_FIELD(dst, ShotImage, pixel_format) ||
        dst->pixel_format != SHOT_PIXEL_FORMAT_BGRA8) {
        return 2;
    }
    if (dst->channels != 4) {
        return 2;
    }
    const std::int32_t rowBytes = dst->width * 4;
    const std::int32_t absStride = dst->stride < 0 ? -dst->stride : dst->stride;
    // 每行有效字节是 width*4：stride 绝对值比它小说明行与行重叠，不敢写。
    if (absStride < rowBytes) {
        return 2;
    }

    // 和 describe 一样：BitBlt 的源坐标/DIB 尺寸必须是同一套物理像素坐标系。
    const ScopedThreadDpiAwareness dpiAwareness;
    const VirtualDesktop desktop = queryVirtualDesktop();
    if (desktop.width <= 0 || desktop.height <= 0) {
        return 1;
    }
    // 宿主按 describe 时的尺寸分配缓冲；若两次调用之间分辨率/显示器布局变了，
    // 缓冲区装不下当前桌面，直接报系统调用失败而不是越界写。
    if (desktop.width != dst->width || desktop.height != dst->height) {
        shot::Logger(m_host).warn("[capture_gdi] describe 与 capture 之间桌面尺寸变化，本次抓屏跳过");
        return 3;
    }

    HDC screenDc = GetDC(nullptr);
    if (screenDc == nullptr) {
        logFailure(shot::Logger(m_host), "GetDC(nullptr)", GetLastError());
        return 3;
    }
    HDC memoryDc = CreateCompatibleDC(screenDc);
    if (memoryDc == nullptr) {
        logFailure(shot::Logger(m_host), "CreateCompatibleDC", GetLastError());
        ReleaseDC(nullptr, screenDc);
        return 3;
    }
    HBITMAP bitmap = CreateCompatibleBitmap(screenDc, desktop.width, desktop.height);
    if (bitmap == nullptr) {
        logFailure(shot::Logger(m_host), "CreateCompatibleBitmap", GetLastError());
        DeleteDC(memoryDc);
        ReleaseDC(nullptr, screenDc);
        return 3;
    }
    HGDIOBJ previous = SelectObject(memoryDc, bitmap);
    if (previous == nullptr || previous == HGDI_ERROR) {
        logFailure(shot::Logger(m_host), "SelectObject", GetLastError());
        DeleteObject(bitmap);
        DeleteDC(memoryDc);
        ReleaseDC(nullptr, screenDc);
        return 3;
    }

    // 源坐标用虚拟桌面左上角：主屏左上角不一定是 (0,0)，左侧或上方的副屏会让
    // origin 为负；BitBlt 的源坐标就是系统坐标，负坐标也照常工作。
    // CAPTUREBLT 把分层窗口一起抓进来（否则被遮挡的层窗口会丢内容）。
    bool ok = BitBlt(memoryDc, 0, 0, desktop.width, desktop.height, screenDc, desktop.originX,
                     desktop.originY, SRCCOPY | CAPTUREBLT) != 0;
    if (!ok) {
        logFailure(shot::Logger(m_host), "BitBlt", GetLastError());
    }
    // GetDIBits 要求位图没有被任何 DC 选中：先把原来的选中对象放回去。
    SelectObject(memoryDc, previous);
    if (ok) {
        ok = copyPixels(memoryDc, bitmap, dst, shot::Logger(m_host));
    }
    DeleteObject(bitmap);
    DeleteDC(memoryDc);
    ReleaseDC(nullptr, screenDc);
    return ok ? 0 : 3;
}

}  // namespace capture_gdi
