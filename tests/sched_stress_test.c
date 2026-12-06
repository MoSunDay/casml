#define _DEFAULT_SOURCE

/*
 * libs/sched T7 1e5 并发冒烟（R3-2 §2 验收第 2 条）。ASan+LSan / TSan 下运行（见 tests/run.sh）。
 *
 * 覆盖：
 *  - 阶段 1（1e5 混合冒烟，4P）：4 个非 M 生产者线程各 spawn 2.5e4 个 G，joinable / detached 按 seq%4 混合（3:1）。
 *    每 G 对固定序列做可复现小计算（work_hash：8 轮 LCG 混合，纯函数）、原子累加所属生产者的 count / sum、
 *    yield 0..3 轮（回本 P 队尾）。结束双守恒：每生产者 count == 2.5e4（join / detached 分项各精确）、
 *    sum == 参考侧逐项之和；总数 == 1e5、总和 == Σ 期望。
 *  - 在飞约束（存活 G 恒 ≤ SCHED_MAX_G = 8192，结构性而非概率）：joinable 走"滞后 join 窗口"（每生产者未 join 句柄
 *    ≤ JOIN_WINDOW）；detached 走"信号量在飞窗口"（每生产者 spawn-未完成 ≤ DETACHED_WINDOW，G 末尾 sem_post 归还名额，
 *    生产者 sem_wait 阻塞——零轮询）。故阶段 1 存活 G ≤ 4×(64+64) + 收尾过渡，与队列容量无关，编译期锁定 < 表容量。
 *  - 阶段 2（spawn 风暴 → SCHED_ERR_FULL + 有界退避重试路径，库内既有、不绕过）：4 个 blocker G 各钉住一个 M
 *    （阻塞在 sem_wait），4 个生产者再 spawn 8e3 个 detached G。全局队列容量 4096 < 8e3 且无人消费 ⇒ 必有 spawn
 *    以 SCHED_ERR_FULL 返回（库内：有界递增退避 8 次后 FULL）；测试按契约"调用方重试"（spawn_retry：有界次数 + 有界
 *    休眠）。观测到 ≥ STORM_FULL_MIN 次 FULL 后放行 blocker，队列排空、重试全部成功，风暴 G 同样双守恒校验。
 *  - 观察点：每 2e4 spawn 打一行进度（stderr）并采样 g_live_count()（断言 ≤ 在飞上界）；每阶段关停前断言每 P exec 计数递增。
 *  - 无死锁：两阶段正常完成即证（tests/run.sh 以 timeout 兜底，卡死 ⇒ 124 显式红）；每阶段 shutdown 后 G 表 / 栈
 *    mmap-munmap 配对归零（库内观测计数）、M 池零残留，LSan 零报告。
 * 注：生产者是非 M 线程（sched_current_m() == NULL），spawn 直入全局队列；本地 runq 的内容由 G yield 回队尾提供。
 */
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

#include "sched_internal.h"

#define NPROCS 4u
#define PRODUCERS 4u
#define PER_PROD 25000u
#define TOTAL (PRODUCERS * PER_PROD) /* 1e5：阶段 1 创建 / 切换 / 回收的 G 总量 */
#define JOIN_WINDOW 64u              /* 每生产者 joinable 在飞句柄上限（滞后 join） */
#define DETACHED_WINDOW 64u          /* 每生产者 detached 在飞上限（信号量名额） */
#define MIX_DETACHED_EVERY 4u        /* seq % 4 == 0 → detached（25%），其余 joinable（75%） */
#define PROGRESS_EVERY 20000u
#define STORM_PER_PROD 2000u
#define STORM_TOTAL (PRODUCERS * STORM_PER_PROD) /* 8e3 > SCHED_MAX_GLOMQ(4096)：结构性触发 SCHED_ERR_FULL */
#define STORM_FULL_MIN 16u                      /* 放行 blocker 前至少观测到的 FULL 次数（≈4 轮退避重试） */
#define SPAWN_RETRY_MAX 1000u                    /* 调用方重试上限（每次 sched_spawn 内部已含 ≤13 ms 有界退避） */

/* 在飞上界（结构性，编译期锁定 < SCHED_MAX_G）。阶段 1 存活 G = 未 join 的 joinable 句柄（≤ JOIN_WINDOW/生产者）
 * + 未归还名额的 detached（≤ DETACHED_WINDOW/生产者）+ 收尾过渡（sem_post 已发、DEAD 收尾未完成：每 M 至多 1）
 * + spawn 中未入队的 G（每生产者至多 1）；阶段 2 存活 G = 全局队列满载 + 本地 runq（yield 回队尾）+ blocker + 过渡。 */
#define PHASE1_LIVE_BOUND (PRODUCERS * (JOIN_WINDOW + DETACHED_WINDOW) + 4u * NPROCS)
#define PHASE2_LIVE_BOUND (SCHED_MAX_GLOMQ + NPROCS * SCHED_MAX_RUNQ_PER_P + 4u * NPROCS)
_Static_assert(PHASE1_LIVE_BOUND < SCHED_MAX_G, "phase-1 in-flight bound must stay under the G table");
_Static_assert(PHASE2_LIVE_BOUND < SCHED_MAX_G, "phase-2 in-flight bound must stay under the G table");
_Static_assert(STORM_TOTAL > SCHED_MAX_GLOMQ, "storm must exceed the global queue capacity to force SCHED_ERR_FULL");

static void nap_100us(void)
{
    const struct timespec ts = {0, 100000L};
    nanosleep(&ts, NULL); /* 有界休眠（非忙等） */
}

/* 测试侧有界轮询（仅等观测计数到位，不做同步）：≤ 20 s（200000 × 100 µs）；返回是否等到（调用方断言红）。 */
static int wait_counter(const _Atomic unsigned *c, unsigned want)
{
    int t;

    for (t = 0; t < 200000 && atomic_load(c) != want; t++) {
        nap_100us();
    }
    return atomic_load(c) == want;
}

/* —— 固定序列上的可复现小计算（纯函数；参考侧用同一函数逐项求和作期望值）—— */
static unsigned work_hash(unsigned prod, unsigned seq)
{
    unsigned h = seq * 2654435761u + prod * 40503u + 0x9e3779b9u; /* 固定种子：可复现 */

    for (unsigned k = 0u; k < 8u; k++) {
        h = h * 1664525u + 1013904223u;
        h ^= h >> 13u;
    }
    return h;
}

static uint64_t expected_sum(unsigned prod, unsigned base, unsigned n)
{
    uint64_t s = 0u;

    for (unsigned i = 0u; i < n; i++) { /* 参考侧逐项求和（与 G 侧同一纯函数），O(n) 一次性 */
        s += work_hash(prod, base + i);
    }
    return s;
}

static unsigned exec_sum(void)
{
    unsigned s = 0u;

    for (unsigned i = 0u; i < NPROCS; i++) { /* 每 P 执行次数之和（阶段内单调递增的观测量） */
        s += sched_p_exec_count(i);
    }
    return s;
}

/* —— 共享观测计数（全部原子；G 侧只累加，校验在读侧 happens-before 之后进行）—— */
static _Atomic unsigned g_cnt[PRODUCERS]; /* 每 G 一次 */
static _Atomic uint64_t g_sum[PRODUCERS]; /* work_hash 之和 */
static _Atomic unsigned g_join[PRODUCERS]; /* joinable 分项计数 */
static _Atomic unsigned g_det[PRODUCERS];  /* detached 分项计数 */
static _Atomic unsigned g_total;
static _Atomic unsigned g_spawned;   /* 进度打印用 */
static _Atomic unsigned g_full_hits; /* spawn_retry 观测到的 SCHED_ERR_FULL 次数 */

typedef struct {
    unsigned idx;      /* 生产者编号 */
    unsigned max_live; /* 生产者私有：进度点采样的 g_live_count() 最大值 */
} producer_arg_t;

static void progress(producer_arg_t *arg, unsigned every)
{
    const unsigned n = atomic_fetch_add(&g_spawned, 1u) + 1u;
    const unsigned live = g_live_count(); /* 采样：断言用上界见 PHASE*_LIVE_BOUND */
    if (live > arg->max_live) {
        arg->max_live = live;
    }
    if (n % every == 0u) {
        fprintf(stderr, "stress: spawned=%u live=%u exec=%u steals=%u parked=%u full_hits=%u\n", n, live, exec_sum(),
                sched_steal_count(), sched_m_parked_count(), atomic_load(&g_full_hits));
    }
}

/* 调用方重试（库契约：G 表满 / 两级队列皆满 → sched_spawn 内部有界退避后返回 SCHED_ERR_FULL，调用方重试）：
 * 每次重试前有界休眠（backoff.h，非忙等），上限 SPAWN_RETRY_MAX 次，耗尽即 assert 红——不绕过 FULL 路径。 */
static sched_g_t *spawn_retry(sched_g_entry entry, void *ctx, int joinable)
{
    sched_g_t *h = NULL;

    for (unsigned k = 0u;; k++) { /* k = 已重试次数；FULL 以外的错误码即库 bug */
        const int rc = sched_spawn(entry, ctx, joinable ? &h : NULL);

        if (rc == SCHED_OK) {
            return h;
        }
        assert(rc == SCHED_ERR_FULL);
        assert(k < SPAWN_RETRY_MAX);
        atomic_fetch_add(&g_full_hits, 1u);
        sched_backoff_sleep(sched_backoff_ns(k, 100000u, 1600000u));
    }
}

static void reset_counters(void)
{
    atomic_store(&g_total, 0u);
    atomic_store(&g_spawned, 0u);
    atomic_store(&g_full_hits, 0u);
    for (unsigned p = 0u; p < PRODUCERS; p++) { /* 每阶段从零起算 */
        atomic_store(&g_cnt[p], 0u);
        atomic_store(&g_sum[p], 0u);
        atomic_store(&g_join[p], 0u);
        atomic_store(&g_det[p], 0u);
    }
}

/* 双守恒校验：每生产者 count / sum / 分项精确；总数 == PRODUCERS*n、总和 == Σ 期望。 */
static void verify_conservation(const char *tag, unsigned base, unsigned n, int mixed)
{
    uint64_t sum_all = 0u;
    uint64_t exp_all = 0u; /* 总和守恒：Σ 实测 == Σ 期望 */
    for (unsigned p = 0u; p < PRODUCERS; p++) {
        const unsigned c = atomic_load(&g_cnt[p]);
        const uint64_t s = atomic_load(&g_sum[p]);
        const uint64_t e = expected_sum(p, base, n);

        assert(c == n && s == e);
        if (mixed) {
            assert(atomic_load(&g_join[p]) == n - n / MIX_DETACHED_EVERY);
            assert(atomic_load(&g_det[p]) == n / MIX_DETACHED_EVERY);
        }
        sum_all += s;
        exp_all += e;
        fprintf(stderr, "stress: %s prod%u count=%u join=%u det=%u sum=0x%016llx\n", tag, p, c,
                atomic_load(&g_join[p]), atomic_load(&g_det[p]), (unsigned long long)s);
    }
    assert(atomic_load(&g_total) == PRODUCERS * n);
    assert(sum_all == exp_all);
}

/* 关停后配对归零（复用库内观测计数）：M 池 / P 池零残留、G 表全回收、栈 mmap-munmap 严格配对。 */
static void assert_paired_zero(void)
{
    assert(sched_m_count() == 0u && sched_p_count() == 0u);
    assert(g_live_count() == 0u);
    assert(gstack_live_count() == 0u && gstack_mmap_count() == gstack_munmap_count());
}

/* ============ 阶段 1：1e5 混合冒烟 ============ */

static sem_t g_det_slots[PRODUCERS]; /* detached 在飞名额：初值 DETACHED_WINDOW，G 末尾 sem_post 归还 */

static void entry_stress(void *ctx)
{
    const unsigned id = (unsigned)((uintptr_t)ctx - 1u);
    const unsigned prod = id / PER_PROD;
    const unsigned seq = id % PER_PROD;
    const unsigned yields = (seq % 16u) / MIX_DETACHED_EVERY; /* 0..3，与 detached 位不相关 */
    for (unsigned r = 0u; r < yields; r++) { /* yield 若干轮：让出 → 回本 P 队尾 → 被任意 M 恢复 */
        assert(sched_g_yield() == SCHED_OK); /* 回本 P 队尾 */
    }
    atomic_fetch_add(&g_cnt[prod], 1u);
    atomic_fetch_add(&g_sum[prod], (uint64_t)work_hash(prod, seq));
    if (seq % MIX_DETACHED_EVERY == 0u) {
        atomic_fetch_add(&g_det[prod], 1u);
        atomic_fetch_add(&g_total, 1u);
        assert(sem_post(&g_det_slots[prod]) == 0); /* 末尾归还名额：此后本 G 只剩 DEAD 收尾 */
    } else {
        atomic_fetch_add(&g_join[prod], 1u);
        atomic_fetch_add(&g_total, 1u);
    }
}

static void *producer_main(void *argp)
{
    producer_arg_t *arg = argp;
    const unsigned idx = arg->idx;
    sched_g_t *h[JOIN_WINDOW];
    unsigned nj = 0u;                             /* 已 spawn 的 joinable 数 */
    for (unsigned i = 0u; i < PER_PROD; i++) { /* 混合：i%4==0 detached，其余 joinable */
        void *ctx = (void *)(uintptr_t)(idx * PER_PROD + i + 1u);

        if (i % MIX_DETACHED_EVERY == 0u) {
            while (sem_wait(&g_det_slots[idx]) != 0 && errno == EINTR) {
            } /* detached 在飞窗口：阻塞，零轮询 */
            (void)spawn_retry(entry_stress, ctx, 0);
        } else {
            if (nj >= JOIN_WINDOW) {
                assert(sched_join(h[nj % JOIN_WINDOW]) == SCHED_OK); /* 滞后 join：在飞句柄恒 ≤ JOIN_WINDOW */
            }
            h[nj % JOIN_WINDOW] = spawn_retry(entry_stress, ctx, 1);
            nj++;
        }
        progress(arg, PROGRESS_EVERY);
    }
    for (unsigned k = (nj > JOIN_WINDOW) ? nj - JOIN_WINDOW : 0u; k < nj; k++) {
        assert(sched_join(h[k % JOIN_WINDOW]) == SCHED_OK); /* 尾窗 */
    }
    return NULL;
}

static void phase1_smoke(void)
{
    pthread_t th[PRODUCERS];
    producer_arg_t args[PRODUCERS];
    unsigned max_live = 0u; /* 各生产者采样最大值的最大者 */
    reset_counters();
    assert(sched_start(NPROCS) == SCHED_OK);
    for (unsigned p = 0u; p < PRODUCERS; p++) {
        assert(sem_init(&g_det_slots[p], 0, DETACHED_WINDOW) == 0); /* 在飞名额 = 窗口大小 */
    }
    assert(exec_sum() == 0u); /* sched_start 归零：阶段起点 */
    for (unsigned p = 0u; p < PRODUCERS; p++) { /* 4 个非 M 生产者并发 spawn（直入全局队列） */
        args[p].idx = p;
        args[p].max_live = 0u;
        assert(pthread_create(&th[p], NULL, producer_main, &args[p]) == 0);
    }
    for (unsigned p = 0u; p < PRODUCERS; p++) {
        assert(pthread_join(th[p], NULL) == 0);
        if (args[p].max_live > max_live) {
            max_live = args[p].max_live;
        }
    }
    assert(wait_counter(&g_total, TOTAL)); /* detached 尾巴（≤ 4×DETACHED_WINDOW）跑完 */
    verify_conservation("smoke", 0u, PER_PROD, 1);
    for (unsigned p = 0u; p < NPROCS; p++) { /* 观察点：每 P exec 递增（起点 0 → > 0）；FULL 只报告不断言 */
        assert(sched_p_exec_count(p) > 0u);
    }
    assert(max_live <= PHASE1_LIVE_BOUND);
    fprintf(stderr, "stress: smoke done total=%u exec=[%u,%u,%u,%u] steals=%u wakeups=%u max_live=%u<=%u full_hits=%u\n",
            TOTAL, sched_p_exec_count(0u), sched_p_exec_count(1u), sched_p_exec_count(2u), sched_p_exec_count(3u),
            sched_steal_count(), sched_m_wakeups(), max_live, (unsigned)PHASE1_LIVE_BOUND,
            atomic_load(&g_full_hits));

    assert(sched_shutdown() == SCHED_OK); /* 排空后关停：G 表 / 栈配对归零 */
    assert_paired_zero();
    for (unsigned p = 0u; p < PRODUCERS; p++) {
        assert(sem_destroy(&g_det_slots[p]) == 0);
    }
}

/* ============ 阶段 2：spawn 风暴 → SCHED_ERR_FULL + 有界退避重试 ============ */

static sem_t g_blocker_sem; /* blocker 钉住 M 用：主线程观测到足够 FULL 后逐个 post 放行 */
static _Atomic unsigned g_blockers_in;

static void entry_blocker(void *ctx)
{
    (void)ctx;
    atomic_fetch_add(&g_blockers_in, 1u);
    while (sem_wait(&g_blocker_sem) != 0 && errno == EINTR) {
    } /* 钉住本 M：阻塞等待，零忙等 ⇒ 全局队列无人消费 */
}

static void entry_storm(void *ctx)
{
    const unsigned id = (unsigned)((uintptr_t)ctx - 1u);
    const unsigned prod = id / STORM_PER_PROD;
    const unsigned seq = id % STORM_PER_PROD;
    for (unsigned r = 0u; r < seq % 3u; r++) { /* 风暴 G 也 yield：排空期间制造本地 runq 与偷取内容 */
        assert(sched_g_yield() == SCHED_OK);
    }
    atomic_fetch_add(&g_cnt[prod], 1u);
    atomic_fetch_add(&g_sum[prod], (uint64_t)work_hash(prod, PER_PROD + seq));
    atomic_fetch_add(&g_det[prod], 1u);
    atomic_fetch_add(&g_total, 1u);
}

static void *storm_main(void *argp)
{
    producer_arg_t *arg = argp;

    for (unsigned i = 0u; i < STORM_PER_PROD; i++) { /* 无在飞窗口：故意打满全局队列，走 FULL + 退避重试 */
        (void)spawn_retry(entry_storm, (void *)(uintptr_t)(arg->idx * STORM_PER_PROD + i + 1u), 0);
        progress(arg, STORM_PER_PROD);
    }
    return NULL;
}

static void phase2_storm(void)
{
    pthread_t th[PRODUCERS];
    producer_arg_t args[PRODUCERS];
    sched_g_t *blockers[NPROCS];
    unsigned max_live = 0u;
    unsigned full_hits;  /* 放行前 / 收尾各取一次快照 */
    reset_counters();
    atomic_store(&g_blockers_in, 0u);
    assert(sem_init(&g_blocker_sem, 0, 0) == 0);
    assert(sched_start(NPROCS) == SCHED_OK);

    /* 1. 4 个 blocker 各钉住一个 M（每 M 同时只跑一个 G 且 blocker 不 yield ⇒ blockers_in == 4 即全部 M 被钉）。 */
    for (unsigned i = 0u; i < NPROCS; i++) {
        assert(sched_spawn(entry_blocker, NULL, &blockers[i]) == SCHED_OK);
    }
    assert(wait_counter(&g_blockers_in, NPROCS));
    for (unsigned p = 0u; p < NPROCS; p++) {
        assert(sched_p_exec_count(p) == 1u); /* 结构性：每个 M 恰执行了自己的 blocker，尚未执行其它 G */
    }
    assert(sched_m_parked_count() == 0u);

    /* 2. 风暴：8e3 detached > 全局队列 4096 且无人消费 ⇒ 必 FULL；调用方有界退避重试。 */
    for (unsigned p = 0u; p < PRODUCERS; p++) { /* 4 个风暴生产者：8e3 detached，无人消费 */
        args[p].idx = p;
        args[p].max_live = 0u;
        assert(pthread_create(&th[p], NULL, storm_main, &args[p]) == 0);
    }
    assert(wait_counter(&g_full_hits, STORM_FULL_MIN));
    full_hits = atomic_load(&g_full_hits);
    fprintf(stderr, "stress: storm full_hits=%u>=%u live=%u (global queue full, all M pinned) -> release blockers\n",
            full_hits, STORM_FULL_MIN, g_live_count());
    for (unsigned i = 0u; i < NPROCS; i++) {
        assert(sem_post(&g_blocker_sem) == 0); /* 放行：M 回到调度循环排空队列，重试随即成功 */
    }
    for (unsigned p = 0u; p < PRODUCERS; p++) {
        assert(pthread_join(th[p], NULL) == 0);
        if (args[p].max_live > max_live) {
            max_live = args[p].max_live;
        }
    }
    for (unsigned i = 0u; i < NPROCS; i++) {
        assert(sched_join(blockers[i]) == SCHED_OK);
    }
    assert(wait_counter(&g_total, STORM_TOTAL));
    verify_conservation("storm", PER_PROD, STORM_PER_PROD, 0);

    /* 观察点：每 P exec 递增（1 → ≥ 2：blocker 之外至少消费了一个风暴 G）；在飞上界；FULL 路径确实走到。 */
    full_hits = atomic_load(&g_full_hits);
    assert(full_hits >= STORM_FULL_MIN);
    assert(max_live <= PHASE2_LIVE_BOUND);
    for (unsigned p = 0u; p < NPROCS; p++) {
        assert(sched_p_exec_count(p) >= 2u);
    }
    fprintf(stderr, "stress: storm done total=%u exec=[%u,%u,%u,%u] steals=%u max_live=%u<=%u full_hits=%u\n", STORM_TOTAL,
            sched_p_exec_count(0u), sched_p_exec_count(1u), sched_p_exec_count(2u), sched_p_exec_count(3u),
            sched_steal_count(), max_live, (unsigned)PHASE2_LIVE_BOUND, full_hits);

    assert(sched_shutdown() == SCHED_OK); /* 排空后关停：G 表 / 栈配对归零 */
    assert_paired_zero();
    assert(sem_destroy(&g_blocker_sem) == 0);
}

int main(void)
{
    fprintf(stderr, "stress_test: phase 1/2 smoke %u G on %uP\n", TOTAL, NPROCS);
    phase1_smoke();
    fprintf(stderr, "stress_test: phase 2/2 storm %u G (FULL+backoff retry path)\n", STORM_TOTAL);
    phase2_storm();
    printf("SCHED STRESS TESTS PASSED (smoke=%u storm=%u full_hits=%u)\n", TOTAL, STORM_TOTAL, atomic_load(&g_full_hits));
    return 0;
}
