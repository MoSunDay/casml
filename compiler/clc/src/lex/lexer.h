#ifndef CASML_CLC_LEX_LEXER_H
#define CASML_CLC_LEX_LEXER_H

#include <stddef.h>

#include "lex/token.h"
#include "util/arena.h"

/* 源文本视图：借用调用方缓冲，零拷贝。 */
typedef struct {
    const char *data;
    size_t len;
    const char *path;
} Src;

/*
 * 词法分析（纯函数）：只读 src，token 数组分配在调用方传入的 Arena。
 * 无全局可变状态；错误经 LexResult 返回（不 panic、不 longjmp）。
 */
LexResult cl_lex(Src src, Arena *a);

#endif /* CASML_CLC_LEX_LEXER_H */
