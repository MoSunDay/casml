# 06 · 路线图（Roadmap）

> 里程碑按序推进；每个里程碑的验收标准是硬门禁，未达标不进入下一阶段。
> 仓库硬约束：新增文件 ≤400 行、迭代中文件 ≤800 行。

## 1. 里程碑表（原文照录；M8 验收标准已强化）

| 里程碑 | 内容 | 验收标准 |
|---|---|---|
| M0 | 脚手架 | plans/docs 落盘；骨架目录；CI 空跑 |
| M1 | clc MVP | C 子集解析+类型检查+CGen；hello/struct/import 运行；clbuild 混编 .cl+.c；上下文关键字 4 词按 01 §1 第 2 条落地（parser 禁全局保留字）；双向兜底硬条件：标识符优先 + 无声明回退关键字（compile-pass 同时覆盖 C 的 `x = move(y)` 与 casml 的语句起始 `move(b);`）；raw 解引用拒绝（E101）；使用未定值报错（E102）；未标记指针来源拒绝（E107：返回指针的 extern 仅 bindings 内声明/包装） |
| M2 | 借检 v0；drop 全路径 / 跳转约束 / extern 默认契约 | 词法区域 loan 检查；use-after-move/冲突借用报错；compile-fail 框架；drop 全路径 exactly-once（return/break/continue/临时值）；goto/switch 跳转约束（B003）；static 禁持 owned（B004）；回调 'static 期限（B005）；arena 逃逸（B006）；extern 默认最严契约检查；逃逸通道封堵（E103）；聚合禁令（E104/E105）；借用逃逸（B008）；LSan 零泄露 |
| M3 | 类型系统 | 泛型单态化、enum+match 穷尽、owned/drop；core v0；[[drop(fn)]] 绑定与 drop glue 直接调用（无 vtable）；聚合 glue 递归（struct 字段/数组元素逆序）；[[must_use]]（E106） |
| M4 | C 互操作 | 头文件导入（cc -E）、extern 生命周期契约（[[retain]]/[[borrowed]]/[[nullable]]/[[noalias]]，违规 B007）、[[export]] 生成头、.cl+.c 混链；契约登记制：放宽注解必登记 C 侧证据（man/源码行/测试），无登记即拒 |
| M5 | ASM 互操作 | kernels + 三语言混编示例；SysV ABI 文档；tier 迁移演练：同一模块 .cl / --emit-c 冻结 C / .asm 内核三形态共存构建、差分一致 |
| M6 | 库 | collections/io/net（ae 架构事件循环 + HTTP/1.1）/log/json；echo 示例 + 压测 |
| M7 | 工具链 | NLL 借检、fmt/doc/最小 LSP、clcheck（含 bindings 契约三重校验：注解自洽/登记完整/头文件启发式对撞）、CI 矩阵、cllift（C→.cl 提升） |
| M8 | 对标/冻结 | bench 对齐手写 C；--emit-c 冻结示例；freeze manifest；bindings 契约测试 ASan/LSan 差分兜底 |
| M9 | 自举 | clc 用 .cl 重写并通过自身测试 |

### 1.1 M8 验收标准（强化版，权威）

- kernels（memcpy / memcmp / crc32c / utf8）与 echo / http 基准**全部**满足：
  1. `casml ≥ 手写 C × 0.97`；
  2. `casml ≥ Rust release 基线`（对照组版本由 `bench/baseline.toml` 固定，呼应 ADR-011）。
- `--emit-c` 冻结示例通过 ASan / UBSan（零报告）。
- freeze manifest 字段齐全（`02` §7.1）且同 commit / 同 clc 版本 / 同 flags 重放 `--emit-c` diff 为空。
- 冻结产物与冻结前 `.cl` 产物同性能（证据：同一字节产物 / 编译命令快照一致，`02` §1.1）。
- bench 报告呈现 C/asm（上限参考组）≥ safe .cl（门禁组）≥ Rust release 排序；safe .cl 落后手写 C >3% 按 `04` §7.4 下沉处理，禁止关检查。
- 未达标的处理顺序见 `plans/04-tooling.md` §7.4；禁止测试特调。

### 1.2 验收通用规则（适用于所有里程碑）

1. 验收标准中的每一条都必须有可执行证据：测试输出、bench 报告、生成文件路径。
2. compile-fail 用例必须"如预期失败"且错误信息包含预期诊断码。
3. 所有新增源文件 ≤400 行；CI 检查行数超限。
4. clcheck 四类检查全过；secrets 扫描零命中。
5. 文档同步：每个里程碑结束前更新对应 plans 小节的"现状"。

### 1.3 2026-12 评审增补

本轮评审定案，已回写到对应规范，此处只做索引：

| 决策 | 优先级 | 落点 | 规范 |
|---|---|---|---|
| 上下文关键字（4 词按位置识别，`cl$` 转义 + E004，`unsafe` 已取消为普通标识符，parser 禁止全局保留字） | P0 | M1 parser 前定案；M0 词法先行 | `01` §1 第 2 条、`01` §7 |
| tier 直通契约 + 编译命令快照审计 | P0 | M0 最小机制已落地（tools/clbuild/audit.sh + CI）；M1 全管线 | `02` §1.1、`04` §6.2 |
| cllift 上行通路（C→.cl 三步提升） | P1 | M7 | `04` §5 |
| freeze manifest + 冻结性能中性验收 | P1 | M8 | `02` §7.1、本文 §1.1 |
| 取消 `unsafe` 关键字：safe/unsafe 按文件层划分（`.cl` 必须 safe） | P0 | 已落盘（词法 4 词 + `01` §6 + ADR-012） | `01` §6、`07` ADR-012 |
| C 资源生命周期协议（drop 绑定 / 提升点 / extern 契约 / 分配器配对 / 回调期限） | P0 | M2/M3/M4 分别落地 | `07` ADR-013、`01` §3.3/§4、`02` §3 |
| 内存安全验收矩阵（drop exactly-once × 全控制流 + LSan + compile-fail 集） | P1 | M2 起 | `03` §7 |
| bench/baseline.toml 实体 + Rust 机制等价对照 | P1 | M8 | `04` §7 |

另有 bench 口径补齐（P2）：runner 固定 rustc 版本、门禁组 = casml 默认安全模式、上限参考组不计门禁，见 `04` §6.1 / §7.2 / §7.3。

## 2. 每个里程碑的主要产出物

| 里程碑 | 主要产出物（目录 / 文件级，一行） |
|---|---|
| M0 | `plans/*.md`、`docs/`、`tools/check-secrets.sh`、`Makefile`（build / test / ci）、CI 配置、`src/` `libs/` `tests/` 骨架 |
| M1 | `src/clc` 可执行文件、`src/` 词法 / 语法 / 类型 / CGen、`examples/hello.cl`、`examples/struct.cl`、`examples/mixed/`（clbuild 混编 .cl + .c） |
| M2 | `src/borrow/`（词法区域 loan + drop 全路径 / 跳转约束检查）、`tests/compile-fail/` 框架与首批用例 |
| M3 | 泛型单态化、enum/match 穷尽检查、owned/drop 插桩；`libs/core/{alloc,mem,str,fmt,result,panic}` v0（str 为 SDS 式动态字符串，设计参考 `link_repos/redis/src/sds.c`） |
| M4 | `cc -E` 头导入、`extern` 生命周期契约注解检查（`[[retain]]/[[borrowed]]/[[nullable]]/[[noalias]]`，B007）、`[[export]]` → `gen/*.h` 生成器、`.cl + .c` 混链示例 |
| M5 | `libs/kernels/*.{asm,cl}`、三语言混编示例、`docs/abi-sysv.md` |
| M6 | `libs/collections`、`libs/io`、`libs/net`（ae 架构 loop + HTTP/1.1）、`libs/log`、`libs/json`；`examples/echo` + 压测脚本与首批基线 |
| M7 | NLL 借检、`clfmt`、`cldoc`、`cllsp`、`cllift`、`clcheck`、CI 矩阵全量 |
| M8 | `bench/baseline.toml` 定稿、`gen/frozen/` 冻结示例（含 `*.freeze.toml`）、ASan / UBSan 报告 |
| M9 | `src/clc` 的 `.cl` 重写版本、自举测试通过记录 |

## 3. 风险与对策

| 风险 | 对策 |
|---|---|
| 头文件宏复杂 | 限制支持的 C 子集 + 预展开（先 `cc -E`，宏在预处理阶段展开，解析器不处理宏） |
| 借检工期 | 词法区域 loan 先行（M2），NLL 后置（M7） |
| 泛型膨胀 | 单态化去重：相同实例合并符号，链接期去重 |
| 跨平台 ASM | x86-64 优先；其他平台回退 `.c` 内核 |
| 生态冷启动 | `bindings/` 约定 + `--emit-c` 冻结工作流降低迁移成本 |
| 性能门槛不达标 | 先做白名单外运行时检查审计（ADR-010）→ 再考虑 asm 内核 / 冻结优化；**禁止测试特调** |

补充风险（次级）：

| 风险 | 对策 |
|---|---|
| 借检误报拖慢开发 | 逃生口只在不安全层：下沉 `.c`/`.asm` 边界模块（ADR-012）+ 诊断码可检索；不提供全局关闭开关 |
| bench 噪声导致门禁抖动 | 5 次取中位数、±3% 视为持平、runner 同规格（04 §7.4） |
| 自举时行为不一致 | 以同一测试套（run-pass + compile-fail）作为 C 版与 `.cl` 版的共同验收 |

## 4. 依赖关系（文字版）

```text
M0 ── M1 ── M2 ── M3 ── M4 ── M5 ── M6 ── M7 ── M8 ── M9
              │      │           │      │
              │      └─ core v0 ─┼──────┘（collections / io 使用）
              │                   └─ kernels ───（net 热路径使用）
              └─ CGen（M1）→ [[export]] 生成头（M4）
```

- M4 与 M3 可部分并行：头文件导入不依赖泛型。
- M6 依赖 M4（OpenSSL 绑定）与 M5（kernels）。
- M8 依赖 M6 / M7 的全部 bench 用例与 CI 矩阵。
- M9 依赖 M8 的冻结工作流（自举产物先冻结再替换）。

## 5. 不在路线图内（明确排除）

- 中心化包仓库、账号体系、付费服务。
- 非 x86-64 平台的一等支持（仅保证回退编译）。
- GC、异常、运行时反射。
- 任何形式的重型 IDE 插件（最小 LSP 止于 diagnostics + goto-def）。

## 6. 里程碑验收证据细化（每条一行）

| 里程碑 | 证据形式（必须可执行 / 可查看） |
|---|---|
| M0 | `make ci` 空跑成功；`plans/` `docs/` 文件存在；`tools/check-secrets.sh` 可执行并返回 0 |
| M1 | `examples/hello` `examples/struct` 运行输出正确；`examples/mixed` 由 clbuild 混编链接成功；keyword 双向兜底 + E101/E102/E107 compile-fail 通过 |
| M2 | compile-fail 中 use-after-move / 冲突借用用例均以预期诊断码失败；drop 全路径 + B003–B008/E103–E105 compile-fail + LSan 零报告 |
| M3 | 泛型实例化测试、match 穷尽测试、drop 顺序测试（含 struct 字段/数组元素递归逆序）全过；`libs/core` 单元测试全过；`[[drop]]` 绑定 runtime 测试通过 |
| M4 | 导入一个真实系统头（如 `<stddef.h>`）并通过类型检查；`gen/*.h` 被 C 消费者成功调用；B007 契约 compile-fail 通过 |
| M5 | kernels 单元测试 + bench 报告；`docs/abi-sysv.md` 覆盖寄存器传参 / 栈布局 / 对齐；三形态共存构建差分一致 |
| M6 | `examples/echo` 在 127.0.0.1 完成压测并产出基线文件；HTTP/1.1 解析测试全过 |
| M7 | `clfmt --check` 零 diff；`cldoc` 生成产物；`cllsp` 对示例工程返回 diagnostics 与定义位置；cllift 对真实 C 模块 lift 后差分一致 |
| M8 | 见 §1.1 强化验收标准；附 ASan / UBSan 零报告截图或日志；freeze manifest 重放 diff 为空 |
| M9 | `.cl` 版 clc 编译自身测试套全过，且与 C 版行为一致 |

## 7. 变更管理

- 里程碑内容变更：必须更新本文对应行，并在 PR 描述中说明影响的验收标准。
- 验收标准只能加严，不得放宽；确需放宽必须走 ADR（替代 ADR-011 时尤其如此）。
- 延期处理：某里程碑未达标时，剩余条目移入下一里程碑的"前置清单"，不得静默丢弃。
- 每月一次路线图复核：对照 `bench/baseline.toml` 与 CI 趋势，确认性能门槛仍然成立。

## 8. 当前状态（2026-12）

| 里程碑 | 状态 | 备注 |
|---|---|---|
| M0 | 进行中 | plans/docs 落盘中；`clc check`（词法）与 `--version` 已可用；CI 空跑待接入 |
| M1~M9 | 未开始 | 依赖 M0 验收 |

- 状态更新规则：每次里程碑验收后在本文追加一行"完成日期 + 证据链接"，不删除历史行。
