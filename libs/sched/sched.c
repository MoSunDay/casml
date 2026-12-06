// SAFETY: 对外 spawn/join API 不变式——libs/sched/sched.c，R3-2/T3，ADR-012 模块级信任边界声明。
//
// 并发契约（谁写谁读、什么序）：
// - sched_spawn：g_new 在调用方独占期内填 entry/ctx/joinable/state=G_RUNNABLE（普通写），入队发布
//   （runq_push release 存 tail / globalq seq release），消费者 acquire 取得；入队后调用方不再触碰 G 字段。
//   本地 runq 仅当 sched_current_m() 非 NULL 时使用（该 M 即其 P 的唯一生产者，符合 p.c 生产者契约）；
//   否则直入全局队列。入队成功后 sched_wake_one()（T2 原语：认领一个 parked M）。
// - 退避：G 表满 / 两级队列皆满 → clock_nanosleep 有界递增休眠（阻塞，非忙等），总尝试 SCHED_SPAWN_BACKOFF_TRIES；
//   每次失败保留已分配的 G（不反复 mmap/munmap），耗尽后 g_recycle 回收并返回 SCHED_ERR_FULL。
// - sched_join：sem_wait(done) 阻塞；trampoline 置 G_DEAD 后由切入方 g_dead_finish sem_post，
//   sem_wait 返回 ⇒ post 之前的状态写（G_DEAD、栈已归还）对 joiner 可见（信号量 happens-before）。
//   返回后 g_recycle 回收结构（句柄消耗）。g->state / joinable 的预检只对"静默的陈旧句柄"有意义
//   （结构已被回收 → G_FREE），并发复用中的句柄属调用方 use-after-free，尽力检出不保证。
// - 全局队列按需 init：sched_globalq_init 自身 CAS 幂等，重复 init 返回 SCHED_ERR_STATE 视为已就绪。
//
// 内存配对义务
// - 本文件无 mmap/sem 分配；g_new 取得的 G 在入队失败路径经 g_recycle 归还（栈 → 池/munmap，sem_destroy），
//   入队成功后所有权移交调度器（DEAD 回收）或 join（句柄消耗）。
//
// 错误传播路径（纯返回码）
// - sched_spawn：SCHED_OK / INVAL / STATE（未启动、全局队列 init 失败）/ FULL（退避耗尽）/ SYS（透传 g_new）。
// - sched_join：SCHED_OK / INVAL / STATE / SYS（g_recycle 的 munmap 失败）。

/* clock_nanosleep 为 POSIX.1-2001 扩展，-std=c11 严格模式默认不暴露：须在首个系统头之前开启（沿用 p.c 最小面）。 */
#define _DEFAULT_SOURCE

#include <errno.h>
#include <time.h>

#include "config.h"
#include "g.h"
#include "globalq.h"
#include "m.h"
#include "p.h"
#include "sched.h"

/* 第 k 次失败后的休眠时长：MIN_NS << k，单次封顶 MAX_NS。 */
static unsigned backoff_ns(unsigned k)
{
    unsigned ns = SCHED_SPAWN_BACKOFF_MIN_NS;

    while (k > 0u && ns < SCHED_SPAWN_BACKOFF_MAX_NS) {
        ns <<= 1;
        k--;
    }
    return ns > SCHED_SPAWN_BACKOFF_MAX_NS ? SCHED_SPAWN_BACKOFF_MAX_NS : ns;
}

/* 阻塞休眠 ns 纳秒（零忙等）：EINTR 后以 remain 续睡，睡满才返回。 */
static void backoff_sleep(unsigned k)
{
    struct timespec req = {0, 0};

    req.tv_nsec = (long)backoff_ns(k);
    while (clock_nanosleep(CLOCK_MONOTONIC, 0, &req, &req) == EINTR) {
    }
}

/* 全局队列兜底：按需 init（CAS 幂等）；已 init 的 SCHED_ERR_STATE 视为就绪。 */
static int globalq_ready(void)
{
    int rc = sched_globalq_init();

    return (rc == SCHED_OK || rc == SCHED_ERR_STATE) ? SCHED_OK : rc;
}

/*
 * 把已填好的 G 入队：有当前 M（即有 P）先本地 runq，满则全局队列。
 * 返回 SCHED_OK / SCHED_ERR_FULL（两级皆满，调用方退避）/ 其余错误码透传。
 */
static int enqueue_g(sched_g_t *g, sched_m_t *m)
{
    int rc = SCHED_ERR_FULL;

    if (m != NULL) {
        rc = runq_push(&m->p->runq, g);
        if (rc != SCHED_ERR_FULL) {
            return rc;
        }
    }
    rc = globalq_ready();
    if (rc != SCHED_OK) {
        return rc;
    }
    return sched_globalq_push(g);
}

int sched_spawn(sched_g_entry entry, void *ctx, sched_g_t **out)
{
    sched_m_t *m;
    sched_g_t *g = NULL;
    unsigned attempt;

    if (entry == NULL) {
        return SCHED_ERR_INVAL;
    }
    if (out != NULL) {
        *out = NULL;
    }
    if (sched_m_count() == 0u) {
        return SCHED_ERR_STATE; /* sched_start 未启动（或已关停） */
    }
    m = sched_current_m();

    for (attempt = 0u; attempt < SCHED_SPAWN_BACKOFF_TRIES; attempt++) {
        if (attempt > 0u) {
            backoff_sleep(attempt - 1u); /* 有界休眠退避：递增、封顶、禁忙等 */
        }
        if (g == NULL) {
            const int rc = g_new((m != NULL) ? m->p : NULL, entry, ctx, &g);
            if (rc == SCHED_ERR_FULL) {
                continue; /* G 表满：退避后再试 */
            }
            if (rc != SCHED_OK) {
                return rc;
            }
            if (out != NULL) {
                g->joinable = 1u;
            }
            g->state = G_RUNNABLE; /* 入队前置位：随 runq/seq 的 release 一并发布 */
        }
        {
            const int rc = enqueue_g(g, m);
            if (rc == SCHED_OK) {
                if (out != NULL) {
                    *out = g;
                }
                (void)sched_wake_one(); /* G 就绪：认领一个 parked M（无 parked 则 0，不丢） */
                return SCHED_OK;
            }
            if (rc != SCHED_ERR_FULL) {
                (void)g_recycle((m != NULL) ? m->p : NULL, g);
                return rc;
            }
            /* 两级皆满：保留 G，退避后重试 */
        }
    }
    if (g != NULL) {
        (void)g_recycle((m != NULL) ? m->p : NULL, g); /* 两级队列持续满：回收本次 G */
    }
    return SCHED_ERR_FULL; /* 退避耗尽（G 表满或两级队列皆满） */
}

int sched_join(sched_g_t *g)
{
    if (!g_in_table(g)) {
        return SCHED_ERR_INVAL;
    }
    if (g->state == G_FREE || g->state == G_IDLE || g->joinable == 0u) {
        return SCHED_ERR_STATE; /* 句柄已消耗 / 尚未入队 / detached（done 永不 post） */
    }
    while (sem_wait(&g->done) != 0 && errno == EINTR) {
    }
    /* 阻塞等待 DEAD：sem_wait 返回 ⇒ 切入方已 g_dead_finish（栈已归还、本句柄的 done 已 post）。 */
    return g_recycle(NULL, g); /* 消耗句柄：栈已归还（幂等跳过）→ sem_destroy → 结构归自由表 */
}
