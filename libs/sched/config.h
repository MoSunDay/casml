#ifndef CASML_SCHED_CONFIG_H
#define CASML_SCHED_CONFIG_H

/*
 * sched 常量（R3-1/T3）：纯 #define / enum，零全局可变状态。
 * 纪律（评审修正 2026-12-05）：禁锁禁自旋——同步只允许 C11 atomics + POSIX sem；
 * 等待只允许阻塞 park，忙等轮询一律不得出现（机检 tools/check-sched-deps.sh 把关）。
 */

/* 每 P 本地 runq 容量，必须为 2 的幂（单调计数器 + mask 取槽）。 */
#define SCHED_MAX_RUNQ_PER_P 256u

/* G 栈初始大小（字节）：页对齐倍数，mmap(MAP_STACK) 分配、池化复用。 */
#define SCHED_G_STACK_SIZE (8u * 1024u)

/* 每 P 的 G 栈复用池深度：超出即 munmap 归还内核。 */
#define SCHED_STACK_POOL_MAX 64u

/* M 池上限（pthread 内核线程数）。 */
#define SCHED_MAX_M 64u

/* 默认 P 数（未指定 nprocs 时的缺省）。 */
#define SCHED_DEFAULT_NPROCS 4u

/* 全局队列容量（R3-2/T2，vyukov 有界 MPMC 环），必须为 2 的幂（槽位按 mask 取、序号按容量推进）。 */
#define SCHED_MAX_GLOMQ 4096u

/* work-stealing 偷取比例（B4 预留）：一次偷走受害者本地队列的 1/2。 */
#define SCHED_STEAL_NUMER 1u
#define SCHED_STEAL_DENOM 2u

/* 统一错误码：错误经返回码传播（M3 后对齐 Result）。 */
enum {
    SCHED_OK = 0,        /* 成功 */
    SCHED_ERR_INVAL = -1,/* 参数非法（NULL/越界） */
    SCHED_ERR_STATE = -2,/* 状态机不允许该操作（重复启动等） */
    SCHED_ERR_THREAD = -3,/* 线程创建失败（已做部分回收） */
    SCHED_ERR_SYS = -4,  /* mmap/munmap 等系统调用失败 */
    SCHED_ERR_FULL = -5   /* 队满专用（runq / 全局队列）：容量已满而非状态机不允许，区别于 SCHED_ERR_STATE */
};

/* —— 布局不变式（编译期锁定，破坏即编译失败）—— */

/* runq 容量必须是 2 的幂：单调 head/tail 计数器按 mask 取槽。 */
#define SCHED_RUNQ_POW2 ((SCHED_MAX_RUNQ_PER_P & (SCHED_MAX_RUNQ_PER_P - 1u)) == 0u)
_Static_assert(SCHED_RUNQ_POW2, "SCHED_MAX_RUNQ_PER_P must be power of two");

/* 全局队列容量必须是 2 的幂：槽位序号按 (pos & mask) 取槽、消费后按 pos + 容量 归还。 */
#define SCHED_GLOMQ_POW2 ((SCHED_MAX_GLOMQ & (SCHED_MAX_GLOMQ - 1u)) == 0u)
_Static_assert(SCHED_GLOMQ_POW2, "SCHED_MAX_GLOMQ must be power of two");

/* G 栈大小必须整页且不小于一页：mmap 长度与池化对齐前提。 */
_Static_assert((SCHED_G_STACK_SIZE % 4096u) == 0u, "G stack size must be page multiple");
_Static_assert(SCHED_G_STACK_SIZE >= 4096u, "G stack size must be at least one page");

/* 栈池与 M 池规模下限。 */
_Static_assert(SCHED_STACK_POOL_MAX >= 2u, "stack pool too small");
_Static_assert(SCHED_MAX_M >= 1u, "M pool must allow at least one M");

#endif /* CASML_SCHED_CONFIG_H */
