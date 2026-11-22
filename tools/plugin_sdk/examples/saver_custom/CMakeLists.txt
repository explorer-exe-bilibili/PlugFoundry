# ============================================================================
#  saver_custom —— 图像保存示例：自定义目录 / 文件名模板 / PNG。
#
#  实现 shot.image_saver + shot.configurable：
#    · save 有自己的目录与文件名模板（{yyyy} {MM} {dd} {HH} {mm} {ss}）；
#    · PNG 编码用 SDK 内置的 stb_image_write（third_party/include），不需要 vcpkg；
#    · 按 stride 逐行把 BGRA8 转成 RGBA，不假设像素连续。
#
#  注意：宿主内置的 image_saver（shot.image_saver）也会提供保存能力；要使用本
#  示例的保存策略，需要禁用内置保存插件（宿主按加载顺序取第一个可用 saver）。
#
#  离线 SDK 独立构建（不需要 vcpkg、不需要宿主源码）：
#    cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
#          -DSHOT_SDK_ROOT=<SDK 根目录>
#    cmake --build build
#  产物：build/bin/plugins/saver_custom.dll（Linux 为 .so）。
#
#  SDK 根目录的定位顺序：-DSHOT_SDK_ROOT > 环境变量 SHOT_SDK_ROOT > 工程留在
#  SDK 内时的 ../../manifest.json。显式传参最稳，脚本里建议一直传。
# ============================================================================
cmake_minimum_required(VERSION 3.20)
project(saver_custom LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# 单配置生成器（Ninja / Makefiles）没给构建类型时默认 Release；SDK 只承诺
# Release / Debug 两种配置，不要用 RelWithDebInfo 混搭。
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "构建类型（Release / Debug）" FORCE)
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

shot_add_plugin(saver_custom
    METADATA     metadata.json
    SOURCES      src/plugin_entry.cpp
                 src/custom_saver_plugin.cpp
    INCLUDE_DIRS include
)

# 示例按仓库习惯开 /W4（不加 /WX：stb 等第三方头在不同 MSVC 小版本上偶有警告）。
if(MSVC)
    target_compile_options(saver_custom PRIVATE /W4)
endif()
