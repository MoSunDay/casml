#define _POSIX_C_SOURCE 200809L

/*
 * libs/sched 全局队列 + 唤醒机制单元测试（R3-2/T2）。在 ASan+LSan 下运行（见 tests/run.sh）：
 *   - 全局队列边界：未 init / NULL 参 / 重复 init / 空弹 / FIFO / 非空拒绝销毁 / 销毁后可重建
 *   - 满队：灌满 SCHED_MAX_GLOMQ 后 push 得 SCHED_ERR_FULL；取空后可复用（环绕多轮仍 FIFO）
 *   - 1:1 FIFO：单生产者单消费者全序一致（N > 容量，跨多轮环绕）
 *   - MPMC：4 生产者 × N 入队 + 4 消费者出队——严格计数守恒（不丢不重、每条目恰一次）、
 *     单消费者内"同生产者序号严格递增"（vyukov 队列的 FIFO-per-producer 投影）
 *   - 唤醒：n 个 M park 后 sched_wake_one 逐次认领，parked 回落可观测、wakeups 精确递增
 *     （每次认领恰对应一次 sem_wait 返回 ⇒ 零丢失唤醒），超时保护防挂死
 * 假 G 指针编码为 (sched_g_t *)(uintptr_t)(v + 1)，永不解引用。
 * 等待一律短休眠轮询（测试侧允许，库侧零忙等），全部轮询带尝试上限。
 */
#include <assert.h>
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

#include "sched_internal.h"

#define GQ_NP 4u         /* 生产者数 */
#define GQ_NC 4u         /* 消费者数 */
#define GQ_PER 20000u    /* 每生产者条目数 */
#define GQ_TOTAL (GQ_NP * GQ_PER)

static void nap(int us)
{
    struct timespec ts = {us / 1000000, (long)(us % 1000000) * 1000L};
    nanosleep(&ts, NULL);
}

/* 假 G：值 v 编码为非空指针（0 号也区别于 NULL）。 */
static sched_g_t *fake_g(unsigned v)
{
    return (sched_g_t *)(uintptr_t)(v + 1u);
}

static unsigned fake_v(const sched_g_t *g)
{
    return (unsigned)((uintptr_t)g - 1u);
}

/* —— 边界：生命周期 / NULL 参 / FIFO / 非空销毁 —— */

static void test_gq_edges(void)
{
    static sched_g_t g1, g2;

    assert(sched_globalq_push(NULL) == SCHED_ERR_INVAL);
    assert(sched_globalq_push(fake_g(0)) == SCHED_ERR_STATE); /* 未 init */
    assert(sched_globalq_pop() == NULL);
    assert(sched_globalq_destroy() == SCHED_ERR_STATE);       /* 未 init 就销毁 */
    assert(sched_globalq_len() == 0u);

    assert(sched_globalq_init() == SCHED_OK);
    assert(sched_globalq_init() == SCHED_ERR_STATE); /* 重复 init */

    for (unsigned i = 0u; i < 8u; i++) {
        assert(sched_globalq_push(fake_g(i)) == SCHED_OK);
    }
    assert(sched_globalq_len() == 8u);
    for (unsigned i = 0u; i < 8u; i++) {
        assert(fake_v(sched_globalq_pop()) == i); /* FIFO */
    }
    assert(sched_globalq_pop() == NULL);
    assert(sched_globalq_len() == 0u);

    assert(sched_globalq_push(&g1) == SCHED_OK); /* 真实 G 指针同样入队 */
    assert(sched_globalq_pop() == &g1);
    assert(sched_globalq_push(&g2) == SCHED_OK);
    assert(sched_globalq_destroy() == SCHED_ERR_STATE); /* 非空：G 不得随队列丢失 */
    assert(sched_globalq_pop() == &g2);
    assert(sched_globalq_destroy() == SCHED_OK);
    assert(sched_globalq_destroy() == SCHED_ERR_STATE);

    assert(sched_globalq_init() == SCHED_OK); /* 销毁后可重建且状态干净 */
    assert(sched_globalq_push(fake_g(7)) == SCHED_OK);
    assert(fake_v(sched_globalq_pop()) == 7u);
    assert(sched_globalq_destroy() == SCHED_OK);
}

/* —— 环绕 + 满队：灌满 4096 后 push 得 SCHED_ERR_FULL，取空后可复用 —— */

static void test_gq_wrap_full(void)
{
    unsigned push_seq = 0u, pop_seq = 0u;

    assert(sched_globalq_init() == SCHED_OK);
    /* 交错推弹跨多轮模边界：FIFO 不丢不乱 */
    for (unsigned i = 0u; i < 3u * SCHED_MAX_GLOMQ + 17u; i++) {
        assert(sched_globalq_push(fake_g(push_seq++)) == SCHED_OK);
        if (i % 3u == 0u) {
            assert(fake_v(sched_globalq_pop()) == pop_seq++);
        }
        if (i % 64u == 0u && sched_globalq_len() > 0u) {
            while (sched_globalq_pop() != NULL) {
                pop_seq++;
            }
        }
    }
    while (sched_globalq_pop() != NULL) {
        pop_seq++;
    }
    assert(push_seq == pop_seq && sched_globalq_len() == 0u);

    /* 满队：专用错误码 + 长度不变 */
    for (unsigned i = 0u; i < SCHED_MAX_GLOMQ; i++) {
        assert(sched_globalq_push(fake_g(i)) == SCHED_OK);
    }
    assert(sched_globalq_len() == SCHED_MAX_GLOMQ);
    assert(sched_globalq_push(fake_g(0)) == SCHED_ERR_FULL);
    assert(sched_globalq_len() == SCHED_MAX_GLOMQ);
    /* 取一推一：环滚动，仍严格 FIFO */
    assert(fake_v(sched_globalq_pop()) == 0u);
    assert(sched_globalq_push(fake_g(SCHED_MAX_GLOMQ)) == SCHED_OK);
    for (unsigned i = 1u; i <= SCHED_MAX_GLOMQ; i++) {
        assert(fake_v(sched_globalq_pop()) == i);
    }
    assert(sched_globalq_pop() == NULL);
    assert(sched_globalq_len() == 0u);
    /* 取空后可复用 */
    assert(sched_globalq_push(fake_g(99)) == SCHED_OK);
    assert(fake_v(sched_globalq_pop()) == 99u);
    assert(sched_globalq_destroy() == SCHED_OK);
}

/* —— 1:1 FIFO：单生产者单消费者全序一致（N > 容量） —— */

#define SPSC_N (3u * SCHED_MAX_GLOMQ + 123u)
static _Atomic unsigned g_spsc_popped;

static void *spsc_producer(void *arg)
{
    (void)arg;
    for (unsigned i = 0u; i < SPSC_N; i++) {
        while (sched_globalq_push(fake_g(i)) != SCHED_OK) {
            nap(20); /* 队满：测试侧短休眠退避（库侧退避属 T3/T4） */
        }
    }
    return NULL;
}

static void *spsc_consumer(void *arg)
{
    (void)arg;
    unsigned i = 0u;
    while (i < SPSC_N) {
        const sched_g_t *g = sched_globalq_pop();
        if (g == NULL) {
            nap(20);
            continue;
        }
        if (fake_v(g) != i) {
            atomic_store(&g_spsc_popped, UINT32_MAX); /* 顺序错：哨兵 */
            break;
        }
        i++;
    }
    atomic_store(&g_spsc_popped, i);
    return NULL;
}

static void test_gq_spsc(void)
{
    pthread_t prod, cons;
    assert(sched_globalq_init() == SCHED_OK);
    atomic_store(&g_spsc_popped, 0u);
    assert(pthread_create(&prod, NULL, spsc_producer, NULL) == 0);
    assert(pthread_create(&cons, NULL, spsc_consumer, NULL) == 0);
    assert(pthread_join(prod, NULL) == 0);
    assert(pthread_join(cons, NULL) == 0);
    assert(atomic_load(&g_spsc_popped) == SPSC_N); /* 全序一致：0,1,...,N-1 */
    assert(sched_globalq_len() == 0u);
    assert(sched_globalq_destroy() == SCHED_OK);
}

/* —— MPMC：多生产多消费，严格计数守恒 + 单消费者内同生产者序号严格递增 —— */

static _Atomic unsigned g_seen[GQ_TOTAL];
static _Atomic unsigned g_consumed, g_dup, g_bad;

static void *gq_producer(void *arg)
{
    const unsigned pid = (unsigned)(uintptr_t)arg;
    for (unsigned i = 0u; i < GQ_PER; i++) {
        while (sched_globalq_push(fake_g(pid * GQ_PER + i)) != SCHED_OK) {
            nap(20);
        }
    }
    return NULL;
}

static void *gq_consumer(void *arg)
{
    unsigned next_min[GQ_NP]; /* 每生产者"下一个不得小于"的序号 */
    (void)arg;
    for (unsigned i = 0u; i < GQ_NP; i++) {
        next_min[i] = 0u;
    }
    for (;;) {
        if (atomic_load_explicit(&g_consumed, memory_order_acquire) >= GQ_TOTAL) {
            break;
        }
        const sched_g_t *g = sched_globalq_pop();
        if (g == NULL) {
            nap(20);
            continue;
        }
        const unsigned v = fake_v(g);
        const unsigned pid = v / GQ_PER;
        const unsigned idx = v % GQ_PER;
        if (idx < next_min[pid]) { /* 同生产者序号回退 = FIFO 被破坏 */
            atomic_store(&g_bad, 1u);
        }
        next_min[pid] = idx + 1u;
        if (atomic_exchange_explicit(&g_seen[v], 1u, memory_order_acq_rel) != 0u) {
            atomic_store(&g_dup, 1u); /* 同一 G 被 pop 出两次 */
        }
        atomic_fetch_add_explicit(&g_consumed, 1u, memory_order_release);
    }
    return NULL;
}

static void test_gq_mpmc(void)
{
    pthread_t prod[GQ_NP], cons[GQ_NC];

    assert(sched_globalq_init() == SCHED_OK);
    atomic_store(&g_consumed, 0u);
    atomic_store(&g_dup, 0u);
    atomic_store(&g_bad, 0u);
    for (unsigned v = 0u; v < GQ_TOTAL; v++) {
        atomic_store_explicit(&g_seen[v], 0u, memory_order_relaxed);
    }
    for (unsigned i = 0u; i < GQ_NP; i++) {
        assert(pthread_create(&prod[i], NULL, gq_producer, (void *)(uintptr_t)i) == 0);
    }
    for (unsigned i = 0u; i < GQ_NC; i++) {
        assert(pthread_create(&cons[i], NULL, gq_consumer, NULL) == 0);
    }
    for (unsigned i = 0u; i < GQ_NP; i++) {
        assert(pthread_join(prod[i], NULL) == 0);
    }
    for (unsigned i = 0u; i < GQ_NC; i++) {
        assert(pthread_join(cons[i], NULL) == 0);
    }
    assert(atomic_load(&g_consumed) == GQ_TOTAL); /* 不丢 */
    assert(atomic_load(&g_dup) == 0u);            /* 不重 */
    assert(atomic_load(&g_bad) == 0u);            /* FIFO-per-producer 不乱 */
    assert(sched_globalq_len() == 0u && sched_globalq_pop() == NULL);
    for (unsigned v = 0u; v < GQ_TOTAL; v++) {
        assert(atomic_load(&g_seen[v]) == 1u); /* 每条目恰好一次 */
    }
    assert(sched_globalq_destroy() == SCHED_OK);
}

/* —— 唤醒：n 个 M park → sched_wake_one 认领 → parked 回落 + wakeups 精确递增 —— */

static int wait_parked(unsigned want, int tries)
{
    for (int i = 0; i < tries && sched_m_parked_count() != want; i++) {
        nap(2000);
    }
    return sched_m_parked_count() == want;
}

static int wait_wakeups(unsigned want, int tries)
{
    for (int i = 0; i < tries && sched_m_wakeups() < want; i++) {
        nap(200);
    }
    return sched_m_wakeups() >= want;
}

static void test_wake_round(unsigned nms)
{
    assert(sched_start(nms) == SCHED_OK);
    assert(wait_parked(nms, 2500)); /* 全体 M 阻塞在 park 上 */

    const unsigned w0 = sched_m_wakeups();
    assert(sched_m_parked_low() == UINT_MAX); /* 尚无 M 醒来：低水位未写入 */
    unsigned claims = 0u;
    for (unsigned i = 0u; i < 512u; i++) {
        const int r = sched_wake_one();
        assert(r == 0 || r == 1);
        claims += (unsigned)r;
        if (i % 64u == 0u) {
            nap(200); /* 给 M 重新 park 的窗口：下一轮又能认领（持续制造唤醒事件） */
        }
    }
    assert(claims > 0u);
    /* 每次成功认领恰对应一次 sem_wait 返回：认领 CAS 独占 ⇒ 一 M 一 park 至多一次。 */
    assert(wait_wakeups(w0 + claims, 2500));
    assert(sched_m_wakeups() == w0 + claims); /* 不多不少：零丢失、零惊群重复唤醒 */
    /* parked 确实回落过：低水位由 M 在 parked-- 处记录（M 醒后立刻重新 park，瞬时值
     * 仅百纳秒级窗口，直接采样不可靠，故用库侧低水位做可观测断言）。 */
    assert(sched_m_parked_low() < nms);
    assert(wait_parked(nms, 2500));           /* 全部重新 park：零忙等仍成立 */

    assert(sched_shutdown() == SCHED_OK);
    assert(sched_m_count() == 0u && sched_m_parked_count() == 0u);
}

static void test_wake(void)
{
    assert(sched_wake_one() == 0); /* 未启动：无 M 可唤醒 */
    test_wake_round(1u);
    test_wake_round(4u);
    test_wake_round(8u);
    assert(sched_wake_one() == 0); /* 关停后：无 M 可唤醒 */
}

int main(void)
{
    test_gq_edges();
    test_gq_wrap_full();
    test_gq_spsc();
    test_gq_mpmc();
    test_wake();
    printf("SCHED GLOBALQ TESTS PASSED (mpmc=%u x %u, spsc=%u, cap=%u)\n",
           GQ_NP, GQ_PER, SPSC_N, SCHED_MAX_GLOMQ);
    return 0;
}
