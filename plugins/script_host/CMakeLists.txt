# ============================================================================
#  script_host —— 脚本插件宿主（Lua 解释器）
#
#  把 scripts/<id>/main.lua 当作"非 DLL 插件"加载：脚本通过宿主服务（事件总线、
#  列表、配置、日志）参与协作，processor 脚本提供 shot.image_processor 能力
#  （内部按 order 组成一条处理器链，对宿主只暴露一张表）。
#
#  依赖：vcpkg 的 lua（5.5，解释器）、nlohmann-json（列表/配置 JSON）、stb
#  （image ops 的 PNG/JPEG 解码与字体）。
#
#  构建方式一（宿主仓库内）：根 CMakeLists 用 file(GLOB plugins/*/CMakeLists.txt)
#  自动纳入本工程。
# ============================================================================

set(SHOT_PLUGIN_NAME script_host)

# 独立构建时才自成一个 CMake 项目；被宿主 add_subdirectory 时不重复声明。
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

find_package(Lua REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
# stb 是 header-only：vcpkg 的 FindStb.cmake 只提供头目录。
find_package(Stb REQUIRED)

shot_add_plugin(${SHOT_PLUGIN_NAME}
    METADATA     metadata.json
    SOURCES      src/plugin_entry.cpp
                 # S2（核心）：脚本管理 / Lua 运行时 / 宿主交互
                 src/script_host.cpp
                 src/script_host_lists.cpp
                 src/script_host_config.cpp
                 src/runtime_lua.cpp
                 src/runtime_lua_image.cpp
                 src/script_metadata.cpp
                 src/script_paths.cpp
                 src/script_io.cpp
                 # S3（图像/处理器）：ScriptImage 与 shot.image_processor 门面
                 src/script_image.cpp
                 src/image_ops.cpp
                 src/script_processor.cpp
    INCLUDE_DIRS include
    LINK_LIBRARIES
                 nlohmann_json::nlohmann_json
                 ${LUA_LIBRARIES}
)

target_include_directories(${SHOT_PLUGIN_NAME} PRIVATE ${LUA_INCLUDE_DIR} ${Stb_INCLUDE_DIR})

# Windows 平台 API：KnownFolder（数据/图片目录，shell32 + ole32 的 CoTaskMemFree）、
# WinHTTP（host.http.request）、GetModuleFileNameW（kernel32，默认已链）。
# POSIX 分支只用标准库 + dl（dladdr 由 libc 提供，不需要额外链接项）。
if(WIN32)
    target_link_libraries(${SHOT_PLUGIN_NAME} PRIVATE shell32 ole32 winhttp)
endif()

# Lua 的动态/静态链接要分开处理：
#   · 动态 triplet（x64-windows）：lua 是 DLL，只构建本插件（--target script_host）时
#     全量 copy_dlls 不会跑，宿主 bin/ 里可能还没有 lua.dll，--test-plugin 加载插件会
#     失败。这里在链接后兜底拷一份到宿主输出目录（全量构建时 copy_dlls 会覆盖同一
#     文件，无害）。
#   · 静态混合布局（x64-windows-static-md）：lua 是静态库，会被链进本插件；不能把
#     .lib 当 DLL 拷到宿主根目录（静态混合布局要求根目录零第三方 DLL）。所以先看
#     导入目标的类型，只有 SHARED_LIBRARY 才拷。
if(WIN32 AND TARGET unofficial::lua::lua AND DEFINED APP_OUTPUT_DIR)
    get_target_property(_shot_lua_lib_type unofficial::lua::lua TYPE)
    if(_shot_lua_lib_type STREQUAL "SHARED_LIBRARY")
        add_custom_command(TARGET ${SHOT_PLUGIN_NAME} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "$<TARGET_FILE:unofficial::lua::lua>" "${APP_OUTPUT_DIR}/lua.dll"
            COMMENT "Copy lua.dll next to host executable"
        )
    endif()
endif()

if(MSVC)
    target_compile_options(${SHOT_PLUGIN_NAME} PRIVATE /W4)
endif()
