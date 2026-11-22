#!/usr/bin/env bash
# ============================================================================
#  fetch.sh —— 按需获取 Plugin-shot 离线 SDK 的示例工程（fetch.ps1 的 bash 版）
#
#  默认 -Source release：从 GitHub Release 下载 plugin-shot-sdk-<ver>-win64.zip，
#  解压出 examples/<name>；-Source repo：从 codeload 下载 main 分支 tar.gz，
#  只抽 <repo>/tools/plugin_sdk/examples/<name>/。
#
#  用法：
#    bash fetch.sh -Name action_archive -Dest ./examples
#    bash fetch.sh -Name all -Dest ./examples -Source repo
#    bash fetch.sh -Name action_archive,processor_mosaic -Dest ./out -Version 0.2.0
#
#  选项：-Name <example|all> -Dest <dir> [-Version <sdk ver>] [-Source repo|release]
#        [-Repo owner/name] [-Ref main] [-Force]
#
#  离线时无法下载：直接复制本机已解压 SDK 的 examples/<name> 目录即可。
# ============================================================================
set -euo pipefail

SCRIPT_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)

NAME="all"
DEST="."
VERSION=""
SOURCE="release"
REPO="explorer-exe-bilibili/Plugin-shot"
REF="main"
FORCE=0

# 下载基址：默认官方 GitHub；测试/内网镜像可用环境变量覆盖（行为与线上一致）。
RELEASE_BASE="${PLUGIN_SHOT_FETCH_RELEASE_BASE:-https://github.com}"
CODELOAD_BASE="${PLUGIN_SHOT_FETCH_CODELOAD_BASE:-https://codeload.github.com}"
RELEASE_BASE="${RELEASE_BASE%/}"
CODELOAD_BASE="${CODELOAD_BASE%/}"

usage() {
    sed -n '2,20p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'
}

while [ $# -gt 0 ]; do
    case "$1" in
        -Name|--name|-n) NAME="${2:-}"; shift 2 ;;
        -Dest|--dest|-d) DEST="${2:-}"; shift 2 ;;
        -Version|--version|-v) VERSION="${2:-}"; shift 2 ;;
        -Source|--source|-s) SOURCE="${2:-}"; shift 2 ;;
        -Repo|--repo) REPO="${2:-}"; shift 2 ;;
        -Ref|--ref) REF="${2:-}"; shift 2 ;;
        -Force|--force) FORCE=1; shift ;;
        -Help|--help|-h) usage; exit 0 ;;
        *) echo "未知参数：$1（用 -h 看用法）" >&2; exit 2 ;;
    esac
done

case "$SOURCE" in
    release|repo) ;;
    *) echo "-Source 只支持 release 或 repo（当前：$SOURCE）" >&2; exit 2 ;;
esac

# ---------------------------------------------------------------------------
# 小工具
# ---------------------------------------------------------------------------

die() { echo "[fetch] 错误：$*" >&2; exit 1; }

resolve_version() {
    if [ -n "$VERSION" ]; then
        return
    fi
    local manifest="$SCRIPT_DIR/../manifest.json"
    if [ -f "$manifest" ]; then
        local found
        found=$(grep -o '"sdk_version"[[:space:]]*:[[:space:]]*"[^"]*"' "$manifest" 2>/dev/null |
                sed -E 's/.*"([^"]+)"$/\1/' | head -n 1 || true)
        if [ -n "$found" ]; then VERSION="$found"; return; fi
    fi
    local cmake="$SCRIPT_DIR/../../../CMakeLists.txt"
    if [ -f "$cmake" ]; then
        local found
        found=$(grep -oE 'VERSION[[:space:]]+[0-9]+\.[0-9]+\.[0-9]+' "$cmake" 2>/dev/null |
                head -n 1 | awk '{print $2}' || true)
        if [ -n "$found" ]; then VERSION="$found"; return; fi
    fi
    VERSION="0.2.0"
}

example_names() {
    local dir
    for dir in "$SCRIPT_DIR"/*/; do
        [ -f "${dir}metadata.json" ] && basename "$dir"
    done | sort
}

resolve_targets() {
    local all
    all=$(example_names)
    [ -n "$all" ] || die "示例目录 $SCRIPT_DIR 里没有可用的示例（缺 metadata.json）"
    if [ "$(printf '%s' "$NAME" | tr '[:upper:]' '[:lower:]')" = "all" ]; then
        printf '%s\n' $all
        return
    fi
    local part
    local target
    local -a out=()
    IFS=',' read -r -a parts <<< "$NAME"
    for part in "${parts[@]}"; do
        target=$(printf '%s' "$part" | sed -E 's/^[[:space:]]+//; s/[[:space:]]+$//')
        [ -n "$target" ] || continue
        if ! printf '%s\n' $all | grep -qx "$target"; then
            die "未知示例 '$target'；可用示例：$(echo $all | tr '\n' ' ')"
        fi
        out+=("$target")
    done
    [ ${#out[@]} -gt 0 ] || die "-Name 为空；可用示例：$(echo $all | tr '\n' ' ')"
    printf '%s\n' "${out[@]}"
}

download() {
    local url="$1" out="$2"
    if command -v curl >/dev/null 2>&1; then
        curl -fsSL "$url" -o "$out"
    elif command -v wget >/dev/null 2>&1; then
        wget -q "$url" -O "$out"
    else
        die "没有 curl/wget，无法下载 $url"
    fi
}

copy_example() {
    local src="$1" name="$2" dest="$3"
    local target="$dest/$name"
    if [ -e "$target" ]; then
        if [ -n "$(ls -A "$target" 2>/dev/null)" ] && [ "$FORCE" -ne 1 ]; then
            die "目标已存在且非空：$target（确认覆盖请加 -Force）"
        fi
        rm -rf "$target"
    fi
    mkdir -p "$dest"
    cp -R "$src" "$target"
    echo "  -> $target"
}

verify_sha256() {
    local file="$1" sha_file="$2"
    if [ ! -f "$sha_file" ]; then
        echo "[fetch] 警告：没有 .sha256 校验文件，跳过校验" >&2
        return
    fi
    if command -v sha256sum >/dev/null 2>&1; then
        local expected actual
        expected=$(grep -oE '[0-9a-fA-F]{64}' "$sha_file" | head -n 1 | tr '[:upper:]' '[:lower:]')
        actual=$(sha256sum "$file" | awk '{print $1}')
        [ "$expected" = "$actual" ] || die "sha256 校验失败：期望 $expected，实际 $actual"
        echo "  sha256 校验通过"
    else
        echo "[fetch] 警告：没有 sha256sum，跳过哈希校验" >&2
    fi
}

# 在解压目录里找 examples 根（含 index.json 或若干 metadata.json 的目录）。
find_examples_dir() {
    local root="$1"
    local found
    found=$(find "$root" -maxdepth 8 -type f -name index.json -path '*/examples/index.json' 2>/dev/null |
            head -n 1 || true)
    if [ -n "$found" ]; then dirname "$found"; return; fi
    found=$(find "$root" -maxdepth 8 -type f -name metadata.json -path '*/examples/*/metadata.json' 2>/dev/null |
            head -n 1 || true)
    if [ -n "$found" ]; then dirname "$(dirname "$found")"; fi
}

# ---------------------------------------------------------------------------
# 主流程
# ---------------------------------------------------------------------------

resolve_version
mapfile -t TARGETS < <(resolve_targets)

DEST_ABS="$DEST"
case "$DEST_ABS" in
    /*|[A-Za-z]:[\\/]*) : ;;
    *) DEST_ABS="$(pwd)/$DEST" ;;
esac
mkdir -p "$DEST_ABS"

echo "[fetch] 示例：${TARGETS[*]}"
echo "[fetch] 来源：$SOURCE（SDK 版本 $VERSION）"
echo "[fetch] 目标：$DEST_ABS"

TMP_ROOT=$(mktemp -d "${TMPDIR:-/tmp}/plugin-shot-examples-XXXXXX")
cleanup() { rm -rf "$TMP_ROOT"; }
trap cleanup EXIT

if [ "$SOURCE" = "release" ]; then
    ZIP_NAME="plugin-shot-sdk-$VERSION-win64.zip"
    BASE_URL="$RELEASE_BASE/$REPO/releases/download/v$VERSION/$ZIP_NAME"
    ZIP_PATH="$TMP_ROOT/$ZIP_NAME"
    SHA_PATH="$ZIP_PATH.sha256"
    echo "[fetch] 下载 $BASE_URL"
    if ! download "$BASE_URL" "$ZIP_PATH"; then
        die "无法下载 SDK 核心包。离线时不能用 -Source release；请改用 -Source repo，或直接复制本机 SDK 的 examples/<name>。"
    fi
    download "$BASE_URL.sha256" "$SHA_PATH" 2>/dev/null || echo "[fetch] 警告：.sha256 下载失败，跳过哈希校验" >&2
    verify_sha256 "$ZIP_PATH" "$SHA_PATH"

    EXTRACT_DIR="$TMP_ROOT/release"
    mkdir -p "$EXTRACT_DIR"
    echo "[fetch] 解压 $ZIP_NAME"
    if command -v unzip >/dev/null 2>&1; then
        unzip -q "$ZIP_PATH" -d "$EXTRACT_DIR"
    else
        tar -xf "$ZIP_PATH" -C "$EXTRACT_DIR"
    fi
    EXAMPLES_DIR=$(find_examples_dir "$EXTRACT_DIR" || true)
    if [ -z "$EXAMPLES_DIR" ]; then
        die "这个 release 资产里的 SDK 不含 examples/（$ZIP_NAME）。SDK $VERSION 的 release 可能早于示例库发布；请改用 -Source repo。"
    fi
    for example in "${TARGETS[@]}"; do
        [ -d "$EXAMPLES_DIR/$example" ] || die "release 里没有示例 '$example'（$EXAMPLES_DIR/$example）"
        copy_example "$EXAMPLES_DIR/$example" "$example" "$DEST_ABS"
    done
else
    TARBALL="$TMP_ROOT/repo.tar.gz"
    TAR_URL="$CODELOAD_BASE/$REPO/tar.gz/refs/heads/$REF"
    echo "[fetch] 下载 $TAR_URL"
    if ! download "$TAR_URL" "$TARBALL"; then
        die "无法下载仓库 tar.gz。离线时请直接复制本机 SDK 的 examples/<name>，或手动下载：$TAR_URL"
    fi

    EXTRACT_DIR="$TMP_ROOT/repo"
    mkdir -p "$EXTRACT_DIR"
    echo "[fetch] 用 tar 只抽取 tools/plugin_sdk/examples/<name>/"
    for example in "${TARGETS[@]}"; do
        # GNU tar 需要 --wildcards；bsdtar（Windows tar.exe）默认按模式匹配。
        tar -xzf "$TARBALL" -C "$EXTRACT_DIR" --wildcards \
            "*/tools/plugin_sdk/examples/$example/*" 2>/dev/null ||
            tar -xzf "$TARBALL" -C "$EXTRACT_DIR" \
            "*/tools/plugin_sdk/examples/$example/*" 2>/dev/null || true
    done

    EXAMPLES_DIR=$(find_examples_dir "$EXTRACT_DIR" || true)
    if [ -z "$EXAMPLES_DIR" ]; then
        echo "[fetch] tar 没能抽出示例目录，回退 zip 解压" >&2
        ZIP_PATH="$TMP_ROOT/repo.zip"
        ZIP_URL="$CODELOAD_BASE/$REPO/zip/refs/heads/$REF"
        echo "[fetch] 下载 $ZIP_URL"
        download "$ZIP_URL" "$ZIP_PATH" ||
            die "无法下载仓库 zip。离线时请直接复制本机 SDK 的 examples/<name>。"
        if command -v unzip >/dev/null 2>&1; then
            unzip -q "$ZIP_PATH" -d "$EXTRACT_DIR"
        else
            tar -xf "$ZIP_PATH" -C "$EXTRACT_DIR"
        fi
        EXAMPLES_DIR=$(find_examples_dir "$EXTRACT_DIR" || true)
    fi
    [ -n "$EXAMPLES_DIR" ] || die "仓库压缩包里没有 tools/plugin_sdk/examples/（检查 -Repo/-Ref：$REPO@$REF）"

    for example in "${TARGETS[@]}"; do
        [ -d "$EXAMPLES_DIR/$example" ] || die "仓库里没有示例 '$example'（$EXAMPLES_DIR/$example）"
        copy_example "$EXAMPLES_DIR/$example" "$example" "$DEST_ABS"
    done
fi

echo ""
echo "[fetch] 完成：${#TARGETS[@]} 个示例已复制到 $DEST_ABS"
for example in "${TARGETS[@]}"; do
    echo "  $example -> $DEST_ABS/$example"
done
echo "下一步：cmake -S <示例目录> -B <构建目录> -G Ninja -DCMAKE_BUILD_TYPE=Release -DSHOT_SDK_ROOT=<SDK 根>"
