#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>

// ============================================================================
//  Host::PluginFileFingerprint —— 插件目录指纹
//
//  宿主要在不重启的前提下感知 plugins/ 里新增/删除/替换了插件包。判断"文件变了没有"
//  不需要读内容，只需要 (路径, 大小, 最后修改时间) 这一组文件事实：路径是 map 的
//  key，本结构体只存另外两列。是否真的是一个可加载的新版本由加载路径自己校验
//  （LoadLibrary + metadata + ABI），这里只负责"值得重新看一遍"。
//
//  放在独立头里而不是塞进 hostRescan.h：PluginManager 也要用它算指纹基线，
//  而 hostRescan.h 的控制器反过来依赖 PluginManager，两者不能互相包含。
// ============================================================================

namespace Host {

/**
 * @brief 一个插件文件在某次扫描时的指纹：大小 + 最后修改时间。
 *
 * Windows 的文件时间精度足够（复制/替换 DLL 一定改 mtime）；Linux 上用
 * `std::filesystem::file_time_type` 同样取自 stat 的 mtime。
 */
struct PluginFileFingerprint {
    std::uintmax_t size = 0;                      /**< 文件字节数 */
    std::filesystem::file_time_type writeTime{};  /**< 最后修改时间 */

    /** @brief 两列都相同即视为同一个文件状态（路径由 map 的 key 承担）。 */
    bool operator==(const PluginFileFingerprint&) const = default;
};

/**
 * @brief 扫描目录里的插件文件（Windows 只认 .dll；POSIX 认 .so / .dylib）并取指纹。
 *
 * 布局与 PluginManager::loadPlugins 的扫描规则保持一致：
 *   - `plugins/<name>.dll`          平铺插件
 *   - `plugins/<pkg>/<name>.dll`    包目录插件（只下探一层）
 * 包目录里的 `runtime/` 是插件私有动态依赖（OpenCV 等），里面的 DLL **不是**插件包，
 * 不纳入指纹：它们随宿主加载后处于占用状态，本来也无法在运行期被替换；把依赖 DLL
 * 的 mtime 算进来只会制造"看起来变了却卸不掉"的假变化。
 *
 * 只 stat、不打开内容，也不调用任何插件代码，所以监视线程可以安全调用。
 * 扫描期间被删除/正在替换的文件（stat 失败）直接跳过——下一轮会重新看到它。
 *
 * @param[in]  dir 插件目录（相对路径按宿主进程当前目录解析）。
 * @param[out] out 路径 -> 指纹；按路径排序，内容与目录当前状态一致。
 * @return true = 目录可迭代；false = 目录不存在或读不了（out 被清空）。
 * @note 任意线程可调（纯只读文件系统操作）。
 */
bool scanPluginFiles(const std::string& dir,
                     std::map<std::string, PluginFileFingerprint>& out);

}  // namespace Host
