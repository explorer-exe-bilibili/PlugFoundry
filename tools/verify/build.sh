#!/usr/bin/env bash
# ---------------------------------------------------------------------------
#  加构建锁后执行一次 cmake --build。
#
#  为什么需要锁：多个终端 / 多个 agent 共用同一个 Ninja 目录时，并发构建会互相踩
#  （重复链接、*.ilk 争用、CMake regenerate 竞争）。锁目录 build/.build-lock 里写
#  持有者 PID：持有者被超时杀掉（trap 来不及执行）时，下一个等待者能识别并清理。
#
#  用法：tools/verify/build.sh [cmake --build 参数...]
#    例：tools/verify/build.sh                      # 全量
#        tools/verify/build.sh --target tray        # 只构建一个 target
#
#  注意：调用方要给足超时（全量构建通常 > 2 分钟），建议 10 分钟。
# ---------------------------------------------------------------------------
set -u
cd "$(dirname "$0")/../.." || exit 1
LOCK=build/.build-lock

cleanup() { rm -rf "$LOCK" 2>/dev/null; }

acquire() {
    local waited=0 pid=""
    while true; do
        if mkdir "$LOCK" 2>/dev/null; then
            echo "$$" > "$LOCK/pid"
            trap cleanup EXIT TERM INT
            return 0
        fi
        pid=""
        [ -f "$LOCK/pid" ] && pid=$(cat "$LOCK/pid" 2>/dev/null || true)
        if [ -n "$pid" ] && ! kill -0 "$pid" 2>/dev/null; then
            echo "[lock] 持有者 PID $pid 已退出，清理过期锁"
            rm -rf "$LOCK"
            continue
        fi
        if [ -z "$pid" ] && [ -n "$(find "$LOCK" -maxdepth 0 -mmin +3 2>/dev/null)" ]; then
            echo "[lock] 无 PID 且超过 3 分钟的旧锁目录，清理"
            rm -rf "$LOCK"
            continue
        fi
        waited=$((waited + 1))
        if [ "$waited" -ge 600 ]; then
            echo "[lock] 等待构建锁超过 10 分钟；先检查是否有卡死的构建进程" >&2
            return 1
        fi
        sleep 1
    done
}

acquire || exit 3

# ---------------------------------------------------------------------------
#  仓库根 → Windows 路径（build.bat 只认 D:\... 形式）
#
#  · WSL：pwd 是 /mnt/d/...，必须用 wslpath -w 转成 D:\...。用 sed 硬套会得到
#    \mnt\d\...（历史 bug：WSL 里构建必然失败）。
#  · MSYS / Git Bash：pwd 是 /d/...，用 sed 转成 D:/...，再统一换反斜杠。
#  · 其它环境没有 powershell.exe，直接报错，不静默跑错壳。
#
#  ROOT_WIN 只作为 PowerShell 单引号字面量使用（见 ps_quote），所以路径里的
#  空格、中文、单引号都由 ps_quote 处理，不在这里拼转义。
# ---------------------------------------------------------------------------
if grep -qi microsoft /proc/version 2>/dev/null || command -v wslpath >/dev/null 2>&1; then
    if ! command -v wslpath >/dev/null 2>&1; then
        echo "[build.sh] 检测到 WSL，但找不到 wslpath，无法把仓库路径转成 Windows 形式" >&2
        exit 1
    fi
    ROOT_WIN=$(wslpath -w "$PWD")
    case "$ROOT_WIN" in
        '\\'*)
            echo "[build.sh] 仓库位于 WSL 文件系统（$ROOT_WIN），UNC 路径下 cmd 无法 cd，" >&2
            echo "           请在 /mnt/<盘符>/ 下克隆仓库后再用本脚本构建。" >&2
            exit 1
            ;;
    esac
elif command -v powershell.exe >/dev/null 2>&1; then
    # MSYS/Git Bash：/d/src/... -> D:/src/... -> D:\src\...
    ROOT_WIN=$(pwd | sed -E 's#^/([A-Za-z])/#\1:/#; s#/#\\#g')
else
    echo "[build.sh] 找不到 powershell.exe：本脚本只支持 WSL / Git Bash / MSYS。" >&2
    exit 1
fi

# 把单个参数包成 PowerShell 单引号字符串（内部的 ' 双写转义）。
ps_quote() {
    local s=${1//\'/\'\'}
    printf "'%s'" "$s"
}

BUILD_BAT="$ROOT_WIN\\tools\\verify\\build.bat"
PS_ARGS=""
for arg in "$@"; do
    PS_ARGS="$PS_ARGS $(ps_quote "$arg")"
done

# 参数逐个透传（"$@" 语义），保留空格；构建锁已在上面持有，子进程退出后 trap 释放。
powershell.exe -NoProfile -Command "& $(ps_quote "$BUILD_BAT")${PS_ARGS} 2>&1 | Select-Object -Last 40; exit \$LASTEXITCODE"
