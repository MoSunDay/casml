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
//   parked 由各 M 在 park 前加一、醒来后减一；wakeups / parked_low 为观测计数；
//   各 getter 只做 acquire 读快照。
// - 唤醒协议（T2，sched_wake_one ∥ sched_m_park）：唤醒者只能经 CAS 把 M_PARKED 改成 M_RUNNING
//   才 sem_post（认领 = 独占唤醒权）。M 侧先发布 state=M_PARKED 再递增 parked，故
//   “parked > 0 ⇒ 至少一个 M 可认领（或已被认领）”；一次入队只认领一个 M，一个 M 每次 park
//   至多被认领一次 ⇒ 防惊群。sem 计数持久 ⇒ post 早于 sem_wait 不丢唤醒（无需睡前检查）。
// - 当前 M 身份（R3-2/T3，实现见 mident.c）：_Thread_local 指针，线程私有、无跨线程访问；
//   M 线程入口自置，非 M 线程恒 NULL；g.c trampoline 经此读 m->cur_g（切入方在 swapcontext 前写入，
//   同线程内先行发生于 trampoline 读取）。
// - 关停序：shutdown 置 1（release）先于逐 M sem_post；M 醒来后以 acquire 复读 shutdown。
//   sem_post 使 park 信号量计数持久 +1，即使 M 尚未进入 sem_wait 也绝不丢失唤醒；
//   先 post 后 join 的次序保证每个已创建线程都被投递唤醒、join 必然返回，无永久阻塞。
// - 等待只有阻塞 park 一种形态：sem_wait 挂起线程（EINTR 仅重试），零忙等、零自旋、零锁。
// - M 主循环（R3-2/T4，本体 loop.c）：m_main → sched_loop_run；空闲时先有界休眠退避再经 sched_m_park 阻塞。sched_m_park 带
//   "窗口复检"回调：发布 M_PARKED、递增 parked 后、sem_wait 前复检队列，命中则撤销 park 去执行，封死
//   "入队 + 唤醒 CAS 落败 ∥ 本 M 随后睡死"窗口（sched_m_park 第 4 条）。
// - 关停排空：shutdown 置 1 后 M 不再 park，消费三级队列直到"无在飞 G（running == 0）且队列皆空"才退出。running 在
//   sched_loop_run 进 switchto 前加一、返回后（yield 重入队之后）减一；排空判据先读 running 后读队列——先入队后减一 +
//   release/acquire 配对，yielded G 不可能在全体 M 退出后才入队。steals（loop.c）/ recheck_hits / running 只做观测与判据。
//
// 配对义务（全量回收，关停后残留线程数恒为 0）：
// - sem_init 成功 ⇔ sem_destroy 恰好一次；pthread_create 成功 ⇔ pthread_join 恰好一次。
// - 启动中途失败的回收次序：shutdown=1 → 对已创建线程逐个 sem_post → 逐个 pthread_join
//   → 销毁已 init 的信号量 → p_destroy 全部已 init 的 P → 清零 M 结构与计数 → started 归 0。
// - 关停路径即使某个 pthread_join 失败也继续 join 其余线程（零残留线程是硬承诺），
//   错误只经返回码上报（SCHED_ERR_SYS），不提前返回、不跳过任何回收步骤。
// - 关停孤儿清扫（R3-2 泄漏审计 med-1）：m_reap 之后 G 表静默，g_sweep_dead 把仍处 DEAD 的 joinable G（跑完但从未 join：
//   栈已归还、done 已 post，只剩 done 信号量 + 表槽）经 g_recycle 回收；只碰 DEAD，其余存活状态由尾检上报。
//   此前这些孤儿永久占用 G 表槽（上限 8192）与信号量，shutdown 不回收。
// - shutdown_done（生命周期标志）：sched_start 清 0，sched_shutdown 在全部回收（含清扫）完成后置 1——置位期间
//   sched_join / sched_spawn 一律 SCHED_ERR_STATE（旧句柄已随清扫失效，不得再触碰可能已复用的槽位）。
// - 错误聚合：sched_shutdown 的四个清理步骤（reap / 清扫 / m_release / 尾检）无论前一步是否失败都全部执行，
//   返回码聚合（m_agg：首个非 OK 优先；尾检 SCHED_ERR_STATE 覆盖 SYS）。
//
// 错误传播路径（纯返回码，无异常、无全局错误变量、错误后状态可重启）：
// - sched_start：SCHED_OK / SCHED_ERR_INVAL（nprocs 为 0 或超上限）/
//   SCHED_ERR_STATE（已在运行）/ SCHED_ERR_THREAD（线程创建失败，已回收并还原）/
//   SCHED_ERR_SYS（信号量初始化失败，已回收并还原）/ p_init 错误码原样透传。
// - sched_shutdown：SCHED_OK / SCHED_ERR_STATE（未启动或正在关停；或尾检：全部回收后仍有存活 G / 全局队列非空）/
//   SCHED_ERR_SYS（join / 孤儿清扫 munmap / sem_destroy / p_destroy 任一失败；其余回收照常完成，错误聚合上报）。
// - sched_wake_one：1 = 已认领并 post 一个 M；0 = 无可认领的 M（未启动，或全在运行/已被认领）。
// - 调度循环观测：steals（loop.c，经 sched_loop_reset 在 start 归零）/ recheck_hits / running 均只做观测与排空判据，
//   不参与唤醒协议。

#include "sched_internal.h"

#include <errno.h>
#include <limits.h>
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
    _Atomic unsigned wakeups;  /* 累计从 sem_wait 返回的次数（零丢失唤醒的可观测证据） */
    _Atomic unsigned parked_low; /* parked 低水位：M 每次醒来记录（观测"parked 确实回落过"） */
    _Atomic unsigned wake_cur; /* 唤醒轮转游标：连续唤醒分散到不同 M（不影响正确性） */
    _Atomic unsigned running;  /* 正在 switchto 内执行 G 的 M 数（关停排空判据，见 SAFETY） */
    _Atomic unsigned recheck_hits; /* park 窗口复检命中次数（T4：封窗口的可观测证据） */
    _Atomic int shutdown;      /* 0 运行 / 1 要求退出（M 退出前须排空，见 loop.c） */
    _Atomic int started;       /* 0 未启动 / 1 已启动（CAS 所有权） */
    _Atomic int shutdown_done; /* 0 运行中或从未关停 / 1 最近一次关停已完成全部回收（含孤儿清扫）——旧句柄一律失效，见 m.h */
} g_pool;

/*
 * 阻塞 park 一次（零忙等：等待只有 sem_wait 一种形态）。契约见 m.h；回调类型 sched_park_recheck_fn 定义在 m.h。
 * 返回 0 = 已请求关停（*out_g 仍可能非 NULL：复检命中，调用方先执行）；1 = 继续调度循环。
 * *out_g 非 NULL = 窗口复检命中（撤销 park 去执行）；否则 = 从 sem_wait 返回（被认领唤醒，或先前认领留下的多余 post）。
 *
 * SAFETY（零丢失唤醒不变式，与 sched_wake_one 成对；本函数即 m.h 的 sched_m_park）：
 * 1. 先发布可认领态 state = M_PARKED（seq_cst），再递增 parked（seq_cst RMW）。
 *    ⇒ 不变式：parked > 0 时必存在"可认领（M_PARKED）或刚被认领（post 在途）"的 M，
 *       唤醒侧的有界扫描不会扑空——不会出现"有 M 在睡却无人可叫"的空洞。
 * 2. sem 计数持久：认领者的 sem_post 即使先于本 M 进入 sem_wait 也绝不丢失（post 使计数 +1
 *    常驻），故 M 无需"睡前先查有没有 post"——post 早到只表现为 sem_wait 立即返回。
 * 3. 防惊群：唤醒侧必须 CAS 把 M_PARKED 改成 M_RUNNING 才能 post，一个 M 每次 park 至多被
 *    认领一次，一次入队也只认领一个 M ⇒ 多 G 入队最多唤醒"parked 数"个 M。
 * 4. T4 复检窗口：递增 parked 之后、sem_wait 之前复检队列（recheck 回调）。若取到 G，
 *    须 state = M_RUNNING、parked-- 后去执行。为什么封得住：唤醒侧"入队(release) → CAS 认领"
 *    与本 M "发布 PARKED(seq_cst) → parked++(seq_cst RMW) → 复检(acquire)"成对——
 *    (a) 认领 CAS 读到 PARKED 并成功 ⇒ post 在途，本 M 不会睡死；
 *    (b) 认领 CAS 落败（读到 RUNNING ⇒ 先于本 M 发布 PARKED）⇒ 对方入队先于对方 CAS 全局可见，而本 M 的
 *        PARKED 发布已由 parked++（seq_cst RMW）冲刷，复检读必在二者之后 ⇒ 必见该 G。二者必居其一，
 *    不存在"既无 post 又复检为空"的交错。窗口内若恰好被认领会留下一次多余 post（无害：下次 park 立即返回）。
 *    复检的可见范围必须覆盖"入队方会写入的全部队列"：唤醒只认领一个 M，G 若入的是别的 P 的本地 runq
 *    （G 在自己的 M 上 spawn 后阻塞、钉住该 M），本 M 的本地/全局快路径看不到 ⇒ 复检必须含一轮有界偷取
 *    （loop.c park_recheck：steal_half 以 acquire 读 victim tail，同一论证）。否则 (b) 情形下本 M 睡死而无人消费。
 * 5. M 状态机迁移点（RUNNING↔PARKED）全在本函数：进入 = 发布 M_PARKED（1.）；退出 = 复检命中（3a.）或
 *    sem_wait 返回（3b.），两处都回写 M_RUNNING（release）。M_PARKED 是唯一可被 CAS 认领的状态——认领成功
 *    即等价于"票据"：唤醒者独占本 M 的 post 权。
 */
int sched_m_park(sched_m_t *m, sched_park_recheck_fn recheck, sched_g_t **out_g)
{
    sched_g_t *g;

    *out_g = NULL;
    /* 1. 先发布可认领态：唤醒侧只认领 M_PARKED（seq_cst 与认领 CAS 同序）。 */
    atomic_store_explicit(&m->state, M_PARKED, memory_order_seq_cst);
    /* 2. 再发布 park 意图：parked 是唤醒侧"还有没有 M 在睡"的判据。 */
    atomic_fetch_add_explicit(&g_pool.parked, 1u, memory_order_seq_cst);

    /* 3a.（T4 复检点）队列里已有 G：撤销本次 park 去执行（可能已被认领 ⇒ 留下一次多余 post，无害）。 */
    g = recheck(m);
    if (g != NULL) {
        atomic_fetch_sub_explicit(&g_pool.parked, 1u, memory_order_seq_cst);
        atomic_store_explicit(&m->state, M_RUNNING, memory_order_release);
        atomic_fetch_add_explicit(&g_pool.recheck_hits, 1u, memory_order_relaxed);
        *out_g = g;
        return atomic_load_explicit(&g_pool.shutdown, memory_order_acquire) == 0 ? 1 : 0;
    }

    /* 3b. 当前无 G 可跑：直接阻塞。被认领则 post 已在途，sem_wait 立即返回。
     * EINTR 错误重试：仍是阻塞等待，不是忙等（信号不打掉信号量计数）。 */
    while (sem_wait(&m->park) == -1 && errno == EINTR) {
    }
    atomic_fetch_sub(&g_pool.parked, 1u);
    /* 低水位记录：parked 回落的可观测证据。纯统计量（relaxed，不参与同步）——并发醒来时
     * 后写者可能覆盖掉更低的值，但只要发生过一次唤醒，低水位就必然低于启动时的 M 数。 */
    {
        const unsigned p = atomic_load_explicit(&g_pool.parked, memory_order_relaxed);
        if (p < atomic_load_explicit(&g_pool.parked_low, memory_order_relaxed)) {
            atomic_store_explicit(&g_pool.parked_low, p, memory_order_relaxed);
        }
    }
    atomic_store_explicit(&m->state, M_RUNNING, memory_order_release);
    /* 可观测证据：真正从 sem_wait 返回的次数。relaxed——只做计数，不参与同步。 */
    atomic_fetch_add_explicit(&g_pool.wakeups, 1u, memory_order_relaxed);

    return atomic_load_explicit(&g_pool.shutdown, memory_order_acquire) == 0 ? 1 : 0;
}

/*
 * M 线程入口：线程身份 → 调度循环（loop.c：findrunnable → switchto；空闲则有界退避 + sched_m_park）→ 关停且排空后返回。
 * 返回置 M_DEAD；join 与信号量销毁由 sched_shutdown 完成。
 */
static void *m_main(void *arg)
{
    sched_m_t *m = arg;

    /* 线程身份先于一切：g.c trampoline / sched_spawn 经 sched_current_m() 取本 M（cur_g、p）。 */
    sched_set_current_m(m);
    atomic_store_explicit(&m->state, M_RUNNING, memory_order_release);
    sched_loop_run(m);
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
 * 错误聚合（R3-2 泄漏审计 low-3）：任一步失败只记录 SCHED_ERR_SYS，不提前返回、不跳过任何后续步骤
 * （p_destroy 的 munmap 失败此前被 (void) 吞掉，关停仍报 OK）；全部步骤完成后聚合返回。
 */
static int m_release(unsigned p_inited, unsigned sem_inited)
{
    unsigned i;
    int rc = SCHED_OK;

    for (i = 0; i < sem_inited; i++) {
        if (sem_destroy(&g_pool.ms[i].park) != 0) {
            rc = SCHED_ERR_SYS; /* 记录不中断：其余信号量与 P 照常销毁 */
        }
    }
    for (i = 0; i < p_inited; i++) {
        if (p_destroy(&g_pool.ps[i]) != SCHED_OK) {
            rc = SCHED_ERR_SYS; /* munmap 失败等：记录不中断，继续销毁其余 P */
        }
    }
    for (i = 0; i < p_inited; i++) {
        memset(&g_pool.ms[i], 0, sizeof(g_pool.ms[i]));
    }
    atomic_store_explicit(&g_pool.count, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_pool.parked, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_pool.wakeups, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_pool.parked_low, UINT_MAX, memory_order_relaxed);
    atomic_store_explicit(&g_pool.wake_cur, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_pool.running, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_pool.recheck_hits, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_pool.shutdown, 0, memory_order_relaxed);
    return rc;
}

/* 错误聚合：首个非 OK 码优先（回收步骤的次序即上报优先级），全 OK 才 OK。 */
static int m_agg(int acc, int rc)
{
    return (acc == SCHED_OK) ? rc : acc;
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
    atomic_store_explicit(&g_pool.shutdown_done, 0, memory_order_relaxed); /* 新一轮生命周期：spawn/join 门重新打开 */
    atomic_store_explicit(&g_pool.count, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_pool.parked, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_pool.wakeups, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_pool.parked_low, UINT_MAX, memory_order_relaxed);
    atomic_store_explicit(&g_pool.wake_cur, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_pool.running, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_pool.recheck_hits, 0u, memory_order_relaxed);
    sched_loop_reset(); /* 调度循环观测计数（偷取等）与 M 池同步归零：每轮 start 都从干净快照起算 */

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
    /* 部分启动失败：置关停标志唤醒并 join 已创建线程，全量回收后归还所有权。
     * 回收错误不覆盖原始失败码（rc 已是 THREAD/SYS/p_init 错误码，保留给调用方定位首因）。 */
    atomic_store_explicit(&g_pool.shutdown, 1, memory_order_release);
    (void)m_reap(thr_created);
    (void)m_release(p_inited, sem_inited);
    atomic_store_explicit(&g_pool.started, 0, memory_order_release);
    return rc;
}

/*
 * 关停（R3-2/T4 扩展为"排空后退出"，R3-2 泄漏审计扩展为"清扫 + 错误聚合 + 尾检"）：
 *   shutdown=1（release）→ 逐 M post 唤醒 → join 全部。M 读到 shutdown 即进入排空模式（loop.c）：不再 park，
 *   消费三级队列直到"无在飞 G 且队列皆空"才返回；故 join 返回 ⇒ 在飞 G 已跑完、队列为空、joinable 的 done 已 post。
 *   → 孤儿清扫（med-1）：join 完成后 G 表静默，仍处 DEAD 的 joinable G（跑完但从未 join）经 g_sweep_dead 回收
 *     done 信号量与表槽；非 DEAD 的存活 G 刻意不碰，交给尾检。
 *   → m_release：sem_destroy + p_destroy 全部 + 清零，任一步失败不跳过其余（low-3）。
 *   → shutdown_done=1：此后 sched_join 对一切句柄、sched_spawn 对一切调用一律 SCHED_ERR_STATE（旧句柄已随清扫失效，med-1 契约）。
 *   → 尾检（low-4）：g_live_count() 与 sched_globalq_len() 必须为 0，否则 SCHED_ERR_STATE 显式上报。
 * 残留线程恒为 0。
 */
int sched_shutdown(void)
{
    unsigned n;
    int sweep_rc;
    int expected = 1;
    int rc;

    if (!atomic_compare_exchange_strong(&g_pool.started, &expected, 0)) {
        return SCHED_ERR_STATE; /* 未启动或正在关停 */
    }
    atomic_store_explicit(&g_pool.shutdown, 1, memory_order_release);
    n = atomic_load_explicit(&g_pool.count, memory_order_acquire);
    rc = m_reap(n);                  /* 逐 M post 唤醒 → join 全部（M 自行排空后退出） */
    (void)g_sweep_dead(&sweep_rc);   /* 孤儿清扫：全部 M 已 join，G 表静默 */
    rc = m_agg(rc, sweep_rc);
    rc = m_agg(rc, m_release(n, n)); /* sem_destroy + p_destroy 全部 + 清零：错误聚合，不提前返回 */
    atomic_store_explicit(&g_pool.shutdown_done, 1, memory_order_release);
    /* 尾检：全部回收后仍有存活 G（IDLE/RUNNABLE/RUNNING/YIELDING——清扫刻意不碰）或全局队列非空 ⇒ 关停排空契约被破，
     * 静默返回 OK 会把泄漏留给下一次 start；以 SCHED_ERR_STATE 显式上报（优先于清理步骤的 SYS 聚合值）。 */
    if (g_live_count() != 0u || sched_globalq_len() != 0u) {
        rc = SCHED_ERR_STATE;
    }
    return rc;
}

sched_p_t *sched_p_slot(unsigned i)
{
    /* P 槽位数组访问器：仅 [0, count) 已 p_init；越界返回 NULL（供偷取遍历，不下沉池内布局）。 */
    return i < atomic_load_explicit(&g_pool.count, memory_order_acquire) ? &g_pool.ps[i] : NULL;
}

int sched_m_shutdown_requested(void)
{
    return atomic_load_explicit(&g_pool.shutdown, memory_order_acquire) != 0;
}

int sched_m_shutdown_done(void)
{
    return atomic_load_explicit(&g_pool.shutdown_done, memory_order_acquire) != 0;
}

unsigned sched_m_running_count(void)
{
    return atomic_load_explicit(&g_pool.running, memory_order_acquire);
}

void sched_m_running_enter(void)
{
    atomic_fetch_add_explicit(&g_pool.running, 1u, memory_order_acq_rel);
}

void sched_m_running_leave(void)
{
    /* release：此前 switchto 内的 yield 重入队（release 发布）必须先于本减一对排空判据可见。 */
    atomic_fetch_sub_explicit(&g_pool.running, 1u, memory_order_release);
}

unsigned sched_m_park_recheck_hits(void)
{
    return atomic_load_explicit(&g_pool.recheck_hits, memory_order_relaxed);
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

/*
 * 唤醒一个 parked M（T3/T4 入队路径在 G 入队后调用；本批次只提供原语，不接入具体入队点）。
 * 返回 1 = 已认领并 sem_post 一个 M；0 = 当前无可认领的 M。
 *
 * SAFETY（与 sched_m_park 成对，零丢失唤醒 + 防惊群）：
 * - 认领 = CAS 把 M_PARKED 改成 M_RUNNING：独占该 M 的唤醒权，并发唤醒者不会撞同一 M；
 *   只有处于 M_PARKED（已睡或正进入睡）的 M 才可被认领 ⇒ 一次调用最多 post 一个 M，
 *   多次调用唤醒的 M 数不超过真正 park 过的 M 数（"多 G 入队最多唤醒 parked 数个"）。
 * - 返回 0 不丢唤醒：无 M_PARKED 意味着所有 M 都醒着（T4 契约：M 在 park 前必复检——三级队列 + 一轮偷取）
 *   或已被别的唤醒者认领（post 在途）；两种情况下本 G 都会被某个醒着的 M 取走（含从别的 P 的本地 runq 偷走）。
 * - post 与 sem_wait 的先后无关紧要：信号量计数持久，早到不丢、晚到即醒。
 * - 有界扫描（≤ M 数）：每个 M 至多一次 CAS，不重试、不轮询（非自旋）。
 * - 调用契约：不得与 sched_shutdown 并发调用（与 start/shutdown 串行契约同类）。M 线程内部
 *   调用安全——关停时先 join 全部 M 再销毁信号量，M 存活期间 sem 恒有效。
 */
int sched_wake_one(void)
{
    unsigned n = atomic_load_explicit(&g_pool.count, memory_order_acquire);
    unsigned start;
    unsigned i;

    if (n == 0u) {
        return 0; /* 未启动：无 M 可唤醒 */
    }
    /* 轮转游标：连续唤醒分散到不同 M（只影响均衡，不影响正确性）。 */
    start = atomic_fetch_add_explicit(&g_pool.wake_cur, 1u, memory_order_relaxed) % n;
    for (i = 0u; i < n; i++) {
        sched_m_t *m = &g_pool.ms[(start + i) % n];
        sched_m_state_t expected = M_PARKED;
        if (atomic_compare_exchange_strong_explicit(&m->state, &expected, M_RUNNING,
                                                     memory_order_acq_rel, memory_order_acquire)) {
            (void)sem_post(&m->park);
            return 1;
        }
    }
    return 0; /* 全部在运行或已被认领：无需（也无法）再加发 */
}

unsigned sched_m_wakeups(void)
{
    return atomic_load_explicit(&g_pool.wakeups, memory_order_acquire);
}

unsigned sched_m_parked_low(void)
{
    return atomic_load_explicit(&g_pool.parked_low, memory_order_acquire);
}
