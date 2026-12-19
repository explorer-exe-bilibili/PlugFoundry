// 通知插件的配置项声明、动态开关快照与值读写。
//
// 配置面（config_list 投影顺序）：
//   0 enabled               BOOL   总开关
//   1 sound                 BOOL   提示音
//   2 capture_title         STRING 截屏内建通知标题模板（空 = 默认多语言标题）
//   3 capture_click_action  ENUM   click.open_image | click.open_folder
//   4 capture.success       BOOL   内建截屏成功通知开关
//   5 capture.failed        BOOL   内建截屏失败通知开关
//   6..                     BOOL   外部类型（notify_type_list，config id = <owner>/<id>）
//
// 值一律按契约用字符串表达。静态项的读写是 O(1) 的原子/锁拷贝；动态项的
// 描述符与状态见 notify_config.h 顶部说明。setValue 只改内存：宿主
// lists.update 成功后会写 core::Config 的 `notify.main/<key>`，commit 再落盘。

#include "notify_config.h"

#include <cstring>
#include <iterator>
#include <utility>

#include "shot_plugin_helpers.h"

namespace notify {
namespace {

// 静态配置键：全小写 + 下划线，发布后不能改名（存盘标识，见 ABI_POLICY.md §5）。
const char kKeyEnabled[] = "enabled";
const char kKeySound[] = "sound";
const char kKeyCaptureTitle[] = "capture_title";
const char kKeyCaptureClickAction[] = "capture_click_action";

// ENUM 候选值同时是 i18n key（设置页按 display(owner, 候选值) 解析）：
// 候选值用命名空间前缀，避免与其它枚举的 "open_image" 之类撞名。旧别名不再接受。
const char kClickOpenImage[] = "click.open_image";
const char kClickOpenFolder[] = "click.open_folder";

// 内建动态开关的 label / tooltip 是 notify.main 自己的 i18n key（文案在
// plugin_entry.cpp 的 kLangTables 里）；外部类型的 label/tooltip 由注册方给，
// 设置页会按 owner=notify.main 去 i18n_list 解析。两边必须在同一个表里补齐。
const char kCaptureSuccessLabel[] = "config.capture.success.label";
const char kCaptureSuccessTooltip[] = "config.capture.success.tooltip";
const char kCaptureFailedLabel[] = "config.capture.failed.label";
const char kCaptureFailedTooltip[] = "config.capture.failed.tooltip";

constexpr std::uint32_t kStaticConfigCount = 4;

// 前 4 个静态项；字符串都是字面量（静态存储期），由本插件持有、宿主只读。
const ShotConfigDesc kStaticConfig[kStaticConfigCount] = {
    {
        .struct_size   = sizeof(ShotConfigDesc),
        .kind          = SHOT_CONFIG_KIND_BOOL,
        .key           = kKeyEnabled,
        .label         = "config.enabled.label",
        .default_value = "1",
        .options       = nullptr,
        .min           = 0.0,
        .max           = 1.0,
        .step          = 1.0,
        .tooltip       = "config.enabled.tooltip",
    },
    {
        .struct_size   = sizeof(ShotConfigDesc),
        .kind          = SHOT_CONFIG_KIND_BOOL,
        .key           = kKeySound,
        .label         = "config.sound.label",
        .default_value = "1",
        .options       = nullptr,
        .min           = 0.0,
        .max           = 1.0,
        .step          = 1.0,
        .tooltip       = "config.sound.tooltip",
    },
    {
        // STRING：截屏内建通知的标题模板。默认空串 = 用 toast.success_title /
        // toast.failed_title 这两条多语言默认标题；非空时支持 {path} / {width} /
        // {height} 占位符（展开见 notify_title.cpp，只做朴素字符串替换）。
        .struct_size   = sizeof(ShotConfigDesc),
        .kind          = SHOT_CONFIG_KIND_STRING,
        .key           = kKeyCaptureTitle,
        .label         = "config.capture_title.label",
        .default_value = "",
        .options       = nullptr,
        .min           = 0.0,
        .max           = 0.0,
        .step          = 0.0,
        .tooltip       = "config.capture_title.tooltip",
    },
    {
        // ENUM：点击成功的截屏通知时做什么。候选值即 i18n key，设置页显示成
        // 「打开图片 / 打开所在文件夹」。
        .struct_size   = sizeof(ShotConfigDesc),
        .kind          = SHOT_CONFIG_KIND_ENUM,
        .key           = kKeyCaptureClickAction,
        .label         = "config.capture_click_action.label",
        .default_value = kClickOpenImage,
        .options       = "click.open_image|click.open_folder",
        .min           = 0.0,
        .max           = 0.0,
        .step          = 0.0,
        .tooltip       = "config.capture_click_action.tooltip",
    },
};

/**
 * @brief 把配置里的布尔文本解析成 bool。
 *
 * 只把 "0" / "false" 当成关：宿主升级后可能传别的写法，按"不认识就当默认值（开）"
 * 处理，比把用户配置的开关意外关掉安全（与 tray / clipboard 的约定一致）。
 *
 * @param[in] value 配置值文本，不能为空。
 * @return true = 开；false = 关（含 "0" / "false"）。
 * @note 无状态的纯解析函数，不属于 NotifyConfig 的接口，所以放匿名命名空间（STYLE §6.7）。
 */
bool parseBool(const char* value) {
    return !(std::strcmp(value, "0") == 0 || std::strcmp(value, "false") == 0);
}

/**
 * @brief 把配置里的点击行为文本解析成 ClickAction。
 *
 * 只接受正式键 click.open_image / click.open_folder；旧的裸技术值不再兼容
 * （当前还没有用户配置，用户已拍板不做迁移兼容）。
 *
 * @param[in]  value 配置值文本，不能为空。
 * @param[out] out   解析结果；仅返回 true 时写入。
 * @return true = 认识这个值；false = 非法取值（调用方保留原值）。
 */
bool parseClickAction(const char* value, ClickAction* out) {
    if (std::strcmp(value, kClickOpenImage) == 0) {
        *out = ClickAction::OpenImage;
        return true;
    }
    if (std::strcmp(value, kClickOpenFolder) == 0) {
        *out = ClickAction::OpenFolder;
        return true;
    }
    return false;
}

/** @brief 两份外部类型列表是否逐项完全相同（含顺序与 default_enabled）。 */
bool sameExternalTypes(const std::vector<NotifyType>& left, const std::vector<NotifyType>& right) {
    if (left.size() != right.size()) {
        return false;
    }
    for (std::size_t index = 0; index < left.size(); ++index) {
        const NotifyType& a = left[index];
        const NotifyType& b = right[index];
        if (a.owner != b.owner || a.id != b.id || a.label != b.label || a.tooltip != b.tooltip ||
            a.defaultEnabled != b.defaultEnabled) {
            return false;
        }
    }
    return true;
}

}  // namespace

NotifyConfig::NotifyConfig() {
    m_captureSuccessState = std::make_shared<SwitchState>();
    m_captureFailedState = std::make_shared<SwitchState>();
    auto snapshot = std::make_shared<Snapshot>();
    SwitchEntry success;
    success.configId = kTypeCaptureSuccess;
    success.label = kCaptureSuccessLabel;
    success.tooltip = kCaptureSuccessTooltip;
    success.defaultText = "1";
    success.builtin = true;
    success.state = m_captureSuccessState;
    snapshot->statesById.emplace(success.configId, success.state);
    snapshot->switches.push_back(std::move(success));

    SwitchEntry failed;
    failed.configId = kTypeCaptureFailed;
    failed.label = kCaptureFailedLabel;
    failed.tooltip = kCaptureFailedTooltip;
    failed.defaultText = "1";
    failed.builtin = true;
    failed.state = m_captureFailedState;
    snapshot->statesById.emplace(failed.configId, failed.state);
    snapshot->switches.push_back(std::move(failed));

    m_snapshot = std::move(snapshot);
}

std::uint32_t NotifyConfig::configCount() const {
    std::lock_guard<std::mutex> lock(m_mutex);
    const std::size_t switches = (m_snapshot != nullptr) ? m_snapshot->switches.size() : 0;
    return static_cast<std::uint32_t>(kStaticConfigCount + switches);
}

std::int32_t NotifyConfig::configDesc(std::uint32_t index, ShotConfigDesc* out) const {
    if (out == nullptr) {
        return 1;
    }
    // 老宿主的结构可能比本插件认识的短：逐个字段写之前必须确认它装得下完整声明，
    // 否则写 tooltip 之类的尾字段会越界（与 tray / clipboard 的约定一致）。
    if (out->struct_size < SHOT_REQUIRES(ShotConfigDesc, tooltip)) {
        return 2;
    }
    if (index < kStaticConfigCount) {
        const ShotConfigDesc& src = kStaticConfig[index];
        out->kind = src.kind;
        out->key = src.key;
        out->label = src.label;
        out->default_value = src.default_value;
        out->options = src.options;
        out->min = src.min;
        out->max = src.max;
        out->step = src.step;
        out->tooltip = src.tooltip;
        return 0;
    }
    // 动态项：在锁内取当前快照的 shared_ptr，出锁后快照至少被 m_snapshot 或
    // m_retired 永久持有，所以下面返回的 c_str() 在对象销毁前都不会悬空。
    std::shared_ptr<const Snapshot> snapshot;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        snapshot = m_snapshot;
    }
    if (snapshot == nullptr) {
        return 1;
    }
    const std::size_t switchIndex = static_cast<std::size_t>(index - kStaticConfigCount);
    if (switchIndex >= snapshot->switches.size()) {
        return 1;
    }
    const SwitchEntry& entry = snapshot->switches[switchIndex];
    out->kind = SHOT_CONFIG_KIND_BOOL;
    out->key = entry.configId.c_str();
    out->label = entry.label.c_str();
    out->default_value = entry.defaultText.c_str();
    out->options = nullptr;
    out->min = 0.0;
    out->max = 1.0;
    out->step = 1.0;
    out->tooltip = entry.tooltip.c_str();
    return 0;
}

std::int32_t NotifyConfig::getValue(const char* key, char* buf, std::uint32_t buf_size) const {
    if (key == nullptr) {
        return -1;
    }
    if (std::strcmp(key, kKeyEnabled) == 0) {
        return copyValue(m_enabled.load() ? "1" : "0", buf, buf_size);
    }
    if (std::strcmp(key, kKeySound) == 0) {
        return copyValue(m_sound.load() ? "1" : "0", buf, buf_size);
    }
    if (std::strcmp(key, kKeyCaptureTitle) == 0) {
        // 先拷一份再写宿主缓冲区：锁外调用 copyValue，避免让 value 指针指向
        // 一份可能被设置页线程同时改写的内部字符串。
        const std::string copy = captureTitle();
        return copyValue(copy.c_str(), buf, buf_size);
    }
    if (std::strcmp(key, kKeyCaptureClickAction) == 0) {
        return copyValue(clickActionKey(clickAction()), buf, buf_size);
    }
    // 动态开关（内建 capture.* 与外部 <owner>/<id>）：只在锁内读一次原子布尔。
    bool enabled = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_snapshot == nullptr) {
            return -1;
        }
        const auto it = m_snapshot->statesById.find(key);
        if (it == m_snapshot->statesById.end()) {
            return -1;  // 不认识的 key 必须返回负值（契约）
        }
        enabled = it->second->enabled.load();
    }
    return copyValue(enabled ? "1" : "0", buf, buf_size);
}

std::int32_t NotifyConfig::setValue(const char* key, const char* value) {
    if (key == nullptr || value == nullptr) {
        return -1;
    }
    if (std::strcmp(key, kKeyEnabled) == 0) {
        m_enabled.store(parseBool(value));
        return 0;
    }
    if (std::strcmp(key, kKeySound) == 0) {
        m_sound.store(parseBool(value));
        return 0;
    }
    if (std::strcmp(key, kKeyCaptureTitle) == 0) {
        // 空串是合法值（= 恢复默认多语言标题），不做"空串等价于默认值"的替换，
        // 否则用户永远清不掉自定义标题。
        {
            std::lock_guard<std::mutex> lock(m_titleMutex);
            m_captureTitle = value;
        }
        return 0;
    }
    if (std::strcmp(key, kKeyCaptureClickAction) == 0) {
        ClickAction action = ClickAction::OpenImage;
        if (!parseClickAction(value, &action)) {
            return -1;  // 非法取值：拒绝，保留原值，宿主可以继续工作
        }
        m_clickAction.store(static_cast<int>(action));
        return 0;
    }
    // 动态开关：key 必须是当前快照里的 config id；类型被卸载后旧 key 立刻变不认识。
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_snapshot == nullptr) {
        return -1;
    }
    const auto it = m_snapshot->statesById.find(key);
    if (it == m_snapshot->statesById.end()) {
        return -1;
    }
    it->second->enabled.store(parseBool(value));
    return 0;
}

bool NotifyConfig::enabled() const noexcept {
    return m_enabled.load();
}

bool NotifyConfig::soundEnabled() const noexcept {
    return m_sound.load();
}

std::string NotifyConfig::captureTitle() const {
    std::lock_guard<std::mutex> lock(m_titleMutex);
    return m_captureTitle;
}

ClickAction NotifyConfig::clickAction() const noexcept {
    return static_cast<ClickAction>(m_clickAction.load());
}

const char* NotifyConfig::clickActionKey(ClickAction action) noexcept {
    return (action == ClickAction::OpenFolder) ? kClickOpenFolder : kClickOpenImage;
}

bool NotifyConfig::notificationAllowed(const char* typeConfigId) const {
    if (!m_enabled.load() || typeConfigId == nullptr) {
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_snapshot == nullptr) {
        return false;
    }
    const auto it = m_snapshot->statesById.find(typeConfigId);
    return it != m_snapshot->statesById.end() && it->second->enabled.load();
}

bool NotifyConfig::isExternalTypeRegistered(const std::string& owner, const std::string& id) const {
    if (owner.empty() || id.empty()) {
        return false;
    }
    const std::string configId = owner + "/" + id;
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_snapshot == nullptr) {
        return false;
    }
    for (const SwitchEntry& entry : m_snapshot->switches) {
        if (!entry.builtin && entry.configId == configId) {
            return true;
        }
    }
    return false;
}

bool NotifyConfig::replaceExternalTypes(const std::vector<NotifyType>& types,
                                        const ShotHostServices* host) {
    std::lock_guard<std::mutex> lock(m_mutex);
    if (sameExternalTypes(m_externalTypes, types)) {
        return false;  // 没有真的变化：不重建、不读宿主配置、不请宿主重建 config_list
    }

    auto snapshot = std::make_shared<Snapshot>();
    snapshot->switches.reserve(2 + types.size());

    // 内建两项永远在最前；它们的状态对象自构造起固定不变（宿主 apply_stored 直接
    // 通过 set_config 改它）。
    SwitchEntry success;
    success.configId = kTypeCaptureSuccess;
    success.label = kCaptureSuccessLabel;
    success.tooltip = kCaptureSuccessTooltip;
    success.defaultText = "1";
    success.builtin = true;
    success.state = m_captureSuccessState;
    snapshot->statesById.emplace(success.configId, success.state);
    snapshot->switches.push_back(std::move(success));

    SwitchEntry failed;
    failed.configId = kTypeCaptureFailed;
    failed.label = kCaptureFailedLabel;
    failed.tooltip = kCaptureFailedTooltip;
    failed.defaultText = "1";
    failed.builtin = true;
    failed.state = m_captureFailedState;
    snapshot->statesById.emplace(failed.configId, failed.state);
    snapshot->switches.push_back(std::move(failed));

    for (const NotifyType& type : types) {
        SwitchEntry entry;
        entry.configId = type.owner + "/" + type.id;
        entry.label = type.label;
        entry.tooltip = type.tooltip;
        entry.defaultText = type.defaultEnabled ? "1" : "0";
        entry.builtin = false;
        // 仍存在的类型复用同一个状态对象：注册表刷新（例如别的插件新增了一个类型）
        // 不应该把用户刚切的开关重置回默认值。
        if (m_snapshot != nullptr) {
            const auto existing = m_snapshot->statesById.find(entry.configId);
            if (existing != m_snapshot->statesById.end()) {
                entry.state = existing->second;
            }
        }
        if (entry.state == nullptr) {
            entry.state = std::make_shared<SwitchState>();
            bool initial = type.defaultEnabled;
            if (host != nullptr) {
                // 宿主 apply_stored 在启动时可能还没看到这个动态项；自己读一次已存在
                // 的存盘值，保证上一次运行里用户改过的开关重启后仍然生效。
                shot::Config config(host);
                constexpr char kMissing[] = "\x1Fnotify-missing\x1F";
                const std::string storageKey = "notify.main/" + entry.configId;
                const std::string stored = config.getString(storageKey.c_str(), kMissing);
                if (stored != kMissing) {
                    initial = parseBool(stored.c_str());
                }
            }
            entry.state->enabled.store(initial);
        }
        snapshot->statesById.emplace(entry.configId, entry.state);
        snapshot->switches.push_back(std::move(entry));
    }

    if (m_snapshot != nullptr) {
        m_retired.push_back(m_snapshot);  // 保住旧描述符的字符串（指针稳定性见头文件）
    }
    m_snapshot = std::move(snapshot);
    m_externalTypes = types;
    return true;
}

std::int32_t NotifyConfig::copyValue(const char* value, char* buf, std::uint32_t buf_size) {
    if (value == nullptr) {
        return -1;
    }
    const std::size_t len = std::strlen(value);
    // 契约：buf_size 大于返回值才写入（含结尾 NUL）；装不下只报长度，不算失败。
    if (buf != nullptr && buf_size > len) {
        std::memcpy(buf, value, len + 1);
    }
    return static_cast<std::int32_t>(len);
}

}  // namespace notify
