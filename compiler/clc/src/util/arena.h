#ifndef CASML_CLC_UTIL_ARENA_H
#define CASML_CLC_UTIL_ARENA_H

#include <stddef.h>

/*
 * Arena：被动数据 + 自由函数。无全局状态，缓冲由调用方提供，
 * 生命周期与所有权完全由调用方掌握。
 */
typedef struct {
    unsigned char *base;
    size_t cap;
    size_t used;
} Arena;

Arena arena_make(void *buf, size_t cap);

/*
 * 按 Align 对齐分配 n 字节。
 * 失败（容量不足 / 溢出 / 非法参数）返回 NULL，由调用方决定是否 panic；
 * 本实现内不 panic，保持纯。
 */
void *arena_alloc(Arena *a, size_t n, size_t align);

#endif /* CASML_CLC_UTIL_ARENA_H */
