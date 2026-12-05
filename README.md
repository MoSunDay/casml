# casml

casml = **C/ASM/Lang**：一门个人脚手架语言。`.cl` 源码在编译期完成安全检查，
编译产物是**可读的 C**，从而直接复用整个 C 生态。

- 编译期安全：所有权 / 借用等检查在编译期完成，仅剩的运行时检查显式登记、可下沉 `.c`/`.asm` 关闭。
- 产物可读：`clc --emit-c` 生成人可读、可 diff、可 review 的 C，而非不可读的 IR。
- 生态复用：C ABI 即唯一边界，现有 C 库直接可用，不重造轮子。

## 三条铁律

（全文见 `plans/00` §2；冲突时以铁律为准。）

1. **C ABI 是唯一边界约定，extern 不做名字修饰。** 跨语言/模块/编译单元只认 System V ABI，
   符号名原样输出；不做 mangled symbol，不引入 trait 对象/vtable 层，调用 C 库就是一次普通 C 调用。
2. **`.cl` 的编译产物就是 C；任何模块随时可降级/退出，无锁定。** `clc --emit-c` 是一等公民命令，
   生成物可读、可评审、可提交；模块可在 `.cl` ↔ `.c`/`.asm` 间双向迁移，构建系统不区分对待。
   - 冻结可复现：任何 `.cl` 模块可冻结为 C——`--emit-c` 产物随附 freeze manifest（源 commit、clc 版本、flags），
     重放 `--emit-c` diff 为空；冻结性能中性（与冻结前 `.cl` 产物是同一字节产物）。见 `plans/02` §7.1。
3. **安全检查全部发生在编译期；仅剩的运行时检查显式列出并可下沉 `.c`/`.asm` 关闭。**
   不存在“隐藏的安全税”：所有运行时检查登记在成本审计表中（`plans/00` §5）。

## 快速开始

```sh
make build   # 构建编译器 compiler/clc/build/clc
make test    # 构建并运行全部测试（含凭证扫描）
make ci      # CI 等价目标（等价于 make test）
```

M0 阶段编译器**只实现词法器**（不能编译或运行 `.cl` 程序，`examples/hello.cl` 仅作词法样本），可用命令：

```sh
./compiler/clc/build/clc --version
./compiler/clc/build/clc check examples/hello.cl
./compiler/clc/build/clc --emit-c examples/hello.cl   # M1 起实现
```

## 仓库地图

| 目录 | 一句话 |
|------|--------|
| `plans/` | 规划、路线图与决策记录（语言规范见 `plans/01`） |
| `docs/` | 实现细节文档（从 plans 逐步迁入；错误码契约见 `docs/compiler/errors.md`） |
| `compiler/clc/` | 编译器 `clc`：M0 为词法器 + `check` 驱动 |
| `runtime/` | 极小 C 运行时（panic / alloc） |
| `libs/` | 规划中的标准库（M0 仅骨架，见 `libs/README.md`） |
| `examples/` | 示例程序（`hello.cl`） |
| `tests/` | 测试入口与用例（`run.sh`、compile-fail 用例） |
| `tools/` | 工具脚本（`clbuild` 封装、凭证扫描）；规划中：cllift（C→.cl 提升器，M7）等工具链（见 `plans/00` §8） |
| `.github/workflows/` | CI（gcc / clang 双矩阵） |

## 性能主张

性能按构造等于 C：语言不引入隐藏的控制流与装箱，抽象在编译期消除；
运行时检查采用**白名单制**——只有明确列入白名单的操作才带检查，其余一律零开销。
需要绕过安全模型时下沉 `.c` / `.asm`（tier 直通、零注入、快照审计）；`.cl` 本身无 unsafe 逃逸口（ADR-012），
边界在 code review 中显式可见。
基准测试以 **Rust release 为对照基线**，门槛见 `plans/04` §7（性能对照基线）与
`plans/07-adr`（ADR-011），基准对齐的验收里程碑为 `plans/06` 的 M8。

## 安全

- 凭证形状扫描：`tools/check-secrets.sh`（本地 `make test` 与 CI 均运行，命中即失败）。
- 安全约束与人工复核清单：`plans/08`（文档类按第 8 条人工清单复核）。
- 示例代码只使用 `127.0.0.1`；仓库内禁止出现任何真实凭证。

## 路线图

当前里程碑：**M0（骨架）**——目录、词法器、测试与 CI 空跑。
完整路线图见 `plans/06`；错误码登记表见 `docs/compiler/errors.md`。
