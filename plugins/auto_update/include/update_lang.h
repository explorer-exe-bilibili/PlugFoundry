#pragma once

// ============================================================================
//  include/update_lang.h —— auto_update 语言表与 notify.main 目标文案
//
//  两处文案 Target：
//    1. auto_update.main（本插件自己的配置分区 / 托盘 / 通知标题正文）：
//       由 AutoUpdatePlugin 用 shot::I18n::loadTables 发布；
//    2. notify.main（通知类型列表 notify_type_list 的 label/tooltip 是文本 key，
//       通知插件与设置页按 display("notify.main", label) 解析）：shot::I18n 默认
//       target=自己，不能直接复用，所以这里单独生成带 target:"notify.main"
//       的 i18n_source_list item JSON，由 UpdatePublisher 用 lists.add 发布。
//  两张语言表 key 集完全一致，避免界面回退成 key 原文。
// ============================================================================

#include <cstddef>
#include <string>

namespace auto_update {

/** @brief 更新插件的多语言文案表（zh-CN / en-US）。 */
class UpdateLang {
public:
    /** @brief 每语言一张 JSON 表（供 shot::I18n::loadTables）。 */
    static const char* const* tables();
    /** @brief 语言表张数（固定 2）。 */
    static std::size_t tableCount();

    /**
     * @brief 生成 target="notify.main" 的 i18n_source_list 条目 JSON 数组。
     *
     * 包含通知类型注册项使用的 6 个 key（available/ready/failed 的 label/tooltip），
     * 每种语言都提供文本。返回值可直接作为 lists.add 负载的 "items" 字段。
     * @return UTF-8 JSON 数组文本。
     */
    static std::string notifyTargetItemsJson();
};

}  // namespace auto_update
