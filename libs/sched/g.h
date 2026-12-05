#ifndef CASML_SCHED_G_H
#define CASML_SCHED_G_H

#include <stddef.h>

#include "config.h"

/*
 * G（goroutine 式用户轻量进程）结构体草案（R3-1/T3，B1 范围：纯 struct + 纯函数 init）。
 * B3 才接入调度循环；B5 才有栈上挂起/恢复。字段集合与批次总表对齐，B6 ADR 定稿前内部 API 可变。
 */

typedef enum sched_g_state {
    G_IDLE = 0,   /* 已 init，未入队 */
    G_RUNNABLE,   /* 已挂到某 P 的 runq / runnext */
    G_RUNNING,    /* 被某 M 持有执行中 */
    G_DEAD        /* entry 已返回，栈待归还池 */
} sched_g_state_t;

/* G 入口：纯函数指针 + ctx（05 §4：无闭包，ctx 期限 'static）。 */
typedef void (*sched_g_entry)(void *ctx);

typedef struct sched_g {
    sched_g_entry entry;   /* 入口纯函数 */
    void *ctx;             /* 入参（不可变约定，B7 channel 落地前仅约定） */
    void *stack_base;      /* mmap 区间低地址；B2 阶段由 P 栈池登记 */
    size_t stack_size;     /* 栈字节数，恒等于 SCHED_G_STACK_SIZE */
    sched_g_state_t state; /* B2 无并发访问者；B6 ADR 决定是否原子化 */
    struct sched_g *next;  /* 调度链表指针（B3 本地/全局队列复用，侵入式单链） */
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

/* 对齐锁定：G 不引入超过指针的对齐需求（栈字段均为指针/整型）。 */
_Static_assert(_Alignof(sched_g_t) == _Alignof(void *), "G alignment must be pointer-sized");

#endif /* CASML_SCHED_G_H */
