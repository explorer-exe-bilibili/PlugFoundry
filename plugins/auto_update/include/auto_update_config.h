#pragma once

// ============================================================================
//  include/auto_update_config.h —— auto_update 的三个配置项（shot.configurable）
//
//   · auto_check           BOOL 默认 "1"：启动后延迟检查 + 周期检查更新源；
//   · auto_download        BOOL 默认 "1"：发现新版本后自动下载、校验并暂存；
//   · auto_install_on_exit BOOL 默认 "0"：暂存就绪时正常退出后由更新助手应用
//                          （不自动重启，下次启动生效）。默认安装路径仍是用户
//                          点击「重启并安装更新」。
//
//  label / tooltip 是 i18n key（config.<key>.label/.tooltip），宿主原样放进
//  config_list，设置页按 display("auto_update.main", key) 解析。值用
//  std::atomic<bool> 保存：set_config 可能来自设置页线程，工作线程同时读。
// ============================================================================

#include <atomic>
#include <cstdint>

#include "plugin_api.h"

namespace auto_update {

/** @brief auto_update 的配置声明与当前值（无 ABI 依赖之外的副作用）。 */
class AutoUpdateConfig {
public:
    /** @brief 构造：auto_check=true, auto_download=true, auto_install_on_exit=false。 */
    AutoUpdateConfig() = default;

    /** @brief 禁止拷贝：内部是共享的原子配置值。 */
    AutoUpdateConfig(const AutoUpdateConfig&) = delete;
    /** @brief 禁止赋值。 */
    AutoUpdateConfig& operator=(const AutoUpdateConfig&) = delete;

    /** @brief 配置项个数（固定 3）。 */
    std::uint32_t configCount() const noexcept;

    /**
     * @brief 取第 index 个配置声明（拷贝进调用方结构）。
     * @param[in]  index 0..2。
     * @param[out] out   调用方填好 struct_size；结构太短返回 2。
     * @return 0 = 成功；1 = index 越界或 out 为空；2 = out 结构太短。
     */
    std::int32_t configDesc(std::uint32_t index, ShotConfigDesc* out) const;

    /**
     * @brief 读配置项当前值（"1"/"0"）。
     * @param[in]  key      配置键。
     * @param[out] buf      输出缓冲；nullptr 时只返回长度。
     * @param[in]  buf_size 缓冲字节数（必须 > 返回值）。
     * @return >=0 = 值长度；<0 = key 不认识或参数/缓冲非法。
     */
    std::int32_t getValue(const char* key, char* buf, std::uint32_t buf_size) const;

    /**
     * @brief 写配置项当前值。
     * @param[in] key   配置键。
     * @param[in] value "1"/"true"/"0"/"false"（大小写不敏感）。
     * @return 0 = 已生效；-1 = key 不认识或值非法。
     */
    std::int32_t setValue(const char* key, const char* value);

    /** @brief 是否自动检查更新。 */
    bool autoCheck() const noexcept { return m_autoCheck.load(std::memory_order_relaxed); }
    /** @brief 是否自动下载更新。 */
    bool autoDownload() const noexcept {
        return m_autoDownload.load(std::memory_order_relaxed);
    }
    /** @brief 退出时是否自动安装已暂存更新。 */
    bool autoInstallOnExit() const noexcept {
        return m_autoInstallOnExit.load(std::memory_order_relaxed);
    }

private:
    /**
     * @brief 拷贝静态声明到宿主输出结构（保持调用方 struct_size 视角）。
     * @param[in]  src 静态声明。
     * @param[out] out 宿主输出结构。
     * @return 0 = 成功；1/2 = 参数/长度非法。
     */
    static std::int32_t copyDesc(const ShotConfigDesc* src, ShotConfigDesc* out);

    /**
     * @brief 把字符串值写入宿主缓冲并返回长度（两段式读取）。
     * @param[in]  value    要返回的短字符串。
     * @param[out] buf      宿主缓冲，可为 nullptr。
     * @param[in]  buf_size 缓冲大小。
     * @return >=0 = 长度；<0 = 缓冲不足/参数为空。
     */
    static std::int32_t copyValue(const char* value, char* buf, std::uint32_t buf_size);

    std::atomic<bool> m_autoCheck{true};         /**< auto_check。 */
    std::atomic<bool> m_autoDownload{true};      /**< auto_download。 */
    std::atomic<bool> m_autoInstallOnExit{false};/**< auto_install_on_exit。 */
};

}  // namespace auto_update
