# opencv_provider —— 运行库提供者插件

一个**不提供算法、只把 OpenCV 带进进程**的插件包，演示三件事：

1. 能力 `shot.lib_provider`：插件用这个身份表明"我是运行库提供者"，宿主据此把它
   登记成 `PluginType::Lib`（宿主侧包装类 `LibProvider`），而不是一个坏掉的图像处理器。
2. 插件工程**自己声明依赖**：`find_package(OpenCV QUIET)` 写在插件自己的
   `CMakeLists.txt` 里，不依赖宿主有没有 `find_package` 过 OpenCV。找不到时也能编，
   只是报不出库版本（源码里用 `OPENCV_PROVIDER_HAS_OPENCV` 开关）。
3. 元数据里的 `provides`：`metadata.json` 写 `"provides": ["opencv"]`，
   别的包将来可以用 `"requires": ["opencv"]` 表达依赖。

## 静态混合布局下的特殊地位（唯一动态库提供者）

宿主与普通插件全部静态链接（主 vcpkg 树 `x64-windows-static-md`），**只有本插件带
动态库**，而且是自带"私有运行库目录"的**包目录插件**：

```
build/Windows/bin/plugins/
├── capture_pipeline.dll  等平铺插件（自身静态链接依赖，无运行时 DLL）
└── opencv_provider/
    ├── opencv_provider.dll      # 链接独立动态 OpenCV 树的导入库
    └── runtime/                 # 本插件私有的动态依赖（20 个 DLL）
        ├── opencv_core4.dll / opencv_imgcodecs4.dll / ...
        └── jpeg62.dll / libpng16.dll / tiff.dll / libwebp*.dll / z.dll ...
```

- OpenCV 来自**独立的动态 vcpkg 安装树**（`tools/opencv-dynamic/vcpkg.json`，
  triplet `x64-windows`），根 CMake 在配置期把 `OpenCV_DIR` / `CMAKE_PREFIX_PATH`
  指过去；主静态树里没有 opencv4。
- 本插件用 `shot_add_plugin(... PACKAGE_SUBDIR opencv_provider)` 输出到包目录；
  POST_BUILD 把动态树里当前配置的 OpenCV 运行库（Debug 是 `*4d.dll` 变体）
  拷进 `runtime/`，见 `cmake/copy_opencv_runtime.cmake`。
- 宿主加载包目录插件时先 `AddDllDirectory(<pkg>/runtime)`，再用
  `LoadLibraryEx(LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS)`
  加载，见 `include/host/dllHandler.h` / `src/host/PluginManager.cpp`。`runtime/` 的搜索路径
  只在这个模块加载期间有效（句柄析构时移除 cookie）。
- 其他插件（例如 `example_processor`）只在 metadata 里写 `"requires": ["opencv>=4.0.0"]`，
  **不链接任何 OpenCV 库**，靠宿主按依赖顺序先加载本插件来满足依赖。

## 目录

```
plugins/opencv_provider/
├── CMakeLists.txt        # shot_add_plugin(PACKAGE_SUBDIR) + 自己 find_package(OpenCV)
├── metadata.json         # provides: ["opencv"]；interfaces: ["shot.lib_provider"]
├── src/plugin_entry.cpp  # 模块表 + shot.lib_provider 能力
└── README.md
```

构建说明：根工程默认构建本插件；configure 时加 `-DSHOT_ENABLE_OPENCV=OFF` 会跳过它
（CI / 没有 OpenCV 的环境用这个开关；默认 `ON`）。Windows 推荐用静态混合 preset：

```bash
cmake --preset release               # Windows 默认即静态混合；首次配置会自动装两棵 vcpkg 树
bash tools/verify/build.sh
```

## 运行时行为

```
    [plugin] [OpenCVProvider] initialized, opencv 4.12.0
  + OpenCV Environment Provider
Successfully loaded module: ./plugins\opencv_provider\opencv_provider.dll (1 plugins, abi 2.1)
Loaded 1 lib provider plugins.
  ~ OpenCV Environment Provider 4.12.0
```

## 关键点

- `query_interface` 只回答 `"shot.lib_provider"`，其它 id 一律 `NULL`。
  宿主先问 `"shot.image_processor"` 拿不到，再问这个才拿到。
- 能力的返回值（库名、版本）都是插件内的静态字符串，有效期到 DLL 卸载，宿主只读不释放。
- **OpenCV 运行库只允许放在 `<pkg>/runtime/`，不要放到 `plugins/` 根目录或宿主 exe
  旁边**：前者会被 `copy_runtime_deps` 的布局自检判为违约，后者会让进程里出现两份
  OpenCV（类型/分配器全部割裂）。包目录的 runtime/ 是静态混合布局里唯一的动态库集合。
- 部署到别的宿主时：把 `opencv_provider/` 整个目录（含 `runtime/`）拷进宿主的
  `plugins/` 即可；只拷 DLL 不带 `runtime/`，加载会因为找不到 `opencv_core4.dll` 失败。
- 想真正把 OpenCV 的接口开放给别的插件，做法是**新增一个能力 id**
  （例如 `shot.opencv` + 一个 `ShotOpenCvV1` 结构体）并在 `query_interface` 里多回答一个分支：
  纯新增数据，不需要动 ABI 版本。
