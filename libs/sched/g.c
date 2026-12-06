// SAFETY: G 生命周期不变式——libs/sched/g.c，R3-2/T3，ADR-012 模块级信任边界声明。
//
// 并发契约（谁写谁读、什么序）：
// - G 表：静态 sched_g_t[SCHED_MAX_G]，零初始化即 G_FREE（state=0、free_link=0）。分配 g_alloc：
//   先弹回收栈（Treiber：free_head 为 _Atomic uint64_t = {idx 低 32 位, tag 高 32 位}，idx == SCHED_MAX_G 为空哨兵），
//   栈空再 bump 游标 fetch_add（从未分配区，先 load 预检以免越界后无限累加）；皆尽 → NULL（调用方得 SCHED_ERR_FULL）。
//   push：写 g->free_link = head（relaxed 原子）→ CAS free_head {idx,tag} → {new_idx, tag+1}（release）。
//   pop ：acquire 读 head → relaxed 读栈顶节点 free_link → CAS free_head → {next_idx, tag+1}（acq_rel）；败者用回填值重读。
//   tag 每次成功 CAS 加一 ⇒ 同一 idx 再次成为栈顶时 tag 必不同，ABA 需同一 head 上 2^32 次修改，视为不可达。
//   CAS 失败重读不是自旋：每次落败必有他人推进了 free_head，重读次数有界于并发度。free_link/free_cnt 为原子访问，零数据竞争。
// - 结构所有权（独占期 → 入队发布 → 消费独占）：g_new 成功到入队前归调用方独占（普通写 entry/ctx/joinable/state）；
//   入队（runq_push release / globalq seq release）发布；消费者 pop acquire 后独占。
// - state：RUNNING→DEAD 在 trampoline 写（普通写，G 栈上）；g_dead_finish 在切入方栈上读 G_DEAD（同线程、switch 返回之后，
//   无并发）；joiner 经 done 信号量（sem_post → sem_wait 的 happens-before）读到 G_DEAD。
//   g_free 先置 G_FREE 再 push 自由表（release），下任持有者 pop（acquire）后 g_new 全量重填业务字段。
//   g_recycle 入口守卫：state == G_FREE 即拒绝（SCHED_ERR_STATE）——每个 G 生命周期恰一次回收，重复 recycle 会 live 下溢
//   + 自由表重复节点（⇒ 栈二次归还）；g_dead_finish 同样只接受 G_DEAD。g_free 的全部调用点（g_recycle / g_dead_finish）
//   均经状态守卫，自身不再检查。
// - 栈：p != NULL 走 P 栈池（p_stack_get/p_stack_put，P 私有——调用线程必须是该 P 的持有者）；NULL 直接映射/归还。
//   两条路径的 mmap/munmap 都经 gstack.c（R3-2/T5：guard 页 + 配对计数），本文件不直接触碰 mmap。
//   栈归还在 g_dead_finish（切入方栈上）执行，G 自己的栈在 trampoline 返回前始终完整——归还即可能 munmap，
//   绝不可在其上执行释放（对齐 Go：goexit 先 mcall 切回 g0 再 free 栈）。
// - trampoline 读 G：切入方（T5 switchto / 测试泵）在 swapcontext 前写 g->ret_ctx 与 sched_current_m()->cur_g，
//   同线程内先行发生于 trampoline 的读取（无跨线程访问）。glibc 在 makecontext 时快照 uc_link，故回切不走 uc_link。
// - TSan fiber 注解（fiber_tsan.h）：fiber 惰性创建——trampoline 首次进入且 g->fiber == NULL 时 fiber_tsan_create，
//   紧接着 fiber_tsan_switch_to(g->fiber)（本函数 no_sanitize_thread：其帧不进切入方线程的影子栈，否则每个 G 都在
//   M 的影子栈上留下一条永不弹出的 entry）；回切与恢复侧注解在 gswitch.c。为什么不放在 g_new：TSan 把每个 fiber 当
//   一个线程（ThreadState，线程表上限 8128 < SCHED_MAX_G = 8192），从未运行过的 G 不该占槽——否则"G 表耗尽"用例在
//   TSan 下直接触发 TSan 自身的 "Thread limit exceeded"（实测 rc=66）。放在 trampoline 而非切入方：任何切入点
//   （sched_switchto / 测试泵）都必然经过 trampoline，切入方无需承担创建义务。
//
// 内存配对义务
// - 栈：p_stack_get ↔ p_stack_put（池满时其内部 munmap）；mmap ↔ munmap。g_new 任一步失败回滚已取得的栈；
//   归还后 stack_base = NULL，重复回收幂等。
// - sem：每个 g_new 成功的结构恰一次 sem_init，恰一次 sem_destroy（g_free）。
// - TSan fiber（fiber_tsan.h）：每个"运行过"的 G 恰一次有效 fiber_tsan_create（trampoline 首次进入；非 TSan 构建返回
//   NULL，每次进入都只是判空跳过），恰一次 fiber_tsan_destroy（g_free，在切入方 M 栈 / spawn 失败路径上——绝不在该
//   fiber 自己的栈上；从未运行过的 G 句柄为 NULL，销毁为空操作）。
// - 零动态内存：G 表为静态存储，无 malloc/free。
//
// 错误传播路径（纯返回码）
// - g_new：SCHED_OK / SCHED_ERR_INVAL / SCHED_ERR_FULL（表耗尽）/ SCHED_ERR_SYS（栈、sem_init、getcontext 失败，零残留）。
// - g_dead_finish：SCHED_OK / SCHED_ERR_INVAL / SCHED_ERR_STATE（非 DEAD）/ SCHED_ERR_SYS（munmap 失败，回收仍完成）。
// - g_recycle：SCHED_OK / SCHED_ERR_INVAL / SCHED_ERR_STATE（结构已回收——每个 G 生命周期恰一次，重复即错误）/
//   SCHED_ERR_SYS（munmap 失败，回收仍完成）。g_in_table：1 合法 / 0 非法。
// - g_sweep_dead（关停孤儿清扫，R3-2 泄漏审计 med-1）：返回回收的 DEAD 孤儿数；任一回收失败经 *rc 上报 SCHED_ERR_SYS
//   （清扫不中断）。调用前提：G 表静默（全部 M 已 join，无并发 spawn/join）。
// - g_live_count / g_free_count：relaxed 观测快照。

#include "config.h"
#include "fiber_asan.h"
#include "fiber_tsan.h"
#include "g.h"
#include "gstack.h"
#include "m.h"
#include "p.h"

/* 自由表栈顶编码：低 32 位 idx、高 32 位 tag；idx == SCHED_MAX_G 为空哨兵（永不与合法 idx 相等）。 */
#define G_FREE_IDX(h) ((unsigned)((h) & 0xffffffffu))
#define G_FREE_TAG(h) ((uint64_t)((h) >> 32))
#define G_FREE_MAKE(idx, tag) (((uint64_t)(idx)) | ((uint64_t)(tag) << 32))
#define G_FREE_EMPTY ((uint64_t)SCHED_MAX_G)

/*
 * 进程级 G 表单例：文件作用域 static，全文件唯一全局可变状态，仅经本文件函数访问（对齐 m.c / globalq.c）。
 * 零初始化即合法：所有结构 state = G_FREE；free_head = 空哨兵；bump = 0。
 */
static struct {
    sched_g_t gs[SCHED_MAX_G];
    _Atomic uint64_t free_head; /* 回收栈顶 {tag, idx} */
    _Atomic unsigned bump;      /* 从未分配区游标：单调递增，≥ SCHED_MAX_G 即耗尽 */
    _Atomic unsigned live;      /* 观测：已分配未回收数 */
    _Atomic unsigned free_cnt;  /* 观测：回收栈长度（push +1 / pop -1，relaxed） */
} g_tab = {
    .free_head = G_FREE_EMPTY,
};

_Static_assert(ATOMIC_LLONG_LOCK_FREE == 2, "G free-list head must be always lock-free");

/* —— 自由表（Treiber 栈，tag-CAS 防 ABA） —— */

static sched_g_t *g_pop_free(void)
{
    uint64_t head = atomic_load_explicit(&g_tab.free_head, memory_order_acquire);
    for (;;) {
        sched_g_t *g;
        uint64_t link;
        if (G_FREE_IDX(head) == SCHED_MAX_G) {
            return NULL; /* 空 */
        }
        g = &g_tab.gs[G_FREE_IDX(head)];
        link = atomic_load_explicit(&g->free_link, memory_order_relaxed);
        if (atomic_compare_exchange_strong_explicit(&g_tab.free_head, &head,
                                                     G_FREE_MAKE(G_FREE_IDX(link), G_FREE_TAG(head) + 1u),
                                                     memory_order_acq_rel, memory_order_acquire)) {
            atomic_fetch_sub_explicit(&g_tab.free_cnt, 1u, memory_order_relaxed);
            return g; /* 胜者独占该结构 */
        }
        /* 落败：head 已回填为最新栈顶（acquire），重读 */
    }
}

static void g_push_free(sched_g_t *g)
{
    const unsigned idx = (unsigned)(g - g_tab.gs);
    uint64_t head = atomic_load_explicit(&g_tab.free_head, memory_order_relaxed);

    do {
        atomic_store_explicit(&g->free_link, head, memory_order_relaxed);
    } while (!atomic_compare_exchange_strong_explicit(&g_tab.free_head, &head,
                                                      G_FREE_MAKE(idx, G_FREE_TAG(head) + 1u),
                                                      memory_order_release, memory_order_relaxed));
    atomic_fetch_add_explicit(&g_tab.free_cnt, 1u, memory_order_relaxed);
}

static sched_g_t *g_alloc(void)
{
    unsigned idx;
    sched_g_t *g = g_pop_free();

    if (g != NULL) {
        return g;
    }
    /* 预检 + fetch_add：越界只发生在并发竞争的少数几次，游标不会无限累加回绕。 */
    if (atomic_load_explicit(&g_tab.bump, memory_order_relaxed) >= SCHED_MAX_G) {
        return NULL;
    }
    idx = atomic_fetch_add_explicit(&g_tab.bump, 1u, memory_order_relaxed);
    if (idx >= SCHED_MAX_G) {
        return NULL; /* 表耗尽 */
    }
    return &g_tab.gs[idx];
}

/* —— 栈（与 p.c 栈池配对：p == NULL 时与 p_stack_get 的非池路径同构，映射层见 gstack.c） —— */

static void *g_stack_mmap(void)
{
    return gstack_map(); /* 可用区低地址（guard 之上）；失败 NULL */
}

/* 栈归还：p 池（池满由 p_stack_put 归还内核）或直接归还内核。幂等：已归还（NULL）直接 OK。 */
static int g_release_stack(sched_p_t *p, sched_g_t *g)
{
    void *stack = g->stack_base;

    if (stack == NULL) {
        return SCHED_OK;
    }
    g->stack_base = NULL;
    if (p != NULL) {
        return p_stack_put(p, stack);
    }
    return gstack_unmap(stack);
}

/* 结构归还自由表：sem_destroy 配对 → 清业务字段 → 置 G_FREE → push（release 发布）。栈不在此处理。 */
static void g_free(sched_g_t *g)
{
    (void)sem_destroy(&g->done);
    fiber_tsan_destroy(g->fiber); /* TSan fiber 句柄归还：此刻不在该 fiber 的栈上（切入方栈 / 失败回滚路径） */
    g->fiber = NULL;
    g->entry = NULL;
    g->ctx = NULL;
    g->next = NULL;
    g->ret_ctx = NULL;
    g->ret_bottom = NULL;
    g->ret_size = 0u;
    g->joinable = 0u;
    g->stack_size = 0u;
    g->state = G_FREE;
    atomic_fetch_sub_explicit(&g_tab.live, 1u, memory_order_relaxed);
    g_push_free(g);
}

int g_in_table(const sched_g_t *g)
{
    uintptr_t off;

    if (g == NULL) {
        return 0;
    }
    off = (uintptr_t)g - (uintptr_t)g_tab.gs;
    return off < (uintptr_t)(SCHED_MAX_G * sizeof(sched_g_t)) && off % sizeof(sched_g_t) == 0u;
}

unsigned g_live_count(void)
{
    return atomic_load_explicit(&g_tab.live, memory_order_relaxed);
}

unsigned g_free_count(void)
{
    return atomic_load_explicit(&g_tab.free_cnt, memory_order_relaxed);
}

/* —— 生命周期 —— */

static void g_trampoline(void) __attribute__((noreturn));

int g_new(sched_p_t *p, sched_g_entry entry, void *ctx, sched_g_t **out)
{
    /* getcontext 语义上"可两次返回"，GCC 据此警告跨调用的局部变量可能被 clobber；本函数从不 setcontext
     * 回到该捕获点（makecontext 立即覆写），实际无风险——按 setjmp 惯例标 volatile 以明示并消除误报。 */
    void *volatile stack;
    sched_g_t *volatile g;

    if (entry == NULL || out == NULL) {
        return SCHED_ERR_INVAL;
    }
    g = g_alloc();
    if (g == NULL) {
        return SCHED_ERR_FULL; /* 表耗尽：退避归调用方（本层不休眠） */
    }
    stack = (p != NULL) ? p_stack_get(p) : g_stack_mmap();
    if (stack == NULL) {
        g_push_free(g);
        return SCHED_ERR_SYS;
    }
    /* 栈先登记：此后任一失败统一回滚（g_release_stack 幂等，按 stack_base 归还）。 */
    g->stack_base = stack;
    g->stack_size = SCHED_G_STACK_SIZE;
    if (sem_init(&g->done, 0, 0) != 0) {
        (void)g_release_stack(p, g);
        g_push_free(g);
        return SCHED_ERR_SYS;
    }
    /* ucontext 初始化三步：getcontext 填信号掩码/寄存器底板 → 设 uc_stack → makecontext 挂 trampoline（0 变参）。
     * entry/ctx 不经 makecontext 变参：其变参按 int 传递、无法可移植承载指针；改由切入方写 cur_g，trampoline 取回。
     * uc_link 恒 NULL（glibc 在 makecontext 时快照它，切入方的上下文此刻未知）；回切经 g->ret_ctx。 */
    if (getcontext(&g->ucp) == -1) {
        goto fail;
    }
    g->ucp.uc_stack.ss_sp = stack;
    g->ucp.uc_stack.ss_size = SCHED_G_STACK_SIZE;
    g->ucp.uc_link = NULL;
    makecontext(&g->ucp, g_trampoline, 0);
    g->fiber = NULL; /* TSan fiber 惰性创建：首次切入（trampoline）时才建——从未运行的 G 不占 TSan 线程表槽，g_free 销毁 */

    g->entry = entry;
    g->ctx = ctx;
    g->next = NULL;
    g->ret_ctx = NULL;
    g->ret_bottom = NULL; /* 回收复用的结构：T5 fiber 注解字段一并重填 */
    g->ret_size = 0u;
    g->joinable = 0u;
    g->state = G_IDLE;
    atomic_fetch_add_explicit(&g_tab.live, 1u, memory_order_relaxed);
    *out = g;
    return SCHED_OK;

fail:
    (void)sem_destroy(&g->done);
    (void)g_release_stack(p, g);
    g_push_free(g);
    return SCHED_ERR_SYS;
}

int g_dead_finish(sched_p_t *p, sched_g_t *g)
{
    int rc;

    if (!g_in_table(g)) {
        return SCHED_ERR_INVAL;
    }
    if (g->state != G_DEAD) {
        return SCHED_ERR_STATE;
    }
    rc = g_release_stack(p, g);
    if (g->joinable != 0u) {
        (void)sem_post(&g->done); /* 结构由 sched_join 消耗句柄时归还 */
        return rc;
    }
    g_free(g); /* detached：结构立即归自由表 */
    return rc;
}

int g_recycle(sched_p_t *p, sched_g_t *g)
{
    int rc;

    if (!g_in_table(g)) {
        return SCHED_ERR_INVAL;
    }
    if (g->state == G_FREE) {
        /* 状态守卫（med-2）：每个 G 生命周期恰一次回收。已回收 / 从未分配的结构直接拒绝——
         * 不碰 live 计数（否则下溢）、不重复 push 自由表（否则重复节点 ⇒ 同一栈二次归还）。 */
        return SCHED_ERR_STATE;
    }
    rc = g_release_stack(p, g);
    g_free(g);
    return rc;
}

unsigned g_sweep_dead(int *rc)
{
    unsigned swept = 0u;

    if (rc != NULL) {
        *rc = SCHED_OK;
    }
    /* G 表此刻静默（全部 M 已 join、无并发 spawn/join）：state 普通读无竞争；只回收 DEAD 孤儿，其余状态留给尾检上报。 */
    for (unsigned i = 0u; i < SCHED_MAX_G; i++) {
        sched_g_t *g = &g_tab.gs[i];

        if (g->state != G_DEAD) {
            continue;
        }
        if (g_recycle(NULL, g) != SCHED_OK && rc != NULL && *rc == SCHED_OK) {
            *rc = SCHED_ERR_SYS; /* munmap 失败：记录不中断，继续清扫其余孤儿 */
        }
        swept++;
    }
    return swept;
}

/*
 * G 入口引导（makecontext 挂载，0 变参；在 G 自己的栈上运行）。
 * 1. 完成切入（ASan fiber 注解：新 fiber 首次进入；TSan fiber 惰性创建 + 切入注解），并记下切入方栈区间供回切注解用——区间写入
 *    g->ret_bottom/ret_size（R3-2/T5）：yield 的回切与这里的死亡回切都要用它声明"切回 M 栈"。
 * 2. 从当前 M 的 cur_g 取 G，调 entry(ctx)。entry 内可经 sched_g_yield() 让出（gswitch.c）任意次。
 * 3. entry 返回 → G_DEAD。本函数绝不释放 G 自己的栈（归还即可能 munmap）；释放由切入方在回切后 g_dead_finish 完成。
 * 4. 回切：ASan 注解（本 fiber 将亡，不保存 fake stack；区间 = 最近一次恢复时记下的切入方栈）→ setcontext(g->ret_ctx)
 *    （entry 返回后才读取——yield 可换 M），不返回。
 * 契约：切入方必须先设 sched_current_m()->cur_g = g 与 g->ret_ctx。违反（或 setcontext 回切失败）属不可能路径：
 *   以 __builtin_trap() 立即终止进程（SIGILL，响亮失败）。此前为 pthread_exit——M 线程静默消失，G 永不 DEAD、
 *   栈与结构泄漏，sched_shutdown 的 join/排空永远等不到（R3-2 泄漏审计 low-5）。用编译器内建而非 abort()：
 *   <stdlib.h> 不在 check-sched-deps 白名单，白名单外零依赖纪律不破。
 */
static void g_trampoline(void) __attribute__((no_sanitize_thread));

static void g_trampoline(void)
{
    const void *ret_bottom = NULL;
    size_t ret_size = 0u;
    ucontext_t *ret_ctx;
    sched_m_t *m;
    sched_g_t *g;

    fiber_asan_switch_in(NULL, &ret_bottom, &ret_size);
    m = sched_current_m();
    g = (m != NULL) ? m->cur_g : NULL;
    if (g == NULL || g->ret_ctx == NULL) {
        __builtin_trap(); /* 不可能路径：切入方契约违反——响亮终止，不静默泄漏线程 */
    }
    if (g->fiber == NULL) {
        /* 首次切入：此刻 TLS cur_thread 仍是切入方（M）的 fiber，__tsan_create_fiber 内部临时切到新 fiber 再切回——
         * 进入/返回落在同一 fiber 状态，影子栈配对不破。写在 G 自己的栈上：此刻 G 归本 M 独占（切入方阻塞在 swapcontext），
         * 之后 g_free（切入方栈）与 sched_g_yield（本栈）读取，均为同线程先写后读。 */
        g->fiber = fiber_tsan_create();
    }
    fiber_tsan_switch_to(g->fiber); /* TSan：已在本 G 的栈上，先切到本 fiber 再触碰 G 数据（非 TSan 构建：句柄 NULL，跳过） */
    g->ret_bottom = ret_bottom; /* 非 ASan 构建下为 NULL/0（注解函数判空跳过） */
    g->ret_size = ret_size;
    g->entry(g->ctx);    /* entry 内可经 sched_g_yield 让出任意次：每次恢复 ret_ctx/ret_bottom 已被恢复方重写（可能换了 M） */
    g->state = G_DEAD;    /* 切入方回切后据此调用 g_dead_finish */
    fiber_asan_switch_away(NULL, g->ret_bottom, g->ret_size);
    /* 回切目标必须在 entry 返回之后再取：若在调用前缓存，yield 跨 M 恢复后会 setcontext 进旧 M 已消亡的栈帧。
     * 此刻结构仍归本 G 独占（切入方正阻塞在 swapcontext 里等我们回切，不可能先行回收）。 */
    ret_ctx = g->ret_ctx;
    (void)setcontext(ret_ctx); /* 成功则不返回；失败（不可能）落到 trap */
    __builtin_trap();
}
