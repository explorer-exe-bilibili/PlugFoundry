#pragma once

// ============================================================================
//  include/notify_types.h —— 通知类型注册表（notify_type_list）
//
//  其它插件用 lists.add 贡献通知类型（完整协议见 README §3.2）：
//    {"list":"notify_type_list","owner":"auto_update.main","items":[
//      {"id":"update.available","label":"auto_update.update.label",
//       "tooltip":"auto_update.update.tooltip","default_enabled":true,"order":100}
//    ]}
//  宿主会往每个条目注入 owner（= 列表级 owner）并按 order 排序；notify 只读
//  快照、不写别人的贡献。
//
//  notify 在 start 时和 lists.changed({"list":"notify_type_list"}) 时重读全量
//  快照、校验、重建 NotifyConfig 的动态开关；描述符集合变化后请求宿主重建
//  config_list，设置页「通知」分区随之出现/消失独立开关。
//
//  校验（非法项记中文 WARN 跳过，不影响其它项）：
//    · item 必须是 JSON 对象；
//    · owner 非空、长度 <= 128、只含 [A-Za-z0-9_.-]，且不能是 core / notify.main；
//    · id 非空、长度 <= 128、只含 [A-Za-z0-9_.-]；
//    · label / tooltip 若出现必须是字符串；label 缺省或空串时回退成 id；
//    · default_enabled 若出现必须是布尔，缺省 true；
//    · 同一 owner/id 重复出现只保留第一条并 WARN。
// ============================================================================

#include <string>
#include <vector>

#include "notify_config.h"
#include "plugin_api.h"

namespace shot {
class Logger;
}  // namespace shot

namespace notify {

/** @brief 列表 id：其它插件注册通知类型的唯一入口。 */
inline constexpr char kNotifyTypeListId[] = "notify_type_list";

/**
 * @brief 解析并校验一份 notify_type_list JSON 快照。
 *
 * 空串表示列表还没注册（没有插件贡献或老宿主没有列表服务），安静返回空表；
 * 非法 JSON / 非数组记 WARN 并返回空表。条目里的 order 由宿主排序时消费，这里
 * 原样保留快照顺序（config_list 的投影顺序与之相同）。
 *
 * @param[in] snapshotJson 列表快照文本（宿主 list_json 的返回值）。
 * @param[in] log          宿主日志（用于非法项 WARN）。
 * @return 通过校验的外部通知类型，按快照顺序。
 */
std::vector<NotifyType> parseNotifyTypeList(const std::string& snapshotJson,
                                            const shot::Logger& log);

/**
 * @brief 用当前 notify_type_list 快照重建 NotifyConfig 的动态开关。
 *
 * 依次：读 shot.host.plugin_lists 的 notify_type_list 快照 → 校验 → 交给
 * NotifyConfig::replaceExternalTypes。只有描述符集合真的变了才请求宿主重建
 * config_list。只在宿主 main 线程调用（start / lists.changed 回调）。
 * 内部兜住异常：任何失败只 WARN 并保留上一份注册表，绝不越过 DLL 边界。
 *
 * @param[in] host   宿主服务表；老宿主没有 plugin_lists 时按空注册表处理。
 * @param[in] config 本插件的配置存储。
 * @return true = 注册表（描述符集合）发生变化并已请求重建 config_list。
 */
bool reloadNotifyTypes(const ShotHostServices* host, NotifyConfig& config);

/**
 * @brief 处理 lists.changed：仅当 list == notify_type_list 时重读注册表。
 *
 * @param[in] host    宿主服务表。
 * @param[in] config  本插件的配置存储。
 * @param[in] payload lists.changed 的负载文本（{"list":"<list id>"}）。
 * @return true = 这条通知确实是 notify_type_list 变化并已处理。
 */
bool handleNotifyListsChanged(const ShotHostServices* host, NotifyConfig& config,
                              const std::string& payload);

}  // namespace notify
