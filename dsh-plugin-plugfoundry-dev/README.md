# dsh-plugin-plugfoundry-dev

把 **PlugFoundry 插件开发技能**（`plugfoundry-dev`）装进 DeepSeek Harness 的一个最小 DSH
插件 bundle。装好之后，你可以直接对 agent 说：

> 给 PlugFoundry 写一个插件：每次截图后在图片右下角打一个马赛克。

agent 会**先判断能不能用零编译的 Lua 脚本插件**（`scripts/<id>/{metadata.json,main.lua}`，
不需要 SDK、不需要编译器），能写脚本就直接交付脚本；确实需要原生能力时才下载 PlugFoundry
离线 SDK、生成 C++ 工程、用机器上**已有的编译器**（MinGW gcc 或 MSVC）编译、用宿主自检模式
`PlugFoundry.exe --test-plugin` 验收，最后告诉你怎么装进宿主。**全程不需要宿主源码，也不需要
装 vcpkg / OpenCV。**

## 当前版本：0.3.0（产品改名 PlugFoundry）

- **产品改名**：Plugin-shot → **PlugFoundry**（中文品牌「插件工坊」），版本 **0.3.0**。
  仓库、SDK 资产（`plugfoundry-sdk-<ver>-win64.zip` / `-opencv.zip` /
  `plugfoundry-pipeline-sdk-<ver>-win64.zip`）、宿主 exe（`PlugFoundry.exe`）、配置目录
  （`%LOCALAPPDATA%\PlugFoundry`）、环境变量（`PLUGFOUNDRY_SDK_ROOT` /
  `PLUGFOUNDRY_SCRIPTS_DIR` / `PLUGFOUNDRY_DATA_DIR`）、宿主便携包
  （`PlugFoundry-<版本>-win64.zip`）与技能/bundle 名同步更新。
  **ABI `shot.*`、CMake `SHOT_*` 变量、C++ 命名空间 `shot::` 与插件 id 不变**，旧插件继续可用；
  0.2.0 及更早的旧名（`plugin-shot-sdk-*`、`plugin-shot-dev`、`dsh-plugin-shot-dev`）不再使用。
- 本 bundle 名 `dsh-plugin-plugfoundry-dev`、技能名 `plugfoundry-dev`；
  技能正文与 0.2.0 一致（Lua 优先决策树 + 编译器策略见下），只改品牌/路径/URL/资产名。

## 0.2.0 起沿用（内容基线）

- **决策顺序改为 Lua 优先**：技能正文 §0 先问"能不能用 Lua 脚本"，只有换采集/保存、UI、
  流水线、第三方库、性能敏感全图或系统 API 才写原生 DLL；能力表标注"Lua 可做 / 必须原生"，
  并给出"从脚本升级到原生"的判断清单。
- **新增 `references/lua-scripts.md`**：脚本包格式与 metadata schema、脚本根目录解析、
  `host.*` / `img.*` API、配置/事件/托盘/热键/CLI/i18n、状态与 `script_host.reload`、
  安装验证、已知限制、两个可直接抄的完整示例（processor 文字水印 / 动作脚本 + 托盘命令）。
- **编译器获取改为"已有直接用、没有才下载"**：新增 `references/toolchain.md`；按
  "缓存便携 GCC → PATH gcc/g++ → 已安装 MSVC → 都没有才下载 w64devkit v1.23.0 zip（约 77 MB，
  免安装/免管理员）" 的顺序检测；给出 gcc 构建参数、静态链接要求、导入表/导出/自检验收与
  WinLibs / MSVC / 装 VS 的回退阶梯；明确标注 **MSVC 路径在仓库实测、gcc 路径为目标机配方
  （仓库机器未实测）**。
- `references/capability-decision.md`、`build-and-test.md`、`templates.md`、`deliver.md`、
  `sdk-acquire.md` 已同步 Lua 优先与编译器策略。

## 这个包是什么

- 只注册一条技能，不注册工具、不影响宿主其它功能；
- 技能正文在 `skills/plugfoundry-dev/`，由仓库里的同名目录**逐字同步**而来（事实源在
  PlugFoundry 仓库的 `skills/plugfoundry-dev/`，改那边之后重新同步：
  `rm -rf dsh-plugin-plugfoundry-dev/skills/plugfoundry-dev && cp -r skills/plugfoundry-dev dsh-plugin-plugfoundry-dev/skills/`，
  同步后 `diff -r` 必须为空）；
- 技能与宿主内置技能同一注册路径（`bundled` 来源、rank 600），你自己放的同名技能优先；
- 禁用本插件行或卸载插件，技能即从技能列表消失。

## 安装

任选一种（DSH 的插件管理入口版本不同，文案可能是「插件」「Bundles」「添加插件」）：

1. **npm**：在 DSH profile 的 workspace 里 `pnpm add dsh-plugin-plugfoundry-dev`，重启 DSH；
   npm 包：https://www.npmjs.com/package/dsh-plugin-plugfoundry-dev 。
2. **本地路径**：设置 → 插件 → 添加插件 → 选择本目录（`dsh-plugin-plugfoundry-dev/`）；
3. **开发模式**：在 DSH profile 的 workspace 里 `pnpm add file:<本目录绝对路径>`，重启 DSH；
4. **自定义插件市场**：DSH 没有官方市场；本包的插件市场索引将在后续提供。
5. 安装后在「插件」列表里应看到 `dsh-plugin-plugfoundry-dev`（技能行），刷新页面/重启后
   技能列表里出现 `plugfoundry-dev`。

要求 DSH 版本支持技能注册表（`ctx.skills.registerProvider`，DSH 0.2.x 起）。

## 验证安装

- 插件页能看到本 bundle 的技能行；
- 对 agent 说「给 PlugFoundry 加个截图后打码的功能，怎么开始？」，它应当先给零编译 Lua 脚本
  路线（`scripts/<id>/`，不用编译），而不是一上来就下载 SDK/编译器；需要原生插件时再说
  "下载 SDK → 模板 → `cmake` 构建 → `--test-plugin` 自检"。
- 若没有，检查 DSH 日志里 `dsh-plugin-plugfoundry-dev: ...` 开头的告警（技能文件缺失或 frontmatter 不合法）。

## 配套发布物

| 产物 | 用途 |
| --- | --- |
| `plugfoundry-sdk-<版本>-win64.zip` | 离线 SDK 核心包（契约头 + 构建规则 + 第三方头 + 文档 + 模板 + 脚本示例 `scripts/` + 本技能副本） |
| `plugfoundry-sdk-<版本>-win64-opencv.zip` | 可选 OpenCV 叠加包（解压进核心 SDK 根） |
| `PlugFoundry-<版本>-win64.zip` | 宿主便携版（自检/冒烟/实际使用；脚本放 `scripts/`，原生插件放 `plugins/`） |

下载地址见 PlugFoundry 的 GitHub Releases；技能正文 `sdk-acquire.md` 与 `toolchain.md` 里有
完整回退策略。

## 许可

Apache-2.0（与 PlugFoundry 一致）。技能正文与 SDK 文档同源。
