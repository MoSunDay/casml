/*
 * clc 驱动（M0）。
 *
 *   clc check <file.cl>      词法检查；出错打印 "<path>:<line>:<col>: error E00n: <msg>"
 *   clc --emit-c <file.cl>   M1 起实现
 *   clc --version            版本信息
 *
 * 其余参数打印 usage 并返回 2。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "clc_rt.h"
#include "lex/lexer.h"
#include "lex/token.h"
#include "util/arena.h"

#define ARENA_CAP (1024u * 1024u) /* 1MB 词法 arena（M0 足够） */

static void usage(FILE *out)
{
    fputs(
        "usage:\n"
        "  clc check <file.cl>      lex the file and report errors (M0)\n"
        "  clc --emit-c <file.cl>   emit C code (not implemented until M1)\n"
        "  clc --version            print version\n",
        out);
}

static const char *err_message(int code)
{
    switch (code) {
    case 1:
        return "unterminated block comment";
    case 2:
        return "unterminated string literal";
    case 3:
        return "invalid character";
    case 4:
        return "invalid cl$ escape (expected cl$owned/cl$move/cl$import/cl$raw)";
    default:
        return "unknown error";
    }
}

/* 整读文件到堆缓冲（调用方负责 cl_free）。 */
static char *read_file(const char *path, size_t *out_len)
{
    FILE *f = fopen(path, "rb");
    long sz;
    char *buf;

    if (f == NULL) {
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    sz = ftell(f);
    if (sz < 0) {
        fclose(f);
        return NULL;
    }
    if (fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }
    buf = (char *)cl_alloc((size_t)sz + 1u);
    if (sz > 0 && fread(buf, 1u, (size_t)sz, f) != (size_t)sz) {
        cl_free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    buf[sz] = '\0';
    *out_len = (size_t)sz;
    return buf;
}

static int cmd_check(const char *path)
{
    size_t len = 0u;
    char *text = read_file(path, &len);
    unsigned char *arena_buf;
    Arena arena;
    Src src;
    LexResult r;

    if (text == NULL) {
        fprintf(stderr, "clc: cannot read '%s'\n", path);
        return 1;
    }

    arena_buf = (unsigned char *)cl_alloc(ARENA_CAP);
    arena = arena_make(arena_buf, ARENA_CAP);

    src.data = text;
    src.len = len;
    src.path = path;

    r = cl_lex(src, &arena);

    if (r.has_err) {
        fprintf(stderr, "%s:%u:%u: error E00%d: %s\n", path, r.err_line, r.err_col,
                r.err_code, err_message(r.err_code));
        cl_free(arena_buf);
        cl_free(text);
        return 1;
    }

    /* 报告的 token 数不含结尾 TK_EOF。 */
    printf("ok: %zu tokens\n", (r.len > 0u) ? (r.len - 1u) : 0u);
    cl_free(arena_buf);
    cl_free(text);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        usage(stderr);
        return 2;
    }
    if (strcmp(argv[1], "--version") == 0) {
        puts("clc 0.0.1 (M0)");
        return 0;
    }
    if (strcmp(argv[1], "check") == 0) {
        if (argc < 3) {
            usage(stderr);
            return 2;
        }
        return cmd_check(argv[2]);
    }
    if (strcmp(argv[1], "--emit-c") == 0) {
        fputs("emit-c: not implemented until M1\n", stderr);
        return 2;
    }
    usage(stderr);
    return 2;
}
