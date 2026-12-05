/*
 * keyword_compat.cl —— 回归用例：4 个上下文关键字作为普通 C 标识符。
 *
 * 依据 plans/01-language.md §1.2：casml 是 C 超集，import / owned / move / raw
 * 只在特定位置是关键字；作为变量名、函数名、成员名或语句起始的调用时必须是
 * 普通标识符。`unsafe` 已按 plans/07 ADR-012 取消为关键字：任何位置都是普通
 * 标识符，本文件继续把它用作变量名 / 实参。`clc check` 本文件必须成功（exit 0）。
 */
int import = 0;
int owned = 1;
int unsafe = 2;

struct slot {
    int move;
    int raw;
};

static int raw(int x) { return x + 1; }
static int move(int *a, int *b) { *a = *b; return 0; }

int main(void) {
    struct slot s;
    int x = 0;
    s.move = raw(x + owned);
    s.raw = import;
    move(&owned, &unsafe);
    import = s.move + s.raw;
    return import + owned + unsafe;
}
