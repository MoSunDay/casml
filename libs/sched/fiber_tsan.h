#ifndef CASML_SCHED_FIBER_TSAN_H
#define CASML_SCHED_FIBER_TSAN_H

/*
 * TSan fiber 注解（R3-2/T4/T5）。
 *
 * 为什么：TSan 以 OS 线程为单位维护"影子栈"（__tsan_func_entry/exit 的配对）与栈区间。G 栈经 swapcontext 切入后，
 * trampoline / entry 的帧在 TSan 看来属于切入线程且永不返回（setcontext 回切），G 又可能在另一线程恢复——帧的
 * entry/exit 落到不同线程的影子栈上，计数失衡直至写越界，表现为 TSan 运行时自身崩溃 / 内部互斥自旋（实测：SEGV
 * 于 TSan 线程状态区、卡在 TraceSwitch 的锁上）。本工具链的 libtsan 提供 fiber API（__tsan_*fiber*，把 fiber 当
 * "线程"看待：每个 fiber 有自己的影子栈与时钟向量；切换注解建立 happens-before），却不拦截 ucontext 函数——
 * 切换点必须手工注解。
 *
 * 契约（与 tsan_interface.h 的 Fiber annotation 对齐）：
 *   - 每 G 栈至多一个 fiber：惰性创建——trampoline 首次进入且句柄为 NULL 时 __tsan_create_fiber（g.c），g_free 销毁
 *     （不得在该 fiber 自己的栈上销毁——g_free 只在切入方 M 栈或 spawn 失败路径上调用）。从不运行过的 G 永远没有
 *     fiber：TSan 把每个 fiber 当一个线程记入线程表（上限 8128 < SCHED_MAX_G = 8192），若在 g_new 即创建，"G 表耗尽"
 *     用例在 TSan 下会触发 TSan 自身的 "Thread limit exceeded"（实测 rc=66）；销毁后的句柄进入 TSan 的隔离队列并被
 *     回收复用（实测 create→switch→destroy 循环 2e4 次不耗尽）。推论：TSan 下同时"运行过且未回收"的 G 不得超过
 *     8128（非 TSan 构建无此限制）。
 *   - 切到 G 栈之后（trampoline 首次进入、sched_g_yield 被 swapcontext 恢复的第二次返回）第一件事：
 *     fiber_tsan_switch_to(g->fiber)；切回 M 栈之后（sched_switchto 的 swapcontext 返回处、测试泵同位置）：
 *     fiber_tsan_switch_to(切入前取得的切入方 fiber 句柄)。两处注解之前只允许不访问 G/M 数据的指令。
 *   - 影子栈配对不变式：带插桩的函数帧只能在同一个 fiber 上进入/退出。跨 TLS 切换的注解函数自身必须 no_sanitize_thread
 *     （见 fiber_tsan_switch_to），否则 __tsan_func_entry/exit 落在两个 fiber 上——目标 fiber 下溢、切出方泄漏。
 *   - 非 TSan 构建（含 ASan）符号为 NULL：判空跳过，句柄恒 NULL，零开销路径。
 */

#include <stddef.h>

void *__tsan_get_current_fiber(void) __attribute__((weak));
void *__tsan_create_fiber(unsigned flags) __attribute__((weak));
void __tsan_destroy_fiber(void *fiber) __attribute__((weak));
void __tsan_switch_to_fiber(void *fiber, unsigned flags) __attribute__((weak));

/* 当前 fiber 句柄（TSan：本线程的主 fiber 或已切入的 G fiber；非 TSan：NULL）。 */
static inline void *fiber_tsan_current(void)
{
    return (__tsan_get_current_fiber != NULL) ? __tsan_get_current_fiber() : NULL;
}

/* 为新 G 栈创建 fiber 句柄（flags = 0：普通 fiber，非 FIBER_FLAG_SWITCHER）。 */
static inline void *fiber_tsan_create(void)
{
    return (__tsan_create_fiber != NULL) ? __tsan_create_fiber(0u) : NULL;
}

/* 销毁 fiber 句柄：调用方不得正运行在该 fiber 的栈上（g_free 在 M 栈上）。 */
static inline void fiber_tsan_destroy(void *fiber)
{
    if (__tsan_destroy_fiber != NULL && fiber != NULL) {
        __tsan_destroy_fiber(fiber);
    }
}

/*
 * 切换注解：在目标栈上、任何数据访问之前调用；fiber 为 NULL（非 TSan）时跳过。
 *
 * no_sanitize_thread（必须）：本函数跨 TLS fiber 切换——进入时 cur_thread 是切出方，返回时是目标 fiber。GCC 对
 * static inline 函数先做 TSan 插桩再做内联：被 no_sanitize_thread 的调用方（g_trampoline）调用时不会内联，而是外联成
 * 一个"带插桩"的独立函数，其 __tsan_func_entry 压在切出方的影子栈、__tsan_func_exit 却从目标 fiber 的影子栈弹出——
 * 目标 fiber 的 shadow_stack_pos 下溢到基址 -8，此后每次压栈都写在该 tid 的 Trace 头部（基址处正是 TraceSwitch 用的
 * 自旋锁），tid 复用时 TSan 运行时在该锁上永久自旋（实测 gdb 硬件观察点抓到 g_trampoline → fiber_tsan_switch_to →
 * FuncEntry(S_main)/FuncExit(S_G)）。禁止插桩后，函数内既无 entry/exit 也无访问检查，切换本身由 __tsan_switch_to_fiber
 * 完成（它自身不压影子栈）。在带插桩的调用方里（sched_switchto / sched_g_yield / 测试泵）GCC 同样不内联——退化为普通调用，无妨。
 */
static inline __attribute__((no_sanitize_thread)) void fiber_tsan_switch_to(void *fiber)
{
    if (__tsan_switch_to_fiber != NULL && fiber != NULL) {
        __tsan_switch_to_fiber(fiber, 0u);
    }
}

#endif /* CASML_SCHED_FIBER_TSAN_H */
