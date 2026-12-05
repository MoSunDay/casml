#ifndef CASML_CLC_LEX_TOKEN_H
#define CASML_CLC_LEX_TOKEN_H

#include <stddef.h>

typedef enum {
    TK_EOF,
    TK_IDENT,
    TK_KW_OWNED,
    TK_KW_MOVE,
    TK_KW_IMPORT,
    TK_KW_RAW,
    TK_INT,
    TK_STR,
    TK_PUNCT
} TkKind;

/* begin 指向源文本（零拷贝）；TK_EOF 时 begin == NULL 且 len == 0。 */
typedef struct {
    TkKind kind;
    const char *begin;
    size_t len;
    unsigned line, col;
} Token;

typedef struct {
    Token *items;        /* arena 分配，含结尾 TK_EOF；出错时为 NULL */
    size_t len;
    int has_err;
    unsigned err_line, err_col;
    int err_code;        /* 1=E001 2=E002 3=E003 4=E004，见 docs/compiler/errors.md */
} LexResult;

#endif /* CASML_CLC_LEX_TOKEN_H */
