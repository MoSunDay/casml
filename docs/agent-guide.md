# casml 编码速查（写给不了解 casml 的 AI/agent）

> 文档编号：docs/agent-guide　读者：第一次接触 casml 的人或 AI 代理　篇幅承诺：一页读完即可正确写 `.cl`
> 关系：本文是速查；语义权威在 `plans/01`，互操作权威在 `plans/02`，错误码权威在 `docs/compiler/errors.md`。

## 1. 一句话模型

**casml = C 的超集 + 4 个上下文标记词（`owned`/`move`/`import`/`raw`）+ 1 条资源规则。**

- 4 个词只在固定的语法位置才是关键字，其余一切位置仍是普通标识符——C 代码把 `move` 当函数名等用法不用改名。
- **核心不变式：无标记的指针都是借用，不拥有。** 所有权只可能来自 `owned` 标记；所以不带标记的 C 风格代码永远不会造成资源泄露。
- **重活全部由编译器承担**：`owned` 值的释放由编译器自动插入（全路径恰好一次、声明逆序），你不写 `free`；move/借用检查全部在编译期，运行时零成本。

## 2. 直接写 C 行不行？

| 代码类型 | 直接写 `.cl` | 说明 |
|---|---|---|
| 纯计算：栈变量、数组、struct、字符串、控制流、函数 | ✅ 原样编译运行 | casml 是 C 超集，声明符与表达式照 C |
| 调用返回指针的 C 函数（`malloc`/`fopen`/构造函数） | ❌ 编译错 E107 | 资源必须带标记进来，见 §4 |
| 解引用 `raw T*` | ❌ 编译错 E101 | 解引用下沉到 `.c` 文件 |
| 使用未赋值的局部变量 | ❌ 编译错 E102 | 无隐式零初始化，先赋值再读 |

被拦下不是刁难，是设计：错误信息自带"规则 + 修复示例 + 文档锚点"，照着改即可。

## 3. 四个标记词速查

| 词 | 写法 | 含义 | 何时必须用 |
|---|---|---|---|
| `owned` | `owned File *f;` | 唯一所有者：作用域结束自动释放 | 持有需要释放的资源（堆/文件/句柄） |
| `move` | `g = move(f);` | 转移所有权；原变量随后禁用 | `owned` 值赋值/传参/返回时必须显式 `move` |
| `raw` | `raw u8 *p;` | 裸指针：`.cl` 内不可解引用（E101） | 与 C/ASM 交互、侵入式结构；解引用写进 `.c` |
| `import` | 顶层 `import core;` | 引入其他模块 | 使用 `core::println` 等库符号 |

其余一切照 C：`struct`/`enum`/`switch`/`for`/`sizeof`/`const`/`static`/`extern` 等原样写；属性用 `[[...]]`（如 `[[export]]`、`[[drop(fn)]]`）。

## 4. 资源规则（最重要的一条）

**想在 `.cl` 里"拥有"一个资源，唯一入口是 bindings 层的 `owned` 包装类型；普通业务代码里声明/调用返回指针的 extern 一律编译错 E107。**

```c
// ❌ 编译错误 E107：未标记的指针来源
FILE *f = fopen("a.txt", "r");
```

```c
// ✅ 正确：bindings 里定义带标记的类型与入口（通常仓库已备好，import 即用）
// libs/bindings/file.cl
[[drop(close)]] owned struct File { int fd; }
extern owned File *open_path(const char *path);

// app.cl
import bindings::file;

int main(void) {
    owned File *f = open_path("a.txt");   // 拿到的就是"会被自动释放"的资源
    return 0;
}                                          // 此处自动 close(f)，不用你写
```

优先在 `libs/bindings/` 里找现成包装；确实没有时，在 bindings 模块内新增包装（头部附 `// SAFETY:` 生命周期论证，契约细则见 `02` §3.1）。

## 5. move 三条规则

1. `owned` 值赋值/传参/返回必须显式 `move(x)`——没有隐式拷贝。
2. move 之后原变量禁止再读/再 move/取址（B002），编译器盯着。
3. 永远不要手写 `free`：作用域结束（含 `return`/`break`/`continue`/临时值结束）自动按声明逆序释放。

## 6. 报错 → 修复动作表

| 错误码 | 一句话含义 | 修复动作 |
|---|---|---|
| E004 | `cl\$` 后不是 4 个标记词之一 | 检查拼写；`cl\$` 只用于给 4 词转义成普通标识符 |
| E101 | `.cl` 内解引用 `raw T*` | 解引用下沉 `.c` accessor，`.cl` 只声明与传递 |
| E102 | 使用未定值变量 | 使用前先赋值；不依赖隐式零初始化 |
| E103 | owned 逃逸出跟踪体系 | 不强转 owned 为 `raw`/整数/`void*`，不做指针算术，不传变参 |
| E104 | union 含 owned 字段 | 改用 struct，或把 owned 字段移出 union |
| E105 | 字段被部分 move 后整体操作父值 | 逐字段处理，或整体 move 前不要 move 单个字段 |
| E107 | 未标记的指针来源 | 走 bindings 的 `owned` 包装入口（见 §4） |
| B002 | use-after-move | move 后改用新变量；需要再用就别 move，先复制内容 |
| B004 | static/全局持有 owned | 全局不持资源；用句柄表或显式 init/teardown 模块 |
| B008 | 借用逃逸（返回局部地址等） | 借用不得比被借者活得久；需要延长请改传 owned |

## 7. C ↔ .cl 最小对照

```c
/* C */
char *s = malloc(n);
strcpy(s, "hi");
printf("%s\n", s);
free(s);
```

```c
// .cl（core::str/alloc 已是 owned 包装）
import core;

int main(void) {
    owned core::Str *s = core::str_new(n);   // 拥有：自动释放
    core::str_set(s, "hi");
    core::println(core::str_data(s));        // 借用：无标记指针，只借不拥有
    return 0;                                 // s 在此自动释放
}
```

要点：`s` 本身是 `owned`（谁拥有谁负责释放）；传给 `println` 的 `const u8*` 是无标记借用——不拥有、无泄露、零成本。

## 8. 下一步去哪读

1. 本页（速查）→ 2. `examples/`（可运行的最小样例）→ 3. `plans/01` §1（语法与关键字判定）、§3（类型与所有权）、§4（drop/借用细则）→ 4. `docs/compiler/errors.md`（错误码契约）。
- 想改编译器：任务分解见 `docs/iter/m1.md`；架构见 `plans/03`。
- 语义问题以 `plans/` 为准；本文与 plans 冲突时，plans 赢——请顺手提 issue 修本页。
