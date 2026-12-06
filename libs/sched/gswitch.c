// SAFETY: ucontext 切换不变式——libs/sched/gswitch.c，R3-2/T5，ADR-012 模块级信任边界声明。
//
// 并发契约（谁写谁读、什么序）：
// - 切入契约（g.c trampoline 三条在此落实）：(a) swapcontext 前写 g->ret_ctx 与 sched_current_m()->cur_g——同线程程序序，
//   trampoline 在同线程稍后读取（swapcontext 调用边界），无跨线程访问；(b) fiber_asan_switch_away（切入方栈上、切换前）与
//   fiber_asan_switch_in（新栈上、切换后）成对，含失败分支的补完；(c) 切回返回后在切入方（M）栈上：g->state == G_DEAD ⇒
//   g_dead_finish(p, g)（绝不在 G 自己的栈上归还——归还即可能 munmap）。
// - G 独占权随"切回"移交：RUNNING 期间归执行它的 M 独占。sched_g_yield 先写 state = G_YIELDING 再 getcontext 保存 +
//   setcontext 回切（普通写；同线程先行发生于切入方回切后的读取），切入方据此把它重新入队：置 G_RUNNABLE 后 runq_push（tail release）/
//   globalq seq release 发布，消费者 acquire 取得。"先切回再入队"而非"入队再切回"：入队即发布，偷取者可立刻 swapcontext
//   进 g->ucp；若本 G 尚未完成回切（ucp 未保存）即被踩——Go gosched 同构：入队是让出序列的最后一步。
// - 恢复后刷新切入方栈区间：G 可能被另一 M 恢复，sched_g_yield 第二次 getcontext 返回后用 fiber_asan_switch_in 回填的
//   旧栈区间重写 g->ret_bottom/ret_size（下次 yield/死亡回切的 ASan 目标区间）——只在 G 自己的栈上写、切入方不读。
// - TSan fiber 注解（fiber_tsan.h）：切入方 fiber 句柄在 swapcontext 前取（sched_switchto 入口，仍在切入方栈上），切回后
//   第一件事切回它；G 侧在 sched_g_yield 第二次返回处切回 g->fiber（trampoline 首次进入处惰性创建并切入，在 g.c；故此处
//   读到的 g->fiber 必非 NULL）。每个切换点
//   恰一次注解，影子栈与 fiber 时钟向量随之成对迁移——G 跨 M 恢复时 TSan 的线程视图保持一致（不注解则 TSan 运行时自毁）。
// - 栈保护约束：跨 yield 存活的 G 栈帧（本函数 + G 代码）在让出线程创建、可能在另一线程返回，而栈保护 canary 每线程一份
//   （TLS）⇒ 这类帧不得带 canary：本文件由 Makefile 以 -fno-stack-protector 编译；G 代码侧约束见 gswitch.h。
//   M 侧帧（sched_switchto / swapcontext 拦截器）在同一线程创建并返回，不受影响。
// - 唤醒：重入队成功后 sched_wake_one（关停排空中不唤醒：全体 M 都醒着在排空）。
//
// 内存配对义务：本文件无分配；DEAD 的栈/结构归还经 g_dead_finish（切入方栈上）；sched_switchto 的切入失败分支
//   （swapcontext 返回 -1：G 从未执行）同样置 G_DEAD 后走 g_dead_finish，无泄漏。ASan 注解：每次 switch_away 恰对应
//   一次 switch_in。
//
// 错误传播路径（纯返回码）
// - sched_switchto：SCHED_OK（G 已让出并重入队，或 DEAD 收尾成功）/ SCHED_ERR_INVAL / SCHED_ERR_SYS（切入失败或 DEAD
//   收尾 munmap 失败；两者均已完成回收）。DEAD 收尾的其它错误码原样透传 g_dead_finish。
// - sched_g_yield：SCHED_OK（已让出并被恢复）/ SCHED_ERR_STATE（不在 RUNNING 的 G 内）/ SCHED_ERR_SYS（回切失败，G 继续
//   执行）。重入队失败（两级队列持续满）不是错误：切入方直接恢复该 G（yield 只是提示，不丢不阻塞）。

/* clock_nanosleep（backoff.h）为 POSIX.1-2001 扩展，-std=c11 严格模式默认不暴露：须在首个系统头之前开启（沿用 p.c 最小面）。 */
#define _DEFAULT_SOURCE

#include <stdatomic.h>
#include <stddef.h>
#include <ucontext.h>

#include "backoff.h"
#include "config.h"
#include "fiber_asan.h"
#include "fiber_tsan.h"
#include "g.h"
#include "globalq.h"
#include "gswitch.h"
#include "m.h"
#include "p.h"

/* 全局队列兜底：按需 init（CAS 幂等；已 init 的 SCHED_ERR_STATE 视为就绪，与 sched.c 同构）。 */
static int globalq_push_ready(sched_g_t *g)
{
    int rc = sched_globalq_init();

    if (rc != SCHED_OK && rc != SCHED_ERR_STATE) {
        return rc;
    }
    return sched_globalq_push(g);
}

/*
 * 让出重入队（切入方栈上、G 已切出后调用；调用方独占 g）：g 置回 G_RUNNABLE，本 P 队尾 → 全局队列 → 有界休眠退避重试
 * （SCHED_SPAWN_BACKOFF_* 预算），成功后按需唤醒一个 parked M。
 * 返回 1 = 已入队；0 = 未入队（退避耗尽仍满，或 runq_push 非 FULL 的错误码——理论不可达）——调用方直接恢复该 G，不丢。
 */
static int requeue_yielded(sched_m_t *m, sched_g_t *g)
{
    int queued = 0;

    g->state = G_RUNNABLE; /* 入队前置位：随 runq tail / globalq seq 的 release 一并发布 */
    for (unsigned k = 0u; k < SCHED_SPAWN_BACKOFF_TRIES && !queued; k++) {
        int rc = runq_push(&m->p->runq, g);

        if (rc == SCHED_OK) {
            queued = 1;
        } else if (rc == SCHED_ERR_FULL) {
            rc = globalq_push_ready(g);
            if (rc != SCHED_OK && rc != SCHED_ERR_FULL) {
                return 0;
            }
            queued = (rc == SCHED_OK);
        } else {
            return 0; /* INVAL 等非 FULL 错误：队列参数异常，交调用方直接恢复 */
        }
        if (!queued) {
            sched_backoff_sleep(sched_backoff_ns(k, SCHED_SPAWN_BACKOFF_MIN_NS, SCHED_SPAWN_BACKOFF_MAX_NS));
        }
    }
    if (queued && sched_m_shutdown_requested() == 0) {
        (void)sched_wake_one(); /* 就绪：认领一个 parked M（无则 0；醒着的 M 会取走） */
    }
    return queued;
}

int sched_switchto(sched_m_t *m, sched_g_t *g)
{
    ucontext_t back;
    void *volatile fake_save = NULL;
    void *const caller_fiber = fiber_tsan_current(); /* TSan：切入方 fiber 句柄（本函数栈上、切换前取得） */

    if (m == NULL || m->p == NULL || g == NULL || !g_in_table(g) || g->state != G_RUNNABLE) {
        return SCHED_ERR_INVAL;
    }
    for (;;) {
        /* (a) 切入契约：回切目标与当前 G 先于 swapcontext 写入（trampoline 同线程稍后读取）。 */
        g->ret_ctx = &back;
        m->cur_g = g;
        g->state = G_RUNNING; /* 独占期普通写：本 M 独占该 G */
        /* (b) 切出 M 栈：声明即将切入的 G 栈区间（usable 区，不含 guard），保存本线程 fake stack。 */
        fiber_asan_switch_away((void **)&fake_save, g->stack_base, g->stack_size);
        if (swapcontext(&back, &g->ucp) == -1) {
            /* 切入失败（理论不可达）：补完注解；G 从未执行，按 DEAD 收尾归还栈与结构。 */
            fiber_asan_switch_in(fake_save, NULL, NULL);
            m->cur_g = NULL;
            g->state = G_DEAD;
            (void)g_dead_finish(m->p, g);
            return SCHED_ERR_SYS;
        }
        /* 已切回 M 栈：trampoline（DEAD）或 sched_g_yield（YIELDING）已先于本次 swapcontext 返回写好 state。 */
        fiber_tsan_switch_to(caller_fiber); /* TSan：先切回切入方 fiber，再访问 G / M 数据 */
        fiber_asan_switch_in(fake_save, NULL, NULL);
        m->cur_g = NULL;
        if (g->state == G_DEAD) {
            return g_dead_finish(m->p, g); /* (c) 切入方栈上收尾：归还栈、post done 或回收结构 */
        }
        if (!requeue_yielded(m, g)) {
            continue; /* 未能入队：直接恢复该 G（yield 退化为空操作，不丢） */
        }
        return SCHED_OK;
    }
}

int sched_g_yield(void)
{
    void *volatile fake_save = NULL;
    sched_m_t *m = sched_current_m();
    sched_g_t *volatile g = (m != NULL) ? m->cur_g : NULL;
    const void *ret_bottom = NULL;
    size_t ret_size = 0u;

    if (g == NULL || g->state != G_RUNNING || g->ret_ctx == NULL) {
        return SCHED_ERR_STATE; /* 不在 G 内（或切入契约未满足） */
    }
    g->state = G_YIELDING; /* 切出方契约：切入方回切后据此重新入队；恢复方（sched_switchto）置回 G_RUNNING */
    /*
     * 保存点：getcontext 语义上可两次返回——(1) 让出前：继续往下 setcontext 切回切入方栈；(2) 被某 M 恢复后
     * （其 sched_switchto 经 swapcontext(&back, &g->ucp) 跳回此处）：state 已被恢复方置回 G_RUNNING。以 state 区分两次返回。
     * 回切不用 swapcontext：ASan 的 swapcontext 拦截器栈帧带每线程栈保护 canary（Ubuntu libasan 亦然），G 在 M1 让出、
     * 被 M2 恢复时该校验必败（"stack smashing detected"）；getcontext/setcontext 不被拦截且 setcontext 不返回
     * （与 trampoline 的死亡回切同构）。跨 yield 存活的只有本函数与 G 代码自己的栈帧——本文件按 Makefile 关闭栈保护，
     * G 代码的约束见 gswitch.h。
     */
    if (getcontext(&g->ucp) == -1) {
        g->state = G_RUNNING;
        return SCHED_ERR_SYS;
    }
    if (g->state == G_YIELDING) {
        /* 第一次返回（让出前）：切出到切入方栈——保存本 G 的 fake stack；目标区间 = 上次切入时记下的切入方栈。 */
        fiber_asan_switch_away((void **)&fake_save, g->ret_bottom, g->ret_size);
        if (setcontext(g->ret_ctx) == -1) {
            /* 回切失败（理论不可达）：补完注解、回到 RUNNING 继续执行——本 G 没有让出，调用方得 ERR_SYS。 */
            fiber_asan_switch_in(fake_save, NULL, NULL);
            g->state = G_RUNNING;
            return SCHED_ERR_SYS;
        }
        return SCHED_ERR_SYS; /* 不可达：setcontext 成功则不返回 */
    }
    /* 第二次返回：已被某 M 恢复（可能换了线程）。先切回本 G 的 TSan fiber（只读过 state 一次），再刷新切入方栈区间
     * （可能已换 M）供下次 yield/死亡回切的 ASan 注解使用。 */
    fiber_tsan_switch_to(g->fiber);
    fiber_asan_switch_in(fake_save, &ret_bottom, &ret_size);
    g->ret_bottom = ret_bottom;
    g->ret_size = ret_size;
    return SCHED_OK;
}
