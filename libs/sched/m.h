#ifndef CASML_SCHED_M_H
#define CASML_SCHED_M_H

#include <pthread.h>
#include <semaphore.h>
#include <stdatomic.h>

#include "config.h"
#include "g.h"
#include "p.h"

/*
 * M（内核线程封装）与 M 池对外 API（R3-1/T4）。
 * 零锁零自旋：生命周期状态用 C11 atomics；M 闲置只用 sem_wait 阻塞 park（无忙等、无虚假唤醒忙转）。
 * 调度循环本体属 B3——本批次 M 醒来后确认未关停即重新 park。
 */

typedef enum sched_m_state {
    M_IDLE = 0,  /* 零值：未启动 */
    M_RUNNING,   /* 已 spawn，未 park（含刚被唤醒的瞬间） */
    M_PARKED,    /* 阻塞在 park 信号量上 */
    M_DEAD       /* 已退出，待 join / 已 join */
} sched_m_state_t;

typedef struct sched_m {
    pthread_t thread;      /* 内核线程句柄 */
    sched_p_t *p;          /* 绑定的 P（B2 一对一静态绑定；B3 才动态换绑） */
    sched_g_t *cur_g;      /* 当前执行的 G（B2 恒 NULL，字段随结构体草案先立） */
    unsigned id;           /* M 编号，等于创建序号 */
    sem_t park;            /* park 信号量：sem_post 唤醒一次；关停时逐 M post */
    _Atomic sched_m_state_t state;
} sched_m_t;

/*
 * 启动 nprocs 个 M，并静态绑定 nprocs 个 P（p_init）。
 * 返回：SCHED_OK；SCHED_ERR_INVAL（0 或超过上限）；SCHED_ERR_STATE（已在运行）；
 *       SCHED_ERR_THREAD（线程创建失败，已回收已创建部分并还原状态）。
 * 串行契约：本函数返回（成功或失败）之前不得调用 sched_shutdown——生命周期 CAS 只
 *           串行化所有权迁移，start∥shutdown 并发不互斥（详见 m.c SAFETY 块）。
 */
int sched_start(unsigned nprocs);

/* 关停并全量 join：逐 M post 唤醒 → join 全部 → sem_destroy + p_destroy 全部。
 * 返回：SCHED_OK；SCHED_ERR_STATE（未启动或已在关停）。残留线程数恒为 0。
 * 串行契约：不得与 sched_start 并发调用，须等其返回后再关停（详见 m.c SAFETY 块）。 */
int sched_shutdown(void);

/* 只读快照（无锁读：各自为 _Atomic 单字）。 */
unsigned sched_m_count(void);        /* 已启动且未关停的 M 数；关停完成后为 0 */
unsigned sched_m_parked_count(void); /* 当前阻塞在 park 上的 M 数（测试断言零忙等） */
unsigned sched_p_count(void);        /* 已 init 且未 destroy 的 P 数 */

/* 编译期锁定：M 状态字必须永远无锁。 */
_Static_assert(ATOMIC_INT_LOCK_FREE == 2, "M state word must be always lock-free");

#endif /* CASML_SCHED_M_H */
