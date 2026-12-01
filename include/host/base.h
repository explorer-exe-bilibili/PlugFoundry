#pragma once

#include <string>

/**
 * @brief 宿主核心基础设施：全局路径、配置、日志与插件实例包装。
 */
namespace core {
    /** @brief 可执行文件所在目录；末尾不带路径分隔符。 */
    extern std::string appPath;

    /**
     * @brief 用户数据目录；Windows 在 %LOCALAPPDATA% 下，Linux 在 ~ 下。
     *
     * 环境变量 `PLUGFOUNDRY_DATA_DIR` 非空时会覆盖默认位置（见 getDataPath），
     * 自检模式（`--test-plugin`）与便携模式都靠它把日志/配置/插件目录隔离出去。
     * 旧变量 `PLUGIN_SHOT_DATA_DIR` 只作兼容回退（新变量优先）。
     */
    extern std::string dataPath;

    /**
     * @brief 数据目录迁移/回退的提示文本；空串 = 无需提示。
     *
     * getDataPath() 在日志系统初始化之前执行，迁移过程中的 WARN/INFO 只能先攒在
     * 这里，由 main 在 Host::Logging::init() 之后按级别输出。
     */
    extern std::string dataPathNotice;

    /** @brief dataPathNotice 是否应按 WARN 级别输出（迁移失败回退旧目录时为 true）。 */
    extern bool dataPathNoticeIsWarning;

    /**
     * @brief 解析当前可执行文件路径并写入 appPath。
     *
     * Windows 用 GetModuleFileNameA，Linux 读 /proc/self/exe，
     * macOS 用 _NSGetExecutablePath + realpath；结果会去掉末尾的路径分隔符。
     * 解析失败时 appPath 保持空串（调用方需自行容忍）。
     */
    void getAppPath();

    /**
     * @brief 解析用户数据目录并写入 dataPath，必要时把旧品牌目录一次性迁移过来。
     *
     * 优先级：
     *   1. 环境变量 `PLUGFOUNDRY_DATA_DIR` 非空 → 直接用它的值（Windows / Linux 都生效）；
     *   2. 旧变量 `PLUGIN_SHOT_DATA_DIR` 非空 → 兼容回退（新变量优先）；
     *   3. Windows：%LOCALAPPDATA%\\PlugFoundry；POSIX：$HOME/.PlugFoundry。
     *      默认目录不存在而旧品牌的 plugin-shot 目录存在时，先整体改名、失败再逐项复制，
     *      迁移成功继续用新目录；失败则 WARN（经 dataPathNotice 交给 main）并回退读旧目录。
     *
     * 环境变量覆盖是给**隔离测试与便携模式**用的：宿主自检模式在调用本函数之前把它
     * 指向临时目录，日志、配置与 `plugfoundry-test` 的痕迹就都落在那里面，不碰用户
     * 真实数据。变量为空或未设置时使用默认位置。结果会去掉末尾的路径分隔符；
     * 不保证目录已存在。
     */
    void getDataPath();
}
