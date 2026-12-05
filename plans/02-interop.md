# casml 互操作规范（02）

> 文档编号：02-interop　状态：规划基线　范围：编译模型、ABI、C 头文件导入、导出给 C、ASM 约定、panic 边界、冻结工作流
> 关联：`00-overview.md`、`01-language.md`、`03-compiler.md`、ADR-010、ADR-011、ADR-012、ADR-013

## 1. 编译模型

`clc` 以**翻译单元**为单位：每个 `.cl` 生成一个 `.c`（带 `#line`），再与手写 `.c`、`.asm` 一起交给 `cc`/`as` 编译链接。**单一工具链、单一 ABI**，不存在第二套运行时或中间格式。

```text
src/a.cl ──clc──▶ build/a.c ──cc──▶ build/a.o ─┐
src/b.c  ───────────────cc──▶ build/b.o ───────┼─▶ cc ─▶ build/app（或 ar ─▶ .a）
src/k.asm ──────────────as──▶ build/k.o ───────┘
```

完整命令序列：

```sh
$ clc -c src/a.cl -o build/a.c
$ cc -std=c11 -O2 -c build/a.c -o build/a.o
$ cc -std=c11 -O2 -c src/b.c  -o build/b.o
$ as src/k.asm -o build/k.o
$ cc build/a.o build/b.o build/k.o -o build/app
```

要点：

- 生成 C 中的 `#line` 指向 `.cl` 源文件与行号，编译告警/调试器都能回溯。
- `.cl`、`.c`、`.asm` 的目标文件没有区别，链接器看到的是同一套 SysV 符号。
- `clbuild` 负责上述调度与增量；手工执行同样可行，便于排查问题。

### 1.1 tier 直通契约（权威）

- **flags 同源**：clbuild 对 `.c`/`.asm` 直通 `cc`/`as` 时，默认 flags 与 `.cl` 产物**同源**——同一 `-std`、同一 `-O`、同一 `-march`/LTO 开关，由同一处配置派生；禁止为不同 tier 维护不同的默认优化级别。
- **零注入**：除用户显式传入的诊断 flag（`-fsanitize=*` 等）外，禁止向 `.c`/`.asm` 注入任何 instrumentation、包装层、宏重定义或额外生成代码。`00` §1 的"零成本直通"由本条 + 快照审计保证，不靠口号。
- **可审计化**（M0 起最小机制 `tools/clbuild/audit.sh`：快照 diff + sha256 + flag 白名单，`tests/run.sh` 与 CI 执行；M1 随完整混编管线扩展至全 tier）：`clbuild --verbose`（CI 必开）输出每条实际执行的 cc/as 命令；CI 保存"编译命令快照"并与基线 diff；同时验证同 flags 下 `.c` 混编目标文件与手工 `cc -c` 产物 sha256 字节一致。快照不一致或出现白名单外 flag → CI 阻塞（门禁条目见 `04-tooling.md` §6.2）。

## 2. ABI

| 项目 | 约定 |
|---|---|
| 目标平台 | System V x86-64（优先），AArch64（次选） |
| 调用约定 | SysV ABI；extern 符号原名，不做名字修饰 |
| 结构体布局 | `[[export]]` 结构体默认 `[[repr(C)]]`，与 C 逐字节兼容 |
| 基本类型 | 与 `<stdint.h>` 同宽映射，见下表 |
| 切片 / `Result` | **不可跨 ABI**；跨边界用裸指针 + 长度（错误用返回码或出参） |
| 可变参数 | 按 C 规则声明与调用，仅限 extern C 函数 |

类型映射：

| casml | C | 备注 |
|---|---|---|
| `i8..i64` / `u8..u64` | `int8_t..int64_t` / `uint8_t..uint64_t` | 同宽同符号 |
| `isize` / `usize` | `intptr_t` / `uintptr_t`（或 `size_t`） | 与指针同宽 |
| `bool` / `char` | `_Bool` / `char` | 布尔为 0/1 |
| `f32` / `f64` | `float` / `double` | IEEE 754 |
| `T[N]` | `T[N]` | 布局一致 |
| `T*` / `const T*` / `raw T*` | `T*` / `const T*` | 借用检查只在 `.cl` 内部 |
| `[]T` | `struct { T *ptr; usize len; }` | 仅内部使用，禁止 extern |
| `Result<T,E>` | 无对应 | 禁止 extern；跨边界改为 `int` 返回码 + 出参 |

跨边界示例：

```c
// .cl 侧（libs/math/add.cl）
[[export]] int foo_sum(const i32 *items, usize n) {
    int s = 0;
    for (usize i = 0; i < n; i++) s += items[i];
    return s;
}
```

```c
/* C 侧 */
#include <stdint.h>
#include <stddef.h>
int foo_sum(const int32_t *items, size_t n);
```

## 3. C 头文件导入

以 `include <openssl/ssl.h>` 为例，流程固定为三步：

1. **宏预展开**：`cc -E` 把头文件展开为纯声明（去掉 `#if`/`#include`）。
2. **声明提取**：内置提取器识别函数、结构体、枚举、typedef；宏只支持受限子集（常量 `#define`、简单类型别名），函数式宏不支持。
3. **生成声明**：输出 `extern` 声明；调用信任边界 = 被链接的 `.c` 模块（ADR-012）：`.cl` 直接调用，绑定文件头部附 `// SAFETY:` 不变式与生命周期契约注解（§3.1）；不支持的声明跳过并在报告里列出。

```sh
$ cc -E -P -I/usr/include openssl/ssl.h -o build/ssl.i
$ clc import-c build/ssl.i -o gen/ssl_cl.h
```

生成结果示例（自动生成，勿手改）：

```c
// gen/ssl_cl.h
typedef struct ssl_st SSL;                       // 不透明类型，仅指针可用
extern int SSL_write(SSL *ssl, const void *buf, int num);
extern int SSL_read(SSL *ssl, void *buf, int num);
// 信任边界 = 对应 .c 模块（ADR-012）；绑定头部附 // SAFETY: 不变式
// 生命周期契约默认最严（§3.1）：实参借用至调用返回、C 不保留指针、返回值借用实参、指针非空不别名
```

限制与处理：

| 情况 | 处理 |
|---|---|
| 函数式宏 / 复杂宏 | 不生成，人工封装 |
| 匿名结构体/位域 | 按布局生成，位域仅透传 |
| variadic 函数 | 保留 `...`，按 C 规则调用 |
| 不透明指针（`typedef struct ssl_st SSL`） | 生成不完整类型指针；安全封装层以 `owned` 包装类型负责生命周期（唯一提升点，`01` §3.3、ADR-013） |

安全封装层是普通 `.cl` 函数：直接调用 extern，信任边界 = 被链接的 `.c` 模块（ADR-012）；SAFETY 论证以模块级不变式写在绑定文件头部（函数上方）：

```c
// libs/bindings/ssl.cl（人工编写；信任边界 = 被链接的 .c 模块，ADR-012）
// SAFETY（模块级不变式）：
//   - ssl 由调用方保证有效且存活至调用返回（默认契约：实参借用持续到调用返回）
//   - data 在调用期间存活、可写；SSL_write 不保留指针、不别名（默认契约，见 §3.1）
static int ssl_write_all(SSL *ssl, []u8 data) {
    return SSL_write(ssl, data.ptr, (int)data.len);
}
```

### 3.1 extern 生命周期契约（词汇表）

extern 声明默认按**最严契约**检查，共四条（ADR-013 G3）：

1. **实参借用持续到调用返回**：传给 extern 的指针实参在调用返回前不得被移动、释放或可变别名借用。
2. **C 不保留指针**：被调方不得在返回后继续持有实参指针；确需保留的必须显式注解 `[[retain(n)]]`。
3. **返回值借用实参**：返回指针默认视为借用某个实参，生命周期不超过任一实参，不得存入 `owned` 或当作 `'static` 使用。
4. **指针非空、不别名**：指针实参默认非空且互不别名；可空性只属于 `raw` / `[[nullable]]`。

放宽默认契约只能用下表注解，且必须在绑定的 `// SAFETY:` 头注释中附论证；违规一律报 **B007**。里程碑：借检自 M2 起按默认最严检查，注解语义 M4 定稿，clcheck M7 校验注解与论证的配对。

| 注解 | 含义（在默认最严之上放宽 / 声明） | 违规码 |
|---|---|---|
| `[[retain(n)]]` | 被调方保留第 n 个指针实参（n 从 1 计）至显式释放；调用方须保证该实参存活期覆盖保留期，且不得传临时值 | B007 |
| `[[borrowed]]` | 返回值不借用任何实参（生命周期独立于实参），可存入更长的生命周期 | B007 |
| `[[nullable]]` | 指针实参 / 返回值允许为空；解引用前必须判空 | B007 |
| `[[noalias]]` | 显式声明对应指针实参不别名（与默认一致，用于文档化与 clcheck 核对，不放宽） | B007 |

C 资源进入 `.cl` 所有权体系的**唯一提升点**是 bindings 层的 `owned` 包装类型（`[[drop(fn)]]` 绑定析构，`01` §3.3、ADR-013 G1/G2）；extern 返回的裸指针只能在 bindings 模块内包装，不得直接逃逸到业务代码。

## 4. 导出给 C

`[[export]]` 函数导出为**原名 C 符号**，并自动生成 `include/<pkg>.h`。C 项目零成本链接 `.cl` 静态库：无包装、无 marshalling、无运行时初始化。

```c
// libs/math/add.cl
[[export]] int foo_add(int a, int b) { return a + b; }
```

```c
/* include/math.h（自动生成） */
#ifndef CL_MATH_H
#define CL_MATH_H
int foo_add(int a, int b);
#endif
```

构建与链接：

```sh
$ clc --emit-c libs/math/add.cl -o build/add.c
$ cc -std=c11 -O2 -c build/add.c -o build/add.o
$ ar rcs build/libmath.a build/add.o
$ cc app.c -Iinclude build/libmath.a -o build/app
```

约定：

- 导出符号保持原名，前缀策略由包自己决定（示例用 `foo_`/`net_` 等命名空间前缀）。
- `[[export]]` 结构体必须是 `[[repr(C)]]`；含 `owned` 字段的结构体禁止导出。
- 头文件只包含 C 可表达的声明；切片、`Result`、泛型实例不导出。

## 5. ASM 约定

- **语法**：GNU as（AT&T），环境无 nasm，不引入第二种汇编语法。
- **符号**：`.asm` 导出的符号需在 `.cl` 侧 `extern` 声明；名字保持原名，遵循 SysV 调用约定。
- **示范**：`libs/kernels` 展示"`.asm` 实现 + `.cl` 安全封装"的完整模式（memcpy/crc32c/utf8 等）。

```asm
# libs/kernels/memcpy.asm（GNU as, x86-64 SysV）
    .text
    .globl cl_memcpy
    .type  cl_memcpy, @function
cl_memcpy:
    # rdi=dst, rsi=src, rdx=n；返回 rax=dst
    movq  %rdi, %rax
    movq  %rdx, %rcx
    rep   movsb
    ret
    .size cl_memcpy, .-cl_memcpy
```

```c
// libs/kernels/memcpy.cl（信任边界 = 对应 .asm 模块，ADR-012）
// SAFETY（模块级不变式）: 调用方保证 [dst, dst+n) 与 [src, src+n) 有效且不重叠；
//   cl_memcpy 不保留指针、不别名（extern 契约默认最严，见 §3.1）
extern void *cl_memcpy(void *dst, const void *src, usize n);

static void copy_bytes(u8 *dst, const u8 *src, usize n) {
    cl_memcpy(dst, src, n);
}
```

ASM 侧义务：遵守 SysV 寄存器保存规则；不依赖 red zone（内核场景可能禁用）；不修改未被声明为可写的内存；不抛出、不展开。

## 6. panic 边界

- **不跨 C 展开**：panic 发生在 `.cl` 内，绝不穿过 C 帧；C 代码永远不会看到异常。
- **panic=abort**：默认直接 `abort`；可配 `trap`（`ud2`/`brk`），便于内核/嵌入式捕获。
- **无运行时依赖**：`runtime/` 仅提供 alloc 钩子、panic、abort；支持 `-ffreestanding`。

| 模式 | 行为 | 适用场景 |
|---|---|---|
| 默认 | `abort()` | 用户态程序 |
| trap | `ud2`（x86-64）/ `brk #0`（AArch64） | 内核、裸机 |
| 自定义 | 替换 `runtime/panic.c` 钩子 | 需要日志/错误码的场景 |

```sh
# 内核/裸机构建示例
$ cc -ffreestanding -nostdlib -nostartfiles -O2 build/*.o -o kernel.elf
```

## 7. 冻结工作流

冻结（freeze）是铁律 2 的落地：任何 `.cl` 模块都可以随时降级为 C/ASM 继续人工/AI 优化。

完整命令序列：

```sh
# 1. 生成可读 C（带 #line）
$ clc --emit-c src/foo.cl -o gen/foo.c

# 2. 评审生成物（格式化后人工/AI 审阅）
$ clfmt gen/foo.c
$ git diff --no-index /dev/null gen/foo.c

# 3. 单独验证冻结 C（sanitizer 不经过 clc）
$ cc -std=c11 -O2 -fsanitize=address,undefined -c gen/foo.c -o build/foo.o

# 4. 提交生成物与 freeze manifest（见 §7.1）并切换构建来源
$ git add gen/foo.c gen/foo.freeze.toml
$ clbuild --source-gen gen/foo.c --release
```

后续优化路径：

```sh
# 查看编译器对冻结 C 的汇编输出，作为 ASM 优化起点
$ cc -std=c11 -O2 -S gen/foo.c -o gen/foo.s

# 手写/生成 .asm 替换热点，重新链接
$ as libs/kernels/foo_opt.asm -o build/foo_opt.o
$ clbuild --release
```

约束：

- 冻结后的 C 与 `.cl` 源文件可以并存；构建系统只认 `--source-gen` 指定的来源，避免双写漂移。
- 冻结 C 可用 sanitizers、静态分析、形式化手段单独验证，验证结论不回写 `.cl`。
- 冻结是单向门：回退到 `.cl` 需要重新生成并评审，不能自动反向合并。

### 7.1 freeze manifest（可复现）

`gen/foo.c` 随附 `gen/foo.freeze.toml`，二者一同提交、一同评审；缺 manifest 的冻结产物不进入验收。

| 字段 | 内容 |
|---|---|
| `source` | `.cl` 路径 + git commit |
| `clc_version` | `clc --version` 全文 |
| `flags` | 生成时的编译选项（`-std` / `-O` / target 等） |
| `content_sha256` | 生成物（`gen/foo.c`）哈希 |
| `generated_at` | UTC 时间戳 |

```toml
# gen/foo.freeze.toml（示意）
source         = { path = "src/foo.cl", commit = "<git commit>" }
clc_version    = "<clc --version 全文>"
flags          = ["-std=c11", "-O2"]
content_sha256 = "<sha256 of gen/foo.c>"
generated_at   = "2026-12-05T00:00:00Z"
```

- **重放验证**（CI 步骤）：同 commit + 同 clc 版本 + 同 flags 执行 `clc --emit-c`，与 `gen/` 内容 diff 为空；不为空即阻塞。
- **冻结性能中性**：冻结产物与冻结前 `.cl` 产物为同一字节产物（同一 cc、同一 flags，见 §1.1），性能天然等价，manifest 是证据链而非额外产物。
- **验收落点**：M8（`06-roadmap.md` §1.1）。
