#include "hostRescanFingerprint.h"

#include <system_error>

namespace {

/**
 * @brief 按扩展名判断是不是插件包；与 PluginManager::loadPlugins 的扫描规则保持一致。
 *
 * 为什么只认扩展名而不尝试 LoadLibrary：热重扫必须能在监视线程上做（不能碰插件），
 * 而"这个文件是不是插件"只有加载期才真正确定；扩展名只是便宜的预筛。
 * @param[in] path 文件路径。
 * @return true = 看起来是插件包。
 */
bool isPluginFile(const std::filesystem::path& path) {
    const std::string extension = path.extension().string();
#ifdef _WIN32
    return extension == ".dll";
#else
    return extension == ".so" || extension == ".dylib";
#endif
}

}  // namespace

namespace Host {

bool scanPluginFiles(const std::string& dir, std::map<std::string, PluginFileFingerprint>& out) {
    out.clear();
    if (dir.empty()) {
        return false;
    }
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec) || ec) {
        return false;
    }
    // 迭代过程中目录可能被并发修改（用户正在拷文件），所有可能失败的调用都用
    // error_code 版本：读不到的文件跳过，不让一次扫描抛异常。
    std::filesystem::directory_iterator iterator(dir, ec);
    if (ec) {
        return false;
    }
    const std::filesystem::directory_iterator end;
    while (iterator != end) {
        std::error_code entryEc;
        if (iterator->is_regular_file(entryEc) && !entryEc) {
            const std::filesystem::path& path = iterator->path();
            if (isPluginFile(path)) {
                PluginFileFingerprint fingerprint;
                fingerprint.size = std::filesystem::file_size(path, entryEc);
                if (!entryEc) {
                    fingerprint.writeTime = std::filesystem::last_write_time(path, entryEc);
                }
                if (!entryEc) {
                    out.emplace(path.string(), fingerprint);
                }
            }
        }
        iterator.increment(ec);
        if (ec) {
            break;
        }
        entryEc.clear();
    }
    return true;
}

}  // namespace Host
