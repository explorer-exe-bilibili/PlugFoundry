# ============================================================================
#  opencv_provider —— "环境提供者"插件工程
#
#  它不提供任何宿主可调用的能力（模块表里 query_interface 直接是 nullptr），
#  作用是演示"合法但零能力的插件包"，以及插件工程怎么链接 OpenCV。
#
#  静态混合布局（宿主与普通插件全静态、只有 OpenCV 是动态库）：
#    · 本插件链接的是【独立动态 vcpkg 树】里的 OpenCV 导入库
#      （<build>/vcpkg-opencv/x64-windows，triplet x64-windows，/MD）；
#      根 CMake 在配置期把 OpenCV_DIR / CMAKE_PREFIX_PATH 指向那棵树，
#      插件工程自己不需要知道路径。
#    · 产物输出到包目录 plugins/opencv_provider/：opencv_provider.dll 旁边有
#      runtime/（根 CMake 的 POST_BUILD 把 OpenCV + 编解码依赖 DLL 拷进来，
#      Debug 用 *d.dll 变体）。宿主加载时把 runtime/ 加进 DLL 搜索路径，
#      见 include/host/dllHandler.h 与 src/host/PluginManager.cpp。
#    · 插件根目录（bin/plugins/）不放任何 OpenCV 运行库，避免在插件目录/宿主
#      exe 旁边造出第二份 OpenCV。
#
#  构建方式一（宿主仓库内）：根 CMakeLists 自动 add_subdirectory，无需额外操作。
#  构建方式二（离线 SDK，独立构建）：
#    cmake -S . -B build -DCMAKE_MODULE_PATH=<SDK>/cmake
# ============================================================================

set(SHOT_PLUGIN_NAME opencv_provider)

# SHOT_ENABLE_OPENCV=OFF 时跳过本插件（CI/无 OpenCV 机器裁剪用；默认 ON）。
if(DEFINED SHOT_ENABLE_OPENCV AND NOT SHOT_ENABLE_OPENCV)
    if(NOT CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
        set(SHOT_PLUGIN_SKIPPED TRUE PARENT_SCOPE)
    endif()
    message(STATUS "opencv_provider：SHOT_ENABLE_OPENCV=OFF，当前构建跳过")
    return()
endif()

# 独立构建时才自成一个 CMake 项目；被宿主 add_subdirectory 时不重复声明。
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    cmake_minimum_required(VERSION 3.20)
    project(${SHOT_PLUGIN_NAME} LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 23)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
    set(CMAKE_CXX_EXTENSIONS OFF)
endif()

# 宿主仓库内构建时下面的路径指向 <repo>/cmake；SDK 独立构建时把 <SDK>/cmake
# 加进 CMAKE_MODULE_PATH 即可（见上方说明）。
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_LIST_DIR}/../../cmake")

if(NOT COMMAND shot_add_plugin)
    include(ShotPlugin)
endif()

# 插件工程自己声明依赖，不去依赖宿主有没有 find_package 过 OpenCV。
# 找不到也要能编：那时本插件照样是合法的 lib_provider，只是报不出库版本。
# 根 CMake 在宿主仓库内构建时已经把 OpenCV_DIR 指向独立的动态安装树；
# 离线 SDK 构建时由 SDK 的 opencv/ 叠加包提供（见 ShotPlugin.cmake 的 SDK 模式）。
# nlohmann-json：i18n 语言表解析（header-only，根 vcpkg 清单里已有）。
find_package(nlohmann_json CONFIG REQUIRED)
find_package(OpenCV QUIET)
set(_opencv_include_dirs "")
set(_opencv_libs "")
if(OpenCV_FOUND)
    list(APPEND _opencv_include_dirs ${OpenCV_INCLUDE_DIRS})
    list(APPEND _opencv_libs ${OpenCV_LIBS})
endif()

# PACKAGE_SUBDIR：本插件是唯一需要"私有 runtime/"的插件，输出到
# plugins/opencv_provider/（宿主按包目录扫描并把 runtime/ 加进 DLL 搜索路径）。
shot_add_plugin(${SHOT_PLUGIN_NAME}
    METADATA       metadata.json
    SOURCES        src/plugin_entry.cpp
    PACKAGE_SUBDIR opencv_provider
    LINK_LIBRARIES
                 nlohmann_json::nlohmann_json
                 ${_opencv_libs}
)

if(_opencv_include_dirs)
    target_include_directories(${SHOT_PLUGIN_NAME} PRIVATE ${_opencv_include_dirs})
    target_compile_definitions(${SHOT_PLUGIN_NAME} PRIVATE OPENCV_PROVIDER_HAS_OPENCV=1)
endif()

# 静态混合布局：把独立的动态 OpenCV 树里的运行库布置到本插件的包目录 runtime/。
# SHOT_OPENCV_RUNTIME_BIN_DIR / ..._OTHER_BIN_DIR 由根 CMakeLists.txt §15.1 提供
# （含 Debug/Release 生成器表达式）；离线 SDK 独立构建时没有这两个变量，跳过
# （SDK 用户把 opencv/bin 里的 DLL 自己放到宿主 plugins/opencv_provider/runtime/）。
if(DEFINED SHOT_OPENCV_RUNTIME_BIN_DIR AND
   NOT "${SHOT_OPENCV_RUNTIME_BIN_DIR}" STREQUAL "")
    add_custom_command(TARGET ${SHOT_PLUGIN_NAME} POST_BUILD
        COMMAND ${CMAKE_COMMAND}
            "-DSOURCE_BIN_DIR=${SHOT_OPENCV_RUNTIME_BIN_DIR}"
            "-DOTHER_SOURCE_BIN_DIR=${SHOT_OPENCV_RUNTIME_OTHER_BIN_DIR}"
            "-DTARGET_RUNTIME_DIR=$<TARGET_FILE_DIR:${SHOT_PLUGIN_NAME}>/runtime"
            -P "${SHOT_CMAKE_DIR}/copy_opencv_runtime.cmake"
        COMMENT "布置 OpenCV 运行库 -> plugins/opencv_provider/runtime（按配置选 debug/release）"
        VERBATIM
    )
endif()
