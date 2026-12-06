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

/*
 * G 结构表容量（R3-2/T3）：进程级静态表，零动态分配、零锁（bump 游标 + 无锁回收栈）。
 * 取值 8192 的取舍：
 *   - 不必 ≥ 1e5（T7 冒烟总数）：G DEAD 后结构即回收复用，表只需容纳"同时存活"的 G；
 *     spawn 风暴下表满走 SCHED_ERR_FULL + 有界休眠退避（调用方重试），不丢不阻塞死。
 *   - 4 个默认 P 的队列总容量 = 4×256（本地）+ 4096（全局）+ 4（运行中）= 5128，
 *     8192 再留 ~3k 余量给"已 DEAD 未 join"的句柄；16 P 时队列容量（8196）略超表，
 *     由退避吸收（P 数与表容量配比进 B6 ADR）。
 *   - 静态内存：sizeof(sched_g_t) ≈ 1 KiB（含 ucontext_t 968B + sem_t），8192 × 1 KiB ≈ 8 MiB
 *     BSS（零页，按触碰逐步驻留）；G 栈另计：存活 G 各 8 KiB（mmap/池），表满上限 64 MiB。
 */
#define SCHED_MAX_G 8192u

/*
 * spawn 入队失败的有界休眠退避（R3-2/T3；G 表满与两级队列皆满共用一份预算）：
 * 第 k 次失败后休眠 min(MIN_NS << k, MAX_NS)，总尝试 TRIES 次（含首发）后返回 SCHED_ERR_FULL。
 * 等待形态只有 clock_nanosleep（零忙等）；最坏累计休眠 ≈ 0.1+0.2+0.4+0.8+1.6+3.2+6.4 = 12.7 ms。
 */
#define SCHED_SPAWN_BACKOFF_MIN_NS 100000u
#define SCHED_SPAWN_BACKOFF_MAX_NS 10000000u
#define SCHED_SPAWN_BACKOFF_TRIES 8u

/*
 * 空闲 M 退避（R3-2/T4）：findrunnable 一轮（runnext → 本地 → 全局 → 偷）落空后、park 之前的有界休眠。
 * 第 k 轮连续空闲休眠 min(MIN_NS << k, MAX_NS)；取到 G 即归零。等待形态只有 clock_nanosleep（零忙等），
 * 之后进入 sem_wait 阻塞 park——退避只是给"生产者已入队但唤醒 CAS 落败（本 M 尚未发布 PARKED）"的窗口
 * 一次廉价复检机会，不是自旋。
 */
#define SCHED_IDLE_BACKOFF_MIN_NS 100000u
#define SCHED_IDLE_BACKOFF_MAX_NS 1600000u

/*
 * 页大小（R3-2/T5 guard page）：libs/sched 白名单不含 unistd.h（无 sysconf），按目标平台 Linux/x86-64 固定 4 KiB；
 * G 栈映射 = [guard 页 PROT_NONE][SCHED_G_STACK_SIZE 可用区]，guard 在低地址侧（栈向低地址生长，越界即撞 guard）。
 */
#define SCHED_PAGE_SIZE 4096u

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
_Static_assert((SCHED_PAGE_SIZE & (SCHED_PAGE_SIZE - 1u)) == 0u, "page size must be power of two");
_Static_assert((SCHED_G_STACK_SIZE % SCHED_PAGE_SIZE) == 0u, "G stack size must be page multiple");
_Static_assert(SCHED_G_STACK_SIZE >= 4096u, "G stack size must be at least one page");

/* 栈池与 M 池规模下限。 */
_Static_assert(SCHED_STACK_POOL_MAX >= 2u, "stack pool too small");
_Static_assert(SCHED_MAX_M >= 1u, "M pool must allow at least one M");

/* G 表：回收栈用 32 位 idx + 32 位 tag 编码，表容量必须落在 idx 域内且留出空哨兵。 */
_Static_assert(SCHED_MAX_G >= 1u && SCHED_MAX_G < 0xffffffffu, "G table size must fit the free-list index field");

/* 退避参数：单次上限 ≥ 首次值，至少首发 + 一次重试，否则"有界退避"退化为立即 FULL。 */
_Static_assert(SCHED_SPAWN_BACKOFF_MAX_NS >= SCHED_SPAWN_BACKOFF_MIN_NS, "backoff max must cover min");
_Static_assert(SCHED_SPAWN_BACKOFF_TRIES >= 2u, "backoff needs at least one retry");
_Static_assert(SCHED_IDLE_BACKOFF_MAX_NS >= SCHED_IDLE_BACKOFF_MIN_NS, "idle backoff max must cover min");

#endif /* CASML_SCHED_CONFIG_H */
