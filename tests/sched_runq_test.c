#define _POSIX_C_SOURCE 200809L

/*
 * libs/sched runq 多消费者 / steal_half 单元测试（R3-2/T1）。在 ASan+LSan 下运行（见 tests/run.sh）：
 *   - steal_half 顺序语义：非法参 / 空队 / 单元素（n=1 兜底）/ 奇偶长度 / 环绕 / 满队 / dst 非空 /
 *     dst 近满封顶 / dst 全满仍偷 1
 *   - 多消费者并发 pop：多线程同时抢同一 runq 的 head——严格不重复、不丢失、总数守恒，
 *     单线程内序号单调（每个消费者拿到的 head 严格递增）
 *   - steal 并发竞争：生产者持续补货 + 受害者本地 pop + 多偷取者抢同一 head（持续对抗）——
 *     每个 G 恰好各归位一次（守恒）、每线程批内/批间序号严格递增（FIFO）
 * 假 G 指针一律编码为 (sched_g_t *)(uintptr_t)(seq + 1)，永不解引用。
 * 等待一律短休眠退避（测试侧允许），不忙等。编译期断言随 sched_internal.h 生效，此处不重复。
 */
#include <assert.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

#include "sched_internal.h"

static void nap(int us)
{
    struct timespec ts = {us / 1000000, (long)(us % 1000000) * 1000L};
    nanosleep(&ts, NULL);
}

/* 假 G：序号 seq 编码为非空指针，0 号也可区分于 NULL。 */
static sched_g_t *fake_g(unsigned seq)
{
    return (sched_g_t *)(uintptr_t)(seq + 1u);
}

static unsigned fake_seq(const sched_g_t *g)
{
    return (unsigned)((uintptr_t)g - 1u);
}

/* 弹出前 n 个并核对序号为 start..start+n-1（FIFO），随后必须为空。 */
static void drain_seq(sched_runq_t *q, unsigned start, unsigned n)
{
    for (unsigned i = 0u; i < n; i++) {
        const sched_g_t *g = runq_pop(q);
        assert(g != NULL);
        assert(fake_seq(g) == start + i);
    }
    assert(runq_pop(q) == NULL);
}

/* —— steal_half：单线程顺序语义 —— */

static void test_steal_edges(void)
{
    static sched_runq_t victim, dst;
    runq_init(&victim);
    runq_init(&dst);

    assert(steal_half(NULL, &dst) == NULL); /* 非法参 */
    assert(steal_half(&victim, NULL) == NULL);
    assert(steal_half(&victim, &dst) == NULL); /* 空受害者 */
    assert(runq_len(&dst) == 0u);

    assert(runq_push(&victim, fake_g(7)) == SCHED_OK); /* 单元素：len/2 == 0 → 兜底偷 1 */
    assert(steal_half(&victim, &dst) == fake_g(7));
    assert(runq_len(&victim) == 0u && runq_len(&dst) == 0u);

    for (unsigned i = 0; i < 5u; i++) { /* 奇数长度 5：偷 2（首个返回 + 1 入 dst），剩 3 */
        assert(runq_push(&victim, fake_g(100u + i)) == SCHED_OK);
    }
    assert(steal_half(&victim, &dst) == fake_g(100));
    assert(runq_len(&victim) == 3u && runq_len(&dst) == 1u);
    drain_seq(&dst, 101u, 1u);
    drain_seq(&victim, 102u, 3u);

    for (unsigned i = 0; i < 8u; i++) { /* 偶数长度 8：偷 4（首个 + 3 入 dst），剩 4 */
        assert(runq_push(&victim, fake_g(200u + i)) == SCHED_OK);
    }
    assert(steal_half(&victim, &dst) == fake_g(200));
    assert(runq_len(&victim) == 4u && runq_len(&dst) == 3u);
    drain_seq(&dst, 201u, 3u);
    drain_seq(&victim, 204u, 4u);

    /* dst 非空：偷来的追加在既有元素之后 */
    assert(runq_push(&dst, fake_g(300)) == SCHED_OK);
    for (unsigned i = 0; i < 4u; i++) {
        assert(runq_push(&victim, fake_g(10u + i)) == SCHED_OK);
    }
    assert(steal_half(&victim, &dst) == fake_g(10));
    assert(runq_len(&dst) == 2u && runq_len(&victim) == 2u);
    assert(runq_pop(&dst) == fake_g(300) && runq_pop(&dst) == fake_g(11) && runq_pop(&dst) == NULL);
    drain_seq(&victim, 12u, 2u);
}

/* 环绕：让 head 停在环末尾附近再入队，使被偷的一批跨过模边界。 */
static void test_steal_wrap(void)
{
    static sched_runq_t victim, dst;
    runq_init(&victim);
    runq_init(&dst);
    while (atomic_load(&victim.head) % SCHED_MAX_RUNQ_PER_P != SCHED_MAX_RUNQ_PER_P - 3u) {
        assert(runq_push(&victim, fake_g(0)) == SCHED_OK);
        assert(runq_pop(&victim) == fake_g(0));
    }
    for (unsigned i = 0; i < 6u; i++) {
        assert(runq_push(&victim, fake_g(400u + i)) == SCHED_OK);
    }
    assert(steal_half(&victim, &dst) == fake_g(400)); /* 偷 3：400,401,402 跨边界 */
    assert(runq_len(&dst) == 2u && runq_len(&victim) == 3u);
    drain_seq(&dst, 401u, 2u);
    drain_seq(&victim, 403u, 3u);
}

/* 满队 / dst 近满封顶 / dst 全满仍偷 1（首个直接返回，不入 dst）。 */
static void test_steal_capacity(void)
{
    static sched_runq_t victim, dst;
    const unsigned half = SCHED_MAX_RUNQ_PER_P / 2u;
    runq_init(&victim);
    runq_init(&dst);

    for (unsigned i = 0; i < SCHED_MAX_RUNQ_PER_P; i++) { /* 受害者满：偷 128 */
        assert(runq_push(&victim, fake_g(i)) == SCHED_OK);
    }
    assert(runq_push(&victim, fake_g(0)) == SCHED_ERR_FULL); /* 满推专用码 */
    assert(steal_half(&victim, &dst) == fake_g(0));
    assert(runq_len(&victim) == half && runq_len(&dst) == half - 1u);
    drain_seq(&dst, 1u, half - 1u);
    drain_seq(&victim, half, half);

    /* dst 近满：受害者 100 个（本应偷 50），dst 只剩 6 个空位 → 封顶偷 7（首个不入队） */
    for (unsigned i = 0; i < SCHED_MAX_RUNQ_PER_P - 6u; i++) {
        assert(runq_push(&dst, fake_g(1000u + i)) == SCHED_OK);
    }
    for (unsigned i = 0; i < 100u; i++) {
        assert(runq_push(&victim, fake_g(2000u + i)) == SCHED_OK);
    }
    assert(steal_half(&victim, &dst) == fake_g(2000));
    assert(runq_len(&dst) == SCHED_MAX_RUNQ_PER_P); /* 封顶后恰好填满，无丢失 */
    assert(runq_push(&dst, fake_g(0)) == SCHED_ERR_FULL);
    assert(runq_len(&victim) == 93u);
    for (unsigned i = 0; i < SCHED_MAX_RUNQ_PER_P; i++) { /* 既有 250 个在前，偷来的 6 个按序在后 */
        const unsigned want = i < SCHED_MAX_RUNQ_PER_P - 6u ? 1000u + i : 2001u + (i - (SCHED_MAX_RUNQ_PER_P - 6u));
        assert(runq_pop(&dst) == fake_g(want));
    }
    assert(runq_pop(&dst) == NULL);
    drain_seq(&victim, 2007u, 93u);

    /* dst 全满 + 受害者 1 个：room == 1 → 仍偷 1 并直接返回 */
    for (unsigned i = 0; i < SCHED_MAX_RUNQ_PER_P; i++) {
        assert(runq_push(&dst, fake_g(3000u + i)) == SCHED_OK);
    }
    assert(runq_push(&victim, fake_g(4000)) == SCHED_OK);
    assert(steal_half(&victim, &dst) == fake_g(4000));
    assert(runq_len(&victim) == 0u && runq_len(&dst) == SCHED_MAX_RUNQ_PER_P);
    assert(steal_half(&victim, &dst) == NULL); /* 受害者已空：dst 原样不动 */
    assert(runq_len(&dst) == SCHED_MAX_RUNQ_PER_P);
}

/* —— 多消费者并发 pop：不重复不丢失、总数守恒、单线程内序号单调 —— */

#define MC_N 60000u      /* 每轮序号总数 */
#define MC_CONS_MAX 16u
static sched_runq_t g_q;
static sem_t g_gate;
static _Atomic unsigned g_seen[MC_N];
static _Atomic unsigned g_consumed, g_dup, g_bad;

static void *mc_producer(void *arg)
{
    (void)arg;
    for (unsigned v = SCHED_MAX_RUNQ_PER_P; v < MC_N; v++) {
        while (runq_push(&g_q, fake_g(v)) != SCHED_OK) {
            nap(20); /* 满则短休眠退避（测试侧允许） */
        }
    }
    return NULL;
}

static void *mc_consumer(void *arg)
{
    (void)arg;
    uintptr_t last1 = 0u; /* 本线程上次序号 + 1（0 表示尚无） */
    sem_wait(&g_gate);    /* 全体同时放行，制造 head CAS 竞争 */
    for (;;) {
        sched_g_t *g = runq_pop(&g_q);
        if (g == NULL) {
            if (atomic_load_explicit(&g_consumed, memory_order_acquire) == MC_N) {
                return NULL; /* 全部消费完 */
            }
            nap(20);
            continue;
        }
        unsigned seq = fake_seq(g);
        if (seq >= MC_N || (last1 != 0u && seq + 1u <= last1)) {
            atomic_store(&g_bad, 1u); /* 越界或单线程内 head 回退 */
            last1 = seq + 1u;
        } else {
            last1 = seq + 1u;
            if (atomic_fetch_add_explicit(&g_seen[seq], 1u, memory_order_acq_rel) != 0u) {
                atomic_store(&g_dup, 1u); /* 同一 G 被 pop 出两次 */
            }
        }
        atomic_fetch_add_explicit(&g_consumed, 1u, memory_order_release);
    }
}

static void test_pop_mpmc_round(unsigned ncons)
{
    pthread_t prod, cons[MC_CONS_MAX];
    runq_init(&g_q);
    atomic_store(&g_consumed, 0u);
    atomic_store(&g_dup, 0u);
    atomic_store(&g_bad, 0u);
    for (unsigned i = 0; i < MC_N; i++) {
        atomic_store_explicit(&g_seen[i], 0u, memory_order_relaxed);
    }
    for (unsigned v = 0; v < SCHED_MAX_RUNQ_PER_P; v++) { /* 预填满：放行瞬间全体抢同一 head */
        assert(runq_push(&g_q, fake_g(v)) == SCHED_OK);
    }

    assert(pthread_create(&prod, NULL, mc_producer, NULL) == 0);
    for (unsigned i = 0; i < ncons; i++) {
        assert(pthread_create(&cons[i], NULL, mc_consumer, NULL) == 0);
    }
    for (unsigned i = 0; i < ncons; i++) {
        assert(sem_post(&g_gate) == 0);
    }
    assert(pthread_join(prod, NULL) == 0);
    for (unsigned i = 0; i < ncons; i++) {
        assert(pthread_join(cons[i], NULL) == 0);
    }

    assert(atomic_load(&g_consumed) == MC_N); /* 不丢 */
    assert(atomic_load(&g_dup) == 0u);        /* 不重 */
    assert(atomic_load(&g_bad) == 0u);
    assert(runq_len(&g_q) == 0u && runq_pop(&g_q) == NULL);
    for (unsigned i = 0; i < MC_N; i++) {
        assert(atomic_load(&g_seen[i]) == 1u); /* 每个 G 恰好一次 */
    }
}

static void test_pop_mpmc(void)
{
    const unsigned cons[] = {2u, 4u, 8u, MC_CONS_MAX};
    for (unsigned r = 0; r < sizeof(cons) / sizeof(cons[0]); r++) {
        test_pop_mpmc_round(cons[r]);
    }
}

/* —— steal 并发竞争：生产者持续入队、受害者本地 pop、多偷取者抢同一 head（持续对抗） —— */

#define ST_THIEVES 8u
#define ST_ROUNDS 5u
#define ST_TOTAL 20000u /* 每轮序号总数 */
static sched_runq_t g_victim, g_dst[ST_THIEVES];
static _Atomic unsigned g_st_seen[ST_TOTAL];
static _Atomic unsigned g_st_consumed, g_st_bad, g_st_steals;

/* 守恒登记：同一序号记两次或越界即 bad；consumed 是全局"已归位"计数，到 ST_TOTAL 全员收工。 */
static void st_record(unsigned seq)
{
    if (seq >= ST_TOTAL ||
        atomic_fetch_add_explicit(&g_st_seen[seq], 1u, memory_order_acq_rel) != 0u) {
        atomic_store(&g_st_bad, 1u);
    }
    atomic_fetch_add_explicit(&g_st_consumed, 1u, memory_order_release);
}

/* 单线程内序号必须严格递增（偷取批内 FIFO、批间 head 单调；owner 的 pop 同理）。 */
static void st_record_ordered(unsigned seq, uintptr_t *last1)
{
    if (*last1 != 0u && seq + 1u <= *last1) {
        atomic_store(&g_st_bad, 1u);
    }
    *last1 = seq + 1u;
    st_record(seq);
}

static void *st_producer(void *arg)
{
    (void)arg;
    sem_wait(&g_gate);
    for (unsigned v = 0; v < ST_TOTAL; v++) {
        while (runq_push(&g_victim, fake_g(v)) != SCHED_OK) {
            nap(20); /* 满则短休眠退避 */
        }
    }
    return NULL;
}

static void *st_owner(void *arg)
{
    (void)arg;
    uintptr_t last1 = 0u;
    sem_wait(&g_gate);
    while (atomic_load_explicit(&g_st_consumed, memory_order_acquire) < ST_TOTAL) {
        sched_g_t *g = runq_pop(&g_victim); /* 受害者本地 pop：与偷取者同一 head CAS 路径 */
        if (g == NULL) {
            nap(20);
            continue;
        }
        st_record_ordered(fake_seq(g), &last1);
    }
    return NULL;
}

static void *st_thief(void *arg)
{
    sched_runq_t *dst = &g_dst[(unsigned)(uintptr_t)arg];
    uintptr_t last1 = 0u;
    sem_wait(&g_gate);
    while (atomic_load_explicit(&g_st_consumed, memory_order_acquire) < ST_TOTAL) {
        sched_g_t *g = steal_half(&g_victim, dst);
        if (g == NULL) {
            nap(20); /* 空或竞争落败：库语义不重试狂抢，调用方退避后再来 */
            continue;
        }
        atomic_fetch_add(&g_st_steals, 1u);
        st_record_ordered(fake_seq(g), &last1);
        sched_g_t *r;
        while ((r = runq_pop(dst)) != NULL) { /* 取回本批其余（dst 唯一生产者是自己） */
            st_record_ordered(fake_seq(r), &last1);
        }
    }
    return NULL;
}

static void test_steal_contended(void)
{
    pthread_t prod, owner, th[ST_THIEVES];
    atomic_store(&g_st_bad, 0u);
    atomic_store(&g_st_steals, 0u);
    for (unsigned r = 0; r < ST_ROUNDS; r++) {
        runq_init(&g_victim);
        atomic_store(&g_st_consumed, 0u);
        for (unsigned t = 0; t < ST_THIEVES; t++) {
            runq_init(&g_dst[t]);
        }
        for (unsigned i = 0; i < ST_TOTAL; i++) {
            atomic_store_explicit(&g_st_seen[i], 0u, memory_order_relaxed);
        }
        assert(pthread_create(&prod, NULL, st_producer, NULL) == 0);
        assert(pthread_create(&owner, NULL, st_owner, NULL) == 0);
        for (unsigned t = 0; t < ST_THIEVES; t++) {
            assert(pthread_create(&th[t], NULL, st_thief, (void *)(uintptr_t)t) == 0);
        }
        for (unsigned t = 0; t < ST_THIEVES + 2u; t++) {
            assert(sem_post(&g_gate) == 0);
        }
        assert(pthread_join(prod, NULL) == 0);
        assert(pthread_join(owner, NULL) == 0);
        for (unsigned t = 0; t < ST_THIEVES; t++) {
            assert(pthread_join(th[t], NULL) == 0);
        }

        assert(atomic_load(&g_st_consumed) == ST_TOTAL); /* 不丢 */
        assert(atomic_load(&g_st_bad) == 0u);            /* 不重、不乱序 */
        assert(runq_len(&g_victim) == 0u && runq_pop(&g_victim) == NULL);
        for (unsigned i = 0; i < ST_TOTAL; i++) {
            assert(atomic_load(&g_st_seen[i]) == 1u); /* 每个 G 恰好归位一次 */
        }
        for (unsigned t = 0; t < ST_THIEVES; t++) {
            assert(runq_len(&g_dst[t]) == 0u); /* 偷取者已取空自己的 dst */
        }
    }
    printf("steal contended: rounds=%u total=%u thieves=%u steals=%u\n",
           ST_ROUNDS, ST_ROUNDS * ST_TOTAL, ST_THIEVES, atomic_load(&g_st_steals));
}

int main(void)
{
    assert(sem_init(&g_gate, 0, 0) == 0);
    test_steal_edges();
    test_steal_wrap();
    test_steal_capacity();
    test_pop_mpmc();
    test_steal_contended();
    assert(sem_destroy(&g_gate) == 0);
    printf("SCHED RUNQ TESTS PASSED (mpmc_n=%u, consumers=2/4/8/%u; steal_rounds=%u)\n",
           MC_N, MC_CONS_MAX, ST_ROUNDS);
    return 0;
}
