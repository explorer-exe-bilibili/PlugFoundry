# ============================================================================
#  capture_gdi —— 屏幕采集示例（仅 Windows）：GDI 虚拟桌面抓屏。
#
#  实现 shot.screen_capture 的两段式能力：
#    · describe 报告虚拟桌面尺寸/原点/像素格式；
#    · capture 把屏幕像素按 stride 写进宿主分配的 BGRA8 缓冲。
#  GDI 细节（GetDC/BitBlt/GetDIBits）、线程 DPI 上下文提升与资源释放都在
#  src/gdi_capture.cpp；本文件只负责构建。
#
#  平台：仅 Windows。非 Windows 构建时按仓库插件的跳过模式处理（打印提示并
#  return，不产生产物），与 plugins/screen_capture 的 macOS 分支同一套写法。
#
#  离线 SDK 独立构建（不需要 vcpkg、不需要宿主源码）：
#    cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
#          -DSHOT_SDK_ROOT=<SDK 根目录>
#    cmake --build build
#  产物：build/bin/plugins/capture_gdi.dll。
# ============================================================================
cmake_minimum_required(VERSION 3.20)
project(capture_gdi LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# 单配置生成器（Ninja / Makefiles）没给构建类型时默认 Release；SDK 只承诺
# Release / Debug 两种配置，不要用 RelWithDebInfo 混搭。
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "构建类型（Release / Debug）" FORCE)
endif()

# ---- 平台守卫：GDI 只在 Windows 上存在 ----
# 被宿主根工程 add_subdirectory 时用 PARENT_SCOPE 告诉根工程"这个插件被跳过了"；
# 独立构建时只打印提示并结束 configure（exit 0，不产生产物）。
if(NOT WIN32)
    if(NOT CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
        set(SHOT_PLUGIN_SKIPPED TRUE PARENT_SCOPE)
    endif()
    message(STATUS "capture_gdi：示例依赖 Windows GDI，当前平台跳过")
    return()
endif()

# ---- 定位 SDK 根 ----------------------------------------------------------
set(SHOT_SDK_ROOT "${SHOT_SDK_ROOT}" CACHE PATH "Plugin-shot 离线 SDK 根目录")
if(NOT SHOT_SDK_ROOT AND DEFINED ENV{SHOT_SDK_ROOT})
    set(SHOT_SDK_ROOT "$ENV{SHOT_SDK_ROOT}" CACHE PATH "Plugin-shot 离线 SDK 根目录" FORCE)
endif()
if(NOT SHOT_SDK_ROOT)
    get_filename_component(_shot_candidate "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
    if(EXISTS "${_shot_candidate}/manifest.json")
        set(SHOT_SDK_ROOT "${_shot_candidate}" CACHE PATH "Plugin-shot 离线 SDK 根目录" FORCE)
    endif()
endif()
if(NOT SHOT_SDK_ROOT)
    message(FATAL_ERROR
        "找不到 ShotPlugin SDK。请加 -DSHOT_SDK_ROOT=<解压后的 SDK 目录>，"
        "或设置环境变量 SHOT_SDK_ROOT。SDK 根目录里应有 manifest.json 和 cmake/ShotPlugin.cmake。")
endif()
get_filename_component(SHOT_SDK_ROOT "${SHOT_SDK_ROOT}" ABSOLUTE)
if(NOT EXISTS "${SHOT_SDK_ROOT}/manifest.json" OR
   NOT EXISTS "${SHOT_SDK_ROOT}/cmake/ShotPlugin.cmake")
    message(FATAL_ERROR "SHOT_SDK_ROOT=${SHOT_SDK_ROOT} 不像 SDK 根目录（缺 manifest.json 或 cmake/ShotPlugin.cmake）")
endif()

list(APPEND CMAKE_MODULE_PATH "${SHOT_SDK_ROOT}/cmake")
include(ShotPlugin)
# SDK 模式由 ShotPlugin.cmake 按 <SDK>/manifest.json 自动判定：它负责补第三方头
# （nlohmann / stb）与可选 OpenCV 叠加包的路径，所以本文件不需要写任何第三方依赖。
if(NOT SHOT_SDK_MODE)
    message(FATAL_ERROR "ShotPlugin 没有进入 SDK 模式（manifest.json 判定失败），请检查 SHOT_SDK_ROOT")
endif()

shot_add_plugin(capture_gdi
    METADATA        metadata.json
    SOURCES         src/plugin_entry.cpp
                    src/gdi_capture.cpp
    INCLUDE_DIRS    include
    LINK_LIBRARIES  gdi32 user32
)

# 示例按仓库习惯开 /W4（不加 /WX：Windows SDK 头在不同 MSVC 小版本上偶有警告）。
if(MSVC)
    target_compile_options(capture_gdi PRIVATE /W4)
endif()
