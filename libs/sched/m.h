#ifndef CASML_SCHED_M_H
#define CASML_SCHED_M_H

#include <pthread.h>
#include <semaphore.h>
#include <stdatomic.h>

#include "config.h"
#include "g.h"
#include "p.h"

/*
 * M（内核线程封装）与 M 池对外 API（R3-1/T4 → R3-2/T2 增唤醒原语 → R3-2/T4 增调度循环支撑访问器）。
 * 零锁零自旋：生命周期状态用 C11 atomics；M 闲置只用 sem_wait 阻塞 park（无忙等、无虚假唤醒忙转）。
 * 调度循环本体在 loop.c（T4）：m_main → sched_loop_run；空闲时有界休眠退避 + m_park（带窗口复检）。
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

/* 关停并全量回收（R3-2 泄漏审计 med-1 / low-3 / low-4）：
 *   逐 M post 唤醒 → join 全部 → 孤儿清扫（DEAD 且从未 join 的 G：done 信号量销毁 + 结构归自由表）→ sem_destroy + p_destroy
 *   全部 → 尾检（g_live_count() 与 sched_globalq_len() 必须为 0）。
 * 返回：SCHED_OK；SCHED_ERR_STATE（未启动或已在关停；或尾检发现回收后仍有存活 G / 全局队列非空）；
 *       SCHED_ERR_SYS（join / sem_destroy / munmap 任一步失败——其余回收照常完成，不提前返回，错误聚合上报）。
 * 残留线程数恒为 0。
 * 契约（med-1）：(a) 关停自动清扫未 join 的 DEAD G（槽位 + 信号量回收，g_live_count() 归 0——调用方无需在关停前逐个 join）；
 *   (b) 关停完成后，对旧句柄 sched_join 一律返回 SCHED_ERR_STATE（句柄已随清扫失效；下次 sched_start 后旧句柄属
 *   use-after-free，仅靠约定禁止）。
 * 串行契约：不得与 sched_start 并发调用，须等其返回后再关停；不得与 sched_spawn / sched_join 并发（详见 m.c SAFETY 块）。 */
int sched_shutdown(void);
/* 关停语义（R3-2/T4）：置位后 M 不再 park，排空三级队列与在飞 G 后才退出；返回时队列为空、
 * 全部 G 已 DEAD 并已回收（joinable 的 done 已 post 的孤儿由清扫回收；调用方关停后 join 旧句柄得 SCHED_ERR_STATE），
 * 残留线程数恒为 0。 */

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
 * 唤醒一个 parked M：G 入队后调用一次（接入点：sched.c spawn 入队、gswitch.c yield 重入队——关停排空中不调用）。
 * 认领 = CAS M_PARKED→M_RUNNING 独占唤醒权，故一次调用最多 post 一个 M、一个 M 每次 park
 * 至多被认领一次（防惊群）；sem 计数持久 ⇒ post 早于 park 不丢唤醒。
 * 返回 1 = 已认领并 post；0 = 无可认领的 M（未启动，或全部在运行 / 已被别的唤醒者认领——
 * 此时本 G 会被某个醒着的 M 取走，调用方无需重试）。
 * 契约：不得与 sched_shutdown 并发调用（M 线程内部调用安全：join 完成前 sem 不销毁）。
 */
int sched_wake_one(void);

/* —— R3-2/T4：调度循环（loop.c / gswitch.c）用的池访问器与排空判据 —— */
/*
 * P 槽位访问器（偷取遍历用）：仅 [0, sched_p_count()) 已 p_init，越界返回 NULL。
 * 偷取者只触碰 victim->runq（多消费者 CAS 协议，T1），不得读写 victim 的其它 P 私有字段。
 */
sched_p_t *sched_p_slot(unsigned i);

/*
 * 阻塞 park（T4 自 m.c 导出给 loop.c；测试亦可直驱）：发布 M_PARKED → parked++ → recheck 窗口复检 → sem_wait（EINTR 续等）。
 * recheck 在 M_PARKED 已发布、parked 已递增之后、sem_wait 之前调用：三级队列快路径 + 一轮有界偷取（loop.c park_recheck；
 * 必须偷——唤醒只认领已 PARKED 的 M，别的 P 本地 runq 里的 G 对快路径不可见，不偷则认领落败的 M 会睡死）；
 * 有界、不重试；返回非 NULL 即撤销 park。
 * 返回：1 = 继续调度循环（未关停）；0 = 已请求关停——M 进入排空模式，不再 park。
 * *out_g：复检命中时非 NULL（撤销 park 去执行）；此时返回值仍可能为 0（关停中命中）——调用方必须先执行该 G。
 * 契约：仅 M 线程自身调用；零忙等——等待形态只有 sem_wait。
 */
typedef sched_g_t *(*sched_park_recheck_fn)(sched_m_t *m);
int sched_m_park(sched_m_t *m, sched_park_recheck_fn recheck, sched_g_t **out_g);

/* 关停请求标志（acquire 快照）：1 = sched_shutdown 已置位，M 进入排空模式、yield 重入队不再唤醒。 */
int sched_m_shutdown_requested(void);

/*
 * 关停完成标志（acquire 快照，R3-2 泄漏审计 med-1）：1 = 最近一次 sched_shutdown 的全部回收（M join、孤儿清扫、sem/P 销毁）
 * 已完成，直至下次 sched_start 清 0。置位期间：sched_join 对任何句柄一律 SCHED_ERR_STATE（DEAD 孤儿已被清扫回收，
 * 旧句柄不得再触碰可能已复用的槽位）；sched_spawn 一律 SCHED_ERR_STATE（low-4：spawn×shutdown 窗口早退，不分配 G）。
 * 与 sched_m_shutdown_requested 的分工：后者覆盖"关停已开始、尚未完成"的窗口（count 仍非 0，spawn 不能只看 count）。
 */
int sched_m_shutdown_done(void);

/*
 * 在飞 G 计数（关停排空判据）：sched_loop_run 进 switchto 前加一、返回后减一（减一在 yield 重入队之后）。
 * 排空判据"running == 0 且三级队列皆空"须先读 running（acquire）再读队列——见 m.c SAFETY。
 */
unsigned sched_m_running_count(void);
void sched_m_running_enter(void);
void sched_m_running_leave(void);

/* park 窗口复检命中次数（T4 可观测证据：封窗口确有必要）。 */
unsigned sched_m_park_recheck_hits(void);

/* 编译期锁定：M 状态字必须永远无锁。 */
_Static_assert(ATOMIC_INT_LOCK_FREE == 2, "M state word must be always lock-free");

#endif /* CASML_SCHED_M_H */
