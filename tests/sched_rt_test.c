#define _POSIX_C_SOURCE 200809L

/*
 * libs/sched T4/T5 运行时单测（R3-2）。在 ASan+LSan 下运行（见 tests/run.sh）：
 *   - gstack：mmap/munmap 严格配对计数、句柄页对齐（guard 之上的可用区低地址）
 *   - guard page：fork 子进程内切入 G，写 stack_base[-1] ⇒ 以 SIGSEGV 终止（父进程 waitpid 断言）
 *   - switchto 往返（测试线程作伪 M）：G yield 两次后 DEAD；每次让出后 G 回本 P 队尾（G_RUNNABLE）；
 *     本地满 ⇒ 重入队落全局队列；契约错误路径（非 G 内 yield / 非 RUNNABLE 切入 / NULL 参）
 *   - M 状态机 + yield 顺序（nprocs=1）：M 空闲即 park；spawn 恰唤醒一次；K 个 G 各让出 N 轮，
 *     每轮按 FIFO 0..K-1 依次恢复（让出 = 回本 P 队尾）
 *   - 偷取可观测：feeder G 在 M 上把 K 个 G 入本地 runq 后阻塞，K 个 G 只能被其它 M 偷走执行；steal 计数 > 0
 *   - 1e3 冒烟（nprocs=4，joinable/detached 混合、各 yield 数轮）无死锁；关停后 G/栈配对归零
 *   - 关停排空：spawn 300 个会 yield 的 detached G 后立即 shutdown；返回时全部跑完、零残留
 * ASan × ucontext：方案 A（切入方 gswitch.c 内部已带 fiber 注解，测试只经 sched_switchto / 调度循环切入）。
 */
#include <assert.h>
#include <errno.h>
#include <semaphore.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "sched_internal.h"

static void nap_100us(void)
{
    const struct timespec ts = {0, 100000L};
    nanosleep(&ts, NULL);
}

/* 测试侧有界轮询：≤1 s 内等到 want；返回是否等到（调用方断言）。 */
static int wait_counter(const _Atomic unsigned *c, unsigned want)
{
    int t;

    for (t = 0; t < 10000 && atomic_load(c) != want; t++) {
        nap_100us();
    }
    return atomic_load(c) == want;
}

static int wait_parked(unsigned want)
{
    int t;

    for (t = 0; t < 10000 && sched_m_parked_count() != want; t++) {
        nap_100us();
    }
    return sched_m_parked_count() == want;
}

/* —— gstack：配对计数 + 页对齐 —— */

static void test_gstack_pairing(void)
{
    const unsigned m0 = gstack_mmap_count();
    const unsigned u0 = gstack_munmap_count();
    const unsigned l0 = gstack_live_count();
    void *s = gstack_map();

    assert(s != NULL && ((uintptr_t)s & (SCHED_PAGE_SIZE - 1u)) == 0u); /* usable 低地址页对齐 */
    assert(gstack_mmap_count() == m0 + 1u && gstack_live_count() == l0 + 1u);
    assert(gstack_unmap(s) == SCHED_OK);
    assert(gstack_munmap_count() == u0 + 1u && gstack_live_count() == l0);
    assert(gstack_unmap(NULL) == SCHED_ERR_INVAL);
}

/* —— 伪 M（测试线程）上的 switchto / yield 往返 —— */

static sched_m_t t_m; /* 伪 M：仅 cur_g / p 被运行时读写 */
static sched_p_t t_p; /* 测试线程私有 P：栈池 + 本地 runq */
static _Atomic unsigned g_resumes;

static void entry_yield_twice(void *ctx)
{
    (void)ctx;
    for (unsigned i = 0u; i < 2u; i++) {
        assert(sched_g_yield() == SCHED_OK);
        atomic_fetch_add(&g_resumes, 1u); /* 每次被恢复后计数 */
    }
}

static void entry_noop(void *ctx)
{
    (void)ctx;
}

static sched_g_t *new_ready_joinable(sched_g_entry entry)
{
    sched_g_t *g = NULL;

    assert(g_new(&t_p, entry, NULL, &g) == SCHED_OK);
    g->joinable = 1u; /* 独占期内填（尚未入队），与 sched_spawn 的次序一致 */
    g->state = G_RUNNABLE;
    return g;
}

static void test_switchto_roundtrip(void)
{
    sched_g_t *g;
    sched_g_t *volatile run_g;

    assert(p_init(&t_p, 77u) == SCHED_OK);
    t_m.p = &t_p;
    t_m.cur_g = NULL;
    sched_set_current_m(&t_m);

    assert(sched_g_yield() == SCHED_ERR_STATE); /* 不在 G 内 */
    assert(sched_switchto(NULL, NULL) == SCHED_ERR_INVAL);
    run_g = new_ready_joinable(entry_yield_twice);
    run_g->state = G_IDLE;
    assert(sched_switchto(&t_m, run_g) == SCHED_ERR_INVAL); /* 前提 state == G_RUNNABLE */
    run_g->state = G_RUNNABLE;

    assert(sched_switchto(&t_m, run_g) == SCHED_OK); /* 第 1 次：yield ⇒ 切回 ⇒ 重入本 P 队尾 */
    assert(run_g->state == G_RUNNABLE && runq_len(&t_p.runq) == 1u && atomic_load(&g_resumes) == 0u);
    assert(runq_pop(&t_p.runq) == run_g);
    assert(sched_switchto(&t_m, run_g) == SCHED_OK); /* 第 2 次：恢复（resumes=1）后再 yield */
    assert(atomic_load(&g_resumes) == 1u && run_g->state == G_RUNNABLE && runq_len(&t_p.runq) == 1u);
    assert(runq_pop(&t_p.runq) == run_g);
    assert(sched_switchto(&t_m, run_g) == SCHED_OK); /* 第 3 次：恢复（resumes=2）→ entry 返回 → DEAD 收尾 */
    assert(atomic_load(&g_resumes) == 2u && run_g->stack_base == NULL);
    assert(sched_join(run_g) == SCHED_OK);

    /* 本地满 ⇒ 让出重入队落全局队列 */
    for (unsigned i = 0u; i < SCHED_MAX_RUNQ_PER_P; i++) {
        sched_g_t *filler = new_ready_joinable(entry_noop);

        filler->joinable = 0u; /* detached：跑完即回收，无需句柄 */
        assert(runq_push(&t_p.runq, filler) == SCHED_OK);
    }
    assert(runq_len(&t_p.runq) == SCHED_MAX_RUNQ_PER_P);
    run_g = new_ready_joinable(entry_yield_twice);
    assert(sched_switchto(&t_m, run_g) == SCHED_OK);
    assert(sched_globalq_len() == 1u && run_g->state == G_RUNNABLE && runq_len(&t_p.runq) == SCHED_MAX_RUNQ_PER_P);
    assert(sched_globalq_pop() == run_g);
    assert(sched_switchto(&t_m, run_g) == SCHED_OK); /* 第 2 次 yield 同样落全局 */
    assert(sched_globalq_pop() == run_g);
    assert(sched_switchto(&t_m, run_g) == SCHED_OK);
    assert(sched_join(run_g) == SCHED_OK);
    for (unsigned i = 0u; i < SCHED_MAX_RUNQ_PER_P; i++) { /* 填充 G 跑到 DEAD */
        g = runq_pop(&t_p.runq);
        assert(g != NULL && sched_switchto(&t_m, g) == SCHED_OK);
    }
    assert(g_live_count() == 0u && runq_len(&t_p.runq) == 0u && sched_globalq_len() == 0u);
    assert(p_destroy(&t_p) == SCHED_OK && p_stack_pool_len(&t_p) == 0u); /* 池内栈全量 munmap：LSan 零泄露 */
    sched_set_current_m(NULL);
}

/* —— guard page：子进程切入 G 后写 usable[-1] ⇒ SIGSEGV —— */

static void entry_touch_guard(void *ctx)
{
    sched_m_t *m = sched_current_m();
    volatile char *below = (char *)m->cur_g->stack_base - 1; /* guard 页（PROT_NONE）内 */

    (void)ctx;
    *below = 1;
}

static void test_guard_page(void)
{
    const pid_t pid = fork(); /* 单线程阶段（sched_start 之前）fork */

    if (pid == 0) {
        sched_g_t *g = NULL;

        signal(SIGSEGV, SIG_DFL); /* ASan 的 SIGSEGV 处理器改回默认：撞 guard 即以 SIGSEGV 终止 */
        assert(p_init(&t_p, 1u) == SCHED_OK);
        t_m.p = &t_p;
        sched_set_current_m(&t_m);
        assert(g_new(&t_p, entry_touch_guard, NULL, &g) == SCHED_OK);
        g->state = G_RUNNABLE;
        (void)sched_switchto(&t_m, g);
        _exit(0); /* 不应到达：越界写必须先撞 guard */
    }
    assert(pid > 0);
    {
        int st = 0;

        assert(waitpid(pid, &st, 0) == pid);
        assert(WIFSIGNALED(st) && WTERMSIG(st) == SIGSEGV);
    }
}

/* —— M 状态机 + yield 顺序（nprocs=1）—— */

#define ORDER_K 5u
#define ORDER_N 6u
static unsigned char g_order[ORDER_K * ORDER_N];
static _Atomic unsigned g_order_len;
static _Atomic unsigned g_handles_ready;
static sched_g_t *g_order_h[ORDER_K];

static void entry_round_robin(void *ctx)
{
    const unsigned id = (unsigned)(uintptr_t)ctx;

    for (unsigned r = 0u; r < ORDER_N; r++) {
        g_order[atomic_fetch_add(&g_order_len, 1u)] = (unsigned char)id;
        if (r + 1u < ORDER_N) {
            assert(sched_g_yield() == SCHED_OK); /* 让出：回本 P 队尾 */
        }
    }
}

static void entry_order_spawner(void *ctx)
{
    (void)ctx;
    assert(sched_current_m() != NULL); /* 在 M 上：K 个 G 进本 P 本地 runq（FIFO） */
    for (unsigned i = 0u; i < ORDER_K; i++) {
        assert(sched_spawn(entry_round_robin, (void *)(uintptr_t)i, &g_order_h[i]) == SCHED_OK);
    }
    atomic_store_explicit(&g_handles_ready, 1u, memory_order_release); /* 句柄发布给主线程 */
} /* 返回即 DEAD：此后本地队列为 [w0..w4] */

static void test_yield_order_single_m(void)
{
    const unsigned w0 = sched_m_wakeups();

    assert(sched_start(1u) == SCHED_OK);
    assert(wait_parked(1u)); /* 唯一 M 空闲 ⇒ park（M_PARKED，零忙等） */
    assert(sched_m_parked_count() == 1u && g_order_len == 0u);
    assert(sched_spawn(entry_order_spawner, NULL, NULL) == SCHED_OK); /* 非 M 线程 ⇒ 全局队列 */
    assert(wait_counter(&g_handles_ready, 1u));
    for (unsigned i = 0u; i < ORDER_K; i++) {
        assert(sched_join(g_order_h[i]) == SCHED_OK);
    }
    assert(sched_m_wakeups() == w0 + 1u); /* 恰唤醒一次（parked M 被认领）；此后 M 忙、无再 park */
    assert(atomic_load(&g_order_len) == ORDER_K * ORDER_N);
    for (unsigned r = 0u; r < ORDER_N; r++) {
        for (unsigned i = 0u; i < ORDER_K; i++) {
            assert(g_order[r * ORDER_K + i] == i); /* 第 r 轮：w0..w4 依次恢复 */
        }
    }
    assert(sched_shutdown() == SCHED_OK);
    assert(sched_m_count() == 0u && g_live_count() == 0u && gstack_live_count() == 0u);
}

/* —— 偷取可观测：feeder 钉住自己的 M，K 个 G 只能被偷走执行 —— */

#define STEAL_K 8u
static sem_t g_feeder_sem;
static _Atomic unsigned g_stolen_ready;
static _Atomic unsigned g_stolen_ran;
static sched_g_t *g_stolen_h[STEAL_K];

static void entry_stolen(void *ctx)
{
    (void)ctx;
    atomic_fetch_add(&g_stolen_ran, 1u);
}

static void entry_feeder(void *ctx)
{
    (void)ctx;
    for (unsigned i = 0u; i < STEAL_K; i++) {
        assert(sched_spawn(entry_stolen, NULL, &g_stolen_h[i]) == SCHED_OK); /* 本地 runq */
    }
    atomic_store_explicit(&g_stolen_ready, 1u, memory_order_release);
    while (sem_wait(&g_feeder_sem) != 0 && errno == EINTR) {
    } /* 钉住本 M：本地 runq 里的 G 只能被其它 M 偷走 */
}

static void test_steal_observable(void)
{
    sched_g_t *feeder = NULL;

    assert(sem_init(&g_feeder_sem, 0, 0) == 0);
    assert(sched_start(4u) == SCHED_OK);
    assert(sched_steal_count() == 0u); /* sched_start 归零 */
    assert(sched_spawn(entry_feeder, NULL, &feeder) == SCHED_OK);
    assert(wait_counter(&g_stolen_ready, 1u));
    for (unsigned i = 0u; i < STEAL_K; i++) {
        assert(sched_join(g_stolen_h[i]) == SCHED_OK); /* 跑完 ⇒ 它们离开了被钉 M 的本地队列 */
    }
    assert(atomic_load(&g_stolen_ran) == STEAL_K && sched_steal_count() > 0u);
    assert(sem_post(&g_feeder_sem) == 0);
    assert(sched_join(feeder) == SCHED_OK);
    assert(sched_shutdown() == SCHED_OK);
    assert(sem_destroy(&g_feeder_sem) == 0 && g_live_count() == 0u);
}

/* —— 冒烟与关停排空 —— */

static _Atomic unsigned g_done;

static void entry_yield_rounds(void *ctx)
{
    const unsigned rounds = (unsigned)(uintptr_t)ctx;

    for (unsigned i = 0u; i < rounds; i++) {
        assert(sched_g_yield() == SCHED_OK);
    }
    atomic_fetch_add(&g_done, 1u);
}

#define SMOKE_N 1000u
#define DRAIN_N 300u

static void test_smoke_1e3(void)
{
    static sched_g_t *h[SMOKE_N];

    assert(sched_start(4u) == SCHED_OK);
    atomic_store(&g_done, 0u);
    for (unsigned i = 0u; i < SMOKE_N; i++) { /* 每 3 个 1 个 joinable，其余 detached；各 yield 0..3 轮 */
        const int rc = sched_spawn(entry_yield_rounds, (void *)(uintptr_t)(i % 4u), (i % 3u == 0u) ? &h[i] : NULL);
        assert(rc == SCHED_OK);
    }
    for (unsigned i = 0u; i < SMOKE_N; i += 3u) {
        assert(sched_join(h[i]) == SCHED_OK);
    }
    assert(wait_counter(&g_done, SMOKE_N));
    printf("smoke: %u G done, steals=%u park_recheck_hits=%u wakeups=%u\n", SMOKE_N,
           sched_steal_count(), sched_m_park_recheck_hits(), sched_m_wakeups());
    assert(sched_shutdown() == SCHED_OK);
    assert(sched_m_count() == 0u && g_live_count() == 0u && gstack_live_count() == 0u);
}

static void test_shutdown_drain(void)
{
    assert(sched_start(4u) == SCHED_OK);
    atomic_store(&g_done, 0u);
    for (unsigned i = 0u; i < DRAIN_N; i++) { /* detached、会 yield：不 join、不等，立即关停 */
        assert(sched_spawn(entry_yield_rounds, (void *)(uintptr_t)3u, NULL) == SCHED_OK);
    }
    assert(sched_shutdown() == SCHED_OK); /* 返回 ⇒ 在飞 G 跑完、三级队列排空、线程全 join */
    assert(atomic_load(&g_done) == DRAIN_N);
    assert(sched_m_count() == 0u && g_live_count() == 0u && gstack_live_count() == 0u);
}

#define RUN(t)                          \
    do {                               \
        fprintf(stderr, "rt_test: %s\n", #t); \
        t();                           \
    } while (0)

int main(void)
{
    RUN(test_gstack_pairing);
    RUN(test_guard_page);
    RUN(test_switchto_roundtrip);
    RUN(test_yield_order_single_m);
    RUN(test_steal_observable);
    RUN(test_smoke_1e3);
    RUN(test_shutdown_drain);
    printf("SCHED RT TESTS PASSED (order=%ux%u steal_k=%u smoke=%u drain=%u)\n",
           ORDER_K, ORDER_N, STEAL_K, SMOKE_N, DRAIN_N);
    return 0;
}
