# 插件页分组树 + script_host（0.3.0 设计稿，Lead 冻结草案）

状态：设计已多轮与维护者确认（2026-11-22）。尚未实现、不影响 0.2.0 发布物料。

## 1. 目标

1. 插件页从平铺列表改成**按作用域分组的树**：pipeline 是组，组内按它消费的能力接口分小节
   （采集/处理/保存…）；其他插件归「公共插件」。
2. 引入原生插件 `script_host`（解释器宿主）：在 `scripts/` 下加载非 DLL 脚本插件；脚本按
   它提供的能力出现在对应 pipeline 组的能力小节下（**pipeline 通过 broker 动态收集，
   不是"归属"关系**）；纯动作/事件脚本放在该 pipeline 组的「脚本插件」小节；无 scope 的
   脚本放「公共 → 脚本插件」。
3. 每个插件**展示位置由其接口消费关系决定**；被多条 pipeline 共享的提供者在每条 pipeline
   组下都显示（用户确认方案 B），状态是同一份，任意一处的勾选同步到所有位置。

## 2. 树结构

```
▾ 截图流水线（capture.pipeline，role=pipeline_host）
    ▾ 采集（shot.screen_capture）
          screen_capture.main
    ▾ 处理（shot.image_processor）
          water.timestamp
          example.invert
        ▾ 脚本插件（script.host）
              my_watermark        provides: shot.image_processor
              mosaic_blur         provides: shot.image_processor
    ▾ 保存（shot.image_saver）
          image_saver.main
    ▾ 脚本插件（script.host）
          upload_to_imgur         纯事件/动作脚本，scope: capture.pipeline
▾ 长截图（long_capture）
    …同样结构…
▾ 公共插件
      设置页（settings_ui.main）
      托盘（tray.main） / 热键（hotkey.main） / 剪贴板 / 通知 / 区域框选 / 翻译
      script.host（脚本运行时本体，单独一行）
      opencv.provider（lib_provider）
```

规则：

1. **一级组 = 每条 `role: "pipeline_host"` 的插件**（按加载顺序）；「公共插件」固定最后。
2. **能力小节**：由 pipeline metadata 的 `consumes` 决定，顺序 = consumes 声明顺序；
   小节标题 = 接口 id 的 i18n 显示名（缺省用接口 id）。
3. **归属判定**：插件 Q 出现在 pipeline P 的某个能力小节 ⇔
   `P.meta.consumes ∩ Q.meta.interfaces ≠ ∅`；Q 是"已安装"即参与（包含已禁用的，保证
   位置稳定）。被多条 pipeline 命中 → **每条都显示（方案 B）**，状态同一份。
4. **pipeline 自己**不嵌套在别的组里；被别的 pipeline `consumes` 的 pipeline 插件仍按
   规则 3 显示为提供者（如某个 pipeline 提供能力给另一个，罕见）。
5. **公共插件**分组建议：UI 入口 / 自动化（托盘、热键、剪贴板、通知、区域框选、翻译）/
   库（opencv.provider、script.host）/ 其他。类别只是展示分组，不影响启停语义。
6. **脚本展示**：
   - 提供了 `shot.*` 能力的脚本 → 出现在对应 pipeline 的对应能力小节的
     「脚本插件（script.host）」子组里（同样受规则 3/3.B 约束）；
   - 声明 `scope: "<pipeline id>"` 的纯动作脚本 → 该 pipeline 组的「脚本插件」小节；
   - 无 `scope` 或无能力 → 「公共插件 → 脚本插件」；
   - `script.host` 本体只在「公共插件」出现一行（显示已加载脚本数/错误数）。
7. **去重**：同一插件在**同一条 pipeline 组内**只出现一次；跨 pipeline 共享时允许重复
   （方案 B），但 UI 用灰字「共享」标记，勾选状态同步（设置页模型按插件 id 存一份 pending）。

## 3. 启停语义

| 节点 | 行为 |
| --- | --- |
| pipeline 根 / 公共插件（原生） | 现有语义：改 pending，点「应用」→ `plugin_registry`；禁用 pipeline 时先弹确认框，列出**独占**子插件（宿主 `dependents` 语义），确认后级联 |
| 原生能力提供者（含共享提供者） | 同 pending + 「应用」；共享者在多处勾选同步到同一个 pending；禁用子插件不级联 pipeline（软依赖） |
| 脚本（托管子项） | 即时生效：发 `plugin_children.set_enabled {owner,id,enabled}` 给 script_host，不进宿主的「应用」事务 |

- 禁用 pipeline 的级联范围仍是**独占**提供者（宿主既有 `dependents` 语义）；共享提供者不
  级联（避免破坏另一条 pipeline），但确认框可以提示"另有 N 个共享能力不会被一起禁用"。
- 脚本启停是 script_host 内部事务：停脚本 → 退订、清 timer、撤回其列表贡献；起脚本 →
  重新加载（语法错误 → 子项 failed + reason，可在 UI 里「重新加载」）。

## 4. script_host（原生插件，v1 范围）

1. **目录**：`scripts/<id>/metadata.json + main.lua`（或 `.js`，v1 先做一种运行时）。
   metadata：`id` / `name` / `description` / `version` / `provides`（接口 id 数组）/
   `scope`（可选 pipeline id）/ `config`（脚本自己的配置项声明，字符串键值）。
2. **对外能力**：`script_host` 对宿主每个接口只暴露**一张表**（一个实例）。v1 支持：
   - `shot.image_processor`：内部脚本处理器链（按 order/启用状态依次执行；单个脚本失败
     WARN 并继续，与宿主既有处理器失败语义一致）；
   - 暂不提供 `shot.screen_capture` / `shot.image_saver`（性能/OS 能力走原生）。
3. **脚本 API（v1）**：`host.on/emit`、`host.lists.add/remove`（tray/hotkey/cli/i18n）、
   `host.config.get/set`、`host.settings.declare/get/set`、`host.fs.*`（限制在数据目录/
   图片目录）、`host.http.request`、`host.timer.after/interval/cancel`、`host.log`、
   `host.paths`、`host.i18n`；processor 脚本额外有 `img.width/height/stride` 与
   **原生图像原语**（drawText/drawRect/resize/crop/rotate/overlay/compress 等）。
4. **列表贡献**：`plugin_children_list`，条目 `{id,name,description?,version,state,reason?,
   provides?,scope?,order?}`，owner = `script.host`；脚本启停/失败后更新并发
   `lists.changed`。
5. **动态配置**：根据脚本 metadata 的 `config` 生成 `config_list` 项（owner =
   `script.host`，键 `<脚本 id>/<配置名>`）；脚本增删后重建。
6. **consume 声明**：script_host v1 **不声明 `consumes`**（脚本不直接借原生能力：截图用
   发 `capture.request` 事件、保存由 pipeline 完成、处理器是"被 pipeline 调用"）。这样
   不会破坏 pipeline 对原生提供者的独占归属，也不需要级联保护。
7. **热重载**：监视 `scripts/` 文件变化（手动「重新加载」先做，自动监听后做）；重载时
   先停旧脚本（退订/清 timer/撤列表贡献）再加载，处理器链用快照替换。
8. **错误隔离**：脚本加载失败只 WARN + 子项 failed(reason)；运行期异常 catch 后记日志并
   禁用该脚本，不崩宿主；单脚本执行加时间预算（v1 记录 WARN，超时后本帧跳过该脚本）。

## 5. 数据/契约改动（不改 ABI）

| 项 | 落点 | 说明 |
| --- | --- | --- |
| `plugin_children_list` 新列表 | `document/LISTS.md` §5.x | 只读、host 不解释、owner 管理 |
| `plugin_children.set_enabled` 事件 | `document/EVENT_BUS.md` §4 | 只有托管子项使用 |
| 脚本 metadata schema | `document/PIPELINE.md` 新小节 / `document/AUTHORING.md` | 第三方可写 |
| 插件页树规则 | `document/SETTINGS.md` §6 | 含共享显示、脚本子组 |
| script_host README / 脚本 SDK | `plugins/script_host/README.md`、`tools/plugin_sdk/scripts/`、skill | 0.3.0 SDK 增加脚本模板 |
| CHANGELOG 0.3.0 | `CHANGELOG.md` | 新增段 |

宿主代码**零改动**（除非后续要做"每脚本一等插件"的动态注册 ABI，本轮不做）。
settings_ui 改动：插件页模型改为树（pipeline → 能力小节 → 行/脚本子组），pending 状态
按插件 id 共享；其余逻辑不变。

## 6. 实施拆分（建议）

1. **S1 插件页树（不依赖 script_host）**：settings_ui 按 pipeline consumes 分组 + 能力小节 +
   公共分组 + 共享显示/同步勾选；不涉及脚本；可用现有 14 个插件验证。
2. **S2 script_host 骨架**：目录扫描、metadata、plugin_children_list、动态配置、启停事件、
   错误隔离；先做一个"纯事件脚本"样例（如上传/归档）。
3. **S3 processor 脚本**：image_processor 表 + 原生图像原语 + 处理器链；样例（文字水印）。
4. **S4 文档/SDK/skill + e2e/截图验收**。

## 7. 验收

- 插件页：pipeline 组内采集/处理/保存小节各就各位；共享提供者在两条 pipeline 下都显示且
  勾选同步；没有重复的顶层行；公共插件分类正确；禁用 pipeline 的确认框仍只列独占子插件。
- script_host：脚本放对位置（能力→对应 pipeline 小节；scope→动作小节；无 scope→公共）；
  单独启停即时生效且不影响其它脚本；语法错误显示 failed+reason；热重载后列表/配置正确。
- 回归：0.2.0 的 e2e 全绿（smoke_capture 等）；`--test-plugin` 对 script_host PASS。
- 文档/CHANGELOG/SDK 同步；不 push，打包等维护者测试后。
