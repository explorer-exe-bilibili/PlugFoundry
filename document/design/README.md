# document/design —— 设计记录（冻结稿 / 历史方案）

> 这里放的是**设计阶段的冻结稿与历史方案**，用于追溯"当时为什么这样定"。
> **实际行为以 [`document/*.md`](../) 与代码为准**（设计稿可能落后于实现，也不在
> "改代码必须同步文档"的矩阵里）。
>
> 维护入口：[README.md](../../README.md) · [AGENTS.md](../../AGENTS.md) ·
> 文档总索引：[INDEX.md](../INDEX.md)

## 状态

| 文件 | 状态 | 说明 |
| --- | --- | --- |
| [`dependency-cascade-v2.md`](dependency-cascade-v2.md) | **当前有效** | 依赖级联 v2（方向修正）：入口流水线是父、阶段插件是子。0.2.0 起生效，后续实现/评审级联行为以此为准。 |
| [`pipeline-refactor.md`](pipeline-refactor.md) | 0.2.0 设计记录（已落地） | 把截图流水线从宿主搬进 `plugins/capture_pipeline`、新增通用能力代理 `shot.host.capabilities` 的实现规格。 |
| [`plugin-tree-ui.md`](plugin-tree-ui.md) | 0.3.0 设计记录（已落地） | 设置页插件页分组树 + `script_host` 的设计稿；文中"尚未实现"是写稿时状态，0.3.0 已按此实现。 |
| [`script-host-v1.md`](script-host-v1.md) | 0.3.0 设计记录（已落地） | `script_host`（Lua 5.5）v1 的形态、API 草案与已知限制；现行为见 [`../SCRIPTING.md`](../SCRIPTING.md)。 |

> 旧 v1 设计稿 `dependency-cascade.md`（方向反了：禁用**提供者**时级联禁用它的消费者）
> 已删除，由 `dependency-cascade-v2.md` 取代；背景见 v2 开头。
