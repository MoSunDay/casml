#include "util/arena.h"

#include <stdint.h>

Arena arena_make(void *buf, size_t cap)
{
    Arena a;
    a.base = (unsigned char *)buf;
    a.cap = (buf == NULL) ? 0u : cap;
    a.used = 0u;
    return a;
}

void *arena_alloc(Arena *a, size_t n, size_t align)
{
    size_t pad;
    size_t start;
    size_t new_used;

    if (a == NULL || a->base == NULL || align == 0u) {
        return NULL;
    }

    /* 向上对齐：pad = (align - used % align) % align */
    pad = (align - (a->used % align)) % align;
    if (pad > SIZE_MAX - a->used) {
        return NULL; /* 对齐溢出 */
    }
    start = a->used + pad;
    if (n > SIZE_MAX - start) {
        return NULL; /* 长度溢出 */
    }
    new_used = start + n;
    if (new_used > a->cap) {
        return NULL; /* 容量不足 */
    }

    a->used = new_used;
    return a->base + start;
}
