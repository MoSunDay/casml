#ifndef CASML_SCHED_GLOBALQ_H
#define CASML_SCHED_GLOBALQ_H

#include <stdatomic.h>

#include "config.h"
#include "g.h"

/*
 * 全局队列（跨 P 分发兜底，R3-2/T2）：Dmitry Vyukov 有界 MPMC 环。
 * 结构 = 双计数（生产排号 head / 消费排号 tail，均单调递增）+ 每槽位序号 seq[]：
 *   - 槽位序号是唯一同步源：生产者 release 写 seq = pos + 1 发布 G，消费者 acquire 读 seq 判就绪；
 *     消费者 release 写 seq = pos + 容量 归还槽位，下一轮生产者 acquire 读到后才可复用。
 *   - 抢号：push CAS 抢 head、pop CAS 抢 tail；胜者独占该槽位直到发布 seq，败者重读（无自旋：重读有界）。
 * 槽位指针是普通（非原子）读写——同一槽位"上一轮消费者读"与"下一轮生产者写"由 seq 的
 * release/acquire 配对定序，不存在数据竞争（详见 globalq.c SAFETY 块）。
 * 单例纪律：队列实例是 globalq.c 的文件作用域 static，仅经本头函数访问（对齐 m.c 的 M 池）。
 */

typedef struct sched_globalq {
    _Atomic unsigned head;                  /* 生产者排号：单调递增，多生产者 CAS 抢号 */
    _Atomic unsigned tail;                  /* 消费者排号：单调递增，多消费者 CAS 抢号 */
    sched_g_t *slot[SCHED_MAX_GLOMQ];       /* 槽位：G 指针（普通写，由 seq 发布/判就绪） */
    _Atomic unsigned seq[SCHED_MAX_GLOMQ];  /* 槽位序号：就绪/归还判定的唯一同步源 */
} sched_globalq_t;

/*
 * 单例生命周期（串行契约，同 m.c 的 sched_start/sched_shutdown：init/destroy 不得与其他
 * 队列操作并发，调用方保证 init 返回后其它线程才可 push/pop）。
 * sched_globalq_init：SCHED_OK / SCHED_ERR_STATE（已初始化，重复 init）。
 * sched_globalq_destroy：SCHED_OK / SCHED_ERR_STATE（未初始化，或队列非空——必须先排空，
 *                        G 不得随队列销毁而丢失）。
 */
int sched_globalq_init(void);
int sched_globalq_destroy(void);

/*
 * 入队（多生产者安全）。返回 SCHED_OK / SCHED_ERR_INVAL（NULL）/ SCHED_ERR_STATE（未 init）/
 * SCHED_ERR_FULL（队满：满分支属调用方决策点，有界休眠退避在 T3/T4 接入，本层不退避不重试）。
 */
int sched_globalq_push(sched_g_t *g);

/* 出队（多消费者安全）。空 / 竞争落败（可重入再试）返回 NULL，不是错误。 */
sched_g_t *sched_globalq_pop(void);

/* 只读快照长度 ∈ [0, SCHED_MAX_GLOMQ]：先读 tail 后读 head（head 单调增 ⇒ 差值不下溢），
 * 并发推进时可能高估，按容量封顶；静默（无并发 push/pop）时为精确值。 */
unsigned sched_globalq_len(void);

/* —— 布局与无锁不变式（编译期锁定）—— */
_Static_assert(ATOMIC_INT_LOCK_FREE == 2, "globalq counters and slot seq must be always lock-free");
_Static_assert(ATOMIC_POINTER_LOCK_FREE == 2, "globalq slots must be always lock-free");
_Static_assert(sizeof(sched_globalq_t) ==
                   2u * sizeof(unsigned) + SCHED_MAX_GLOMQ * sizeof(sched_g_t *) +
                       SCHED_MAX_GLOMQ * sizeof(unsigned),
               "globalq layout locked: 2 counters + slot array + seq array, no padding drift");

#endif /* CASML_SCHED_GLOBALQ_H */
