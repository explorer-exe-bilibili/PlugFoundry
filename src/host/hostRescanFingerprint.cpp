#include "host/hostRescanFingerprint.h"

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

/**
 * @brief 取一个插件文件的指纹并写入结果表。
 *
 * stat 失败（文件正在被替换/删除）时什么都不做：下一轮重扫会重新看到它。
 * @param[in]  path 插件文件路径。
 * @param[out] out  路径 -> 指纹。
 */
void recordFingerprint(const std::filesystem::path& path,
                       std::map<std::string, Host::PluginFileFingerprint>& out) {
    std::error_code entryEc;
    if (!std::filesystem::is_regular_file(path, entryEc) || entryEc || !isPluginFile(path)) {
        return;
    }
    Host::PluginFileFingerprint fingerprint;
    fingerprint.size = std::filesystem::file_size(path, entryEc);
    if (entryEc) {
        return;
    }
    fingerprint.writeTime = std::filesystem::last_write_time(path, entryEc);
    if (entryEc) {
        return;
    }
    out.emplace(path.string(), fingerprint);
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
            // 平铺插件：plugins/<name>.dll
            recordFingerprint(iterator->path(), out);
        } else if (iterator->is_directory(entryEc) && !entryEc) {
            // 包目录插件：plugins/<pkg>/<name>.dll —— 只下探一层；包内 runtime/ 是
            // 私有动态依赖，里面的 DLL 不是插件，不再往里扫（见头文件说明）。
            std::error_code packageEc;
            std::filesystem::directory_iterator packageIt(iterator->path(), packageEc);
            if (!packageEc) {
                const std::filesystem::directory_iterator packageEnd;
                while (packageIt != packageEnd) {
                    std::error_code fileEc;
                    if (packageIt->is_regular_file(fileEc) && !fileEc) {
                        recordFingerprint(packageIt->path(), out);
                    }
                    packageIt.increment(ec);
                    if (ec) {
                        break;
                    }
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
