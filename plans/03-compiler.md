# casml 编译器规划（03）

> 文档编号：03-compiler　状态：规划基线　范围：实现语言、流水线、目录职责、数据结构、借检算法、诊断、测试、编译速度、自举
> 关联：`00-overview.md`、`01-language.md`、`02-interop.md`

## 1. 实现语言

- **C11**：与生成物、运行时、构建工具同一语言，避免引入第二种实现语言与构建依赖。
- **纯函数 + arena**：所有阶段都是"输入 → 输出"的纯函数；内存统一由 arena 分配，阶段结束一次性释放。
- **无类、无全局可变状态**：用 `struct` 承载数据、用普通函数操作数据；上下文显式传参，不使用单例/全局变量。
- **每文件 ≤400 行**：按阶段与职责拆分，任何文件逼近上限立即拆分。

风格示例（显式上下文，无隐藏状态）：

```c
typedef struct { const u8 *buf; usize len, pos; } Lexer;

Token lex_next(Lexer *lx, Arena *a);   // 纯函数：输入 lx，输出 token，副作用仅限 arena
```

依赖策略：

- 只依赖 libc 与系统工具链（cc/as/ar），不引入第三方库；arena/hashmap 自实现。
- 不使用 `setjmp/longjmp` 做错误处理；阶段失败通过返回码 + 诊断向量传递。
- 构建产物固定为 C11，`-Wall -Wextra -Werror` 通过。

## 2. 流水线

```text
driver → lexer → parser → sema(resolve/types/const/mono)
       → borrowck(region 推断 / loan / 定值分析 / 全路径 drop 检查)
       → cgen(C11 + #line) → cc/as → link
```

阶段职责：

| 阶段 | 输入 | 输出 | 失败即停止 |
|---|---|---|---|
| driver | 命令行、文件列表 | 各阶段调度、cc/as/link 调用 | 参数/文件错误 |
| lexer | `.cl` 字节流 | token 流（带位置） | E001–E004 |
| parser | token 流 | AST | 语法错误 |
| sema | AST | HIR + 类型表（resolve/types/const/mono） | 解析/类型/常量错误 |
| borrowck | HIR + CFG | loan 检查结果、定值分析结果、全路径 drop 计划 | 借用/生命周期错误；未定值 E102 |
| cgen | HIR + 检查结果 | C11 + `#line` | 内部错误 |
| cc/as/link | `.c`/`.asm` | `.o` → 可执行/静态库 | 工具链错误 |

阶段间数据流（单向，无回写）：

```text
bytes → tokens → AST → HIR + TyTable → BorrowReport → C11 → .o → 可执行
```

## 3. 目录与职责

```text
compiler/clc/src/
├── util/        arena.c strbuf.c hmap.c intern.c
├── lex/         lexer.c token.c
├── parse/       decl.c stmt.c expr.c type.c
├── sema/        resolve.c types.c const.c mono.c
├── borrowck/    region.c loan.c dataflow.c drop.c
├── cgen/        expr.c stmt.c type.c mono.c emit.c
└── driver/      main.c opts.c cc.c
```

| 目录 | 职责 | 关键约束 |
|---|---|---|
| `util/` | arena、字符串缓冲、哈希表、字符串驻留 | 不依赖其他阶段；纯分配/查询 |
| `lex/` | 分词、token 分类、位置记录 | 单遍、无回溯（最长匹配） |
| `parse/` | 声明/语句/表达式/类型解析 | 只建 AST，不做类型检查 |
| `sema/` | 符号解析、类型推导、常量折叠、泛型单态化、上下文关键字双向兜底（`01` §1 第 2 条） | 产出 HIR 与类型表 |
| `borrowck/` | region 推断、loan 登记、数据流（定值分析）、全路径 drop 检查 | 只读 HIR，产出检查报告 |
| `cgen/` | 表达式/语句/类型/单态化/文件输出 | 输出可读 C11，带 `#line` |
| `driver/` | 参数解析、阶段调度、调用 cc/as/link | 唯一与进程/文件系统交互的层 |

## 4. 关键数据结构

- **interned string**：所有标识符/字符串统一驻留，`StrId` 为 `u32` 索引；比较即整数比较。
- **AST / HIR 分离**：parser 产出 AST（贴近语法）；sema 产出 HIR（解析后的类型与符号），borrowck/cgen 只消费 HIR。
- **类型表 arena 分配 + `u32` 索引**：`TyId` 稳定、可比较、可序列化；类型本身不嵌入 AST。
- **CFG 基础块向量**：每函数一组 `Block`，线性存储；后继/前驱用索引表示。
- **loan bitset**：每函数一张位图，bit 对应 loan 编号；冲突检测即位运算。
- **每函数借用上下文**：变量 → loan 栈、移动状态、drop 计划，函数进入时建立、退出时销毁。

```c
typedef u32 StrId;                                  // 字符串驻留索引
typedef u32 TyId;                                   // 类型表索引
typedef struct { u32 *items; u32 len, cap; } U32Vec;
typedef struct { u32 *items; u32 len, cap; } BlockVec;  // CFG 基本块
typedef u64 LoanMask;                               // loan bitset（>64 位分块）
typedef struct {
    U32Vec  *scopes;        // 词法作用域栈（M2）
    LoanMask live_loans;    // 存活 loan 位图
    U32Vec  *moved;         // 已 move 变量集合（这些变量不进任何出口的 drop 计划）
    U32Vec  *definit;       // 已定值变量集合（前向数据流，E102）
    DropPlan *drops;        // 全路径 drop 计划：每个出口（作用域结束/return/break/continue/临时值结束）的逆序释放序列
} BorrowCtx;

typedef struct {
    TyId      ret;          // 返回类型
    Param    *params;       // 参数（类型 + 名称 + 位置）
    u32       nparams;
    BlockVec  body;         // 函数体基本块
    DropPlan *drops;        // 由 borrowck 产出的全路径 drop 计划（exactly-once）
} HirFn;
```

定值集（`definit`）：每函数一张"变量 → 已定值/未定值"的前向数据流状态，按基本块出口记录，与 loan bitset 同构；声明处为未定值，赋值/取址后转为已定值，使用点未定值即 E102（`01` §4.4）。

## 5. 借检算法

### 5.1 M2：词法区域版

```text
for each lexical scope:
    for each statement in scope:
        if 借用:        push loan（记录变量、类别、位置）
        if 赋值/调用:  检查 loan 冲突（共享 vs 唯一、冻结所有者）
                       extern 调用按默认最严契约登记 loan（实参冻结至调用返回）
                       覆盖赋值:      先执行旧值 drop 计划，再绑定新值（覆盖不泄露）
        if move:       标记变量已 move；后续使用报错（B002）
        if owned 声明: 登记 drop（逆序）；登记定值状态；检查跳转约束（B003）
    scope end / return / break / continue / 临时值结束:
        按该出口执行 drop 计划（exactly-once；已 move 的不 drop）
        pop 本作用域 loan
```

- 变量 loan 栈：每个变量一个栈，记录存活借用；冲突即报错。
- 赋值/调用检查：对被借用变量写入时，检查是否存在共享借用；move 时检查是否存在任何借用。
- move 判定：move 后变量进入 `moved` 集合，读取/再次 move/取址一律报错。
- 词法区域保证可预测性：借用严格绑定在 `{}` 内，不做跨作用域推断。
- **全路径 drop**：作用域结束、`return`、`break`、`continue` 与表达式临时值结束都是 drop 出口；每个出口按声明逆序执行 drop 计划，每个 owned 值恰好释放一次；已 move 的变量不出现在任何出口的 drop 计划内。
- **跳转检查**（B003）：`goto`/label 与 `switch` fallthrough 不得跳过 owned 声明、不得绕过其 drop 区间；合法跳转 = 不穿越任何 owned 声明的边。
- **static/global 禁令**（B004）：文件作用域与 `static` 局部禁止 owned 类型及含 owned 字段的类型。
- **回调期限**（B005）：传给 C 的函数指针默认 `'static` 期限，禁止捕获栈借用；注册型 API 约定成对 `unregister`。
- **arena 逃逸**（B006）：arena 来源指针不得存入 owned 字段（分配器配对，`01` §3.3）。
- **extern 默认最严契约**：实参借用持续到调用返回、C 不保留指针、返回值借用实参、指针非空、不别名；借检按此契约登记 loan（调用期间实参冻结）。放宽必须注解，`[[retain(n)]]` 等注解语义 M4 生效（B007 预留）。
- **定值分析**（E102）：前向数据流——变量声明处为"未定值"，赋值/取址后"已定值"；使用点未定值即报错；struct 部分字段定值视为整体未定值。
- **覆盖赋值先 drop**：对 owned 的赋值先执行旧值 drop 计划、再绑定新值——覆盖不泄露（与 `01` §4.3 同一规则）。
- **return 转出归属唯一**：`return` 的 owned 结果转出函数并移出本函数 drop 计划；其余 owned 局部值与临时值在其后按声明逆序 drop——出口无二义。
- **逃逸通道封堵**（E103）：owned 值强转 `raw T*`/整数/`void*`、隐式退化、`raw` 指针算术、变参传参一律报错——绕过 drop 计划的通道全部封死。
- **聚合 glue 与禁令**（E104/E105）：struct 递归 drop glue（字段声明逆序、数组元素逆序、跳过已 move 字段）；含 owned 字段的 union 禁用（E104）；字段部分 move 后父值禁整体 move/取址（E105）。

### 5.2 M7：NLL 数据流版

```text
1. 构建 CFG，计算每个变量的活跃区间（liveness）
2. 为每个借用计算 region（活跃范围），而非词法作用域
3. loan 冲突图：节点=loan，边=冲突；检查是否存在同时存活的冲突边
4. 报错时回溯到创建处与冲突点，输出双标注
```

- 活跃区间 + loan bitset + 冲突图三者结合，支持"条件分支后提前结束借用"。
- NLL 只放宽 region（有效范围），不改变 B 段错误语义：M2 报错的程序在 M7 下语义等价（只是部分误报消失）；B003–B006 与定值分析不属 region 问题，M7 原样保留。
- 性能：数据流按函数为单位，复杂度控制在基本块数量的线性级别。

## 6. 诊断

- **错误带 `.cl` 位置**：文件、行、列；生成 C 的 `#line` 保证 cc 报错也能回溯。
- **借用错误双标注**：同时输出借用创建处与冲突点，并标注 loan 类型（共享/唯一）。
- **错误码稳定**：形如 `E001` 的编号一旦发布不得变更；compile-fail 测试直接断言错误码。

M0 已落地的词法错误码：

| 错误码 | 含义 | 状态 |
|---|---|---|
| `E001` | 未终止块注释 | M0 已落地 |
| `E002` | 未终止字符串 | M0 已落地 |
| `E003` | 非法字符 | M0 已落地 |
| `E004` | `cl$` 转义非法（`cl$` 后不是 4 词之一；`cl$unsafe` 亦报此码，ADR-012） | M0 已落地 |

后续阶段按**阶段前缀**扩展（规则一旦定下不得变更）：

| 阶段 | 前缀/号段 | 示例 | 状态 |
|---|---|---|---|
| lex | `E001–E004` | `E001`、`E004` | 已落地 |
| 前端语义 | `E1xx` | `E101` raw 解引用、`E102` 未定值、`E106` must_use、`E107` 未标记指针来源 | 规划（E101/E102 M1，E106 M3） |
| parse | `P` | `P001` | 规划 |
| sema | `S` | `S001` | 规划 |
| borrowck | `B` | `B001`–`B007` | 规划（M2 起，B007 M4） |
| cgen | `C` | `C001` | 规划 |

诊断示例（借用错误）：

```text
src/foo.cl:10:14: error[B001]: 借用冲突：唯一借用期间存在共享借用
  --> src/foo.cl:9:18: 共享借用在此创建
  --> src/foo.cl:10:14: 唯一借用在此请求
  note: 变量 `b` 在共享借用存活期间被冻结
```

约束：错误码只增不改不删；废弃的错误码保留占位，避免 compile-fail 测试漂移。

B 段错误码登记于 `docs/compiler/errors.md`（B0xx，M2 起）：B001 借用冲突、B002 use-after-move、B003 drop 绕过、B004 static owned、B005 回调期限、B006 arena 逃逸、B007 extern 契约违规（M4）、B008 借用逃逸；E 段新增 E101（raw 解引用）、E102（未定值）、E106（must_use）、E107（未标记指针来源）同样以登记表为准，`01` §4.5 的分期表决定各码的启用里程碑。

## 7. 测试

三套测试各司其职：

| 测试 | 目录 | 判定 | 示例 |
|---|---|---|---|
| compile-pass | `tests/conformance/` | 编译成功 + 运行输出匹配 | 语法/类型/泛型正例 |
| compile-fail | `tests/borrowck/` | 必须失败且错误码匹配 | use-after-move、loan 冲突 |
| runtime | `tests/runtime/` | 运行结果 + 内存检查 | 越界、drop、panic=abort |

- **生成 C 跑 ASan + UBSan**：`cc -fsanitize=address,undefined` 编译运行时测试，捕获内存错误与未定义行为。
- **差分测试**：同一输入分别用 `.cl` 与手写 C 实现，比对输出（字节级一致）；用于验证语义等价与性能对照。
- **compile-fail 断言错误码**：每个用例头部标注期望错误码（如 `// expect: B001`），测试框架逐条比对。
- **禁改错误码**：错误码变更视为破坏性变更，必须走 ADR。

```sh
$ clbuild test
$ cc -std=c11 -O1 -g -fsanitize=address,undefined build/runtime_tests.c -o build/runtime_tests
$ ./build/runtime_tests
```

### 7.1 内存安全验收矩阵

`.cl` 内部零资源泄露是硬指标（ADR-012/013），以下矩阵全部进入 runtime / compile-fail 套件：

- **drop exactly-once × 控制流矩阵**：每行构造 owned 值并以析构计数器核对"恰好释放一次、声明逆序"，覆盖顺序、分支、循环、`break`、`continue`、`return`、`goto` 合法跳转、`switch` fallthrough 合法路径；含 `move` 后不 drop、表达式临时值结束即 drop、`[[drop(fn)]]` 绑定的 C 资源（fd/句柄计数归零）。
- **LSan**：ASan 运行默认开启 LSan（`-fsanitize=address` 自带，Linux），所有 runtime 测试**零泄露报告**；`tests/runtime/` 中析构计数与 LSan 双重判定。
- **compile-fail 集清单**：B001–B008、E101–E107 各 ≥1 用例（`tests/borrowck/`、`tests/compile-fail/`），头部标注 `// expect: B00x`；M1 落 E101/E102/E107，M2 先落 B001–B008/E103–E105，M3 补 E106，M4 补 B007。
- **差分测试与 ASan/UBSan**：沿用上节三套测试的口径，不因新增矩阵而放宽。

## 8. 编译速度

- **单遍前端**：lexer → parser → sema 单遍完成，不重复扫描；错误即停。
- **按单元并行 cgen**：每个翻译单元的 C 生成相互独立，`clbuild` 以文件为粒度并行调度 cc。
- **内容哈希增量**：以文件内容 + 依赖闭包哈希为键，未变文件跳过 clc/cc；链接阶段只在目标文件变化时执行。
- **目标**：万行级项目 **增量 <1s**（不含全量链接）；全量构建时间与等量 C 项目持平。

```sh
$ clbuild --incremental --jobs 8
$ clbuild --explain build/foo.o      # 查看某个目标为何重建
```

| 指标 | 目标 | 测量方式 |
|---|---|---|
| 增量构建（万行级） | <1s | `clbuild --incremental` 计时 |
| 全量构建 | 与等量 C 持平 | 对照 cc 编译同规模 C 项目 |
| 并行 cgen | 线性加速至核数 | `--jobs N` 对比单线程 |

## 9. 自举

- **M9 起用 `.cl` 重写 clc**：先以 C 后端完成自举（`.cl` 编译器编译 `.cl` 编译器），验证 dogfood。
- 自举顺序：
  1. 用 C 版 clc 编译 `.cl` 版 clc（第一轮）；
  2. 用 `.cl` 版 clc 重新编译自身（第二轮），比对生成 C 是否一致（可复现性）；
  3. 将自举产物纳入 CI，作为回归基线。
- 自举是验收而非目标：若 `.cl` 表达力不足，优先补语言能力（走 ADR），不绕回 C 特例。
