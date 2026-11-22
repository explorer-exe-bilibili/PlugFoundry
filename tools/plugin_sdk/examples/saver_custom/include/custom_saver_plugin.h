#pragma once

// ============================================================================
//  include/custom_saver_plugin.h —— 自定义保存示例的插件状态
//
//  实现 shot.image_saver：把宿主流水线处理完的 ShotImage 落盘成 PNG，目录与
//  文件名模板全部来自本插件自己的 shot.configurable 配置项——宿主不硬编码任何
//  保存策略（docs/CAPTURE.md §2.2）。
//
//  编码用 SDK 内置的 stb_image_write（header-only，SDK 的 third_party/include 里
//  已有），所以不需要 vcpkg / find_package。
//
//  文件名模板支持这些记号（在 save 时展开为本地时间）：
//    {yyyy} {MM} {dd} {HH} {mm} {ss}        例：shot_{yyyy}{MM}{dd}_{HH}{mm}{ss}
//  未知记号原样保留，方便用户自定义分隔符；扩展名由本插件加（.png），模板不要写。
//
//  两条容易踩的契约细节：
//    · ShotImage 必须按行寻址（stride 可负、可大于 width*4），不能当连续块；
//    · save 的 path 缓冲由宿主提供（v1 固定 1024 字节），装不下返回 2 而不是截断。
//
//  线程模型：save 只在采集流水线 worker 线程上调用，同一实例不会并发；set_config
//  可能在宿主 main 线程，所以配置值用互斥量保护，save 每次读一份快照。
// ============================================================================

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

#include "plugin_api.h"
#include "shot_plugin_helpers/shot_i18n.h"
#include "shot_plugin_helpers/shot_logger.h"

namespace saver_custom {

/**
 * @brief 自定义 PNG 保存器：目录 + 文件名模板两个配置项。
 */
class CustomSaverPlugin {
public:
    CustomSaverPlugin();
    ~CustomSaverPlugin();

    CustomSaverPlugin(const CustomSaverPlugin&) = delete;
    CustomSaverPlugin& operator=(const CustomSaverPlugin&) = delete;

    /**
     * @brief 绑定宿主并发布语言表。
     * @param[in] host 宿主服务表；可为 nullptr（老宿主，界面文案回退成 key）。
     * @return true = 初始化完成（语言表失败只降级，仍返回 true）。
     */
    bool start(const ShotHostServices* host);

    /** @brief 销毁语言表；可重复调用。 */
    void stop();

    /**
     * @brief 把一张 BGRA8 图像保存成 PNG（shot.image_saver::save）。
     * @param[in]  image     待保存图像；只读，不得修改像素或结构体字段。
     * @param[in]  directory 覆盖输出目录（UTF-8）；nullptr 或空串 = 用插件配置。
     * @param[in]  basename  覆盖文件名（不含扩展名，UTF-8）；nullptr 或空串 = 用模板。
     * @param[out] path      接收最终文件路径的缓冲（UTF-8），不能为 nullptr。
     * @param[in]  pathSize  path 的字节数。
     * @return 0 = 已落盘；1 = 参数/图像格式非法；2 = path 缓冲不足；3 = 保存失败。
     */
    std::int32_t save(const ShotImage* image, const char* directory, const char* basename,
                      char* path, std::uint32_t pathSize);

    /** @brief 配置项个数（shot.configurable::get_config_count）。 */
    std::uint32_t configCount() const noexcept;

    /** @brief 声明第 index 个配置项（shot.configurable::get_config_desc）。 */
    std::int32_t configDesc(std::uint32_t index, ShotConfigDesc* out) const;

    /** @brief 读配置值（shot.configurable::get_config）；不认识的 key 返回负数。 */
    std::int32_t getConfig(const char* key, char* buf, std::uint32_t bufSize) const;

    /** @brief 写配置值（shot.configurable::set_config）；不认识的 key 返回负数。 */
    std::int32_t setConfig(const char* key, const char* value);

private:
    /** @brief save 开始时读到的配置快照，避免中途被 set_config 改一半。 */
    struct Settings {
        std::string directory;      /**< 输出目录（UTF-8）；空 = 当前工作目录。 */
        std::string filenamePattern;/**< 文件名模板（不含扩展名）。 */
    };

    /** @brief 读一份配置快照（加锁）。 */
    Settings settingsSnapshot() const;

    /**
     * @brief 把图像编码成 PNG 并写进 filePath。
     * @param[in]  image    待保存图像（已校验过坐标与像素格式）。
     * @param[in]  filePath 目标文件路径（已含 .png）。
     * @param[out] error    失败时写入中文原因；成功时清空。
     * @return true = 已写盘；false = 编码或写文件失败。
     */
    bool encodePng(const ShotImage& image, const std::string& filePath,
                   std::string& error) const;

    const ShotHostServices* m_host = nullptr; /**< 宿主服务表，生命周期覆盖本实例。 */
    std::unique_ptr<shot::I18n> m_i18n;       /**< 本插件的语言表。 */

    mutable std::mutex m_configMutex;         /**< 保护下面两个配置值（save 与 set 跨线程）。 */
    std::string m_directory;                  /**< PATH 配置项 directory 的当前值（UTF-8）。 */
    std::string m_filenamePattern;            /**< STRING 配置项 filename_pattern 的当前值。 */
};

}  // namespace saver_custom
