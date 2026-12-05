// SAFETY: libs/sched/p.c —— P 生命周期 / 无锁 SPSC runq / G 栈复用池（R3-1/T5，ADR-012 不变式）
//
// 并发契约
//   * runq 为 grin 式单调计数环，严格 SPSC：tail 仅生产者写、head 仅消费者写，各自独占一个计数器。
//     push：relaxed 读自有 tail、acquire 读 head 判满 → 普通写 slot[tail & mask] → release 存 tail+1。
//     pop ：relaxed 读自有 head、acquire 读 tail 判空 → 普通读 slot[head & mask] → release 存 head+1。
//     slot 的普通读写由 tail/head 上的 release/acquire 配对建立 happens-before；生产者只有在 acquire 读到
//     消费者 release 推进后的 head 时才复用该槽，故零数据竞争、零锁、零忙等。
//   * B4 多消费者偷取时只需把 pop 升级为对 head 的 CAS 抢占，结构与内存序契约不变。
//   * runnext/id/state/pool_slots/pool_count 均为 P 私有：仅归属该 P 的 M 线程访问；
//     p_init/p_destroy 只在该 P 尚未被（或不再被）任何 M 持有时调用，故无需任何同步原语。
//   * runq_len 为第三方只读快照：先读 head 再读 tail，保证 tail - head 永不下溢（至多多估）。
//
// 内存配对义务（mmap/munmap 严格 1:1）
//   * p_stack_get：池非空则 LIFO 弹出复用（零分配）；池空才 mmap(SCHED_G_STACK_SIZE) 一块。
//   * p_stack_put：池未满入池顶；池满立即 munmap 归还内核，栈不会滞留在池外。
//   * p_destroy：逐个 munmap pool_slots[0..pool_count)，任一失败只记录错误但继续释放其余，
//     最后整结构清零（state 归 P_INIT、pool_count 归 0），因此幂等且不漏释放。
//
// 错误传播路径（错误一律经返回码，零隐藏全局）
//   * SCHED_OK 成功；SCHED_ERR_INVAL 参数为 NULL；SCHED_ERR_STATE 状态机不允许（runq 满 / 重复 p_init）；
//     SCHED_ERR_SYS 仅 munmap 失败（p_destroy / p_stack_put 池满路径）。
//   * p_stack_get 分配失败返回 NULL；runq_pop 队列空返回 NULL（不是错误）。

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

/* —— runq：无锁 SPSC 环 —— */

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
        return SCHED_ERR_STATE; /* 满：不入队，由调用者决定丢弃/退避 */
    }

    q->slot[tail & RUNQ_MASK] = g; /* 普通写：由下方 release 发布 */
    atomic_store_explicit(&q->tail, tail + 1u, memory_order_release);
    return SCHED_OK;
}

sched_g_t *runq_pop(sched_runq_t *q)
{
    if (q == NULL) {
        return NULL;
    }

    /* 自有计数 relaxed；对端计数 acquire，与生产者的 release 存 tail 配对。 */
    unsigned head = atomic_load_explicit(&q->head, memory_order_relaxed);
    unsigned tail = atomic_load_explicit(&q->tail, memory_order_acquire);
    if (head == tail) {
        return NULL; /* 空 */
    }

    sched_g_t *g = q->slot[head & RUNQ_MASK]; /* 普通读：acquire 之后可见 */
    atomic_store_explicit(&q->head, head + 1u, memory_order_release);
    return g;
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
