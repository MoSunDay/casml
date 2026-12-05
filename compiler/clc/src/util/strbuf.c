#include "util/strbuf.h"

#include <stdint.h>
#include <string.h>

#include "clc_rt.h"

/* 保证容量 >= need；扩容失败即 cl_panic（cl_realloc 内部已 panic，此处显式兜底）。 */
static void sb_reserve(StrBuf *sb, size_t need)
{
    size_t ncap;
    char *nd;

    if (need <= sb->cap) {
        return;
    }
    ncap = (sb->cap > 0u) ? sb->cap : 16u;
    while (ncap < need) {
        if (ncap > SIZE_MAX / 2u) {
            ncap = need;
            break;
        }
        ncap *= 2u;
    }
    nd = (char *)cl_realloc(sb->data, ncap);
    if (nd == NULL) {
        cl_panic("oom: strbuf grow to %zu bytes", ncap);
    }
    sb->data = nd;
    sb->cap = ncap;
}

StrBuf sb_new(size_t cap)
{
    StrBuf sb;
    sb.data = NULL;
    sb.len = 0u;
    sb.cap = 0u;
    if (cap > 0u) {
        sb.data = (char *)cl_alloc(cap);
        sb.cap = cap;
        sb.data[0] = '\0';
    }
    return sb;
}

void sb_push(StrBuf *sb, char ch)
{
    sb_reserve(sb, sb->len + 2u); /* +1 给 '\0' */
    sb->data[sb->len] = ch;
    sb->len++;
    sb->data[sb->len] = '\0';
}

void sb_append(StrBuf *sb, const char *s, size_t n)
{
    if (n > (SIZE_MAX - sb->len) - 1u) {
        cl_panic("oom: strbuf overflow");
    }
    sb_reserve(sb, sb->len + n + 1u);
    if (n > 0u) {
        memcpy(sb->data + sb->len, s, n);
        sb->len += n;
    }
    sb->data[sb->len] = '\0';
}

void sb_free(StrBuf *sb)
{
    cl_free(sb->data);
    sb->data = NULL;
    sb->len = 0u;
    sb->cap = 0u;
}
