// SAFETY: libs/sched/p.c —— P 生命周期 / 无锁 runq（单生产者多消费者）/ steal_half / G 栈复用池
//（R3-1/T5 → R3-2/T1 多消费者化，ADR-012 不变式）
//
// 并发契约
//   * runq 为 grin 式单调计数环：tail 仅由该队列的唯一生产者写（本地 M；对偷取者而言是自己 dst 的唯一
//     生产者），head 由多个消费者经 CAS 推进——本地 pop 与 steal_half 共用同一条"抢 head"竞争路径。
//     push ：relaxed 读自有 tail、acquire 读 head 判满 → 原子写 slot[tail & mask]（relaxed，防败者预读竞争）→ release 存 tail+1。
//     pop  ：acquire 读 head、acquire 读 tail 判空 → acquire 预读 slot[head & mask]（原子读，胜出路径不受回绕写污染）→ CAS head→head+1（release）；
//            胜者返回预读值，败者丢弃预读值、重读重试。
//     steal：acquire 读 head、acquire 读 tail → n = len/2（len==1 取 1，见函数内取舍注释）→ 预读 n 个槽
//            → 一次 CAS head→head+n（release）；胜者返回首个、其余按序 push 进 dst；败者返回 NULL 不重试。
//   * 为什么先预读再 CAS：head 一旦推进，生产者 acquire 读到新 head 后即可复用 slot[head & mask]
//     （写 index head+CAP）；若胜者在 CAS 之后才读槽，满队场景下可能读到生产者刚写入的新 G
//     （同一 G 被执行两次、原 G 丢失）。CAS 之前 head 尚未推进 ⇒ 这批槽不可能被生产者复用，
//     而 tail 已 acquire ⇒ 槽已发布；CAS 胜出即证明预读到 CAS 之间无人推进 head，预读值有效。
//     落败方的预读值弃用（与 Go runtime runqgrab 同构）；该弃用读与胜者推进后生产者的槽复用写之间
//     无 happens-before 约束，但只是对齐指针单字普通读、值不参与任何结果，零可观测影响。
//   * CAS 重试不是忙等：pop 每次落败必有另一消费者推进了 head，重读后要么胜出要么队空返回，
//     循环次数以队列长度为上界；steal 落败直接返回，退避策略归调用方（B4 有界休眠）。零锁、零轮询。
//   * slot 的发布由 tail 上的 release/acquire 配对建立 happens-before；生产者只有在 acquire 读到
//     消费者 release（CAS）推进后的 head 时才复用该槽。
//   * runnext/id/state/pool_slots/pool_count 均为 P 私有：仅归属该 P 的 M 线程访问；
//     p_init/p_destroy 只在该 P 尚未被（或不再被）任何 M 持有时调用，故无需任何同步原语。
//   * runq_len 为第三方只读快照：先读 head 再读 tail，保证 tail - head 永不下溢；二者非同一快照时
//     至多多估，按 CAP 封顶后返回值 ∈ [0, CAP] 且仍是真实长度的上界。
//     steal_half 用它估算 dst 剩余空间：多估 len 即低估空间，n 封顶只会更保守，内部 push 恒成功。
//     steal_half 对 victim 的 len 同样按 CAP 封顶：head/tail 读之间 head 被推进会产生 > CAP 的差值。
//
// 内存配对义务（mmap/munmap 严格 1:1）
//   * p_stack_get：池非空则 LIFO 弹出复用（零分配）；池空才 mmap(SCHED_G_STACK_SIZE) 一块。
//   * p_stack_put：池未满入池顶；池满立即 munmap 归还内核，栈不会滞留在池外。
//   * p_destroy：逐个 munmap pool_slots[0..pool_count)，任一失败只记录错误但继续释放其余，
//     最后整结构清零（state 归 P_INIT、pool_count 归 0），因此幂等且不漏释放。
//
// 错误传播路径（错误一律经返回码，零隐藏全局）
//   * SCHED_OK 成功；SCHED_ERR_INVAL 参数为 NULL；SCHED_ERR_FULL runq 满（容量满，区别于状态机错）；
//     SCHED_ERR_STATE 状态机不允许（重复 p_init）；
//     SCHED_ERR_SYS 仅 munmap 失败（p_destroy / p_stack_put 池满路径）。
//   * p_stack_get 分配失败返回 NULL；runq_pop 队列空返回 NULL（不是错误）；
//     steal_half 空队 / CAS 竞争落败返回 NULL（偷取数 0，不是错误）。

/* MAP_ANONYMOUS/MAP_STACK 为 libc 扩展，-std=c11 严格模式默认不暴露：须在首个系统头之前开启。 */
#define _DEFAULT_SOURCE /* 最小面：仅暴露 MAP_ANONYMOUS/MAP_STACK，不开全量 GNU 扩展 */

#include <stdatomic.h>
#include <stddef.h>
#include <string.h>
#include <sys/mman.h>

#include "config.h"
#include "p.h"

/* 可移植回退：个别平台（如 macOS）不提供 MAP_STACK，退化为普通匿名映射。 */
#ifndef MAP_STACK
#define MAP_STACK 0
#endif

#define RUNQ_MASK (SCHED_MAX_RUNQ_PER_P - 1u)

/* 单次偷取上限：len/2 在 len == CAP 时取到最大值；steal_half 的预读缓冲按此定长（栈上 1KiB）。 */
#define RUNQ_STEAL_MAX (SCHED_MAX_RUNQ_PER_P * SCHED_STEAL_NUMER / SCHED_STEAL_DENOM)
_Static_assert(SCHED_STEAL_NUMER > 0u && RUNQ_STEAL_MAX < SCHED_MAX_RUNQ_PER_P,
               "steal ratio must be a proper fraction: one steal never fills an empty queue");

/* —— runq：无锁环（单生产者 / 多消费者）—— */

void runq_init(sched_runq_t *q)
{
    if (q == NULL) {
        return;
    }
    memset(q, 0, sizeof(*q));
    atomic_init(&q->head, 0u);
    atomic_init(&q->tail, 0u);
}

int runq_push(sched_runq_t *q, sched_g_t *g)
{
    if (q == NULL || g == NULL) {
        return SCHED_ERR_INVAL;
    }

    /* 自有计数 relaxed；对端计数 acquire，确保槽位已被消费者 release 推进 head 后才复用。 */
    unsigned tail = atomic_load_explicit(&q->tail, memory_order_relaxed);
    unsigned head = atomic_load_explicit(&q->head, memory_order_acquire);
    if (tail - head >= SCHED_MAX_RUNQ_PER_P) {
        return SCHED_ERR_FULL; /* 满：不入队，由调用者决定丢弃/退避 */
    }

    /* 原子写（relaxed）：与消费者的 acquire 读配对成原子×原子，消除"败者预读值 × 生产者回绕复用写"的
     * C11 数据竞争（TSan 实报）。可见性发布边仍由下方 release 存 tail 承担，槽写本身无需更强序。 */
    atomic_store_explicit(&q->slot[tail & RUNQ_MASK], g, memory_order_relaxed);
    atomic_store_explicit(&q->tail, tail + 1u, memory_order_release);
    return SCHED_OK;
}

sched_g_t *runq_pop(sched_runq_t *q)
{
    if (q == NULL) {
        return NULL;
    }

    for (;;) {
        /* 先读 head 再读 tail（计数单调 ⇒ 后读的 tail 不早于先读的 head，差值不下溢）。
         * tail acquire 与生产者 release 存 tail 配对（槽已发布）；head acquire 与其他消费者的
         * CAS 释放序对齐（可见 head 推进），不是槽可见性的来源。 */
        unsigned head = atomic_load_explicit(&q->head, memory_order_acquire);
        unsigned tail = atomic_load_explicit(&q->tail, memory_order_acquire);
        if (head == tail) {
            return NULL; /* 空 */
        }

        /* 预读槽位（CAS 之前）：head 尚未推进，生产者不可能复用该槽；tail 已 acquire，槽已发布。
         * SAFETY 详见文件头：CAS 之后再读会在满队时与生产者的槽复用相撞。 */
        /* 预读槽位（CAS 之前）：head 尚未推进，生产者不可能复用该槽；tail 已 acquire，槽已发布。
         * SAFETY 详见文件头：CAS 之后再读会在满队时与生产者的槽复用相撞。acquire 读同时把本读
         * 钉在自身 CAS 之前（后发内存操作不得重排到 acquire 读之前）——胜出路径上 head==h 封锁
         * 生产者第 CAP 格回绕写，故读到的必是本批旧 G；落败路径值为原子读、任意旧新皆良定义。 */
        sched_g_t *g = atomic_load_explicit(&q->slot[head & RUNQ_MASK], memory_order_acquire);

        /* CAS 抢 head：胜者独占该 G；release 发布推进，生产者 acquire 读到后才可复用槽。
         * 失败序 relaxed——重试依赖循环顶部的显式 acquire 读；weak 的伪失败同样走重读。 */
        if (atomic_compare_exchange_weak_explicit(&q->head, &head, head + 1u,
                                                  memory_order_release, memory_order_relaxed)) {
            return g;
        }
        /* 落败：另一消费者（本地 pop 或 steal_half）抢走了 head，重读重试；随队列排空必然终止。 */
    }
}

sched_g_t *steal_half(sched_runq_t *victim, sched_runq_t *dst)
{
    if (victim == NULL || dst == NULL) {
        return NULL;
    }

    /* victim 侧：先 head 后 tail（均 acquire），保证 len = tail - head 不下溢。
     * 但二者不是同一快照：其间别的消费者可能已推进 head、生产者已补入新 G，
     * len 可能大于 CAP（与 Go runqgrab 同款不一致快照）——按 CAP 封顶，n 才有编译期上界。 */
    unsigned head = atomic_load_explicit(&victim->head, memory_order_acquire);
    unsigned tail = atomic_load_explicit(&victim->tail, memory_order_acquire);
    unsigned len = tail - head;
    if (len > SCHED_MAX_RUNQ_PER_P) {
        len = SCHED_MAX_RUNQ_PER_P;
    }
    if (len == 0u) {
        return NULL; /* 受害者空 */
    }

    /* 偷一半。取舍：len == 1 时 n == 0，兜底取 1——否则只剩单个 G 的队列永远偷不走，
     * T6 work-stealing 压测会退化成"偷取计数恒 0、偷取者饿死"；偷单个 G 对受害者只是让渡一次
     * 调度机会（它本地 pop 与我们同路径竞争），不破坏守恒。 */
    unsigned n = len * SCHED_STEAL_NUMER / SCHED_STEAL_DENOM;
    if (n == 0u) {
        n = 1u;
    }

    /* 按 dst 剩余空间封顶：首个 G 直接返回不入 dst，其余 n-1 个要 push 进 dst；
     * runq_len 对 dst 长度至多多估 ⇒ 这里算出的空间至多少估，封顶后 push 恒成功、不丢 G。
     * dst 满时 room == 1：仍可偷 1 个（直接执行）。 */
    unsigned room = SCHED_MAX_RUNQ_PER_P - runq_len(dst) + 1u;
    if (n > room) {
        n = room;
    }

    /* 预读这批槽（CAS 之前，理由同 runq_pop）：首个直接返回，其余暂存栈上定长缓冲。
     * 不一致快照下预读可能含已被消费的旧槽（甚至生产者环绕复用后的新 G）——无害：
     * 只要 head 已被推进，下方 CAS 必然落败，预读值整体弃用。 */
    /* 同 runq_pop：acquire 原子读——胜出路径 head==h 封锁回绕写，读到必是本批旧 G；落败路径原子读无 UB。 */
    sched_g_t *first = atomic_load_explicit(&victim->slot[head & RUNQ_MASK], memory_order_acquire);
    sched_g_t *rest[RUNQ_STEAL_MAX];
    for (unsigned i = 1u; i < n; i++) {
        rest[i - 1u] = atomic_load_explicit(&victim->slot[(head + i) & RUNQ_MASK], memory_order_acquire);
    }

    /* 一次 CAS 推进 n：胜者独占 [head, head+n) 这批 G；release 发布推进供生产者判满/复用槽。
     * 用 strong：本函数只尝试一次，weak 的伪失败会被误报为竞争落败。 */
    unsigned expected = head;
    if (!atomic_compare_exchange_strong_explicit(&victim->head, &expected, head + n,
                                                 memory_order_release, memory_order_relaxed)) {
        return NULL; /* 竞争落败：不重试狂抢，偷取数 0；退避归调用方（B4 有界休眠） */
    }

    /* 胜者：其余按原 FIFO 序追加到 dst 队尾。dst 的唯一生产者就是本线程（调用方契约），
     * 故普通 runq_push 即可；由上方 room 封顶保证恒成功。 */
    for (unsigned i = 1u; i < n; i++) {
        (void)runq_push(dst, rest[i - 1u]);
    }
    return first;
}

unsigned runq_len(const sched_runq_t *q)
{
    if (q == NULL) {
        return 0u;
    }
    /* 先 head 后 tail：head 只增，读到的 head 不可能晚于读到的 tail，差值不会下溢。 */
    unsigned head = atomic_load_explicit(&q->head, memory_order_acquire);
    unsigned tail = atomic_load_explicit(&q->tail, memory_order_acquire);
    return tail - head;
}

/* —— P 生命周期 —— */

int p_init(sched_p_t *p, unsigned id)
{
    if (p == NULL) {
        return SCHED_ERR_INVAL;
    }
    if (p->state != P_INIT) {
        return SCHED_ERR_STATE; /* 重复 init 或销毁前残留活动态 */
    }

    memset(p, 0, sizeof(*p));
    runq_init(&p->runq);
    p->id = id;
    p->state = P_ACTIVE;
    return SCHED_OK;
}

int p_destroy(sched_p_t *p)
{
    if (p == NULL) {
        return SCHED_ERR_INVAL;
    }
    if (p->state == P_INIT) {
        return SCHED_OK; /* 幂等：零值态（未 init 或已 destroy）无需释放 */
    }

    int rc = SCHED_OK;
    for (unsigned i = 0; i < p->pool_count; i++) {
        void *stack = p->pool_slots[i];
        if (stack == NULL) {
            continue;
        }
        if (munmap(stack, SCHED_G_STACK_SIZE) != 0) {
            rc = SCHED_ERR_SYS; /* 记录但不中断：其余栈仍须归还内核 */
        }
    }

    memset(p, 0, sizeof(*p)); /* state 归 P_INIT，pool_count 归 0，runq 清空 */
    return rc;
}

/* —— G 栈复用池（LIFO freelist，P 私有） —— */

void *p_stack_get(sched_p_t *p)
{
    if (p == NULL) {
        return NULL;
    }
    if (p->pool_count > 0u) {
        p->pool_count--;
        void *stack = p->pool_slots[p->pool_count];
        p->pool_slots[p->pool_count] = NULL; /* 弹出即断链，避免池内悬挂指针 */
        return stack;
    }

    void *stack = mmap(NULL, SCHED_G_STACK_SIZE, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_STACK, -1, 0);
    return stack == MAP_FAILED ? NULL : stack;
}

int p_stack_put(sched_p_t *p, void *stack)
{
    if (p == NULL || stack == NULL) {
        return SCHED_ERR_INVAL;
    }
    if (p->pool_count < SCHED_STACK_POOL_MAX) {
        p->pool_slots[p->pool_count] = stack;
        p->pool_count++;
        return SCHED_OK;
    }
    /* 池满：立即归还内核，与 p_stack_get 的 mmap 配对。 */
    return munmap(stack, SCHED_G_STACK_SIZE) == 0 ? SCHED_OK : SCHED_ERR_SYS;
}

unsigned p_stack_pool_len(const sched_p_t *p)
{
    return p == NULL ? 0u : p->pool_count;
}
