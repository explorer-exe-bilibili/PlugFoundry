# document 文档索引

> 维护入口：根 [README.md](../README.md) · [AGENTS.md](../AGENTS.md) · [STYLE.md](../STYLE.md) · [CHANGELOG.md](../CHANGELOG.md)。
> 改代码必须同步文档的矩阵见 [AGENTS.md](../AGENTS.md) §4；SDK 里的 `docs/` 是本目录的子集，
> 映射与防漂移清单见 [SDK_DOCS.md](SDK_DOCS.md)。

## 1. 根目录（仓库说明）

| 文件 | 一句话用途 |
| --- | --- |
| [README.md](../README.md) | 项目总览：特性状态、目录结构、构建/运行、平台与重命名说明（中文主入口）。 |
| [README.en.md](../README.en.md) | 同上的英文版。 |
| [AGENTS.md](../AGENTS.md) | 给接手者（AI / 人）的操作手册：构建/验证命令、硬性规则、已踩坑、backlog。 |
| [STYLE.md](../STYLE.md) | 代码风格与工程约定（硬约定）：命名、文件布局、注释、日志、错误处理。 |
| [CHANGELOG.md](../CHANGELOG.md) | 版本变更记录（含各版本验证结果）。 |

## 2. 契约与 ABI

| 文件 | 一句话用途 |
| --- | --- |
| [ABI_POLICY.md](ABI_POLICY.md) | 契约只追加规则、版本号语义，以及 interface id / 宿主服务 id / 配置 key 登记表。 |

## 3. 宿主机制（数据形状、事件、列表、配置）

| 文件 | 一句话用途 |
| --- | --- |
| [METADATA.md](METADATA.md) | `metadata.json` 的字段定义、权威规则与"什么不该写进去"。 |
| [LISTS.md](LISTS.md) | 通用列表服务：list id 登记、`lists.*` 事件协议、刷新时机与新增 list 步骤。 |
| [EVENT_BUS.md](EVENT_BUS.md) | 宿主事件总线：主题约定、线程模型、生命周期与主线程调度。 |
| [I18N.md](I18N.md) | 多语言协议：语言目录、外部语言包、两个 i18n 列表、回退链、字体与限制。 |
| [SETTINGS.md](SETTINGS.md) | 设置页与配置数据：`config_list`、事件驱动写值/提交、DPI、插件启停与热卸载。 |
| [CAPTURE.md](CAPTURE.md) | 截图流水线插件：工作线程、区域三态、`capture.*` 事件与 CLI 别名。 |
| [PIPELINE.md](PIPELINE.md) | 通用流水线：能力代理 `shot.host.capabilities`、`role`/`consumes`、零宿主改动加流水线。 |

## 4. 插件开发与 SDK

| 文件 | 一句话用途 |
| --- | --- |
| [AUTHORING.md](AUTHORING.md) | 插件开发单一事实源：拿到 SDK 后从零写插件到安装（不需要宿主源码）。 |
| [PLUGIN_TEST.md](PLUGIN_TEST.md) | `--test-plugin` 自检：检查项、JSON 格式、退出码与局限。 |
| [README_SDK.md](README_SDK.md) | 离线 SDK：核心包 + OpenCV/pipeline 叠加包、目录树、构建、ABI、自检、故障排查。 |
| [PLUGIN_TYPES.md](PLUGIN_TYPES.md) | 插件类型与示例库：先判断写 Lua 脚本还是原生插件，以及按类型自取示例。 |
| [SCRIPTING.md](SCRIPTING.md) | 脚本插件（Lua，`script_host`）：脚本包格式、`host.*` / `img` API、状态机与示例。 |
| [SDK_DOCS.md](SDK_DOCS.md) | 仓库文档 → SDK 内文档的映射与防漂移检查清单。 |

## 5. 平台与构建

| 文件 | 一句话用途 |
| --- | --- |
| [PLATFORMS.md](PLATFORMS.md) | 跨平台支持矩阵：每个插件在 Windows / Linux Wayland / X11 / macOS 的状态、限制与缺口。 |
| [BUILD_LINUX.md](BUILD_LINUX.md) | Linux 编译手册（WSL / 原生），以及 Linux 下运行/验证的注意事项。 |

## 6. 设计记录（document/design/）

状态说明与"哪份还有效"见 [design/README.md](design/README.md)。

| 文件 | 一句话用途 |
| --- | --- |
| [design/dependency-cascade-v2.md](design/dependency-cascade-v2.md) | **当前有效**：依赖级联方向（入口流水线是父、阶段插件是子）。 |
| [design/pipeline-refactor.md](design/pipeline-refactor.md) | 0.2.0 流水线插件化实现规格（已落地，历史记录）。 |
| [design/plugin-tree-ui.md](design/plugin-tree-ui.md) | 0.3.0 插件页分组树 + `script_host` 设计稿（已落地，历史记录）。 |
| [design/script-host-v1.md](design/script-host-v1.md) | `script_host` v1 设计草案（已落地，现行为以 SCRIPTING.md 为准）。 |

## 7. SDK 内文档（导出产物，不进本仓库）

`bash tools/verify/build.sh --target package_sdk` 会把第 2~4 节里的插件作者文档抽取到
SDK 的 `docs/`，SDK 根 `README.md` 是 [README_SDK.md](README_SDK.md) 的拷贝；
**仓库是唯一事实源，不要直接改 SDK 里的副本**。哪份文档进 SDK、哪些不进，见
[SDK_DOCS.md](SDK_DOCS.md)（含逐文件映射表与发布前检查清单）。

## 8. 工具、技能与素材

| 路径 | 一句话用途 |
| --- | --- |
| [tools/verify/README.md](../tools/verify/README.md) | 真机验证脚本总表：构建包装、冒烟、e2e 的用法与断言。 |
| [tools/plugin_sdk/README.md](../tools/plugin_sdk/README.md) | 离线 SDK 的模板 / demo / 示例库 / Lua 脚本示例 / 脚手架内容源（维护者视角）。 |
| [skills/plugfoundry-dev/SKILL.md](../skills/plugfoundry-dev/SKILL.md) | DSH 技能正文：下载 SDK → 写插件 → 编译 → 自检 → 安装；`references/` 是分主题补充。 |
| [dsh-plugin-plugfoundry-dev/README.md](../dsh-plugin-plugfoundry-dev/README.md) | 可安装到 DeepSeek Harness 的插件 bundle（携带上面那份技能）。 |
| [document/assets/](assets/) | README 用的横幅与截图（`banner.png` / `settings.png`）。 |
