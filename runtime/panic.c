#include "clc_rt.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

/* 直接用 va_list 打印，不额外做堆分配。 */
CL_NORETURN void cl_panic(const char *fmt, ...)
{
    va_list ap;

    fputs("panic: ", stderr);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    abort();
}
