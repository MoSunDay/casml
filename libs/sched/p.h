#ifndef CASML_SCHED_P_H
#define CASML_SCHED_P_H

#include <stdatomic.h>
#include <stddef.h>

#include "config.h"
#include "g.h"

/*
 * P（处理器槽位）与本地 runq（R3-1/T5）。
 * 无锁纪律：runq 是 grin 式 SPSC 无锁环——head/tail 为单调 _Atomic 计数器，
 * 槽位按 (计数 & mask) 取，满/空看计数差；生产者 release 写 tail、消费者 acquire 读 tail，
 * 反向对称。B4 偷取（多消费者）只需把 pop 升级为 CAS 抢 head，结构不变。
 */

typedef struct sched_runq {
    _Atomic unsigned head; /* 仅消费者写（单调递增，自由溢出按模运算仍成立） */
    _Atomic unsigned tail; /* 仅生产者写（单调递增） */
    sched_g_t *slot[SCHED_MAX_RUNQ_PER_P];
} sched_runq_t;

typedef enum sched_p_state {
    P_INIT = 0,  /* 零值：未初始化或已销毁（p_destroy 清零归此态） */
    P_ACTIVE     /* p_init 成功后 */
} sched_p_state_t;

typedef struct sched_p {
    sched_runq_t runq; /* 本地 FIFO 队列（无锁 SPSC） */
    sched_g_t *runnext; /* 下一个优先执行的 G（B3 调度循环使用） */
    unsigned id;       /* P 编号，与 M 一对一绑定（B2 静态绑定） */
    sched_p_state_t state;
    void *pool_slots[SCHED_STACK_POOL_MAX]; /* G 栈复用池（LIFO freelist，P 私有） */
    unsigned pool_count; /* 池内栈数；destroy 后必须归零 */
} sched_p_t;

/* —— runq（无锁 SPSC：单生产者单消费者各一字段独占写）—— */
void runq_init(sched_runq_t *q);
int runq_push(sched_runq_t *q, sched_g_t *g);      /* SCHED_OK / SCHED_ERR_INVAL / 满返回 SCHED_ERR_STATE */
sched_g_t *runq_pop(sched_runq_t *q);              /* 空返回 NULL */
unsigned runq_len(const sched_runq_t *q);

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
