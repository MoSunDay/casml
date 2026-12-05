#ifndef CASML_RUNTIME_CLC_RT_H
#define CASML_RUNTIME_CLC_RT_H

#include <stddef.h>

/*
 * usize 映射计划：.cl 的 usize 统一映射为 C 的 size_t。
 * 本头文件直接使用 size_t，不另设 cl_usize 别名（M0 从简，避免过度设计）。
 */

#if defined(__GNUC__) || defined(__clang__)
#define CL_NORETURN __attribute__((noreturn))
#define CL_PRINTF(fmt_idx, arg_idx) __attribute__((format(printf, fmt_idx, arg_idx)))
#else
#define CL_NORETURN _Noreturn
#define CL_PRINTF(fmt_idx, arg_idx)
#endif

/* 打印 "panic: <msg>" 到 stderr 后 abort()。 */
CL_NORETURN void cl_panic(const char *fmt, ...) CL_PRINTF(1, 2);

/* malloc/realloc/free 的薄封装；分配失败时 panic（oom）。 */
void *cl_alloc(size_t n);
void *cl_realloc(void *p, size_t n);
void cl_free(void *p);

#endif /* CASML_RUNTIME_CLC_RT_H */
