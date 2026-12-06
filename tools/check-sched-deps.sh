#!/bin/sh
#
# libs/sched libc 依赖纪律机检（B1/T2）。
# 白名单单一来源 = 本脚本顶部变量；DEPS.md 必须同一提交内同步，违者机检红。
# 红线：白名单外 #include、裸 syscall/SYS_*、内联 asm、任何 pthread 锁原语、忙等让步。
# 红灯自检：CHECK_SCHED_DEPS_EXTRA=<目录> 追加扫描根（tests/run.sh 的红 fixture 用）。
#
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)

# ---- 允许的头文件（单一来源；DEPS.md 同步）----
# time.h / ucontext.h：R3-2 授权启用（docs/iter/r3-2.md §5——本迭代明文启用项：clock_nanosleep 有界退避 + ucontext；
# 二者自 B1 起即在本白名单内、状态列为"预留"，本迭代仅翻转为启用，红线正则（禁锁/禁忙等/禁裸 syscall）保持不变）。
ALLOWED_HEADERS="pthread.h semaphore.h stdatomic.h stddef.h stdint.h stdbool.h limits.h string.h errno.h time.h sys/mman.h sys/epoll.h ucontext.h"

# ---- 禁止符号（ERE）----
# syscall\( / SYS_  : 裸 syscall
# __asm__ / asm ... ( : 内联汇编
# pthread_(mutex|cond|rwlock|spin)_ : 锁原语（同步只许 C11 atomics + sem）
# sched_yield\(     : 忙等让步（自旋同罪）
FORBIDDEN='syscall[[:space:]]*\(|SYS_|__asm__|asm([[:space:]]+(volatile|__volatile__|goto|inline|const))*[[:space:]]*\(|pthread_(mutex|cond|rwlock|spin)_|sched_yield[[:space:]]*\('

fail=0
report() {
    printf 'check-sched-deps: %s\n' "$1" >&2
    fail=1
}

SRC_ROOT="$ROOT/libs/sched"
FILES=$(find "$SRC_ROOT" -type f \( -name '*.c' -o -name '*.h' \) -not -path '*/build/*' 2>/dev/null || true)
if [ -n "${CHECK_SCHED_DEPS_EXTRA:-}" ] && [ -d "$CHECK_SCHED_DEPS_EXTRA" ]; then
    EXTRA=$(find "$CHECK_SCHED_DEPS_EXTRA" -type f \( -name '*.c' -o -name '*.h' \) 2>/dev/null || true)
    [ -n "$EXTRA" ] && FILES="$FILES
$EXTRA"
fi

if [ -z "$FILES" ]; then
    echo "check-sched-deps: no candidate files, PASS"
    exit 0
fi

# 1) 白名单外 #include（尖括号）；引号包含必须落在 libs/sched 内。
for f in $FILES; do
    incs=$(grep -hE '^[[:space:]]*#[[:space:]]*include' "$f" 2>/dev/null | \
        sed -E 's/^[[:space:]]*#[[:space:]]*include[[:space:]]*([<"])([^>"]+)[>"].*/\1 \2/' || true)
    [ -n "$incs" ] || continue
    while read -r kind name; do
        [ -n "${name:-}" ] || continue
        if [ "$kind" = "<" ]; then
            case " $ALLOWED_HEADERS " in
                *" $name "*) ;;
                *) report "$f: 白名单外头文件 <$name>" ;;
            esac
        else
            [ -f "$SRC_ROOT/$name" ] || report "$f: 引号包含越界 \"$name\""
        fi
    done <<EOF_INCS
$incs
EOF_INCS
done

# 2) 禁止符号扫描（含注释——纪律红线以代码文本为准，注释出现禁词同样红，避免借注释夹带）。
hits=$(printf '%s\n' "$FILES" | LC_ALL=C xargs -r grep -Eni -- "$FORBIDDEN" 2>/dev/null | \
    grep -v 'check-sched-deps' || true)
if [ -n "$hits" ]; then
    # 必须用 here-doc 循环、不得写成 `printf | while` 管道：管道右侧在子 shell 运行，report 置的 fail=1 传不回本 shell，
    # 禁锁/禁忙等红线会"报而不红"（stderr 有命中、exit 仍为 0）。与上方第 1) 步的同款写法保持一致。
    while IFS= read -r line; do
        report "$line"
    done <<EOF_HITS
$hits
EOF_HITS
fi

if [ "$fail" -ne 0 ]; then
    echo "check-sched-deps: FAIL" >&2
    exit 1
fi
echo "check-sched-deps: PASS ($(printf '%s\n' "$FILES" | wc -l) files)"
