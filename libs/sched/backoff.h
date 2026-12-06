#ifndef CASML_SCHED_BACKOFF_H
#define CASML_SCHED_BACKOFF_H

/*
 * 有界休眠退避公共小函数（R3-2/T4 自 sched.c 提出复用：spawn 入队竞争 / yield 重入队 / 空闲 M 偷取落空共用）。
 * 纪律：等待只有 clock_nanosleep 阻塞（EINTR 续睡剩余时长），零忙等、零自旋；时长递增且有上限。
 * 包含方须在首个系统头之前定义 _DEFAULT_SOURCE（本头的兜底定义对已包含的系统头来不及生效）。
 */

/* clock_nanosleep 为 POSIX.1-2001 扩展，-std=c11 严格模式默认不暴露（沿用 p.c 最小面）。 */
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif

#include <errno.h>
#include <time.h>

/* 第 k 次连续失败后的休眠纳秒数：min_ns << k，封顶 max_ns（循环次数有界于 log2(max/min)，k 再大也立即封顶）。 */
static inline unsigned sched_backoff_ns(unsigned k, unsigned min_ns, unsigned max_ns)
{
    unsigned ns = min_ns;

    while (k > 0u && ns < max_ns) {
        ns <<= 1u;
        k--;
    }
    return ns > max_ns ? max_ns : ns;
}

/* 阻塞休眠 ns 纳秒（config.h 各 MAX_NS 均 ≤ 1e7 < 1e9，tv_nsec 不溢出）；非忙等。 */
static inline void sched_backoff_sleep(unsigned ns)
{
    struct timespec req = {0, 0};

    if (ns == 0u) {
        return;
    }
    req.tv_nsec = (long)ns;
    while (clock_nanosleep(CLOCK_MONOTONIC, 0, &req, &req) == EINTR) {
    }
}

#endif /* CASML_SCHED_BACKOFF_H */
