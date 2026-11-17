#pragma once

// ============================================================================
//  plugins/capture_pipeline/include/pipeline_i18n.h —— 插件自己的多语言表
//
//  流水线自己产生的用户可见文案只有三类：
//    · 插件名 / 描述（设置页插件表按 i18n_list 的 plugin.name / plugin.description 解析）；
//    · 托盘命令文案（tray_command_list 的 label 是文本 key，托盘按 display(owner,label) 解析）；
//    · capture.failed.reason（旧版宿主用 I18n::Message 按当前界面语言渲染，现在由插件自带）。
//
//  日志固定中文（与全仓约定一致：e2e 按中文日志断言），所以同一张表既提供界面文案，
//  也提供日志用的中文原文——文案只有一份，避免"日志中文"和"界面表"两处漂移。
// ============================================================================

#include <cstddef>
#include <string>

namespace shot {
class I18n;  // 多语言 helper；定义在 shot_plugin_helpers/shot_i18n.h，只在本模块 .cpp 里用完整类型
}  // namespace shot

namespace capture_pipeline {

/**
 * @brief 一条文案：key + 中文 + 英文。
 *
 * 用代码里的表而不是两段手写 JSON：语言表与日志中文共享同一个来源，漏翻/拼错 key
 * 在编译期就能看出来，也不会出现"语言表里改了、日志还是旧文案"的漂移。
 */
struct MessageText {
    const char* key; /**< i18n key（也是日志查询键） */
    const char* zh;  /**< zh-CN 文本；可含 {0} / {1} 占位符 */
    const char* en;  /**< en-US 文本；占位符与 zh 一一对应 */
};

/**
 * @brief 取内置语言表（每语言一张 JSON 文本：zh-CN 在前、en-US 在后）。
 *
 * 首次调用时由 MessageText 表生成，之后返回缓存；供 shot::I18n::loadTables 使用。
 *
 * @param[out] count 表个数（当前恒为 2）。
 * @return 语言表数组（静态存储，生命周期 = 进程）。
 */
const char* const* languageTables(std::size_t& count);

/**
 * @brief 取一条文案的中文原文（日志用）。
 * @param[in] key 文案 key；不认识时原样返回 key（便于发现拼错）。
 * @return 中文模板；key 为空时返回空串。
 */
const char* chineseText(const char* key);

/**
 * @brief 替换模板里的 {0} / {1} 占位符（与宿主 I18n 同一套语义）。
 *
 * 缺失的参数保持原占位符（便于发现漏传参数）。
 * @param[in] text 模板文本。
 * @param[in] arg0 {0} 的替换文本；空串表示不替换。
 * @param[in] arg1 {1} 的替换文本；空串表示不替换。
 * @return 替换后的文本。
 */
std::string formatText(const std::string& text, const std::string& arg0, const std::string& arg1);

/**
 * @brief 取一条文案的当前界面语言文本并替换占位符（capture.failed.reason 用）。
 *
 * i18n 为空（老宿主/语言表加载失败）时回退中文模板，与旧版 Message::localized()
 * 在宿主没有 i18n 时的行为一致。
 *
 * @param[in] i18n 插件自己的多语言对象；可为 nullptr。
 * @param[in] key  文案 key。
 * @param[in] arg0 {0} 的替换文本。
 * @param[in] arg1 {1} 的替换文本。
 * @return 本地化后的文本；key 为空时返回空串。
 */
std::string formatLocalized(const shot::I18n* i18n, const char* key, const std::string& arg0 = {},
                            const std::string& arg1 = {});

/**
 * @brief 取一条文案的中文文本并替换占位符（内部日志用，不随界面语言变化）。
 * @param[in] key  文案 key。
 * @param[in] arg0 {0} 的替换文本。
 * @param[in] arg1 {1} 的替换文本。
 * @return 替换后的中文文本；key 为空时返回空串。
 */
std::string formatChinese(const char* key, const std::string& arg0 = {},
                          const std::string& arg1 = {});

}  // namespace capture_pipeline
