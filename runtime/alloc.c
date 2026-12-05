#include "clc_rt.h"

#include <stdlib.h>

/*
 * malloc(0) 的返回值是实现定义的（可能是 NULL 也可能不是），
 * 统一至少分配 1 字节，便于用 NULL 判定失败。
 */
void *cl_alloc(size_t n)
{
    void *p = malloc((n > 0u) ? n : 1u);
    if (p == NULL) {
        cl_panic("oom: %zu bytes", n);
    }
    return p;
}

/* n == 0 时仍返回可用指针（不释放原内存）。 */
void *cl_realloc(void *p, size_t n)
{
    void *q = realloc(p, (n > 0u) ? n : 1u);
    if (q == NULL) {
        cl_panic("oom: %zu bytes", n);
    }
    return q;
}

void cl_free(void *p)
{
    free(p);
}
