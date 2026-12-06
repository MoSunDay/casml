#define _POSIX_C_SOURCE 200809L

/*
 * libs/sched T6 work-stealing 压测（R3-2）。ASan+LSan / TSan 下运行（见 tests/run.sh）。
 *
 * 覆盖：
 *  - 4P（nprocs=4）并发 spawn：4 个生产者线程同时 sched_spawn，总量 2e4（每线程 5e3）。每线程用"滞后 join 窗口"
 *    （在飞句柄恒 ≤ JOIN_WINDOW）把存活 G 数压在远低于 G 表（8192）与全局队列（4096）之下——spawn 永不退避耗尽，
 *    压测失败只可能来自调度器本身。每个 G 先 yield 一轮（回本 P 队尾，制造本地 runq 内容与偷取机会），
 *    再原子累加所属生产者的 count / sum。
 *  - 校验和：全部 2e4 个 G join 完成后，每生产者 count == 5e3、sum == 0..4999 之和、总数 == 2e4（不丢不重）。
 *  - 偷取断言（结构性保证，非概率侥幸）：feeder G 在自己的 M 上把 FEEDER_K 个 detached G 入本地 runq 后阻塞
 *    （钉住本 M），这批 G 只能被其它 M 偷走执行 ⇒ sched_steal_count() 必 > 0。连跑 5 轮，每轮都断言。
 *  - 无饿死：每个 P 的执行观测计数 sched_p_exec_count(i) > 0（库内 relaxed 计数，只作观测、不做同步）。
 *  - 收尾：shutdown 后 G / 栈配对归零（LSan 零泄露）、M 池零残留。
 *
 * 注：生产者是非 M 线程（sched_current_m() == NULL），spawn 直入全局队列；本地 runq 的内容由 G yield 回队尾
 * 与 feeder 的本地 spawn 提供——这正是"偷取与本地 pop 并发"（同一 head CAS 竞争）的压测形态。
 */
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <limits.h>
#include <time.h>

#include "sched_internal.h"

#define NPROCS 4u
#define ROUNDS 5u
#define PRODUCERS 4u
#define PER_PROD 5000u
#define TOTAL (PRODUCERS * PER_PROD) /* 2e4：每轮 spawn 的 stress G 总量 */
#define JOIN_WINDOW 64u
#define FEEDER_K 128u

static void nap_100us(void)
{
    const struct timespec ts = {0, 100000L};
    nanosleep(&ts, NULL);
}

/* 测试侧有界轮询：≤30 s 内等到 want（TSan 下 2e4 G 的 ucontext 切换明显变慢，留足余量）；返回是否等到。 */
static int wait_counter(const _Atomic unsigned *c, unsigned want)
{
    int t;

    for (t = 0; t < 300000 && atomic_load(c) != want; t++) {
        nap_100us();
    }
    return atomic_load(c) == want;
}

/* —— 每生产者计数（校验和：count 防丢/防重，sum 防错序错算）—— */
static _Atomic unsigned g_cnt[PRODUCERS];
static _Atomic unsigned g_sum[PRODUCERS];
static _Atomic unsigned g_total;

/* —— feeder：钉住本 M，制造"只能被偷"的本地 runq —— */
static sem_t g_feeder_sem;
static _Atomic unsigned g_feeder_ready;
static _Atomic unsigned g_child_done;

static void entry_stress(void *ctx)
{
    const uintptr_t v = (uintptr_t)ctx;
    const unsigned prod = (unsigned)((v - 1u) / PER_PROD);
    const unsigned seq = (unsigned)((v - 1u) % PER_PROD);

    assert(sched_g_yield() == SCHED_OK); /* 回本 P 队尾：本地 runq 有内容，其它 M 才有得偷 */
    atomic_fetch_add(&g_cnt[prod], 1u);
    atomic_fetch_add(&g_sum[prod], seq);
    atomic_fetch_add(&g_total, 1u);
}

static void entry_child(void *ctx)
{
    (void)ctx;
    atomic_fetch_add(&g_child_done, 1u);
}

static void entry_feeder(void *ctx)
{
    (void)ctx;
    for (unsigned i = 0u; i < FEEDER_K; i++) {
        assert(sched_spawn(entry_child, NULL, NULL) == SCHED_OK); /* detached：入本 M 的本地 runq */
    }
    atomic_store_explicit(&g_feeder_ready, 1u, memory_order_release);
    while (sem_wait(&g_feeder_sem) != 0 && errno == EINTR) {
    } /* 钉住本 M：本地 runq 里的 FEEDER_K 个 G 只能被其它 M 偷走执行 */
}

typedef struct {
    unsigned idx;
} producer_arg_t;

static void *producer_main(void *arg)
{
    const unsigned idx = ((const producer_arg_t *)arg)->idx;
    sched_g_t *h[JOIN_WINDOW];

    for (unsigned i = 0u; i < PER_PROD; i++) {
        if (i >= JOIN_WINDOW) {
            assert(sched_join(h[i % JOIN_WINDOW]) == SCHED_OK); /* 滞后 join：在飞句柄恒 ≤ JOIN_WINDOW */
        }
        assert(sched_spawn(entry_stress, (void *)(uintptr_t)(idx * PER_PROD + i + 1u), &h[i % JOIN_WINDOW]) == SCHED_OK);
    }
    for (unsigned i = PER_PROD - JOIN_WINDOW; i < PER_PROD; i++) {
        assert(sched_join(h[i % JOIN_WINDOW]) == SCHED_OK);
    }
    return NULL;
}

static void run_round(unsigned round, unsigned *min_steals, unsigned *min_exec)
{
    pthread_t th[PRODUCERS];
    producer_arg_t args[PRODUCERS];
    sched_g_t *feeder = NULL;
    unsigned steals;
    unsigned sum_all = 0u;

    atomic_store(&g_total, 0u);
    atomic_store(&g_child_done, 0u);
    atomic_store(&g_feeder_ready, 0u);
    for (unsigned i = 0u; i < PRODUCERS; i++) {
        atomic_store(&g_cnt[i], 0u);
        atomic_store(&g_sum[i], 0u);
    }

    assert(sched_start(NPROCS) == SCHED_OK);
    assert(sched_steal_count() == 0u); /* sched_start 归零 */
    for (unsigned i = 0u; i < NPROCS; i++) {
        assert(sched_p_exec_count(i) == 0u);
    }

    /* 1. feeder 先占住一个 M 并把 FEEDER_K 个 G 塞进自己的本地 runq（结构性保证本轮必有偷取）。 */
    assert(sched_spawn(entry_feeder, NULL, &feeder) == SCHED_OK);
    assert(wait_counter(&g_feeder_ready, 1u));

    /* 2. 4 个生产者线程并发 spawn 2e4 个 G。 */
    for (unsigned i = 0u; i < PRODUCERS; i++) {
        args[i].idx = i;
        assert(pthread_create(&th[i], NULL, producer_main, &args[i]) == 0);
    }
    for (unsigned i = 0u; i < PRODUCERS; i++) {
        assert(pthread_join(th[i], NULL) == 0);
    }

    /* 3. 等 stress G 全部跑完、feeder 的子 G 全部被偷走并执行完（后者只能靠偷取）。 */
    assert(wait_counter(&g_total, TOTAL));
    assert(wait_counter(&g_child_done, FEEDER_K));

    /* 4. 校验和：不丢不重（每生产者精确 5e3 次、精确 0..4999 之和）。 */
    for (unsigned i = 0u; i < PRODUCERS; i++) {
        const unsigned c = atomic_load(&g_cnt[i]);
        const unsigned s = atomic_load(&g_sum[i]);

        assert(c == PER_PROD);
        assert(s == PER_PROD * (PER_PROD - 1u) / 2u);
        sum_all += s;
    }
    assert(atomic_load(&g_total) == TOTAL);
    assert(sum_all == PRODUCERS * PER_PROD * (PER_PROD - 1u) / 2u);

    /* 5. 偷取计数 > 0（结构性：feeder 钉住自己的 M，其本地 runq 只能被其它 M 偷空）。 */
    steals = sched_steal_count();
    assert(steals > 0u);
    if (steals < *min_steals) {
        *min_steals = steals;
    }

    /* 6. 无饿死：每个 P 都执行过 G（含被钉住的那个：它至少执行了 feeder 本身）。 */
    for (unsigned i = 0u; i < NPROCS; i++) {
        const unsigned e = sched_p_exec_count(i);

        assert(e > 0u);
        if (e < *min_exec) {
            *min_exec = e;
        }
    }

    /* 7. 放行 feeder → join → 关停；全部 G DEAD、栈配对归零。 */
    assert(sem_post(&g_feeder_sem) == 0);
    assert(sched_join(feeder) == SCHED_OK);
    assert(sched_shutdown() == SCHED_OK);
    assert(sched_m_count() == 0u && g_live_count() == 0u && gstack_live_count() == 0u);

    printf("steal_test round %u: spawn=%u steals=%u exec=[%u,%u,%u,%u] wakeups=%u recheck_hits=%u\n", round, TOTAL,
           steals, sched_p_exec_count(0u), sched_p_exec_count(1u), sched_p_exec_count(2u),
           sched_p_exec_count(3u), sched_m_wakeups(), sched_m_park_recheck_hits());
}

int main(void)
{
    unsigned min_steals = UINT_MAX;
    unsigned min_exec = UINT_MAX;

    assert(sem_init(&g_feeder_sem, 0, 0) == 0);
    for (unsigned r = 1u; r <= ROUNDS; r++) {
        fprintf(stderr, "steal_test: round %u/%u\n", r, ROUNDS);
        run_round(r, &min_steals, &min_exec);
    }
    assert(sem_destroy(&g_feeder_sem) == 0);
    /* 连跑 ROUNDS 轮：每轮偷取 > 0、每 P 执行 > 0、校验和一致——防单轮侥幸。 */
    assert(min_steals > 0u && min_exec > 0u);
    printf("SCHED STEAL TESTS PASSED (rounds=%u spawn/round=%u min_steals=%u min_exec=%u)\n", ROUNDS, TOTAL,
           min_steals, min_exec);
    return 0;
}
