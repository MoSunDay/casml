#ifndef CASML_SCHED_INTERNAL_H
#define CASML_SCHED_INTERNAL_H

/*
 * libs/sched 内部汇总头（R3-1/T3 → R3-2/T4 增调度循环与切换层）：库实现与测试统一从这里取全部 sched 定义。
 * 对外公开 API 以后随 B6 ADR 冻结；在此之前 m.h 的 sched_* 视为可变。
 * 不含 fiber_asan.h（仅切入 G 栈的实现 g.c / gswitch.c 与测试泵直接包含）。
 */

#include "backoff.h"
#include "config.h"
#include "g.h"
#include "globalq.h"
#include "gstack.h"
#include "gswitch.h" /* R3-2/T5：sched_switchto / sched_g_yield */
#include "loop.h"    /* R3-2/T4：sched_loop_run / sched_findrunnable / 偷取计数 */
#include "m.h"
#include "p.h"
#include "sched.h" /* 对外 API（R3-2/T3 spawn/join）；测试经本汇总头一并取得 */

#endif /* CASML_SCHED_INTERNAL_H */
