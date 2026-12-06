#define _POSIX_C_SOURCE 200809L

/*
 * libs/sched G 生命周期 + spawn/join 单元测试（R3-2/T3）。在 ASan+LSan 下运行（见 tests/run.sh）：
 *   - 边界：未启动 spawn → STATE；NULL entry → INVAL；g_new/g_recycle/join 非法参、非表句柄
 *   - g_new/g_recycle 栈严格配对：P 池路径（数量 > 池深，覆盖池满 munmap）与直接 mmap 路径；live 计数归零
 *   - spawn + 手动泵 + join：测试线程作伪 M（自有 P），从本地 runq pop 后 swapcontext 切到 G 栈执行到 DEAD，
 *     切回后 g_dead_finish，join 立即返回；重复 join → STATE；detached DEAD 即回收，对其 join → STATE
 *   - DEAD 收尾可直接驱动：g_dead_finish 对 joinable G post done（无 ucontext 参与）
 *   - 本地 runq 满 → 全局队列兜底；非 M 线程 spawn 直入全局队列
 *   - 两级队列皆满 / G 表耗尽 → 有界退避后 SCHED_ERR_FULL（耗时下界证明确实在睡、上界防挂死）；释放后可恢复
 * T4 接入后的适配：真 M 主循环会立刻消费全局队列，故涉及"全局队列长度可直接断言"的两个用例先用 blocker G 把全部真 M
 * 钉在信号量上（entry_blocker：非 M 线程 spawn → 全局队列 → 真 M 取走并阻塞），用例结束再放行、等其 DEAD 回收。
 * ASan × ucontext 定案：方案 A——切入/切出经 fiber_asan.h 注解，ASan 覆盖保留（不退化为仅 LSan）。
 */
#include <assert.h>
#include <errno.h>
#include <semaphore.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <ucontext.h>

#include "fiber_asan.h"
#include "fiber_tsan.h" /* 测试泵自己做 swapcontext：TSan fiber 注解义务与 sched_switchto 相同 */
#include "sched_internal.h"

#define SPAWN_N 40u
#define PAIR_N (3u * SCHED_STACK_POOL_MAX + 7u)
#define REAL_MS 2u /* test_edges 里 sched_start(2u) 的真 M 数 */

static sched_m_t t_m; /* 伪 M：仅 cur_g / p 被 trampoline 与 spawn 读取 */
static sched_p_t t_p; /* 测试线程私有 P：栈池 + 本地 runq */

static _Atomic unsigned g_ran;

static void entry_count(void *ctx)
{
    char frame[512]; /* 真实踩 G 栈：ASan 红区落在 mmap 栈上 */
    memset(frame, 1, sizeof frame);
    atomic_fetch_add(&g_ran, 1u);
    if (ctx != NULL) {
        *(unsigned *)ctx += 1u;
    }
}

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec / 1e6;
}

/* —— 真 M 钉住/放行（T4：M 主循环会排空全局队列，直接断言队列长度前先把 M 全部阻塞）—— */

static sem_t g_block_sem;                /* blocker G 的放行信号量（entry_blocker 在 M 线程上 sem_wait） */
static _Atomic unsigned g_block_started; /* 已进入 sem_wait 的 blocker 数 */
static _Atomic unsigned g_block_left;    /* 已从 sem_wait 返回的 blocker 数（此后不再触碰 g_block_sem） */

static void entry_blocker(void *ctx)
{
    (void)ctx;
    atomic_fetch_add_explicit(&g_block_started, 1u, memory_order_release);
    while (sem_wait(&g_block_sem) != 0 && errno == EINTR) {
    }
    atomic_fetch_add_explicit(&g_block_left, 1u, memory_order_release);
}

/* 测试侧有界轮询（测试线程允许休眠轮询；上限防挂死，超时由调用方断言）。 */
static void wait_for(const _Atomic unsigned *counter, unsigned want)
{
    struct timespec ts = {0, 100000L};

    for (int t = 0; t < 10000 && atomic_load(counter) != want; t++) {
        nanosleep(&ts, NULL);
    }
}

static void block_real_ms(void)
{
    assert(sem_init(&g_block_sem, 0, 0) == 0);
    atomic_store(&g_block_started, 0u);
    atomic_store(&g_block_left, 0u);
    sched_set_current_m(NULL); /* 非 M 线程：直入全局队列 → 真 M 取走并阻塞在 sem_wait */
    for (unsigned i = 0u; i < REAL_MS; i++) {
        assert(sched_spawn(entry_blocker, NULL, NULL) == SCHED_OK);
    }
    wait_for(&g_block_started, REAL_MS);
    assert(atomic_load(&g_block_started) == REAL_MS); /* 全部真 M 已钉住（≤1 s） */
}

static void release_real_ms(void)
{
    for (unsigned i = 0u; i < REAL_MS; i++) {
        assert(sem_post(&g_block_sem) == 0);
    }
    wait_for(&g_block_left, REAL_MS);
    assert(atomic_load(&g_block_left) == REAL_MS);
    /* entry 返回 → trampoline DEAD → 切入方 g_dead_finish（detached 立即回收结构）：等 live 回落到 0 */
    for (int t = 0; t < 10000 && g_live_count() != 0u; t++) {
        struct timespec ts = {0, 100000L};
        nanosleep(&ts, NULL);
    }
    assert(g_live_count() == 0u);
    assert(sem_destroy(&g_block_sem) == 0);
}

/*
 * 手动泵（T4 调度循环未接入，测试线程扮演切入方/M）：切到 G 栈跑到 DEAD，切回后 g_dead_finish 收尾。
 * 切入协议：先设 g->ret_ctx（回切目标）与 cur_m->cur_g，再 swapcontext；ASan fiber 注解成对。
 * TSan fiber 注解义务（gswitch.h / fiber_tsan.h）：切入方句柄在 swapcontext 前取得，切回后第一件事切回它——否则 TLS
 * cur_thread 留在 G 的 fiber 上，紧随其后的 g_dead_finish → g_free 销毁该 fiber 后，后续任何 __tsan_func_entry 都在已释放的
 * ThreadState 上写影子栈（实测 SEGV 于 0x6000xxxxxxxx）。两次注解都是真实的外部调用，编译器不会把它们挪过 swapcontext。
 */
static void pump(sched_g_t *volatile g)
{
    ucontext_t back;
    void *volatile fake_save = NULL;
    void *const my_fiber = fiber_tsan_current(); /* TSan：切入方（测试线程主 fiber）句柄，切换前取得 */

    assert(g->state == G_RUNNABLE);
    g->ret_ctx = &back;
    t_m.cur_g = g;
    fiber_asan_switch_away((void **)&fake_save, g->stack_base, g->stack_size);
    swapcontext(&back, &g->ucp);
    fiber_tsan_switch_to(my_fiber); /* TSan：切回后第一件事——先于任何 G / M 数据访问 */
    fiber_asan_switch_in(fake_save, NULL, NULL);
    t_m.cur_g = NULL;
    assert(g->state == G_DEAD);
    assert(g->stack_base != NULL); /* trampoline 绝不释放自己正在跑的栈：切回后才归还 */
    assert(g_dead_finish(&t_p, g) == SCHED_OK);
    assert(g->stack_base == NULL);
}

/* 把本地 runq 与全局队列中的 G 全部泵到 DEAD（detached，无句柄）。 */
static void drain_all(void)
{
    sched_g_t *g;

    while ((g = runq_pop(&t_p.runq)) != NULL) {
        pump(g);
    }
    while ((g = sched_globalq_pop()) != NULL) {
        pump(g);
    }
}

/* —— 边界 —— */

static void test_edges(void)
{
    static sched_g_t fake;
    sched_g_t *g = NULL;

    assert(sched_spawn(entry_count, NULL, NULL) == SCHED_ERR_STATE); /* 未启动 */
    assert(sched_start(2u) == SCHED_OK);
    assert(p_init(&t_p, 999u) == SCHED_OK);
    t_m.p = &t_p;
    t_m.cur_g = NULL;

    assert(sched_spawn(NULL, NULL, NULL) == SCHED_ERR_INVAL);
    assert(g_new(&t_p, NULL, NULL, &g) == SCHED_ERR_INVAL);
    assert(g_new(&t_p, entry_count, NULL, NULL) == SCHED_ERR_INVAL);
    assert(g_recycle(&t_p, NULL) == SCHED_ERR_INVAL);
    assert(g_dead_finish(&t_p, NULL) == SCHED_ERR_INVAL);

    assert(g_init(&fake, entry_count, NULL) == SCHED_OK);
    assert(!g_in_table(&fake) && !g_in_table(NULL));
    assert(sched_join(NULL) == SCHED_ERR_INVAL);
    assert(sched_join(&fake) == SCHED_ERR_INVAL); /* 非表句柄 */
    assert(g_dead_finish(&t_p, &fake) == SCHED_ERR_INVAL);
    assert(g_live_count() == 0u);
}

/* —— g_new/g_recycle：栈严格配对（P 池路径 > 池深 + 直接 mmap 路径） —— */

static void test_new_recycle_pairing(void)
{
    static sched_g_t *gs[PAIR_N];
    unsigned i;

    for (i = 0u; i < PAIR_N; i++) {
        assert(g_new(&t_p, entry_count, (void *)(uintptr_t)(i + 1u), &gs[i]) == SCHED_OK);
        assert(gs[i]->state == G_IDLE && gs[i]->joinable == 0u);
        assert(gs[i]->ucp.uc_stack.ss_sp == gs[i]->stack_base);
        assert(gs[i]->ucp.uc_stack.ss_size == SCHED_G_STACK_SIZE && gs[i]->stack_size == SCHED_G_STACK_SIZE);
        assert((uintptr_t)gs[i]->ctx == i + 1u && g_in_table(gs[i]));
        assert(gs[i]->stack_base != NULL);
        for (unsigned j = 0u; j < i; j++) {
            assert(gs[j]->stack_base != gs[i]->stack_base); /* 存活期栈区间两两不交 */
        }
    }
    assert(g_live_count() == PAIR_N);
    for (i = 0u; i < PAIR_N; i++) {
        assert(g_recycle(&t_p, gs[i]) == SCHED_OK);
        assert(gs[i]->state == G_FREE && gs[i]->stack_base == NULL && gs[i]->entry == NULL);
    }
    assert(g_live_count() == 0u);
    assert(p_stack_pool_len(&t_p) == SCHED_STACK_POOL_MAX); /* 超出池深的已在回收时 munmap */

    for (i = 0u; i < 5u; i++) { /* 无 P：直接 mmap ↔ munmap */
        assert(g_new(NULL, entry_count, NULL, &gs[0]) == SCHED_OK);
        assert(g_recycle(NULL, gs[0]) == SCHED_OK);
    }
    assert(g_live_count() == 0u);
    assert(g_free_count() == PAIR_N); /* 回收栈长度 = 已归还结构数（观测计数） */
}

/* —— spawn + 手动泵 + join —— */

static void test_spawn_pump_join(void)
{
    static sched_g_t *h[SPAWN_N];
    static unsigned hits[SPAWN_N];
    sched_g_t *volatile g;
    sched_g_t *g2; /* 直接驱动 g_new/g_dead_finish，不经 swapcontext */
    unsigned ran0;

    memset(hits, 0, sizeof hits);
    sched_set_current_m(&t_m); /* 伪 M：spawn 走本地 runq */
    ran0 = atomic_load(&g_ran);
    for (unsigned i = 0u; i < SPAWN_N; i++) {
        assert(sched_spawn(entry_count, &hits[i], &h[i]) == SCHED_OK);
        assert(h[i]->state == G_RUNNABLE && h[i]->joinable == 1u);
    }
    assert(runq_len(&t_p.runq) == SPAWN_N);
    assert(g_live_count() == SPAWN_N);

    for (unsigned i = 0u; i < SPAWN_N; i++) {
        g = runq_pop(&t_p.runq);
        assert(g == h[i]); /* FIFO */
        pump(g);
    }
    assert(atomic_load(&g_ran) == ran0 + SPAWN_N);
    for (unsigned i = 0u; i < SPAWN_N; i++) {
        assert(hits[i] == 1u);
        assert(sched_join(h[i]) == SCHED_OK); /* 已 DEAD：立即返回 */
        assert(h[i]->state == G_FREE);        /* 句柄已消耗 */
    }
    assert(sched_join(h[0]) == SCHED_ERR_STATE); /* 重复 join */
    assert(g_live_count() == 0u);

    /* detached：无句柄，DEAD 即回收结构；拿到的裸指针不可 join */
    assert(sched_spawn(entry_count, &hits[0], NULL) == SCHED_OK);
    g = runq_pop(&t_p.runq);
    assert(g != NULL && g->joinable == 0u);
    assert(sched_join(g) == SCHED_ERR_STATE);
    pump(g);
    assert(g->state == G_FREE && g_live_count() == 0u);

    /* DEAD 收尾直接驱动（无 ucontext）：g_dead_finish 对 joinable G post done，join 不阻塞 */
    assert(g_new(&t_p, entry_count, NULL, &g2) == SCHED_OK);
    g2->joinable = 1u;
    g2->state = G_DEAD;
    assert(g_dead_finish(&t_p, g2) == SCHED_OK);
    assert(g2->state == G_DEAD && g2->stack_base == NULL && g_live_count() == 1u);
    assert(sched_join(g2) == SCHED_OK);
    assert(g_live_count() == 0u);
    assert(hits[0] == 2u);
}

/* —— 本地满 → 全局兜底；非 M 线程直入全局 —— */

static void test_local_full_global_fallback(void)
{
    unsigned gq0;

    block_real_ms(); /* 钉住真 M：全局队列长度才可直接断言（用例末尾由 test_full_backoff 放行） */
    sched_set_current_m(&t_m);
    for (unsigned i = 0u; i < SCHED_MAX_RUNQ_PER_P; i++) {
        assert(sched_spawn(entry_count, NULL, NULL) == SCHED_OK);
    }
    assert(runq_len(&t_p.runq) == SCHED_MAX_RUNQ_PER_P);
    gq0 = sched_globalq_len();
    assert(sched_spawn(entry_count, NULL, NULL) == SCHED_OK); /* 本地满 → 全局 */
    assert(runq_len(&t_p.runq) == SCHED_MAX_RUNQ_PER_P && sched_globalq_len() == gq0 + 1u);

    sched_set_current_m(NULL); /* 非 M 线程：无本地 runq，直入全局 */
    assert(sched_spawn(entry_count, NULL, NULL) == SCHED_OK);
    assert(sched_globalq_len() == gq0 + 2u && runq_len(&t_p.runq) == SCHED_MAX_RUNQ_PER_P);
    sched_set_current_m(&t_m);

    assert(g_live_count() == SCHED_MAX_RUNQ_PER_P + 2u + REAL_MS); /* +REAL_MS：钉住 M 的 blocker 仍存活 */
    drain_all();
    assert(g_live_count() == REAL_MS && runq_len(&t_p.runq) == 0u && sched_globalq_len() == 0u);
    assert(sched_globalq_destroy() == SCHED_OK); /* 排空后销毁；下次 spawn 按需重建 */
}

/* —— 两级皆满 / G 表耗尽 → 有界退避后 FULL；释放后恢复（承接上例：真 M 仍被钉住，末尾放行）—— */

static void test_full_backoff(void)
{
    static sched_g_t *extra[SCHED_MAX_G];
    unsigned n = 0u, live0;
    double t0, dt;
    int rc;

    assert(atomic_load(&g_block_started) == REAL_MS); /* 前置：真 M 已钉住，全局队列填充期间不会被消费 */
    sched_set_current_m(&t_m);
    for (unsigned i = 0u; i < SCHED_MAX_RUNQ_PER_P; i++) {
        assert(sched_spawn(entry_count, NULL, NULL) == SCHED_OK);
    }
    while (sched_globalq_len() < SCHED_MAX_GLOMQ) {
        assert(sched_spawn(entry_count, NULL, NULL) == SCHED_OK);
    }
    live0 = g_live_count();
    assert(live0 == SCHED_MAX_RUNQ_PER_P + SCHED_MAX_GLOMQ + REAL_MS); /* live0 含存活的 blocker：表耗尽计数据此推算 */

    /* 两级皆满：退避累计名义值 12.7 ms（≥10 ms 证明确实阻塞休眠；上限防挂死） */
    t0 = now_ms();
    rc = sched_spawn(entry_count, NULL, NULL);
    dt = now_ms() - t0;
    assert(rc == SCHED_ERR_FULL && dt >= 10.0 && dt < 3000.0);
    assert(g_live_count() == live0 && runq_len(&t_p.runq) == SCHED_MAX_RUNQ_PER_P);
    assert(sched_globalq_len() == SCHED_MAX_GLOMQ); /* 失败不入队、不丢不重 */

    /* G 表耗尽：g_new 立即 FULL（本层无退避） */
    while (g_new(NULL, entry_count, NULL, &extra[n]) == SCHED_OK) {
        n++;
    }
    assert(n == SCHED_MAX_G - live0 && g_live_count() == SCHED_MAX_G);
    t0 = now_ms();
    rc = sched_spawn(entry_count, NULL, NULL);
    dt = now_ms() - t0;
    assert(rc == SCHED_ERR_FULL && dt >= 10.0 && dt < 3000.0); /* 表满同样走退避 */
    assert(g_live_count() == SCHED_MAX_G);

    for (unsigned i = 0u; i < n; i++) { /* 释放后恢复：spawn 重新成功 */
        assert(g_recycle(NULL, extra[i]) == SCHED_OK);
    }
    assert(g_live_count() == live0);
    drain_all();
    assert(g_live_count() == REAL_MS); /* 只剩钉住 M 的 blocker */
    assert(sched_globalq_destroy() == SCHED_OK);
    release_real_ms(); /* 放行 blocker：真 M 跑完各自 G（DEAD 即回收）后回到空闲 park */
}

int main(void)
{
    test_edges();
    test_new_recycle_pairing();
    test_spawn_pump_join();
    test_local_full_global_fallback();
    test_full_backoff();

    sched_set_current_m(NULL);
    assert(sched_shutdown() == SCHED_OK);
    assert(sched_m_count() == 0u);
    assert(p_destroy(&t_p) == SCHED_OK && p_stack_pool_len(&t_p) == 0u); /* 池内残余栈全量 munmap：LSan 零泄露 */
    assert(g_live_count() == 0u);
    printf("SCHED G TESTS PASSED (max_g=%u, spawn=%u, pair=%u, backoff_tries=%u)\n",
           SCHED_MAX_G, SPAWN_N, PAIR_N, SCHED_SPAWN_BACKOFF_TRIES);
    return 0;
}
