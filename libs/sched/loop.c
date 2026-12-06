// SAFETY: 调度循环不变式——libs/sched/loop.c，R3-2/T4，ADR-012 模块级信任边界声明。
//
// 并发契约（谁写谁读、什么序）：
// - findrunnable 兜底序：runnext（本迭代恒 NULL——无写入方，B6/B7 接唤醒交接时启用）→ 本地 runq（runq_pop：本 M 是该
//   队列唯一生产者、消费者之一，偷取者经同一 CAS 抢 head）→ 全局队列（sched_globalq_pop，MPMC）→ 偷（steal_half：
//   victim = 其余 P 的 runq，dst = 本 P runq——本 M 是 dst 唯一生产者，符合 p.c 生产者契约；首个 G 直接执行不入队，
//   其余已在 dst 队尾）。取到的 G 归本 M 独占：入队方的 release 发布（runq tail / globalq seq）与本侧 acquire 配对。
// - 空闲路径：一轮落空 → clock_nanosleep 有界递增退避（backoff.h，每轮阻塞、非忙等）→ sched_m_park（m.c：发布
//   M_PARKED → parked++ → 窗口复检 {pick_queued, 一轮有界偷取} → sem_wait）。窗口复检命中即执行（撤销 park；关停中命中也先执行）；
//   被唤醒（含陈旧 post / 关停 post）则回顶部重扫。不变式：G 入队方入队后 sched_wake_one——本 M 要么在复检中取到该 G
//   （本地 / 全局，或从别的 P 的 runq 偷到——复检必须偷：唤醒只能认领已发布 M_PARKED 的 M，而别的 P 本地队列里的 G
//   对本 M 的三级快路径不可见），要么已被认领（post 在途），要么该 G 已被别的醒着的 M 取走，不会睡死。
// - 关停排空：sched_m_shutdown_requested() 为真时不再退避/park（reap 对每个 M 只 post 一次，再 park 可能永眠），改为
//   "running == 0 且三级队列皆空 ⇒ 返回 NULL；否则短休眠重扫"。判据次序：先 acquire 读 running，再读队列——他 M 的
//   running_leave 是 release 且发生在其 switchto 返回（yield 已重入队）之后 ⇒ 不漏刚入队的 yielded G。
//   各 M 只在自己本地队列为空时退出（本地队列只归自己消费），故不存在"退出时本地队列非空"。
// - 偷取计数：relaxed 计数，仅观测。
//
// 内存配对义务：本文件无分配；取到的 G 所有权移交 sched_switchto（DEAD 收尾 / yield 重入队均在切入方栈上）。
//
// 错误传播路径：sched_findrunnable 以 NULL 表示"关停且排空"，无其它错误路径；sched_loop_run 无返回值。

#define _DEFAULT_SOURCE

#include <stdatomic.h>
#include <stddef.h>

#include "backoff.h"
#include "config.h"
#include "g.h"
#include "globalq.h"
#include "gswitch.h"
#include "loop.h"
#include "m.h"
#include "p.h"

/* 调度循环观测计数：本文件唯一全局可变状态，仅经本文件函数访问。 */
static struct {
    _Atomic unsigned steals; /* 成功偷取次数（每次 steal_half 胜出 +1） */
} g_loop;

/* 三级队列快路径：runnext → 本地 runq → 全局队列。返回 NULL = 三处皆空（本瞬间）。 */
static sched_g_t *pick_queued(sched_m_t *m)
{
    sched_g_t *g = m->p->runnext;

    if (g != NULL) {
        m->p->runnext = NULL;
        return g;
    }
    g = runq_pop(&m->p->runq);
    if (g != NULL) {
        return g;
    }
    return sched_globalq_pop();
}

/* 偷取：从 (id+1) 起轮转遍历其余 P（T4 简化 victim 选择；随机化与退避细化归 T6），首个胜出即返回。 */
static sched_g_t *steal_one(sched_m_t *m)
{
    const unsigned n = sched_p_count();
    sched_g_t *g = NULL;

    for (unsigned i = 1u; i < n && g == NULL; i++) {
        sched_p_t *victim = sched_p_slot((m->id + i) % n);

        if (victim == NULL || victim == m->p) {
            continue;
        }
        g = steal_half(&victim->runq, &m->p->runq); /* 落败不重试：退避归空闲路径 */
    }
    if (g != NULL) {
        atomic_fetch_add_explicit(&g_loop.steals, 1u, memory_order_relaxed);
    }
    return g;
}

/*
 * park 窗口复检（m.c 在 M_PARKED 已发布、parked 已递增之后、sem_wait 之前调用）：三级队列快路径 + 一轮有界偷取。
 * 为什么复检必须偷：入队方对每次入队只 sched_wake_one 一次，且只能认领"已发布 M_PARKED"的 M；G 若落在别的 P 的
 * 本地 runq（典型：G 在自己的 M 上 spawn 后阻塞，把该 M 钉住——其本地队列只能靠偷取消费），本 M 的三级队列快路径
 * 看不到它。若本 M 正处于退避休眠（RUNNING，认领 CAS 落败）期间入队、复检又不偷，就会 park 睡死而无人消费该 G
 * （实测：feeder 钉住自己的 M 后其余 M 全部睡死，join 永阻）。与 Go findrunnable"停止自旋后把所有队列再跑一遍
 * 才 park"同构。有界：每个 victim 至多一次 steal_half，落败不重试；命中即执行（其余偷得的 G 已在本 P 队尾）。
 */
static sched_g_t *park_recheck(sched_m_t *m)
{
    sched_g_t *g = pick_queued(m);

    if (g == NULL) {
        g = steal_one(m);
    }
    return g;
}

sched_g_t *sched_findrunnable(sched_m_t *m)
{
    unsigned idle = 0u; /* 连续空闲轮次：驱动有界递增休眠 */

    for (;;) {
        sched_g_t *g = pick_queued(m);

        if (g == NULL) {
            g = steal_one(m);
        }
        if (g != NULL) {
            return g;
        }

        if (sched_m_shutdown_requested() != 0) {
            /* 关停排空：先读 running 再读队列（次序见 SAFETY）；无在飞且皆空 ⇒ 本 M 退出。 */
            if (sched_m_running_count() == 0u && pick_queued(m) == NULL) {
                return NULL;
            }
            sched_backoff_sleep(sched_backoff_ns(idle++, SCHED_IDLE_BACKOFF_MIN_NS, SCHED_IDLE_BACKOFF_MAX_NS));
            continue;
        }

        /* 常规空闲：偷取落空 → 有界休眠退避 → park（票据协议 + 窗口复检，见 m.c sched_m_park）。 */
        sched_backoff_sleep(sched_backoff_ns(idle++, SCHED_IDLE_BACKOFF_MIN_NS, SCHED_IDLE_BACKOFF_MAX_NS));
        (void)sched_m_park(m, park_recheck, &g);
        if (g != NULL) {
            return g; /* 窗口复检命中：撤销 park，直接执行（关停中命中亦先执行——在飞 G 跑完再排空） */
        }
        idle = 0u; /* 被唤醒（或陈旧 post / 关停 post）：回顶部重扫（关停由顶部判定），退避从最低档重新起算 */
    }
}

void sched_loop_run(sched_m_t *m)
{
    for (;;) {
        sched_g_t *g = sched_findrunnable(m);

        if (g == NULL) {
            return; /* 关停且已排空：m_main 置 M_DEAD 后返回，join 由 sched_shutdown 完成 */
        }
        sched_m_running_enter(); /* 先计数再切入：关停排空的"在飞"判据 */
        sched_switchto(m, g);    /* T5：swapcontext 封装，内含 DEAD 收尾与 yield 重入队 */
        sched_m_running_leave(); /* 在 switchto 内的 yield 重入队之后减一（排空判据的 release 边） */
    }
}

unsigned sched_steal_count(void)
{
    return atomic_load_explicit(&g_loop.steals, memory_order_relaxed);
}

void sched_loop_reset(void)
{
    atomic_store_explicit(&g_loop.steals, 0u, memory_order_relaxed);
}
