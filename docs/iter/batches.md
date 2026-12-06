# TODO-R3 批次编排——sched 用户轻量进程（GMP）

> 文档编号：docs/iter/batches　状态：待开工（M7+，ADR 先行）　上游：`docs/iter/backlog.md` TODO-R3（铁律：零新关键字）、`plans/05` 库总表 sched 行
> 本文只做批次编排与检查项；迭代分配（R3-1 – R3-5）见 §2，首个迭代落地规划见 `docs/iter/r3-1.md`，R3-2 落地规划见 `docs/iter/r3-2.md`；运行时模型细则在 B6 的 ADR 过审后回写本文与 `plans/05`。

## 1. 批次总表（B1–B9）

| 批次 | 内容 | 依赖 | ADR 先行 |
|---|---|---|---|
| B1 | 依赖纪律与骨架：`libs/sched/` 目录划分、libc 依赖清单（pthread/epoll/ucontext/`mmap(MAP_STACK)`/clock_gettime，禁裸 syscall）、G/M/P 结构体草案（纯 struct + 纯函数，禁 class） | — | 否 |
| B2 | M 启动与 P 绑定：pthread 内核线程池、P 本地状态（runnext、本地队列、G 栈复用池） | B1 | 否 |
| B3 | 调度循环与队列：G 本地队列（批量吞吐）、全局队列、findrunnable 兜底序（本地 → 全局 → 偷 → netpoller） | B2 | 否 |
| B4 | work-stealing：随机受害者、偷一半、失败退避与退避上限（禁自旋忙等，见 §4 零锁纪律） | B3 | 否 |
| B5 | 上下文切换：ucontext 保存/恢复、G 栈 mmap 分配与池化复用、yield/sleep 挂起点 | B2 | 否 |
| B6 | 运行时主体定稿：GMP 交互全图、抢占点取舍（协作式优先）、netpoller 挂 R2 ae loop 方案、Thread/Chan 句柄所有权与 drop 顺序；零新关键字（spawn/Thread/Chan/yield 全为库符号，写法对照 Java 虚拟线程） | B3/B4/B5 | **是** |
| B7 | channel：`chan_new/send/recv/close`（owned Chan 句柄）、send 即 move 借检、close 残留消息 drop glue 逆序释放 | B6 | 否 |
| B8 | netpoller 落地：阻塞 IO 挂 `libs/net` L1 事件循环（挂起/唤醒 G），epoll 就绪 → G 就绪队列 | B6（联调依赖 TODO-R2） | 否 |
| B9 | B009/flush 补丁：B009 跨 yield 借用错误码登记（契约先于实现，先改 `docs/compiler/errors.md`）+ channel 关闭 flush 语义补丁（关前排空策略与 join 语义对齐） | B7/B8 | 否 |

## 2. 迭代分配（R3-1 – R3-5）

迭代 = 一次可验收增量；迭代内批次仍按每批独立 commit 提交，整迭代退出条件全 PASS 才进下一迭代。

| 迭代 | 批次 | 主题 | 入口条件 | 退出条件（验收证据） | 状态 |
|---|---|---|---|---|---|
| R3-1 | B1、B2 | 骨架与内核线程：`libs/sched/` 目录与构建、libc 依赖机检、G/M/P 结构体草案、M 池起停、P 状态与 runq | TODO-R3 转进行中；M0 构建资产即可（纯 C 内核，不依赖 clc 管线） | `make ci` 全绿；依赖机检红绿双向验证；M 池起停测试 + LSan 零泄露；`git diff <迭代基线>..HEAD -- compiler/` 为空 | 已完成（2026-12-05，基线 `3933b83`：`make test` 全绿、机检红绿双向、M 池多轮起停 + runq 并发压测 LSan 零泄露、`compiler/` 零 diff；落地规划见 `docs/iter/r3-1.md`） |
| R3-2 | B3、B4、B5 | 最小可运行调度：调度循环、work-stealing、ucontext 切换；spawn/yield/join 最小闭环 | R3-1 退出全 PASS | 并发冒烟（1e5 G 创建/切换/回收）无死锁；work-stealing 压测通过；LSan 零泄露 | 已完成（2026-12-06，基线 `d9766ea`：`make ci` 全绿含 1e5 冒烟/steal 压测/yield 链/guard page 断言，LSan 零泄露，TSan 零报告，`git diff d9766ea..HEAD -- compiler/` 为空；迭代提交 `fbf372f`–`d523f61`，逐项证据见 docs/iter/r3-2.md §2/§8） |
| R3-3 | B6 | 运行时模型定稿（ADR 先行，零实现代码） | R3-2 退出全 PASS | ADR 过审；§3 B6 详单检查项 4 条全 PASS（含"确认未动 4 词集合与词法/语法"） | 待开工 |
| R3-4 | B7、B8 | channel 与 netpoller | R3-3 ADR 合入；TODO-R2 net L1 已可联调 | `examples/channels` 全过；netpoller 挂 `libs/net` L1 联调通过 | 待开工 |
| R3-5 | B9 | B009/flush 补丁与收口 | R3-4 退出全 PASS | B009 登记先行合入；百万 G bench 基线；LSan 零泄露；shutdown 全量释放 | 待开工 |

规则：

- R3-3 是硬门禁，B7–B9 严禁抢跑（对齐 §3 B6 详单检查项与 §4 编排规则"禁止越批"）。
- 迭代开工时记录基线提交（`git rev-parse HEAD`），完工自检 `git diff <基线>..HEAD -- compiler/` 必须为空。
- 回退：验收不过 revert 该迭代全部 commit（批次独立 commit 保证可回退），修复后重跑退出条件。
- 每迭代开工/完工回写本表状态列与 `docs/iter/backlog.md` TODO-R3 状态行。

## 3. B6 详单（ADR 先行批）

B6 动实现之前必须先过 ADR；ADR 覆盖：G/M/P 划分、调度循环、抢占点、netpoller 挂接、channel 所有权生命周期。

ADR 先行检查项（全部 PASS 才进 B7–B9）：

1. 运行时模型 ADR 过审：G/M/P 划分、findrunnable 兜底序、抢占点取舍（协作式优先，信号抢占另立 ADR）。
2. 依赖 libc 纪律确认：清单内 libc 封装之外零依赖，禁裸 syscall；`.c` 边界模块头部 `// SAFETY:` 不变式（ADR-012）。
3. **确认未动 4 词集合与词法/语法**：`owned`/`move`/`import`/`raw` 集合不变，词法与语法零改动；词法 718 断言零回归；`keyword_compat.cl` 不动；`git diff compiler/` 为空——spawn/Thread/Chan/yield/channel 一律是 `libs/sched` 库符号，零新关键字。
4. 所有权与 drop 顺序确认：Thread/Chan owned 句柄、`join`/`close` 消耗句柄、channel 关闭残留消息逆序释放。

## 4. 编排规则（B1–B5）

- B1 串行先行：骨架与依赖纪律是后续所有批次的地基。
- B2 落地后 B3 与 B5 并行（队列与上下文切换互不依赖）；B4 在 B3 之后。
- 联调点：B3 ∩ B5 = yield 在本地队列上的重入（yield 后 G 回到本 P 队尾）；B6 定稿前内部 API 一律视为可变，不对外承诺。
- 禁止越批：B7–B9 必须等 B6 的 ADR 先行检查项全 PASS。
- 零锁零自旋（评审修正 2026-12-05，B1–B9 全批次有效）：同步原语只许 C11 atomics + POSIX 信号量；锁原语与忙等让步由 `tools/check-sched-deps.sh` 机检红线；B4"自旋上限"按此改为"退避上限"（有界休眠退避）。

## 5. 验收与提交流程

验收（并入 M7 对应里程碑，全部可执行 / 可查看）：

- `examples/channels` 全过：spawn/send/recv/close/join 正确性 + 关闭残留消息逆序释放断言（含 drop 计数）。
- 百万 G bench：1e6 轻量线程创建/切换/回收进 `bench/`，对照 `bench/baseline.toml` 出基线。
- LSan 零泄露；shutdown 全量释放：G 栈 mmap、P 结构、Chan 缓冲逐一释放，退出前零存活分配。
- 零新关键字回归：词法 718 断言零回归；`keyword_compat.cl` 不动；`git diff compiler/` 为空（sched 全部落在 `libs/` 与 `runtime/`）。

提交流程：

- 每批一个独立 commit（`feat(libs/sched): B<n> ...` / `docs: ...`），描述注明依赖批次与验收证据。
- `make ci` 全绿（含 audit 三门禁与 secrets 扫描）后才提下一批；`link_repos/` 永不提交（参考仓库只读，含 go）。
- B6 的 ADR 与 B9 的 B009 登记（`docs/compiler/errors.md`）各自单独 commit，契约先于实现。
