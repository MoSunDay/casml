#ifndef CASML_CLC_UTIL_STRBUF_H
#define CASML_CLC_UTIL_STRBUF_H

#include <stddef.h>

/*
 * StrBuf：可增长字节缓冲。data 由 cl_alloc/cl_realloc 在堆上分配
 * （非 arena），始终以 '\0' 结尾；sb_free 归零归还所有权。
 */
typedef struct {
    char *data;
    size_t len;
    size_t cap;
} StrBuf;

StrBuf sb_new(size_t cap);
void sb_push(StrBuf *sb, char ch);
void sb_append(StrBuf *sb, const char *s, size_t n);
void sb_free(StrBuf *sb);

#endif /* CASML_CLC_UTIL_STRBUF_H */
