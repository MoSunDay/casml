# casml 总览

> 文档编号：00-overview　状态：规划基线　读者：实现者、贡献者、AI 协作代理
> 关联：`01-language.md`（语言规范）、`02-interop.md`（互操作）、`03-compiler.md`（编译器）、ADR-010（运行时检查白名单）、ADR-011（性能验收方法）、ADR-012（取消 unsafe 关键字）、ADR-013（C 资源生命周期协议）

## 1. 定位

casml = **C / ASM / Lang**，一门语法贴近 C 的个人脚手架语言。它不是新运行时，也不是新 ABI，而是把三种安全层级放进同一个构建系统：

| tier | 扩展名 | 安全保证 | 运行时成本 | 定位 |
|---|---|---|---|---|
| tier-cl | `.cl` | 编译期借用/生命周期/use-after-move 检查 | 0 | 写业务逻辑，追求"安全且等于 C" |
| tier-c | `.c` | 无（遵循 C 规则） | 0 | 复用现有 C 生态、承接冻结产物 |
| tier-asm | `.asm` | 无 | 0 | 极致热点内核（memcpy/crc32c/utf8 等） |

- `.c` / `.asm` 是**不安全层**：零成本、直通现有 C 生态，不经过任何包装层；`.cl` 是安全层，语言不提供语法级逃逸口（ADR-012）。
- **直通契约**：clbuild 对 .c/.asm 使用与 .cl 产物同源的默认 flags，不注入任何 instrumentation（除显式 -fsanitize）；由编译命令快照审计保证，见 02 §1.1。
- `.cl` 提供**编译期生命周期保证**：产物是可读 C，因此性能**按构造等于 C**——不是"接近 C"，而是同一个后端、同一份 ABI、同一条优化流水线。
- 长期看，任何 `.cl` 模块都可以 **freeze（冻结）** 为 C/ASM 提交：先把 `.cl` 编译成 C，评审后把生成物纳入版本库并切换构建来源。AI 时代两条路径都畅通：
  - **人写 `.cl` 求安全**：借用检查在编译期挡住 use-after-free / use-after-move；
  - **AI 写 C/ASM 求极致**：在已冻结的 C 上继续做循环优化、SIMD、手写汇编，不被语言锁死。

一句话：**安全是编译期属性，性能是 C 的属性，二者不互相课税。**

设计原则（后续所有决策以此为准）：

1. **一个后端**：只生成 C，不自研 IR、不绑定 LLVM。
2. **一条 ABI**：System V，extern 原名，永不修饰符号。
3. **零运行时**：除成本审计表列出的检查外，不引入任何隐藏成本。
4. **语法即 C**：新增关键字仅 `owned move import raw`（4 个上下文关键字，仅在关键字位置识别，见 `01-language.md` §1 第 2 条）；`unsafe` 不是关键字——安全边界按文件层划分（ADR-012）；其余照 C 写。
5. **退出无锁定**：任何模块随时 `--emit-c` 降级，生成物可评审、可提交、可继续优化。

`.cl` 与生成 C 的对应关系（示例）：

```c
// src/buf.cl
owned struct Buf { u8 *data; usize len; }
static void fill(Buf *b) { b->len = 0; }
```

```c
// gen/buf.c（clc 生成，带 #line）
#line 1 "src/buf.cl"
struct Buf { unsigned char *data; unsigned long len; };
static void fill(struct Buf *b) { b->len = 0; }
```

## 2. 铁律

以下三条是本项目的宪法，任何设计不得违反；冲突时以铁律为准。

1. **C ABI 是唯一边界约定，extern 不做名字修饰。**
   - 跨语言、跨模块、跨编译单元只认 System V ABI；符号名原样输出。
   - 不做 C++ 式 mangled symbol，不引入 trait 对象/vtable 层；调用 C 库就是一次普通 C 调用。
   - 违反示例（禁止）：`extern int foo(int)` 被编译成 `_Z3fooi` 或经 thunk 转发。

2. **`.cl` 的编译产物就是 C；任何模块随时可降级/退出，无锁定。**
   - `clc --emit-c` 是一等公民命令；生成物可读、可评审、可提交。
   - 一个模块可以从 `.cl` 退回 `.c`/`.asm`，也可以从 `.c` 升级为 `.cl`，构建系统不区分对待。
   - 违反示例（禁止）：生成物依赖 clc 私有运行时符号、或必须由 clc 才能链接。

3. **安全检查全部发生在编译期；仅剩的运行时检查（越界/drop/match 判别）显式列出；热路径经下沉 `.c`/`.asm` 显式关闭（`.cl` 无 unsafe 逃逸口，ADR-012）。**
   - 不存在"隐藏的安全税"：所有运行时检查登记在成本审计表（§5）中。
   - 热路径可用下沉 `.c` 的 unchecked_get 类封装 / `.asm` 内核显式关闭。
   - 违反示例（禁止）：为"方便"加入隐式空指针检查、隐式初始化、隐式引用计数。
   - `.cl` 必须 safe：内存安全零泄露（drop exactly-once，ADR-013）+ 性能不弱于 Rust release 默认（机制等价表见 `04` §7.2）。

## 3. 术语

| 术语 | 含义 |
|---|---|
| **CL** | 语言本身（C/ASM/Lang 的简称），源文件扩展名 `.cl` |
| **clc** | 编译器（C11 实现），负责 `.cl → C` |
| **clbuild** | 构建器，负责调度 clc/cc/as/link 与增量构建 |
| **tier** | 文件安全层级（`.cl` / `.c` / `.asm`） |
| **loan** | 借用记录：一次 `T*`/`const T*` 借用在借用检查器中的登记项 |
| **region** | 生命周期区域：借用检查器推断出的引用有效范围 |
| **freeze** | 把 `.cl` 产出的 C 固化提交（`gen/` 纳入版本库并切换构建来源） |

## 4. 非目标

| 非目标 | 含义 | 需要时怎么办 |
|---|---|---|
| GC | 不做垃圾回收，不做 tracing，不做 ARC | 显式 `owned` + 作用域 drop；arena/池由库提供 |
| 异常展开 | 不做 C++ 式 stack unwinding，不做 `panic=unwind` | 错误用值（`Result`）；`panic` 直接 `abort` |
| 类/继承 | 无 class、无继承、无虚函数表 | `struct` + 普通函数 + 显式 `dyn` 函数指针（显式才付费） |
| 运算符重载 | 不允许 `+`/`==` 等被重载 | 写具名函数，调用点所见即所得 |
| 闭包（MVP） | MVP 不做闭包 | 函数指针 + 显式 context 参数 |
| 隐式堆分配 | 语言不做隐式 malloc/clone/引用计数 | `owned` 显式分配，`move` 显式转移 |
| 替代 C++ | 不做 C++ 的超集，不兼容 C++ ABI | 与 C++ 互操作走 C ABI 边界 |

MVP 的边界以上表为准：表中列出的能力不进入 MVP，也不以"以后再说"的方式偷偷进入实现；确需引入时，先修订本表与 ADR，再动代码。

## 5. 成本审计（防"隐性开销泄露"）

下表是**运行时检查白名单**（呼应 ADR-010）。表外不得新增任何运行时检查。

| 检查 | 时机 | 成本 | 逃生舱 |
|---|---|---|---|
| 借用/生命周期/use-after-move | 编译期 | 0 | 无需 |
| 数组越界检查 | 运行时（分支） | ~1 可预测分支 | `unchecked_get()`（下沉 .c） |
| drop 调用 | 运行时（内联后常为空） | ≈0 | `owned` 改栈值 / 手动 `drop` |
| enum 判别值检查（match） | 运行时 | 0（穷尽 match 无判别检查） | 穷尽 match 无检查（jump table）；判别检查仅用于 extern/unchecked 来源 |
| panic | 仅错误路径 | abort，无展开成本 | — |

其余成本（泛型单态化代码膨胀、`Result` 布局）属于**编译期/体积成本**，不进入运行时热路径。**新增任何 `.cl` 特性必须先登记到本表再实现**（呼应 ADR-010）；未登记的检查视为设计缺陷，代码评审一律打回。

审计方式（每次发布前执行）：

1. 从生成 C 中 grep 所有分支与调用，确认只出现表内检查；
2. 用 `-O2` 生成汇编，逐条核对热路径中不存在表外比较/跳转；
3. bench 对照 Rust release 基线（见 §6.3），确认没有新增的隐性开销。

## 6. 性能主张：为何 ≥ Rust（以门槛验证，不靠口号）

用户明确要求："实现效果一定比 Rust 性能好、尽量复用 C 的生态"。本节给出机制清单、诚实边界与可执行的验收门槛；主张成立与否以 CI bench 门槛为准。

### 6.1 机制清单

**机制 1：产物就是 C，直接吃 cc 的全部成熟优化与工具链。**
生成的是 C11，不是自定义 IR。gcc/clang 的 LTO、PGO、BOLT、sanitizer、`-march=native` 全部可用；整个 C 生态零 FFI 摩擦复用——extern 原名、无 mangled symbol、无 trait 对象层。Rust 调 C 需要 `extern "C"` 声明与 bindgen，casml 只需要 `include` 或 `extern` 声明。

**机制 2：运行时检查白名单制 + .c/.asm 逃生舱。**
Rust 安全子集默认强制的越界检查与 enum 判别检查，在 casml 是**显式选择**：热路径可用下沉 `.c` 的 `unchecked_get()` 类封装或直接写 `.asm` 内核；穷尽 `match` 默认就是无判别检查的 jump table（判别检查只留给 extern/unchecked 来源）。Rust 无法对 std 内部（如 `Vec` 索引、`Option` 匹配）全局这么做。

**机制 3：`panic=abort`。**
无 landing pad、无 panic runtime、无展开表：二进制更小，热循环分支更干净。Rust 也可 `panic=abort`，但 std 依赖与展开表成本仍在；casml 默认无运行时依赖。

**机制 4：无隐藏成本。**
显式 `move`、无隐式 clone、无引用计数、无隐式堆分配；`owned` drop 内联后常为空（无字段则零指令）。控制流与分配点在源码中一目了然。

**机制 5：数据布局默认 C 布局。**
结构体默认 `[[repr(C)]]`，与 C 结构体逐字节兼容；切片胖指针（ptr+len）仅在显式书写 `[]T` 时出现；泛型单态化为纯 C 函数，无 vtable，除非显式 `dyn`。

**机制 6：`-ffreestanding` + 零运行时依赖。**
内核/嵌入式场景运行时占用比 Rust std 更小；`runtime/` 仅含 alloc 钩子、panic、abort，可整体替换为 `nop`。

**机制 7：`.asm` 内核可超过手写 C 与 Rust std。**
`memcpy`/`crc32c`/`utf8` 等热点由 `.asm` 实现（按 ISA 选指令、无通用回退包裹），Rust std 的对应实现受跨平台抽象与安全检查约束。

**机制 8：冻结工作流。**
任何时刻可 `--emit-c` 降级为 C/ASM 继续人工/AI 优化，不被锁死在单一编译器；Rust 被锁在 rustc/LLVM。

### 6.2 诚实边界

- rustc + LLVM 在**个别标量优化**上的上限可能高于 cc（如某些循环变换、向量化决策）。对策：`.asm` 内核、冻结后优化、PGO/BOLT。
- 借用检查器本身不产生运行时开销，但 `.cl` 的泛型单态化可能带来**体积膨胀**，影响 icache；这是编译期/体积成本，已登记在 §5。
- "≥ Rust" 不等于 "每项都赢"：验收按基准清单逐项判定，不允许挑有利基准。

### 6.3 验收门槛（M8）

- 基线：Rust `release`（`opt-level=3`，默认 std），同一台机器、同一输入、同一计时方法。
- 门槛：**casml 全部列入基准 ≥ 基线**（不低于 Rust release），一项不达标即视为未通过。
- 方法与判定细节见 ADR-011；结果写入 `docs/bench.md`，由 CI 固化执行。

| 基准项 | 基线 | 门槛 |
|---|---|---|
| kernels/memcpy | Rust release | ≥ 基线 |
| kernels/crc32c | Rust release | ≥ 基线 |
| kernels/utf8 | Rust release | ≥ 基线 |
| collections 常用操作 | Rust release | ≥ 基线 |
| net echo 吞吐 | Rust release | ≥ 基线 |
| json 解析 | Rust release | ≥ 基线 |

## 7. AI 友好性

- **C 语料兼容语法**：声明符、表达式、语句与 C 一致，模型已有的 C 知识可直接迁移，不引入 `fn`/`let`/`match` 等新拼写。
- **显式 `move`**：所有权转移在源码中可见，模型不会"猜"是否存在隐式 clone。
- **无隐藏控制流**：没有隐式构造/析构/异常；`drop` 点与 `goto cleanup` 可从生成 C 直接读出。
- **错误用值**：`Result<T,E>` + 穷尽 `switch`，错误路径是普通数据流，便于静态分析与模型推理。
- **生成 C 带 `#line`**：报错与调试信息回指 `.cl` 源文件；AI 可在生成 C 上继续优化为 ASM，形成"人写 .cl → AI 优化 C/ASM"的闭环。
- **可评审的中间产物**：生成 C 是给人/AI 看的，不是一次性黑盒；优化建议可以直接落在 C 上，再决定是否回写 `.cl`。

`#line` 示例：

```c
#line 12 "src/echo.cl"
    net_send(c->sock, c->buf, c->len);
```

## 8. 仓库骨架

```text
casml/
├── plans/  docs/          # 规划与语言规范
├── compiler/clc/          # C11 实现，src/ 按阶段分目录
├── runtime/               # 极小：alloc 钩子、panic、abort
├── libs/                  # core net io collections log json cli test kernels bindings/
├── tools/                 # clbuild clcheck cllift clfmt cldoc cllsp
├── examples/ tests/       # conformance/ borrowck/ runtime/
└── README.md
```

- `plans/`：本套规划文档；`docs/`：ADR、规范、基准报告。
- `compiler/clc/`：编译器，C11，按 `util/lex/parse/sema/borrowck/cgen/driver` 分阶段。
- `runtime/`：极小运行时（alloc 钩子、panic、abort），可 `-ffreestanding`。
- `libs/`：标准库按域拆分；`kernels/` 示范 `.asm` + `.cl` 安全封装；`bindings/` 存放 C 头文件导入封装。
- `tools/`：构建、检查、提升（cllift）、格式化、文档、LSP。
- `examples/`：可运行示例；`tests/`：conformance（规范一致性）、borrowck（编译失败）、runtime（运行时行为）。

常用命令（构建器落地后）：

```sh
clbuild release          # 全量构建：clc → cc/as → link
clbuild test             # 三套测试：compile-pass / compile-fail / runtime
clbuild bench --baseline rust   # M8 性能验收
```

## 9. 文件纪律

- **新增文件 ≤400 行**；**迭代中的文件 ≤800 行**。超过必须按职责拆分到子目录/子模块。
- 拆分优先按**功能边界**划分，保持高内聚低耦合；禁止"工具大杂烩"文件。
- **纯函数式风格**：禁止 class、禁止面向对象范式；使用纯函数、组合与高阶函数。
- **无全局可变状态**：状态通过参数与返回值传递；arena/上下文显式传入。
- 每次提交前自查：`wc -l` 检查行数；`clcheck` 检查 `.c` 边界模块的 `// SAFETY:` 头注释与错误码稳定性。
- 新增文件先问三个问题：职责是否单一？能否独立测试？超过 400 行时按什么边界拆？
