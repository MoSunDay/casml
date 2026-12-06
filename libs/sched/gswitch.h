#ifndef CASML_SCHED_GSWITCH_H
#define CASML_SCHED_GSWITCH_H

#include "config.h"
#include "g.h"
#include "m.h"

/*
 * ucontext 切换（R3-2/T5，B5）：switchto 封装 + yield 挂起点。T3 切入契约（g.c trampoline 注释）三条在此落实：
 *   (a) swapcontext 前写 g->ret_ctx 与 sched_current_m()->cur_g；
 *   (b) 切换前后 fiber_asan_switch_away() / fiber_asan_switch_in() 成对；
 *   (c) 回切返回后（切入方栈上）g->state == G_DEAD ⇒ g_dead_finish(p, g)。
 * 纯函数式：无全局状态；同步只经 G 的 state 字段（同一 G 在任一时刻只被一个 M 触碰，切换点即交接点）。
 */

/*
 * 切入 G 执行（在调用线程即 M 的栈上；调用前提：g 归本 M 独占、state == G_RUNNABLE）。
 * 返回时机：G 让出（sched_g_yield：G_YIELDING ⇒ 本函数把它重新入队——本 P 队尾 → 全局队列 → 退避重试）
 * 或 G 死亡（G_DEAD ⇒ 本函数 g_dead_finish 归还栈/结构）。返回后 g 可能已失效（detached DEAD 即回收）。
 * 返回：SCHED_OK / SCHED_ERR_INVAL / SCHED_ERR_SYS（swapcontext 失败：G 未执行，按 DEAD 收尾，不泄漏）。
 */
int sched_switchto(sched_m_t *m, sched_g_t *g);

/*
 * G 内让出（挂起点）。内部名——绝不可叫 sched_yield（与 POSIX <sched.h> 冲突，且机检把 sched_yield 列为忙等红线）；
 * B6 绑定层再定对外名 sched::yield。
 * 语义：当前 G 标记 G_YIELDING → 切回 M → M 在本 P 队尾重新入队（满则全局队列；再满则有界休眠退避后重试，
 * 退避耗尽仍满则直接恢复本 G——不丢 G、不让单 M 永眠，仅该饱和边角牺牲一次队尾序）→ 再次被 switchto 时从此返回。
 * 为什么先切回再入队而不是在 G 栈上入队：入队即发布，他 M 可立即偷到并 swapcontext(&back, &g->ucp) 读 ucp，
 * 与本 G 正在进行的保存（getcontext(&g->ucp)）写 ucp 竞争（撕裂/旧上下文重放）；Go 的 gosched 同款——
 * gogo 回 M 栈后才 ready(gp)。回切用 getcontext + setcontext（不用 swapcontext：ASan 拦截器帧带每线程 canary，见 gswitch.c）。
 * G 代码约束（B6 绑定层义务）：跨 sched_g_yield 存活的 G 栈帧在让出线程创建、可能在另一线程返回，而栈保护 canary
 * 每线程一份 ⇒ 编译 G 代码须 -fno-stack-protector（libs/sched 自身由 Makefile 对 gswitch.c 关闭）。
 * 返回：SCHED_OK（已让出并被恢复）/ SCHED_ERR_STATE（不在 G 上下文中：非 M 线程或 cur_g 为空）/ SCHED_ERR_SYS。
 */
int sched_g_yield(void);

/*
 * TSan fiber 注解义务（fiber_tsan.h）：凡绕过 sched_switchto 自行 swapcontext 切入 G 栈的代码（如测试泵），切回后
 * 第一件事必须 fiber_tsan_switch_to(切入方 fiber 句柄)——句柄在切换前以 fiber_tsan_current() 取得；G 侧的注解
 * （trampoline 首次进入、sched_g_yield 第二次返回）已由库内落实，切入方无需重复。缺注解时 TSan 的影子栈在跨线程
 * 恢复的 G 上失衡，表现为 TSan 运行时自身崩溃（见 fiber_tsan.h）。
 */

#endif /* CASML_SCHED_GSWITCH_H */
