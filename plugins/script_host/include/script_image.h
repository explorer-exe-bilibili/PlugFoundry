// ============================================================================
//  script_host/include/script_image.h —— 脚本侧图像对象（内部契约，不对外）
//
//  processor 脚本拿到的 `img` 对象背后是它。生命周期：只在一次 process(img)
//  调用期间有效；脚本不得把 img 存起来给后续调用使用。
//
//  契约（与 plugin_api 的 image.h 一致）：
//    · 只允许修改像素，不允许修改宽/高/stride/pixel_format（ShotImage 结构体
//      字段是宿主构造的，处理器不能改）；
//    · 像素格式 v1 只支持 BGRA8（4 通道）；其它格式返回 false + error；
//    · 坐标一律图像内像素坐标，越界调用返回 false + error，不崩。
//
//  实现在 src/script_image.cpp / src/image_ops.cpp（S3）。
// ============================================================================

#pragma once

#include <cstdint>
#include <cstddef>
#include <string>

#include "plugin_api.h"

namespace script_host {

/**
 * @brief 一次处理器调用里交给脚本的图像视图。
 *
 * @note 只由 ScriptProcessor 的 process 回调构造与销毁；脚本运行时把它绑定成
 *       解释器对象（Lua userdata）后传给脚本的 process(img)。
 */
class ScriptImage {
public:
    /** @brief 包装宿主传入的图像；结构体本身不能为 NULL。 */
    explicit ScriptImage(ShotImage& image);
    ~ScriptImage();

    ScriptImage(const ScriptImage&) = delete;
    ScriptImage& operator=(const ScriptImage&) = delete;

    /** @brief 图像宽度（像素）。 */
    int width() const;
    /** @brief 图像高度（像素）。 */
    int height() const;
    /** @brief 行字节跨度（可为负：自底向上存储）。 */
    int stride() const;
    /** @brief 每像素通道数（v1 只支持 4）。 */
    int channels() const;

    /** @brief 整图填充 ARGB（0xAARRGGBB；alpha 会被忽略，按通道写入）。 */
    bool fill(std::uint32_t argb, std::string& error);
    /** @brief 画矩形：filled=true 填充，false 只描边（1px）。 */
    bool drawRect(int x, int y, int w, int h, std::uint32_t argb, bool filled,
                  std::string& error);
    /** @brief 在 (x,y) 叠加图片（PNG/JPEG，经 stb_image 解码，按 w/h 缩放；w/h<=0 用原尺寸）。 */
    bool drawImage(const std::string& path, int x, int y, int w, int h, std::string& error);
    /** @brief 在 (x,y) 画 UTF-8 文本；fontSize 为像素高（cjk 依赖系统字体，失败返回 false）。 */
    bool drawText(int x, int y, const std::string& utf8Text, std::uint32_t argb, int fontSize,
                  std::string& error);
    /** @brief 区域马赛克：block 为块边长（像素，>=2）。 */
    bool mosaic(int x, int y, int w, int h, int block, std::string& error);
    /** @brief 区域模糊：radius 为像素半径（1..32）。 */
    bool blur(int x, int y, int w, int h, int radius, std::string& error);

    /** @brief 读一个像素（ARGB）；越界返回 false。 */
    bool getPixel(int x, int y, std::uint32_t& argb, std::string& error) const;
    /** @brief 写一个像素（ARGB）；越界返回 false。 */
    bool setPixel(int x, int y, std::uint32_t argb, std::string& error);

private:
    ShotImage* m_image; /**< 宿主图像；只在本对象生命周期内有效 */
};

}  // namespace script_host
