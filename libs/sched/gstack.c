// SAFETY: G 栈映射层不变式——libs/sched/gstack.c，R3-2/T5，ADR-012 模块级信任边界声明。
//
// 并发契约（谁写谁读、什么序）：
// - 本层零共享可变状态（计数除外）：每次 gstack_map 得到的映射归调用线程独占（g_new 期归 G 结构所有者，
//   DEAD 后归 P 栈池——P 私有），本层不读不写任何 G 字段。
// - guard 布局：mmap(SCHED_G_STACK_SIZE + SCHED_PAGE_SIZE, RW) → 低地址页 mprotect(PROT_NONE) → 返回 base + PAGE。
//   返回值与其后的 SCHED_G_STACK_SIZE 字节恰为 ucontext 的 ss_sp/ss_size 区间；guard 紧贴其下、不属 ASan
//   fiber 注解声明的栈区间（switchto 传的 bottom = 返回值）。栈向低地址生长：越界压栈先撞 guard → SIGSEGV。
// - 池化复用 guard 保持：p_stack_put/p_stack_get 原样传递句柄，不来回 mprotect；munmap 不看页保护，
//   故归还内核前无需恢复 RW（r3-2.md T5 的"归还池前恢复 RW"在此省略：多一次系统调用、零收益，见 gstack.h）。
// - 计数：mmap_cnt / munmap_cnt 为 relaxed 原子 RMW——多 M 并发 g_new/g_dead_finish/p_destroy 同时记账；
//   只做观测、不参与同步。只记成功：live = mmap − munmap 恒 ≥ 0，等于当前存活映射数；全部归还后为 0。
//
// 内存配对义务
// - gstack_map 成功 ⇔ 恰一次 gstack_unmap；map 内部失败路径自回收（mprotect 失败 → munmap 整段后返回 NULL）。
//
// 错误传播路径（纯返回码）
// - gstack_map：NULL = mmap 或 mprotect 失败。gstack_unmap：SCHED_OK / SCHED_ERR_INVAL（NULL）/ SCHED_ERR_SYS（munmap 失败）。

/* MAP_ANONYMOUS/MAP_STACK 为 libc 扩展，-std=c11 严格模式默认不暴露：须在首个系统头之前开启（沿用 p.c 最小面）。 */
#define _DEFAULT_SOURCE

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/mman.h>

#include "config.h"
#include "gstack.h"

#ifndef MAP_STACK
#define MAP_STACK 0 /* 可移植回退：无 MAP_STACK 的平台退化为普通匿名映射 */
#endif

/* 映射单例观测计数：本文件唯一全局可变状态，仅经本文件函数访问（对齐 m.c / g.c 的单例纪律）。 */
static struct {
    _Atomic unsigned mmap_cnt;  /* 成功 mmap 次数 */
    _Atomic unsigned munmap_cnt; /* 成功 munmap 次数 */
} g_stk;

_Static_assert(ATOMIC_INT_LOCK_FREE == 2, "stack counters must be always lock-free");

void *gstack_map(void)
{
    const size_t total = (size_t)SCHED_G_STACK_SIZE + SCHED_PAGE_SIZE;
    uint8_t *base = mmap(NULL, total, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS | MAP_STACK, -1, 0);

    if (base == MAP_FAILED) {
        return NULL;
    }
    if (mprotect(base, SCHED_PAGE_SIZE, PROT_NONE) != 0) {
        (void)munmap(base, total); /* 失败回滚：不留半成品映射 */
        return NULL;
    }
    atomic_fetch_add_explicit(&g_stk.mmap_cnt, 1u, memory_order_relaxed);
    return base + SCHED_PAGE_SIZE; /* 跳过 guard：可用区低地址 */
}

int gstack_unmap(void *usable)
{
    uint8_t *base;

    if (usable == NULL) {
        return SCHED_ERR_INVAL;
    }
    base = (uint8_t *)usable - SCHED_PAGE_SIZE; /* 映射基址 = 可用区低地址 − guard 页 */
    if (munmap(base, (size_t)SCHED_G_STACK_SIZE + SCHED_PAGE_SIZE) != 0) {
        return SCHED_ERR_SYS;
    }
    atomic_fetch_add_explicit(&g_stk.munmap_cnt, 1u, memory_order_relaxed);
    return SCHED_OK;
}

unsigned gstack_mmap_count(void)
{
    return atomic_load_explicit(&g_stk.mmap_cnt, memory_order_relaxed);
}

unsigned gstack_munmap_count(void)
{
    return atomic_load_explicit(&g_stk.munmap_cnt, memory_order_relaxed);
}

unsigned gstack_live_count(void)
{
    return gstack_mmap_count() - gstack_munmap_count();
}
