/*
 * tests/lex_test.c —— M0 词法器单测（独立编译，不链接 driver）。
 *
 * 纯断言式：任何不符 fprintf 到 stderr 并以非零退出；
 * 全部通过时打印 "lex_test: ok"。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "clc_rt.h"
#include "lex/lexer.h"
#include "lex/token.h"
#include "util/arena.h"

typedef struct {
    int checks;
    int failures;
} CheckState;

typedef struct {
    TkKind kind;
    const char *text;
    unsigned line;
    unsigned col;
} ExpTok;

/* 只核对种类与文本的期望（行列跟踪由 kSample 覆盖）。 */
typedef struct {
    TkKind kind;
    const char *text;
} ExpSeq;

/*
 * 内置样本：import/关键字/字符串/行注释/块注释/多字符标点/行列跟踪。
 * 四个上下文关键字都出现在真正的关键字位置（plans/01 §1.2）：
 * 第 2 行 import 在顶层 BOF；第 3 行 owned 在 ';' 之后、raw 紧跟 owned、
 * move 在 '=' 之后且后接 '('、第二个 raw 在 ';' 之后。
 */
static const char *kSample =
    "// header comment\n"
    "import core;\n"
    "owned raw p; q = move(q); raw { }\n"
    "int x = 42; /* mid */ y = x;\n"
    "core::println(\"a\\tb\\n\");\n"
    "p->next == q != r <= s >= t && u || v << w >> z;\n"
    "ok? yes : no;\n";

static const ExpTok kExpected[] = {
    { TK_KW_IMPORT, "import", 2, 1 },
    { TK_IDENT, "core", 2, 8 },
    { TK_PUNCT, ";", 2, 12 },

    { TK_KW_OWNED, "owned", 3, 1 },
    { TK_KW_RAW, "raw", 3, 7 },
    { TK_IDENT, "p", 3, 11 },
    { TK_PUNCT, ";", 3, 12 },
    { TK_IDENT, "q", 3, 14 },
    { TK_PUNCT, "=", 3, 16 },
    { TK_KW_MOVE, "move", 3, 18 },
    { TK_PUNCT, "(", 3, 22 },
    { TK_IDENT, "q", 3, 23 },
    { TK_PUNCT, ")", 3, 24 },
    { TK_PUNCT, ";", 3, 25 },
    { TK_KW_RAW, "raw", 3, 27 },
    { TK_PUNCT, "{", 3, 31 },
    { TK_PUNCT, "}", 3, 33 },

    { TK_IDENT, "int", 4, 1 },
    { TK_IDENT, "x", 4, 5 },
    { TK_PUNCT, "=", 4, 7 },
    { TK_INT, "42", 4, 9 },
    { TK_PUNCT, ";", 4, 11 },
    { TK_IDENT, "y", 4, 23 },
    { TK_PUNCT, "=", 4, 25 },
    { TK_IDENT, "x", 4, 27 },
    { TK_PUNCT, ";", 4, 28 },

    { TK_IDENT, "core", 5, 1 },
    { TK_PUNCT, "::", 5, 5 },
    { TK_IDENT, "println", 5, 7 },
    { TK_PUNCT, "(", 5, 14 },
    { TK_STR, "\"a\\tb\\n\"", 5, 15 },
    { TK_PUNCT, ")", 5, 23 },
    { TK_PUNCT, ";", 5, 24 },

    { TK_IDENT, "p", 6, 1 },
    { TK_PUNCT, "->", 6, 2 },
    { TK_IDENT, "next", 6, 4 },
    { TK_PUNCT, "==", 6, 9 },
    { TK_IDENT, "q", 6, 12 },
    { TK_PUNCT, "!=", 6, 14 },
    { TK_IDENT, "r", 6, 17 },
    { TK_PUNCT, "<=", 6, 19 },
    { TK_IDENT, "s", 6, 22 },
    { TK_PUNCT, ">=", 6, 24 },
    { TK_IDENT, "t", 6, 27 },
    { TK_PUNCT, "&&", 6, 29 },
    { TK_IDENT, "u", 6, 32 },
    { TK_PUNCT, "||", 6, 34 },
    { TK_IDENT, "v", 6, 37 },
    { TK_PUNCT, "<<", 6, 39 },
    { TK_IDENT, "w", 6, 42 },
    { TK_PUNCT, ">>", 6, 44 },
    { TK_IDENT, "z", 6, 47 },
    { TK_PUNCT, ";", 6, 48 },

    { TK_IDENT, "ok", 7, 1 },
    { TK_PUNCT, "?", 7, 3 },
    { TK_IDENT, "yes", 7, 5 },
    { TK_PUNCT, ":", 7, 9 },
    { TK_IDENT, "no", 7, 11 },
    { TK_PUNCT, ";", 7, 13 },

    { TK_EOF, "", 8, 1 }
};

static const char *kind_name(TkKind k)
{
    switch (k) {
    case TK_EOF:
        return "TK_EOF";
    case TK_IDENT:
        return "TK_IDENT";
    case TK_KW_OWNED:
        return "TK_KW_OWNED";
    case TK_KW_MOVE:
        return "TK_KW_MOVE";
    case TK_KW_IMPORT:
        return "TK_KW_IMPORT";
    case TK_KW_RAW:
        return "TK_KW_RAW";
    case TK_INT:
        return "TK_INT";
    case TK_STR:
        return "TK_STR";
    case TK_PUNCT:
        return "TK_PUNCT";
    default:
        return "TK_UNKNOWN";
    }
}

static void check(CheckState *st, int cond, const char *what)
{
    st->checks++;
    if (!cond) {
        st->failures++;
        fprintf(stderr, "FAIL: %s\n", what);
    }
}

static void check_tok(CheckState *st, size_t i, const Token *tok, const ExpTok *want)
{
    int text_ok;
    int ok;

    text_ok = (tok->len == strlen(want->text)) &&
              (tok->len == 0u ||
               (tok->begin != NULL && memcmp(tok->begin, want->text, tok->len) == 0));
    ok = (tok->kind == want->kind) && text_ok &&
         (tok->line == want->line) && (tok->col == want->col);

    st->checks++;
    if (!ok) {
        st->failures++;
        fprintf(stderr,
                "FAIL: token #%zu: want %s \"%s\" at %u:%u, got %s len=%zu at %u:%u\n",
                i, kind_name(want->kind), want->text, want->line, want->col,
                kind_name(tok->kind), tok->len, tok->line, tok->col);
    }
}

static void test_sample(CheckState *st)
{
    enum { ARENA_CAP = 1u << 16 };
    unsigned char *buf = (unsigned char *)cl_alloc(ARENA_CAP);
    Arena arena = arena_make(buf, (size_t)ARENA_CAP);
    Src src;
    LexResult r;
    size_t nexp = sizeof(kExpected) / sizeof(kExpected[0]);
    size_t i;

    src.data = kSample;
    src.len = strlen(kSample);
    src.path = "sample.cl";

    r = cl_lex(src, &arena);

    check(st, r.has_err == 0, "sample: has_err == 0");
    if (r.has_err != 0) {
        fprintf(stderr, "sample: unexpected E00%d at %u:%u\n", r.err_code, r.err_line, r.err_col);
        cl_free(buf);
        return;
    }

    check(st, r.len == nexp, "sample: token count");
    if (r.len == nexp) {
        for (i = 0; i < nexp; i++) {
            check_tok(st, i, &r.items[i], &kExpected[i]);
        }
    } else {
        fprintf(stderr, "sample: want %zu tokens, got %zu\n", nexp, r.len);
    }

    cl_free(buf);
}

/* 按序核对 kind 与文本；exp 为含结尾 TK_EOF 的完整期望序列。 */
static void test_seq(CheckState *st, const char *label, const char *text,
                     const ExpSeq *exp, size_t nexp)
{
    enum { ARENA_CAP = 1u << 13 };
    unsigned char buf[ARENA_CAP];
    Arena arena = arena_make(buf, (size_t)ARENA_CAP);
    Src src;
    LexResult r;
    size_t i;
    char what[160];

    src.data = text;
    src.len = strlen(text);
    src.path = "seq.cl";

    r = cl_lex(src, &arena);

    snprintf(what, sizeof(what), "%s: has_err == 0", label);
    check(st, r.has_err == 0, what);
    if (r.has_err != 0) {
        fprintf(stderr, "%s: unexpected E00%d at %u:%u\n", label, r.err_code, r.err_line,
                r.err_col);
        return;
    }

    snprintf(what, sizeof(what), "%s: token count == %zu", label, nexp);
    check(st, r.len == nexp, what);
    if (r.len != nexp) {
        fprintf(stderr, "%s: want %zu tokens (incl. EOF), got %zu\n", label, nexp, r.len);
        return;
    }

    for (i = 0u; i < nexp; i++) {
        const Token *tok = &r.items[i];
        int text_ok = (tok->len == strlen(exp[i].text)) &&
                      (tok->len == 0u ||
                       (tok->begin != NULL &&
                        memcmp(tok->begin, exp[i].text, tok->len) == 0));
        snprintf(what, sizeof(what), "%s: token #%zu is %s \"%s\"", label, i,
                 kind_name(exp[i].kind), exp[i].text);
        check(st, tok->kind == exp[i].kind && text_ok, what);
        if (tok->kind != exp[i].kind || !text_ok) {
            fprintf(stderr, "  got %s len=%zu at %u:%u\n", kind_name(tok->kind), tok->len,
                    tok->line, tok->col);
        }
    }
}

/* test_seq 的便捷包装：期望序列以复合字面量给出，须以 { TK_EOF, "" } 结尾。 */
#define TEST_SEQ(st, label, text, ...)                                                \
    do {                                                                              \
        const ExpSeq exp__[] = { __VA_ARGS__ };                                       \
        test_seq((st), (label), (text), exp__, sizeof(exp__) / sizeof(exp__[0]));     \
    } while (0)

/* cl$ 转义：无条件产出 TK_IDENT，begin/len/line/col 均指向去掉前缀后的裸词。 */
static void test_escape(CheckState *st)
{
    static const char text[] = "  cl$owned cl$move";
    unsigned char buf[256];
    Arena arena = arena_make(buf, sizeof(buf));
    Src src;
    LexResult r;

    src.data = text;
    src.len = strlen(text);
    src.path = "escape.cl";

    r = cl_lex(src, &arena);
    check(st, r.has_err == 0, "escape: has_err == 0");
    if (r.has_err != 0) {
        fprintf(stderr, "escape: unexpected E00%d at %u:%u\n", r.err_code, r.err_line, r.err_col);
        return;
    }
    check(st, r.len == 3u, "escape: 2 tokens + EOF");
    if (r.len != 3u) {
        return;
    }

    check(st, r.items[0].kind == TK_IDENT, "escape: cl$owned is TK_IDENT");
    check(st, r.items[0].begin == text + 5, "escape: cl$owned begin points at bare word");
    check(st, r.items[0].len == 5u, "escape: cl$owned len == 5");
    check(st, r.items[0].line == 1u && r.items[0].col == 6u, "escape: cl$owned at 1:6");
    check(st, r.items[0].begin != NULL && memcmp(r.items[0].begin, "owned", 5u) == 0,
          "escape: cl$owned text is \"owned\"");

    check(st, r.items[1].kind == TK_IDENT, "escape: cl$move is TK_IDENT");
    check(st, r.items[1].begin == text + 14, "escape: cl$move begin points at bare word");
    check(st, r.items[1].len == 4u, "escape: cl$move len == 4");
    check(st, r.items[1].line == 1u && r.items[1].col == 15u, "escape: cl$move at 1:15");
    check(st, r.items[1].begin != NULL && memcmp(r.items[1].begin, "move", 4u) == 0,
          "escape: cl$move text is \"move\"");
}

/*
 * 上下文关键字在"标识符位置"必须是 TK_IDENT（casml 是 C 超集，plans/01 §1.2）：
 * 变量名 / 函数名 / 成员名 / 语句起始的调用 / 运算符之后 / 模块路径分量等。
 */
static void test_contextual_ident(CheckState *st)
{
    /* prev 是标识符：变量名 import / owned / unsafe */
    TEST_SEQ(st, "var named import/owned/unsafe",
             "int import = 0; int owned = 1; int unsafe = 2;",
             { TK_IDENT, "int" }, { TK_IDENT, "import" }, { TK_PUNCT, "=" }, { TK_INT, "0" },
             { TK_PUNCT, ";" },
             { TK_IDENT, "int" }, { TK_IDENT, "owned" }, { TK_PUNCT, "=" }, { TK_INT, "1" },
             { TK_PUNCT, ";" },
             { TK_IDENT, "int" }, { TK_IDENT, "unsafe" }, { TK_PUNCT, "=" }, { TK_INT, "2" },
             { TK_PUNCT, ";" },
             { TK_EOF, "" });

    /* prev 是标识符：函数名（static void raw(void) 风格） */
    TEST_SEQ(st, "function named raw/owned/unsafe",
             "static void raw(void) { } int owned(void) { } void unsafe(void) { }",
             { TK_IDENT, "static" }, { TK_IDENT, "void" }, { TK_IDENT, "raw" },
             { TK_PUNCT, "(" }, { TK_IDENT, "void" }, { TK_PUNCT, ")" },
             { TK_PUNCT, "{" }, { TK_PUNCT, "}" },
             { TK_IDENT, "int" }, { TK_IDENT, "owned" }, { TK_PUNCT, "(" },
             { TK_IDENT, "void" }, { TK_PUNCT, ")" }, { TK_PUNCT, "{" }, { TK_PUNCT, "}" },
             { TK_IDENT, "void" }, { TK_IDENT, "unsafe" }, { TK_PUNCT, "(" },
             { TK_IDENT, "void" }, { TK_PUNCT, ")" }, { TK_PUNCT, "{" }, { TK_PUNCT, "}" },
             { TK_EOF, "" });

    /* 成员访问 p->move、n.raw：prev 是 "->" / "."，不在任何规则集合内 */
    TEST_SEQ(st, "member access",
             "p->move; n.raw; q.move; s.owned; t.unsafe; u.import; p->raw; p->unsafe;",
             { TK_IDENT, "p" }, { TK_PUNCT, "->" }, { TK_IDENT, "move" }, { TK_PUNCT, ";" },
             { TK_IDENT, "n" }, { TK_PUNCT, "." }, { TK_IDENT, "raw" }, { TK_PUNCT, ";" },
             { TK_IDENT, "q" }, { TK_PUNCT, "." }, { TK_IDENT, "move" }, { TK_PUNCT, ";" },
             { TK_IDENT, "s" }, { TK_PUNCT, "." }, { TK_IDENT, "owned" }, { TK_PUNCT, ";" },
             { TK_IDENT, "t" }, { TK_PUNCT, "." }, { TK_IDENT, "unsafe" }, { TK_PUNCT, ";" },
             { TK_IDENT, "u" }, { TK_PUNCT, "." }, { TK_IDENT, "import" }, { TK_PUNCT, ";" },
             { TK_IDENT, "p" }, { TK_PUNCT, "->" }, { TK_IDENT, "raw" }, { TK_PUNCT, ";" },
             { TK_IDENT, "p" }, { TK_PUNCT, "->" }, { TK_IDENT, "unsafe" }, { TK_PUNCT, ";" },
             { TK_EOF, "" });

    /* 语句起始的调用 move(p);：prev ∈ { BOF, '{', ')', 标识符 }，都不满足 move 规则 */
    TEST_SEQ(st, "statement-start move()",
             "move(p); { move(q); } if (x) move(y); else move(z);",
             { TK_IDENT, "move" }, { TK_PUNCT, "(" }, { TK_IDENT, "p" }, { TK_PUNCT, ")" },
             { TK_PUNCT, ";" },
             { TK_PUNCT, "{" }, { TK_IDENT, "move" }, { TK_PUNCT, "(" }, { TK_IDENT, "q" },
             { TK_PUNCT, ")" }, { TK_PUNCT, ";" }, { TK_PUNCT, "}" },
             { TK_IDENT, "if" }, { TK_PUNCT, "(" }, { TK_IDENT, "x" }, { TK_PUNCT, ")" },
             { TK_IDENT, "move" }, { TK_PUNCT, "(" }, { TK_IDENT, "y" }, { TK_PUNCT, ")" },
             { TK_PUNCT, ";" },
             { TK_IDENT, "else" },
             { TK_IDENT, "move" }, { TK_PUNCT, "(" }, { TK_IDENT, "z" }, { TK_PUNCT, ")" },
             { TK_PUNCT, ";" },
             { TK_EOF, "" });

    /* move 后不是 '('，或 prev 不在 { '=', '(', ',', return } 内：仍是标识符 */
    TEST_SEQ(st, "move without call shape",
             "x = move; x = y + move(z); x == move(z); int move = 0; x = move [0];",
             { TK_IDENT, "x" }, { TK_PUNCT, "=" }, { TK_IDENT, "move" }, { TK_PUNCT, ";" },
             { TK_IDENT, "x" }, { TK_PUNCT, "=" }, { TK_IDENT, "y" }, { TK_PUNCT, "+" },
             { TK_IDENT, "move" }, { TK_PUNCT, "(" }, { TK_IDENT, "z" }, { TK_PUNCT, ")" },
             { TK_PUNCT, ";" },
             { TK_IDENT, "x" }, { TK_PUNCT, "==" }, { TK_IDENT, "move" }, { TK_PUNCT, "(" },
             { TK_IDENT, "z" }, { TK_PUNCT, ")" }, { TK_PUNCT, ";" },
             { TK_IDENT, "int" }, { TK_IDENT, "move" }, { TK_PUNCT, "=" }, { TK_INT, "0" },
             { TK_PUNCT, ";" },
             { TK_IDENT, "x" }, { TK_PUNCT, "=" }, { TK_IDENT, "move" }, { TK_PUNCT, "[" },
             { TK_INT, "0" }, { TK_PUNCT, "]" }, { TK_PUNCT, ";" },
             { TK_EOF, "" });

    /* import 不在顶层（花括号深度 > 0）或 prev 不对：都是标识符 */
    TEST_SEQ(st, "import not at top level",
             "int main(void) { import = 0; } int main(void) { int a; import core; } "
             "int import; x = import; f(import); core::import;",
             { TK_IDENT, "int" }, { TK_IDENT, "main" }, { TK_PUNCT, "(" }, { TK_IDENT, "void" },
             { TK_PUNCT, ")" }, { TK_PUNCT, "{" }, { TK_IDENT, "import" }, { TK_PUNCT, "=" },
             { TK_INT, "0" }, { TK_PUNCT, ";" }, { TK_PUNCT, "}" },
             { TK_IDENT, "int" }, { TK_IDENT, "main" }, { TK_PUNCT, "(" }, { TK_IDENT, "void" },
             { TK_PUNCT, ")" }, { TK_PUNCT, "{" }, { TK_IDENT, "int" }, { TK_IDENT, "a" },
             { TK_PUNCT, ";" }, { TK_IDENT, "import" }, { TK_IDENT, "core" }, { TK_PUNCT, ";" },
             { TK_PUNCT, "}" },
             { TK_IDENT, "int" }, { TK_IDENT, "import" }, { TK_PUNCT, ";" },
             { TK_IDENT, "x" }, { TK_PUNCT, "=" }, { TK_IDENT, "import" }, { TK_PUNCT, ";" },
             { TK_IDENT, "f" }, { TK_PUNCT, "(" }, { TK_IDENT, "import" }, { TK_PUNCT, ")" },
             { TK_PUNCT, ";" },
             { TK_IDENT, "core" }, { TK_PUNCT, "::" }, { TK_IDENT, "import" }, { TK_PUNCT, ";" },
             { TK_EOF, "" });

    /* owned / raw 不在声明位置（注意 prev 为 '(' 或 ',' 时按规则仍是关键字） */
    TEST_SEQ(st, "owned/raw not in declaration position",
             "int owned = 0; int raw = 0; x = owned; x = raw; f(&owned); n.raw; p->owned; "
             "struct owned x; int a[owned]; core::raw::owned; owned_ raw;",
             { TK_IDENT, "int" }, { TK_IDENT, "owned" }, { TK_PUNCT, "=" }, { TK_INT, "0" },
             { TK_PUNCT, ";" },
             { TK_IDENT, "int" }, { TK_IDENT, "raw" }, { TK_PUNCT, "=" }, { TK_INT, "0" },
             { TK_PUNCT, ";" },
             { TK_IDENT, "x" }, { TK_PUNCT, "=" }, { TK_IDENT, "owned" }, { TK_PUNCT, ";" },
             { TK_IDENT, "x" }, { TK_PUNCT, "=" }, { TK_IDENT, "raw" }, { TK_PUNCT, ";" },
             { TK_IDENT, "f" }, { TK_PUNCT, "(" }, { TK_PUNCT, "&" }, { TK_IDENT, "owned" },
             { TK_PUNCT, ")" }, { TK_PUNCT, ";" },
             { TK_IDENT, "n" }, { TK_PUNCT, "." }, { TK_IDENT, "raw" }, { TK_PUNCT, ";" },
             { TK_IDENT, "p" }, { TK_PUNCT, "->" }, { TK_IDENT, "owned" }, { TK_PUNCT, ";" },
             { TK_IDENT, "struct" }, { TK_IDENT, "owned" }, { TK_IDENT, "x" }, { TK_PUNCT, ";" },
             { TK_IDENT, "int" }, { TK_IDENT, "a" }, { TK_PUNCT, "[" }, { TK_IDENT, "owned" },
             { TK_PUNCT, "]" }, { TK_PUNCT, ";" },
             { TK_IDENT, "core" }, { TK_PUNCT, "::" }, { TK_IDENT, "raw" }, { TK_PUNCT, "::" },
             { TK_IDENT, "owned" }, { TK_PUNCT, ";" },
             { TK_IDENT, "owned_" }, { TK_IDENT, "raw" }, { TK_PUNCT, ";" },
             { TK_EOF, "" });

    /*
     * unsafe 已不是关键字（ADR-012），任何位置都是标识符：
     * 保留原"不在语句起始"用例，期望全是 TK_IDENT（现在恒真）。
     */
    TEST_SEQ(st, "unsafe is ident at every position",
             "int unsafe = 0; x = unsafe; f(unsafe); n.unsafe; p->unsafe; core::unsafe; "
             "unsafe_ = 1; x == unsafe; cond ? unsafe : b;",
             { TK_IDENT, "int" }, { TK_IDENT, "unsafe" }, { TK_PUNCT, "=" }, { TK_INT, "0" },
             { TK_PUNCT, ";" },
             { TK_IDENT, "x" }, { TK_PUNCT, "=" }, { TK_IDENT, "unsafe" }, { TK_PUNCT, ";" },
             { TK_IDENT, "f" }, { TK_PUNCT, "(" }, { TK_IDENT, "unsafe" }, { TK_PUNCT, ")" },
             { TK_PUNCT, ";" },
             { TK_IDENT, "n" }, { TK_PUNCT, "." }, { TK_IDENT, "unsafe" }, { TK_PUNCT, ";" },
             { TK_IDENT, "p" }, { TK_PUNCT, "->" }, { TK_IDENT, "unsafe" }, { TK_PUNCT, ";" },
             { TK_IDENT, "core" }, { TK_PUNCT, "::" }, { TK_IDENT, "unsafe" }, { TK_PUNCT, ";" },
             { TK_IDENT, "unsafe_" }, { TK_PUNCT, "=" }, { TK_INT, "1" }, { TK_PUNCT, ";" },
             { TK_IDENT, "x" }, { TK_PUNCT, "==" }, { TK_IDENT, "unsafe" }, { TK_PUNCT, ";" },
             { TK_IDENT, "cond" }, { TK_PUNCT, "?" }, { TK_IDENT, "unsafe" }, { TK_PUNCT, ":" },
             { TK_IDENT, "b" }, { TK_PUNCT, ";" },
             { TK_EOF, "" });
}

/* 上下文关键字在真正的关键字位置必须是 TK_KW_*（plans/01 §1.2）。 */
static void test_contextual_keyword(CheckState *st)
{
    /* move：prev ∈ { '=', '(', ',', return } 且其后第一个非空白字符为 '(' */
    TEST_SEQ(st, "move keyword",
             "x = move(q); return move(r); f(move(a), move(b)); x = move \n\t (q);",
             { TK_IDENT, "x" }, { TK_PUNCT, "=" }, { TK_KW_MOVE, "move" }, { TK_PUNCT, "(" },
             { TK_IDENT, "q" }, { TK_PUNCT, ")" }, { TK_PUNCT, ";" },
             { TK_IDENT, "return" }, { TK_KW_MOVE, "move" }, { TK_PUNCT, "(" },
             { TK_IDENT, "r" }, { TK_PUNCT, ")" }, { TK_PUNCT, ";" },
             { TK_IDENT, "f" }, { TK_PUNCT, "(" }, { TK_KW_MOVE, "move" }, { TK_PUNCT, "(" },
             { TK_IDENT, "a" }, { TK_PUNCT, ")" }, { TK_PUNCT, "," },
             { TK_KW_MOVE, "move" }, { TK_PUNCT, "(" }, { TK_IDENT, "b" }, { TK_PUNCT, ")" },
             { TK_PUNCT, ")" }, { TK_PUNCT, ";" },
             { TK_IDENT, "x" }, { TK_PUNCT, "=" }, { TK_KW_MOVE, "move" }, { TK_PUNCT, "(" },
             { TK_IDENT, "q" }, { TK_PUNCT, ")" }, { TK_PUNCT, ";" },
             { TK_EOF, "" });

    /* import：depth == 0 且 prev ∈ { BOF, ';', '}' } */
    TEST_SEQ(st, "import keyword",
             "import core; import net::tcp; int f(void) { } import x;",
             { TK_KW_IMPORT, "import" }, { TK_IDENT, "core" }, { TK_PUNCT, ";" },
             { TK_KW_IMPORT, "import" }, { TK_IDENT, "net" }, { TK_PUNCT, "::" },
             { TK_IDENT, "tcp" }, { TK_PUNCT, ";" },
             { TK_IDENT, "int" }, { TK_IDENT, "f" }, { TK_PUNCT, "(" }, { TK_IDENT, "void" },
             { TK_PUNCT, ")" }, { TK_PUNCT, "{" }, { TK_PUNCT, "}" },
             { TK_KW_IMPORT, "import" }, { TK_IDENT, "x" }, { TK_PUNCT, ";" },
             { TK_EOF, "" });

    /* owned / raw：prev ∈ { BOF, owned, raw, ';', '{', '}', '(', ',', ':', ']' } */
    TEST_SEQ(st, "owned/raw keyword",
             "owned int x; raw int *p; { raw int y; } (owned int *) "
             "f(raw int *a, owned int *b); [[noreturn]] owned int g(void); case 1: owned int z;",
             { TK_KW_OWNED, "owned" }, { TK_IDENT, "int" }, { TK_IDENT, "x" }, { TK_PUNCT, ";" },
             { TK_KW_RAW, "raw" }, { TK_IDENT, "int" }, { TK_PUNCT, "*" }, { TK_IDENT, "p" },
             { TK_PUNCT, ";" },
             { TK_PUNCT, "{" }, { TK_KW_RAW, "raw" }, { TK_IDENT, "int" }, { TK_IDENT, "y" },
             { TK_PUNCT, ";" }, { TK_PUNCT, "}" },
             { TK_PUNCT, "(" }, { TK_KW_OWNED, "owned" }, { TK_IDENT, "int" },
             { TK_PUNCT, "*" }, { TK_PUNCT, ")" },
             { TK_IDENT, "f" }, { TK_PUNCT, "(" }, { TK_KW_RAW, "raw" }, { TK_IDENT, "int" },
             { TK_PUNCT, "*" }, { TK_IDENT, "a" }, { TK_PUNCT, "," },
             { TK_KW_OWNED, "owned" }, { TK_IDENT, "int" }, { TK_PUNCT, "*" },
             { TK_IDENT, "b" }, { TK_PUNCT, ")" }, { TK_PUNCT, ";" },
             { TK_PUNCT, "[" }, { TK_PUNCT, "[" }, { TK_IDENT, "noreturn" }, { TK_PUNCT, "]" },
             { TK_PUNCT, "]" },
             { TK_KW_OWNED, "owned" }, { TK_IDENT, "int" }, { TK_IDENT, "g" },
             { TK_PUNCT, "(" }, { TK_IDENT, "void" }, { TK_PUNCT, ")" }, { TK_PUNCT, ";" },
             { TK_IDENT, "case" }, { TK_INT, "1" }, { TK_PUNCT, ":" },
             { TK_KW_OWNED, "owned" }, { TK_IDENT, "int" }, { TK_IDENT, "z" }, { TK_PUNCT, ";" },
             { TK_EOF, "" });

    /*
     * raw 与 owned 互相紧跟。unsafe 已按 ADR-012 取消为关键字：保留它在 BOF /
     * ';' / '{' / ':' 之后的出现处作回归断言——取消后任何位置都是 TK_IDENT。
     */
    TEST_SEQ(st, "raw owned / unsafe is ident everywhere",
             "raw owned u8 *b; unsafe { } { unsafe { } } x = 1; unsafe { } case 1: unsafe { }",
             { TK_KW_RAW, "raw" }, { TK_KW_OWNED, "owned" }, { TK_IDENT, "u8" },
             { TK_PUNCT, "*" }, { TK_IDENT, "b" }, { TK_PUNCT, ";" },
             { TK_IDENT, "unsafe" }, { TK_PUNCT, "{" }, { TK_PUNCT, "}" },
             { TK_PUNCT, "{" }, { TK_IDENT, "unsafe" }, { TK_PUNCT, "{" },
             { TK_PUNCT, "}" }, { TK_PUNCT, "}" },
             { TK_IDENT, "x" }, { TK_PUNCT, "=" }, { TK_INT, "1" }, { TK_PUNCT, ";" },
             { TK_IDENT, "unsafe" }, { TK_PUNCT, "{" }, { TK_PUNCT, "}" },
             { TK_IDENT, "case" }, { TK_INT, "1" }, { TK_PUNCT, ":" },
             { TK_IDENT, "unsafe" }, { TK_PUNCT, "{" }, { TK_PUNCT, "}" },
             { TK_EOF, "" });

    /* 转义优先于上下文规则：cl$xxx 在任何位置都是 TK_IDENT；裸的 cl 是普通标识符 */
    TEST_SEQ(st, "escape beats context",
             "x = cl$move(q); ; cl$import; { cl$owned int y; } cl$raw owned int z; "
             "cl cl$owned; cl2 cl;",
             { TK_IDENT, "x" }, { TK_PUNCT, "=" }, { TK_IDENT, "move" }, { TK_PUNCT, "(" },
             { TK_IDENT, "q" }, { TK_PUNCT, ")" }, { TK_PUNCT, ";" },
             { TK_PUNCT, ";" }, { TK_IDENT, "import" }, { TK_PUNCT, ";" },
             { TK_PUNCT, "{" }, { TK_IDENT, "owned" }, { TK_IDENT, "int" }, { TK_IDENT, "y" },
             { TK_PUNCT, ";" }, { TK_PUNCT, "}" },
             { TK_IDENT, "raw" }, { TK_IDENT, "owned" }, { TK_IDENT, "int" },
             { TK_IDENT, "z" }, { TK_PUNCT, ";" },
             { TK_IDENT, "cl" }, { TK_IDENT, "owned" }, { TK_PUNCT, ";" },
             { TK_IDENT, "cl2" }, { TK_IDENT, "cl" }, { TK_PUNCT, ";" },
             { TK_EOF, "" });
}

/*
 * 残余位置（plans/01 §1）：下列位置恰好命中上下文规则，词法默认判为关键字
 * （M1 起由语义阶段"标识符优先"兜底，需要不改名时用 cl$ 转义）；
 * 对照组是同一个词处于标识符位置时仍为 TK_IDENT。
 */
static void test_residual_positions(CheckState *st)
{
    /* owned / raw：prev 为 ','（实参 / 声明列表）时按规则是关键字 */
    TEST_SEQ(st, "residual: owned/raw after ','",
             "f(a, owned); f(a, raw); int a[3], owned;",
             { TK_IDENT, "f" }, { TK_PUNCT, "(" }, { TK_IDENT, "a" }, { TK_PUNCT, "," },
             { TK_KW_OWNED, "owned" }, { TK_PUNCT, ")" }, { TK_PUNCT, ";" },
             { TK_IDENT, "f" }, { TK_PUNCT, "(" }, { TK_IDENT, "a" }, { TK_PUNCT, "," },
             { TK_KW_RAW, "raw" }, { TK_PUNCT, ")" }, { TK_PUNCT, ";" },
             { TK_IDENT, "int" }, { TK_IDENT, "a" }, { TK_PUNCT, "[" }, { TK_INT, "3" },
             { TK_PUNCT, "]" }, { TK_PUNCT, "," }, { TK_KW_OWNED, "owned" }, { TK_PUNCT, ";" },
             { TK_EOF, "" });

    /* move：prev ∈ { ',', '=', return } 且后随 '(' */
    TEST_SEQ(st, "residual: move keyword positions",
             "f(a, move(b)); x = move(y); return move(r);",
             { TK_IDENT, "f" }, { TK_PUNCT, "(" }, { TK_IDENT, "a" }, { TK_PUNCT, "," },
             { TK_KW_MOVE, "move" }, { TK_PUNCT, "(" }, { TK_IDENT, "b" }, { TK_PUNCT, ")" },
             { TK_PUNCT, ")" }, { TK_PUNCT, ";" },
             { TK_IDENT, "x" }, { TK_PUNCT, "=" }, { TK_KW_MOVE, "move" }, { TK_PUNCT, "(" },
             { TK_IDENT, "y" }, { TK_PUNCT, ")" }, { TK_PUNCT, ";" },
             { TK_IDENT, "return" }, { TK_KW_MOVE, "move" }, { TK_PUNCT, "(" },
             { TK_IDENT, "r" }, { TK_PUNCT, ")" }, { TK_PUNCT, ";" },
             { TK_EOF, "" });

    /* 三元 ':' 之后、case 标签之后、顶层 '}' 之后的 import（depth == 0） */
    TEST_SEQ(st, "residual: owned/raw after ':' and import after '}'",
             "c ? a : owned; case 1: raw int z; struct S { int a; } import x;",
             { TK_IDENT, "c" }, { TK_PUNCT, "?" }, { TK_IDENT, "a" }, { TK_PUNCT, ":" },
             { TK_KW_OWNED, "owned" }, { TK_PUNCT, ";" },
             { TK_IDENT, "case" }, { TK_INT, "1" }, { TK_PUNCT, ":" },
             { TK_KW_RAW, "raw" }, { TK_IDENT, "int" }, { TK_IDENT, "z" }, { TK_PUNCT, ";" },
             { TK_IDENT, "struct" }, { TK_IDENT, "S" }, { TK_PUNCT, "{" }, { TK_IDENT, "int" },
             { TK_IDENT, "a" }, { TK_PUNCT, ";" }, { TK_PUNCT, "}" },
             { TK_KW_IMPORT, "import" }, { TK_IDENT, "x" }, { TK_PUNCT, ";" },
             { TK_EOF, "" });

    /* 对照：同词处于标识符位置（prev 是 '=' / 标识符，或 move 后不是 '('） */
    TEST_SEQ(st, "residual control: same words in ident positions",
             "x = owned; x = move; x = raw; c ? a : b;",
             { TK_IDENT, "x" }, { TK_PUNCT, "=" }, { TK_IDENT, "owned" }, { TK_PUNCT, ";" },
             { TK_IDENT, "x" }, { TK_PUNCT, "=" }, { TK_IDENT, "move" }, { TK_PUNCT, ";" },
             { TK_IDENT, "x" }, { TK_PUNCT, "=" }, { TK_IDENT, "raw" }, { TK_PUNCT, ";" },
             { TK_IDENT, "c" }, { TK_PUNCT, "?" }, { TK_IDENT, "a" }, { TK_PUNCT, ":" },
             { TK_IDENT, "b" }, { TK_PUNCT, ";" },
             { TK_EOF, "" });
}

/*
 * 注释间隔（plans/01 §1）：move 与其后 '(' 之间只允许空白；出现注释即打断
 * 判定，按标识符处理（C 兼容：`x = move 注释 (y);` 是对函数 move 的调用）。
 */
static void test_move_comment_gap(CheckState *st)
{
    TEST_SEQ(st, "move: whitespace-only gap keeps keyword",
             "x = move (y); x = move\n\t (y);",
             { TK_IDENT, "x" }, { TK_PUNCT, "=" }, { TK_KW_MOVE, "move" }, { TK_PUNCT, "(" },
             { TK_IDENT, "y" }, { TK_PUNCT, ")" }, { TK_PUNCT, ";" },
             { TK_IDENT, "x" }, { TK_PUNCT, "=" }, { TK_KW_MOVE, "move" }, { TK_PUNCT, "(" },
             { TK_IDENT, "y" }, { TK_PUNCT, ")" }, { TK_PUNCT, ";" },
             { TK_EOF, "" });

    TEST_SEQ(st, "move: block comment gap breaks keyword",
             "x = move /*c*/ (y);",
             { TK_IDENT, "x" }, { TK_PUNCT, "=" }, { TK_IDENT, "move" }, { TK_PUNCT, "(" },
             { TK_IDENT, "y" }, { TK_PUNCT, ")" }, { TK_PUNCT, ";" },
             { TK_EOF, "" });

    TEST_SEQ(st, "move: line comment gap breaks keyword",
             "x = move // c\n(y);",
             { TK_IDENT, "x" }, { TK_PUNCT, "=" }, { TK_IDENT, "move" }, { TK_PUNCT, "(" },
             { TK_IDENT, "y" }, { TK_PUNCT, ")" }, { TK_PUNCT, ";" },
             { TK_EOF, "" });
}

static void test_error(CheckState *st, const char *label, const char *text,
                       int code, unsigned line, unsigned col)
{
    unsigned char buf[256];
    Arena arena = arena_make(buf, sizeof(buf));
    Src src;
    LexResult r;
    char what[128];

    src.data = text;
    src.len = strlen(text);
    src.path = "error.cl";

    r = cl_lex(src, &arena);

    snprintf(what, sizeof(what), "%s: has_err != 0", label);
    check(st, r.has_err != 0, what);
    snprintf(what, sizeof(what), "%s: err_code == E00%d", label, code);
    check(st, r.err_code == code, what);
    snprintf(what, sizeof(what), "%s: err_line == %u", label, line);
    check(st, r.err_line == line, what);
    snprintf(what, sizeof(what), "%s: err_col == %u", label, col);
    check(st, r.err_col == col, what);
    snprintf(what, sizeof(what), "%s: items == NULL", label);
    check(st, r.items == NULL, what);
    snprintf(what, sizeof(what), "%s: len == 0", label);
    check(st, r.len == 0u, what);
}

int main(void)
{
    CheckState st;

    st.checks = 0;
    st.failures = 0;

    test_sample(&st);
    test_contextual_ident(&st);
    test_contextual_keyword(&st);
    test_residual_positions(&st);
    test_move_comment_gap(&st);
    test_escape(&st);

    test_error(&st, "unterminated block comment", "int x;\n/* never closed\nmore", 1, 2, 1);
    test_error(&st, "unterminated string", "x = \"abc", 2, 1, 5);
    test_error(&st, "invalid character", "int @;", 3, 1, 5);
    test_error(&st, "bare $ is still E003", "int $;", 3, 1, 5);

    /* E004：ident$ 后不是 4 个上下文关键字拼写之一，位置报转义序列起点 */
    test_error(&st, "bad escape cl$foo", "int cl$foo = 0;", 4, 1, 5);
    test_error(&st, "cl$unsafe is no longer a keyword", "int cl$unsafe = 0;", 4, 1, 5);
    test_error(&st, "bad escape cl$ at EOF", "int x;\ncl$", 4, 2, 1);
    test_error(&st, "escape on other identifier", "x = foo$bar;", 4, 1, 5);
    test_error(&st, "escape word must be exact spelling", "cl$owned_x", 4, 1, 1);

    printf("lex_test: %d checks, %d failures\n", st.checks, st.failures);
    if (st.failures != 0) {
        fprintf(stderr, "lex_test: FAILED\n");
        return 1;
    }
    printf("lex_test: ok\n");
    return 0;
}
