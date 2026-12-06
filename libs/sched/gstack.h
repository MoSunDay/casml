#ifndef CASML_SCHED_GSTACK_H
#define CASML_SCHED_GSTACK_H

#include <stddef.h>

#include "config.h"

/*
 * G 栈映射层（R3-2/T5）：guard page 布局 + mmap/munmap 严格配对计数。
 * 栈池（p.c）与无池路径（g.c）都只经本层取/还栈，句柄 = 可用区低地址（guard 之上），恒页对齐。
 * 布局：[SCHED_PAGE_SIZE guard, PROT_NONE][SCHED_G_STACK_SIZE 可用区]，栈向低地址生长 ⇒ 溢出即撞 guard（SIGSEGV）。
 */

/* 映射一块带 guard 的 G 栈：返回可用区低地址（即 ucontext 的 ss_sp，ss_size = SCHED_G_STACK_SIZE）；失败 NULL，零残留。 */
void *gstack_map(void);

/* 归还 gstack_map 取得的栈（整段 munmap，含 guard）。幂等性由调用方（stack_base 置 NULL）保证。 */
int gstack_unmap(void *usable);

/* 观测计数（relaxed 快照）：成功 mmap / 成功 munmap 的累计次数；live = mmap − munmap，全部归还后为 0。 */
unsigned gstack_mmap_count(void);
unsigned gstack_munmap_count(void);
unsigned gstack_live_count(void);

#endif /* CASML_SCHED_GSTACK_H */
