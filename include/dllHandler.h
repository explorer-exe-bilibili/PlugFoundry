#pragma once

#include <filesystem>
#include <string>
#include <system_error>
#include <vector>
#include <stdexcept>

#ifdef _WIN32
    #include <Windows.h>
    using LibHandle = HMODULE;
#else
    #include <dlfcn.h>
    using LibHandle = void*;
#endif

#ifdef _WIN32
namespace dll_handler_detail {

/**
 * @brief 窄路径转 UTF-16（Windows 的 W 版 API 只收宽字符）。
 *
 * 宿主内部路径来自 argv / std::filesystem::path::string()，是系统 ANSI 代码页的
 * 窄字符串（不是 UTF-8）。std::filesystem::path 的窄→宽转换用的正是系统代码页，
 * 所以这里用它；手写按 UTF-8 解码会在中文安装目录下把路径解成乱码（历史隐患）。
 *
 * @param[in] path 窄路径。
 * @return UTF-16 路径；空串返回空串。
 */
inline std::wstring toWidePath(const std::string& path) {
    if (path.empty()) {
        return {};
    }
    return std::filesystem::path(path).wstring();
}

/**
 * @brief 把路径转绝对（AddDllDirectory / LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR 都要求绝对路径）。
 * @param[in] path 相对或绝对路径。
 * @return 绝对路径；转换失败时原样返回。
 */
inline std::filesystem::path toAbsolute(const std::string& path) {
    std::error_code ec;
    const std::filesystem::path absolute = std::filesystem::absolute(path, ec);
    if (ec) {
        return std::filesystem::path(path);
    }
    return absolute;
}

}  // namespace dll_handler_detail
#endif

/**
 * @brief 动态库的 RAII 句柄：LoadLibrary / dlopen 封装。
 *
 * 构造即加载，析构即卸载；不可拷贝。
 *
 * 包目录插件（`plugins/<pkg>/<pkg>.dll` + `plugins/<pkg>/runtime/*.dll`）的依赖不在
 * 宿主 exe 旁边，Windows 默认搜索顺序找不到，所以构造函数支持一批"额外搜索目录"：
 * 加载前用 AddDllDirectory 把它们登记进进程的 user dirs，再用
 * LoadLibraryEx(LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS)
 * 加载，让插件自身的依赖优先从包内的 runtime/ 解析。搜索目录的 cookie 在句柄析构
 * （模块真正卸载）时移除，不污染后续加载。
 *
 * 不传额外搜索目录时（平铺插件）走原来的 LoadLibraryA，搜索顺序与旧版完全一致。
 */
class DllHandler {
    std::string m_path;
    LibHandle m_handle = nullptr;
#ifdef _WIN32
    std::vector<DLL_DIRECTORY_COOKIE> m_dirCookies;  /**< 构造时登记的额外搜索目录 */
#endif

    /** @brief 撤销构造时登记的额外搜索目录（重复调用是空操作）。 */
    void removeSearchDirs() noexcept {
#ifdef _WIN32
        for (const DLL_DIRECTORY_COOKIE cookie : m_dirCookies) {
            if (cookie != nullptr) {
                RemoveDllDirectory(cookie);
            }
        }
        m_dirCookies.clear();
#endif
    }

public:
    /**
     * @brief 加载一个动态库。
     * @param[in] path            库文件路径（本机窄编码；相对路径会被转成绝对路径）。
     * @param[in] extraSearchDirs 依赖的额外搜索目录（包目录插件的 runtime/）；
     *                            为空时按宿主 exe 目录 + 系统目录的默认顺序加载。
     * @note 加载失败时抛 std::runtime_error（消息里带路径），没有失败返回的分支。
     */
    DllHandler(const std::string& path, const std::vector<std::string>& extraSearchDirs = {})
        : m_path(path) {
#ifdef _WIN32
        if (!extraSearchDirs.empty()) {
            // AddDllDirectory 只接受绝对路径；调用方传的通常是相对 "./plugins/..."。
            const std::filesystem::path absolutePath = dll_handler_detail::toAbsolute(path);
            for (const std::string& dir : extraSearchDirs) {
                const std::wstring wideDir =
                    dll_handler_detail::toWidePath(dll_handler_detail::toAbsolute(dir).string());
                if (wideDir.empty()) {
                    continue;
                }
                const DLL_DIRECTORY_COOKIE cookie = AddDllDirectory(wideDir.c_str());
                if (cookie != nullptr) {
                    m_dirCookies.push_back(cookie);
                }
            }
            // DLL_LOAD_DIR = 插件 DLL 自己所在目录；DEFAULT_DIRS = exe 目录 + System32
            // + 上面 AddDllDirectory 登记的 user dirs。两者组合是"让 DLL 从包内找依赖"
            // 的标准写法（DLL_LOAD_DIR 要求同时给 DEFAULT_DIRS，且路径必须绝对）。
            m_handle = LoadLibraryExW(
                dll_handler_detail::toWidePath(absolutePath.string()).c_str(), nullptr,
                LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        } else {
            m_handle = LoadLibraryA(path.c_str());
        }
#else
        (void)extraSearchDirs;  // POSIX 依赖解析走 RPATH，没有等价的运行期搜索目录接口
        // TODO: POSIX 分支从未在 macOS/Linux 上验证；跑通后再删这行。
        m_handle = dlopen(path.c_str(), RTLD_LAZY);
#endif
        if (!m_handle) {
            removeSearchDirs();
            throw std::runtime_error("Failed to load DLL: " + path);
        }
    }

    /** @brief 卸载动态库并撤销额外搜索目录；句柄为空时是空操作。 */
    ~DllHandler() {
        if (m_handle) {
#ifdef _WIN32
            FreeLibrary(m_handle);
#else
            dlclose(m_handle);
#endif
            m_handle = nullptr;
        }
        removeSearchDirs();
    }
    /** @brief 禁止拷贝：句柄由唯一所有者持有。 */
    DllHandler(const DllHandler&) = delete;
    /** @brief 禁止赋值：句柄由唯一所有者持有。 */
    DllHandler& operator=(const DllHandler&) = delete;

    /**
     * @brief 取导出符号。
     *
     * 契约只有一个必需符号（shot_module_entry），"找不到"本身就是一种可处理的
     * 结果（这个 DLL 不是插件），所以不提供抛异常的版本。
     * @param[in] funcName 符号名，区分大小写。
     * @return 符号地址；找不到返回 nullptr，不抛异常。
     */
    void* tryGetFunction(const std::string& funcName) noexcept {
#ifdef _WIN32
        return reinterpret_cast<void*>(GetProcAddress(m_handle, funcName.c_str()));
#else
        return dlsym(m_handle, funcName.c_str());
#endif
    }
};
