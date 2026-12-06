#ifndef CASML_SCHED_M_H
#define CASML_SCHED_M_H

#include <pthread.h>
#include <semaphore.h>
#include <stdatomic.h>

#include "config.h"
#include "g.h"
#include "p.h"

/*
 * M（内核线程封装）与 M 池对外 API（R3-1/T4 → R3-2/T2 增唤醒原语）。
 * 零锁零自旋：生命周期状态用 C11 atomics；M 闲置只用 sem_wait 阻塞 park（无忙等、无虚假唤醒忙转）。
 * 调度循环本体属 B3——本批次 M 醒来后确认未关停即重新 park。
 * 唤醒：G 就绪后调用 sched_wake_one()，认领（CAS M_PARKED→M_RUNNING）并 post 一个 parked M。
 */

typedef enum sched_m_state {
    M_IDLE = 0,  /* 零值：未启动 */
    M_RUNNING,   /* 已 spawn，未 park（含刚被唤醒的瞬间、已被唤醒者认领但尚未 post 到位的瞬间） */
    M_PARKED,    /* 阻塞在 park 信号量上，或正进入阻塞——唯一可被 sched_wake_one 认领的状态 */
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
unsigned sched_m_wakeups(void);      /* 累计从 sem_wait 返回的次数（零丢失唤醒的可观测证据） */
unsigned sched_m_parked_low(void);   /* parked 低水位：只要发生过唤醒就低于启动时的 M 数 */

/*
 * 当前线程的 M 身份（R3-2/T3）：C11 _Thread_local 指针，每线程一份、零竞争。
 * M 线程在 m_main 入口自置；非 M 线程恒 NULL——sched_spawn 据此选"本地 runq（M 线程）/ 全局队列（无 P 线程）"，
 * g.c 的 trampoline 据此取 m->cur_g（entry/ctx 不走 makecontext 变参）。
 * sched_set_current_m：运行时引导（m_main）与测试泵注入伪 M（仅需 cur_g/p 两字段有效）用；传 NULL 清除。
 */
sched_m_t *sched_current_m(void);
void sched_set_current_m(sched_m_t *m);

/*
 * 唤醒一个 parked M：G 入队后调用一次（T3/T4 接入；本批次只提供原语）。
 * 认领 = CAS M_PARKED→M_RUNNING 独占唤醒权，故一次调用最多 post 一个 M、一个 M 每次 park
 * 至多被认领一次（防惊群）；sem 计数持久 ⇒ post 早于 park 不丢唤醒。
 * 返回 1 = 已认领并 post；0 = 无可认领的 M（未启动，或全部在运行 / 已被别的唤醒者认领——
 * 此时本 G 会被某个醒着的 M 取走，调用方无需重试）。
 * 契约：不得与 sched_shutdown 并发调用（M 线程内部调用安全：join 完成前 sem 不销毁）。
 */
int sched_wake_one(void);

/* 编译期锁定：M 状态字必须永远无锁。 */
_Static_assert(ATOMIC_INT_LOCK_FREE == 2, "M state word must be always lock-free");

#endif /* CASML_SCHED_M_H */
