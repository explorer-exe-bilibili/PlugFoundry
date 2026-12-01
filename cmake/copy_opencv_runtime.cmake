# ============================================================================
#  cmake/copy_opencv_runtime.cmake — 布置包目录插件的私有 OpenCV 运行库
#
#  静态混合布局里宿主与普通插件全静态，只有 OpenCV 是动态库。OpenCV 运行库不放
#  bin/ 根目录，而是放进包目录插件自己的 runtime/：
#      bin/plugins/opencv_provider/opencv_provider.dll
#      bin/plugins/opencv_provider/runtime/opencv_*.dll + 编解码依赖 *.dll
#  宿主加载该插件时把 runtime/ 加进 DLL 搜索路径（include/host/dllHandler.h），
#  插件根目录/宿主根目录都不会出现第二份 OpenCV。
#
#  用法（挂成 opencv_provider 的 POST_BUILD，脚本模式）：
#    cmake -DSOURCE_BIN_DIR=<本配置的 OpenCV 运行库目录> \
#          -DOTHER_SOURCE_BIN_DIR=<另一配置的运行库目录，release/debug> \
#          -DTARGET_RUNTIME_DIR=<plugins/opencv_provider/runtime> \
#          -P cmake/copy_opencv_runtime.cmake
#
#  规则：
#    · 只拷 *.dll，绝不拷 *.pdb（vcpkg 的 x64-windows bin 里带 pdb）。
#    · Debug / Release 变体由 SOURCE_BIN_DIR 决定（Debug 是 opencv_*4d.dll /
#      libpng16d.dll / tiffd.dll / zd.dll 那一套），OTHER_SOURCE_BIN_DIR 用来清掉
#      上一次另一种配置留下的 DLL，避免两套变体混放（混放会在加载时踩错 CRT）。
#    · 运行库目录必须存在：它由独立的动态 OpenCV vcpkg 安装树提供
#      （<build>/vcpkg-opencv/x64-windows），缺了根 CMake 会在配置期报安装命令。
# ============================================================================
cmake_minimum_required(VERSION 3.20)

foreach(_required SOURCE_BIN_DIR TARGET_RUNTIME_DIR)
    if(NOT DEFINED ${_required} OR "${${_required}}" STREQUAL "")
        message(FATAL_ERROR "copy_opencv_runtime: 缺少必需参数 -D${_required}=<path>")
    endif()
endforeach()

if(NOT IS_DIRECTORY "${SOURCE_BIN_DIR}")
    message(FATAL_ERROR "copy_opencv_runtime: OpenCV 运行库目录不存在: ${SOURCE_BIN_DIR}")
endif()

file(MAKE_DIRECTORY "${TARGET_RUNTIME_DIR}")

file(GLOB _source_dlls "${SOURCE_BIN_DIR}/*.dll")
if(NOT _source_dlls)
    message(FATAL_ERROR "copy_opencv_runtime: ${SOURCE_BIN_DIR} 下没有 *.dll")
endif()

# 1. 拷当前配置的 DLL。用 configure_file(COPYONLY) 而不是 file(COPY)：
#    file(COPY) 会把源文件权限 apply 到目标上，受限目录里会直接失败（历史坑）。
foreach(_src IN LISTS _source_dlls)
    get_filename_component(_name "${_src}" NAME)
    configure_file("${_src}" "${TARGET_RUNTIME_DIR}/${_name}" COPYONLY)
endforeach()

# 2. 反向清理：目标里有、当前配置源里没有、但另一配置源里有的 DLL = 上一次
#    另一种构建（Debug<->Release）的残留，删掉。
if(DEFINED OTHER_SOURCE_BIN_DIR AND NOT "${OTHER_SOURCE_BIN_DIR}" STREQUAL "" AND
   IS_DIRECTORY "${OTHER_SOURCE_BIN_DIR}")
    file(GLOB _target_dlls "${TARGET_RUNTIME_DIR}/*.dll")
    set(_stale_dlls "")
    foreach(_dst IN LISTS _target_dlls)
        get_filename_component(_name "${_dst}" NAME)
        if(EXISTS "${SOURCE_BIN_DIR}/${_name}")
            continue()
        endif()
        if(EXISTS "${OTHER_SOURCE_BIN_DIR}/${_name}")
            list(APPEND _stale_dlls "${_dst}")
        endif()
    endforeach()
    if(_stale_dlls)
        list(LENGTH _stale_dlls _stale_count)
        file(REMOVE ${_stale_dlls})
        message(STATUS "copy_opencv_runtime: 清掉另一变体（Debug/Release）DLL ${_stale_count} 个")
    endif()
endif()

# 3. 自检：runtime/ 只允许 DLL（不能混进 pdb/ilk/lib），且当前配置一个都不能少。
file(GLOB _target_entries "${TARGET_RUNTIME_DIR}/*")
set(_violations "")
foreach(_entry IN LISTS _target_entries)
    if(IS_DIRECTORY "${_entry}")
        continue()
    endif()
    get_filename_component(_ext "${_entry}" EXT)
    if(NOT _ext STREQUAL ".dll")
        list(APPEND _violations "${_entry}")
    endif()
endforeach()
if(_violations)
    message(FATAL_ERROR "copy_opencv_runtime: runtime 目录出现非 DLL 文件：${_violations}")
endif()

file(GLOB _target_dlls "${TARGET_RUNTIME_DIR}/*.dll")
list(LENGTH _source_dlls _source_count)
list(LENGTH _target_dlls _target_count)
if(_target_count LESS _source_count)
    message(FATAL_ERROR
        "copy_opencv_runtime: 拷贝后 DLL 数量不足"
        "（源 ${_source_count}，目标 ${_target_count}，目录 ${TARGET_RUNTIME_DIR}）")
endif()

message(STATUS "copy_opencv_runtime: ${_source_count} 个 OpenCV 运行库 DLL -> ${TARGET_RUNTIME_DIR}")
