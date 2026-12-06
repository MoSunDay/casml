#ifndef CASML_SCHED_G_H
#define CASML_SCHED_G_H

#include <semaphore.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <ucontext.h>

#include "config.h"

/* P 前置声明：p.h 包含本头，故不能反向包含；此处只用到 P 的指针（栈池归属）。 */
typedef struct sched_p sched_p_t;

/*
 * G（goroutine 式用户轻量进程）结构体与生命周期（R3-1/T3 草案 → R3-2/T3 落地 g_new/g_recycle）。
 * B3 才接入调度循环（T4）；B5 才有栈上挂起/恢复（yield）。B6 ADR 定稿前内部 API 可变。
 */

typedef enum sched_g_state {
    G_FREE = 0,   /* 零值：结构在进程级自由表（或尚未分配）——句柄已消耗 / 从未存在，join / recycle 一律拒绝 */
    G_IDLE,       /* 已 g_new，未入队（结构归调用方独占） */
    G_RUNNABLE,   /* 已挂到某 P 的 runq / runnext 或全局队列 */
    G_RUNNING,    /* 被某 M 持有执行中 */
    G_YIELDING,   /* R3-2/T5：G 内 sched_g_yield 已让出——不在任何队列中，等切入方回切后把它重新入队（置回 G_RUNNABLE） */
    G_DEAD        /* entry 已返回，栈已归还池；joinable 的等待 join 消耗句柄后结构回收；未 join 的由关停孤儿清扫回收 */
} sched_g_state_t;

/* G 入口：纯函数指针 + ctx（05 §4：无闭包，ctx 期限 'static）。 */
typedef void (*sched_g_entry)(void *ctx);

typedef struct sched_g {
    sched_g_entry entry;   /* 入口纯函数 */
    void *ctx;             /* 入参（不可变约定，B7 channel 落地前仅约定） */
    void *stack_base;      /* mmap 区间低地址；NULL = 栈已归还（DEAD 之后恒 NULL） */
    size_t stack_size;     /* 栈字节数，恒等于 SCHED_G_STACK_SIZE */
    sched_g_state_t state; /* 独占期内普通读写（G 运行期间归 M，其它线程不得读）；RUNNING→DEAD 写经 done 信号量对 joiner 发布（见 g.c） */
    struct sched_g *next;  /* 调度链表指针（侵入式单链，预留 runnext/等待队列） */
    /* —— R3-2/T3 新增 —— */
    ucontext_t ucp;        /* G 的执行上下文：g_new 经 getcontext+makecontext 初始化，trampoline 挂载（0 变参） */
    ucontext_t *ret_ctx;   /* 切回目标上下文：切入方（T5 switchto / 测试泵）在 swapcontext 前设置；
                            * glibc 在 makecontext 时快照 uc_link，故不走 uc_link，trampoline 末尾 setcontext(ret_ctx) */
    sem_t done;            /* join 信号量：trampoline DEAD 路径 post 一次；sem_init/sem_destroy 与 g_new/回收严格配对 */
    unsigned joinable;     /* 1 = sched_spawn 带 out 句柄（结构由 sched_join 归还）；0 = detached（trampoline 直接归还） */
    /* —— R3-2/T5：ASan fiber 注解用的"切入方栈区间"（只在 G 自己的栈上读写：trampoline 首次进入与每次 yield 恢复时
     * 由 fiber_asan_switch_in 回填；yield/死亡回切时作 start_switch_fiber 的目标栈）。非 ASan 构建恒为 NULL/0。 —— */
    const void *ret_bottom; /* 切入方（M 栈）区间低地址 */
    size_t ret_size;        /* 切入方（M 栈）区间字节数 */
    /* —— R3-2/T4：TSan fiber 句柄（fiber_tsan.h）：惰性创建——trampoline 首次进入时建，g_free 销毁（在 M 栈上）；
     * 切换点注解见 gswitch.c / trampoline。非 TSan 构建恒 NULL；从未运行过的 G 亦为 NULL（不占 TSan 线程表槽，上限 8128）。
     * 每 G 一个（不按栈池复用）：fiber 的影子栈随 G 销毁释放，trampoline 永不返回的帧不跨 G 累积。 —— */
    void *fiber;
    _Atomic uint64_t free_link; /* 自由表链：下一节点的 {idx, tag} 编码（仅结构在自由表时有意义；原子访问杜绝竞争） */
} sched_g_t;

/* 纯函数 init：清零后填 entry/ctx，state=G_IDLE。错误经返回码。 */
static inline int g_init(sched_g_t *g, sched_g_entry entry, void *ctx)
{
    if (g == NULL || entry == NULL) {
        return SCHED_ERR_INVAL;
    }
    *g = (sched_g_t){0};
    g->entry = entry;
    g->ctx = ctx;
    g->state = G_IDLE;
    return SCHED_OK;
}

/*
 * G 生命周期（实现见 g.c）。进程级 G 表单例仅经下列函数访问（对齐 m.c / globalq.c 模式）。
 *
 * g_new：从 G 表取一结构（自由栈空则 bump 从未分配区；皆尽 → SCHED_ERR_FULL，本层不休眠），
 *   栈取自 p 的栈池（p == NULL 直接 mmap），getcontext → 设 uc_stack → makecontext(trampoline, 0)，
 *   sem_init(done)；成功 *out 为 G_IDLE 的新 G。
 *   返回：SCHED_OK / SCHED_ERR_INVAL / SCHED_ERR_FULL / SCHED_ERR_SYS（栈、sem、getcontext 失败，无残留）。
 *   并发：多线程安全；p 须为调用线程私有（P 池非原子）。
 */
int g_new(sched_p_t *p, sched_g_entry entry, void *ctx, sched_g_t **out);

/*
 * g_dead_finish：DEAD 收尾（R3-2/T3），必须在切入方自己的栈上调用（trampoline 置 G_DEAD 后 setcontext 回切，
 *   由切入方调用），绝不能在 G 自己的栈上执行——归还栈可能直接 munmap（池满）。
 *   次序：栈归还 p 池（p == NULL 则 munmap）→ joinable：post done（结构由 sched_join 消耗句柄时归还）；
 *   detached：结构立即归自由表。返回 SCHED_OK / SCHED_ERR_STATE（非 DEAD）/ SCHED_ERR_SYS（munmap 失败，回收仍完成）。
 */
int g_dead_finish(sched_p_t *p, sched_g_t *g);

/*
 * g_recycle：一次性全量回收（栈归还 p 池——p == NULL 或栈已归还则直接 munmap / 跳过 → sem_destroy → 结构归自由表）。
 *   状态守卫（R3-2 泄漏审计 med-2）：每个 G 生命周期恰调用一次。合法时机只有两种，且调用方独占该 G：
 *   (1) 已 DEAD 且 join 已拿到 done 信号量（sched_join 消耗句柄 / 关停孤儿清扫）；
 *   (2) 从未入队的 G_IDLE（g_new 成功但 spawn 入队失败的回滚）。
 *   state == G_FREE（已回收或从未分配）即 SCHED_ERR_STATE 直接返回：不碰 live 计数、不重复入自由表——
 *   否则 live 下溢 + 自由表重复节点 ⇒ 同一栈二次归还。join 返回后句柄已消耗，再 recycle 即双重回收。
 *   返回 SCHED_OK / SCHED_ERR_INVAL / SCHED_ERR_STATE（已回收）/ SCHED_ERR_SYS（munmap 失败，回收仍完成）。
 *   幂等于栈：stack_base == NULL 时不二次归还。
 */
int g_recycle(sched_p_t *p, sched_g_t *g);

/*
 * g_sweep_dead：关停孤儿清扫（R3-2 泄漏审计 med-1）——遍历 G 表，把仍处 G_DEAD 的结构（已跑完但从未 join 的 joinable G：
 *   栈已由 g_dead_finish 归还、done 已 post，只剩 done 信号量 + 表槽）经 g_recycle 归还（sem_destroy → 结构归自由表）。
 *   只触碰 G_DEAD；IDLE / RUNNABLE / RUNNING / YIELDING 原样保留——关停后仍存活即调用方契约违反或库 bug，
 *   由 sched_shutdown 尾检（g_live_count() != 0 → SCHED_ERR_STATE）上报，不在清扫中掩盖。
 *   调用前提：G 表静默——全部 M 已 join、无并发 spawn / join（sched_shutdown 在 m_reap 之后调用）。
 *   返回：回收的孤儿数；任一回收失败（munmap）经 *rc 上报 SCHED_ERR_SYS，清扫不中断。
 */
unsigned g_sweep_dead(int *rc);

/* 句柄粗校验：指针落在 G 表内且按结构体对齐（不触碰字段）。非法句柄 → 0。 */
int g_in_table(const sched_g_t *g);

/* 观测计数（relaxed 快照）：g_live_count = 已分配未回收的 G 数 ∈ [0, SCHED_MAX_G]；g_free_count = 自由表长度。 */
unsigned g_live_count(void);
unsigned g_free_count(void);

/* 对齐锁定：G 不引入超过指针的对齐需求（ucontext_t 在 x86-64 对齐为 8）。 */
_Static_assert(_Alignof(sched_g_t) == _Alignof(void *), "G alignment must be pointer-sized");

#endif /* CASML_SCHED_G_H */
