#ifndef CASML_SCHED_H
#define CASML_SCHED_H

#include "config.h"
#include "g.h"

/*
 * sched 对外 API（R3-2/T3：spawn / join）。B6 ADR 冻结前签名可变；全部为库符号（compiler/ 零改动）。
 * 纪律：零锁零自旋——等待只有 sem_wait（join）与 clock_nanosleep 有界退避（spawn 入队竞争）。
 */

/*
 * 创建 G 并入队：
 *   g_new（栈取当前 P 池，无 P 线程直接 mmap）→ 入当前 M 的本地 runq；本地满 → 入全局队列；
 *   两级皆满或 G 表耗尽 → clock_nanosleep 有界递增退避后重试（SCHED_SPAWN_BACKOFF_TRIES 次，
 *   最坏累计 ≈ 13 ms），仍失败则回收本次 G 并返回 SCHED_ERR_FULL。入队成功后 sched_wake_one()。
 * 句柄：out != NULL 时 *out 收到可 join 的句柄（joinable）；out == NULL 为 detached（DEAD 即自动回收结构）。
 * 返回：SCHED_OK / SCHED_ERR_INVAL（entry NULL）/ SCHED_ERR_STATE（sched_start 未启动，或关停已开始 / 已完成——
 *       防御性早退，不分配 G、不取栈，零残留）/ SCHED_ERR_FULL（退避耗尽）/ SCHED_ERR_SYS（栈、sem、getcontext 失败）。
 * 契约：不得与 sched_shutdown 并发（sched_wake_one 的关停串行契约）；入队后 G 归调度器，调用方只持有句柄。
 * 排空期间在 G 内 spawn（M 线程上、shutdown 已置位）得 SCHED_ERR_STATE：调用方须按错误码处理，不得假定成功。
 * 非 M 线程（无 P）spawn 直接入全局队列；全局队列按需 init（CAS 幂等），destroy 仍由调用方在排空后执行。
 */
int sched_spawn(sched_g_entry entry, void *ctx, sched_g_t **out);

/*
 * 阻塞等待 G 到达 DEAD（sem_wait，零忙等），返回 SCHED_OK。
 * 句柄消耗语义：成功返回即回收 G 结构（句柄失效，不得再次 join / 解引用）；B6 接 owned 语言层前仅靠约定。
 * 返回：SCHED_OK / SCHED_ERR_INVAL（NULL 或不在 G 表内的句柄）/ SCHED_ERR_STATE（句柄已消耗、尚未 spawn
 *       或 detached G——其 done 永不 post；睡前预检依据 joinable == 0，不读运行期 state）。并发重复 join 属调用方违约。
 * 关停契约（R3-2 泄漏审计 med-1）：sched_shutdown 自动清扫未 join 的 DEAD G（槽位 + 信号量回收，无需关停前逐个 join）；
 *       关停完成后对旧句柄 join 一律 SCHED_ERR_STATE（按关停完成标志确定性拒绝，不触碰可能已复用的槽位）；
 *       下次 sched_start 之后旧句柄属 use-after-free，仅靠约定禁止。join 不得与 sched_shutdown 并发（串行契约）。
 */
int sched_join(sched_g_t *g);

#endif /* CASML_SCHED_H */
