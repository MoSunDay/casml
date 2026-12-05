/*
 * clc 词法器（M0）。
 *
 * 纯函数：输入 Src（借用源文本，零拷贝），token 数组分配在调用方传入的 Arena。
 * 无全局可变状态；错误通过 LexResult 返回，不 panic（仅 arena 耗尽等
 * 致命情形由调用方 cl_panic）。
 *
 * 上下文关键字（plans/01 §1.2）：owned/move/import/raw 四个词只在
 * 特定位置是关键字，其余位置一律是普通标识符，以保证 casml 是 C 超集
 * （`int import = 0;`、`static void raw(void)` 都是合法代码）。
 * 判定只依赖前一个有效 token（prev，BOF 视为无）与花括号深度（depth）：
 *   import       depth == 0 且 prev ∈ { BOF, ';', '}' }
 *   owned / raw  prev ∈ { BOF, owned, raw, ';', '{', '}', '(', ',', ':', ']' }
 *   move         prev ∈ { '=', '(', ',', return } 且其后第一个非空白字符为 '('
 * unsafe 已按 plans/07 ADR-012 取消为普通标识符：任何位置都是 TK_IDENT，
 * 不安全操作下沉 `.c`（`.cl` 必须 safe）。
 * 转义 cl$<kw>（如 cl$owned）无条件产出 TK_IDENT（begin/len/line/col 均指向
 * 去掉前缀后的裸词），优先级高于上述规则；`cl$` 后不是 4 个关键字拼写
 * 之一则报 E004。
 *
 * 错误码（见 docs/compiler/errors.md）：
 *   E001 未终止的块注释（报注释起始位置）
 *   E002 未终止的字符串字面量（报字符串起始位置）
 *   E003 非法字符
 *   E004 cl$ 转义非法（报转义序列起点，即 '$' 前的标识符起点）
 */
#include "lex/lexer.h"

#include <stdint.h>
#include <string.h>

#include "clc_rt.h"
#include "lex/token.h"

#define ERR_COMMENT 1 /* E001 */
#define ERR_STRING 2  /* E002 */
#define ERR_CHAR 3    /* E003 */
#define ERR_ESCAPE 4  /* E004 */

typedef struct {
    const char *data;
    size_t len;
    size_t pos;
    unsigned line;
    unsigned col;
} Cursor;

typedef struct {
    int err_code; /* 0 = 无错误 */
    unsigned line;
    unsigned col;
} ErrAt;

typedef struct {
    TkKind kind;
    const char *begin; /* 指向源文本；TK_EOF / 出错时为 NULL */
    size_t len;
    unsigned line;
    unsigned col;
    int err_code;
} ScanTok;

/*
 * 上下文关键字的判定上下文：前一个有效 token 与花括号深度。
 * 纯值语义：scan_next 只读；调用方在每个成功扫描的 token 之后用
 * lex_ctx_after 推进，并在每个扫描 pass 开始时用 lex_ctx_init 重新初始化。
 */
typedef struct {
    int has_prev;           /* 0 = BOF（尚无有效 token） */
    TkKind prev_kind;
    const char *prev_begin; /* TK_PUNCT / TK_IDENT 时指向源文本 */
    size_t prev_len;
    int depth;              /* 花括号深度：'{' +1，'}' -1，顶层为 0 */
} LexCtx;

static LexCtx lex_ctx_init(void)
{
    LexCtx x;
    x.has_prev = 0;
    x.prev_kind = TK_EOF;
    x.prev_begin = NULL;
    x.prev_len = 0u;
    x.depth = 0;
    return x;
}

/* 用刚成功扫描的 token 推进上下文（深度按 '{' / '}' 标点跟踪）；返回新值。 */
static LexCtx lex_ctx_after(LexCtx x, const ScanTok *t)
{
    x.has_prev = 1;
    x.prev_kind = t->kind;
    x.prev_begin = t->begin;
    x.prev_len = t->len;
    if (t->kind == TK_PUNCT && t->len == 1u && t->begin != NULL) {
        if (t->begin[0] == '{') {
            x.depth++;
        } else if (t->begin[0] == '}' && x.depth > 0) {
            x.depth--; /* 不匹配的 '}' 不使深度为负，交给后续阶段报错 */
        }
    }
    return x;
}

static Cursor cursor_make(Src src)
{
    Cursor c;
    c.data = src.data;
    c.len = src.len;
    c.pos = 0u;
    c.line = 1u;
    c.col = 1u;
    return c;
}

static int at_end(const Cursor *c)
{
    return c->pos >= c->len;
}

static char peek(const Cursor *c)
{
    return (c->pos < c->len) ? c->data[c->pos] : '\0';
}

static char peek2(const Cursor *c)
{
    return (c->pos + 1u < c->len) ? c->data[c->pos + 1u] : '\0';
}

/* 前进一个字节并维护 line/col（'\n' 时 line+1、col 归 1）。 */
static void advance(Cursor *c)
{
    if (c->pos < c->len) {
        if (c->data[c->pos] == '\n') {
            c->line++;
            c->col = 1u;
        } else {
            c->col++;
        }
        c->pos++;
    }
}

static int is_space(char ch)
{
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\v' || ch == '\f' || ch == '\n';
}

static int is_digit(char ch)
{
    return (ch >= '0') && (ch <= '9');
}

static int is_ident_start(char ch)
{
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_';
}

static int is_ident_char(char ch)
{
    return is_ident_start(ch) || is_digit(ch);
}

/* 跳过空白与注释；块注释未终止时返回 E001（位置为注释起点）。 */
static ErrAt skip_ws_and_comments(Cursor *c)
{
    ErrAt e;
    e.err_code = 0;
    e.line = 0u;
    e.col = 0u;

    for (;;) {
        char ch;

        if (at_end(c)) {
            return e;
        }
        ch = peek(c);
        if (is_space(ch)) {
            advance(c);
            continue;
        }
        if (ch == '/' && peek2(c) == '/') { /* 行注释 */
            while (!at_end(c) && peek(c) != '\n') {
                advance(c);
            }
            continue;
        }
        if (ch == '/' && peek2(c) == '*') { /* 块注释 */
            e.line = c->line;
            e.col = c->col;
            advance(c); /* '/' */
            advance(c); /* '*' */
            for (;;) {
                if (at_end(c)) {
                    e.err_code = ERR_COMMENT; /* E001 */
                    return e;
                }
                if (peek(c) == '*' && peek2(c) == '/') {
                    advance(c);
                    advance(c);
                    break;
                }
                advance(c);
            }
            continue;
        }
        return e; /* 非空白、非注释：交给主扫描 */
    }
}

/* 返回 4 个上下文关键字的拼写对应的 TkKind；不是这 4 个词则返回 TK_IDENT。 */
static TkKind word_kind(const char *s, size_t n)
{
    if (n == 5u && memcmp(s, "owned", 5u) == 0) {
        return TK_KW_OWNED;
    }
    if (n == 4u && memcmp(s, "move", 4u) == 0) {
        return TK_KW_MOVE;
    }
    if (n == 6u && memcmp(s, "import", 6u) == 0) {
        return TK_KW_IMPORT;
    }
    if (n == 3u && memcmp(s, "raw", 3u) == 0) {
        return TK_KW_RAW;
    }
    return TK_IDENT;
}

/* prev 是否为单个指定字符的标点（如 ';'；多字符标点 "::" 不算 ':'）。 */
static int prev_is_punct(const LexCtx *x, char ch)
{
    return x->has_prev && x->prev_kind == TK_PUNCT && x->prev_len == 1u &&
           x->prev_begin != NULL && x->prev_begin[0] == ch;
}

/* prev 是否为指定拼写的标识符（如 "return"）。 */
static int prev_is_ident(const LexCtx *x, const char *s, size_t n)
{
    return x->has_prev && x->prev_kind == TK_IDENT && x->prev_len == n &&
           x->prev_begin != NULL && memcmp(x->prev_begin, s, n) == 0;
}

/*
 * 从当前位置起只跳过空白（不含注释）后的第一个字符是否为 ch（只读，不移动游标）。
 * 仅用于 move 的向前看：move 与其后 '(' 之间只允许空白间隔；一旦夹入块注释或
 * 行注释即打断判定，按标识符处理（plans/01 §1 残余位置 / 注释间隔条，C 兼容：
 * 视为调用名为 move 的函数）。具体输入见 tests/lex_test.c 的 test_move_comment_gap。
 */
static int next_nonspace_is(const Cursor *c, char ch)
{
    size_t p = c->pos;
    while (p < c->len && is_space(c->data[p])) {
        p++;
    }
    return (p < c->len) && (c->data[p] == ch);
}

/*
 * 按上下文判定标识符种类（规则见文件头注释）：4 个上下文关键字只在
 * 允许的位置是关键字，否则与普通标识符无异。c 指向刚消费完该词之后的
 * 游标，仅供 move 向前看下一个非空白字符。
 */
static TkKind ident_kind(const char *s, size_t n, const LexCtx *x, const Cursor *c)
{
    TkKind kw = word_kind(s, n);

    switch (kw) {
    case TK_KW_IMPORT:
        if (x->depth == 0 &&
            (!x->has_prev || prev_is_punct(x, ';') || prev_is_punct(x, '}'))) {
            return kw;
        }
        return TK_IDENT;
    case TK_KW_OWNED:
    case TK_KW_RAW:
        if (!x->has_prev || x->prev_kind == TK_KW_OWNED || x->prev_kind == TK_KW_RAW ||
            prev_is_punct(x, ';') || prev_is_punct(x, '{') || prev_is_punct(x, '}') ||
            prev_is_punct(x, '(') || prev_is_punct(x, ',') || prev_is_punct(x, ':') ||
            prev_is_punct(x, ']')) {
            return kw;
        }
        return TK_IDENT;
    case TK_KW_MOVE:
        if ((prev_is_punct(x, '=') || prev_is_punct(x, '(') || prev_is_punct(x, ',') ||
             prev_is_ident(x, "return", 6u)) &&
            next_nonspace_is(c, '(')) {
            return kw;
        }
        return TK_IDENT;
    default:
        return TK_IDENT;
    }
}

/* 返回从当前位置起的标点长度（1 或 2）；非标点返回 0。 */
static size_t punct_len(const Cursor *c)
{
    char a = peek(c);
    char b = peek2(c);

    switch (a) {
    case '-':
        return (b == '>') ? 2u : 1u;
    case ':':
        return (b == ':') ? 2u : 1u;
    case '=':
        return (b == '=') ? 2u : 1u;
    case '!':
        return (b == '=') ? 2u : 1u;
    case '<':
        return (b == '=' || b == '<') ? 2u : 1u;
    case '>':
        return (b == '=' || b == '>') ? 2u : 1u;
    case '&':
        return (b == '&') ? 2u : 1u;
    case '|':
        return (b == '|') ? 2u : 1u;
    case '(':
    case ')':
    case '{':
    case '}':
    case '[':
    case ']':
    case ';':
    case ',':
    case '.':
    case '+':
    case '*':
    case '/':
    case '%':
    case '^':
    case '~':
    case '?':
        return 1u;
    default:
        return 0u;
    }
}

/*
 * cl$ 转义：`cl$<kw>` 无条件产出 TK_IDENT（与位置无关，优先于上下文规则），
 * begin/len/line/col 均指向去掉前缀后的裸词。其它 `ident$...`（含 cl$ 后
 * 不是 4 个关键字拼写之一，如 cl$unsafe）报 E004，位置为 '$' 前标识符的起点
 * （即 t 的起点）。t 为刚扫描完的标识符，c 停在 '$' 上。
 */
static ScanTok scan_escape(Cursor *c, ScanTok t)
{
    int is_cl = (t.len == 2u && memcmp(t.begin, "cl", 2u) == 0);
    unsigned word_line;
    unsigned word_col;
    const char *word;
    size_t word_len;

    advance(c); /* '$' */
    word_line = c->line;
    word_col = c->col;
    word = c->data + c->pos;
    while (!at_end(c) && is_ident_char(peek(c))) {
        advance(c);
    }
    word_len = (size_t)(c->data + c->pos - word);

    if (!is_cl || word_kind(word, word_len) == TK_IDENT) {
        t.err_code = ERR_ESCAPE; /* E004 */
        return t;
    }
    t.kind = TK_IDENT;
    t.begin = word;
    t.len = word_len;
    t.line = word_line;
    t.col = word_col;
    return t;
}

/* 扫描下一个 token；出错时 err_code != 0（位置与语义见文件头注释）。 */
static ScanTok scan_next(Cursor *c, const LexCtx *x)
{
    ScanTok t;
    ErrAt e = skip_ws_and_comments(c);
    size_t start;

    t.kind = TK_EOF;
    t.begin = NULL;
    t.len = 0u;
    t.err_code = 0;

    if (e.err_code != 0) {
        t.err_code = e.err_code;
        t.line = e.line;
        t.col = e.col;
        return t;
    }

    t.line = c->line;
    t.col = c->col;
    start = c->pos;

    if (at_end(c)) {
        return t; /* TK_EOF */
    }
    t.begin = c->data + start;

    if (is_ident_start(peek(c))) {
        while (!at_end(c) && is_ident_char(peek(c))) {
            advance(c);
        }
        t.len = c->pos - start;
        if (!at_end(c) && peek(c) == '$') {
            return scan_escape(c, t); /* 转义优先于上下文关键字规则 */
        }
        t.kind = ident_kind(t.begin, t.len, x, c);
        return t;
    }

    if (is_digit(peek(c))) { /* M0 仅十进制整数 */
        while (!at_end(c) && is_digit(peek(c))) {
            advance(c);
        }
        t.len = c->pos - start;
        t.kind = TK_INT;
        return t;
    }

    if (peek(c) == '"') { /* 字符串字面量：单行，支持 \n \t \\ \" \' \0 转义 */
        advance(c);       /* 开引号 */
        for (;;) {
            char ch;

            if (at_end(c) || peek(c) == '\n') {
                t.err_code = ERR_STRING; /* E002：未终止字符串 */
                return t;
            }
            ch = peek(c);
            if (ch == '"') {
                advance(c); /* 闭引号 */
                t.len = c->pos - start;
                t.kind = TK_STR;
                return t;
            }
            if (ch == '\\') {
                advance(c); /* 反斜杠 */
                if (at_end(c) || peek(c) == '\n') {
                    t.err_code = ERR_STRING; /* 转义体被行尾/EOF 截断 */
                    return t;
                }
                advance(c); /* 转义体原样保留，由后续阶段解释 */
                continue;
            }
            advance(c);
        }
    }

    {
        size_t pl = punct_len(c);
        if (pl > 0u) {
            size_t k;
            for (k = 0u; k < pl; k++) {
                advance(c);
            }
            t.len = pl;
            t.kind = TK_PUNCT;
            return t;
        }
    }

    t.err_code = ERR_CHAR; /* E003：非法字符 */
    return t;
}

/*
 * 两遍扫描：第一遍只计数并捕获错误，第二遍按同样顺序填充 arena 数组。
 * 扫描是确定性的，第二遍不会出错；这样无需 arena 扩容也无需预估上界。
 * 两遍各自从 lex_ctx_init 开始推进上下文，保证判定完全一致。
 */
LexResult cl_lex(Src src, Arena *a)
{
    LexResult r;
    Cursor c;
    LexCtx x;
    size_t count = 0u;
    size_t i;
    Token *items;

    r.items = NULL;
    r.len = 0u;
    r.has_err = 0;
    r.err_line = 0u;
    r.err_col = 0u;
    r.err_code = 0;

    x = lex_ctx_init();
    c = cursor_make(src);
    for (;;) {
        ScanTok t = scan_next(&c, &x);
        if (t.err_code != 0) {
            r.has_err = 1;
            r.err_line = t.line;
            r.err_col = t.col;
            r.err_code = t.err_code;
            return r;
        }
        count++;
        if (t.kind == TK_EOF) {
            break;
        }
        x = lex_ctx_after(x, &t);
    }

    if (count > SIZE_MAX / sizeof(Token)) {
        cl_panic("lex: too many tokens (%zu)", count);
    }
    items = (Token *)arena_alloc(a, count * sizeof(Token), _Alignof(Token));
    if (items == NULL) {
        cl_panic("lex: arena exhausted (%zu tokens)", count);
    }

    x = lex_ctx_init(); /* 第二遍：与第一遍完全相同的上下文推进 */
    c = cursor_make(src);
    for (i = 0u; i < count; i++) {
        ScanTok t = scan_next(&c, &x);
        items[i].kind = t.kind;
        items[i].begin = t.begin;
        items[i].len = t.len;
        items[i].line = t.line;
        items[i].col = t.col;
        x = lex_ctx_after(x, &t);
    }

    r.items = items;
    r.len = count;
    return r;
}
