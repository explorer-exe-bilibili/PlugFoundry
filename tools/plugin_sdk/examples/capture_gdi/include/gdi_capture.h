#pragma once

// ============================================================================
//  include/gdi_capture.h —— Windows GDI 抓屏示例的插件状态
//
//  实现 shot.screen_capture 的两段式能力：
//    · describe：报告整个虚拟桌面的尺寸/原点/像素格式；
//    · capture：宿主按 describe 尺寸分配好 BGRA8 缓冲，本插件把屏幕像素写进去。
//  插件**从不分配图像内存**，因此没有跨 DLL 的所有权问题。
//
//  平台：仅 Windows（GDI：GetDC + BitBlt + GetDIBits）。非 Windows 构建由
//  CMakeLists.txt 直接跳过整个工程（与 plugins/screen_capture 的 macOS 跳过同模式）。
//
//  线程模型：describe / capture 都在采集流水线 worker 线程上调用，同一实例不会
//  并发；每次调用都临时把线程 DPI 上下文提升到 PER_MONITOR_AWARE_V2，返回前恢复
//  （混合 DPI 下不这样做，GetSystemMetrics/BitBlt 会落在虚拟化后的逻辑坐标系）。
// ============================================================================

#include <cstdint>
#include <memory>

#include "plugin_api.h"
#include "shot_plugin_helpers/shot_logger.h"

namespace capture_gdi {

/**
 * @brief GDI 虚拟桌面采集插件：无持久系统资源，每次抓屏走完整生命周期。
 */
class GdiCapture {
public:
    GdiCapture() = default;
    ~GdiCapture() = default;

    GdiCapture(const GdiCapture&) = delete;
    GdiCapture& operator=(const GdiCapture&) = delete;

    /**
     * @brief 绑定宿主（只保存日志用的服务表）。
     * @param[in] host 宿主服务表；可为 nullptr（日志安静降级）。
     * @return 恒为 true：GDI 抓屏不需要初始化。
     */
    bool start(const ShotHostServices* host);

    /** @brief 清空宿主指针；可重复调用。 */
    void stop();

    /**
     * @brief 报告虚拟桌面的几何与像素格式（shot.screen_capture::describe）。
     * @param[out] out 调用方填好 struct_size 的输出结构。
     * @return 0 = 成功；1 = 当前没有可采集的屏幕；2 = 参数非法；3 = 系统调用失败。
     */
    std::int32_t describe(ShotCaptureInfo* out) const;

    /**
     * @brief 把屏幕像素写进宿主提供的 BGRA8 图像（shot.screen_capture::capture）。
     * @param[in,out] dst 宿主填好 data/width/height/stride/channels/pixel_format 的图像。
     * @return 0 = 成功；1 = 没有屏幕；2 = 参数非法/尺寸不匹配；3 = 系统调用失败。
     */
    std::int32_t capture(ShotImage* dst) const;

private:
    const ShotHostServices* m_host = nullptr; /**< 宿主服务表，生命周期覆盖本实例。 */
};

}  // namespace capture_gdi
