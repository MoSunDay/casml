#define _POSIX_C_SOURCE 200809L

/*
 * libs/sched 单元测试（R3-1/T6）。在 ASan+LSan 下运行（见 tests/run.sh）：
 *   - runq：无锁 SPSC 环满/空/环绕边界 + 并发压力顺序断言 + 单线程 ns/op 参考值
 *     （多消费者 pop / steal_half 并发测试见 tests/sched_runq_test.c，R3-2/T1）
 *   - G 栈池：mmap 配对、LIFO 复用、destroy 归零
 *   - M 池：多轮起停、parked 断言（零忙等的可观测证据）、全量 join 零残留
 * 编译期断言（_Static_assert）已随头文件生效，此处不重复。
 */
#include <assert.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

#include "sched_internal.h"

#define STRESS_N 200000u
#define BENCH_N 1000000u

static void nap(int us)
{
    struct timespec ts = {us / 1000000, (long)(us % 1000000) * 1000L};
    nanosleep(&ts, NULL);
}

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec / 1e6;
}

/* —— runq：单线程边界 —— */

static sched_g_t g_slots[SCHED_MAX_RUNQ_PER_P + 1];

static void test_runq_edges(void)
{
    sched_runq_t q;
    runq_init(&q);
    assert(runq_len(&q) == 0u);
    assert(runq_pop(&q) == NULL); /* 空弹 */

    for (unsigned i = 0; i < SCHED_MAX_RUNQ_PER_P; i++) {
        assert(runq_push(&q, &g_slots[i]) == SCHED_OK);
        assert(runq_len(&q) == i + 1u);
    }
    assert(runq_push(&q, &g_slots[0]) == SCHED_ERR_FULL); /* 满推：队满专用码（R3-1 评审 TODO-2） */
    assert(runq_len(&q) == SCHED_MAX_RUNQ_PER_P);

    for (unsigned i = 0; i < SCHED_MAX_RUNQ_PER_P; i++) {
        assert(runq_pop(&q) == &g_slots[i]); /* FIFO */
    }
    assert(runq_pop(&q) == NULL);
    assert(runq_len(&q) == 0u);
}

/* —— runq：环绕（交错推弹跨越多个模边界，顺序号断言 FIFO 不丢不乱）—— */

static void test_runq_wrap(void)
{
    sched_runq_t q;
    runq_init(&q);
    unsigned push_seq = 0u, pop_seq = 0u;

    for (unsigned i = 0; i < 3u * SCHED_MAX_RUNQ_PER_P + 17u; i++) {
        assert(runq_push(&q, &g_slots[push_seq % (SCHED_MAX_RUNQ_PER_P + 1u)]) == SCHED_OK);
        push_seq++;
        if (i % 3u == 0u) {
            const sched_g_t *g = runq_pop(&q);
            assert(g != NULL);
            assert(g == &g_slots[pop_seq % (SCHED_MAX_RUNQ_PER_P + 1u)]);
            pop_seq++;
        }
        if (i % 64u == 0u && runq_len(&q) > 0u) { /* 周期性排空 */
            while (runq_pop(&q) != NULL) {
                pop_seq++;
            }
        }
    }
    while (runq_pop(&q) != NULL) {
        pop_seq++;
    }
    assert(push_seq == pop_seq);
    assert(runq_len(&q) == 0u);
}

/* —— runq：并发 SPSC 压力（单生产者单消费者，严格顺序）—— */

static sched_runq_t g_q;
static _Atomic unsigned g_produced, g_consumed;
static _Atomic int g_order_ok;

static void *producer(void *arg)
{
    (void)arg;
    for (unsigned v = 0; v < STRESS_N; v++) {
        /* 假 G 指针：值 +1 编码，永不解引用；满则短退避重试（测试侧允许休眠退避） */
        while (runq_push(&g_q, (sched_g_t *)(uintptr_t)(v + 1u)) != SCHED_OK) {
            nap(20);
        }
        atomic_fetch_add_explicit(&g_produced, 1u, memory_order_release);
    }
    return NULL;
}

static void *consumer(void *arg)
{
    (void)arg;
    for (unsigned expect = 0; expect < STRESS_N;) {
        const sched_g_t *g = runq_pop(&g_q);
        if (g == NULL) {
            nap(20);
            continue;
        }
        if ((uintptr_t)g - 1u != expect) { /* 严格 FIFO：错序即失败 */
            atomic_store(&g_order_ok, 0);
            return NULL;
        }
        expect++;
        atomic_fetch_add_explicit(&g_consumed, 1u, memory_order_release);
    }
    return NULL;
}

static void test_runq_concurrent(void)
{
    runq_init(&g_q);
    atomic_store(&g_produced, 0u);
    atomic_store(&g_consumed, 0u);
    atomic_store(&g_order_ok, 1);

    pthread_t pt, ct;
    assert(pthread_create(&pt, NULL, producer, NULL) == 0);
    assert(pthread_create(&ct, NULL, consumer, NULL) == 0);
    assert(pthread_join(pt, NULL) == 0);
    assert(pthread_join(ct, NULL) == 0);

    assert(atomic_load(&g_produced) == STRESS_N);
    assert(atomic_load(&g_consumed) == STRESS_N);
    assert(atomic_load(&g_order_ok) == 1);
}

/* —— runq：单线程 ns/op 参考值（grin 同型 SPSC 环，量级对照不设硬门）—— */

static void bench_runq(void)
{
    sched_runq_t q;
    runq_init(&q);
    const double t0 = now_ms();
    for (unsigned i = 0; i < BENCH_N; i++) {
        (void)runq_push(&q, &g_slots[0]);
        (void)runq_pop(&q);
    }
    const double ns_per_op = (now_ms() - t0) * 1e6 / (double)BENCH_N;
    printf("runq push+pop: %.2f ns/op (%u ops)\n", ns_per_op, BENCH_N);
}

/* —— G 栈池：配对/复用/归零 —— */

static void test_stack_pool(void)
{
    static sched_p_t p; /* p_init 契约要求零值态：静态存储零初始化 */
    assert(p_init(NULL, 0) == SCHED_ERR_INVAL);
    assert(p_init(&p, 3u) == SCHED_OK);
    assert(p_init(&p, 4u) == SCHED_ERR_STATE); /* 重复 init */
    assert(p_stack_pool_len(&p) == 0u);

    void *s1 = p_stack_get(&p);
    void *s2;
    assert(s1 != NULL);
    assert(((uintptr_t)s1 & 4095u) == 0u); /* mmap 页对齐 */
    assert(p_stack_put(&p, s1) == SCHED_OK);
    assert(p_stack_pool_len(&p) == 1u);
    s2 = p_stack_get(&p);
    assert(s2 == s1);                       /* LIFO 复用同一块 */
    assert(p_stack_put(&p, s2) == SCHED_OK); /* 取出即归还（R3-2 泄漏审计 low-1：此前弹出即弃，12 KiB 滞留池外从不 munmap） */
    assert(p_stack_pool_len(&p) == 1u);

    {
        void *held[SCHED_STACK_POOL_MAX + 5u];
        for (unsigned i = 0; i < SCHED_STACK_POOL_MAX + 5u; i++) {
            held[i] = p_stack_get(&p); /* 先同时持有 MAX+5 块 */
            assert(held[i] != NULL);
        }
        for (unsigned i = 0; i < SCHED_STACK_POOL_MAX + 5u; i++) {
            assert(p_stack_put(&p, held[i]) == SCHED_OK); /* 归还：入池 MAX 块，溢出 5 块 munmap */
        }
    }
    assert(p_stack_pool_len(&p) == SCHED_STACK_POOL_MAX);
    assert(p_stack_put(&p, NULL) == SCHED_ERR_INVAL);

    assert(p_destroy(&p) == SCHED_OK); /* 全量 munmap，计数归零 */
    assert(p_stack_pool_len(&p) == 0u);
    assert(p_destroy(&p) == SCHED_OK); /* 幂等 */
    assert(p_init(&p, 3u) == SCHED_OK); /* 销毁后可重建 */
    assert(p_destroy(&p) == SCHED_OK);
}

/* —— G init —— */

static void noop_entry(void *ctx /* 未用：g_init 只验指针，不调用 */)
{
    (void)ctx;
}

static void test_g_init(void)
{
    sched_g_t g;
    static unsigned ctx;
    assert(g_init(NULL, NULL, NULL) == SCHED_ERR_INVAL);
    assert(g_init(&g, NULL, NULL) == SCHED_ERR_INVAL);
    assert(g_init(&g, noop_entry, &ctx) == SCHED_OK); /* 真实空函数哨兵，不用 (sched_g_entry)1 非法指针造型 */
    assert(g.entry == noop_entry);
    assert(g.state == G_IDLE && g.ctx == &ctx && g.stack_base == NULL);
}

/* —— M 池：非法参 / 双启 / 多轮起停 / parked 断言 —— */

static int wait_parked(unsigned want, int tries)
{
    for (int i = 0; i < tries && sched_m_parked_count() != want; i++) {
        nap(2000);
    }
    return sched_m_parked_count() == want;
}

static void test_m_pool_rounds(void)
{
    assert(sched_start(0) == SCHED_ERR_INVAL);
    assert(sched_start(SCHED_MAX_M + 1u) == SCHED_ERR_INVAL);
    assert(sched_shutdown() == SCHED_ERR_STATE); /* 未启动关停 */

    const unsigned rounds[] = {4u, SCHED_MAX_M, 1u, 7u};
    for (unsigned r = 0; r < sizeof(rounds) / sizeof(rounds[0]); r++) {
        const unsigned n = rounds[r];
        assert(sched_start(n) == SCHED_OK);
        assert(sched_m_count() == n);
        assert(sched_p_count() == n);
        assert(wait_parked(n, 2500)); /* 全体 M 阻塞在 park 上，非忙等（上限 5s，防高负载 CI 偶发） */
        assert(sched_start(1) == SCHED_ERR_STATE); /* 运行中双启 */
        assert(sched_shutdown() == SCHED_OK);
        assert(sched_m_count() == 0u);
        assert(sched_m_parked_count() == 0u);
        assert(sched_p_count() == 0u);
        assert(sched_shutdown() == SCHED_ERR_STATE);
    }
    /* 紧凑起停：关停完成立即重启（状态归零验证） */
    for (unsigned r = 0; r < 3u; r++) {
        assert(sched_start(2u) == SCHED_OK);
        assert(wait_parked(2u, 2500));
        assert(sched_shutdown() == SCHED_OK);
    }
}

int main(void)
{
    test_g_init();
    test_runq_edges();
    test_runq_wrap();
    bench_runq();
    test_stack_pool();
    test_runq_concurrent();
    test_m_pool_rounds();
    /* 栈严格配对（R3-2 泄漏审计 low-1）：本用例全部 mmap（栈池用例 + 多轮 M 池的 P 池）都已 munmap。
     * mmap 泄漏 LSan 不报（只跟 malloc），必须靠 gstack 自身的配对计数把关。 */
    assert(gstack_live_count() == 0u);
    printf("SCHED TESTS PASSED (stress=%u, m_rounds=7)\n", STRESS_N);
    return 0;
}
