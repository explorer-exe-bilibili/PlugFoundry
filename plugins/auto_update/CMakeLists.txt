# ============================================================================
#  auto_update —— Windows 便携包自动更新插件（"shot.configurable"）
#
#  插件本身是一个只声明 shot.configurable 的 Generic 插件：
#    · 后台工作线程完成更新源查询、libcurl(schannel) 下载、SHA-256 校验与
#      miniz 严格 ZIP 解包；
#    · 状态/托盘/通知全部是数据驱动：update_status_list、tray_command_list、
#      cli_command_list、notify_type_list、i18n_source_list 与 notify.request；
#    · 安装由一个独立的控制台小工具 PlugFoundryUpdater.exe 完成，它只做文件
#      事务（等待父进程退出 → 备份 → 增量覆盖 → 失败回滚 → 可选重启），不联网、
#      不弹 UI。助手与宿主 exe 同目录发布（打包脚本把它列为必需项）。
#
#  平台：仅 Windows（cdylib 的 Win32 进程/文件 API 与 curl 依赖）。非 Windows 直接跳过整个
#  工程，保证 Linux 构建不受影响。构建方式：
#    · 宿主仓库内：根 CMakeLists 自动 GLOB 到 plugins/*/CMakeLists.txt；
#    · 独立构建：cmake -S plugins/auto_update -B build（需要 SDK 的 cmake 模块）。
# ============================================================================

set(SHOT_PLUGIN_NAME auto_update)

if(NOT WIN32)
    if(NOT CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
        set(SHOT_PLUGIN_SKIPPED TRUE PARENT_SCOPE)
    endif()
    message(STATUS "auto_update：仅 Windows（libcurl 与更新助手），当前平台跳过")
    return()
endif()

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.20)
    project(${SHOT_PLUGIN_NAME} LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 23)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
endif()

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_LIST_DIR}/../../cmake")

if(NOT COMMAND shot_add_plugin)
    include(ShotPlugin)
endif()

# 第三方依赖全部来自 vcpkg（根 vcpkg.json 声明 miniz / picosha2 / curl）：
#   · nlohmann-json：语言表/状态/API 响应/计划文件；
#   · miniz：ZIP 读取与 DEFLATE 解压（本插件只保留严格路径校验/布局适配层）；
#   · picosha2：header-only SHA-256；
#   · curl：HTTPS（Windows 默认 schannel，系统证书校验）、代理、Range 下载；
#     重定向由本插件逐跳解析 Location 后调用 curl，以便每跳都过 HTTPS 策略。
find_package(nlohmann_json CONFIG REQUIRED)
find_package(CURL CONFIG REQUIRED)
find_package(miniz CONFIG REQUIRED)
find_path(PICOSHA2_INCLUDE_DIR NAMES picosha2.h REQUIRED)

# 当前宿主版本：宿主构建时由根工程 project(VERSION) 注入，打包脚本与更新源目录
# 名称都按这个版本比较。独立构建时允许显式传入 -DPLUGFOUNDRY_HOST_VERSION=x.y.z。
if(NOT DEFINED PLUGFOUNDRY_HOST_VERSION OR PLUGFOUNDRY_HOST_VERSION STREQUAL "")
    if(DEFINED PROJECT_VERSION_STRING AND NOT PROJECT_VERSION_STRING STREQUAL "")
        set(PLUGFOUNDRY_HOST_VERSION "${PROJECT_VERSION_STRING}")
    elseif(DEFINED PROJECT_VERSION AND NOT PROJECT_VERSION STREQUAL "")
        set(PLUGFOUNDRY_HOST_VERSION "${PROJECT_VERSION}")
    else()
        set(PLUGFOUNDRY_HOST_VERSION "0.0.0")
    endif()
endif()

shot_add_plugin(${SHOT_PLUGIN_NAME}
    METADATA     metadata.json
    SOURCES      src/plugin_entry.cpp
                 src/auto_update_config.cpp
                 src/auto_update_plugin.cpp
                 src/update_lang.cpp
                 src/update_text.cpp
                 src/update_paths.cpp
                 src/update_version.cpp
                 src/update_zip.cpp
                 src/update_zip_paths.cpp
                 src/update_url.cpp
                 src/update_http.cpp
                 src/update_http_download.cpp
                 src/update_feed.cpp
                 src/update_feed_ops.cpp
                 src/update_downloader.cpp
                 src/update_status.cpp
                 src/update_state_store.cpp
                 src/update_publisher.cpp
                 src/update_engine.cpp
                 src/update_engine_check.cpp
                 src/update_engine_download.cpp
                 src/update_engine_install.cpp
                 src/update_helper.cpp
    INCLUDE_DIRS include
    LINK_LIBRARIES
                 nlohmann_json::nlohmann_json
                 CURL::libcurl
                 miniz::miniz
)

# 宿主版本宏：用带引号的字符串常量传入（MSVC /DPLUGFOUNDRY_VERSION="0.3.0"）。
target_compile_definitions(${SHOT_PLUGIN_NAME} PRIVATE
    PLUGFOUNDRY_VERSION="${PLUGFOUNDRY_HOST_VERSION}")
target_compile_definitions(${SHOT_PLUGIN_NAME} PRIVATE WIN32_LEAN_AND_MEAN)
target_include_directories(${SHOT_PLUGIN_NAME} PRIVATE ${PICOSHA2_INCLUDE_DIR})

if(MSVC)
    target_compile_options(${SHOT_PLUGIN_NAME} PRIVATE /W4)
endif()

# ---------------------------------------------------------------------------
#  PlugFoundryUpdater.exe —— 独立更新助手（在 bin 根目录，不是插件 DLL）
#
#  为什么单独编译成 exe 而不是放在插件里：安装时要覆盖 plugins/ 下正在加载的
#  DLL 与宿主自身，不能在被更新进程的地址空间里做；而且它必须能在新版插件 DLL
#  覆盖自己之前先从临时目录运行。它只依赖系统库 + nlohmann（header-only）。
#  输出目录与宿主 exe 相同，打包脚本把它当作必需文件打进便携包。
# ---------------------------------------------------------------------------
if(DEFINED SHOT_APP_OUTPUT_DIR AND NOT SHOT_APP_OUTPUT_DIR STREQUAL "")
    set(_auto_update_helper_out "${SHOT_APP_OUTPUT_DIR}")
else()
    set(_auto_update_helper_out "${CMAKE_BINARY_DIR}/bin")
endif()

add_executable(PlugFoundryUpdater
                 helper/updater_main.cpp
                 helper/updater_plan.cpp
                 helper/updater_app.cpp
                 helper/updater_files.cpp
    src/update_text.cpp
    src/update_paths.cpp
)
target_include_directories(PlugFoundryUpdater PRIVATE include)
target_link_libraries(PlugFoundryUpdater PRIVATE nlohmann_json::nlohmann_json)
target_compile_definitions(PlugFoundryUpdater PRIVATE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
)
set_target_properties(PlugFoundryUpdater PROPERTIES
    OUTPUT_NAME              "PlugFoundryUpdater"
    RUNTIME_OUTPUT_DIRECTORY "${_auto_update_helper_out}"
    PDB_OUTPUT_DIRECTORY     "${CMAKE_BINARY_DIR}/pdb/helper"
    MSVC_RUNTIME_LIBRARY     "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL"
)
if(MSVC)
    target_compile_options(PlugFoundryUpdater PRIVATE /utf-8 /W4)
endif()
