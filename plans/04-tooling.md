# 04 · 工具链（Tooling）

> 本文是权威规划，条目不得删减；与 `plans/07-adr.md` 冲突时以 ADR 为准并回写本文。
> 仓库硬约束：新增文件 ≤400 行、迭代中文件 ≤800 行。

## 1. clc —— 编译器命令行

### 1.1 子命令一览

| 子命令 | 作用 | 落地里程碑 |
|---|---|---|
| `clc build` | 编译并链接，产出 bin / static / shared | M1 |
| `clc check` | 只做检查（词法→语法→类型→借检），不产出产物 | M0（仅词法） |
| `clc emit-c` | 输出 C11 中间产物，供冻结与人工审阅 | M1 |
| `clc run` | 编译到临时目录并立即运行 | M1 |

### 1.2 通用选项

| 选项 | 说明 |
|---|---|
| `--target <triple>` | 目标三元组；M1~M6 仅支持 `x86_64-unknown-linux-gnu`，不支持的 target 报错而非静默降级 |
| `-O0` `-O1` `-O2` `-O3` | 优化级别，透传后端 cc；默认 `-O2`，`-O3` 用于 bench |
| `-g` | 调试信息；与 `-O` 可叠加（如 `-O2 -g`） |
| `-fsanitize=<a,b>` | 透传 ASan/UBSan；CI 默认组合为 `address,undefined` |
| `--version` | 打印 clc 版本、后端 cc 名称与版本 |

### 1.3 M0 现状（如实记录）

- **已落地**：`clc check`（词法阶段）、`--version`。
- **未落地**：`--emit-c` 在 **M1** 随 CGen 落地；`build` / `run` 同期提供。
- 任何文档、脚本、CI 不得声称 M0 已能编译或运行程序。

### 1.4 用法示例

```sh
clc --version
clc check src/main.cl                        # M0：词法检查
clc build -O2 -g src/main.cl -o build/app    # M1
clc emit-c src/main.cl > gen/main.c          # M1
clc run src/main.cl -- --listen 127.0.0.1:8080   # M1；地址仅为回环示例
```

## 2. clbuild —— 构建系统与包管理

### 2.1 清单 `cl.toml`（原文照录）

```toml
[package]
name = "echo"
version = "0.1.0"

[dependencies]
net     = { path = "../libs/net" }
openssl = { system = true }

[[bin]]
name = "echo"
src  = "src/main.cl"
```

### 2.2 能力清单

1. **增量构建**：内容哈希 + 依赖图。
   - 哈希输入：源文件内容、编译选项、直接依赖的产物哈希；任一变化才重编译该节点。
   - 依赖图：`.cl` 的 import 图、`.c` 的 include 图（由 `cc -E -MM` 得到）、最终链接输入。
   - 缓存位置：`build/.clbuild-cache/`，不入库（见 `plans/08-security.md` §1 第 2 条）。
2. **产出物**：`bin`（默认）、`static`（`.a`）、`shared`（`.so`）；同一包可声明多个 `[[bin]]` 与至多一个 `[lib]`。
3. **自动生成 C 消费者头文件**：扫描 `[[export]]` 符号与 `[[repr(C)]]` 类型，产出 `gen/<name>.h`，C 侧 `#include` 即可调用（ADR-002、ADR-009）。
4. **子命令**：`test` / `bench` / `fmt` / `doc`。

| 子命令 | 说明 |
|---|---|
| `clbuild test` | 跑 run-pass 与 compile-fail；`--sanitize` 叠加 ASan/UBSan |
| `clbuild bench` | 跑 `bench/` 下基准并对照 `bench/baseline.toml`，±3% 门禁（见 §7） |
| `clbuild fmt` | 唯一格式，转调 clfmt；`--check` 供 CI 使用 |
| `clbuild doc` | 从 `///` 文档注释生成 HTML/Markdown，转调 cldoc |

### 2.3 包目录约定

```text
<pkg>/
├── cl.toml             # 清单
├── cl.lock             # 依赖锁定（clbuild 自动维护，必须入库）
├── src/                # .cl 源码
├── c/                  # 可选：手写 C 内核
├── asm/                # 可选：.asm 内核（M5 起）
├── tests/              # run-pass / compile-fail
├── bench/              # 基准用例
├── gen/                # 生成的 C 产物与头文件（不入库；冻结产物按需提交）
└── build/              # 构建输出（不入库）
```

## 3. 依赖管理

### 3.1 来源：git / path 两种

| 来源 | 写法 | 说明 |
|---|---|---|
| path | `net = { path = "../libs/net" }` | 本地 / monorepo 路径，`libs/*` 全部走 path |
| git | `foo = { git = "https://example.com/org/foo", tag = "v0.1.0" }` | 地址仅示例；支持 `tag` / `rev` / `branch` |
| system | `openssl = { system = true }` | 仅声明系统库链接需求，由 cc `-l` 解析，不算第三种"来源" |

### 3.2 内容寻址缓存

- 每个依赖以「来源 + 解析后内容哈希」存入 `~/.cache/clbuild/`，同一内容全局只存一份。
- git 依赖拉取后剥离 `.git`，只缓存工作树内容；锁定后 rev 变化即视为新节点。
- 离线构建：`clbuild vendor` 把所有依赖复制到 `vendor/`，之后 `clbuild build --offline` 不访问网络。

### 3.3 semver 约束与 `cl.lock`

- 清单写约束：`foo = { git = "https://example.com/org/foo", version = "^0.3" }`。
- `cl.lock` 记录：精确 rev / 内容哈希、传递依赖闭包、system 库名；必须入库以保证可复现构建。
- 升级：`clbuild update` 重算锁文件；CI 默认 `--locked`，锁文件与清单不一致即失败。

### 3.4 无中心仓库

- 不自建 registry，发现靠 git 地址与文档索引。
- 代价：无全局搜索 / 评分；对策：`libs/bindings/` 维护精选绑定清单（见 `plans/05-libs.md`）。
- vendoring 支持完全离线构建，审计与内网场景友好。

## 4. clcheck —— 静态审计

`clcheck` 是强制门禁，CI 与 `clbuild test` 均调用。四类检查：

| 检查 | 规则 | 失败处理 |
|---|---|---|
| .c 边界模块 SAFETY 头注释 | bindings/kernels 等被 .cl 直接调用的 .c 模块头部必须有 `// SAFETY:` 不变式声明 | error |
| extern 必须声明 | 所有 extern 符号必须在 `extern` 块中显式声明类型；禁止隐式声明 | error |
| 边界清单报表 | 统计被 .cl 直接调用的 .c/.asm 模块与 extern 契约注解覆盖，输出 `gen/boundary-report.txt` | 超阈值 warning（阈值另定） |
| secrets 扫描 | 凭证形状扫描；规则见 `plans/08-security.md`；M0 由 `tools/check-secrets.sh` 落地 | error |

补充说明：

- .c 边界模块的 `// SAFETY:` 头注释可由词法层校验，M0 的 `clc check` 预留。
- `clcheck --report` 输出 JSON，供 CI 展示边界与注解覆盖趋势。
- secrets 扫描在 M0 的分工：**代码 / 配置文件按凭证形状正则扫描**（`tools/check-secrets.sh`），**文档走人工清单**（08 §1 第 8 条）。

## 5. 其他工具

| 工具 | 职责 | 里程碑 |
|---|---|---|
| clfmt | **唯一格式**，零配置，风格即规范；CI 用 `clfmt --check` | M7 |
| cldoc | 解析 `///` 文档注释，生成 Markdown / HTML；为 `[[export]]` 生成 C 头说明 | M7 |
| cllsp | LSP：diagnostics（实时 check）+ goto-def；M7 起 | M7 |
| cllift | C→.cl 提升器：把内存易错的 C 模块机械迁移为 .cl（上行通路，与冻结下行互补） | M7 |

- clfmt 不提供选项，避免团队争论；格式变更必须附带 clfmt 版本号。
- cldoc 与 clfmt 共用同一套词法 / 语法，禁止另写解析副本。
- cllsp 初期只做 diagnostics + goto-def，hover / rename 后置。
- cllift 与 clc 共用同一套词法 / 语法（含上下文关键字规则，`01` §1 第 2 条），保证 lift 后的 `.cl` 与手工写法走同一条检查流水线。

cllift 三步策略（每步可独立验证，上一步未通过不进下一步）：

1. **整体直通**：C 翻译单元按 `.c` 收录（零注入直通），仅加顶层 `import` 壳与 `extern` 声明，函数体逐字节保留——先求语义零改动 compile-pass；
2. **残余冲突转义**：`owned/move/raw/import` 落在标识符位置且与上下文关键字规则（`01` §1 第 2 条）冲突时，机械改写为 `cl$xxx`（`unsafe` 已非关键字，无需转义）；
3. **逐模块提升**：人工/AI 驱动把 `raw`→`owned`、绑定 `[[drop(fn)]]`，clcheck + 借检守门；差分测试（lift 后与原 C 行为一致）通过才算提升完成。

验收：真实 C 小模块（≥200 行）lift 后 `clc check` 通过且差分一致（`06` §1.1 M7 证据）。

## 6. CI 矩阵

### 6.1 编译矩阵

| 维度 | 取值 |
|---|---|
| 编译器 | gcc、clang |
| Sanitizer | 无、ASan、UBSan、ASan+UBSan |
| 构建类型 | release（`-O2`）、debug（`-O0 -g`） |

- 全组合 = 2 × 4 × 2 = 16；为控制时长，PR 跑 gcc/clang × ASan/UBSan × release/debug（8 组），nightly 跑全量。
- 失败即阻塞合并；sanitizer 报告视为 error 而非 warning。
- runner 预装 rustc，版本固定为 `bench/baseline.toml` `[toolchain].rustc`（安装步骤写入 CI workflow `.github/workflows/ci.yml`）；版本升级随 baseline 单独 PR。M8 前仅预装、不参与门禁。

### 6.2 其他门禁

- **compile-fail 全量**：每个里程碑新增的 compile-fail 用例必须在所有矩阵单元上均"如预期失败"，防止某个后端把错误放过去。
- **bench 回归门禁 ±3%**：与 `bench/baseline.toml` 对照，退化超过 3% 阻塞；噪声处理见 §7.4。
- **编译命令快照审计**（`02` §1.1）：clbuild `--verbose` 快照与"纯 cc 直编"基线 diff 为空；混编目标文件与手工 cc 产物 sha256 一致。M0 起以 `tools/clbuild/audit.sh` 最小机制启用（`tests/run.sh` 与 CI 执行）；M1 随混编管线扩展至全 tier。
- clcheck、`clfmt --check`、secrets 扫描同为必过项。

## 7. 性能对照基线

> 对应用户要求："必须比 Rust 性能好、复用 C 生态"。性能主张必须可验证（ADR-011）。

### 7.1 `bench/baseline.toml`

实体文件已落盘：`bench/baseline.toml`（M8 前数值为占位）；`[toolchain].rustc` 与 `.github/workflows/ci.yml` 安装版本一致（1.78.0）。

```toml
# 工具链版本固定；任何升级需单独 PR 并重跑全量基准
[toolchain]
gcc   = "13.2.0"
clang = "17.0.6"
rustc = "1.78.0"

[case.memcpy]
kind  = "loop"
unit  = "ns/iter"
rust  = 12.4
c     = 11.9

[case.echo]
kind  = "http"
unit  = "req/s"
rust  = 185000
c     = 191000
casml = 188000

[case.json]
kind  = "json 解析"        # 应用级用例
unit  = "ms"
rust  = 0.0
c     = 0.0

[case.alloc]
kind  = "alloc 密集"
unit  = "ns/iter"
rust  = 0.0
c     = 0.0

# 体积 / 启动指标：随 bench 报告输出，暂不入门禁
[metrics]
text_bytes = 0       # .text 体积（字节）
startup_ms = 0.0     # 冷启动（毫秒）
```

- 上述数值为占位示例（`[metrics]` 亦为占位），落地时以 CI 三次中位数填充并写入文件。
- 对照组版本（rustc / clang / gcc）**写入文件**，版本升级触发全量重跑。

### 7.2 对照组

1. **Rust release 构建**：`cargo build --release` 固定默认口径（overflow-checks 关、debug-assertions 关），不规避 `unsafe` 检查、禁止为对照方调参。
2. **手写 C**：同算法、同数据集、同优化级别 `-O2`，由 cc 直接编译。
3. **casml（门禁组）**：以**默认安全模式**参测——ADR-010 白名单运行时检查全部开启、无 `-fsanitize`、`-O2`；与 Rust release 默认检查口径对齐。
4. **上限参考组（不计门禁）**：casml-unchecked / asm kernels 组，仅用于归因差距来源。
5. **机制等价表**（门禁组 vs Rust release 默认）：门禁组不靠"关检查"取胜，逐项机制对等，见下表。

| 机制 | casml 门禁组（默认安全模式） | Rust release 默认 | 运行时成本 |
|---|---|---|---|
| 借检 / 生命周期 | 编译期，零成本 | 编译期 | 0 |
| 数组越界检查 | 白名单分支（默认开） | 默认开 | ~1 可预测分支 |
| 穷尽 match | 无判别检查（jump table） | 无检查 | 0 |
| 溢出检查 | 默认关（白名单外） | release 默认关 | 0 |
| drop glue | `[[drop(fn)]]` 直接调用，无 vtable | 直接调用 | ≈0（内联后常为空） |

### 7.3 门禁规则

- 每个列入基准的用例：**casml ≥ Rust release 基线**。
- 同时：**casml ≥ 手写 C × (1 − 3%)**，即不低于 C 的 97%。
- 门禁对象是 §7.2 的 casml 门禁组（默认安全模式）；禁止用 unchecked / asm 组冒充门禁组。
- **排序证据**：bench 报告逐用例呈现 C/asm（上限参考组）≥ safe .cl（门禁组）≥ Rust release 的排序；safe .cl 落后手写 C 超 3% → 按 §7.4 下沉 `.c`/`.asm`，禁止关检查。
- 两项任一不达标 → 阻塞合并；临时豁免必须登记 ADR 并带整改里程碑。

### 7.4 未达标的处理顺序

1. **先审计运行时检查**：确认是否引入了白名单（ADR-010）之外的运行时检查；有则删除或走 ADR 流程。
2. 再考虑 **asm 内核**（`libs/kernels`，见 05）或 **冻结优化**（`--emit-c` 产物手工优化后冻结）。
3. **严禁**通过"测试特调"达标，包括但不限于：改小数据集、跳过用例、仅对 bench 关闭检查、故意降低手写 C 对照组的优化级别。
4. 噪声控制：每用例跑 5 次取中位数；runner 固定同规格；±3% 内视为持平。

### 7.5 本地复现命令（M0 已提供）

```sh
make build    # 构建全部
make test     # 全量测试 + compile-fail
make ci       # 模拟 CI：矩阵 + bench 门禁 + clcheck
```

## 8. 与其他规划的接口

- 安全规则与 secrets 扫描：`plans/08-security.md`。
- 库与绑定约定：`plans/05-libs.md`。
- 里程碑排期：`plans/06-roadmap.md`。
- 决策依据：`plans/07-adr.md`（ADR-002 / 009 / 010 / 011）。
