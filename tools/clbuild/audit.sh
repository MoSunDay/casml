#!/usr/bin/env bash
#
# clbuild audit —— tier 直通契约审计（plans/02 §1.1 / plans/04 §6.2）
#
# 三项检查，任一失败退出非零（CI 阻塞）：
#   ① 目标文件 sha256 一致：tier 直通产物与手工 cc -c 产物字节相同
#   ② flag 白名单：commands.txt 中命令名恒为 cc，flag 只允许 -std=c11 / -O2 / -c / -o <path>；
#      位置参数（源文件、-o 的值）只允许 build/audit/ 下的路径，不得出现 - 或 @ 开头的 token
#   ③ 编译命令快照 diff：build/audit/commands.txt 与 tools/clbuild/snapshot.baseline.txt 一致
#
# 用法：audit.sh [--verbose] [--update-baseline]
#   --verbose          回显每条实际执行的命令（前缀 [audit]；CI 必开）
#   --update-baseline  用本次 commands.txt 覆盖基线；仅本地维护用，CI 环境变量存在时拒绝
#
# 快照稳定性约定：
#   - 工作目录固定为 build/audit/{tier,manual}，每次运行清空重建，路径不随环境变化；
#   - 逻辑命令名恒写 "cc"（与实际 CC 无关），gcc/clang 矩阵下快照完全一致；
#   - 同名 fixture direct.c 分别拷入两目录，保证 .o 的 STT_FILE 一致。
#
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$ROOT"

CC="${CC:-cc}"
# 直通 flags 唯一定义点（02 §1.1 flags 同源）：tier 路径与手工路径必须共用同一组 flags。
TIER_FLAGS="-std=c11 -O2"

FIXTURE="tools/clbuild/fixtures/direct.c"
BASELINE="tools/clbuild/snapshot.baseline.txt"
AUDIT_DIR="build/audit"
TIER_DIR="$AUDIT_DIR/tier"
MANUAL_DIR="$AUDIT_DIR/manual"
COMMANDS="$AUDIT_DIR/commands.txt"
NAME="direct"   # fixture 去扩展名；两目录同名，保证 STT_FILE 一致

VERBOSE=0
UPDATE_BASELINE=0

usage() {
    cat >&2 <<'USAGE'
usage: clbuild audit [--verbose] [--update-baseline]

  --verbose          echo every executed cc command (prefixed [audit]); CI 必开
  --update-baseline  overwrite tools/clbuild/snapshot.baseline.txt
                     (local maintenance only; refused when the CI env var is set)
USAGE
}

parse_args() {
    while [ "$#" -gt 0 ]; do
        case "$1" in
            --verbose) VERBOSE=1 ;;
            --update-baseline) UPDATE_BASELINE=1 ;;
            -h | --help)
                usage
                exit 0
                ;;
            *)
                usage
                exit 2
                ;;
        esac
        shift
    done
}

# log：仅 --verbose 时回显到 stdout（前缀 [audit]）；恒返回 0。
log() {
    if [ "$VERBOSE" -eq 1 ]; then
        echo "[audit] $*"
    fi
}

# fail <标题> [附加行...]：打印失败信息到 stderr 并退出 1（CI 阻塞）。
fail() {
    echo "clbuild audit: FAIL ($1)" >&2
    shift
    for detail in "$@"; do
        echo "    $detail" >&2
    done
    exit 1
}

# prepare：清空并重建固定工作目录，把同一 fixture 以同名拷入 tier/ 与 manual/。
prepare() {
    rm -rf "$AUDIT_DIR"
    mkdir -p "$TIER_DIR" "$MANUAL_DIR"
    cp "$FIXTURE" "$TIER_DIR/$NAME.c"
    cp "$FIXTURE" "$MANUAL_DIR/$NAME.c"
    : > "$COMMANDS"
}

# run_cc <目录> <flags>：记录逻辑命令（命令名恒为 cc）并以 "$CC" 实际执行。
# 逻辑命令以相对 ROOT 的固定路径追加到 commands.txt；实际执行的编译器名来自 $CC。
run_cc() {
    dir="$1"
    flags="$2"
    src="$dir/$NAME.c"
    obj="$dir/$NAME.o"
    line="cc $flags -c $src -o $obj"
    printf '%s\n' "$line" >> "$COMMANDS"
    log "$line"
    # shellcheck disable=SC2086
    "$CC" $flags -c "$src" -o "$obj"
}

# ① check_sha256：两份 .o 的 sha256 必须一致，否则打印两者哈希并退出 1。
check_sha256() {
    tier_obj="$TIER_DIR/$NAME.o"
    manual_obj="$MANUAL_DIR/$NAME.o"
    tier_sum="$(sha256sum "$tier_obj" | cut -d ' ' -f1)"
    manual_sum="$(sha256sum "$manual_obj" | cut -d ' ' -f1)"
    log "sha256 $tier_sum  $tier_obj"
    log "sha256 $manual_sum  $manual_obj"
    if [ "$tier_sum" != "$manual_sum" ]; then
        fail "sha256: tier passthrough object differs from manual cc object" \
            "$tier_sum  $tier_obj" \
            "$manual_sum  $manual_obj"
    fi
}

# is_whitelisted_flag <token>：flag 白名单 = -std=c11 / -O2 / -c（-o 另行处理：后跟一个路径参数）。
is_whitelisted_flag() {
    case "$1" in
        -std=c11 | -O2 | -c) return 0 ;;
        *) return 1 ;;
    esac
}

# is_audit_path <token>：位置参数（源文件、-o 的值）只允许审计工作目录下的路径，
# 从而杜绝 -flag 或 @response-file 混进参数列表。
is_audit_path() {
    case "$1" in
        build/audit/*) return 0 ;;
        *) return 1 ;;
    esac
}

# ② check_flags：逐行逐 token 解析 commands.txt；命令名恒为 cc；-o 后跳过一个路径参数；
# 其余任一 token 不在白名单 → 打印违规 flag 与所在行并退出 1。
check_flags() {
    lineno=0
    while IFS= read -r line; do
        lineno=$((lineno + 1))
        read -r -a tokens <<< "$line" || true
        i=0
        while [ "$i" -lt "${#tokens[@]}" ]; do
            token="${tokens[$i]}"
            if [ "$i" -eq 0 ]; then
                if [ "$token" != "cc" ]; then
                    fail "flags: line $lineno: command name must be 'cc', got '$token'" "$line"
                fi
            else
                case "$token" in
                    -o)
                        i=$((i + 1))
                        if [ "$i" -ge "${#tokens[@]}" ] || ! is_audit_path "${tokens[$i]}"; then
                            fail "flags: line $lineno: -o must be followed by a path under build/audit/, got: $line" \
                                "offending token: '${tokens[$i]:-<none>}'"
                        fi
                        ;;
                    -* | @*)
                        if ! is_whitelisted_flag "$token"; then
                            fail "flags: line $lineno: non-whitelisted flag '$token'" "$line"
                        fi
                        ;;
                    *)
                        if ! is_audit_path "$token"; then
                            fail "flags: line $lineno: argument outside build/audit/: '$token'" "$line"
                        fi
                        ;;
                esac
            fi
            i=$((i + 1))
        done
    done < "$COMMANDS"
}

# ③ check_snapshot：commands.txt 与基线 diff 必须为空，否则打印 diff 并退出 1。
check_snapshot() {
    if [ ! -f "$BASELINE" ]; then
        fail "snapshot: baseline missing: $BASELINE" \
            "generate it locally: ./tools/clbuild/clbuild.sh audit --update-baseline"
    fi
    if ! diff -u "$BASELINE" "$COMMANDS"; then
        fail "snapshot: commands differ from baseline" \
            "if the change is intended, regenerate locally: ./tools/clbuild/clbuild.sh audit --update-baseline"
    fi
}

# update_baseline：用本次 commands.txt 覆盖基线。仅本地维护用；CI 环境变量存在时拒绝，
# 防止门禁在流水线里被静默改写（基线变更必须走评审）。
update_baseline() {
    if [ -n "${CI:-}" ]; then
        fail "snapshot: --update-baseline is refused in CI (CI is set); regenerate the baseline locally and commit it"
    fi
    cp "$COMMANDS" "$BASELINE"
    echo "clbuild audit: baseline updated ($BASELINE)"
}

main() {
    parse_args "$@"
    log "CC=$CC (logical command name in the snapshot is always 'cc')"
    prepare
    run_cc "$TIER_DIR" "$TIER_FLAGS"
    run_cc "$MANUAL_DIR" "$TIER_FLAGS"   # 手工路径：flags 与 tier 路径完全相同
    check_sha256
    check_flags
    if [ "$UPDATE_BASELINE" -eq 1 ]; then
        update_baseline
        return 0
    fi
    check_snapshot
    echo "clbuild audit: PASS (snapshot diff empty, sha256 match, flags whitelisted)"
}

main "$@"
