#include "host/pluginManager.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>
#include <spdlog/spdlog.h>

#include "PluginInstances/UIProvider.h"
#include "PluginInstances/base.h"
#include "host/config.h"
#include "host/hostI18n.h"
#include "host/hostServices.h"
#include "version.h"  // CMake 从 include/host/version.h.in 生成：VERSION_MAJOR/MINOR/PATCH

namespace Plugin {

Reason::Reason(const char* messageId) {
    if (messageId != nullptr) {
        id = messageId;
    }
}

Reason::Reason(const char* messageId, std::string arg0) : Reason(messageId) {
    args[0] = std::move(arg0);
}

Reason::Reason(const char* messageId, std::string arg0, std::string arg1) : Reason(messageId) {
    args[0] = std::move(arg0);
    args[1] = std::move(arg1);
}

Reason::Reason(const char* messageId, std::string arg0, const Reason& causeReason)
    : Reason(messageId, std::move(arg0)) {
    if (!causeReason.empty()) {
        cause = std::make_shared<Reason>(causeReason);
    }
}

bool Reason::empty() const noexcept { return id.empty(); }

void Reason::clear() noexcept {
    id.clear();
    args[0].clear();
    args[1].clear();
}

std::string Reason::chinese() const {
    if (id.empty()) {
        return {};
    }
    std::array<std::string, 2> rendered = args;
    if (cause != nullptr) {
        rendered[1] = cause->chinese();  // 下级原因也按中文渲染，避免混排
    }
    return Host::I18n::instance().formatIn("zh-CN", id.c_str(), {rendered[0], rendered[1]});
}

std::string Reason::localized() const {
    if (id.empty()) {
        return {};
    }
    std::array<std::string, 2> rendered = args;
    if (cause != nullptr) {
        rendered[1] = cause->localized();  // 整条链用同一语言
    }
    return Host::I18n::instance().format(id.c_str(), {rendered[0], rendered[1]});
}

namespace {

// 宿主配置里保存禁用列表的键：值是 JSON 字符串数组（如 ["example.invert"]）。
const char kConfigKeyDisabled[] = "plugins.disabled";

// 关闭 UI 插件前投给它的事件名：与 document/SETTINGS.md §3.1 的约定一致。
const char kShutdownEventName[] = "host.shutdown";

/**
 * @brief 构造发给 UI 插件的 "host.shutdown" 事件。
 * @return 填好 struct_size 的事件；data 为空。
 */
ShotEvent makeShutdownEvent() {
    return ShotEvent{
        .struct_size = sizeof(ShotEvent),
        .name        = kShutdownEventName,
        .data        = nullptr,
        .data_len    = 0,
        .flags       = 0,
    };
}

/**
 * @brief 把插件 id 列表拼成逗号分隔的文本，只用于日志。
 *
 * 与任何类无关、只在本 TU 用，按 STYLE §6.7 的例外放匿名命名空间。
 * @param[in] ids 插件 id 列表。
 * @return 形如 "a, b" 的文本；空列表返回空串。
 */
std::string joinPluginIds(const std::vector<std::string>& ids) {
    std::string text;
    for (const std::string& id : ids) {
        if (!text.empty()) {
            text += ", ";
        }
        text += id;
    }
    return text;
}

/** @brief 判断路径是否是本平台的插件动态库（扩展名按平台区分）。 */
bool isPluginFileExtension(const std::filesystem::path& path) {
#ifdef _WIN32
    return path.extension() == ".dll";
#else
    const std::string ext = path.extension().string();
    return ext == ".so" || ext == ".dylib";
#endif
}

/**
 * @brief 包目录插件的额外 DLL 搜索目录（加载时喂给 DllHandler）。
 *
 * 包目录布局：`plugins/<pkg>/<name>.dll` + `plugins/<pkg>/runtime/*.dll`。
 * 只有存在 runtime/ 子目录的才是"包目录"；平铺插件（`plugins/<name>.dll`）
 * 没有这个子目录，返回空表，加载顺序与旧版完全一致（不加任何搜索路径）。
 *
 * 直接用 DLL 所在目录判断而不记录"插件根目录"：热启用（enableOne）只拿得到
 * DLL 路径，按布局判断让启动加载与热加载共用同一套规则。
 *
 * @param[in] dllPath 插件 DLL 路径。
 * @return 额外搜索目录；不是包目录时为空。
 */
std::vector<std::string> packageSearchDirs(const std::string& dllPath) {
    std::error_code ec;
    const std::filesystem::path runtimeDir =
        std::filesystem::path(dllPath).parent_path() / "runtime";
    if (!std::filesystem::is_directory(runtimeDir, ec)) {
        return {};
    }
    return {runtimeDir.string()};
}

/**
 * @brief 扫描插件目录，返回全部插件 DLL 路径（平铺 + 一级包目录）。
 *
 * 支持的运行时布局：
 *   - `plugins/<name>.dll`              平铺插件（自身静态链接依赖）
 *   - `plugins/<pkg>/<name>.dll`        包目录插件（依赖在 `<pkg>/runtime/`）
 *
 * 包目录只下探一层：`runtime/` 里的 OpenCV 等依赖 DLL 不是插件包，不能递归扫描，
 * 否则会被当成插件加载（读不到 metadata → 进入"无元数据兜底"分支）并污染加载顺序。
 *
 * @param[in] dir 插件根目录。
 * @return 排好序的 DLL 路径；目录读不了时为空并打 WARN。
 */
std::vector<std::string> scanPluginDllPaths(const std::filesystem::path& dir) {
    namespace fs = std::filesystem;
    std::vector<std::string> dllPaths;

    std::error_code ec;
    fs::directory_iterator rootIt(dir, ec);
    if (ec) {
        spdlog::warn("Scanning plugin directory {} failed: {}", dir.string(), ec.message());
        return dllPaths;
    }

    for (const fs::directory_entry& entry : rootIt) {
        std::error_code entryEc;
        if (entry.is_regular_file(entryEc) && !entryEc && isPluginFileExtension(entry.path())) {
            dllPaths.push_back(entry.path().string());
            continue;
        }
        if (!entry.is_directory(entryEc) || entryEc) {
            continue;
        }
        // 包目录：再读一层，找 <pkg>/<name>.dll；不再往里递归 —— runtime/ 里的
        // OpenCV 等依赖 DLL 不是插件包，扫进来会被当成无元数据插件兜底加载。
        std::error_code packageEc;
        fs::directory_iterator packageIt(entry.path(), packageEc);
        if (packageEc) {
            continue;
        }
        for (const fs::directory_entry& subEntry : packageIt) {
            std::error_code fileEc;
            if (subEntry.is_regular_file(fileEc) && !fileEc &&
                isPluginFileExtension(subEntry.path())) {
                dllPaths.push_back(subEntry.path().string());
            }
        }
    }

    std::sort(dllPaths.begin(), dllPaths.end());  // 同样的输入得到同样的加载顺序
    return dllPaths;
}

}  // namespace

std::string PluginManager::fallbackId(const std::string& dllPath, uint32_t index) {
    const std::string filename = std::filesystem::path(dllPath).filename().string();
    return filename + "#" + std::to_string(index);
}

std::vector<std::string> PluginManager::readDisabledList() {
    std::vector<std::string> disabled;
    core::Config& config = core::Config::getInstance();
    // contains() 只查主实例：缺键时不要走 get()，否则它会回落默认实例并打日志。
    if (!config.contains(kConfigKeyDisabled)) {
        return disabled;
    }
    const std::string text = config.get(kConfigKeyDisabled).toString();
    if (text.empty()) {
        return disabled;
    }
    try {
        const nlohmann::json parsed = nlohmann::json::parse(text);
        if (!parsed.is_array()) {
            spdlog::warn("{} 不是 JSON 数组，按空列表处理", kConfigKeyDisabled);
            return disabled;
        }
        for (const auto& item : parsed) {
            if (item.is_string()) {
                disabled.push_back(item.get<std::string>());
            }
        }
    } catch (const std::exception& e) {
        // 配置被手改坏不是致命错误：按"没有禁用任何插件"继续，下一次落盘会覆盖它。
        spdlog::warn("{} 解析失败（{}），按空列表处理", kConfigKeyDisabled, e.what());
        disabled.clear();
    }
    return disabled;
}

bool PluginManager::resolveModule(const std::shared_ptr<DllHandler>& dll, const ShotModule*& module,
                                  Reason& reason) {
    const auto entryFn = reinterpret_cast<const ShotModule* (*)()>(
        dll->tryGetFunction("shot_module_entry"));
    if (entryFn == nullptr) {
        reason = Reason("plugin.error.no_export");
        return false;
    }
    const ShotModule* loaded = entryFn();
    if (loaded == nullptr) {
        reason = Reason("plugin.error.empty_module");
        return false;
    }
    if (!SHOT_HAS_FIELD(loaded, ShotModule, plugin_count) ||
        !SHOT_HAS_FIELD(loaded, ShotModule, query_interface)) {
        reason = Reason("plugin.error.module_too_short", std::to_string(loaded->struct_size));
        return false;
    }
    if (loaded->abi_major != SHOT_ABI_MAJOR) {
        reason = Reason("plugin.error.abi_major", std::to_string(loaded->abi_major),
                        std::to_string(SHOT_ABI_MAJOR));
        return false;
    }
    if (loaded->create == nullptr || loaded->destroy == nullptr) {
        reason = Reason("plugin.error.missing_create_destroy");
        return false;
    }
    module = loaded;
    return true;
}

bool PluginManager::initModule(const std::string& dllPath, const ShotModule* module,
                               Reason& reason) {
    // 新插件 + 老宿主是允许的组合：只提示，不拒绝，插件自己按 abi_minor 降级。
    if (module->abi_minor > SHOT_ABI_MINOR) {
        spdlog::info("Note: {} targets abi {}.{} but host supports {}.{}; "
                     "newer capabilities will be unavailable.",
                     dllPath, module->abi_major, module->abi_minor, SHOT_ABI_MAJOR, SHOT_ABI_MINOR);
    }
    if (module->init != nullptr) {
        const int32_t rc = module->init(&Host::g_hostServices, 0);
        if (rc != 0) {
            reason = Reason("plugin.error.init_rejected", std::to_string(rc));
            return false;
        }
    }
    return true;
}

bool PluginManager::fetchIdentity(const ShotModule* module, uint32_t index, ShotPluginInfo& out) {
    if (module == nullptr || module->get_info == nullptr) {
        return false;
    }
    out = ShotPluginInfo{};
    out.struct_size = sizeof(ShotPluginInfo);
    if (module->get_info(index, &out) != 0) {
        return false;
    }
    return out.id != nullptr;
}

ShotVersion PluginManager::hostCoreVersion() {
    return ShotVersion{VERSION_MAJOR, VERSION_MINOR, VERSION_PATCH};
}

bool PluginManager::checkRequirements(const Record& record,
                                      const std::map<std::string, std::size_t>& providers,
                                      const std::vector<Record>& records,
                                      Reason& reason) {
    const ShotVersion core = hostCoreVersion();
    for (const PluginRequirement& requirement : record.meta.requireList) {
        if (requirement.isBroken()) {
            reason = Reason("plugin.error.dep_syntax", requirement.getRaw());
            return false;
        }
        if (requirement.getName() == "core") {
            if (!requirement.satisfies("core", core)) {
                reason = Reason("plugin.error.core_version", requirement.getRaw(), core.to_string());
                return false;
            }
            continue;
        }

        const auto it = providers.find(requirement.getName());
        if (it == providers.end()) {
            reason = Reason("plugin.error.no_provider", requirement.getRaw());
            return false;
        }
        const Record& provider = records[it->second];
        if (provider.info.state != SHOT_PLUGIN_STATE_LOADED) {
            reason = Reason("plugin.error.provider_skipped", requirement.getName());
            return false;
        }

        // 版本一律取运行期事实：lib provider 报库版本，普通插件报自己的版本。
        const std::string& provided =
            provider.libVersion.empty() ? provider.runtimeVersion : provider.libVersion;
        ShotVersion providedVersion;
        if (!providedVersion.parse(provided)) {
            reason = Reason("plugin.error.provider_no_version", requirement.getName());
            return false;
        }
        if (!providedVersion.satisfies(requirement.getOp(), requirement.getVersion())) {
            reason = Reason("plugin.error.version_mismatch", requirement.getRaw(), provided);
            return false;
        }
    }
    return true;
}

PluginManager::~PluginManager() {
    unloadAll();
}

bool PluginManager::acquireModule(const std::string& dllPath, std::shared_ptr<DllHandler>& dll,
                                  const ShotModule*& module, Reason& reason) {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const auto it = m_modules.find(dllPath);
        if (it != m_modules.end()) {
            dll = it->second.dll;
            module = it->second.module;
            return true;
        }
    }

    // LoadLibrary / 校验 / module->init 都是插件代码或系统调用：必须在数据锁外做，
    // 否则插件 init 里回调宿主服务（查配置目录等）会和这把锁互相等待。
    std::shared_ptr<DllHandler> handler;
    try {
        // 包目录插件把 <pkg>/runtime 加进本模块的 DLL 搜索路径（句柄析构时撤销）；
        // 平铺插件传空表，仍走原来的搜索顺序。
        // 加载路径显式转绝对：宿主以 "./plugins" 扫描时记录里是相对路径，而
        // AddDllDirectory / LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR 只接受绝对路径
        // （相对路径会让包目录插件加载失败）。记录本身保持相对路径不变，plugin_list
        // 暴露的 dllPath 行为与旧版一致。
        std::error_code pathEc;
        const std::filesystem::path loadPath = std::filesystem::absolute(dllPath, pathEc);
        const std::string loaderPath = pathEc ? dllPath : loadPath.string();
        handler = std::make_shared<DllHandler>(loaderPath, packageSearchDirs(loaderPath));
    } catch (const std::exception& e) {
        reason = Reason("plugin.error.dll_load", e.what());
        return false;
    }

    const ShotModule* loaded = nullptr;
    if (!resolveModule(handler, loaded, reason)) {
        return false;
    }
    if (!initModule(dllPath, loaded, reason)) {
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        // 热加载与启动加载都在 main 线程串行执行，这里再查一次只是防御性写法。
        const auto it = m_modules.find(dllPath);
        if (it != m_modules.end()) {
            dll = it->second.dll;
            module = it->second.module;
            return true;
        }
        ModuleEntry entry;
        entry.dll = handler;
        entry.module = loaded;
        entry.instanceCount = 0;
        m_modules.emplace(dllPath, std::move(entry));
    }
    dll = std::move(handler);
    module = loaded;
    return true;
}

PluginManager::CreatedPlugin PluginManager::createPlugin(const std::shared_ptr<DllHandler>& dll,
                                                         const ShotModule* module, uint32_t index,
                                                         const std::string& id,
                                                         const std::string& name,
                                                         const std::string& version,
                                                         bool hasMetadata) {
    CreatedPlugin created;
    void* instance = module->create(index, &Host::g_hostServices);
    if (instance == nullptr) {
        created.reason = Reason("plugin.error.create_null");
        return created;
    }

    void* (*const query)(void*, const char*, std::uint32_t) = module->query_interface;
    const std::string displayName = name.empty() ? ("plugin#" + std::to_string(index)) : name;

    const auto* imageProcessorOps = (query == nullptr)
        ? nullptr
        : static_cast<const ShotImageProcessorV1*>(
              query(instance, SHOT_IFACE_IMAGE_PROCESSOR, 1));
    if (imageProcessorOps != nullptr &&
        SHOT_HAS_FIELD(imageProcessorOps, ShotImageProcessorV1, process) &&
        imageProcessorOps->process != nullptr) {
        // 处理器不需要宿主侧包装：PluginManager 只记录"它是什么类型"，
        // 具体能力调用由 broker / 自检直接查 ABI 表（见 pluginTestCapabilities.cpp）。
        created.instance = std::make_shared<PluginBase>(dll, module, instance, id, displayName,
                                                        version, PluginType::ImageProcessor);
        return created;
    }

    const auto* libOps = (query == nullptr)
        ? nullptr
        : static_cast<const ShotLibProviderV1*>(query(instance, SHOT_IFACE_LIB_PROVIDER, 1));
    if (libOps != nullptr && SHOT_HAS_FIELD(libOps, ShotLibProviderV1, get_library_name) &&
        libOps->get_library_name != nullptr) {
        const char* libName = libOps->get_library_name(instance);
        if (libName != nullptr) {
            created.libName = libName;
            if (SHOT_HAS_FIELD(libOps, ShotLibProviderV1, get_library_version) &&
                libOps->get_library_version != nullptr) {
                const char* libVersion = libOps->get_library_version(instance);
                if (libVersion != nullptr) {
                    created.libVersion = libVersion;
                }
            }
            created.instance = std::make_shared<PluginBase>(dll, module, instance, id, displayName,
                                                            version, PluginType::Lib);
            return created;
        }
    }

    const auto* uiOps = (query == nullptr)
        ? nullptr
        : static_cast<const ShotUIProviderV1*>(query(instance, SHOT_IFACE_UI_PROVIDER, 1));
    if (uiOps != nullptr && SHOT_HAS_FIELD(uiOps, ShotUIProviderV1, post_to_plugin) &&
        uiOps->post_to_plugin != nullptr) {
        auto provider = std::make_shared<UIProvider>(dll, module, instance, id, displayName,
                                                     version, uiOps);
        if (!provider->init(&Host::g_hostServices)) {
            created.reason = Reason("plugin.error.ui_init");
            return created;  // provider 析构会触发 module->destroy，不泄漏实例
        }
        created.instance = std::move(provider);
        return created;
    }

    // 采集与保存能力都是"两个函数缺一不可"：只实现一半的插件按缺能力处理。
    const auto* screenCaptureOps = (query == nullptr)
        ? nullptr
        : static_cast<const ShotScreenCaptureV1*>(query(instance, SHOT_IFACE_SCREEN_CAPTURE, 1));
    if (screenCaptureOps != nullptr &&
        SHOT_HAS_FIELD(screenCaptureOps, ShotScreenCaptureV1, capture) &&
        screenCaptureOps->describe != nullptr && screenCaptureOps->capture != nullptr) {
        created.instance = std::make_shared<PluginBase>(dll, module, instance, id, displayName,
                                                        version, PluginType::ScreenCapture);
        return created;
    }

    const auto* imageSaverOps = (query == nullptr)
        ? nullptr
        : static_cast<const ShotImageSaverV1*>(query(instance, SHOT_IFACE_IMAGE_SAVER, 1));
    if (imageSaverOps != nullptr && SHOT_HAS_FIELD(imageSaverOps, ShotImageSaverV1, save) &&
        imageSaverOps->save != nullptr) {
        created.instance = std::make_shared<PluginBase>(dll, module, instance, id, displayName,
                                                        version, PluginType::ImageSaver);
        return created;
    }

    // 五种具名能力都认不出来：可能是"纯订阅者 / 纯配置项"插件（例如 clipboard.main
    // 只声明 shot.configurable、在 create 里订阅事件）。这类插件没有能力表
    // 可以包装，但实例、配置项与事件订阅都是有效的：只要 metadata 声明过它，就用
    // 基类包成 Generic 继续加载 —— 注册表照常列 LOADED、列表目录能枚举它的配置项、
    // 启停走同一套生命周期（destroy 里由插件自己退订）。
    //
    // 没有 metadata 的包保持原有行为：来源解释不清的实例按"无法识别"销毁并跳过，
    // 不把坏 DLL / 老插件静默挂进宿主。
    if (hasMetadata) {
        created.instance = std::make_shared<PluginBase>(dll, module, instance, id, displayName,
                                                        version, PluginType::Generic);
        spdlog::info("  + {}（通用插件：无具名能力，按配置项/事件订阅加载）", displayName);
        return created;
    }
    // 认不出能力又没有 metadata：必须自己把实例还给插件销毁，宿主绝不 delete 插件对象。
    module->destroy(instance);
    created.reason = Reason("plugin.error.no_metadata");
    return created;
}

bool PluginManager::loadPlugins(const std::string& dir) {
    namespace fs = std::filesystem;
    if (!fs::exists(dir) || !fs::is_directory(dir)) {
        spdlog::error("Plugin directory does not exist or is not a directory: {}", dir);
        return false;
    }

    // ---- 阶段 0：读禁用列表。缺键 = 没有插件被禁用，不是错误。 ----
    const std::vector<std::string> disabled = readDisabledList();
    const auto isDisabled = [&disabled](const std::string& id) {
        return std::find(disabled.begin(), disabled.end(), id) != disabled.end();
    };

    // ---- 阶段 1：扫目录，读每个 DLL 尾部的 metadata，建记录表 ----
    // 支持平铺插件（plugins/*.dll）与包目录插件（plugins/<pkg>/*.dll + <pkg>/runtime/）。
    const std::vector<std::string> dllPaths = scanPluginDllPaths(dir);

    std::vector<Record> records;
    std::map<std::string, PluginPackageMeta> packageMeta;
    for (const std::string& path : dllPaths) {
        PluginPackageMeta package;
        std::string error;
        if (!package.readFromFile(path, error)) {
            spdlog::info("Note: {} 没有可用的元数据（{}），按无依赖处理，最后加载", path, error);
            Record record;
            record.info.dllPath = path;
            record.info.id = fallbackId(path, 0);
            record.info.name = record.info.id;
            record.info.reason = Reason("plugin.state.not_loaded");
            record.info.state = SHOT_PLUGIN_STATE_FAILED;
            record.opaque = true;
            record.placeholder = true;
            records.push_back(std::move(record));
            continue;
        }
        // 元数据顺手缓存起来：以后热加载单个包时直接复用，不用再读一遍文件尾。
        packageMeta[path] = package;
        const auto& entries = package.getMetaData();
        for (std::uint32_t i = 0; i < entries.size(); ++i) {
            Record record;
            record.info.dllPath = path;
            record.info.id = entries[i].id;
            record.info.name = entries[i].name.empty() ? entries[i].id : entries[i].name;
            record.info.version = entries[i].version;
            record.info.reason = Reason("plugin.state.not_loaded");
            record.info.state = SHOT_PLUGIN_STATE_FAILED;
            record.index = i;
            record.hasMeta = true;
            record.meta = entries[i];
            record.runtimeName = record.info.name;
            record.runtimeVersion = record.info.version;
            records.push_back(std::move(record));
        }
    }

    // ---- 阶段 2：建"提供者 → 记录"索引（插件 id 与它 provides 的名字都算） ----
    std::map<std::string, std::size_t> providers;
    for (std::size_t i = 0; i < records.size(); ++i) {
        if (!records[i].hasMeta) {
            continue;
        }
        const auto add = [&](const std::string& name) {
            const auto it = providers.find(name);
            if (it == providers.end()) {
                providers[name] = i;
            } else if (it->second != i) {
                spdlog::warn("提供者 {} 重复（{} 与 {}），用前者", name,
                             records[it->second].info.id, records[i].info.id);
            }
        };
        add(records[i].info.id);
        for (const std::string& provided : records[i].meta.provides) {
            add(provided);
        }
    }

    // ---- 阶段 2b：建"接口 id → 声明实现它的记录"索引 ----
    // consumes 的拓扑边用它：消费方 A 声明 consumes 里每个接口 I，所有 metadata
    // interfaces 含 I 的记录都要排在 A 之前。这里只信声明（加载前预筛）；运行期
    // 是否真的实现了该接口由消费方通过 broker 的 query_interface 判定。
    // 声明了但没有提供者不算错误：consumes 是声明式依赖，不是硬依赖。
    std::map<std::string, std::vector<std::size_t>> interfaceProviders;
    for (std::size_t i = 0; i < records.size(); ++i) {
        if (!records[i].hasMeta) {
            continue;
        }
        for (const std::string& interfaceId : records[i].meta.interfaces) {
            interfaceProviders[interfaceId].push_back(i);
        }
    }

    // ---- 阶段 3：拓扑排序（提供者先于依赖者）；无元数据的包排在最后 ----
    std::vector<std::size_t> order;
    std::vector<int> state(records.size(), 0);  // 0=未访问 1=访问中 2=完成
    std::function<void(std::size_t)> visit = [&](std::size_t index) {
        if (state[index] != 0) {
            if (state[index] == 1) {
                spdlog::warn("依赖成环，涉及 {}，按发现顺序继续", records[index].info.id);
            }
            return;
        }
        state[index] = 1;
        if (records[index].hasMeta) {
            for (const PluginRequirement& requirement : records[index].meta.requireList) {
                const auto it = providers.find(requirement.getName());
                if (it != providers.end() && it->second != index) {
                    visit(it->second);
                }
            }
            // consumes：把提供者排在消费方之前（提供者先加载、后卸载）。多个提供者
            // 全部加边；没有提供者就跳过——不阻塞加载，也不报错。
            for (const std::string& consumed : records[index].meta.consumes) {
                const auto it = interfaceProviders.find(consumed);
                if (it == interfaceProviders.end()) {
                    continue;
                }
                for (const std::size_t providerIndex : it->second) {
                    if (providerIndex != index) {
                        visit(providerIndex);
                    }
                }
            }
        }
        state[index] = 2;
        order.push_back(index);
    };
    for (std::size_t i = 0; i < records.size(); ++i) {
        if (records[i].hasMeta) {
            visit(i);
        }
    }
    for (std::size_t i = 0; i < records.size(); ++i) {
        if (!records[i].hasMeta) {
            order.push_back(i);
        }
    }

    // ---- 阶段 4：按顺序加载 ----
    std::map<std::string, Reason> moduleFailures;  // 同一个包的多条记录只尝试一次

    for (const std::size_t recordIndex : order) {
        // 先处理无元数据的包：没有声明，失败开放——把模块表里每个索引都登记一遍。
        if (records[recordIndex].opaque) {
            const std::string dllPath = records[recordIndex].info.dllPath;
            std::shared_ptr<DllHandler> dll;
            const ShotModule* module = nullptr;
            Reason reason;
            if (!acquireModule(dllPath, dll, module, reason)) {
                // 整个包装不上：占位记录转成真实失败记录，让注册表能解释原因。
                records[recordIndex].placeholder = false;
                records[recordIndex].info.state = SHOT_PLUGIN_STATE_FAILED;
                records[recordIndex].info.reason = reason;
                spdlog::warn("Failed to load plugin module: {}（{}）", dllPath, reason.chinese());
                continue;
            }
            const std::uint32_t pluginCount = module->plugin_count;
            for (std::uint32_t i = 0; i < pluginCount; ++i) {
                Record created;
                created.info.dllPath = dllPath;
                created.info.id = fallbackId(dllPath, i);
                created.info.name = created.info.id;
                created.info.state = SHOT_PLUGIN_STATE_FAILED;
                created.info.reason = Reason("plugin.state.not_loaded");
                created.index = i;
                created.opaque = true;
                ShotPluginInfo info{};
                if (fetchIdentity(module, i, info)) {
                    created.info.id = info.id;
                    created.info.name = (info.name != nullptr) ? info.name : info.id;
                    if (info.version != nullptr) {
                        created.info.version = info.version;
                    }
                    created.runtimeName = created.info.name;
                    created.runtimeVersion = created.info.version;
                }
                if (isDisabled(created.info.id)) {
                    created.info.state = SHOT_PLUGIN_STATE_DISABLED;
                    created.info.reason = Reason("plugin.state.disabled");
                    records.push_back(std::move(created));
                    continue;
                }
                CreatedPlugin plugin = createPlugin(dll, module, i, created.info.id,
                                                    created.info.name, created.info.version,
                                                    /*hasMetadata=*/false);
                if (plugin.instance == nullptr) {
                    created.info.state = SHOT_PLUGIN_STATE_FAILED;
                    created.info.reason = plugin.reason;
                    spdlog::warn("  - {} 跳过：{}", created.info.id, plugin.reason.chinese());
                    records.push_back(std::move(created));
                    continue;
                }
                created.info.state = SHOT_PLUGIN_STATE_LOADED;
                created.info.loaded = true;
                created.info.reason.clear();
                created.libName = plugin.libName;
                created.libVersion = plugin.libVersion;
                const std::string displayName = plugin.instance->getName();
                records.push_back(std::move(created));
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    registerInstanceLocked(dllPath, plugin.instance);
                }
                spdlog::info("  + {}", displayName);
            }
            continue;
        }

        Record& record = records[recordIndex];
        const std::string dllPath = record.info.dllPath;

        // 禁用检查（一）：按 metadata 的 id。命中就不创建实例，连 DLL 都不用装。
        if (isDisabled(record.info.id)) {
            record.info.state = SHOT_PLUGIN_STATE_DISABLED;
            record.info.reason = Reason("plugin.state.disabled");
            spdlog::info("  - {} 已禁用，跳过", record.info.id);
            continue;
        }

        const auto failedModule = moduleFailures.find(dllPath);
        if (failedModule != moduleFailures.end()) {
            record.info.state = SHOT_PLUGIN_STATE_FAILED;
            record.info.reason = failedModule->second;
            spdlog::warn("Failed to load plugin module: {}（{}）", dllPath, record.info.reason.chinese());
            continue;
        }

        std::shared_ptr<DllHandler> dll;
        const ShotModule* module = nullptr;
        Reason reason;
        if (!acquireModule(dllPath, dll, module, reason)) {
            moduleFailures[dllPath] = reason;
            record.info.state = SHOT_PLUGIN_STATE_FAILED;
            record.info.reason = reason;
            spdlog::warn("Failed to load plugin module: {}（{}）", dllPath, reason.chinese());
            continue;
        }

        // get_info 是运行期权威：两者不一致时只警告，仍按 get_info 的值走。
        ShotPluginInfo info{};
        if (fetchIdentity(module, record.index, info)) {
            if (info.id != nullptr) {
                record.info.id = info.id;
            }
            if (info.name != nullptr) {
                record.info.name = info.name;
            }
            if (info.version != nullptr) {
                record.info.version = info.version;
            }
            record.runtimeName = record.info.name;
            record.runtimeVersion = record.info.version;
            if (record.hasMeta) {
                const auto warnMismatch = [&](const char* field, const std::string& declared,
                                              const char* actual) {
                    spdlog::warn("{} #{} 元数据与 get_info 不一致：{} 声明 \"{}\"，实际 \"{}\""
                                 "（以 get_info 为准）",
                                 dllPath, record.index, field, declared, actual);
                };
                if (record.meta.id != info.id) {
                    warnMismatch("id", record.meta.id, info.id);
                }
                if (info.name != nullptr && !record.meta.name.empty() &&
                    record.meta.name != info.name) {
                    warnMismatch("name", record.meta.name, info.name);
                }
                if (info.version != nullptr && !record.meta.version.empty() &&
                    record.meta.version != info.version) {
                    warnMismatch("version", record.meta.version, info.version);
                }
            }
        }

        // 禁用检查（二）：metadata 写错时以 get_info 为准，所以运行期 id 也要查一次。
        if (isDisabled(record.info.id)) {
            record.info.state = SHOT_PLUGIN_STATE_DISABLED;
            record.info.reason = Reason("plugin.state.disabled");
            spdlog::info("  - {} 已禁用，跳过", record.info.id);
            continue;
        }

        if (!checkRequirements(record, providers, records, reason)) {
            record.info.state = SHOT_PLUGIN_STATE_FAILED;
            record.info.reason = reason;
            spdlog::warn("  - {} 跳过：{}", record.info.id, reason.chinese());
            continue;
        }

        CreatedPlugin plugin = createPlugin(dll, module, record.index, record.info.id,
                                            record.info.name, record.info.version,
                                            /*hasMetadata=*/true);
        if (plugin.instance == nullptr) {
            record.info.state = SHOT_PLUGIN_STATE_FAILED;
            record.info.reason = plugin.reason;
            spdlog::warn("  - {} 跳过：{}", record.info.id, plugin.reason.chinese());
            continue;
        }
        record.libName = plugin.libName;
        record.libVersion = plugin.libVersion;
        record.info.state = SHOT_PLUGIN_STATE_LOADED;
        record.info.loaded = true;
        record.info.reason.clear();
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            registerInstanceLocked(dllPath, plugin.instance);
        }
        spdlog::info("  + {}", record.info.name);
    }

    // ---- 阶段 5：每个 DLL 一行汇总 ----
    std::vector<std::pair<std::string, std::uint32_t>> moduleSummaries;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const auto& [path, entry] : m_modules) {
            moduleSummaries.emplace_back(path, static_cast<std::uint32_t>(entry.instanceCount));
        }
    }
    for (const auto& [path, count] : moduleSummaries) {
        if (count > 0) {
            spdlog::info("Successfully loaded module: {} ({} plugins, abi {}.{})", path, count,
                         SHOT_ABI_MAJOR, SHOT_ABI_MINOR);
        } else {
            spdlog::info("Module loaded but no plugin was usable: {}", path);
        }
    }
    // 整理最终记录：无元数据包的占位记录不对外暴露。
    std::vector<Record> finalRecords;
    finalRecords.reserve(records.size());
    for (Record& record : records) {
        if (!record.placeholder) {
            finalRecords.push_back(std::move(record));
        }
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_packageMeta = std::move(packageMeta);
        m_records = std::move(finalRecords);
        m_recordIds.clear();
        for (std::size_t i = 0; i < m_records.size(); ++i) {
            const std::string& id = m_records[i].info.id;
            if (m_recordIds.find(id) != m_recordIds.end()) {
                spdlog::warn("插件 id 重复：{}，注册表只用第一条", id);
                continue;
            }
            m_recordIds[id] = i;
        }
        m_disabled = disabled;
    }
    // 第一次运行还没有这个键：写一次空数组，让配置文件从一开始就是完整的。
    persistDisabledList();
    // 记住目录与文件指纹基线：运行期热重扫（rescanPlugins）靠它判断"多了/少了/换了
    // 哪个文件"。指纹在加载完成后取，所以加载期间被替换的文件下一次重扫能发现。
    std::map<std::string, Host::PluginFileFingerprint> fingerprints;
    Host::scanPluginFiles(dir, fingerprints);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_pluginDir = dir;
        m_dllFingerprints = std::move(fingerprints);
    }
    return true;
}

bool PluginManager::rescanPlugins(PluginRescanReport& report) {
    report = PluginRescanReport{};

    // 目录和基线在锁内各取一份快照：本函数只在 main 线程跑，但查询线程会并发读
    // 这些成员，取快照比长期持锁安全。
    std::string dir;
    std::map<std::string, Host::PluginFileFingerprint> known;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        dir = m_pluginDir;
        known = m_dllFingerprints;
    }
    if (dir.empty()) {
        spdlog::warn("Plugin rescan: 还没有成功加载过插件目录，忽略本次请求");
        return false;
    }
    std::map<std::string, Host::PluginFileFingerprint> current;
    if (!Host::scanPluginFiles(dir, current)) {
        spdlog::warn("Plugin rescan: 插件目录 {} 不可读，跳过本轮", dir);
        return false;
    }

    // ---- 分类：目录现状 vs 上次基线。路径是 map 的 key，天然排好序 ----
    std::vector<std::string> addedPaths;
    std::vector<std::string> removedPaths;
    std::vector<std::string> modifiedPaths;
    for (const auto& [path, fingerprint] : current) {
        const auto it = known.find(path);
        if (it == known.end()) {
            addedPaths.push_back(path);
        } else if (!(it->second == fingerprint)) {
            modifiedPaths.push_back(path);
        }
    }
    for (const auto& [path, fingerprint] : known) {
        (void)fingerprint;
        if (current.find(path) == current.end()) {
            removedPaths.push_back(path);
        }
    }
    if (addedPaths.empty() && removedPaths.empty() && modifiedPaths.empty()) {
        return false;  // 指纹没变：安静的幂等调用
    }
    spdlog::info("Plugin rescan: 插件目录有变化（新增 {} / 删除 {} / 修改 {} 个文件）",
                 addedPaths.size(), removedPaths.size(), modifiedPaths.size());

    // ---- 第一步：卸载被删除/被替换的包；有活消费者就整包跳过 ----
    std::set<std::string> unloadCandidates(removedPaths.begin(), removedPaths.end());
    unloadCandidates.insert(modifiedPaths.begin(), modifiedPaths.end());
    std::set<std::string> unloadedPaths;    /**< 已成功卸载（记录已删）的包 */
    std::set<std::string> visiting;         /**< 递归卸载的访问中集合，兜住 consumes 成环 */
    std::map<std::string, std::vector<std::string>> unloadedIdsByPath; /**< 包 -> 卸载的插件 id */
    std::map<std::string, std::string> skipText;  /**< 包 -> 中文跳过原因（只用于日志） */
    std::vector<std::string> unloadTargets = removedPaths;
    unloadTargets.insert(unloadTargets.end(), modifiedPaths.begin(), modifiedPaths.end());

    // 递归卸载：包 P 有"也要卸载"的消费者 Q 时，必须先卸 Q 再卸 P（v2 卸载方向）。
    // / 返回 false = P 被仍在加载的外部消费者挡住，P 保持原状。
    std::function<bool(const std::string&)> unloadWithConsumers =
        [&](const std::string& path) -> bool {
        if (unloadedPaths.count(path) != 0) {
            return true;
        }
        const auto knownSkip = skipText.find(path);
        if (knownSkip != skipText.end()) {
            return false;
        }
        if (!visiting.insert(path).second) {
            skipText[path] = "consumes 依赖成环，无法确定卸载顺序";
            return false;
        }
        std::vector<std::string> consumersToUnload;
        std::vector<std::string> blockers;
        for (const InstalledPlugin& consumer : findPackageConsumers(path)) {
            if (unloadCandidates.count(consumer.dllPath) != 0) {
                consumersToUnload.push_back(consumer.dllPath);
            } else {
                blockers.push_back(consumer.id);
            }
        }
        if (!blockers.empty()) {
            skipText[path] = "仍被已加载消费者 " + joinPluginIds(blockers) +
                             " 依赖（消费者加载期间不能先卸提供者）";
            visiting.erase(path);
            return false;
        }
        for (const std::string& consumerPath : consumersToUnload) {
            if (unloadWithConsumers(consumerPath)) {
                continue;
            }
            skipText[path] = "其消费者包 " + consumerPath + " 无法安全卸载";
            visiting.erase(path);
            return false;
        }
        std::vector<std::string> removedIds;
        Reason reason;
        const bool unloaded = unloadPackage(path, removedIds, reason);
        visiting.erase(path);
        if (!unloaded) {
            skipText[path] = reason.empty() ? "卸载失败" : reason.chinese();
            return false;
        }
        unloadedPaths.insert(path);
        report.unloadedIds.insert(report.unloadedIds.end(), removedIds.begin(), removedIds.end());
        unloadedIdsByPath[path] = std::move(removedIds);
        spdlog::info("Plugin rescan: 已卸载包 {}（{} 个插件）", path,
                     unloadedIdsByPath[path].size());
        return true;
    };

    for (const std::string& path : unloadTargets) {
        if (unloadWithConsumers(path)) {
            continue;
        }
        report.skippedPackages.push_back(path);
        spdlog::warn("Plugin rescan: 跳过 {}：{}；请先禁用消费者或重启宿主后再删除/替换",
                     path, skipText[path]);
    }

    // 被真正删除的包：逐插件登记 Removed 变化（替换的包等重新加载后再发一条最终状态）。
    for (const std::string& path : removedPaths) {
        const auto it = unloadedIdsByPath.find(path);
        if (it == unloadedIdsByPath.end()) {
            continue;  // 被消费者挡住的包：文件不在了但内存里继续用，下一次重扫再试
        }
        for (const std::string& id : it->second) {
            PluginRescanChange change;
            change.kind = PluginRescanChange::Kind::Removed;
            change.id = id;
            change.state = SHOT_PLUGIN_STATE_DISABLED;
            report.changes.push_back(std::move(change));
            ++report.removedCount;
        }
    }

    // ---- 第二步：加载新增包 + 被替换后重新加载的包 ----
    std::vector<std::string> loadPaths(addedPaths.begin(), addedPaths.end());
    std::set<std::string> replacedPaths;
    for (const std::string& path : modifiedPaths) {
        if (unloadedPaths.count(path) == 0) {
            continue;  // 被消费者挡住：旧版本继续用，不重载
        }
        loadPaths.push_back(path);
        replacedPaths.insert(path);
    }
    std::sort(loadPaths.begin(), loadPaths.end());
    if (!loadPaths.empty()) {
        loadPackages(loadPaths, replacedPaths, report);
    }

    // ---- 第三步：更新指纹基线。跳过的包保持旧基线，下一次重扫（或手动触发）
    // 还会再试；处理过的（含加载失败的）写入新基线，避免同一个坏文件反复重试刷日志。
    const std::set<std::string> skippedPaths(report.skippedPackages.begin(),
                                             report.skippedPackages.end());
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const std::string& path : removedPaths) {
            if (skippedPaths.count(path) == 0) {
                m_dllFingerprints.erase(path);
            }
        }
        for (const std::string& path : loadPaths) {
            const auto it = current.find(path);
            if (it != current.end()) {
                m_dllFingerprints[path] = it->second;
            }
        }
    }
    spdlog::info("Plugin rescan: 新增 {} / 移除 {} / 重载 {} / 失败 {} / 禁用 {}，跳过 {} 个包",
                 report.addedCount, report.removedCount, report.reloadedCount,
                 report.failedCount, report.disabledCount, report.skippedPackages.size());
    return report.hasChanges() || !report.skippedPackages.empty();
}

std::vector<InstalledPlugin> PluginManager::findPackageConsumers(const std::string& dllPath) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    // 包内插件通过 metadata 声明提供了哪些接口；没有 metadata 的包没有声明，按
    // "没有可被消费的能力"处理（与启动加载的失败开放策略一致）。
    std::vector<std::string> interfaces;
    for (const Record& record : m_records) {
        if (record.info.dllPath != dllPath || !record.hasMeta) {
            continue;
        }
        interfaces.insert(interfaces.end(), record.meta.interfaces.begin(),
                          record.meta.interfaces.end());
    }
    if (interfaces.empty()) {
        return {};
    }
    const auto consumesAny = [&interfaces](const Record& consumer) {
        for (const std::string& consumed : consumer.meta.consumes) {
            if (std::find(interfaces.begin(), interfaces.end(), consumed) != interfaces.end()) {
                return true;
            }
        }
        return false;
    };
    std::vector<InstalledPlugin> consumers;
    std::set<std::string> seen;
    for (const auto& instance : m_instances) {
        if (instance == nullptr) {
            continue;
        }
        const Record* consumer = findRecordLocked(instance->getId());
        // 同包内互相消费不算阻挡：包内按逆加载顺序销毁，消费者先死。
        if (consumer == nullptr || consumer->info.dllPath == dllPath) {
            continue;
        }
        if (consumesAny(*consumer) && seen.insert(consumer->info.id).second) {
            consumers.push_back(consumer->info);
        }
    }
    return consumers;
}

bool PluginManager::unloadPackage(const std::string& dllPath, std::vector<std::string>& removedIds,
                                  Reason& reason) {
    reason.clear();
    removedIds.clear();
    std::vector<std::shared_ptr<PluginBase>> instances;
    std::shared_ptr<DllHandler> dllToRelease;
    const ShotModule* moduleToShutdown = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const Record& record : m_records) {
            if (record.info.dllPath == dllPath) {
                removedIds.push_back(record.info.id);
            }
        }
        const auto moduleIt = m_modules.find(dllPath);
        if (removedIds.empty() && moduleIt == m_modules.end()) {
            return true;  // 没有这个包（防御；调用方只对已知路径调用）
        }
        // 按全局加载顺序收集这个包的实例；销毁在锁外按逆序做。
        for (const auto& instance : m_instances) {
            if (instance == nullptr) {
                continue;
            }
            const Record* record = findRecordLocked(instance->getId());
            if (record != nullptr && record->info.dllPath == dllPath) {
                instances.push_back(instance);
            }
        }
        // 记录先删：之后任何查询都看不到这个包；实例稍后才真正销毁，日志里也不会
        // 出现"记录还在、实例已经没了"的中间态。
        m_records.erase(std::remove_if(m_records.begin(), m_records.end(),
                                       [&dllPath](const Record& record) {
                                           return record.info.dllPath == dllPath;
                                       }),
                        m_records.end());
        m_recordIds.clear();
        for (std::size_t index = 0; index < m_records.size(); ++index) {
            m_recordIds.emplace(m_records[index].info.id, index);
        }
        // 模块实例计数不再可信（记录都删了），直接把句柄摘出来交给锁外收尾。
        if (moduleIt != m_modules.end()) {
            dllToRelease = moduleIt->second.dll;
            moduleToShutdown = moduleIt->second.module;
            m_modules.erase(moduleIt);
        }
    }
    // UI 插件先收 shutdown 通知（与 unloadAll 的顺序一致）。
    for (const auto& instance : instances) {
        if (const auto uiProvider = std::dynamic_pointer_cast<UIProvider>(instance)) {
            uiProvider->postToPlugin(makeShutdownEvent());
            uiProvider->deinit();
        }
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const auto& instance : instances) {
            eraseInstanceLocked(instance);
        }
    }
    // 顺序有讲究：先让每个实例走完 destroy，再 shutdown 模块，最后放手 DLL。
    for (auto it = instances.rbegin(); it != instances.rend(); ++it) {
        it->reset();
    }
    instances.clear();
    if (moduleToShutdown != nullptr && moduleToShutdown->shutdown != nullptr) {
        moduleToShutdown->shutdown();
    }
    dllToRelease.reset();
    return true;
}

void PluginManager::loadPackages(const std::vector<std::string>& dllPaths,
                                 const std::set<std::string>& replacedPaths,
                                 PluginRescanReport& report) {
    // 禁用列表与现有记录各取一份快照：新包的默认启用、依赖判定都基于它。
    std::vector<std::string> disabled;
    std::vector<Record> all;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        disabled = m_disabled;
        all = m_records;
    }
    const std::size_t existingCount = all.size();
    const auto isDisabled = [&disabled](const std::string& id) {
        return std::find(disabled.begin(), disabled.end(), id) != disabled.end();
    };
    const auto isReplaced = [&replacedPaths](const std::string& path) {
        return replacedPaths.count(path) != 0;
    };

    // ---- 阶段 1：为这批文件建记录（有 metadata 按声明，没有的按占位交给阶段 4）----
    std::map<std::string, PluginPackageMeta> packageMeta;
    for (const std::string& path : dllPaths) {
        PluginPackageMeta package;
        std::string error;
        if (!package.readFromFile(path, error)) {
            spdlog::info("Note: {} 没有可用的元数据（{}），按无依赖处理，最后加载", path, error);
            Record record;
            record.info.dllPath = path;
            record.info.id = fallbackId(path, 0);
            record.info.name = record.info.id;
            record.info.reason = Reason("plugin.state.not_loaded");
            record.info.state = SHOT_PLUGIN_STATE_FAILED;
            record.opaque = true;
            record.placeholder = true;
            all.push_back(std::move(record));
            continue;
        }
        packageMeta[path] = package;
        const auto& entries = package.getMetaData();
        for (std::uint32_t index = 0; index < entries.size(); ++index) {
            Record record;
            record.info.dllPath = path;
            record.info.id = entries[index].id;
            record.info.name = entries[index].name.empty() ? entries[index].id : entries[index].name;
            record.info.version = entries[index].version;
            record.info.reason = Reason("plugin.state.not_loaded");
            record.info.state = SHOT_PLUGIN_STATE_FAILED;
            record.index = index;
            record.hasMeta = true;
            record.meta = entries[index];
            record.runtimeName = record.info.name;
            record.runtimeVersion = record.info.version;
            all.push_back(std::move(record));
        }
    }

    // ---- 阶段 2：提供者/接口索引（现有记录 + 这批新记录；先到先得与启动一致）----
    std::map<std::string, std::size_t> providers;
    std::map<std::string, std::vector<std::size_t>> interfaceProviders;
    for (std::size_t index = 0; index < all.size(); ++index) {
        if (!all[index].hasMeta) {
            continue;
        }
        providers.emplace(all[index].info.id, index);
        for (const std::string& provided : all[index].meta.provides) {
            providers.emplace(provided, index);
        }
        for (const std::string& interfaceId : all[index].meta.interfaces) {
            interfaceProviders[interfaceId].push_back(index);
        }
    }

    // ---- 阶段 3：只给这批新记录排序；已加载的包已经就位，不参与 ----
    std::vector<std::size_t> order;
    std::vector<int> state(all.size(), 0);
    std::function<void(std::size_t)> visit = [&](std::size_t index) {
        if (index < existingCount) {
            return;  // 已有包：顺序早已确定，重扫不能再动
        }
        if (state[index] != 0) {
            if (state[index] == 1) {
                spdlog::warn("Plugin rescan: 依赖成环，涉及 {}，按发现顺序继续",
                             all[index].info.id);
            }
            return;
        }
        state[index] = 1;
        if (all[index].hasMeta) {
            for (const PluginRequirement& requirement : all[index].meta.requireList) {
                const auto it = providers.find(requirement.getName());
                if (it != providers.end()) {
                    visit(it->second);
                }
            }
            // consumes：把提供者排在消费方之前；已有提供者已经加载，无需重排。
            for (const std::string& consumed : all[index].meta.consumes) {
                const auto it = interfaceProviders.find(consumed);
                if (it == interfaceProviders.end()) {
                    continue;
                }
                for (const std::size_t providerIndex : it->second) {
                    visit(providerIndex);
                }
            }
        }
        state[index] = 2;
        order.push_back(index);
    };
    for (std::size_t index = existingCount; index < all.size(); ++index) {
        if (all[index].hasMeta) {
            visit(index);
        }
    }
    for (std::size_t index = existingCount; index < all.size(); ++index) {
        if (!all[index].hasMeta) {
            order.push_back(index);  // 无 metadata 的包失败开放，排最后（与启动一致）
        }
    }

    // ---- 阶段 4：按顺序加载；单个包/插件失败只影响自己 ----
    std::vector<Record> finalBatch;
    std::map<std::string, Reason> moduleFailures;  // 同包多条记录只尝试加载一次
    const auto recordChange = [&report](PluginRescanChange::Kind kind, const std::string& id,
                                        std::uint32_t state, const Reason& reason) {
        PluginRescanChange change;
        change.kind = kind;
        change.id = id;
        change.state = state;
        change.reason = reason;
        report.changes.push_back(std::move(change));
    };
    const auto finishDisabled = [&](Record& record) {
        record.info.state = SHOT_PLUGIN_STATE_DISABLED;
        record.info.reason = Reason("plugin.state.disabled");
        record.info.loaded = false;
        ++report.disabledCount;
        recordChange(PluginRescanChange::Kind::Disabled, record.info.id,
                     SHOT_PLUGIN_STATE_DISABLED, record.info.reason);
        spdlog::info("Plugin rescan: {} 在 plugins.disabled 里，只登记不加载", record.info.id);
        finalBatch.push_back(record);
    };

    for (const std::size_t index : order) {
        Record& record = all[index];

        // 无 metadata 的包：与 loadPlugins 阶段 4 的无元数据分支同一套逻辑。
        if (record.opaque) {
            const std::string dllPath = record.info.dllPath;
            const auto failedModule = moduleFailures.find(dllPath);
            if (failedModule != moduleFailures.end()) {
                record.placeholder = false;
                record.info.state = SHOT_PLUGIN_STATE_FAILED;
                record.info.reason = failedModule->second;
                ++report.failedCount;
                recordChange(PluginRescanChange::Kind::Failed, record.info.id,
                             SHOT_PLUGIN_STATE_FAILED, failedModule->second);
                finalBatch.push_back(record);
                continue;
            }
            std::shared_ptr<DllHandler> dll;
            const ShotModule* module = nullptr;
            Reason reason;
            if (!acquireModule(dllPath, dll, module, reason)) {
                moduleFailures[dllPath] = reason;
                // 与启动一致：占位记录转成真实失败记录，让注册表能解释原因。
                record.placeholder = false;
                record.info.state = SHOT_PLUGIN_STATE_FAILED;
                record.info.reason = reason;
                ++report.failedCount;
                recordChange(PluginRescanChange::Kind::Failed, record.info.id,
                             SHOT_PLUGIN_STATE_FAILED, reason);
                spdlog::warn("Plugin rescan: 加载插件模块失败 {}（{}）", dllPath, reason.chinese());
                finalBatch.push_back(record);
                continue;
            }
            const std::uint32_t pluginCount = module->plugin_count;
            for (std::uint32_t pluginIndex = 0; pluginIndex < pluginCount; ++pluginIndex) {
                Record created;
                created.info.dllPath = dllPath;
                created.info.id = fallbackId(dllPath, pluginIndex);
                created.info.name = created.info.id;
                created.info.state = SHOT_PLUGIN_STATE_FAILED;
                created.info.reason = Reason("plugin.state.not_loaded");
                created.index = pluginIndex;
                created.opaque = true;
                ShotPluginInfo info{};
                if (fetchIdentity(module, pluginIndex, info)) {
                    created.info.id = info.id;
                    created.info.name = (info.name != nullptr) ? info.name : info.id;
                    if (info.version != nullptr) {
                        created.info.version = info.version;
                    }
                    created.runtimeName = created.info.name;
                    created.runtimeVersion = created.info.version;
                }
                if (isDisabled(created.info.id)) {
                    finishDisabled(created);
                    continue;
                }
                CreatedPlugin plugin = createPlugin(dll, module, pluginIndex, created.info.id,
                                                    created.info.name, created.info.version,
                                                    /*hasMetadata=*/false);
                if (plugin.instance == nullptr) {
                    created.info.state = SHOT_PLUGIN_STATE_FAILED;
                    created.info.reason = plugin.reason;
                    ++report.failedCount;
                    recordChange(PluginRescanChange::Kind::Failed, created.info.id,
                                 SHOT_PLUGIN_STATE_FAILED, plugin.reason);
                    spdlog::warn("Plugin rescan: {} 跳过：{}", created.info.id,
                                 plugin.reason.chinese());
                    finalBatch.push_back(std::move(created));
                    continue;
                }
                created.info.state = SHOT_PLUGIN_STATE_LOADED;
                created.info.loaded = true;
                created.info.reason.clear();
                created.libName = plugin.libName;
                created.libVersion = plugin.libVersion;
                const std::string displayName = plugin.instance->getName();
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    registerInstanceLocked(dllPath, plugin.instance);
                }
                if (isReplaced(dllPath)) {
                    ++report.reloadedCount;
                    recordChange(PluginRescanChange::Kind::Reloaded, created.info.id,
                                 SHOT_PLUGIN_STATE_LOADED, Reason());
                } else {
                    ++report.addedCount;
                    recordChange(PluginRescanChange::Kind::Added, created.info.id,
                                 SHOT_PLUGIN_STATE_LOADED, Reason());
                }
                finalBatch.push_back(std::move(created));
                spdlog::info("  + {}（重扫加载）", displayName);
            }
            continue;
        }

        const std::string dllPath = record.info.dllPath;
        const bool replaced = isReplaced(dllPath);

        // 禁用检查（一）：按 metadata 的 id；命中就不创建实例、连 DLL 都不装。
        if (isDisabled(record.info.id)) {
            finishDisabled(record);
            continue;
        }
        const auto failedModule = moduleFailures.find(dllPath);
        if (failedModule != moduleFailures.end()) {
            record.info.state = SHOT_PLUGIN_STATE_FAILED;
            record.info.reason = failedModule->second;
            ++report.failedCount;
            recordChange(PluginRescanChange::Kind::Failed, record.info.id,
                         SHOT_PLUGIN_STATE_FAILED, failedModule->second);
            spdlog::warn("Plugin rescan: 加载插件模块失败 {}（{}）", dllPath,
                         failedModule->second.chinese());
            finalBatch.push_back(record);
            continue;
        }
        std::shared_ptr<DllHandler> dll;
        const ShotModule* module = nullptr;
        Reason reason;
        if (!acquireModule(dllPath, dll, module, reason)) {
            moduleFailures[dllPath] = reason;
            record.info.state = SHOT_PLUGIN_STATE_FAILED;
            record.info.reason = reason;
            ++report.failedCount;
            recordChange(PluginRescanChange::Kind::Failed, record.info.id,
                         SHOT_PLUGIN_STATE_FAILED, reason);
            spdlog::warn("Plugin rescan: 加载插件模块失败 {}（{}）", dllPath, reason.chinese());
            finalBatch.push_back(record);
            continue;
        }
        // get_info 是运行期权威（与启动一致）；元数据漂移只告警，仍按 get_info 走。
        ShotPluginInfo info{};
        if (fetchIdentity(module, record.index, info)) {
            if (info.id != nullptr) {
                if (record.hasMeta && record.meta.id != info.id) {
                    spdlog::warn("Plugin rescan: {} #{} 元数据 id \"{}\" 与 get_info \"{}\" 不一致"
                                 "（以 get_info 为准）",
                                 dllPath, record.index, record.meta.id, info.id);
                }
                record.info.id = info.id;
            }
            if (info.name != nullptr) {
                record.info.name = info.name;
            }
            if (info.version != nullptr) {
                record.info.version = info.version;
            }
            record.runtimeName = record.info.name;
            record.runtimeVersion = record.info.version;
        }
        // 禁用检查（二）：metadata 写错时以 get_info 为准，所以运行期 id 也要查一次。
        if (isDisabled(record.info.id)) {
            finishDisabled(record);
            continue;
        }
        if (!checkRequirements(record, providers, all, reason)) {
            record.info.state = SHOT_PLUGIN_STATE_FAILED;
            record.info.reason = reason;
            ++report.failedCount;
            recordChange(PluginRescanChange::Kind::Failed, record.info.id,
                         SHOT_PLUGIN_STATE_FAILED, reason);
            spdlog::warn("Plugin rescan: {} 跳过：{}", record.info.id, reason.chinese());
            finalBatch.push_back(record);
            continue;
        }
        CreatedPlugin plugin = createPlugin(dll, module, record.index, record.info.id,
                                            record.info.name, record.info.version,
                                            /*hasMetadata=*/true);
        if (plugin.instance == nullptr) {
            record.info.state = SHOT_PLUGIN_STATE_FAILED;
            record.info.reason = plugin.reason;
            ++report.failedCount;
            recordChange(PluginRescanChange::Kind::Failed, record.info.id,
                         SHOT_PLUGIN_STATE_FAILED, plugin.reason);
            spdlog::warn("Plugin rescan: {} 跳过：{}", record.info.id, plugin.reason.chinese());
            finalBatch.push_back(record);
            continue;
        }
        record.libName = plugin.libName;
        record.libVersion = plugin.libVersion;
        record.info.state = SHOT_PLUGIN_STATE_LOADED;
        record.info.loaded = true;
        record.info.reason.clear();
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            registerInstanceLocked(dllPath, plugin.instance);
        }
        if (replaced) {
            ++report.reloadedCount;
            recordChange(PluginRescanChange::Kind::Reloaded, record.info.id,
                         SHOT_PLUGIN_STATE_LOADED, Reason());
        } else {
            ++report.addedCount;
            recordChange(PluginRescanChange::Kind::Added, record.info.id,
                         SHOT_PLUGIN_STATE_LOADED, Reason());
        }
        spdlog::info("  + {}（重扫加载）", record.info.name);
        finalBatch.push_back(record);
    }

    // ---- 阶段 5：把这批记录并回管理器（替换包的旧记录已在第一步删掉）----
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (auto& [path, package] : packageMeta) {
            m_packageMeta[path] = std::move(package);
        }
        m_records.insert(m_records.end(), finalBatch.begin(), finalBatch.end());
        m_recordIds.clear();
        for (std::size_t index = 0; index < m_records.size(); ++index) {
            const std::string& id = m_records[index].info.id;
            if (!m_recordIds.emplace(id, index).second) {
                spdlog::warn("插件 id 重复：{}（重扫新增），注册表只用第一条", id);
            }
        }
    }
}

void PluginManager::unloadAll() {
    std::vector<std::shared_ptr<PluginBase>> instances;
    std::map<std::string, ModuleEntry> modules;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        instances = std::move(m_instances);
        m_instances.clear();
        m_plugins.clear();
        modules = std::move(m_modules);
        m_modules.clear();
        m_records.clear();
        m_recordIds.clear();
    }
    // UI 插件先收 shutdown 通知（与旧的卸载顺序一致），返回前必须自己停线程、销窗口。
    // Generic（纯订阅者/纯配置项）没有 init/deinit：事件订阅在 create 里做、
    // 在 destroy 里退订，所以下面的实例析构就是它的收尾点。
    for (const auto& instance : instances) {
        if (const auto uiProvider = std::dynamic_pointer_cast<UIProvider>(instance)) {
            uiProvider->postToPlugin(makeShutdownEvent());
            uiProvider->deinit();
        }
    }
    // 实例析构顺序：按【逆加载顺序】。消费者插件用 metadata 的 consumes 声明借用
    // 提供者的能力，拓扑排序保证它加载在提供者之后；销毁必须反过来，否则提供者
    // 先死，消费者在自己的 destroy 里还拿着借来的函数表/实例指针。UI 的
    // host.shutdown / deinit 通知仍按加载顺序（上面那一段），与旧行为一致。
    //
    // 顺序有讲究：先让每个实例走完自己的 destroy，再 shutdown 模块，最后才放手 DLL。
    for (auto it = instances.rbegin(); it != instances.rend(); ++it) {
        it->reset();  // 放掉最后一个 shared_ptr，触发 module->destroy
    }
    instances.clear();
    for (auto& [path, entry] : modules) {
        (void)path;
        if (entry.module != nullptr && entry.module->shutdown != nullptr) {
            entry.module->shutdown();
        }
    }
    modules.clear();
}

bool PluginManager::setPluginEnabled(const std::string& id, bool enabled, Reason& reason) {
    reason.clear();
    if (id.empty()) {
        reason = Reason("plugin.error.empty_id");
        return false;
    }

    const bool ok =
        enabled ? enableWithDependencies(id, reason) : disableWithDependents(id, reason);
    // 级联可能"启用了一半依赖后失败"：此刻内存里的禁用列表已经变了（成功的那几个
    // 已从列表移除），所以无论成败都写回一次，避免 Config 里留着其实已启用的 id。
    // 真正的落盘由 HostRuntime 在 tick 末尾统一做。
    persistDisabledList();
    return ok;
}

bool PluginManager::disableWithDependents(const std::string& id, Reason& reason) {
    // 方向：入口/父插件先关，它声明消费的阶段插件（子插件）随后一起关。顺序不能
    // 反——没有入口时子插件加载了也没用，但入口自己都没关掉时不该先动孩子，否则
    // 用户看到的是"入口还在、流水线已经缺阶段"。子插件失败只 WARN 继续：入口已经
    // 禁用，按"部分成功"处理，禁用列表由 setPluginEnabled 统一写回。
    if (!disableOne(id, reason)) {
        return false;
    }
    const std::vector<std::string> children = getLoadedDependents(id);
    bool allChildrenDisabled = true;
    for (const std::string& childId : children) {
        if (!disableOne(childId, reason)) {
            spdlog::warn("Plugin cascade disable failed: {} (part of {}): {}", childId, id,
                         reason.chinese());
            allChildrenDisabled = false;
            continue;
        }
        spdlog::info("Plugin disabled by cascade: {} (part of {})", childId, id);
    }
    return allChildrenDisabled;
}

bool PluginManager::disableOne(const std::string& id, Reason& reason) {
    // ---- 禁用：deinit → 销毁实例 → 包内没实例了才卸载 DLL ----
    std::shared_ptr<PluginBase> instance;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        Record* record = findRecordLocked(id);
        if (record == nullptr) {
            reason = Reason("plugin.error.no_such_plugin");
            return false;
        }
        if (record->info.state == SHOT_PLUGIN_STATE_DISABLED) {
            return true;  // 已经是禁用状态：幂等
        }
        if (record->info.state == SHOT_PLUGIN_STATE_LOADED) {
            instance = findLoadedInstanceLocked(id);
        }
    }

    if (instance != nullptr) {
        // 与 unloadAll 顺序一致：先投 shutdown 通知，再 deinit（插件停线程、销窗口）。
        // Generic 没有 init/deinit，退订在它的 destroy 里完成（实例析构即收尾）。
        // 这里故意在生命周期锁之外 deinit：UI 插件的窗口线程可能在等配置目录的
        // 生命周期锁，持锁等它退出会互相等待。SETTINGS.md 也约定入口 UI 插件不启停。
        if (const auto uiProvider = std::dynamic_pointer_cast<UIProvider>(instance)) {
            uiProvider->postToPlugin(makeShutdownEvent());
            if (!uiProvider->deinit()) {
                spdlog::warn("Plugin {} deinit reported failure; unloading anyway", id);
            }
        }
    }

    std::shared_ptr<DllHandler> dllToRelease;
    const ShotModule* moduleToShutdown = nullptr;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        Record* record = findRecordLocked(id);
        if (instance != nullptr) {
            eraseInstanceLocked(instance);
            if (record != nullptr) {
                detachModuleIfUnusedLocked(record->info.dllPath, dllToRelease, moduleToShutdown);
            }
        }
        if (record != nullptr) {
            record->info.state = SHOT_PLUGIN_STATE_DISABLED;
            record->info.loaded = false;
            record->info.reason.clear();
        }
        addDisabledLocked(id);
    }
    // 实例析构会调 module->destroy：必须在 shutdown 与 FreeLibrary 之前、且在锁外完成。
    instance.reset();
    if (moduleToShutdown != nullptr && moduleToShutdown->shutdown != nullptr) {
        moduleToShutdown->shutdown();
    }
    dllToRelease.reset();  // 最后一个句柄释放后 LoadLibrary 计数归零，DLL 才真的卸载

    spdlog::info("Plugin disabled: {}", id);
    return true;
}

bool PluginManager::enableOne(const std::string& id, Reason& reason) {
    // ---- 启用：包 DLL 还在就只重新 create；不在就重新 LoadLibrary + 校验 + init ----
    std::uint32_t index = 0;
    std::string dllPath;
    std::string name;
    std::string version;
    bool hasMetadata = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        Record* record = findRecordLocked(id);
        if (record == nullptr) {
            reason = Reason("plugin.error.no_such_plugin");
            return false;
        }
        if (record->info.state == SHOT_PLUGIN_STATE_LOADED) {
            return true;  // 已经加载：幂等成功（级联里对已加载的 provider 走这里）
        }
        index = record->index;
        dllPath = record->info.dllPath;
        name = record->info.name;
        version = record->info.version;
        hasMetadata = record->hasMeta;
    }

    std::shared_ptr<DllHandler> dll;
    const ShotModule* module = nullptr;
    if (!acquireModule(dllPath, dll, module, reason)) {
        std::lock_guard<std::mutex> lock(m_mutex);
        Record* record = findRecordLocked(id);
        if (record != nullptr) {
            record->info.state = SHOT_PLUGIN_STATE_FAILED;
            record->info.reason = reason;
        }
        spdlog::warn("Failed to reload plugin {}: {}", id, reason.chinese());
        return false;
    }

    CreatedPlugin plugin = createPlugin(dll, module, index, id, name, version, hasMetadata);
    if (plugin.instance == nullptr) {
        std::lock_guard<std::mutex> lock(m_mutex);
        Record* record = findRecordLocked(id);
        if (record != nullptr) {
            record->info.state = SHOT_PLUGIN_STATE_FAILED;
            record->info.reason = plugin.reason;
        }
        spdlog::warn("Failed to reload plugin {}: {}", id, plugin.reason.chinese());
        reason = plugin.reason;
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        Record* record = findRecordLocked(id);
        if (record != nullptr) {
            record->info.state = SHOT_PLUGIN_STATE_LOADED;
            record->info.loaded = true;
            record->info.reason.clear();
            record->libName = plugin.libName;
            record->libVersion = plugin.libVersion;
        }
        removeDisabledLocked(id);
        registerInstanceLocked(dllPath, plugin.instance);
    }
    spdlog::info("Plugin enabled: {}", id);
    return true;
}

bool PluginManager::enableWithDependencies(const std::string& id, Reason& reason) {
    // visited 跨整棵依赖树共享：既防 metadata 成环，也保证同一个 provider 只启用一次。
    std::vector<std::string> visited;
    return enableDependenciesRecursive(id, visited, reason);
}

bool PluginManager::enableDependenciesRecursive(const std::string& id,
                                                std::vector<std::string>& visited,
                                                Reason& reason) {
    if (std::find(visited.begin(), visited.end(), id) != visited.end()) {
        return true;  // 当前依赖链已经处理过（同时兜住成环）
    }
    visited.push_back(id);

    // 锁内只读数据：目标是否已加载、以及它 requires 的提供者 id 列表。
    // 解析 provider 时要查整张记录表，所以只能在持锁期间做。
    std::vector<std::string> providers;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const Record* record = findRecordLocked(id);
        if (record == nullptr) {
            reason = Reason("plugin.error.no_such_plugin");
            return false;
        }
        if (record->info.state == SHOT_PLUGIN_STATE_LOADED) {
            return true;  // 已加载：依赖在它加载时就满足了，不用再级联
        }
        if (record->hasMeta) {
            for (const PluginRequirement& requirement : record->meta.requireList) {
                if (requirement.getName() == "core") {
                    continue;  // core 是宿主自身，没有实体可以启用
                }
                const std::string providerId = findProviderIdLocked(requirement.getName());
                if (!providerId.empty()) {
                    providers.push_back(providerId);
                }
                // 找不到提供者说明它没装/元数据已变；交给 enableOne 自己按现状尝试，
                // 不在这里判失败（与启动期"元数据只是声明"的宽松策略一致）。
            }
        }
    }

    // 深度优先：先把每个 provider（以及它自己的依赖）启用成功，再启用自己。
    // 插件代码（LoadLibrary/create/init）全部在锁外执行，reason 逐层带上来源。
    for (const std::string& providerId : providers) {
        Reason providerReason;
        if (!enableDependenciesRecursive(providerId, visited, providerReason)) {
            reason = Reason("plugin.error.dependency_enable_failed", providerId, providerReason);
            return false;
        }
    }
    return enableOne(id, reason);
}

std::string PluginManager::findProviderIdLocked(const std::string& name) const {
    for (const Record& record : m_records) {
        if (record.info.id == name) {
            return record.info.id;
        }
        for (const std::string& provided : record.meta.provides) {
            if (provided == name) {
                return record.info.id;
            }
        }
    }
    return {};
}


bool PluginManager::isPluginEnabled(const std::string& id) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    const Record* record = findRecordLocked(id);
    if (record == nullptr) {
        return false;
    }
    return record->info.state != SHOT_PLUGIN_STATE_DISABLED;
}

std::vector<std::shared_ptr<PluginBase>> PluginManager::getAllInstances() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_instances;
}

std::vector<InstalledPlugin> PluginManager::getInstalledPlugins() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<InstalledPlugin> result;
    result.reserve(m_records.size());
    for (const Record& record : m_records) {
        result.push_back(record.info);
    }
    return result;
}

PluginManager::Record* PluginManager::findRecordLocked(const std::string& id) {
    const auto it = m_recordIds.find(id);
    if (it == m_recordIds.end()) {
        return nullptr;
    }
    return &m_records[it->second];
}

const PluginManager::Record* PluginManager::findRecordLocked(const std::string& id) const {
    const auto it = m_recordIds.find(id);
    if (it == m_recordIds.end()) {
        return nullptr;
    }
    return &m_records[it->second];
}

std::shared_ptr<PluginBase> PluginManager::findLoadedInstanceLocked(
    const std::string& id) const {
    for (const auto& instance : m_instances) {
        if (instance != nullptr && instance->getId() == id) {
            return instance;
        }
    }
    return nullptr;
}

std::vector<std::string> PluginManager::getLoadedDependents(const std::string& id) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    const Record* parent = findRecordLocked(id);
    if (parent == nullptr) {
        return {};
    }

    // 只统计活着的实例：被禁用 / 加载失败的记录没有实例，跟着入口一起关没有意义；
    // 按 m_instances 遍历，结果天然是加载顺序（稳定）。
    std::vector<const Record*> loaded;
    loaded.reserve(m_instances.size());
    for (const auto& instance : m_instances) {
        if (instance == nullptr) {
            continue;
        }
        const auto it = m_recordIds.find(instance->getId());
        if (it != m_recordIds.end()) {
            loaded.push_back(&m_records[it->second]);
        }
    }

    const auto intersects = [](const std::vector<std::string>& lhs,
                               const std::vector<std::string>& rhs) {
        for (const std::string& left : lhs) {
            for (const std::string& right : rhs) {
                if (left == right) {
                    return true;
                }
            }
        }
        return false;
    };

    // 子插件 = 提供了入口声明要消费的能力（interfaces ∩ parent.consumes）的已加载
    // 插件。requires 的通用提供者（core / opencv 等）不在此列：禁用入口不该顺手把
    // 库插件也关掉。
    std::vector<std::string> children;
    for (const Record* candidate : loaded) {
        if (candidate->info.id == id) {
            continue;  // 入口自己不是自己的子插件
        }
        // 运行时宿主（role = "script_host"）不是流水线阶段插件：它声明
        // shot.image_processor 等接口是为了代理脚本提供的真实能力，但它不是入口
        // 专用的阶段提供者，禁用入口（如 capture.pipeline）不该连带关掉脚本宿主——
        // 否则用户的动作脚本 / 托盘 / 热键贡献会被一起关掉。按 metadata 的 role 约定
        // 排除，不写死插件 id；以后加 python / wasm 宿主复用同一 role 约定即可。
        if (candidate->meta.role == "script_host") {
            continue;
        }
        if (intersects(candidate->meta.interfaces, parent->meta.consumes)) {
            children.push_back(candidate->info.id);
        }
    }

    // 互斥过滤：候选如果还被另一个已加载消费者声明消费，说明它不是这个入口专用的，
    // 跟着关会破坏别人的流水线。入口自己不算"另一个消费者"（它本来就消费这些能力）。
    std::vector<std::string> result;
    result.reserve(children.size());
    for (const std::string& childId : children) {
        const Record* child = findRecordLocked(childId);
        if (child == nullptr) {
            continue;
        }
        bool sharedWithOther = false;
        for (const Record* consumer : loaded) {
            if (consumer->info.id == id) {
                continue;
            }
            if (intersects(consumer->meta.consumes, child->meta.interfaces)) {
                sharedWithOther = true;
                break;
            }
        }
        if (!sharedWithOther) {
            result.push_back(childId);
        }
    }
    return result;
}

void PluginManager::eraseInstanceLocked(const std::shared_ptr<PluginBase>& instance) {
    if (instance == nullptr) {
        return;
    }
    m_instances.erase(std::remove(m_instances.begin(), m_instances.end(), instance),
                      m_instances.end());
    const auto it = m_plugins.find(instance->getType());
    if (it != m_plugins.end()) {
        auto& list = it->second;
        list.erase(std::remove(list.begin(), list.end(), instance), list.end());
    }
}

void PluginManager::registerInstanceLocked(const std::string& dllPath,
                                           const std::shared_ptr<PluginBase>& instance) {
    if (instance == nullptr) {
        return;
    }
    m_instances.push_back(instance);
    m_plugins[instance->getType()].push_back(instance);
    const auto it = m_modules.find(dllPath);
    if (it != m_modules.end()) {
        ++it->second.instanceCount;
    }
}

void PluginManager::detachModuleIfUnusedLocked(const std::string& dllPath,
                                               std::shared_ptr<DllHandler>& dll,
                                               const ShotModule*& module) {
    const auto it = m_modules.find(dllPath);
    if (it == m_modules.end()) {
        return;
    }
    if (it->second.instanceCount > 0) {
        --it->second.instanceCount;
    }
    if (it->second.instanceCount > 0) {
        return;  // 同包还有别的实例活着：DLL 继续留着
    }
    dll = it->second.dll;
    module = it->second.module;
    m_modules.erase(it);
}

void PluginManager::addDisabledLocked(const std::string& id) {
    if (std::find(m_disabled.begin(), m_disabled.end(), id) == m_disabled.end()) {
        m_disabled.push_back(id);
    }
}

void PluginManager::removeDisabledLocked(const std::string& id) {
    m_disabled.erase(std::remove(m_disabled.begin(), m_disabled.end(), id), m_disabled.end());
}

void PluginManager::persistDisabledList() const {
    std::vector<std::string> ids;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        ids = m_disabled;
    }
    // 排序后再写：同一组禁用项永远得到同样的 JSON，配置文件的 diff 才干净。
    std::sort(ids.begin(), ids.end());
    nlohmann::json array = nlohmann::json::array();
    for (const std::string& id : ids) {
        array.push_back(id);
    }
    core::Config::getInstance().set(kConfigKeyDisabled, core::ConfigItem(array.dump()));
}

}  // namespace Plugin
