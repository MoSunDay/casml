#ifndef CASML_SCHED_LOOP_H
#define CASML_SCHED_LOOP_H

#include "config.h"
#include "g.h"
#include "m.h"

/*
 * 调度循环（R3-2/T4，B3）：findrunnable 兜底序 + M 主循环 + work-stealing（T6 再细化随机受害者与退避）。
 * 零锁零自旋：等待只有 clock_nanosleep 有界退避（backoff.h）与 m.c 的 m_park（sem_wait 阻塞）。
 */

/*
 * M 线程主体（m.c 的 m_main 在置好线程身份后调用）：sched_findrunnable → sched_switchto → DEAD 收尾 → 继续，
 * 直到关停且排空才返回。running 计数在 switchto 前加一、返回后减一（关停排空判据，见 m.h）。
 */
void sched_loop_run(sched_m_t *m);

/*
 * 取下一个可跑 G。兜底序：runnext → 本地 runq → 全局队列 → 偷（xorshift32 随机起点环形遍历其余 P，偷一半，
 * 首个直接执行、其余已入本 P 队尾；每个候选至多一次、走完一轮即放弃）→ 有界递增休眠退避（至 1.6ms 上限）
 * → m_park（窗口复检）→ 被唤醒后回到顶部重扫。
 * 返回 NULL 仅当关停且已排空（无在飞 G 且三级队列皆空）——此时调用方退出循环。
 * 调用契约：m 非 NULL、是调用线程自身的 M、其 P 为该 M 独占生产者（runq_push 只发生在 yield 重入队与偷取 dst）。
 */
sched_g_t *sched_findrunnable(sched_m_t *m);

/* 观测：成功偷取次数（每次 steal_half 胜出计 1）；sched_loop_reset 由 sched_start 调用归零。 */
unsigned sched_steal_count(void);
/* 观测：每 P 执行过的 G 次数（下标 = P id，P 与 M 一对一静态绑定；relaxed 快照，只作观测不做同步）。 */
unsigned sched_p_exec_count(unsigned pidx);
void sched_loop_reset(void);

#endif /* CASML_SCHED_LOOP_H */
