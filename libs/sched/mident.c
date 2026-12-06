// SAFETY: 当前线程的 M 身份不变式——libs/sched/mident.c，R3-2/T3 建（T4 自 m.c 拆出），ADR-012 模块级信任边界声明。
//
// 并发契约（谁写谁读、什么序）：
// - t_cur_m 是 C11 _Thread_local 指针：每线程一份，读写的都是本线程私有副本，零竞争、无跨线程序约束。
//   M 线程由 m.c 的 m_main 入口写入自身；非 M 线程恒 NULL（或测试泵注入的伪 M：只需 cur_g / p 两字段有效，
//   其余字段不得被运行时触碰——trampoline 与 spawn 只读这两项）。
// - 切入契约：切入方（switchto / 测试泵）在 swapcontext 前写 m->cur_g，trampoline 在同线程内稍后读取——
//   同线程程序序 + swapcontext 的函数调用边界保证可见，无需原子。
// - mident 的写只发生在"本线程尚未切入任何 G"时（线程入口 / 测试泵 setup / 泵结束），切回后再清除。
//
// 内存配对义务：无（线程存储期由 C 运行时管理）。
//
// 错误传播路径：无错误路径；sched_current_m 对非 M 线程返回 NULL（调用方按"无 P"处理）。

#include "m.h"

static _Thread_local sched_m_t *t_cur_m = NULL;

sched_m_t *sched_current_m(void)
{
    return t_cur_m;
}

void sched_set_current_m(sched_m_t *m)
{
    t_cur_m = m;
}
