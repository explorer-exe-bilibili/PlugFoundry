# PlugFoundry

[中文](README.md) | **English**

[![License: Apache-2.0](https://img.shields.io/badge/license-Apache--2.0-blue.svg)](LICENSE)
[![Release](https://img.shields.io/github/v/release/explorer-exe-bilibili/PlugFoundry?label=release)](https://github.com/explorer-exe-bilibili/PlugFoundry/releases)
[![Platform](https://img.shields.io/badge/platform-Windows%20%2B%20Linux-0078D4.svg)](#platforms)
[![C++23](https://img.shields.io/badge/C%2B%2B-23-00599C.svg)](#build)

![PlugFoundry](document/assets/banner.png)

> **One sentence, one new feature.**
> Everything is a plugin: the host only loads, validates and dispatches; screenshots, saving, clipboard, notifications, tray, hotkeys and settings are plugins.
> Missing a feature? Tell DSH — it writes a plugin with the offline SDK, builds it, self-tests it through the real host, and installs it only with your consent.

**PlugFoundry** is a Windows-first C++23 screenshot tool and an experiment in turning a
desktop utility into a plugin host: a small host, independently built and distributed
plugins, runtime hot-plug, an append-only ABI, and UI data that never enters the contract.

> **Rename note (0.3.0)**: this project used to be called **Plugin-shot**; starting with
> **0.3.0** it is **PlugFoundry** (Chinese name **插件工坊**). The executable, config/log
> directory, environment variables, release packages and SDK use the new name: the config/log
> directory is `%LOCALAPPDATA%\PlugFoundry` (Linux `~/.PlugFoundry`), and the data/script
> directory variables are `PLUGFOUNDRY_DATA_DIR` / `PLUGFOUNDRY_SCRIPTS_DIR`. The contract's
> `shot.*` interface ids, `SHOT_*` macros, `shot::` namespace and `shot_module_entry` export are
> a **legacy prefix** kept for existing plugins (ABI stays 2.1, plugin ids unchanged).

## At a glance

- **One sentence, one feature**: install the DSH skill `plugfoundry-dev`, say “add a timestamp watermark at the bottom-right”, and it first tries a zero-compile Lua script plugin (watermark / mosaic / archive / tray command → `scripts/`, no SDK or compiler); only when native capability is needed does it download the SDK, scaffold, write, build, self-test with `--test-plugin`, and install after you agree.
- **No host source needed**: the offline SDK core is about 1.1 MB with contract headers, build rules, four templates and two demos; no vcpkg, no OpenCV unless you add the 13 MB overlay.
- **Real-host self-test**: `--test-plugin` runs the real loading path in an isolated data directory and reports PASS/FAIL/SKIP + JSON; the two demos PASS (watermark 22/0/3, archive 15/0/5).
- **Windows ready**: portable Windows 10/11 x64 build; unzip and start `PlugFoundry.exe`.
- **Linux verified**: the core chain runs on Ubuntu 24.04 (X11) / Ubuntu 26 (Wayland, single monitor); build it from source under [Build](#build).
- **Three entry points / after the shot**: `Ctrl+Alt+S` full screen, `Ctrl+Alt+A` region capture (hover-to-snap, click-to-capture), `Ctrl+Alt+O` settings; save PNG/JPEG, copy to the clipboard, show a notification. Windows / X11 use global hotkeys; Wayland uses the `session_control` D-Bus entry.
- **Everything is a plugin**: tray, hotkeys, settings UI, saving, notifications and clipboard are plugins themselves, each can be disabled or re-enabled.
- **Script plugins need no compilation**: drop `scripts/<id>/{metadata.json,main.lua}` into the host's `scripts/` directory (in the Windows portable package this is `scripts/` next to `PlugFoundry.exe`, with the time-watermark script example included) and the native `script.host` plugin loads it as a processor or action script — no build, no SDK, no host changes; after editing, publish `script_host.reload`. See [Script plugins](#script-plugins-030-zero-compilation).
- **Plugin-directory hot rescan**: adding/removing/replacing DLLs in `bin/plugins/` while the host is resident takes effect within ~1.5 s; a package still needed by a loaded consumer is safely skipped with a WARN (disable the consumer or restart).
- **Grouped plugin page**: the settings plugin page groups by pipeline (with capture/process/save sections), marks providers shared by several pipelines as "shared" with synchronised checkboxes, and shows `script.host` script subgroups that apply immediately (outside the "Apply" transaction).

### How one sentence becomes a plugin

1. Install `dsh-plugin-plugfoundry-dev` in DSH (`pnpm add dsh-plugin-plugfoundry-dev` in the DSH profile workspace, or unzip the bundle from Releases and choose the folder in Settings → Plugins → Add plugin; requires DSH 0.2.x).
2. Tell DSH what you want, e.g. “archive every screenshot into a YYYY-MM-DD folder”.
3. DSH first checks whether a zero-compile Lua script plugin fits (then it builds nothing and downloads no SDK); for native plugins it downloads the SDK, scaffolds from a template, then writes the code, config and translations.
4. `cmake` build + `PlugFoundry.exe --test-plugin <dll> --json-out report.json` self-test; deliver only after PASS.
5. With your consent, the DLL goes into `plugins/`; restart or take a shot to verify; uninstall by deleting the DLL.

Details: [`document/AUTHORING.md`](document/AUTHORING.md), [`document/PLUGIN_TEST.md`](document/PLUGIN_TEST.md), [`dsh-plugin-plugfoundry-dev/README.md`](dsh-plugin-plugfoundry-dev/README.md).

### Download

[**PlugFoundry 0.3.0 · GitHub Releases**](https://github.com/explorer-exe-bilibili/PlugFoundry/releases) ·
[Changelog](CHANGELOG.md)

> Assets from **0.3.0 on** use the new names below. The historical public release is **v0.1.0
> (Plugin-shot, old `Plugin-shot` / `plugin-shot-*` names)**; **0.2.0 was never separately released** —
> its pipeline-plugin work is included in 0.3.0. Use the 0.3.0 assets listed on this page.

| Asset | Purpose |
| --- | --- |
| `PlugFoundry-0.3.0-win64.zip` (~7 MB) | Windows x64 portable: unzip and run `PlugFoundry.exe` (only the time-watermark script example; the `example_processor.dll` developer sample is not packaged) |
| `plugfoundry-sdk-0.3.0-win64.zip` (~1.1 MB) | Offline plugin SDK core: contract headers, `shot_plugin_helpers`, build modules, docs, templates, two demos, the skill |
| `plugfoundry-sdk-0.3.0-win64-opencv.zip` (~13 MB) | Optional OpenCV overlay; unzip the `opencv/` folder into the core SDK root |
| `plugfoundry-pipeline-sdk-0.3.0-win64.zip` | Optional pipeline overlay (available since 0.2.0); unzip the `pipeline/` folder into the core SDK root — broker docs and a compilable pipeline-host template |
| `dsh-plugin-plugfoundry-dev-0.3.0.zip` | Optional DSH skill bundle (skill `plugfoundry-dev`); install from npm with `pnpm add dsh-plugin-plugfoundry-dev`, or unzip it and select the folder in DSH Settings → Plugins → Add plugin (see the bundle README) |

> **0.3.0 is the rename release**: the product moves from Plugin-shot to **PlugFoundry**, the
> executable becomes `PlugFoundry.exe` and the config directory `%LOCALAPPDATA%\PlugFoundry`; the
> contract is now **ABI 2.2** (2.1 appended the generic capability broker; 2.2 appends
> `shot.image_pipeline` for submitting an already composed image; old 2.0/2.1 plugins still load).
> The 0.2.0 breaking changes (no built-in screenshot pipeline, `--capture` as a plugin-contributed alias,
> the generic capability broker `shot.host.capabilities` and the generic CLI) stay as they are.
> See [CHANGELOG.md](CHANGELOG.md). 0.2.0 was never separately published (its changes are included
> in 0.3.0); the 0.1.0 assets remain in the Releases history under the old name.

Every zip has a matching `.sha256`. **Prebuilt packages are Windows-only** (since 0.2.0); the **Linux core
path is verified on real hardware** under Ubuntu 24.04 (X11) / Ubuntu 26 (Wayland, single monitor),
and is built from source via [Build](#build) (step-by-step: [Linux build manual](document/BUILD_LINUX.md)).
macOS is not verified yet — see [Platforms](#platforms).

> **CI artifacts**: the three-platform CI uploads its build outputs as GitHub Actions artifacts
> (`plugfoundry-<platform>-release`; Windows additionally gets `plugfoundry-windows-dist-<version>`
> with the host portable package and SDK packages — see `.github/workflows/cmake.yml` for names and
> contents). The Windows host portable package and SDK packages are ready to download and use; the
> Linux / macOS artifacts are packaged build outputs that depend on the build machine's vcpkg
> runtime libraries (their RPATH points into the build directory), so install those dependencies
> yourself or [build from source](#build).

### UI

![PlugFoundry settings](document/assets/settings.png)

> The settings window is a plugin too: the host aggregates plugin-declared configuration
> into `config_list`, and the form, theme and plugin toggles are rendered from that data.

> **Taking over / handing to an AI agent**: read [`AGENTS.md`](AGENTS.md) first
> (build, verification, machine setup, known traps), then [`STYLE.md`](STYLE.md) (code style).

## Design

Keep the core tiny and stable, grow the product through plugins (the same idea as
DeepSeek Harness).

The **host** (currently built as `PlugFoundry.exe`) is responsible for:

- scanning the plugin directory and loading `.dll` / `.so` / `.dylib` files
- resolving exactly **one** exported symbol, `shot_module_entry`, and reading the self-describing module table
- checking `struct_size` before touching any field, then comparing `abi_major` — mismatched plugins are rejected on the spot
- asking for capabilities with `query_interface("shot.image_processor", 1)` and silently skipping the ones it does not know
- wrapping instances into C++ objects and indexing them by `PluginType`: plugins that declare no
  named capability but are present in metadata are loaded as `Generic`; plugin objects are
  destroyed by the plugin itself, the host never `delete`s them
- exposing a generic capability broker, **`shot.host.capabilities`** (ABI 2.1): it enumerates the
  already-loaded plugins that really implement an interface id, in load order, and **does not
  interpret the tables**; the consumer decides which provider to use and how to orchestrate
- **containing no pipeline at all**: screenshot orchestration lives in the `plugins/capture_pipeline`
  plugin; adding a recording/burst/OCR pipeline takes a plugin + metadata (`role` / `consumes`) and
  zero host changes (see [`document/PIPELINE.md`](document/PIPELINE.md))
- exposing only **generic** CLI entries: `--settings` / `--quit` / `--publish/--expect/--fail` /
  `--test-plugin` / `--help`; business commands such as `--capture` are contributed by plugins via
  `cli_command_list`
- enabling/disabling plugins at run time: disabling is a **hot unload** (destroy instances → unsubscribe
  from the event bus → `FreeLibrary`), enabling reloads the DLL and feeds the stored configuration back
- aggregating UI data contributed by plugins into read-only JSON snapshots keyed by **list id**
  (`shot.host.plugin_lists`), with `lists.changed` as the change notification; a new data shape means a
  new list id + JSON schema, never a new ABI struct

A **plugin** (a shared library, or a Lua script loaded by `script_host`) provides the actual
capability. Screenshots are the current main line.

## Status

| Capability | State |
| --- | --- |
| Plugin loading / length and version checks / type index (incl. `PluginType::Generic` fallback) | ✅ working |
| Single entry point `shot_module_entry` + self-describing module table | ✅ working |
| Multiple plugins per DLL (`plugin_count` + `create(index)` + `get_info`) | ✅ working |
| Capability query `query_interface("shot.image_processor", 1)` | ✅ working |
| Screen capture `shot.screen_capture` (`plugins/screen_capture`, GDI over the virtual desktop in **physical pixels**; optional mouse-cursor compositing via the `include_cursor` config item, on by default; mixed-DPI dual-screen 3584x1600 verified; Wayland uses portal ScreenCast + PipeWire; Linux X11 uses `XShmGetImage` first with `XGetImage` fallback plus XFixes cursor compositing; both Linux paths are now verified on real hardware: portal ScreenCast full screen on Ubuntu 26 Wayland and single-monitor capture on Ubuntu 24.04 X11) | ✅ working (Windows / Linux single-monitor; `document/CAPTURE.md`) |
| Image saving `shot.image_saver` (`plugins/image_saver`, PNG/JPEG plus four config items) | ✅ working (`document/CAPTURE.md`) |
| Capture → process → save pipeline (**since 0.2.0 a plugin, `plugins/capture_pipeline`**: worker thread + bounded queue of 4; two entries share the same worker and final stages — `capture.request` captures/crops via `screen_capture`, and `shot.image_pipeline` (ABI 2.2) synchronously accepts prepared images such as a finished long-screenshot canvas, with `options_json` supporting `{"skip_processors":true}` to skip processors for that source and hand the image straight to the saver; resolves processors/savers via `shot.host.capabilities`; `capture.request` / `capture.done` / `capture.failed` topics and payloads unchanged) | ✅ working (Windows / Linux; `document/CAPTURE.md`, [`document/PIPELINE.md`](document/PIPELINE.md)) |
| Script-plugin host `plugins/script_host` (id `script.host`, `role=script_host`; native Lua 5.5 interpreter host loading `scripts/<id>/{metadata.json,main.lua}`: processor scripts provide `shot.image_processor`, action scripts contribute tray/hotkey/CLI/config; zero compilation, error isolation, instruction budget; vcpkg `lua` dependency) | ✅ working (builds on Windows / Linux; `--test-plugin` PASS 13 passed / 0 failed / 5 skipped; `document/SCRIPTING.md`) |
| Grouped plugin page (pipeline top-level groups → `consumes` capability sections → providers; shared providers are marked "shared" with synchronised checkboxes; `script.host` sits in Public plugins plus script subgroups; falls back to the flat table when no `pipeline_host` exists) | ✅ working (`document/SETTINGS.md` §6.2, `plugins/settings_ui/README.md` §4.4/§4.5) |
| Windows static hybrid layout (default): host/ordinary plugins fully static, `bin/` has zero third-party DLLs, the only dynamic libraries live in `plugins/opencv_provider/runtime/`; portable package ~7 MB | ✅ available (`build/Windows`; verified on the dev machine: 0 root DLLs, 20 OpenCV runtime DLLs, `--test-plugin` / e2e all PASS; see AGENTS §6.1.1) |
| Plugin-directory hot rescan (1.5 s fingerprint poll of `plugins/*.dll` + 250 ms settle window while resident; additions load immediately, removals/replacements only once no loaded consumer depends on them; manual `plugins.rescan`; a broken DLL never opens a dialog) | ✅ working (`document/SETTINGS.md` §3.4; `plugins.rescan` event / `--publish plugins.rescan`) |
| Generic capability broker `shot.host.capabilities` (ABI 2.1: enumerates the plugins that really implement an interface id, in load order, and returns their capability tables; the host does not interpret them) | ✅ working (`document/PIPELINE.md`) |
| Host main loop (event-driven **blocking wait**, no 16 ms polling; `publish` / `post_to_host` / plugin enable-disable requests wake it) | ✅ working (`document/EVENT_BUS.md` §3) |
| Region capture (`capture.request` with a valid `region`: `capture.pipeline` grabs the full screen and crops it in physical virtual-desktop pixels, clamped; `plugins/region_selector` selection overlay with hover-to-pick-window + click-to-capture-the-window + smooth hover animation; the no-region selection-trigger request is ignored by the pipeline and never captured; full overlay on Windows and Linux X11, portal-snapshot + drag plan B on Wayland (after hiding it polls `glfwPollEvents` before encoding, and cropping/PNG encoding/disk writes run on a worker thread; the portal wait is 30 s with a progress line every 5 s; the X11 path also polls after hiding); verified on real hardware on Windows / Linux (X11 and Wayland), single-monitor) | ✅ working (Windows / Linux single-monitor; `document/CAPTURE.md` §2) |
| Generic plugin type `PluginType::Generic` (only `shot.configurable` + subscriptions in `create`; loaded only when metadata declares it) | ✅ working (`document/SETTINGS.md` §3.3) |
| Host event bus `shot.host.event_bus` (topic publish / subscribe) | ✅ working (`document/EVENT_BUS.md`) |
| Generic list service `shot.host.plugin_lists` (JSON snapshot per list id: `config_list` / `tray_command_list` / `hotkey_list` / `cli_command_list` / `i18n_list` / `plugin_list` / `plugin_children_list` / `notify_type_list` / `update_status_list`) | ✅ working (`document/LISTS.md`) |
| List event protocol `lists.*` (`add` / `remove` / `update` / `commit` / `updated` / `changed`, event-driven writes) | ✅ working (`document/LISTS.md`) |
| Host plugin registry `shot.host.plugin_registry` (enable/disable, hot unload) | ✅ working (`document/SETTINGS.md`) |
| Runtime provider `shot.lib_provider` (`PluginType::Lib`) | ✅ working (`plugins/opencv_provider` brings OpenCV into the process) |
| UI provider `shot.ui_provider` (windows/tray/hotkeys/overlay owned by the plugin itself) | ✅ working (`plugins/settings_ui`, `plugins/tray`, `plugins/hotkey`, `plugins/region_selector`) |
| Plugin configuration `shot.configurable` (plugin declares; the host aggregates into `config_list`, event-driven writes / persistence / feed-back) | ✅ working (`document/SETTINGS.md`) |
| Settings window plugin `plugins/settings_ui` (reads `config_list`; ImGui + GLFW + OpenGL3, descriptor-driven; the General tab now starts with a **Software updates** status block reading `update_status_list`: current version, last check, state/progress and state-dependent Check for updates / Download update / Restart and install buttons that only publish `update.check` / `update.action`; dual-screen 150%+100% DPI verified; on Windows the window icon follows the tray source: `tray.main/icon` → host `IDI_ICON1` → system default, refreshed before showing and on `config.applied` when it changes) | ✅ working (cross-platform; verified on Windows / Linux) |
| Tray entry `plugins/tray` (menu driven by `tray_command_list`: two core items + plugin contributions — `capture.pipeline` contributes capture / region capture; Windows uses the Win32 tray, icon defaults to the host's named resource `IDI_ICON1` and `icon` accepts a `.ico`; Linux uses StatusNotifierItem + `com.canonical.dbusmenu` over GDBus / system `gio-2.0`, icon comes from the desktop theme, verified on real hardware in the Ubuntu top bar (icon/menu work)) | ✅ working (Windows / Linux) |
| Notification plugin `plugins/notify` (generic system notifications via `notify.request` plus built-in screenshot success/failure notifications; hidden placeholder icon; static config `enabled` / `sound` / `capture_title` / `capture_click_action` + built-in dynamic switches `capture.success` / `capture.failed` + one independent BOOL switch per external `notify_type_list` type; old keys `show_on_success` / `show_on_error` / `title` / `click_action` are removed without compatibility; Linux uses libnotify, existing screenshot notifications verified on real hardware on Ubuntu 24/26) | ✅ working (Windows / Linux; this round Windows real-host `notify.request` + dynamic switches verified, Linux compiled only and not re-tested on real hardware for the new path) |
| Auto-update plugin `plugins/auto_update` (Windows only; feed is Alist/OpenList `https://alist.1class.top/PlugFoundry`, HTTPS by default, SHA-256 checked, whole portable package applied incrementally; `auto_check` checks 30 s after startup then every 24 h, `auto_download` downloads and stages automatically, `auto_install_on_exit` is off by default; installation happens when the user clicks Restart and install in the tray or settings window; standalone `PlugFoundryUpdater.exe` waits for the host to exit, backs up, applies incrementally, rolls back on failure and relaunches; vcpkg libcurl/miniz/picosha2/nlohmann-json are linked statically) | ✅ working (Windows): real feed check, isolated-package mock-feed e2e, helper rollback/relaunch tests pass; a real public release upgrade has not happened yet (the current version is still 0.3.0) |
| Clipboard plugin `plugins/clipboard` (subscribes to `capture.done` → CF_DIB / optional CF_HDROP; config items `enabled` / `also_file_drop`; Linux uses an X11 selection (direct on X11 / through XWayland on Wayland), verified on real hardware on Ubuntu 24/26) | ✅ working (Windows / Linux) |
| Global hotkey plugin `plugins/hotkey` (**list-driven**: feature plugins add entries to the contributory `hotkey_list`, and `hotkey.main` only reads the snapshot and registers them; built-in `capture` / `region` / `settings` → `capture.request` / `settings.open`, defaults Ctrl+Alt+S / Ctrl+Alt+A / Ctrl+Alt+O; the settings window records a combo with the `options="hotkey"` control and stores it as `hotkey.main/<id>`; conflicts are first-wins in list order and later ones WARN; Windows uses `RegisterHotKey`; Linux uses X11 `XGrabKey` (lock-modifier variants, `BadAccess` conflict WARN, self-pipe event loop, suspend/resume), verified on real hardware on Ubuntu 24.04 (Ctrl+Alt+A / Ctrl+Alt+S / Ctrl+Alt+O all trigger); pure Wayland (no X11 display) degrades at run time to exposing the list and config items without registering, pointing at `session_control` with a WARN) | ✅ working (Windows; Linux X11) |
| Linux session-control plugin `plugins/session_control` (exposes `org.plugfoundry.Control` on the session bus (renamed in 0.3.0; the old `org.pluginshot.Control` is no longer registered, so existing desktop shortcuts must update their `gdbus call`); `Capture` / `CaptureRegion` / `OpenSettings` / `CaptureLong` map to existing events; Wayland has no global-hotkey API, so the desktop's custom shortcut runs `gdbus call`; config item `enabled`; Linux only) | ✅ working (Linux): D-Bus triggering verified on real hardware under Ubuntu 24.04 (X11) / Ubuntu 26 (Wayland); see [`document/PLATFORMS.md`](document/PLATFORMS.md) §3.3 |
| Long screenshot plugin `plugins/long_capture` (manual-scroll long capture: asks `region_selector` to pick a target window, then its own GDI capture layer grabs continuous frames and stitches them online; the final canvas is converted to BGRA8 and submitted to `shot.image_pipeline` with `options_json=NULL` — the default runs every processor — and the shared pipeline saves through the first `image_saver` and publishes the result; config item `max_height`; contributes the `--long-capture` alias since 0.2.0; Windows P1) | ✅ working (Windows): shipped in 0.1.0 as an **experimental** plugin, **disabled by default in the plugin list** (`plugins.disabled`); tick it in the settings window and restart to enable the tray item and hotkey; the full interaction is verified on real hardware (pick window → scroll → HUD → save); saving obeys the image_saver directory/format/quality/filename settings and processors apply, emitting a single `capture.done`; see [`document/PLATFORMS.md`](document/PLATFORMS.md) §3.3 |
| Theme color (`core/theme_color`, 6 presets + custom color; read by the region-selection border/corners, the long-capture outer border and HUD primary accents, and the settings window's interactive accents; semantic warning/success/error colors stay fixed) | ✅ working (`document/SETTINGS.md` §5/§6) |
| Mixed-DPI multi-monitor capture (physical virtual desktop 3584x1600; per-call thread DPI context fallback; negative origin not verified on real hardware) | ✅ working (`document/CAPTURE.md` §5.1) |
| Settings-window DPI (dual-screen 150%+100%: live rescale while dragging across monitors, geometry clamped to the target screen's DPI, non-accumulating; other DPI mixes / 3+ screens unverified) | ✅ working (`document/SETTINGS.md` §6.1) |
| Command line (generic since 0.2.0): `--publish <topic> [--data/--expect/--fail/--timeout-ms]` to publish and wait for a result, `--quit`, `--settings`, `--test-plugin <dll>` (plugin self-test), `--help`; `--capture` / `--capture-region` / `--region` / `--window` / `--long-capture` / `--update-check` are **plugin-contributed aliases** (`--update-check` is contributed by auto_update: prints the `update.checked` JSON and exits 0 when the check finishes) | ✅ working (zero screenshot/update knowledge in the host; see `document/CAPTURE.md` §7, [`document/PIPELINE.md`](document/PIPELINE.md) §2 and [`document/LISTS.md`](document/LISTS.md) §5.7) |
| GitHub Actions cross-platform CI (Linux/macOS/Windows matrix + vcpkg cache + presets + `--help` smoke) | 🟡 matrix configured; the historical 2026-11-14 run passed all three jobs, while the latest visible run passed the Windows job and failed Linux / macOS at configure on the vcpkg baseline (fix committed, re-run pending — check the latest Actions run); CI only runs the `--help` smoke, so see Platform for real availability |
| Host settings (`core` pseudo-plugin: UI language / log level / console / file log / theme color) | ✅ working |
| Plugin metadata appended to the DLL tail (`metadata.json`, CMake only) | ✅ working (the host reads it before loading: prefilter + dependency topological sort) |
| Build-time metadata validation (unique ids / registered interfaces / abi matches the header / dependency syntax) | ✅ working (`cmake/ValidatePluginMeta.cmake`) |
| Plugin-level dependencies (`requires` / `provides` with version ranges, `core` = the host) | ✅ working (`document/METADATA.md`) |
| Plugin metadata `role` / `consumes` (added in 0.2.0: declares the "pipeline host" role and which interface ids the plugin consumes at run time; the host uses it for load ordering, the sub-plugin cascade when an entry plugin is disabled (confirmed in the settings window) and reverse unload order) | ✅ working (`document/METADATA.md` §4.4, [`document/PIPELINE.md`](document/PIPELINE.md) §3) |
| Dependency-driven load order (topological sort; an unsatisfied plugin is skipped on its own) | ✅ working |
| Shared plugin build rules (`shot_add_plugin()`) | ✅ working (host and offline SDK share one module) |
| i18n / multilingual UI (`core/language` = `auto` or a language-catalog tag; plugins contribute `i18n_source_list`, the host merges it into the read-only `i18n_list`; external packs in `files/lang/` and `%LOCALAPPDATA%\PlugFoundry\langs\`; settings window and tray resolve `display(owner,key) ?? key`, literal labels from old plugins keep working) | ✅ working (`document/I18N.md`; 27 built-in tags, only zh-CN / en-US ship translations; external-pack protocol ready, translator plugin `plugins/translator` included (off by default); verified on real hardware on Windows / Linux: the official zh-TW pack loads and the UI/tray follow; dynamic font atlas plus Segoe UI/Arial merge, RTL and Korean/Thai/Arabic glyphs not done) |
| Offline plugin SDK (`export_sdk` / `package_sdk` targets: core package + optional OpenCV overlay + optional pipeline overlay, with manifest, `contract_sha256`, templates, example library (`examples/` with 6 typed examples + `index.json` + `fetch.*`), demos and the skill) | ✅ working ([`document/README_SDK.md`](document/README_SDK.md), [`document/PLUGIN_TYPES.md`](document/PLUGIN_TYPES.md); release assets in `dist/`) |
| Offline plugin self-test `--test-plugin <dll>` (real host loading path + isolated data dir + PASS/FAIL/SKIP JSON) | ✅ working ([`document/PLUGIN_TEST.md`](document/PLUGIN_TEST.md); verified on Windows, built/run on Linux WSL) |
| Plugin authoring docs and a "one-sentence plugin" skill ([`document/AUTHORING.md`](document/AUTHORING.md), `skills/plugfoundry-dev/`, DSH bundle `dsh-plugin-plugfoundry-dev/`) | ✅ working (two demos: timestamp watermark / archive by date) |

> The binary name comes from `PROJECT_NAME` in `CMakeLists.txt` (currently `PlugFoundry`):
> the host is `PlugFoundry.exe` and plugins land in `bin/plugins/`. When the icon file is missing,
> the generated `.rc` simply drops its ICON line, so renaming can never break the build.

## Layout

```
.
├── CMakeLists.txt          # cross-platform build (vcpkg manifest mode; plugins auto-discovered by GLOB)
├── CMakePresets.json       # debug / release presets (also used by CI and cross-platform builds)
├── vcpkg.json              # dependency manifest
├── vcpkg-configuration.json# vcpkg builtin-baseline
├── .github/
│   └── workflows/cmake.yml # cross-platform CI (Linux/macOS/Windows)
├── files/
│   └── lang/                 # official language packs shipped with the installer (<tag>.json; synced to bin/files/ at build time)
├── include/
│   ├── plugin_api.h          # ★ umbrella header for the host ⇄ plugin ABI contract (includes only)
│   ├── plugin_api/           # ★ the contract body, one header per topic (basics / interfaces /
│   │                         # capabilities / host_services / module / abi_layout)
│   ├── plugin_api_export.h   # export macro: dllexport for plugins, SCREENSHOT_HOST_EXPORTS for the host
│   ├── shot_plugin_helpers.h # umbrella header only includes; one header per helper class
│   ├── shot_plugin_helpers/  # iface_entry / logger / config / event_bus /
│   │                         # plugin_lists / plugin_registry, one header each
│   ├── PluginInstances/      # host-side instance base + UIProvider (processor/capture/saver/lib only record type; self-test queries ABI tables directly)
│   └── host/                 # host-internal headers (never exported into the SDK)
│       ├── dllHandler.h      # LoadLibrary / dlopen wrapper (with a non-throwing tryGetFunction)
│       ├── pluginManager.h   # plugin scanning, dependency order, loading and hot unload (incl. Generic fallback)
│       ├── hostServices.h    # host service tables: logging, config, event bus, list service, plugin registry
│       ├── hostRuntime.h     # host wiring: PluginManager + list catalog + registry + capability broker + lifecycle lock
│       ├── hostListCatalog.h # generic list catalog: generates config_list + implements the lists.* protocol
│       ├── hostCapabilityBroker.h # generic capability broker: enumerates loaded providers per interface id
│       ├── hostI18n.h / hostRescan*.h / hostConfigurable.h / hostLogging.h / hostPluginRegistry.h
│       ├── config.h / configItem.h / cliCommand.h / base.h
│       ├── plugin_meta.h / plugin_requirement.h / shot_semver.h / version.h.in
│       └── pluginTest/       # --test-plugin self-test headers (pluginTest.h / pluginTestChecks.h)
├── src/                      # host entry point and implementation
│   ├── main.cpp              # CLI / one-shot modes / --test-plugin entry
│   ├── host/                 # host implementation (HostRuntime / PluginManager / HostServices …)
│   └── pluginTest/           # --test-plugin self-test implementation
├── plugins/                  # every subdirectory is a standalone plugin project (16 today)
│   ├── auto_update/          # automatic updates (Windows only; Alist/OpenList feed + full portable package download/verify/stage + PlugFoundryUpdater.exe incremental install/rollback/relaunch)
│   ├── capture_pipeline/     # screenshot pipeline plugin (Generic; role=pipeline_host, consumes capture/process/save; contributes --capture aliases and two tray commands)
│   ├── script_host/          # script-plugin host (Generic; role=script_host; native Lua 5.5 interpreter that loads zero-compile scripts from scripts/)
│   ├── example_processor/    # complete example: one DLL, two plugins, both configurable (needs OpenCV)
│   ├── opencv_provider/      # a valid package with zero capabilities (brings OpenCV into the process)
│   ├── screen_capture/       # screen capture: Windows GDI physical pixels; Linux Wayland portal + PipeWire / X11 XShmGetImage (both verified on real hardware; Linux single-monitor)
│   ├── image_saver/          # image saving: PNG/JPEG with directory/format/quality/filename config
│   ├── clipboard/            # clipboard: capture.done → CF_DIB / CF_HDROP (Windows); Linux uses an X11 selection (direct on X11 / via XWayland on Wayland, verified)
│   ├── notify/               # generic system notifications: notify.request + notify_type_list dynamic switches + built-in screenshot success/failure notifications (Windows Shell / Linux libnotify)
│   ├── hotkey/               # list-driven global hotkey provider (RegisterHotKey on Windows; X11 XGrabKey on Linux, verified; run-time downgrade on pure Wayland)
│   ├── session_control/      # Linux D-Bus control entry: stands in for global hotkeys on Wayland (Linux only; D-Bus triggering verified)
│   ├── region_selector/      # selection overlay: hover-to-pick-window, click captures that window, theme-colored corner brackets (Windows; Wayland portal snapshot + drag selection; X11 GLFW overlay; all verified on real hardware, Linux single-monitor)
│   ├── long_capture/         # long screenshot: pick a window, then continuous frames + row-fingerprint stitching (Windows P1; full interaction verified on real hardware)
│   ├── settings_ui/          # settings window: ImGui + GLFW + OpenGL3 (cross-platform, verified on Windows / Linux)
│   ├── translator/           # external language packs: scans official/user dirs, contributes i18n_source_list (cross-platform code, verified on Windows / Linux)
│   └── tray/                 # tray entry: data-driven menu + icon (Win32 tray + Linux SNI; Linux verified)
├── document/
│   ├── INDEX.md              # ★ documentation index: every doc by topic with a one-line purpose
│   ├── AUTHORING.md          # ★ single source of truth for plugin authoring: zero → installed (offline SDK, no host source)
│   ├── PLUGIN_TEST.md        # `--test-plugin` self-test: checks, JSON, exit codes, limits
│   ├── README_SDK.md         # offline SDK: core + OpenCV/pipeline overlays, layout, build, ABI, self-test, troubleshooting
│   ├── SDK_DOCS.md           # repo docs → SDK docs mapping and drift prevention
│   ├── PLATFORMS.md          # cross-platform capability matrix: per-plugin status, limits, gaps and CI state
│   ├── ABI_POLICY.md         # append-only rules and the interface id registry (Chinese)
│   ├── SETTINGS.md           # settings window: config_list, event-driven writes/commit, Generic, DPI, plugin enable/disable and hot unload (Chinese)
│   ├── LISTS.md              # generic lists + event-driven design: list id registry, lists.* protocol, refresh timing (Chinese)
│   ├── CAPTURE.md            # capture pipeline plugin: worker thread, region three-state, capture.* events and CLI aliases (Chinese)
│   ├── PIPELINE.md           # generic pipelines: capability broker, role/consumes, adding a pipeline with zero host changes (Chinese)
│   ├── SCRIPTING.md          # script plugins (Lua): script package format, host.*/img APIs, state machine, examples and DSH guidance (Chinese)
│   ├── EVENT_BUS.md          # host event bus: topics, threading, lifetime (Chinese)
│   ├── I18N.md               # i18n protocol: language catalog, external packs, the two i18n lists, fallback chain, fonts and limits (Chinese)
│   ├── METADATA.md           # metadata.json fields, authority rules, what stays out (Chinese)
│   └── design/               # design records (dependency-cascade-v2.md is current; the rest are implemented 0.2/0.3 design drafts)
├── cmake/
│   ├── ShotPlugin.cmake        # shot_add_plugin(): shared plugin build rules (host + SDK mode)
│   ├── AppendPluginMeta.cmake  # appends metadata.json to the DLL tail
│   ├── prune_output_dir.cmake  # prunes output dirs (no pdb/ilk/exp/lib)
│   ├── export_sdk.cmake        # exports the core SDK + optional OpenCV overlay (with manifest)
│   ├── package_sdk.cmake       # zips the SDK and writes sha256 (three release assets since 0.2.0: core / opencv / pipeline)
│   └── ...                     # runtime dependency layout, pre-link kill
├── tools/
│   ├── verify/                 # on-device verification: build wrapper with a build lock + clean script + capture/settings/hotkey/clipboard/self-test e2e
│   ├── plugin_sdk/             # SDK templates (generic/image_processor/image_saver/lib_provider + pipeline),
│   │                           # two one-sentence demos (watermark/archive), the example library (examples/:
│   │                           # 6 typed examples + index.json + fetch scripts), new_plugin.cmake, third-party licenses
│   └── package/                # host portable package script (dist/)
├── skills/plugfoundry-dev/     # DSH skill: download SDK → write plugin → build → self-test → install (SKILL.md + references)
├── dsh-plugin-plugfoundry-dev/        # installable DeepSeek Harness plugin bundle carrying that skill
└── sdk/                    # offline SDK produced by export_sdk (not committed, see .gitignore; includes opencv/ and pipeline/ overlays)
```

## Build

Requirements: CMake ≥ 3.20 (≥ 3.21 when using `CMakePresets.json`), a C++23 compiler (MSVC on Windows), and [vcpkg](https://github.com/microsoft/vcpkg).

```bash
# toolchain lookup order: $VCPKG_ROOT, then $VCPKG_INSTALLATION_ROOT, then /opt/vcpkg
export VCPKG_ROOT=/path/to/vcpkg      # Windows: set VCPKG_ROOT=D:\vcpkg

cmake -S . -B build/Windows -DCMAKE_BUILD_TYPE=Debug
cmake --build build/Windows

# export the offline SDK (contract headers, build modules, docs, templates, demos, skill)
cmake --build build/Windows --target export_sdk
# package the three SDK release assets (core + optional OpenCV overlay + optional pipeline overlay, zip + sha256) into dist/
cmake --build build/Windows --target package_sdk

# or use the CMake presets (the same path CI and cross-platform builds use; output in build/<platform>/)
cmake --preset release          # on Windows this already is the static hybrid layout (build/Windows)
cmake --build --preset release
# Windows Debug check: cmake --preset debug && bash tools/verify/build.sh
# (debug/release share build/Windows; static-hybrid is their Windows alias)
```

On the Windows dev machine the vcvars + cmake steps are wrapped by `bash tools/verify/build.sh`
(a build lock serializes multiple terminals / agents; `--target <t>` builds a single target).
The on-device e2e scripts and their run discipline are documented in
[`tools/verify/README.md`](tools/verify/README.md).

Optional `-DSHOT_ENABLE_OPENCV=OFF` skips the plugins that depend on OpenCV
(`opencv_provider` / `example_processor`): default `ON` on Windows, `OFF` on Linux/macOS
(the root manifest no longer ships opencv4; OpenCV is provided on Windows through a separate
dynamic tree).

**Windows uses the static hybrid layout by default**: the main dependency tree is
`x64-windows-static-md` (static libraries + the /MD dynamic CRT), so
`spdlog` / `fmt` / `nlohmann-json` / `glfw3` / `nfd` / `imgui` / `lua` are all linked statically
into the host or the plugins, and `bin/` contains **zero third-party DLLs** (system CRT DLLs
excepted). The only dynamic libraries are OpenCV ones: they come from a separate dynamic vcpkg
tree (`build/Windows/vcpkg-opencv`, triplet `x64-windows`, manifest
`tools/opencv-dynamic/vcpkg.json`) and at runtime live only in
`plugins/opencv_provider/runtime/`, which the package-directory loader adds to the DLL search
path. The first configure installs both trees (the main one in
`build/Windows/vcpkg_installed`), so it takes a while; the dynamic tree is installed
automatically when missing.
The generic list protocol adds no new dependency: a list snapshot is just JSON serialized with
`nlohmann-json`. The 0.2.0 plugins add no new vcpkg dependency either: `clipboard` reuses `stb` /
`nlohmann-json`, `notify` only needs `user32` / `shell32`, `hotkey` only `user32`, and
`region_selector` reuses `imgui` / `glfw3` / `nlohmann-json`; the 0.3.0 `script_host` adds the
single new dependency `lua`. `session_control` and the Linux
backend of `tray` only need the system `gio-2.0` development package (Ubuntu:
`libglib2.0-dev`, via `pkg-config`), while `long_capture` reuses `nlohmann-json` (final saving is
delegated to `image_saver`; its own PNG saver and `stb` dependency were removed). The
Linux X11 branch uses system X11 development packages (`libx11-dev` / `libxext-dev` /
`libxfixes-dev` / `libxrandr-dev`, see Platforms), which are not vcpkg dependencies either.
The Linux side has been compiled under WSL Ubuntu 24.04, and the full Windows build exits 0.

**CI**: `.github/workflows/cmake.yml` configures the Linux / macOS / Windows matrix (vcpkg
manifest cache + CMake presets + headless `--help` smoke test). The historical 2026-11-14 run
passed all three jobs (Linux on ubuntu-24.04); the latest visible run passed the Windows job
while Linux / macOS failed at configure on the vcpkg baseline (the baseline fix is in the repo,
no re-run has been observed yet — check the latest Actions run for current status). CI only
proves the build + `--help` smoke test, not real desktop availability. See
[`document/PLATFORMS.md`](document/PLATFORMS.md) §4 for the per-platform conclusion.

**Cross-platform status**: Linux has been verified locally under WSL2 (Ubuntu 24.04.5 LTS /
GCC 13.3.0 / x86_64 / vcpkg `x64-linux` / CMake 3.28.3 / Ninja 1.11.1 / Release): configure +
build passed (**0 warnings**); the default configuration (`SHOT_ENABLE_OPENCV=OFF`) produces
`build/Linux/bin/PlugFoundry` and 12 `.so` files (16 plugin projects minus the Windows-only
`long_capture` / `auto_update`, plus the skipped-by-default `opencv_provider` / `example_processor`;
explicit `-DSHOT_ENABLE_OPENCV=ON` with system OpenCV yields 14); including `script_host` plus the
Linux implementations of `screen_capture` / `region_selector` / `session_control` /
`clipboard` / `notify` / `tray`, and `hotkey` with its X11 branch); `--help` exits 0.
**On-device verification**: the core chain now runs on real hardware under Ubuntu 24.04 (X11)
and Ubuntu 26 (Wayland) — full-screen capture, region selection (Wayland portal snapshot /
X11 overlay), hotkeys (X11 `XGrabKey`), D-Bus triggering (Wayland), clipboard, notifications,
settings window, language packs and tray; all single-monitor, so X11 multi-monitor /
multi X screen / negative origin remain unverified. `SHOT_ENABLE_OPENCV=OFF` was verified too.
macOS is **not verified on real hardware** (code audit only). Windows remains the primary
development and verification platform: the full build exits 0 and the e2e/smoke suite is
green (see Platforms).

**Linux artifacts must be built for the target distribution (glibc constraint)**: a `.so` links
against the build machine's glibc and system libraries, so it is not portable across
distributions. The current `build/Linux` artifacts were built under WSL Ubuntu 24.04 (glibc 2.39)
and require at most `GLIBC_2.38`, so they run on Ubuntu 24 / 26; artifacts built on Ubuntu 26
require `GLIBC_2.43` and fail to `dlopen` on Ubuntu 24. Do not share one `build/Linux` directory
across distributions, and do not copy newer artifacts back to an older distribution.

### Run

```bash
cd build/Windows/bin && ./PlugFoundry.exe            # no arguments: tray-resident
# capture once, print the capture.done JSON (path/width/height), exit (0.2.0 generic CLI)
cd build/Windows/bin && ./PlugFoundry.exe --publish capture.request --expect capture.done --fail capture.failed
cd build/Windows/bin && ./PlugFoundry.exe --capture  # equivalent alias (contributed by capture.pipeline)
cd build/Windows/bin && ./PlugFoundry.exe --capture-region  # region selection (alias)
cd build/Windows/bin && ./PlugFoundry.exe --update-check  # check for updates (alias contributed by auto_update; one-shot, prints update.checked)
cd build/Windows/bin && ./PlugFoundry.exe --settings # open settings, then stay resident (debug)
cd build/Windows/bin && ./PlugFoundry.exe --quit     # ask a resident host to exit
cd build/Windows/bin && ./PlugFoundry.exe --test-plugin plugins/clipboard.dll --json-out report.json  # plugin self-test
cd build/Windows/bin && ./PlugFoundry.exe --help     # print usage
```

The plugin directory is resolved as the relative path `./plugins`, so **launch from `bin/`**.

**Plugin-directory hot rescan**: while resident, adding/removing/replacing DLLs in
`bin/plugins/` takes effect automatically (~1.5 s poll + 250 ms settle window); a package that
is still needed by a loaded consumer is skipped with a WARN (disable the consumer or restart).
Manual trigger: `PlugFoundry.exe --publish plugins.rescan` — see
[`document/SETTINGS.md`](document/SETTINGS.md) §3.4.

**Script plugins**: scripts live in `scripts/<id>/` next to the host executable (in the build tree
that is `bin/scripts/<id>/`; in the portable package it is `scripts/<id>/`; or use
`PLUGFOUNDRY_SCRIPTS_DIR`) and are loaded by the `script.host` plugin; after editing, publish
`--publish script_host.reload`. See [`document/SCRIPTING.md`](document/SCRIPTING.md).

**Console behavior**: `Release` builds use the Windows GUI subsystem, so double-clicking
`PlugFoundry.exe` opens no console window; `Debug` builds keep the console subsystem (handy for
logs and breakpoints in a terminal). When a `Release` build is started from a terminal with
arguments (`--publish` / `--capture` / `--update-check` / `--test-plugin` / `--help` / `--settings`), the host calls
`AttachConsole(ATTACH_PARENT_PROCESS)` to attach to the parent console, so command-line output
stays visible; launched by double-click without arguments it stays completely windowless.

Without arguments the host does not open the settings window on its own while the tray is loaded:
the tray menu (capture / region capture / open settings / quit) consists of two commands contributed
by `capture.pipeline` plus two core commands, publishing `capture.request` (empty) /
`capture.request` (payload `{"mode":"region"}`) / `settings.open` / `app.quit`;
"region capture" opens the `plugins/region_selector` overlay, which then publishes a request
with a `region`, and **the `capture.pipeline` plugin** crops it in physical virtual-desktop pixels
(see `document/CAPTURE.md` §2). The selection-trigger request itself is **not captured**
(the pipeline ignores it: no grab, no file, no extra full-screen screenshot). If `tray.main`
is not loaded (disabled or failed), startup publishes `settings.open` automatically as a
fallback entry point.

Screenshots go to `%USERPROFILE%\Pictures` by default, with the `shot_%Y%m%d_%H%M%S` filename
template and PNG format; directory/format/quality/filename are `plugins/image_saver` config
items editable in the settings window. Results are shown as system notifications by
`plugins/notify` and copied to the clipboard by `plugins/clipboard` (both can be toggled in the
settings window); `plugins/hotkey` is a **list-driven hotkey provider**: by default it triggers the
same capture / region capture / open-settings actions with `Ctrl+Alt+S` / `Ctrl+Alt+A` /
`Ctrl+Alt+O`, and plugins (including itself) declare "combo → event" through the contributory
`hotkey_list` — adding a hotkey means contributing one entry instead of registering it yourself.
All hotkeys are editable in the settings window (the hotkey item is recorded by pressing a combo,
no manual typing). On X11, `hotkey` registers with `XGrabKey` (verified on real hardware on
Ubuntu 24.04); pure Wayland has no global-hotkey API, so `hotkey` keeps exposing the list and
config items but registers nothing (run-time downgrade) and users should use the
`plugins/session_control` D-Bus entry / desktop custom shortcuts instead (D-Bus triggering
verified on real hardware on Ubuntu 26).

#### Automatic updates (Windows)

`plugins/auto_update` (id `auto_update.main`) checks for and updates the complete Windows x64
portable package (`PlugFoundry.exe` + `plugins/` + `files/` + `scripts/` etc.) without deleting
the install directory, preserving files the user added there:

- **Feed**: default `https://alist.1class.top/PlugFoundry` (Alist/OpenList API:
  `POST /api/fs/list` lists version directories, `POST /api/fs/get` resolves `raw_url`). Version
  directories are named `vX.Y.Z` or `X.Y.Z`; the highest strict semver above the running host is
  selected. The version directory's `update.json` (`schema/version/published_at/notes/assets.win64
  {url,size,sha256}`) is preferred; without it the plugin falls back to
  `PlugFoundry-<ver>-win64.zip` plus the same-named `.sha256`. HTTPS is required by default,
  including every redirect hop (HTTPS→HTTP downgrade is rejected); plain HTTP is allowed only
  when the test environment variable `PLUGFOUNDRY_UPDATE_FEED` points at loopback.
- **Policy**: `auto_check` is on by default (30 s after startup, then every 24 h); `auto_download`
  is on by default (download, SHA-256 check, strict archive validation and staging into
  `<data>/updates/<version>/stage`); `auto_install_on_exit` is off by default (a normal exit does
  not install). **The default path always requires user confirmation**: clicking Restart and
  install in the tray menu or settings window publishes `update.action`; the plugin starts the
  standalone `PlugFoundryUpdater.exe` and publishes `app.quit`; the helper waits for the host to
  exit, backs up and applies files incrementally, rolls back on failure, and relaunches on
  success. No automatic elevation/UAC: an unwritable install or locked file is reported and rolled
  back. A background automatic check failure is silent (state/log/`update.failed` only); manual
  check failure and download/validation/install failures publish notifications.
- **Settings entry**: the General tab's top “Software updates” block shows current version, last
  check (local time), state/progress/error, and state-dependent Check for updates / Download
  update / Restart and install buttons. Buttons only publish events and do not touch unapplied
  edits of other config items. Data comes from `update_status_list` (one `id:"status"` entry;
  states `idle/checking/up_to_date/available/downloading/ready/installing/error`, action
  `none/download/install`, `last_checked_at` in Unix seconds, etc.); schema in
  [`document/LISTS.md`](document/LISTS.md) §5.11.
- **CLI**: `cd build/Windows/bin && ./PlugFoundry.exe --update-check` (plugin-contributed alias)
  publishes `update.check`; it prints the `update.checked` JSON to stdout and exits 0 on success,
  or exits 1 on `update.failed`. This is one-shot mode and does not wait for automatic download;
  resident mode can also be triggered through `--publish` or another plugin via
  `update.check` / `update.action`.
- **Data and logs**: `PLUGFOUNDRY_DATA_DIR` if set, otherwise
  `%LOCALAPPDATA%\PlugFoundry\updates\` (`state.json`, `result.json`, `updater.log`, `backups/`,
  `stage/` per version).
- **Helper and packaging**: `PlugFoundryUpdater` is a standalone console helper exe (no network,
  no UI, file transactions only). `bash tools/verify/build.sh` produces it at
  `build/Windows/bin/PlugFoundryUpdater.exe`; `tools/package/make_host_package.ps1` requires it,
  puts it at the zip root, and writes `update.json`. See
  [`plugins/auto_update/README.md`](plugins/auto_update/README.md) and
  [`tools/package/README.md`](tools/package/README.md).
- **Limits**: Windows only. 0.3.0 and earlier packages without `PlugFoundryUpdater.exe` do not get
  an update migration (self-update works from the first helper-bearing release onward). A real
  public release upgrade has not been run yet (the current version is still 0.3.0; e2e used a
  local mock feed and a 0.9.0 package). Linux does not build this plugin and the settings window
  simply shows no update block there.

**0.2.0 one-shot capture CLI change**: the host keeps only the generic
`--publish <topic> [--data <json>] [--expect <topic[,topic]>] [--fail <topic[,topic]>]
[--timeout-ms N]` (on an expected topic it prints that event's payload as one line on stdout and
exits `0`; failure topic or timeout exits `1`; unknown argument / unknown alias exits `2`; default
timeout 60 s). `--capture` / `--capture-region` / `--region` / `--window` are **aliases contributed
by `capture.pipeline`** through `cli_command_list`, and `--long-capture` comes from `long_capture` —
after disabling the corresponding plugin those arguments are simply unknown (exit `2`). The
one-shot mode dispatches events before exiting, so subscribers such as the clipboard and
notification plugins also see the `capture.done` of this run (`document/CAPTURE.md` §7 and
[`document/PIPELINE.md`](document/PIPELINE.md)).

`--test-plugin <dll>` is the **plugin self-test mode**: it loads the DLL through the real host
loading/validation path (`HostRuntime`) inside an isolated data directory (never touching the
user's config or logs), then runs load, capability, configuration, list/i18n and event checks and
prints PASS/FAIL/SKIP plus optional JSON; exit code `0`/`1`/`2`. Plugin authors do not need to
build the whole host or install the DLL into `plugins/` first (`document/PLUGIN_TEST.md`).
Logging goes through spdlog: console plus `%LOCALAPPDATA%\PlugFoundry\logs\host.log` (appended).
Configuration lives in `%LOCALAPPDATA%\PlugFoundry\config.json` (host settings and plugin items,
keyed as `<owner>/<id>`, matching the `owner` / `id` of a `config_list` entry).

> The config/log directory is `%LOCALAPPDATA%\PlugFoundry` (Linux `~/.PlugFoundry`); the script/data
> directory variables are `PLUGFOUNDRY_SCRIPTS_DIR` / `PLUGFOUNDRY_DATA_DIR`.

### Multi-monitor and DPI

| Item | Status |
| --- | --- |
| Host DPI awareness | Declared explicitly at the earliest startup stage as **per-monitor v2** (`SetProcessDpiAwarenessContext`, falling back to `SetProcessDpiAwareness` / `SetProcessDPIAware`; failure only warns); log line `DPI awareness: <mode>` |
| Multi-monitor capture | Virtual desktop in **physical pixels**; mixed-DPI dual-screen (150% 2560x1600 + 100% 1024x768) measured as `3584x1600`; negative origin (secondary left/above) **not verified on real hardware** |
| Capture-thread DPI | `plugins/screen_capture` raises the calling thread to PMv2 for each `describe`/`capture` call and restores it afterwards; does not depend on the host process declaration |
| Settings-window DPI | Dual-screen 150%+100% verified: live rescale while dragging across monitors (non-accumulating), geometry restored and clamped to the **target** monitor's DPI (frame included); other DPI mixes (125% / 200%), 3+ screens and negative origin **unverified** |
| Region coordinates | Physical virtual-desktop pixels, origin = top-left of the virtual desktop, clamped (see `document/CAPTURE.md` §2) |

### Output layout (hard constraints)

| Path | Contents |
| --- | --- |
| `bin/` | host exe / icon / `files/` / `plugins/`; **zero third-party DLLs at the root** (system CRT DLLs excepted; no `*.pdb` / `*.ilk`) |
| `bin/plugins/` | flat plugin DLLs + package-directory plugins `<pkg>/` (the package's `runtime/` holds that plugin's private dynamic dependencies, e.g. `opencv_provider/runtime/`; bare base-dependency DLLs are not allowed at the top level) |
| `build/<platform>/pdb/` | every debug symbol |
| `sdk/` | offline SDK: contract headers + `third_party/` + `cmake/` + `docs/` + `templates/` + `demos/` + `skill/` + `manifest.json`, plus the optional `opencv/` overlay |

These rules are enforced at build time by `cmake/copy_runtime_deps.cmake` and
`cmake/prune_output_dir.cmake` (including the "zero DLLs in the root" assertion).
Plugin artifacts use the platform extension (`.dll` / `.dylib` / `.so`); on Windows the only
dynamic-library set lives in `plugins/opencv_provider/runtime/`; on non-Windows platforms
runtime libraries are not copied — RPATH points into vcpkg's `lib/`. See contract rule 3 below:
a plugin that ships its own OpenCV at the plugin root puts two instances into one process.

## Plugin contract

There is exactly one entry header crossing the boundary: `include/plugin_api.h` (plain C, no STL).
It is an umbrella that only includes; the body lives in `include/plugin_api/*.h` (version and
field-reading rules, interface ids, one table per capability, host services, `ShotModule`, layout
anchors), and plugin sources still write just `#include "plugin_api.h"`. A plugin package exports **one** C function:

```c
SCREENSHOT_API const ShotModule* shot_module_entry(void);
```

It returns a self-describing module table, `ShotModule`; everything else lives inside it:

| Field | Purpose |
| --- | --- |
| `struct_size` / `abi_major` / `abi_minor` | self-described length and version: the host reads the length first, then compares the major |
| `plugin_count` | how many plugins this DLL holds |
| `get_info(index, info)` | id / name / version without creating an instance |
| `create(index, host)` | allocates the instance on the plugin's own heap and returns an opaque pointer |
| `destroy(instance)` | destroys the instance — **plugin-side only**, the host never `delete`s it |
| `query_interface(instance, id, version)` | asks "do you implement this capability?" |
| `init(host, flags)` / `shutdown()` | optional module-level setup and teardown; `nullptr` means not needed |

One DLL is one **plugin package**: `plugin_count` + `create(index)` mean the host never has to
know the contents in advance, and `plugins[]` in `metadata.json` maps index for index onto it.

### Four rules that make the ABI stop changing

1. **Add fields, never symbols.** The package exports `shot_module_entry` and nothing else. New capabilities are new fields appended to a struct, not new exports.
2. **Ask for the length before reading a field.** Every cross-boundary struct starts with `struct_size`, and readers go through `SHOT_HAS_FIELD(ptr, type, field)`. Old plugins (short structs) and new hosts (wanting new fields) coexist safely — **appending a field never needs a version bump**.
3. **Ask for capabilities by string id.** `query_interface(instance, "shot.image_processor", 1)` returns a function table or `NULL`, and the host quietly skips what it does not get. A new capability kind is a new id plus a new struct; no existing struct changes.
4. **Data shapes never enter the ABI.** A new kind of UI/host data (menu items, config items, target lists, …) is a new list id + JSON schema + `lists.*` events; the ABI describes capabilities and behaviour only, never data structures — see `document/LISTS.md`.

`include/plugin_api/abi_layout.h` (included last by the umbrella header) pins the offset and size of every struct with `static_assert`s: reordering or retyping fails the build, while appending a field forces you to update that line by hand — making an ABI break a deliberate act.

### Registered capabilities

| interface id | Struct | Purpose |
| --- | --- | --- |
| `shot.image_processor` | `ShotImageProcessorV1` | processes one image: `process(self, ShotImage*)`, 0 means success |
| `shot.screen_capture` | `ShotScreenCaptureV1` | screen capture: `describe` reports the virtual-desktop geometry (**physical pixels**, multi-monitor combined), `capture` writes BGRA8 pixels into the allocated `ShotImage`; region captures are cropped by the pipeline plugin from the full-screen grab, see `document/CAPTURE.md` |
| `shot.image_saver` | `ShotImageSaverV1` | image saving: writes a `ShotImage` to disk and returns the final path; format/quality/directory come from the plugin's config items; see `document/CAPTURE.md` |
| `shot.image_pipeline` | `ShotImagePipelineV1` | prepared-image entry (ABI 2.2; provided by `capture.pipeline`): synchronously submits a BGRA8 `ShotImage` plus optional `options_json` (JSON object; `NULL`/`{}` runs all processors, `{"skip_processors":true}` skips every processor and hands the image to the saver; unknown keys, wrong types, invalid JSON or more than 4096 bytes return 1 without enqueueing), runs on the same worker and publishes `capture.done` / `capture.failed` (`processors=0` means none ran, including skipped); no capture or crop step, see `document/ABI_POLICY.md` §4.4 |
| `shot.configurable` | `ShotConfigurableV1` | declares and reads/writes configuration items, see below |
| `shot.lib_provider` | `ShotLibProviderV1` | says "I am a runtime provider" and reports library name/version; the host registers it as `PluginType::Lib` |
| `shot.ui_provider` | `ShotUIProviderV1` | the plugin creates and owns its window/tray; the host only calls `init` / `deinit` / `post_to_plugin` |
| `shot.host.capabilities` | `ShotHostCapabilitiesV1` | **host service** (ABI 2.1): generic capability broker; enumerates the loaded plugins that implement an interface id, in load order, and returns their tables; pipeline plugins use it to resolve capture/process/save capabilities |
| `shot.host.event_bus` | `ShotHostEventBusV1` | **host service**: in-process topic publish/subscribe |
| `shot.host.config` | `ShotHostConfigV1` | **host service**: host config read/write (legacy; new code uses `plugin_lists`' `config_list`) |
| `shot.host.board_msg` | `ShotHostBoardEventV1` | **host service**: legacy broadcast queue (new code uses event_bus) |
| `shot.host.plugin_lists` | `ShotHostPluginListsV1` | **host service**: generic lists, returns a read-only JSON snapshot per list id (`config_list` / `tray_command_list`), see `document/LISTS.md` |
| `shot.host.plugin_registry` | `ShotHostPluginRegistryV1` | **host service**: installed plugin states and asynchronous enable/disable |

Current contract version `SHOT_ABI_MAJOR = 2` / `SHOT_ABI_MINOR = 2`: 2.0 removed the old config
catalog service and replaced it with the generic list service `shot.host.plugin_lists` (list data is
a JSON snapshot; registration, value writes and committing all go through `lists.*` events);
2.1 only **appends** `shot.host.capabilities` (the capability broker) and the optional metadata
fields `role` / `consumes`; 2.2 only appends `shot.image_pipeline` (handing a prepared composed
image to the shared pipeline tail). Removing a published service is a breaking change, hence major 2;
**since 2.0 a new kind of UI/host data no longer changes the ABI** — a new list id + JSON schema is enough.
**Old ABI 2.0 plugin binaries still load** (same major; a smaller minor only means they cannot reach
the new service).

The capability callbacks of `shot.screen_capture` / `shot.image_processor` / `shot.image_saver`
run on the **pipeline plugin's** worker thread (`plugins/capture_pipeline`, one image at a time,
serial), while `shot.configurable`'s `set_config` still runs on the main thread. A plugin that
shares state between capability callbacks and configuration must synchronise it itself (see
`document/CAPTURE.md` §8).

### Pipeline plugins (0.2.0)

The screenshot pipeline itself is the plugin `plugins/capture_pipeline` (`PluginType::Generic`;
metadata `role: "pipeline_host"`, `consumes: ["shot.screen_capture", "shot.image_processor",
"shot.image_saver"]`, `interfaces: []`): it subscribes to `capture.request`, runs its own worker
thread, resolves the three capability tables through `shot.host.capabilities`, grabs the full
screen, crops, processes, saves, and finally publishes `capture.done` / `capture.failed`. The host
no longer subscribes to `capture.request` and contains no screenshot orchestration code.

- **Adding a pipeline (recording / burst / OCR / …) takes one plugin.** Steps and pseudocode are in
  [`document/PIPELINE.md`](document/PIPELINE.md) §5; the host needs zero changes.
- `consumes` drives load order (providers load first), the **entry → stage sub-plugin cascade**
  (disabling the entry `capture.pipeline` asks for confirmation in the settings window, then the
  entry is disabled before its stage sub-plugins are disabled together; disabling a sub-plugin
  never cascades and is never rejected — the entry reports `capture.failed` at run time) and
  unload order (consumers are destroyed before providers). See
  [`document/METADATA.md`](document/METADATA.md) §4.4.
- Third-party capabilities use an author prefix (e.g. `acme.recorder`) and **must not use `shot.*`**;
  the broker neither interprets tables nor authenticates callers (same-process trust model).
- **Script processors are providers too**: `script_host` also implements `shot.image_processor`
  (one table, internally running the enabled Lua processor scripts in `order`); the pipeline
  collects it through the broker like any other processor and needs no script-specific code
  ([`document/SCRIPTING.md`](document/SCRIPTING.md) §6.1).

### Script plugins (0.3.0, zero compilation)

Besides compiled DLLs there is a **zero-compilation** form: the native `plugins/script_host`
plugin (id `script.host`, `role: "script_host"`) embeds a Lua 5.5 interpreter and loads
`scripts/<id>/` as plugins. Scripts need no build and no SDK toolchain; after editing, publish
`script_host.reload` once and it takes effect.

```
<scripts root>/<script id>/
    metadata.json    # id / name / provides / scope / order / config / i18n
    main.lua         # process(img) and/or host.on(...) / on_load / on_unload
```

- **Directory**: defaults to `<exe dir>/scripts` (in the Windows portable package this is `scripts/`
  next to `PlugFoundry.exe`; in the build tree the exe is in `bin/`, so it is `bin/scripts/` — the
  build tree does not copy the examples automatically, copy them from `tools/plugin_sdk/scripts/` or
  set the environment variable; when the plugin DLL lives in `bin/plugins/` the host goes one level up); the
  `PLUGFOUNDRY_SCRIPTS_DIR` environment variable overrides it (tests / custom locations).
- **Processor scripts**: metadata `"provides": ["shot.image_processor"]` and a global
  `function process(img) ... end`. `script.host` exposes **one** `shot.image_processor` table
  that internally chains every enabled script by `order` — the pipeline still collects one normal
  provider and never needs to know it is scripted. `img` offers `width/height/stride/channels`,
  `getPixel/setPixel`, `fill`, `drawRect`, `drawImage`, `drawText`, `mosaic`, `blur` (ARGB
  colours; pixels only — size/format are read-only; out-of-range calls return false + err).
- **Action scripts**: no `provides`; subscribe with `host.on("capture.done", ...)`, contribute
  tray/hotkey/CLI/translation entries with `host.lists.add`, use `host.timer.*`, use
  `host.fs.*` inside the data/pictures/scripts whitelist, and (on Windows) `host.http.request`.
- **State and toggling**: `loading / enabled / disabled / failed(reason)`; errors are isolated
  (a failing script is only WARNed and disabled, never crashing the host) and an instruction
  budget stops infinite loops. State is projected through the read-only
  `plugin_children_list` into the "Script plugins (script.host)" subgroups of the settings
  plugin page; toggling applies **immediately** (`plugin_children.set_enabled`, not the "Apply"
  transaction) and a failed row offers "Reload".
- **Examples**: the repo and SDK ship five Lua examples in `tools/plugin_sdk/scripts/` (the portable host package includes only the time-watermark example); copy them into the
  host's `scripts/` directory to use. Development-only examples live in the gitignored `build/verify/script-demo/`.
  Self-test with
  `PLUGFOUNDRY_SCRIPTS_DIR=<dir> PlugFoundry.exe --test-plugin plugins/script_host.dll`.
  The SDK's `examples/` are **native DLL plugins** — write a native plugin when you need
  capture/save/UI/high-performance processing.

Full fields, `host.*` / `img` API semantics, threading and error handling, example code and the
DSH steps are in [`document/SCRIPTING.md`](document/SCRIPTING.md) (Chinese); list/event contracts
in [`document/LISTS.md`](document/LISTS.md) §5.8 and [`document/EVENT_BUS.md`](document/EVENT_BUS.md) §4.

### Pure subscriber / pure configuration plugins (Generic)

A plugin does not have to implement any host-callable named capability: it can declare only
`shot.configurable`, subscribe to events in `create(index, host)`, and unsubscribe in `destroy`.
As long as `metadata.json` declares it, the host loads it as `PluginType::Generic` via the base
class wrapper: the registry lists it as LOADED, it can be enabled/disabled, and `config_list`
still enumerates its config items; a package without metadata and without any named capability
is skipped. Full rules: [`document/README_SDK.md`](document/README_SDK.md); working examples:
[`plugins/clipboard/README.md`](plugins/clipboard/README.md) and
[`plugins/notify/README.md`](plugins/notify/README.md).

`ShotImage` describes an 8-bit pixel buffer:

- `pixel_format` states the layout explicitly (`SHOT_PIXEL_FORMAT_BGRA8` today) instead of guessing from `channels`
- `stride` is in bytes and **may be negative** (bottom-up storage) or larger than `width * channels` (row padding)
- therefore always address rows explicitly; never assume `data` is contiguous

### Configuration: the plugin declares, the host renders and stores

`shot.configurable` lets a plugin list its own configuration items; the host renders a UI from
that list, stores the values and feeds them back — **the host hard-codes no key name**:

```c
typedef struct ShotConfigurableV1 {
    uint32_t struct_size;
    uint32_t version;
    uint32_t (*get_config_count)(void* self);
    int32_t  (*get_config_desc)(void* self, uint32_t index, ShotConfigDesc* out);
    int32_t  (*get_config)(void* self, const char* key, char* buf, uint32_t buf_size);
    int32_t  (*set_config)(void* self, const char* key, const char* value);
} ShotConfigurableV1;
```

- Each item is described by `ShotConfigDesc`: `kind` (BOOL / INT / FLOAT / STRING / ENUM / COLOR / PATH), `key`, label, default, range and enum options.
- **Values are always strings**: no width or alignment problem across the boundary, trivially storable as JSON, and no STL needed inside the plugin.
- A plugin must ignore unknown keys safely (return a negative value), so a newer host can send extra items to an older plugin.
- `set_config` may be called at run time (a slider drag): either be thread-safe or document "takes effect on the next `process`".

**Host settings use the same descriptors**: the host implements `shot.configurable` as a `core`
pseudo-plugin (log level, console/file log switches), and the host aggregates every configurable
instance into the `config_list` JSON snapshot, so the settings window renders one set of code.

- Storage keys are `<owner>/<id>`; the **host** persists them to
  `%LOCALAPPDATA%\PlugFoundry\config.json` — plugins only get/set values and never write config files.
- On startup the host feeds stored values back into plugins (using `default_value` when nothing is
  stored yet), so a plugin never has to read configuration itself.
- Value writes go through `lists.update` (event-driven, per-item results) and persistence through
  `lists.commit`; on success the host publishes the existing `config.applied` (empty payload):
  plugins that cache derived state re-read the current values; there is **no separate reload call**.
- Output/save settings do not belong to the host: whoever implements saving declares those items
  in its own `kConfig[]`.

**Lists: a new data shape never changes the ABI.** `config_list` and the tray menu's
`tray_command_list` come from the same generic list service. To give the UI a new batch of data
(menu items, target lists, …), define a new **list id + JSON schema**, register it at run time with
`lists.add`, and let the host notify consumers with `lists.changed`; **do not add ABI structs or host
services for the data shape**. The full protocol, the list-id registry and the performance rules are
in [`document/LISTS.md`](document/LISTS.md).

The full pipeline (`config_list`, settings plugin, plugin enable/disable and hot unload) is
documented in [`document/SETTINGS.md`](document/SETTINGS.md) (Chinese).

### Settings window and plugin enable/disable

The settings window is a plugin too (`plugins/settings_ui`, implementing `shot.ui_provider`); the
host has no main window:

- it reads the `config_list` JSON snapshot through `shot.host.plugin_lists` and renders the seven
  control kinds (BOOL / INT / FLOAT / STRING / ENUM / COLOR / PATH) from the entry schema; value
  writes go through `lists.update` and persistence through `lists.commit` (tagged event round trips,
  per-item results via `lists.updated` / `config.applied`); window DPI / multi-monitor behaviour is
  described in "Multi-monitor and DPI" and `document/SETTINGS.md` §6.1;
- on Windows the settings window's title bar / taskbar / Alt-Tab icon shares the tray source: the
  tray `icon` config first (`tray.main/icon` `.ico`), falling back to the host's named resource
  `IDI_ICON1` when empty or unloadable, then to the system default `IDI_APPLICATION`; the config is
  re-read before showing the window and on `config.applied`, switching only when the source changes,
  and the owned file-icon handle is released on switch / window destruction (`document/SETTINGS.md`
  §6, `plugins/settings_ui/README.md` §3.1);
- the plugin page is a **grouped tree** (0.3.0): top-level groups are `role: "pipeline_host"`
  plugins, with capability sections derived from `consumes` (capture/process/save/…), and the
  remaining plugins under "Public plugins"; a provider shared by several pipelines appears under
  each of them, marked "shared", with synchronised checkboxes; the `script.host` body is pinned
  to the Public plugins row and script items appear in "Script plugins (script.host)" subgroups
  at the end of the matching section / group / public area and toggle **immediately** (outside
  the "Apply" transaction); without any `pipeline_host` row the page falls back to the flat
  table. See `document/SETTINGS.md` §6.2;
- it manages enable/disable through `shot.host.plugin_registry`. **Disabling is a hot unload**:
  destroy the instances, send `host.shutdown` + `deinit` to UI plugins, unsubscribe from the event
  bus, and `FreeLibrary` once the last instance of the package is gone; enabling reloads the DLL and
  feeds the stored configuration back. Disabling an **entry** plugin asks for confirmation in the
  settings window: on confirm the host disables the entry first and then disables its stage
  sub-plugins (the loaded providers it `consumes` and that nobody else consumes), on cancel
  nothing is requested; disabling a sub-plugin never cascades and is never rejected (soft
  dependency — the entry reports `capture.failed` on its next run);
- **enabling a plugin cascade-enables its dependencies**: the host first recursively enables every
  provider it `requires`; if a provider fails to enable, the whole request fails with the offending
  dependency named in `reason`;
- the tray (`plugins/tray`) can be disabled and re-enabled: its context menu is driven by
  `tray_command_list` (the host pre-seeds **two core items**: open settings / quit; capture /
  region capture are contributed by `capture.pipeline` via `lists.add`) and clicking an item only
  publishes the event declared by that item; the icon defaults to the host exe's
  **named resource `IDI_ICON1`** and the
  `icon` config item can replace it with a `.ico` file. The tray **no longer shows any balloons**:
  success/failure notifications are entirely handled by `plugins/notify`; when `tray.main` is not
  loaded (disabled or failed), a resident startup publishes `settings.open` automatically so the
  settings window serves as the fallback entry point;
- other plugins use the same lifecycle and configuration chain: `plugins/notify` (capture result
  notifications), `plugins/clipboard` (system clipboard), `plugins/hotkey` (list-driven global
  hotkey provider: feature plugins contribute `hotkey_list` entries, it only registers them and
  publishes the declared events),
  `plugins/region_selector` (selection overlay publishing a `capture.request` with `region`) — they
  all cooperate only through events/configuration, never by calling other plugins directly, and the
  settings window shows their sections automatically from `config_list`;
- enable/disable requests are asynchronous: the settings window only registers them, and the host
  main thread publishes `plugins.changed` after applying them. One enable or disable may cascade
  several plugins, so the settings window can receive several `plugins.changed` events in a row.

### ABI rules you must follow

1. **Use the /MD runtime (`MultiThreadedDLL`)** on both sides; `/MT` gives you two CRTs.
2. **Match the host's Debug/Release configuration** — a Debug plugin only loads into a Debug host.
3. **Never bundle base dependencies at the plugin root.** In the default Windows static hybrid layout the host and ordinary plugins are fully static and `bin/` has no `opencv_*.dll`; the only dynamic-library set lives in `plugins/opencv_provider/runtime/`. A second copy at a plugin root means two OpenCV instances in one process — split type info, global state and allocators.

   > The host itself **does not link** OpenCV (`CMakeLists.txt` only links `nlohmann_json` and `spdlog`).
   > The OpenCV runtime comes from a separate dynamic vcpkg tree (`build/Windows/vcpkg-opencv`) and is
   > laid out into the provider's own `runtime/` by its POST_BUILD step; it is not linked into `bin/`.
   > Plugins with private dynamic dependencies are deployed as **package directories**
   > (`plugins/<pkg>/<pkg>.dll` + `<pkg>/runtime/*.dll`); the host calls
   > `AddDllDirectory(<pkg>/runtime)` before loading, and `--test-plugin` / the portable package
   > support the same layout.
4. **Do not pass STL containers / `std::string` / `cv::Mat` across the boundary**, and no C++ objects with virtual functions either: only POD structs and function pointers cross.
5. **Use fixed-width types only** (`uint32_t` / `int32_t` / `double`), never `int` / `long` / `size_t`; no C enums inside structs, use fixed-width constants.
6. **Never let an exception cross a DLL boundary**: catch inside every `extern "C"` function and report failure through the return value.
7. **`abi_major` must match the host.** Bump `abi_minor` for append-only additions; the host accepts plugins whose minor is ≤ its own.
8. **Structs grow at the end only**: never reorder, retype or delete; rename retired fields to `retired_xxx` and keep the slot.

### Metadata in the file tail

`cmake/AppendPluginMeta.cmake` appends `metadata.json` to the DLL **after linking**:

```text
<original binary>
---PLUGIN_META_START---
{ "schema": 1, "abi": { ... }, "plugins": [ ... ] }
---PLUGIN_META_END---
```

- Plain-text markers: no Python, no extra tool, and the host can just `rfind` them.
- Trailing data is outside the PE/ELF section table, so the loader ignores it entirely.
- The metadata travels with the file: copying or renaming a plugin can never separate a
  manifest from its DLL.
- The marker literals exist once, in `plugin_api/plugin_info.h`; at build time the script joins the
  umbrella header and every sub-header into one text (via `cmake/ReadContractHeader.cmake`) and
  reads those macros from it.
- Before appending, the metadata is validated: `plugins[]` non-empty, ids unique, every
  `interfaces` entry defined in the contract header, `abi` matching `SHOT_ABI_*`, and
  `package` matching the target name. A mistake fails the build instead of surfacing in the host.
- Field reference and authority rules: [`document/METADATA.md`](document/METADATA.md) (Chinese).
- Dependencies are **plugin-level**: `"requires": ["core>=0.1.0", "opencv>=4.12"]`, where `core`
  is the host's own version (from the CMake-generated `version.h`). The host reads every DLL's
  metadata first, topologically sorts, then loads; an unsatisfied plugin is skipped on its own
  while the rest of its package and the host keep working.

### Writing a plugin

One plugin per `.cpp`: the state, `process`, optional configuration accessors, and finally the
capability tables:

```cpp
// plugins/acme_tools/src/blur.cpp
static int32_t blur_process(void* self, ShotImage* image) {
    auto* state = static_cast<BlurState*>(state_of(self));   // note: self is the opaque instance
    // … walk the image row by row …
    return 0;                                                 // 0 means success
}

const ShotImageProcessorV1 kImageOps =
    SHOT_OPS(ShotImageProcessorV1, .process = &blur_process);

const ShotIfaceEntry kIfaces[] = {                            // capability list
    { SHOT_IFACE_IMAGE_PROCESSOR, 1, &kImageOps },
    { nullptr, 0, nullptr },                                  // terminator
};
```

`plugin_entry.cpp` does three things: register the plugins as `kEntries[]`, forward
`query_interface`, and return the module table:

```cpp
extern "C" {

SCREENSHOT_API const ShotModule* shot_module_entry(void) {
    static const ShotModule module = {
        .struct_size     = sizeof(ShotModule),
        .abi_major       = SHOT_ABI_MAJOR,
        .abi_minor       = SHOT_ABI_MINOR,
        .plugin_count    = kEntryCount,
        .get_info        = &get_info,
        .create          = &create_instance,
        .destroy         = &destroy_instance,
        .query_interface = &query_instance,   // forwards to shot_query_interface(ifaces, id, ver)
    };
    return &module;
}

}
```

The complete, buildable sample is [`plugins/example_processor/`](plugins/example_processor/README.md):
one DLL holding two plugins, both configurable, laid out as `CMakeLists.txt` + `metadata.json` +
`include/` + `src/`.

> **Do not reach for C++ too early**: if the goal is just "add a pixel effect after the shot" or
> "do something after a shot", a zero-compilation [script plugin](#script-plugins-030-zero-compilation)
> may fit better (no SDK, reload to apply); write a native plugin when you need to replace
> capture/save, build UI, write a pipeline or use a third-party library. Trade-offs and APIs are in
> [`document/SCRIPTING.md`](document/SCRIPTING.md).

**You do not need the host source tree**: download the offline SDK (GitHub Releases asset or
`dist/plugfoundry-sdk-<version>-win64.zip`), scaffold a project from its templates with
`tools/new_plugin.cmake`, build with CMake, self-test with the host's `--test-plugin`, then drop
the DLL into `plugins/`. Step-by-step tutorial: [`document/AUTHORING.md`](document/AUTHORING.md);
SDK layout and build constraints: [`document/README_SDK.md`](document/README_SDK.md); self-test:
[`document/PLUGIN_TEST.md`](document/PLUGIN_TEST.md). Two complete "one-sentence" demos ship with
the SDK: [`tools/plugin_sdk/demos/watermark`](tools/plugin_sdk/demos/watermark/README.md) (timestamp in
the bottom-right corner) and [`tools/plugin_sdk/demos/archive`](tools/plugin_sdk/demos/archive/README.md)
(archive by date). For AI authoring, install the DSH skill/plugin bundle
[`dsh-plugin-plugfoundry-dev/`](dsh-plugin-plugfoundry-dev/README.md) (skill `plugfoundry-dev`, body in
[`skills/plugfoundry-dev/`](skills/plugfoundry-dev/SKILL.md)).

A plugin project CMakeLists does three things — find the module, list sources, point at metadata:

```cmake
# SDK project: cmake -DSHOT_SDK_ROOT=<SDK root> -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
list(APPEND CMAKE_MODULE_PATH "${SHOT_SDK_ROOT}/cmake")
include(ShotPlugin)

shot_add_plugin(acme_tools
    METADATA     metadata.json
    SOURCES      src/plugin_entry.cpp src/blur.cpp src/sharpen.cpp
    INCLUDE_DIRS include)
```

`shot_add_plugin()` owns `/MD`, `PREFIX ""`, hidden visibility, output directories, pdb
redirection, metadata appending and output pruning; in SDK mode it also adds
`third_party/include` (nlohmann / stb) and the optional `opencv/` overlay include/link paths.

### Release packaging

```bash
# the three SDK zips (core + optional OpenCV overlay + optional pipeline overlay) -> dist/
bash tools/verify/build.sh --target package_sdk
# host portable zip -> dist/PlugFoundry-<version>-win64.zip (needs a Release build first)
powershell -NoProfile -ExecutionPolicy Bypass -File tools/package/make_host_package.ps1 -Version 0.3.0
```

## Platforms

> **0.3.0 release scope**: the prebuilt package is **Windows 10/11 x64** (host + offline plugin SDK:
> core package, optional OpenCV overlay, optional pipeline overlay); the **Linux core chain
> (Ubuntu 24.04 X11 / Ubuntu 26 Wayland, single monitor) is verified on real hardware** and built
> from source — no prebuilt Linux package/SDK is provided in this version. macOS is not verified.
> The 0.1.0 release assets remain. This section records the state of the repository code and
> real-hardware verification.

Windows is the primary development and verification platform (MSVC + vcpkg `x64-windows-static-md`; OpenCV comes from a separate dynamic tree). On Linux
the **default target is Wayland** (this round's environment: Ubuntu 26 / Wayland session), with X11
kept as the **second priority** and verified on Ubuntu 24.04 / X11. **The Linux core chain (single
monitor) now runs on real hardware**: Ubuntu 24.04 (X11) full-screen capture (Ctrl+Alt+S / D-Bus),
`XGrabKey` hotkeys, XComposite background-snapshot region selection (hover-to-pick-window,
top bar/dock and screen-corner snapping, click-to-capture-window, drag selection, Esc to cancel,
save + clipboard), libnotify notifications, clipboard, settings window, language packs, D-Bus
triggering and the tray; Ubuntu 26 (Wayland) portal ScreenCast full-screen capture, portal-snapshot
drag selection (the overlay disappears immediately after confirming, no "application not
responding", save + clipboard), notifications, clipboard, D-Bus triggering, settings window,
language packs and the tray. Each plugin's `CMakeLists.txt` selects its platform implementation:
`screen_capture` (Windows GDI / Linux Wayland portal + PipeWire / Linux X11 `XShmGetImage` first
with `XGetImage` fallback and XFixes cursor compositing), `region_selector` (Windows overlay /
Wayland portal snapshot + drag selection / X11 GLFW borderless overlay + XComposite background
snapshot), `clipboard` (Windows CF_DIB / Linux X11 selection), `notify` (Windows Shell balloons /
Linux libnotify) and `tray` (Windows Win32 tray / Linux StatusNotifierItem + `com.canonical.dbusmenu`);
`capture_pipeline` (the screenshot pipeline plugin added in 0.2.0) uses only `plugin_api.h` +
`shot_plugin_helpers.h` + the standard library, so one implementation serves all platforms.
`long_capture` (Win32 foreground window + HUD; full interaction verified on real hardware: pick
window → scroll → HUD → save) builds on Windows only; `session_control` is Linux-only, with D-Bus
triggering verified on real hardware on Ubuntu 24 / 26. **`hotkey` is the exception**: Windows
compiles the `RegisterHotKey` implementation and Linux compiles the X11 `XGrabKey` implementation
(verified on real hardware on Ubuntu 24.04); with no `Display` (pure Wayland) it downgrades at run
time to still contributing/reading `hotkey_list` and exposing the dynamic config items but
registering no global hotkeys, warning users to use `session_control`; macOS and other platforms
compile `hotkey_window_stub.cpp`. Also cross-platform buildable: `settings_ui` (GLFW), `image_saver`,
`example_processor`, `opencv_provider`, `translator`.

**Still unverified**: X11 multi-monitor / multi X screen / negative origin; Wayland hover-to-pick
window (not allowed by the protocol, a platform limitation); macOS entirely (the historical CI run
configured/built macOS, the latest visible run stopped at configure on the vcpkg baseline, and
there is still no real-hardware run).

**The complete capability matrix (Windows / Wayland / X11 / macOS, one status per cell, with
reasons and porting gaps) is [`document/PLATFORMS.md`](document/PLATFORMS.md); this section keeps
only build/verification conclusions — do not read it as "supported everywhere".**

| Platform | Status |
| --- | --- |
| Windows (MSVC x64) | ✅ primary development and verification platform (incl. mixed-DPI dual screen, plugin enable/disable, capture/save/notify/clipboard/hotkey/region selection); the e2e/smoke suite green this round; this round additionally confirmed region-selection snapping to windows / taskbar / screen corners with correct captured-window size, the full long-capture interaction (pick window → scroll → HUD → save), notification click behaviour and the short app name, and loading of the official zh-TW language pack; 0.2.0 moves capture orchestration into the `plugins/capture_pipeline` plugin and replaces the CLI with generic `--publish` + plugin aliases; long capture ships but is disabled by default in the plugin list (experimental) |
| Linux (WSL2 Ubuntu 24.04.5 LTS / GCC 13.3.0 / x86_64 / vcpkg `x64-linux`) | ✅ compiles (build environment): configure + build pass (0 warnings), the default `SHOT_ENABLE_OPENCV=OFF` build produces `PlugFoundry` and 12 `.so` files (`capture_pipeline` / `clipboard` / `hotkey` (with its X11 branch) / `image_saver` / `notify` / `region_selector` / `screen_capture` / `script_host` / `session_control` / `settings_ui` / `translator` / `tray`; Windows-only `long_capture` / `auto_update` and default-skipped `example_processor` / `opencv_provider` are not built; explicit `-DSHOT_ENABLE_OPENCV=ON` with system OpenCV yields 14); `--help` exits 0; real-hardware verification is covered by the next two rows (this round notify/settings_ui changes compiled on Linux only, not re-tested on real hardware). `SHOT_ENABLE_OPENCV=OFF` also passes; see the glibc ceiling above |
| Linux (Wayland, default target) | ✅ verified (Ubuntu 26 real hardware, single monitor): portal ScreenCast full-screen capture (incl. the system permission dialog); the portal-snapshot + drag-selection plan B (the overlay disappears immediately after confirming, no "application not responding", save + clipboard; polls `glfwPollEvents` after hiding, encodes on a worker thread); the `session_control` D-Bus trigger; the X11-selection clipboard (through XWayland); libnotify notifications; the settings window (tabs / plugin page / enum i18n); language-pack switching; the tray (SNI + dbusmenu, top-bar icon/menu work). Remaining: hover-to-pick-window is a protocol limitation (not provided), multi-monitor / HiDPI stitching is not implemented. See [`document/PLATFORMS.md`](document/PLATFORMS.md) §3.1 |
| Linux (X11, second priority) | ✅ verified (Ubuntu 24.04 real hardware, single monitor / single X screen): full-screen capture (Ctrl+Alt+S / D-Bus); `XGrabKey` hotkeys (Ctrl+Alt+A / Ctrl+Alt+S / Ctrl+Alt+O); the selection overlay (XComposite background snapshot, no more grey mask, overlay above the top bar/dock, hover-to-pick-window, top bar/dock and screen-corner snapping = full screen, click-to-capture-window, drag selection, Esc to cancel, save + clipboard after confirming); libnotify notifications (title/body, correct app name, click to open); clipboard; settings window; language packs; D-Bus triggering; the tray (top-bar icon/menu). Remaining: multi-monitor / multi X screen / negative origin unverified. See [`document/PLATFORMS.md`](document/PLATFORMS.md) §3.2 |
| macOS | **not built and not verified on real hardware**: the historical 2026-11-14 CI run configured/built macOS; the latest visible run stopped before the build on the vcpkg baseline (fix pending re-run), and there is still only a code audit (`base.cpp`'s `_NSGetExecutablePath` / empty-string UB / HOME fallback); no real build or run result |
| GitHub Actions | 🟡 matrix configured; the historical 2026-11-14 run passed all three jobs, while the latest visible run passed Windows and failed Linux / macOS at configure on the vcpkg baseline (fix committed, re-run pending — check the latest Actions run); CI only runs the `--help` smoke, not real platform usability. See [`document/PLATFORMS.md`](document/PLATFORMS.md) §4 |

The Linux results above come from one binary; X11 and Wayland differ greatly at runtime
(Wayland disallows global screen capture, global hotkeys and global overlays) — see the two
columns in the matrix.

Linux host-side system dependencies (verified on Ubuntu 24.04): `build-essential ninja-build
pkg-config`, `autoconf autoconf-archive automake libtool libltdl-dev`, `bison flex gperf`,
`gettext autopoint python3-venv`, `nasm yasm`, `curl zip unzip`,
`libgl1-mesa-dev libglu1-mesa-dev libegl1-mesa-dev`, X11/wayland development libraries
(`libx11-dev libxext-dev libxfixes-dev libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev
libxkbcommon-dev libwayland-dev`), `libselinux1-dev libpam0g-dev`. On Linux,
`nativefiledialog-extended` uses vcpkg's `NFD_PORTAL=ON` and does **not** need system
GTK3/dbus development packages.

Per-capability system dependencies (`session_control` and the Linux tray need
`libglib2.0-dev`; Wayland capture and selection need `libportal-dev` +
`libpipewire-0.3-dev` + `libspa-0.2-dev`; Linux notifications need `libnotify-dev`; X11 capture
needs `libx11-dev` + `libxext-dev` + `libxfixes-dev` + `libxrandr-dev`, while X11
hotkeys/selection/clipboard need `libx11-dev`), together with what is already installed, are
listed in [`document/PLATFORMS.md`](document/PLATFORMS.md) §4.1. The local WSL install has all
of these and the Linux build passes; the CI apt step also includes them (see the apt section of the
current workflow for the X11 group; the earlier round is `fc2d69e`). In the latest visible run the
Windows job passed, while Linux / macOS failed at configure on the vcpkg baseline; the baseline is
fixed in the repo but no re-run has been observed yet — check the latest Actions run for current status.

## License

PlugFoundry is released under the [Apache License 2.0](LICENSE),
Copyright 2026 PlugFoundry contributors.

Third-party components and their licenses are listed in [NOTICE](NOTICE); the release package
also ships their full texts under `THIRD_PARTY_LICENSES/`.

## Contributing

- Build, verification, machine setup and known traps: [AGENTS.md](AGENTS.md)
- Code style and engineering conventions: [STYLE.md](STYLE.md)
- Plugin contract and design documents: [document/](document/)
- Questions and bug reports: [Issues](https://github.com/explorer-exe-bilibili/PlugFoundry/issues)
- Changelog: [CHANGELOG.md](CHANGELOG.md)
