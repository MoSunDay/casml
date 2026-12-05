// SAFETY: M 池（内核线程池）生命周期不变式——libs/sched/m.c，R3-1/T4，ADR-012 模块级信任边界声明。
//
// 并发契约（谁写谁读、什么序）：
// - started / shutdown 用 CAS 独占迁移所有权：started 只经 compare_exchange 强制迁移
//   （0→1 独占启动权、1→0 独占关停权），CAS 失败即 SCHED_ERR_STATE；同一时刻至多一个
//   启动者或关停者持有生命周期所有权。注意该 CAS 只串行化“所有权迁移”本身，并不使
//   sched_start 与 sched_shutdown 互斥：start 全程持 started=1 初始化池，并发 shutdown
//   的 1→0 可在其初始化中途胜出，两边的池内读写将交叠。因此池内其余读写的互斥性来自
//   下述串行调用契约（调用方义务），而非 CAS 本身。
// - 串行调用契约：sched_start 返回（成功或失败）之前不得调用 sched_shutdown；
//   sched_shutdown 返回之前不得再次 sched_start。遵守契约时同一时刻至多一个调用方触碰
//   池内状态；违反契约属未定义行为，库侧不承诺回收完整性。
// - count / parked 是原子计数：count 只由所有者写（启动完成置 nprocs，回收归 0）；
//   parked 由各 M 在 park 前加一、醒来后减一；三个 getter 只做 acquire 读快照。
// - 关停序：shutdown 置 1（release）先于逐 M sem_post；M 醒来后以 acquire 复读 shutdown。
//   sem_post 使 park 信号量计数持久 +1，即使 M 尚未进入 sem_wait 也绝不丢失唤醒；
//   先 post 后 join 的次序保证每个已创建线程都被投递唤醒、join 必然返回，无永久阻塞。
// - 等待只有阻塞 park 一种形态：sem_wait 挂起线程（EINTR 仅重试），零忙等、零自旋、零锁。
//
// 配对义务（全量回收，关停后残留线程数恒为 0）：
// - sem_init 成功 ⇔ sem_destroy 恰好一次；pthread_create 成功 ⇔ pthread_join 恰好一次。
// - 启动中途失败的回收次序：shutdown=1 → 对已创建线程逐个 sem_post → 逐个 pthread_join
//   → 销毁已 init 的信号量 → p_destroy 全部已 init 的 P → 清零 M 结构与计数 → started 归 0。
// - 关停路径即使某个 pthread_join 失败也继续 join 其余线程（零残留线程是硬承诺），
//   错误只经返回码上报（SCHED_ERR_SYS），不提前返回、不跳过任何回收步骤。
//
// 错误传播路径（纯返回码，无异常、无全局错误变量、错误后状态可重启）：
// - sched_start：SCHED_OK / SCHED_ERR_INVAL（nprocs 为 0 或超上限）/
//   SCHED_ERR_STATE（已在运行）/ SCHED_ERR_THREAD（线程创建失败，已回收并还原）/
//   SCHED_ERR_SYS（信号量初始化失败，已回收并还原）/ p_init 错误码原样透传。
// - sched_shutdown：SCHED_OK / SCHED_ERR_STATE（未启动或正在关停）/
//   SCHED_ERR_SYS（join 失败；其余回收照常完成）。

#include "sched_internal.h"

#include <errno.h>
#include <string.h>

/*
 * M 池单例：文件作用域 static，全文件唯一全局可变状态，仅经本文件函数访问。
 * B2 阶段 M 与 P 一对一静态绑定：ps[i] 即 ms[i].p，P 数与 M 数同源。
 */
static struct {
    sched_m_t ms[SCHED_MAX_M];
    sched_p_t ps[SCHED_MAX_M];
    _Atomic unsigned count;    /* 已启动未关停的 M 数 */
    _Atomic unsigned parked;   /* 当前阻塞在 park 上的 M 数 */
    _Atomic int shutdown;      /* 0 运行 / 1 要求退出 */
    _Atomic int started;       /* 0 未启动 / 1 已启动（CAS 所有权） */
} g_pool;

/*
 * M 线程入口：阻塞 park → 被唤醒 → 确认未关停则重新 park。
 * 调度循环本体属 B3（本批次醒来后无 G 可跑，直接重新 park）。
 */
static void *m_main(void *arg)
{
    sched_m_t *m = arg;

    atomic_store_explicit(&m->state, M_RUNNING, memory_order_release);
    for (;;) {
        atomic_fetch_add(&g_pool.parked, 1u);
        atomic_store_explicit(&m->state, M_PARKED, memory_order_release);
        /* EINTR 错误重试：仍是阻塞等待，不是忙等（信号不打掉信号量计数）。 */
        while (sem_wait(&m->park) == -1 && errno == EINTR) {
        }
        atomic_fetch_sub(&g_pool.parked, 1u);
        if (atomic_load_explicit(&g_pool.shutdown, memory_order_acquire) != 0) {
            break;
        }
        /* B3 调度循环在此接入；当前无 G 可跑，重新 park。 */
    }
    atomic_store_explicit(&m->state, M_DEAD, memory_order_release);
    return NULL;
}

/*
 * 唤醒并 join 前 thr_created 个 M：先全部 sem_post，再逐个 pthread_join。
 * 先 post 后 join ⇒ 每个已创建线程的 park 都已被投递唤醒，join 必然返回。
 * join 失败只记 SCHED_ERR_SYS 并继续 join 其余——残留线程数恒为 0 是硬承诺。
 */
static int m_reap(unsigned thr_created)
{
    unsigned i;
    int rc = SCHED_OK;

    for (i = 0; i < thr_created; i++) {
        (void)sem_post(&g_pool.ms[i].park);
    }
    for (i = 0; i < thr_created; i++) {
        if (pthread_join(g_pool.ms[i].thread, NULL) != 0) {
            rc = SCHED_ERR_SYS;
        }
    }
    return rc;
}

/*
 * 释放池资源（调用前提：相关线程已全部 join）。
 * p_inited = 已 init 的 P 数（也是已填字段的 M 数）；sem_inited = 已 init 的信号量数。
 * 次序：销毁信号量 → p_destroy → 清零 M 结构 → 归零计数与关停标志。
 */
static void m_release(unsigned p_inited, unsigned sem_inited)
{
    unsigned i;

    for (i = 0; i < sem_inited; i++) {
        (void)sem_destroy(&g_pool.ms[i].park);
    }
    for (i = 0; i < p_inited; i++) {
        (void)p_destroy(&g_pool.ps[i]);
    }
    for (i = 0; i < p_inited; i++) {
        memset(&g_pool.ms[i], 0, sizeof(g_pool.ms[i]));
    }
    atomic_store_explicit(&g_pool.count, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_pool.parked, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_pool.shutdown, 0, memory_order_relaxed);
}

int sched_start(unsigned nprocs)
{
    unsigned i;
    unsigned p_inited = 0u;
    unsigned sem_inited = 0u;
    unsigned thr_created = 0u;
    int expected = 0;
    int rc;

    if (nprocs == 0u || nprocs > SCHED_MAX_M) {
        return SCHED_ERR_INVAL;
    }
    if (!atomic_compare_exchange_strong(&g_pool.started, &expected, 1)) {
        return SCHED_ERR_STATE; /* 已在运行：所有权 CAS 失败 */
    }
    atomic_store_explicit(&g_pool.shutdown, 0, memory_order_relaxed);
    atomic_store_explicit(&g_pool.count, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_pool.parked, 0u, memory_order_relaxed);

    for (i = 0; i < nprocs; i++) {
        rc = p_init(&g_pool.ps[i], i);
        if (rc != SCHED_OK) {
            goto fail; /* 回收已 init 的 P 后原样透传错误码 */
        }
        p_inited = i + 1u;

        g_pool.ms[i].p = &g_pool.ps[i];
        g_pool.ms[i].cur_g = NULL;
        g_pool.ms[i].id = i;
        /* 先置 M_RUNNING 再 spawn：pthread_create 使该写入对新线程可见。 */
        atomic_store_explicit(&g_pool.ms[i].state, M_RUNNING, memory_order_release);

        if (sem_init(&g_pool.ms[i].park, 0, 0) != 0) {
            rc = SCHED_ERR_SYS;
            goto fail;
        }
        sem_inited = i + 1u;

        if (pthread_create(&g_pool.ms[i].thread, NULL, m_main, &g_pool.ms[i]) != 0) {
            rc = SCHED_ERR_THREAD;
            goto fail;
        }
        thr_created = i + 1u;
    }
    atomic_store_explicit(&g_pool.count, nprocs, memory_order_release);
    return SCHED_OK;

fail:
    /* 部分启动失败：置关停标志唤醒并 join 已创建线程，全量回收后归还所有权。 */
    atomic_store_explicit(&g_pool.shutdown, 1, memory_order_release);
    (void)m_reap(thr_created);
    m_release(p_inited, sem_inited);
    atomic_store_explicit(&g_pool.started, 0, memory_order_release);
    return rc;
}

int sched_shutdown(void)
{
    unsigned n;
    int expected = 1;
    int rc;

    if (!atomic_compare_exchange_strong(&g_pool.started, &expected, 0)) {
        return SCHED_ERR_STATE; /* 未启动或正在关停 */
    }
    atomic_store_explicit(&g_pool.shutdown, 1, memory_order_release);
    n = atomic_load_explicit(&g_pool.count, memory_order_acquire);
    rc = m_reap(n);      /* 逐 M post 唤醒 → join 全部 */
    m_release(n, n);     /* sem_destroy + p_destroy 全部 + 清零 */
    return rc;
}

unsigned sched_m_count(void)
{
    return atomic_load_explicit(&g_pool.count, memory_order_acquire);
}

unsigned sched_m_parked_count(void)
{
    return atomic_load_explicit(&g_pool.parked, memory_order_acquire);
}

unsigned sched_p_count(void)
{
    /* B2 一对一静态绑定：P 数与 M 数同源（count 同时是已 init 未 destroy 的 P 数）。 */
    return atomic_load_explicit(&g_pool.count, memory_order_acquire);
}
