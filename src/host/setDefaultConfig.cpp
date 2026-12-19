#include "host/config.h"

namespace {

// 宿主内部配置键：插件禁用列表（JSON 字符串数组）。
const char kConfigKeyDisabled[] = "plugins.disabled";

}  // namespace

void core::Config::setDefaultConfig() {
    // 默认值不在这里硬编码：每个配置项由它的提供者用 ShotConfigDesc::default_value 声明，
    // 宿主启动时由 HostListCatalog::applyStoredLocked 写进配置（见 document/LISTS.md）。
    // 这个钩子留给"必须在插件加载前就存在、又不属于任何提供者"的键。
    //
    // 示例处理器（反色 / 灰度）默认禁用：它们会改写每一张截图，首次运行不应该被示例改变结果。
    // 长截图（long_capture.main）是实验特性，同样默认放进这份禁用列表；用户可在设置页
    // 勾选启用，重启宿主后生效。这个键必须在插件加载前存在（PluginManager 用它决定加载
    // 哪些 DLL），所以不能等 config_list 的默认值回灌。setifno 只在键缺失时写入，
    // 已有配置的 plugins.disabled 原样保留，不做迁移。
    setifno(kConfigKeyDisabled,
            ConfigItem(R"(["example.invert","example.grayscale","long_capture.main"])"));
}
