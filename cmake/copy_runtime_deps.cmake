# ============================================================================
#  cmake/copy_runtime_deps.cmake — 构建期运行时依赖布局检查（由 copy_dlls 目标调用）
#
#  静态混合布局（宿主 + 普通插件全静态，只有 OpenCV 是动态库）下，本脚本不再
#  "把 vcpkg 运行库拷到 bin/"。目标布局是：
#    bin/           宿主 exe / 图标 / files/ / plugins/ —— 【零第三方 DLL】
#    bin/plugins/   只允许插件自身产物：平铺 *.dll 或包目录 <pkg>/（见下）
#    bin/plugins/opencv_provider/runtime/   OpenCV 及其编解码依赖 DLL（唯一的动态库，
#                   由 opencv_provider 的 POST_BUILD 单独布置，见
#                   cmake/copy_opencv_runtime.cmake）
#
#  本脚本负责自愈与自检：
#    1. 清掉 bin/ 根目录里历史遗留的第三方 DLL（旧动态布局的产物）。
#    2. 清掉 bin/ 与 plugins/ 里历史遗留的 *.pdb / *.ilk。
#    3. 插件目录里与 vcpkg 基础依赖同名的 DLL（applocal 泄漏）清走。
#    4. 断言最终布局：bin/ 根目录 *.dll 数量必须为 0；plugins/ 顶层只允许
#       DLL 与目录（包目录），不允许其它文件。
#
#  用法（脚本模式，不经过 configure）：
#    cmake -DAPP_OUTPUT_DIR=<宿主输出目录> \
#          -DPLUGINS_OUTPUT_DIR=<插件输出目录> \
#          [-DVCPKG_BIN_DIR=<主安装树 release bin>] \
#          [-DVCPKG_DEBUG_BIN_DIR=<主安装树 debug bin>] \
#          -P cmake/copy_runtime_deps.cmake
#
#  历史坑：旧写法 cmake -E remove -f "DIR/*.pdb" 的通配符无人展开（cmake -E 不做
#  glob 展开），导致 pdb 从未被删掉。本脚本一律 file(GLOB) + file(REMOVE)。
# ============================================================================
cmake_minimum_required(VERSION 3.20)

foreach(_required APP_OUTPUT_DIR PLUGINS_OUTPUT_DIR)
    if(NOT DEFINED ${_required} OR "${${_required}}" STREQUAL "")
        message(FATAL_ERROR "copy_runtime_deps: 缺少必需参数 -D${_required}=<path>")
    endif()
endforeach()

# ---------------------------------------------------------------------------
# 1. 目录创建放到构建期（configure 期做会把 $<CONFIG> 建成字面量目录）
# ---------------------------------------------------------------------------
file(MAKE_DIRECTORY "${APP_OUTPUT_DIR}" "${PLUGINS_OUTPUT_DIR}")

# ---------------------------------------------------------------------------
# 2. 自愈：bin/ 根目录不允许任何第三方 DLL —— 静态混合布局的硬约束。
#    这里删掉旧动态布局遗留的 DLL（vcpkg 运行库），并在后面的自检里断言为空。
# ---------------------------------------------------------------------------
file(GLOB _app_dlls "${APP_OUTPUT_DIR}/*.dll")
if(_app_dlls)
    list(LENGTH _app_dlls _app_dll_count)
    file(REMOVE ${_app_dlls})
    message(STATUS "copy_runtime_deps: 清掉 bin/ 根目录遗留 DLL ${_app_dll_count} 个（静态混合布局要求根目录零 DLL）")
endif()

# ---------------------------------------------------------------------------
# 3. 自愈：宿主输出目录里历史遗留的 *.pdb
# ---------------------------------------------------------------------------
file(GLOB _app_stale_pdb "${APP_OUTPUT_DIR}/*.pdb")
if(_app_stale_pdb)
    list(LENGTH _app_stale_pdb _app_stale_pdb_count)
    file(REMOVE ${_app_stale_pdb})
    message(STATUS "copy_runtime_deps: 清理宿主目录遗留 PDB ${_app_stale_pdb_count} 个")
endif()

# ---------------------------------------------------------------------------
# 4. 自愈：插件目录只许放插件自身产物
#    - *.pdb / *.ilk 一律删除
#    - 任何与 vcpkg release 或 debug 运行时 DLL 同名的 DLL 都是基础依赖（applocal
#      泄漏），必须清走：动态依赖只允许待在包目录的 runtime/ 里，且由包自己声明。
#    注意只扫 plugins/ 顶层，不递归进包目录（包内 runtime/ 是合法的）。
# ---------------------------------------------------------------------------
set(_dep_scan_dirs "")
foreach(_candidate "${VCPKG_BIN_DIR}" "${VCPKG_DEBUG_BIN_DIR}")
    if(_candidate AND IS_DIRECTORY "${_candidate}")
        list(APPEND _dep_scan_dirs "${_candidate}")
    endif()
endforeach()
list(LENGTH _dep_scan_dirs _dep_scan_count)
message(STATUS "copy_runtime_deps: 泄漏检测对照 ${_dep_scan_count} 个依赖目录")

set(_leaked "")
file(GLOB _plugin_pdb "${PLUGINS_OUTPUT_DIR}/*.pdb" "${PLUGINS_OUTPUT_DIR}/*.ilk")
list(APPEND _leaked ${_plugin_pdb})

file(GLOB _plugin_dlls "${PLUGINS_OUTPUT_DIR}/*.dll")
foreach(_plugin_dll IN LISTS _plugin_dlls)
    get_filename_component(_plugin_dll_name "${_plugin_dll}" NAME)
    foreach(_scan_dir IN LISTS _dep_scan_dirs)
        if(EXISTS "${_scan_dir}/${_plugin_dll_name}")
            list(APPEND _leaked "${_plugin_dll}")
            message(STATUS "copy_runtime_deps: 插件目录发现基础依赖 ${_plugin_dll_name}（对照 ${_scan_dir}）")
        endif()
    endforeach()
endforeach()

if(_leaked)
    list(REMOVE_DUPLICATES _leaked)
    list(LENGTH _leaked _leaked_count)
    file(REMOVE ${_leaked})
    message(STATUS "copy_runtime_deps: 从插件目录清走基础依赖/PDB ${_leaked_count} 个")
endif()

# ---------------------------------------------------------------------------
# 5. 自检：清理后仍然违约就直接报错，别让坏产物悄悄过关
# ---------------------------------------------------------------------------
set(_violations "")

file(GLOB _left_app_dlls "${APP_OUTPUT_DIR}/*.dll")
if(_left_app_dlls)
    list(APPEND _violations ${_left_app_dlls})
    message(STATUS "copy_runtime_deps: bin/ 根目录仍有 DLL（可能被运行中的宿主占用）：${_left_app_dlls}")
endif()

if(IS_DIRECTORY "${PLUGINS_OUTPUT_DIR}")
    file(GLOB _left_plugin_entries "${PLUGINS_OUTPUT_DIR}/*")
    foreach(_entry IN LISTS _left_plugin_entries)
        if(IS_DIRECTORY "${_entry}")
            continue()  # 包目录插件（plugins/<pkg>/）合法
        endif()
        get_filename_component(_ext "${_entry}" EXT)
        if(NOT _ext STREQUAL ".dll")
            list(APPEND _violations "${_entry}")
        endif()
    endforeach()
endif()

if(_violations)
    message(FATAL_ERROR "copy_runtime_deps: 布局违约（bin/ 根目录零 DLL、plugins/ 顶层只允许 DLL 与包目录）：${_violations}")
endif()

message(STATUS "copy_runtime_deps: 完成 —— bin/ 根目录零 DLL，plugins/ 仅插件自身产物")
