# ============================================================================
#  capture_pipeline —— 截图流水线插件（Generic；metadata.role = pipeline_host）
#
#  它提供 shot.image_pipeline（ABI 2.2，供长截图等已合成图像的入口同步提交整图），
#  宿主仍把它按普通插件加载，流水线本身由本插件自己的 worker 线程驱动。插件实例在
#  create 里订阅 capture.request、贡献托盘命令与 CLI 别名；worker 上用宿主 broker
#  （shot.host.capabilities）借到采集 / 处理 / 保存三个能力表并逐个调用——插件之间
#  不直接互调。普通请求与同步提交共用同一个 worker 与同一段公共末端。
#
#  只用标准库 + plugin_api + shot_plugin_helpers + nlohmann-json，Windows 与
#  Linux 都能编译（不含任何平台 API）。
#
#  构建方式一（宿主仓库内）：根 CMakeLists 用 file(GLOB plugins/*/CMakeLists.txt)
#  自动纳入本工程，shot_add_plugin() 与 SHOT_* 变量由宿主提供，无需额外操作。
#
#  构建方式二（离线 SDK，独立构建）：
#    cmake -S . -B build -DCMAKE_MODULE_PATH=<SDK>/cmake
#    模块默认取 <SDK>/cmake/../include 当契约头目录，产物落 build/bin/plugins。
# ============================================================================

set(SHOT_PLUGIN_NAME capture_pipeline)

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

# nlohmann-json：解析 capture.request 负载、拼 capture.done/failed 与 lists.add 负载、
# 生成插件自己的语言表（header-only，根 vcpkg 清单里已有）。
find_package(nlohmann_json CONFIG REQUIRED)

shot_add_plugin(${SHOT_PLUGIN_NAME}
    METADATA     metadata.json
    SOURCES      src/plugin_entry.cpp
                 src/capture_pipeline.cpp
                 src/pipeline_stages.cpp
                 src/pipeline_region.cpp
                 src/pipeline_i18n.cpp
                 src/pipeline_lists.cpp
                 src/capability_broker.cpp
    INCLUDE_DIRS include
    LINK_LIBRARIES
                 nlohmann_json::nlohmann_json
)

# 新插件要求 /W4 干净；不加 /WX，避免不同 MSVC 小版本的第三方头差异卡死构建。
if(MSVC)
    target_compile_options(${SHOT_PLUGIN_NAME} PRIVATE /W4)
endif()
