#!/usr/bin/env bash
#
# M0 测试入口：构建 clc、运行词法单测、运行 clc check 正/负例、凭证扫描。
# 全部通过时打印 "ALL TESTS PASSED"。
#
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

CC="${CC:-cc}"
CFLAGS="-std=c11 -pedantic -Wall -Wextra -Werror -O2 -g"

echo "== make -C compiler/clc =="
make -C compiler/clc CC="$CC"

echo "== build and run tests/lex_test =="
mkdir -p build
LEX_SRCS="$(find compiler/clc/src -name '*.c' ! -path '*/driver/*') $(find runtime -name '*.c')"
# shellcheck disable=SC2086
"$CC" $CFLAGS -Icompiler/clc/src -Iruntime -o build/lex_test tests/lex_test.c $LEX_SRCS
./build/lex_test

echo "== clc check examples/hello.cl (expect ok:) =="
out="$(./compiler/clc/build/clc check examples/hello.cl)" || {
    echo "FAIL: clc check examples/hello.cl exited nonzero" >&2
    exit 1
}
case "$out" in
    *ok:*) echo "$out" ;;
    *) echo "FAIL: expected 'ok:' in output, got: $out" >&2; exit 1 ;;
esac

echo "== clc check tests/cases/bad_comment.cl (expect E001) =="
err="$(./compiler/clc/build/clc check tests/cases/bad_comment.cl 2>&1 >/dev/null)" && status=0 || status=$?
if [ "$status" -ne 1 ]; then
    echo "FAIL: expected exit 1, got $status" >&2
    exit 1
fi
case "$err" in
    *E001*) echo "$err" ;;
    *) echo "FAIL: expected E001 on stderr, got: $err" >&2; exit 1 ;;
esac

echo "== clc check tests/cases/keyword_compat.cl (expect ok:) =="
out="$(./compiler/clc/build/clc check tests/cases/keyword_compat.cl)" || {
    echo "FAIL: clc check tests/cases/keyword_compat.cl exited nonzero" >&2
    exit 1
}
case "$out" in
    *ok:*) echo "$out" ;;
    *) echo "FAIL: expected 'ok:' in output, got: $out" >&2; exit 1 ;;
esac

echo "== clc check tests/cases/bad_escape.cl (expect E004) =="
err="$(./compiler/clc/build/clc check tests/cases/bad_escape.cl 2>&1 >/dev/null)" && status=0 || status=$?
if [ "$status" -ne 1 ]; then
    echo "FAIL: expected exit 1, got $status" >&2
    exit 1
fi
case "$err" in
    *E004*) echo "$err" ;;
    *) echo "FAIL: expected E004 on stderr, got: $err" >&2; exit 1 ;;
esac

echo "== libs/sched: dependency discipline machine check (expect green) =="
"$ROOT/tools/check-sched-deps.sh"

echo "== libs/sched: dependency machine check red fixture (expect red) =="
BADDIR="$(mktemp -d)"
printf '#include <sys/syscall.h>\nint bad_fixture(int x) { return syscall(999, x); }\n' > "$BADDIR/bad.h"
err="$(CHECK_SCHED_DEPS_EXTRA="$BADDIR" "$ROOT/tools/check-sched-deps.sh" 2>&1)" && status=0 || status=$?
rm -rf "$BADDIR"
if [ "$status" -eq 0 ]; then
    echo "FAIL: dependency checker accepted syscall fixture" >&2
    exit 1
fi
case "$err" in
    *syscall*) echo "$err" | head -n 1 ;;
    *) echo "FAIL: unexpected checker output: $err" >&2; exit 1 ;;
esac

# 同一机检的第二条红灯路径（禁止符号正则：锁原语 / 忙等让步）单独验：该路径历史上因 `| while` 子 shell 吞掉
# fail 标志而"报而不红"（stderr 有命中、exit 0），故两个 fixture 都必须以非零退出才算红。
for fixture in 'int bad_yield(void) { return sched_yield(); }|sched_yield' \
               'int bad_lock(void) { pthread_mutex_t m; return pthread_mutex_lock(&m); }|pthread_mutex_'; do
    BADDIR="$(mktemp -d)"
    printf '%s\n' "${fixture%%|*}" > "$BADDIR/bad.h"
    err="$(CHECK_SCHED_DEPS_EXTRA="$BADDIR" "$ROOT/tools/check-sched-deps.sh" 2>&1)" && status=0 || status=$?
    rm -rf "$BADDIR"
    if [ "$status" -eq 0 ]; then
        echo "FAIL: dependency checker accepted forbidden-symbol fixture: ${fixture%%|*}" >&2
        exit 1
    fi
    case "$err" in
        *"${fixture##*|}"*) echo "$err" | head -n 1 ;;
        *) echo "FAIL: unexpected checker output: $err" >&2; exit 1 ;;
    esac
done

echo "== libs/sched build =="
make -C libs/sched CC="$CC"

echo "== libs/sched unit tests (ASan+LSan) =="
"$CC" $CFLAGS -fsanitize=address -fsanitize=leak -Ilibs/sched \
    -o build/sched_test tests/sched_test.c build/libsched.a -lpthread
# timeout 120（秒）：起停/压测回归若挂死，以 124 显式红而非卡死 CI。
ASAN_OPTIONS=detect_leaks=1 timeout 120 ./build/sched_test

echo "== libs/sched runq multi-consumer / steal_half tests (ASan+LSan) =="
"$CC" $CFLAGS -fsanitize=address -fsanitize=leak -Ilibs/sched \
    -o build/sched_runq_test tests/sched_runq_test.c build/libsched.a -lpthread
# 同上 timeout 120：并发 pop / 偷取竞争若挂死（丢 G 导致消费者永不收工），以 124 显式红。
ASAN_OPTIONS=detect_leaks=1 timeout 120 ./build/sched_runq_test

echo "== libs/sched global queue (vyukov MPMC) + wake primitive tests (ASan+LSan) =="
"$CC" $CFLAGS -fsanitize=address -fsanitize=leak -Ilibs/sched \
    -o build/sched_globalq_test tests/sched_globalq_test.c build/libsched.a -lpthread
# timeout 120：MPMC 丢条目或唤醒丢失都会让消费者/M 永不收工，以 124 显式红而非卡死 CI。
ASAN_OPTIONS=detect_leaks=1 timeout 120 ./build/sched_globalq_test

echo "== libs/sched G lifecycle + spawn/join tests (ASan+LSan; ucontext via fiber annotations) =="
"$CC" $CFLAGS -fsanitize=address -fsanitize=leak -Ilibs/sched \
    -o build/sched_g_test tests/sched_g_test.c build/libsched.a -lpthread
# timeout 120：spawn 退避累计上限 ≈13 ms（远低于此）；join 丢 post / sem_wait 永久阻塞以 124 显式红而非卡死 CI。
# ASan × ucontext 采用方案 A（libs/sched/fiber_asan.h weak 注解），保 ASan 覆盖；取舍见 docs/iter/r3-2.md §7。
ASAN_OPTIONS=detect_leaks=1 timeout 120 ./build/sched_g_test

echo "== libs/sched T4/T5 runtime tests: findrunnable loop, switchto/yield, guard page, steal, shutdown drain (ASan+LSan) =="
# 测试 TU 跨 sched_g_yield 存活的 G 帧同样会迁移线程（G 在 M1 让出、M2 恢复），与 libs/sched/Makefile 对 gswitch.o
# 的处置一致：关闭栈保护（canary 每线程一份，跨线程返回必败）。库侧规则见 gswitch.h sched_g_yield 注释。
"$CC" $CFLAGS -fsanitize=address -fsanitize=leak -fno-stack-protector -Ilibs/sched \
    -o build/sched_rt_test tests/sched_rt_test.c build/libsched.a -lpthread
# timeout 120：丢唤醒（M 睡死）/ 丢 G（join 永阻）/ 关停排空不收尾都以 124 显式红而非卡死 CI。
# 守护页用例 fork 子进程撞 PROT_NONE 页，父进程 waitpid 断言 SIGSEGV；冒烟 1e3 G、排空 300 G（T7 再扩 1e5）。
ASAN_OPTIONS=detect_leaks=1 timeout 120 ./build/sched_rt_test

echo "== libs/sched T6 work-stealing stress: 4P concurrent spawn 2e4, checksum, steal>0, no starvation (ASan+LSan) =="
# 与 rt_test 同理关闭栈保护：stress G 跨 sched_g_yield 存活的帧会迁移线程（canary 每线程一份）。
"$CC" $CFLAGS -fsanitize=address -fsanitize=leak -fno-stack-protector -Ilibs/sched \
    -o build/sched_steal_test tests/sched_steal_test.c build/libsched.a -lpthread
# timeout 180：5 轮 × 2e4 G；偷取饿死（feeder 的本地 runq 永远偷不走）/ join 丢 post / 关停不排空都以 124 显式红。
ASAN_OPTIONS=detect_leaks=1 timeout 180 ./build/sched_steal_test

echo "== libs/sched T7 stress smoke: 1e5 G on 4P (mixed joinable/detached, yields, checksum) + spawn storm FULL+backoff retry (ASan+LSan) =="
# 与 rt_test 同理关闭栈保护：stress G 跨 sched_g_yield 存活的帧会迁移线程（canary 每线程一份）。
"$CC" $CFLAGS -fsanitize=address -fsanitize=leak -fno-stack-protector -Ilibs/sched \
    -o build/sched_stress_test tests/sched_stress_test.c build/libsched.a -lpthread
# timeout 300：实测 ASan+LSan 下 1e5 冒烟 + 8e3 风暴约 2 s；风暴段有意走 SCHED_ERR_FULL 有界退避（每次 ≤13 ms）。
# 丢唤醒（M 睡死）/ join 丢 post / FULL 重试不收敛 / 关停不排空都以 124 显式红而非卡死 CI。
ASAN_OPTIONS=detect_leaks=1 timeout 300 ./build/sched_stress_test

echo "== clbuild audit (tier passthrough: snapshot + sha256 + flag whitelist) =="
"$ROOT/tools/clbuild/clbuild.sh" --verbose audit

echo "== secrets scan =="
./tools/check-secrets.sh

echo "ALL TESTS PASSED"
