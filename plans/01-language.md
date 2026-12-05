# casml 语言规范（01）

> 文档编号：01-language　状态：规划基线（MVP 以 M2 词法借用检查为准；NLL 数据流以 M7 为准）
> 关联：`00-overview.md`、`02-interop.md`、`03-compiler.md`

## 1. 总则

1. **C 的声明符与表达式语法原样保留。** 指针 `T *p`、数组 `T a[N]`、函数指针 `int (*f)(void)`、强制转换 `(int)x`、逗号表达式等一律照 C 写。
2. **新增关键字仅 4 个，且全部是上下文关键字（contextual keyword）**：`owned`、`move`、`import`、`raw` 只在固定的语法位置识别为关键字，其余一切位置都是普通标识符（C 代码把这 4 词用作变量/函数/字段/成员名等声明与引用位置时无需改名；少数残余位置词法默认判为关键字，清单见下）。其余全部复用 C 关键字（`struct`/`enum`/`switch`/`for`/`while`/`sizeof`/`const`/`static`/`extern` 等）。
   判定只看词法上下文：prev = 前一个有效 token（文件起始为 BOF）；depth = 花括号深度（顶层为 0）。

   | 词 | 关键字位置（prev/depth 规则） | 其余位置 |
   |---|---|---|
   | `owned` / `raw` | prev ∈ {BOF, `owned`, `raw`, `;`, `{`, `}`, `(`, `,`, `:`, `]`}（类型限定符位置） | 普通标识符 |
   | `move` | prev ∈ {`=`, `(`, `,`, 标识符 `return`} 且 `move` 与其后 `(` 之间仅空白可间隔（注释间隔见下条）；语句起始位置按标识符（兼容 C 同名函数） | 普通标识符 |
   | `import` | depth == 0 且 prev ∈ {BOF, `;`, `}`}（翻译单元顶层） | 普通标识符 |

   - **残余位置清单**：下列 C 合法写法中，标识符恰好落在关键字位置，词法默认判为关键字（`unsafe` 已取消，不再有语句起始类残余）：

   | 残余位置 | 例 | 触发词与条件 |
   |---|---|---|
   | 实参/声明器列表（逗号后） | `f(a, owned)`、`int a[3], owned;` | `owned`/`raw`：prev `,` |
   | 括号包裹/实参首 | `(owned)`、`f(a, move(b))` | `owned`/`raw`：prev `(`；`move`：prev `(` 且后随 `(` |
   | 赋值 RHS / return 后 | `x = move(y)`、`return move(r)` | `move`：prev `=` / `return` 且后随 `(` |
   | 三元尾/标签后 | `c ? a : owned`、`case 1: raw int z;` | `owned`/`raw`：prev `:` |
   | 顶层 `}` 后 | `struct S { int a; } import;` | `import`：prev `}` 且 depth == 0 |

   出口两条：
   - **转义 `cl$xxx`**（xxx ∈ 4 词，无条件）：强制按普通标识符词法，`cl$` 前缀在词法阶段剥离，得到的标识符即 `xxx`；`cl$` 后不是 4 词之一（如 `cl$unsafe`，`unsafe` 已非关键字）→ 词法错误 **E004**（登记表见 `docs/compiler/errors.md`）。用途：上表残余位置与 C→`.cl` 迁移的残余冲突，`cl$` 是不改名的最后出口。
   - **M1 双向兜底**（语义层，硬条件）：① 标识符优先——同一位置若符号表已存在同名声明，改判为标识符（覆盖 C 的 `x = move(y)`，其中 `move` 是已声明函数）；② 无声明回退关键字——查不到同名声明时按关键字处理（保住 casml 语句起始的 `move(b);`，以及被注释打断的写法）；③ parser 禁止把 4 词固化为全局保留字，关键字识别必须按上表逐位置判定。词法规则只决定默认分类。
   - **注释间隔**：`move` 与其后 `(` 之间仅空白可间隔；出现注释（`/* */`、`//`）即打断判定、`move` 按标识符处理（与 C 的"函数名 + 注释 + 实参表"写法兼容，如 `x = move /* c */ (y)` 是调用函数 `move`）。casml 自身请紧写 `move(`；被注释打断的写法由 M1 无声明回退兜底（未声明 `move` 时仍按 move 表达式处理）。行为由 `tests/lex_test.c` 固定。
3. **属性统一用 `[[...]]`**：`[[export]]`、`[[repr(C)]]`、`[[noreturn]]`、`[[drop(fn)]]`、`[[must_use]]` 等，可叠加；extern 生命周期契约注解（`[[retain(n)]]`/`[[borrowed]]`/`[[nullable]]`/`[[noalias]]`）见 `02-interop.md` §3。
4. **函数语法保持 C 风格**：`int main(void) { ... }`，不引入 `fn`、`let`、`match` 拼写；控制流仍是 `if/for/while/switch/goto`。

同一算法的 C 与 `.cl` 写法对比（声明符完全一致，差异只在所有权标注）：

```c
/* C */
static int sum(int *a, int n) {
    int s = 0;
    for (int i = 0; i < n; i++) s += a[i];
    return s;
}
```

```c
// .cl
static int sum(int *a, int n) {
    int s = 0;
    for (int i = 0; i < n; i++) s += a[i];
    return s;
}
```

## 2. 完整示例

```c
// examples/echo.cl
import core;
import net;

owned struct Conn {
    net::Socket *sock;          // owned 指针，作用域结束确定性释放
    u8           *buf;
    usize         len;
}

static void handle(Conn *c) {                       // * 唯一借用
    net::send(c->sock, c->buf, c->len);
}

int main(void) {
    net::Server *s = net::listen("127.0.0.1", 8080);
    for (;;) {
        Conn c = net::accept(s);
        handle(&c);
    }                                               // c 在此 drop（goto cleanup）
}
```

要点：

- `owned struct Conn`：结构体含 owned 字段，整体 move-only；`Conn c = net::accept(s);` 是从函数返回值直接初始化（右值），无需 `move`。
- `handle(Conn *c)`：`*` 表示唯一借用；借用期间 `c` 被冻结，不能同时存在其他借用。
- `&c`：取址即创建借用，借用检查在编译期完成。
- 作用域结束自动 `drop`，生成 `goto cleanup` 风格的 C，无异常展开。
- `"127.0.0.1"` 仅为示例地址；实际配置从参数/环境读取。

## 3. 类型系统

### 3.1 标量、数组与切片

| 类别 | 写法 | 说明 |
|---|---|---|
| 有符号整数 | `i8 i16 i32 i64 isize` | `isize` 与指针同宽 |
| 无符号整数 | `u8 u16 u32 u64 usize` | `usize` 与指针同宽 |
| 布尔/字符 | `bool char` | `bool` 为 0/1，`char` 为字节 |
| 浮点 | `f32 f64` | 遵循 IEEE 754 |
| 空 | `void` | 仅用于返回/指针 |
| 数组 | `T[N]` | 连续存储，长度编译期已知；带越界检查 |
| 切片 | `[]T` | ptr+len 胖指针，**仅作参数/局部**，不可跨 ABI |

```c
static usize count_crlf([]u8 s);   // 切片作参数：ptr + len
u8 buf[64];                        // 数组：栈上，索引受检
```

切片不可作为结构体字段、不可 `extern` 导出、不可跨 ABI 传递；需要跨边界时用裸指针 + 长度（见 `02-interop.md` §2）。

### 3.2 指针三档

| 写法 | 名称 | 检查 | 典型用途 |
|---|---|---|---|
| `T*` | 唯一借用 | 编译期 loan 检查；非空 | 可写借用 |
| `const T*` | 共享借用 | 编译期 loan 检查；非空 | 只读借用 |
| `raw T*` | 裸指针 | 不检查；`.cl` 内不可解引用（E101） | 与 C/ASM 交互、侵入式结构 |

```c
// .cl：受检指针解引用零检查；raw 不可解引用
static void write(u8 *p) { *p = 1; }                 // 唯一借用
static u8 read(const u8 *p) { return *p; }           // 共享借用
static u8 peek(raw u8 *p) { return *p; }             // 编译错误 E101：raw 在 .cl 内不可解引用（提示下沉 .c）
```

需要解引用时写成 `.c` accessor（不安全层，信任边界见 §6），`.cl` 侧只声明与传递：

```c
/* libs/kernels/src/peek.c —— .c 不安全层：解引用在此发生，模块整体评审 */
#include <stdint.h>
uint8_t cl_peek(uint8_t *p) { return *p; }
```

```c
// .cl：raw 只声明、传递、存储、比较
extern u8 cl_peek(raw u8 *p);

static u8 peek(raw u8 *p) { return cl_peek(p); }     // 合法：raw 作为不透明句柄传递
```

`raw` 指针不做借用检查，但指针运算与比较照 C 语义；它不是"逃生后门"，而是与 C/ASM 互操作的正式通道。

**非空规则**（G7，M1）：

- 受检指针 `*T` / `const T*` 一律**非空**：非空在创建点保证（取址、受检指针派生、extern 返回值的默认非空契约），解引用零检查、无运行时成本。
- 可空性只属于 `raw T*` 与 `[[nullable]]` 注解的 extern 形参：需要可空语义时显式用 `raw T*`，判空在 `.c` accessor 内完成。

### 3.3 `owned`：单所有者堆指针

- `owned T*` 是**单所有者堆指针**：作用域结束确定性释放（全路径 exactly-once，见 §4.3）。
- 含 `owned` 字段的结构体**整体 move-only**：赋值必须 `move(src)`，不能按位拷贝。
- 其余类型按位拷贝（同 C）：`int`、`T[N]`、`T*`、`const T*`、`raw T*` 都是 `memcpy` 语义。
- **析构绑定 `[[drop(fn)]]`**（G1）：owned 类型用 `[[drop(fn)]]` 声明析构函数，drop glue 是对 `fn` 的**纯函数直接调用**（无 vtable、无间接跳转）；泛型 owned 类型单态化后按具体类型生成 glue。未显式绑定的 owned 值由 `core::alloc` 默认绑定 `free`/arena 回收。
- **分配器配对**（G4）：owned 值的 deallocator 由其 `[[drop]]` 绑定**唯一确定**，禁止跨分配器释放（如 arena 分配的值绑到 `free`）；arena 来源指针禁止存入 owned 字段逃逸出 arena 生命周期（**B006**，M2 检查）。
- **提升点唯一**（G2）：语言不提供 `raw → owned` / `raw → 受检指针` 的强转；C 构造函数返回的裸指针只能在 **bindings 文件**中包装为 owned 类型进入所有权体系——bindings 是唯一提升点，也是审计面（§6）；普通 `.cl` 内声明或调用返回指针的 extern 即 **E107**（M1）——资源必须带着标记进来，无标记即编译错。
- **逃逸通道封堵**（E103）：owned 值不得强转为 `raw T*`、整数或 `void*`（含数组/函数到指针的隐式退化），不得在 `raw` 指针上做算术，不得传给变参 `...` 形参——凡可绕过 drop 计划的通道全部编译期封死（M2 检查）。
- **聚合 drop glue**（E104/E105）：含 owned 字段的 struct 生成递归 drop glue——字段按声明逆序、数组按元素逆序，并跳过已被 move 出去的字段；含 owned 字段的 union 整体禁用（E104）；字段被部分 move 后，父值禁止整体 move（含赋值/传参/`return`）与取址（E105，M2 检查）。

```c
// libs/bindings/file.cl —— 唯一提升点（G2）：C 构造函数在此包装为 owned 类型
[[drop(close)]] owned struct File { int fd; }       // G1：析构绑定，drop glue 直接调用 close
extern owned File *open_path(const char *path);
extern void close(owned File *f);

// app.cl —— 使用方：资源自动进入所有权体系
int main(void) {
    owned File *f = open_path("a.txt");
    owned File *g = move(f);       // 必须显式 move
    // close(f);                   // 编译错误：use-after-move（B002）
    return 0;
}                                  // 此处自动 close(g)；f 已 move，不 drop
```

### 3.4 生命周期标注

```c
static const u8 *'a longest(const u8 *'a a, const u8 *'a b);
```

- 写法：`T *'a p`、`const T *'a p`；`'a` 是 region 名。
- **函数体内推断**：局部借用的生命周期由编译器推导，不写标注。
- **仅 API 边界显式**：函数签名、结构体字段需要跨函数表达关系时才写。
- 省略规则同 Rust：每个输入引用获得独立 region；输出引用默认取第一个输入 region（可显式覆盖）。

### 3.5 泛型

```c
struct Vec<T> { T *data; usize len, cap; }

T vec_get<T>(Vec<T> *v, usize i) {
    return v->data[i];             // 越界检查可 unchecked_get 关闭
}
```

- 单态化：每个 `T` 实例化为独立 C 函数/结构体，无 vtable、无间接调用。
- 符号名规则：`cl$Vec$u8`、`cl$vec_get$u32`（`$` 分隔，避免与 C 符号冲突）。
- 泛型实参只能是类型，不支持常量泛型（MVP）。

### 3.6 代数类型

```c
enum Result<T,E> { Ok(T), Err(E) }
```

- 变体可携带载荷；`enum` 不与 `int` 互转，需要时显式 `cast`。
- 扩展 `switch` 带**穷尽性检查**与**变量绑定**；漏分支是编译错误，`_` 表示其余情况。

```c
switch (res) {
case Ok(v):  use(v); break;
case Err(e): log_err(e); break;
}
```

- 穷尽的 `switch` **不生成判别检查**——jump table 本身即穷尽证据；判别检查只保留给 extern / unchecked 来源的枚举值（ADR-010 修订注记）。
- `Result` 的布局是编译期/体积成本，不进入运行时热路径。

## 4. 所有权与借用

### 4.1 所有权规则

1. **owned 赋值必须 `move(src)`**：`owned T *g = move(f);`。
2. **move 后使用 = 编译错误**（B002）：包括读取、再次 move、传参、取址。
3. **owned 不能复制**：没有隐式 clone；需要副本就显式分配/拷贝。

```c
owned Buf *b = buf_new(8);
owned Buf *c = move(b);
buf_push(c, 1);
// buf_push(b, 2);                 // 编译错误：use-after-move（标注 move 处与使用处）
```

### 4.2 借用规则

- **多个 `const T*` 或单个 `T*`**：共享借用可并存，唯一借用排他。
- **借用期间所有者冻结**：存在借用时，不能 move 所有者、不能通过所有者修改。
- **loan 冲突报错**（B001）：错误信息双标注——借用创建处与冲突点，便于定位。

```c
int main(void) {
    owned Buf *b = buf_new(8);
    const u8 *r = buf_bytes(b);    // 共享借用创建处
    buf_push(b, 1);                // 编译错误：b 在 r 存活期间被唯一借用
    // note: 冲突点在此；借用创建处见上一行
    return 0;
}
```

### 4.3 drop

- **析构绑定**（G1）：`[[drop(fn)]]` 声明的 owned 类型在释放时调用 `fn`；未绑定的 owned 值走 `core::alloc` 默认回收（`free`/arena）。
- **显式释放**：`drop(x)`；释放后 `x` 不可再用（同 move 后，B002）。
- **全路径 exactly-once**：每个 owned 值在其所有者作用域结束时释放**且仅释放一次**，覆盖所有出口——作用域正常结束（按声明逆序）、`return` 提前返回、`break`/`continue` 跳出、表达式临时值在完整表达式结束时；`move` 后的原所有者**不再 drop**。
- **覆盖赋值先 drop 旧值**：对 owned 的赋值（含 `move`）在绑定新值**之前**执行旧值的 drop 计划——不存在"覆盖即泄露"通路（`03` §5.1 同一规则）。
- **return 转出优先于 drop**：`return` 表达式求值后，其 owned 结果**转出**函数（移出本函数 drop 计划）；其余 owned 局部值与临时值在其后按声明逆序 drop——每个出口"转出 vs drop"的归属唯一，无二义。
- **panic = abort**：无异常展开，不存在展开路径上的 drop 问题；abort 后资源由 OS 回收。
- **跳转约束**（B003）：`goto` 不得跳过局部 owned 值的声明、不得跳出其 drop 区间；`switch` 的 case 不得穿越 owned 声明 fallthrough 到下一个 case；label 不得绕过 drop。编译器自身生成的 `goto cleanup` 风格 C 不受此限（由编译器保证 exactly-once）。
- **static/global 禁令**（B004）：文件作用域 / `static` 存储期禁止持有 owned 值，或含 owned 字段的类型；需要全局状态时用显式上下文结构体 + 显式 init/fini（`05` §4 的纯函数 + ctx 约定）。
- **`[[must_use]]`**（E106，M3）：标注的返回值（`Result` 等）被丢弃即 error。
- **性能中性**：drop glue 是对析构函数的直接调用，无 vtable、无间接跳转，机制等价于 Rust release 的 Drop glue；运行时 drop 检查仅限 ADR-010 白名单条目。
- 无异常展开：drop 不抛出，错误用值返回。

### 4.4 定值与非空

- **定值分析**（G6，E102，M1）：局部变量使用前必须已定值——编译期前向数据流分析，零运行时成本。与铁律"无隐式零初始化"配套：语言不做隐式初始化，同时强制"使用前必须定值"，两者不矛盾（不替你初始化，也不允许读未初始化）。
- **struct 部分定值视为整体未定值**：`s.a = 1;` 之后读 `s.b` 或整体传递 `s` 均报 E102；全部字段定值后整体才算定值。
- **非空规则**（G7，M1）：受检指针 `*T` / `const T*` 非空——非空在创建点保证（§3.2），解引用零检查；可空性只属于 `raw T*` 与 `[[nullable]]` 注解的 extern 形参。

### 4.5 检查分期

| 阶段 | 算法 | 能力 |
|---|---|---|
| M1 | 语义层 + 前向数据流 | 定值分析 E102；非空规则；raw 解引用拒绝 E101；上下文关键字双向兜底（§1 第 2 条）；未标记指针来源拒绝 E107（G2 编译期化） |
| M2 | 词法区域 | 变量 loan 栈；赋值/调用冲突检查；move 判定；B003 跳过 drop、B004 static owned、B005 回调期限、B006 arena 逃逸；extern 默认最严契约（实参借用持续到调用返回）；逃逸通道封堵（E103）；聚合禁令（E104/E105）；借用逃逸（B008） |
| M3 | 类型系统 | `[[drop(fn)]]` 绑定与 drop glue 生成（含 struct 字段/数组元素递归逆序）；E106 must_use |
| M4 | C 互操作 | B007 extern 契约违规（`[[retain]]` 等注解校验） |
| M7 | NLL 数据流 | 活跃区间 + loan bitset + 冲突图；支持条件分支后的提前结束借用 |

M2 的规则更保守但可预测：借用严格绑定在词法作用域；M7 在不改变错误语义的前提下放宽有效范围。定值分析与 B003–B006 不属 region 问题，不随 M7 放宽。

## 5. 模块

- `import net;` 导入整个模块；`import net::tcp;` 导入子模块。
- **按文件组织**：一个 `.cl` 文件即一个模块，路径与 `import` 对应。
- **hygiene**：不同模块的同名局部/类型不冲突，通过模块路径限定（`net::Socket`）。
- **无环**：模块依赖必须是 DAG；循环导入是编译错误。
- `#include` **仅用于 C 头文件**：`.cl` 之间一律用 `import`，不共享宏与声明。
- **默认符号模块内部可见**；只有标 `[[export]]` 的符号才外露给其他模块与 C。

```c
import net;
import net::tcp;

[[export]] int serve(void) { return net::listen("127.0.0.1", 8080) != NULL; }
```

## 6. 安全模型（`.cl` 必须 safe，不安全操作下沉 `.c`）

- **`.cl` = 安全层**：借检 + ADR-010 白名单运行时检查全程开启；语言**没有 `unsafe` 块或任何语法级逃逸口**（ADR-012）。`.cl` 内部零资源泄露、零裸解引用，保证对标 Rust 的 safe 代码。
- **`.c` / `.asm` = 不安全层**：需要不安全操作（裸解引用、SIMD 内建、syscall 包装）时写成 `.c` 模块，由 cc 直通、零注入（`02` §1.1）；`.cl` 侧用 `extern` 声明调用。
- **`raw T*` 在 `.cl` 内是不透明句柄**：可声明、传递、存储、比较；解引用报错 **E101**，诊断提示下沉到 `.c`（§3.2）。
- **extern C 调用即信任边界**：`.cl` 直接调用 extern 函数，调用点不逐处标注；信任边界 = **被链接的 `.c` 模块整体**——模块经人工评审（bindings 头部 `// SAFETY:` 模块级不变式 + extern 契约注解 + 编译命令快照审计，`02` §1.1/§3）。extern 生命周期契约默认最严（G3），放宽必须显式注解（`02` §3.1）。
- **C 资源进入所有权体系**：经 bindings 层 owned 包装（G2），析构由 `[[drop(fn)]]` 绑定（G1），详见 §3.3、§4.3 与 ADR-013。
- **bench 门禁组口径不变**：默认安全模式（`04` §7.2）——白名单检查全开、无 sanitize。
- 禁止为绕过借检而把本可重写的 `.cl` 代码下沉 `.c`；`.c` 模块只用于 FFI、`.asm` 内核、SIMD/syscall 等确需不安全操作的场景，由评审把关。

对照示例（边界在文件层，不在调用点）：

```c
/* libs/kernels/src/peek.c —— 不安全层：模块整体评审 */
// SAFETY（模块级不变式）：p 由调用方保证有效；本模块不保留指针、不别名。
#include <stdint.h>
uint8_t cl_peek(uint8_t *p) { return *p; }
```

```c
// caller.cl —— 安全层：直接调用，无 unsafe 块、无调用点标注
extern u8 cl_peek(raw u8 *p);

u8 first(raw u8 *p) { return cl_peek(p); }
```

## 7. 与 C 的差异清单

| 差异 | C 的行为 | casml 的行为 | 理由 |
|---|---|---|---|
| 显式 `move` | 赋值即拷贝 | owned 赋值必须 `move` | 消除双重释放/悬垂 |
| 默认符号可见性 | `static` 才内部 | 默认模块内部，`[[export]]` 才外露 | 减少符号污染，链接更干净 |
| `raw` 指针 | 所有指针都是裸指针 | `raw T*` 显式声明，`.cl` 内不可解引用（E101，下沉 `.c`） | 安全/不安全边界按文件层可见 |
| 隐式整型提升收窄 | 允许，部分编译器警告 | 警告策略另定（暂不改语义） | 先保证 C 兼容，再收紧 |
| `enum` 与 `int` | 可隐式互转 | 不互转，需显式 `cast` | 代数类型判别值不可伪造 |
| 上下文关键字 | C 中 4 词任何位置都是标识符 | casml 仅在关键字位置识别，残余位置清单与 M1 双向兜底见 §1 第 2 条；仍冲突用 `cl$` 转义 | C 语法超集承诺（可迁移性） |
| unsafe 逃逸口 | C 任意位置可写不安全操作 | `.cl` 无 unsafe，下沉 `.c` 模块（tier 直通、零注入、快照审计） | `.cl` 必须 safe（ADR-012） |
| 未定值使用 | 允许（UB） | 使用前必须定值（E102） | 消除一类 UB，编译期零成本 |
| owned→raw 强转 | 指针/整数任意互转 | owned 值禁止强转 `raw T*`/整数/`void*`，禁止指针算术与变参传递（E103） | 封死绕过 drop 计划的逃逸通道 |
| 指针来源 | `malloc`/`fopen` 返回值直接用 | 返回指针的 extern 只能在 bindings 内声明与包装（E107）；无标记指针皆借用、不拥有 | 所有权只来自 `owned` 标记，无标记即编译错 |

不在差异清单里的行为一律按 C 语义执行；新增差异必须先修订本表。

## 8. 附录：核心语法 EBNF 摘要

```ebnf
translation_unit := { import_decl | top_decl } EOF ;
import_decl      := "import" ident { "::" ident } ";" ;
top_decl         := { attribute } ( struct_decl | enum_decl | func_decl | var_decl ) ;
attribute        := "[[" attr_item { "," attr_item } "]]" ;
attr_item        := ident [ "(" ident ")" ] ;
struct_decl      := [ "owned" ] "struct" ident [ "<" ident { "," ident } ">" ] "{" { field } "}" ;
enum_decl        := "enum" ident [ "<" ident { "," ident } ">" ] "{" variant { "," variant } "}" ;
field            := type declarator ";" ;
variant          := ident [ "(" type { "," type } ")" ] ;
func_decl        := type declarator "(" params ")" block ;
var_decl         := type declarator [ "=" initializer ] ";" ;
type             := [ "raw" ] [ "owned" ] base_type { "*" [ "'" ident ] }
                 | "[" "]" type | type "[" const_expr "]" ;
base_type        := "void" | "bool" | "char" | "i8" | "i16" | "i32" | "i64"
                 | "isize" | "u8" | "u16" | "u32" | "u64" | "usize"
                 | "f32" | "f64" | ident [ "<" type { "," type } ">" ] ;
stmt             := block | "if" "(" expr ")" stmt [ "else" stmt ]
                 | "for" "(" [expr] ";" [expr] ";" [expr] ")" stmt
                 | "while" "(" expr ")" stmt
                 | "switch" "(" expr ")" "{" { case_clause } "}"
                 | "return" [expr] ";" | "break" ";" | "continue" ";"
                 | expr ";" | var_decl ;
case_clause      := "case" ident [ "(" ident ")" ] ":" { stmt } [ "break" ";" ] | "default" ":" { stmt } ;
expr              := assign_expr { "," assign_expr } ;
assign_expr       := logic_or { ( "=" | "+=" | "-=" | "*=" | "/=" ) logic_or } ;
logic_or          := logic_and { "||" logic_and } ;
logic_and         := bitor { "&&" bitor } ;
bitor             := bitxor { "|" bitxor } ;
bitxor            := bitand { "^" bitand } ;
bitand            := equality { "&" equality } ;
equality          := relational { ( "==" | "!=" ) relational } ;
relational        := shift { ( "<" | ">" | "<=" | ">=" ) shift } ;
shift             := add_expr { ( "<<" | ">>" ) add_expr } ;
add_expr          := mul_expr { ( "+" | "-" ) mul_expr } ;
mul_expr          := unary { ( "*" | "/" | "%" ) unary } ;
unary             := ( "-" | "!" | "~" | "*" | "&" ) unary | postfix ;
postfix           := primary { "(" args ")" | "[" expr "]" | "->" ident | "." ident } ;
primary           := ident | literal | "(" expr ")" | "move" "(" expr ")" ;
```

说明：EBNF 仅列主干与 `.cl` 扩展产生式；C 原有的初始化列表、复合字面量、`sizeof` 等按 C11 语义并入对应产生式，不在此重复。引号中的 `owned`/`move`/`import`/`raw` 按 §1 第 2 条 的上下文规则识别为关键字（共 4 词），不是全局保留字；属性带参数的形态用于 `[[drop(fn)]]`、`[[retain(n)]]` 等。
