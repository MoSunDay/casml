// SAFETY: 全局队列（vyukov 有界 MPMC 环）不变式——libs/sched/globalq.c，R3-2/T2，ADR-012 模块级信任边界声明。
//
// 并发契约（谁写谁读、什么序）：
// - 抢号：push 以 CAS 独占推进 head（生产排号），pop 以 CAS 独占推进 tail（消费排号）。
//   胜者获得该序号对应槽位的独占写/读权，直到发布槽位序号；败者用 CAS 回填的最新排号重读。
//   重读次数有界于并发度（每次落败都意味着有人推进了排号），不是自旋等待。
// - 槽位序号 seq[i] 三态（pos = 该槽位本轮序号，容量 CAP = SCHED_MAX_GLOMQ）：
//     seq == pos          → 空闲，等待生产者（push 侧差值 == 0）
//     seq == pos + 1      → G 已发布，等待消费者（pop 侧差值 == 0）
//     seq == pos + CAP    → 已消费，槽位归还（下一轮生产者 acquire 读到此值才可复用）
//   push：acquire 读 seq → CAS 抢号 → 普通写 slot → release 写 seq = pos + 1（发布）。
//   pop ：acquire 读 seq → CAS 抢号 → 普通读 slot → release 写 seq = pos + CAP（归还）。
// - 无数据竞争：slot 是普通指针。"生产者写 → 消费者读"由发布 seq 的 release 与 pop 侧 acquire 定序；
//   "消费者读 → 下一轮生产者写"由归还 seq 的 release 与下一轮 push 侧 acquire 定序。
//   故同一 slot 的普通访问被 happens-before 排成全序，无并发写、无撕裂读。
// - 计数回绕：head/tail/seq 均为 unsigned 自由回绕，判定只用差值 (int)(seq - pos)，
//   差值域恒在 ±CAP 内，回绕不破坏大小关系。
//
// 内存配对义务：
// - 零动态内存：单例为静态存储。init 置 seq[i] = i、slot[i] = NULL；destroy 要求队列已空，
//   故不存在随队列销毁而丢失的 G；本文件无 mmap / sem 配对义务。
//
// 错误传播路径（纯返回码，无全局错误变量）：
// - sched_globalq_push：SCHED_OK / SCHED_ERR_INVAL（NULL）/ SCHED_ERR_STATE（未 init）/
//   SCHED_ERR_FULL（队满：不入队立即返回，有界休眠退避属 T3/T4 调用方，本层不退避）。
// - sched_globalq_pop：空或竞争落败返回 NULL（不是错误，调用方可重入再试）。
// - init / destroy：SCHED_OK / SCHED_ERR_STATE（重复 init；未 init 即 destroy；destroy 时队列非空）。

#include <stdatomic.h>

#include "config.h"
#include "globalq.h"

#define GLOMQ_MASK (SCHED_MAX_GLOMQ - 1u)

/*
 * 全局队列单例：文件作用域 static，全文件唯一全局可变状态，仅经本文件函数访问。
 * inited 是生命周期所有权字（CAS 0→1 / 1→0），串行契约见头文件。
 */
static struct {
    sched_globalq_t q;
    _Atomic int inited;
} g_gq;

/* 静默态重置：仅 init/destroy 所有权持有者调用（无并发访问）。 */
static void gq_reset(void)
{
    atomic_init(&g_gq.q.head, 0u);
    atomic_init(&g_gq.q.tail, 0u);
    for (unsigned i = 0u; i < SCHED_MAX_GLOMQ; i++) {
        g_gq.q.slot[i] = NULL;
        atomic_init(&g_gq.q.seq[i], i); /* 初始序号 == 槽位号：第 0 轮生产者差值为 0 */
    }
}

int sched_globalq_init(void)
{
    int expected = 0;
    if (!atomic_compare_exchange_strong(&g_gq.inited, &expected, 1)) {
        return SCHED_ERR_STATE; /* 已初始化：重复 init */
    }
    gq_reset();
    return SCHED_OK;
}

int sched_globalq_destroy(void)
{
    int expected = 1;
    if (atomic_load_explicit(&g_gq.inited, memory_order_acquire) != 1) {
        return SCHED_ERR_STATE; /* 未初始化 */
    }
    if (sched_globalq_len() != 0u) {
        return SCHED_ERR_STATE; /* 非空：先排空，G 不得随队列销毁而丢失 */
    }
    if (!atomic_compare_exchange_strong(&g_gq.inited, &expected, 0)) {
        return SCHED_ERR_STATE; /* 并发 destroy：仅一个所有者胜出 */
    }
    gq_reset();
    return SCHED_OK;
}

int sched_globalq_push(sched_g_t *g)
{
    unsigned pos;

    if (g == NULL) {
        return SCHED_ERR_INVAL;
    }
    if (atomic_load_explicit(&g_gq.inited, memory_order_acquire) != 1) {
        return SCHED_ERR_STATE;
    }

    pos = atomic_load_explicit(&g_gq.q.head, memory_order_relaxed);
    for (;;) {
        const unsigned idx = pos & GLOMQ_MASK;
        const unsigned seq = atomic_load_explicit(&g_gq.q.seq[idx], memory_order_acquire);
        const int diff = (int)(seq - pos);

        if (diff == 0) {
            /* 轮到我写：CAS 抢号（relaxed——槽位内容发布靠下方 seq 的 release）。 */
            if (atomic_compare_exchange_weak_explicit(&g_gq.q.head, &pos, pos + 1u,
                                                      memory_order_relaxed, memory_order_relaxed)) {
                break; /* 抢到 pos 号：该槽位归我独占，直到发布 seq = pos + 1 */
            }
            continue; /* 落败：pos 已被 CAS 刷新为最新 head，按新排号重读槽位序号 */
        }
        if (diff < 0) {
            return SCHED_ERR_FULL; /* 该槽位上一轮尚未被消费者归还：队满 */
        }
        pos = atomic_load_explicit(&g_gq.q.head, memory_order_relaxed); /* 排号过期：重读 */
    }

    g_gq.q.slot[pos & GLOMQ_MASK] = g; /* 普通写：由下方 release 发布 */
    atomic_store_explicit(&g_gq.q.seq[pos & GLOMQ_MASK], pos + 1u, memory_order_release);
    return SCHED_OK;
}

sched_g_t *sched_globalq_pop(void)
{
    unsigned pos;
    sched_g_t *g;

    if (atomic_load_explicit(&g_gq.inited, memory_order_acquire) != 1) {
        return NULL;
    }

    pos = atomic_load_explicit(&g_gq.q.tail, memory_order_relaxed);
    for (;;) {
        const unsigned idx = pos & GLOMQ_MASK;
        const unsigned seq = atomic_load_explicit(&g_gq.q.seq[idx], memory_order_acquire);
        const int diff = (int)(seq - (pos + 1u)); /* 就绪 = seq 已被生产者推进到 pos + 1 */

        if (diff == 0) {
            if (atomic_compare_exchange_weak_explicit(&g_gq.q.tail, &pos, pos + 1u,
                                                      memory_order_relaxed, memory_order_relaxed)) {
                break; /* 抢到 pos 号：该槽位归我独占，直到归还 seq = pos + CAP */
            }
            continue; /* 落败：pos 已刷新为最新 tail，重读 */
        }
        if (diff < 0) {
            return NULL; /* 空：该槽位尚未发布 */
        }
        pos = atomic_load_explicit(&g_gq.q.tail, memory_order_relaxed); /* 排号过期：重读 */
    }

    /* 槽位已由上方 acquire 读 seq 判定就绪：普通读安全（与生产者写由 release/acquire 定序）。 */
    g = g_gq.q.slot[pos & GLOMQ_MASK];
    atomic_store_explicit(&g_gq.q.seq[pos & GLOMQ_MASK], pos + SCHED_MAX_GLOMQ, memory_order_release);
    return g;
}

unsigned sched_globalq_len(void)
{
    /* 先 tail 后 head：head 单调增且恒 >= tail，故 head - tail 不下溢；
     * 并发推进时可能高估（两次读之间 tail 又前进），按容量封顶。 */
    unsigned tail = atomic_load_explicit(&g_gq.q.tail, memory_order_acquire);
    unsigned head = atomic_load_explicit(&g_gq.q.head, memory_order_acquire);
    unsigned len = head - tail;
    return len > SCHED_MAX_GLOMQ ? SCHED_MAX_GLOMQ : len;
}
