#ifndef CASML_SCHED_P_H
#define CASML_SCHED_P_H

#include <stdatomic.h>
#include <stddef.h>

#include "config.h"
#include "g.h"

/*
 * P（处理器槽位）与本地 runq（R3-1/T5 → R3-2/T1 多消费者化）。
 * 无锁纪律：runq 是 grin 式无锁环——head/tail 为单调 _Atomic 计数器，
 * 槽位按 (计数 & mask) 取，满/空看计数差；生产者 release 写 tail、消费者 acquire 读 tail。
 * 消费侧为多消费者：本地 pop 与 steal_half 共用同一条"CAS 抢 head"竞争路径，
 * 胜者独占槽位、败者重读（pop）或放弃（steal）。结构仍是 2 计数器 + 槽数组（布局断言锁定）。
 */

typedef struct sched_runq {
    _Atomic unsigned head; /* 消费者经 CAS 推进（单调递增，自由溢出按模运算仍成立）；生产者 acquire 读以判满/复用槽 */
    _Atomic unsigned tail; /* 仅生产者写（单调递增，release 发布槽位） */
    sched_g_t *_Atomic slot[SCHED_MAX_RUNQ_PER_P]; /* 元素为原子指针（_Atomic 修饰指针本身） */ /* 原子访问：消费者 acquire 读（含 CAS 前预读）× 生产者 relaxed 写，杜绝败者预读 × 生产者回绕写的 C11 竞争 */
} sched_runq_t;

typedef enum sched_p_state {
    P_INIT = 0,  /* 零值：未初始化或已销毁（p_destroy 清零归此态） */
    P_ACTIVE     /* p_init 成功后 */
} sched_p_state_t;

typedef struct sched_p {
    sched_runq_t runq; /* 本地 FIFO 队列（无锁环：单生产者、多消费者——本地 pop 与偷取共用 head CAS） */
    sched_g_t *runnext; /* 下一个优先执行的 G（B3 调度循环使用） */
    unsigned id;       /* P 编号，与 M 一对一绑定（B2 静态绑定） */
    sched_p_state_t state;
    void *pool_slots[SCHED_STACK_POOL_MAX]; /* G 栈复用池（LIFO freelist，P 私有） */
    unsigned pool_count; /* 池内栈数；destroy 后必须归零 */
} sched_p_t;

/* —— runq（无锁环：单生产者独占 tail；多消费者经 CAS 抢 head）—— */
void runq_init(sched_runq_t *q);
/* 入队（仅允许由该队列的唯一生产者线程调用：本地 M 对自己的 runq，或偷取者对自己的 dst）。
 * 返回 SCHED_OK / SCHED_ERR_INVAL（NULL 参数）/ SCHED_ERR_FULL（队满，不入队，由调用者决定丢弃/退避）。 */
int runq_push(sched_runq_t *q, sched_g_t *g);
/* 出队（多消费者安全：与 steal_half 共用 head CAS 竞争路径，CAS 落败重读重试）。空返回 NULL。 */
sched_g_t *runq_pop(sched_runq_t *q);
/* 从 victim 偷一半到 dst 队尾（多消费者安全；dst 的唯一生产者必须是调用线程本身）。
 * n = len(victim) / 2；len == 1 时取 n = 1（单 G 也能被偷走，见 p.c 取舍注释）；
 * n 再按 dst 剩余空间封顶（首个 G 直接返回不入队），故内部 runq_push 恒成功、不丢 G。
 * 返回偷到的首个 G（供立即执行，不入 dst）；victim 空或 CAS 竞争落败返回 NULL（偷取数 0，不重试狂抢）。
 * 其余 n-1 个按原 FIFO 序追加到 dst 队尾。 */
sched_g_t *steal_half(sched_runq_t *victim, sched_runq_t *dst);
unsigned runq_len(const sched_runq_t *q);               /* 只读快照 ∈ [0, SCHED_MAX_RUNQ_PER_P]，真实长度的上界 */

/* —— P 生命周期（纯函数：状态经参数与返回值，零隐藏全局）—— */
int p_init(sched_p_t *p, unsigned id);             /* 要求 *p 为零值；重复 init 报 SCHED_ERR_STATE */
int p_destroy(sched_p_t *p);                       /* munmap 池内全部栈并清零；幂等，重复调用 SCHED_OK */

/* —— G 栈复用池（mmap(MAP_STACK)/munmap 严格配对，计数可断言）—— */
void *p_stack_get(sched_p_t *p);                   /* 先取池、池空再 mmap；失败 NULL */
int p_stack_put(sched_p_t *p, void *stack);        /* 入池或池满 munmap；NULL 栈 SCHED_ERR_INVAL */
unsigned p_stack_pool_len(const sched_p_t *p);

/* —— 布局与无锁不变式（编译期锁定）—— */
_Static_assert(ATOMIC_INT_LOCK_FREE == 2, "runq counters must be always lock-free");
_Static_assert(ATOMIC_POINTER_LOCK_FREE == 2, "runq slots must be always lock-free");
_Static_assert(sizeof(sched_runq_t) ==
                   SCHED_MAX_RUNQ_PER_P * sizeof(sched_g_t *) + 2u * sizeof(unsigned),
               "runq layout locked: 2 counters + slot array, no padding drift");
_Static_assert(_Alignof(sched_p_t) == _Alignof(void *), "P alignment must be pointer-sized");

#endif /* CASML_SCHED_P_H */
