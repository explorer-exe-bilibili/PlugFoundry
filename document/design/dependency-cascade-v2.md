# 依赖级联 v2（方向修正）：入口流水线是父，阶段插件是子

状态：Lead 冻结（2026-11-19，0.2.0 未发布，直接覆盖 v1 方向）
背景：用户澄清——`capture.pipeline` 是**入口/父插件**；`screen_capture` / `image_saver` /
图像处理器是它运行时使用的**阶段插件（子插件）**。"没有入口，子插件加载了也没用"，
所以子插件依赖父入口：**禁用入口流水线时**才弹窗询问是否把它一路用的子插件一起禁用；
反过来禁用子插件不应当连带禁用入口。

v1 实现（禁用提供者时级联禁用消费者）方向搞反了，本轮整体反转。

## 1. 语义定稿（不改 ABI、不改 metadata 形状）

对任意插件 P，定义它的**子插件集合** `children(P)`：

- 候选 = 当前**加载中**的插件 Q（Q ≠ P），满足
  `Q.meta.interfaces ∩ P.meta.consumes ≠ ∅`（Q 提供了 P 声明要消费的能力）；
- 互斥过滤：若存在**另一个已加载**插件 R（R ≠ P）满足
  `R.meta.consumes ∩ Q.meta.interfaces ≠ ∅`，则 Q 从集合里剔除（它还被别人用，
  不能跟着 P 一起关）；
- `requires` 的提供者（`core` / `opencv` / 通用 lib_provider）**不列入**——禁用入口
  不应该把通用库插件一起关掉；
- 结果按加载顺序稳定排序。

插件语义与行为：

1. **禁用 P**：先禁用 P，再逐个禁用 `children(P)`（插件子集；日志
   `Plugin disabled by cascade: <child> (part of <P>)`）。`children(P)` 为空时就是普通禁用。
2. **设置页**：勾掉 `dependents`（=children）非空的插件时弹确认框，正文列出子插件，
   按钮「一并禁用」/「回退」。`一并禁用` = 保持未勾选（应用后宿主执行 1）；`回退` =
   恢复勾选、不发任何请求。
3. **反向不再级联**：禁用子插件（如 `screen_capture`）不被拒绝、也不会连带禁用 P。
   这是软依赖：P 运行期按既有路径报 `capture.failed`（`no_capture_plugin` 等）。
   `plugin.error.required_by` 不再产生（宿主 i18n 删除该键；`files/lang/zh-TW.json`
   里的同名 key 是外部语言包数据，留着无害，不再引用）。
4. **启用行为不变**：启用任何插件都照旧（`requires` 的 provider 仍会自动启用）；
   本轮不新增"启用子插件自动启用入口"。
5. `plugin_list` 的 `dependents` 字段**名字不变、语义改为 children(P)**（只读、只列
   已加载、无则 `[]`）；`interfaces` 字段沿用。
6. 无 ABI 变更；无 metadata 字段新增。

## 2. 宿主改动（子代理 H2）

范围：`src/host/pluginManager.cpp`、`include/pluginManager.h`、`src/hostListCatalog.cpp`、
`src/hostI18nText.cpp`（只删键）、`include/hostI18n.h` 如需。**不要**改 settings_ui、
文档、其它插件。

1. 重写 `PluginManager::getLoadedDependents(id)` 为上面的 `children(P)`：
   - 持锁取 `target` 与全部加载记录；
   - 候选判定用 `Q.meta.interfaces ∩ target.meta.consumes`；
   - 互斥过滤按上面的定义（注意 P 自己不算其它消费者；Q 与 P 都已在加载集合里）；
   - 结果按 `m_instances` 顺序（加载顺序）。
2. `disableWithDependents(id, reason)` 改为：先 `disableOne(id, reason)`，成功后对
   `getLoadedDependents(id)` 快照逐个 `disableOne(child)`：
   - 每个成功打 `spdlog::info("Plugin disabled by cascade: {} (part of {})", child, id);`
   - 某个子插件失败：`spdlog::warn(...)` 带原因，继续其余子插件，最后返回 false
     （目标已禁用，`persistDisabledList()` 仍由 `setPluginEnabled` 统一写回）。
3. 删除 `disableOne` 里的 `findDependentLocked` 兜底拒绝块、删除 `findDependentLocked`
   与 `dependsOnLocked`（如不再使用）；同步清理注释里的"v1 拒绝/兜底"表述。
4. `hostI18nText.cpp` 删除 `plugin.error.required_by` 键（代码里不再产生）。
5. `hostListCatalog.cpp`：`pluginDependentsArray` 注释改为新语义；`pluginInterfacesArray`
   不变；条目字段名不变。
6. 相关 Doxygen/注释同步为"子插件/入口"语义，风格按 STYLE。

### 验证（H2 自己跑，不入库）

- 全量 `bash tools/verify/build.sh` exit 0（600000ms）。
- 更新/新建探针（`build/verify/cascade_probe_v2/`，参考 `build/verify/cascade_probe/`）：
  - 探针读 `plugin_list`，断言 `capture.pipeline` 的 `dependents` = 已加载的它消费的
    提供者（当前 Debug 环境期望含 `screen_capture.main`、`image_saver.main`、
    `water.timestamp`（如果该 demo 插件在 plugins 目录里）——以实际加载为准，报告里列全）；
  - 调 `shot::PluginRegistry::set_enabled("capture.pipeline", 0)`，等 `plugins.changed`，
    发布结果：`{"pipeline":"...","screen_capture":"...","image_saver":"..."}`；断言这些
    全为 `disabled`；日志含 `Plugin disabled by cascade: ... (part of capture.pipeline)`；
  - 另一个探针/同一探针第二轮（新宿主进程）：调 `set_enabled("screen_capture.main",0)`，
    断言 `capture.pipeline` 仍是 `loaded`（反向不级联）、日志无 `required_by`；
  - 跑完删探针 DLL、删隔离目录、确认无残留 `Plugin-shot.exe`。
- `--test-plugin capture_pipeline` 仍 PASS（隔离数据目录）。
- 报告：build exit code、探针 JSON/日志关键行、清理证据。

## 3. 设置页（子代理 G2：预计零代码改动）

现有实现读 `plugin_list.dependents` 并在勾掉时弹「一并禁用/回退」，语义与新方向一致，
**预计不需要改代码**。G2 只需：
1. 构建 `bash tools/verify/build.sh --target settings_ui` exit 0；
2. 目视检查弹窗文案在"入口流水线"语境下仍通顺（如"禁用「截图流水线」会同时禁用
   依赖它的 3 个插件：屏幕采集、图像保存、时间水印。"）——若只改文案字符串，直接改
   `plugins/settings_ui/src/settings_window.cpp` 两套英文/中文表与 README 一句；
3. 报告是否需要改动（如无改动也要明说）。

## 4. 文档（子代理 K2）

把 v1 的"禁用提供者→级联禁用消费者"口径**整体反转**为：
"禁用入口流水线→确认后一并禁用它的子插件（消费的提供者）；禁用子插件不再级联、
不被拒绝（软依赖）"。涉及（grep 定位旧口径）：
`document/LISTS.md`（plugin_list.dependents 语义）、`document/METADATA.md` §4.4、
`document/PIPELINE.md` §3/§7、`document/CAPTURE.md`、`document/ABI_POLICY.md` §4.2、
`document/SETTINGS.md` §3.1、`AGENTS.md` §5.10/§7.27、`CHANGELOG.md` 0.2.0、
`README.md`/`README.en.md` 相关句、`plugins/capture_pipeline/README.md`、
`tools/plugin_sdk/pipeline/README.md` + 模板 README、两份 skill（`skills/plugin-shot-dev`
与 `dsh-plugin-shot-dev/skills/plugin-shot-dev` 逐字一致）。
`plugin.error.required_by` 不再作为任何常规/兜底路径出现（宿主要删掉该键）。
不碰代码；不碰 `files/lang/zh-TW.json`（保留多余 key 无害）。

## 5. 验收（Lead）

- Debug 全量构建 exit 0；新探针 1（禁用入口→子插件一起禁用）与新探针 2（禁用子插件
  →入口不受影响）都通过。
- 设置页真机 UI：勾掉 `capture.pipeline` → 弹窗列出 screen_capture/image_saver/processor
  → 回退恢复勾选 → 一并禁用+应用后这些插件都 disabled；反例：勾掉 `screen_capture`
  不弹窗、不影响 `capture.pipeline`。
- `smoke_capture` 仍 8/8（禁用/启用一组后恢复原状即可）。
- **本轮不重打 Release / 便携包 / SDK**（用户要自己先测；测试通过后再打包）。
- 本地中文 commit，不 push。
