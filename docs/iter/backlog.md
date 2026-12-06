# 迭代待办（backlog）

> 文档编号：docs/iter/backlog　状态：持续追加　约定：每项 TODO 有编号、参考位置、落点、里程碑、验收；完成后在 §3 标记并把细则移入对应 iter 文档。

## 1. 参考仓库约定（link_repos/）

- 参考用第三方仓库一律浅克隆到 `link_repos/<name>`；`.gitignore` 已忽略整个目录，**永不提交**。
- 重新拉取：`git clone --depth 1 https://github.com/redis/redis.git link_repos/redis`
- **只借鉴设计与算法，不拷贝代码**：redis 许可随版本变化（7.x 为 BSD-3；8.x 起 RSALv2/SSPLv1/AGPLv3 三选），拷码有合规风险；确需拷码必须先过 ADR 许可决策并保留原始许可头。
- 参考仓库不参与 `make test` 与 secrets 扫描（git 忽略后 `git ls-files --exclude-standard` 自动跳过）。

## TODO-R1 · 常见数据结构内置官方库（参考 redis）

- 状态：待开工（M3 core v0 起，M6 collections 收口）
- 参考位置：`link_repos/redis/src/{sds,adlist,dict,intset,listpack,t_zset,rax}.{c,h}`

| redis 结构 | 值得搬的设计 | casml 官方库落点 | 里程碑 |
|---|---|---|---|
| sds | 动态字符串：长度前置头 + O(1) len、二进制安全、空间预分配/惰性缩容 | `libs/core/str`（SDS 式布局，`owned` 包装 + `[[drop]]` 绑定释放） | M3 |
| dict | 渐进式 rehash：双表 + 每操作步进迁移，rehash 不停顿 | `libs/collections/map`（借鉴渐进迁移思路） | M6 |
| listpack/ziplist | 紧凑连续编码，小集合内存友好 | `libs/collections/smallvec` 布局参考 | M6 |
| adlist | 双端链表 | `libs/collections`（低优先，vec/ringbuf 先行） | M6+ |
| intset | 有序整数集合，按元素宽度升级编码 | `libs/collections`（可选） | M6+ |
| t_zset/zskiplist | 跳表 + 幂次概率分层，范围查询 O(log n) | `libs/collections/sortedset`（可选） | M7+ |
| rax | 基数树（前缀压缩） | `libs/collections`（可选） | M7+ |

- 落点纪律：纯函数式重写（禁 class）；单文件 ≤400 行；资源经 `owned` + `[[drop]]`；错误经 `Result`。
- 验收：每结构单元测试 + 差分对照（同输入序列操作结果与 redis 一致；迭代顺序不做承诺）；性能进 `bench/` 对照 `bench/baseline.toml`，热路径必要时下沉 `.asm`/`.c`（05 §5）。

### R1 定案点（2026-12-06 评审）——三件套 / Set=Dict / 两处规范矛盾

- **Set = Dict 复用（redis 源码实证）**：redis 自己就这么做——`t_set.c:1790-1802` `setDictType` 且 `no_value=1`；
  intset/listpack 只是小编码优化，不实现零语义损失（表中本就标"可选"）。
  `libs/collections/set` 落点 = dict 的 no_value 视图，不另起数据结构。
- **List 定案**：用户面 = 动态数组 vec 骨架（连续内存、O(1) 摊还 push）；adlist/quicklist 思路只作内部优化位，
  不暴露为独立用户类型（对齐 05 §6.2 `vec` 主位）。
- **矛盾 1（str）定案点**：`plans/05:93` 写 str 是非拥有切片，`plans/06:64` M3 行与上表写 SDS 式 owned 动态串——
  开工前定名分层（如 owned `Str` 动态串 vs `[]u8`/切片视图），一词一义不得混用；定案后回写 05 §6.1。
- **矛盾 2（dict）定案点**：`plans/05:101` §6.2 定开放寻址（线性探测），redis dict 是链式 + 渐进 rehash——
  用户已定"参考 Redis"，倾向 redis 式；定案后回写 05 §6.2（规范先行）。
- **const 联动**：三件套的 const 视图依赖 TODO-L3 的 const 分层定案，TODO-L3 先行。

## TODO-R2 · ae 事件循环架构 → net L1 事件层（tcp/http 后端框架）

- 状态：待开工（M6）
- 参考位置：`link_repos/redis/src/ae.c`、`ae.h`、`ae_epoll.c`、`ae_kqueue.c`、`ae_select.c`、`ae_evport.c`；辅助理解 `networking.c`（client 结构与读写事件编排）

要点搬移清单：

- **后端文件分离**：主循环 `ae.c` 与平台后端 `ae_<backend>.c` 解耦、编译期选后端——对应 `libs/net` L1 `loop(epoll)`，接口预留 io_uring/kqueue 后端位（05 §3）。
- **事件状态机**：READABLE/WRITABLE 位掩码 + fired 就绪数组，单轮批处理；`serverCron` 式周期任务挂时间事件。
- **定时器**：评估 redis 的时间事件实现（无序链表 + O(n) 扫描）与本方案最小堆的取舍，M6 定案。
- **回调形态**：`aeFileProc(fd, clientData, mask)` ≈ casml 纯函数 + ctx（05 §4：`void (*)(void *ctx, ...)` 无闭包，ctx 期限 'static，违规 B005）。
- **内存策略**：连接级 arena、消息级 pool（05 §5）挂到 loop 的 clientData 上，热路径零系统分配。

casml 化改造点：fd 与注册句柄经 bindings `owned` 包装（G2，绕过即 E107）；loop 停止后 owned 资源按逆序自动释放（drop 全路径，不手写 close）。

- 落点：`libs/net/src/loop.cl`（`.cl` 安全封装）+ 热路径 `.c`/`.asm` 内核（epoll syscall 薄封装）；tcp/udp/http1.1/ws 全部构建在 L1 之上（05 §3 三层图）。
- 验收（并入 M6）：`examples/echo` 基于 L1 loop 完成压测出基线；HTTP/1.1 解析测试全过；epoll 后端必选，kqueue/io_uring 靠接口位可切换。

## TODO-R3 · 用户轻量进程 sched——运行时参考 Go GMP，语法零新增，纯库 API（写法类似 Java 虚拟线程）

- 状态：B1–B2 已落地（R3-1 完成，2026-12-05：`libs/sched/` 骨架与依赖机检、G/M/P 结构体、无锁 runq、M 池零锁零自旋起停；迭代分配见 `docs/iter/batches.md` §2，落地规划见 `docs/iter/r3-1.md`；R3-2 已完成（2026-12-06：B3 runq 多消费者化/全局队列与防惊群唤醒 + B4 xorshift work-stealing + B5 G 生命周期 spawn·join/ucontext switchto·yield/guard page；1e5 冒烟与 4P 压测过、LSan 零泄露、TSan 零报告、`compiler/` 零 diff；证据见 docs/iter/r3-2.md §2/§8；下一步 R3-3 B6 ADR 先行））
- 参考位置：**运行时模型**参考 Go（GMP 调度、本地队列、work-stealing、netpoller），只借鉴设计不拷码（同 §1 纪律；如需对照可 `git clone --depth 1 https://github.com/golang/go link_repos/go`，git 忽略永不提交）；**写法形态**对照 Java 虚拟线程 `Thread.ofVirtual().start(task)`（零新关键字的 "new threading" 纯 API 写法）。

### 铁律：零新关键字（硬约束）

- **不新增任何关键字**：调度/线程/channel 全部是普通函数调用 + owned 句柄；`sched`/`Thread`/`Chan` 都是库符号，不是语法。
- **4 词铁律不破**：`owned`/`move`/`import`/`raw` 集合不动，词法与语法不动；send 处的 `move` 是既有 4 词之一，不是新语法。

```c
// 全部是库 API，没有任何新关键字——与 Java Thread.ofVirtual().start(task) 同形态
import sched;

int worker(void *ctx) { /* ... */ return 0; }

int main(void) {
    owned sched::Thread *t = sched::spawn(worker, ctx);   // new 一个轻量线程
    int rc = sched::join(t);                              // join 消耗句柄
    return 0;
}
```

```c
// channel 同样是 API：owned Chan 句柄 + 函数调用；"send 即 move" 由 owned 形参自动成立，无需新语法
owned sched::Chan *ch = sched::chan_new(sizeof(Msg), 64);
sched::send(ch, move(msg));      // move 是既有 4 词之一，不是新语法
owned Msg *m = sched::recv(ch);
```

### 三方对照（语法糖不抄，只抄纯 API 形态）

| 能力 | Go（语法糖，不抄） | Java（纯 API，抄形态） | casml sched（纯库 API） |
|---|---|---|---|
| 起轻量线程 | `go f()` | `Thread.ofVirtual().start(task)` | `owned sched::Thread *t = sched::spawn(worker, ctx);` |
| 收尾 | 隐式结束 | `t.join()` | `sched::join(t);`（join 消耗 owned 句柄） |
| 发送 | `ch <- v` | — | `sched::send(ch, move(msg));`（send 即 move） |
| 接收 | `v := <-ch` | — | `owned Msg *m = sched::recv(ch);` |

### 运行时模型（GMP）

- **G/M/P**：G 为轻量执行体（`sched::Thread` 句柄背后的调度状态）；M 为 pthread 内核线程；P 为逻辑处理器，持本地队列与 G 栈复用池。
- **本地队列 + work-stealing**：调度循环优先跑 P 本地队列，空则按序兜底——全局队列 → 随机受害者偷一半 → netpoller 就绪任务。
- **netpoller 挂 R2**：阻塞 IO 挂 TODO-R2 的 `libs/net` L1 ae 事件循环，不另起事件循环。
- **依赖 libc 纪律**：只用 pthread / epoll / ucontext / mmap（MAP_STACK）/ clock_gettime 等 libc 封装，禁裸 syscall；`.c` 边界模块头部 `// SAFETY:` 不变式（ADR-012）。

### 生命周期设计

- `Thread`/`Chan` 句柄 owned 化：`[[drop(fn)]]` 绑定唯一释放路径；`join` 消耗 Thread 句柄，`close` 消耗 Chan 句柄。
- channel 关闭：残留消息按入队**逆序**跑 drop glue 后释放缓冲（对齐 drop 逆序纪律）。
- send 即 move：所有权随 `move(msg)` 移交 channel，借检静态排除 use-after-send 竞争。

### M7 NLL 必答风险（ADR 必答）

- **跨 yield 借用**：G 挂起期间借用仍活跃 → yield 点视为借用屏障；保守版 = yield 时要求无活跃借用（新增错误码 B009 登记，契约先于实现，见批次 B009/flush 补丁）。
- **ctx 'static**：spawn/回调 ctx 期限 'static（对齐 B005 回调期限），栈上局部不得逃逸进 G。

### 无畏并发数据共享（B6 ADR 必答）

- **现状诚实回答：还不支持，且是刻意的**——R3-2 后 G 之间零数据共享：spawn 的 ctx 期限 `'static`
  （栈不可逃逸，B005）、无 channel（B7 未落地）、join 消耗句柄。共享规则被 B6 ADR（R3-3，ADR 先行硬门禁）
  刻意推迟——**数据共享契约必须先于实现**。
- casml 化设计方向（零新关键字，全部由既有 4 词推导）：
  - **spawn 边界 = 所有权 move 移交**：跨 G 数据要么独占移交（owned + move），要么 `const T*` 共享借用——
    数据竞争由借检在**编译期**排除，运行时零成本。
  - **共享可变状态唯一通道 = 同步原语**：B7 channel 的 send=move 衔接借检；B6 定 sync 包装形态。
  - **Thread 句柄 owned 化 + drop glue = join**：把"未 join 泄露"从运行时兜底问题
    （R3-2 收口已补 shutdown 孤儿清扫）变成编译期问题。
- **ADR 必答 6 条**：
  1. ctx 所有权 / `'static` 细化——spawn ctx 的所有权判据与期限规则
  2. `const T*` 跨 G 合法性判据——被借对象生命周期覆盖 G 全程的证明义务归谁
  3. 全局可变状态禁令/包装——可变全局只经 sync 原语暴露的形态
  4. channel 借检衔接——send=move 与 B009 yield 借用屏障的关系
  5. drop glue = join 兜底——未显式 join 的 Thread 句柄 drop 语义（隐式 join 亦或编译报错）
  6. borrowck 与运行时断言分工——哪些竞争靠编译期排除、哪些留运行时显式检查

- 落点：`libs/sched/`（目录按模块拆分：GMP 调度内核热路径 `.c` + `.cl` 安全封装；单文件 ≤400 行；禁 class 纯函数式）。
- 验收（并入 M7 对应里程碑）：`examples/channels` 全过（spawn/send/recv/close/join + 关闭残留消息逆序释放断言）；百万 G bench（创建/切换/回收）进 `bench/` 对照 `bench/baseline.toml`；LSan 零泄露；shutdown 全量释放（G 栈 mmap、P 结构、Chan 缓冲）；零新关键字回归——词法 718 断言零回归、`keyword_compat.cl` 不动。

## TODO-L1 · import 命名空间 P0 定案清单（M1 T1 前置硬门）

- 状态：待开工（M1 parser T1 前必须定案，否则解析器返工；规范先行——本条不动 plans 正文，定案后回写）
- 背景：import 命名空间方向评审通过（优于 Python：无 glob/`from *` 污染——EBNF 只有整模块导入；
  强制 DAG 无循环导入地狱；无 re-export 链——来源永远全路径可静态追溯；
  4 上下文词 + `cl$` 转义——内建不可遮蔽），但有 3 个 P0 硬伤 + 1 处规范自相矛盾。
- 参考位置：`plans/01:283-287`（模块语义）、`plans/01:73` vs `plans/02:173` vs `plans/05:54`（C 符号映射三处打架）、
  `plans/01:284` vs `plans/01:166`/`docs/agent-guide:55`（全限定矛盾）

12 条定案清单（逐条过审后回写 plans/01 + errors.md）：

1. **模块根/文件映射**：`import core;` 对应目录还是文件（`plans/01:283` 只写"按文件组织"，模块根未定义）
2. **搜索路径**：import 解析的搜索路径顺序与来源
3. **同名冲突裁决**：`foo.cl` 与 `foo/` 并存时取谁（或定为编译错误）
4. **`[[export]]` 拆两级 · .cl 可见性**：改为 Rust `pub` 式"对其他模块可见"
   （现状一词两义：`plans/01:287` 同时承担"外露给其他模块"与"导出给 C"）
5. **`[[export]]` 拆两级 · C ABI**：导出给 C 另用独立属性（按字面 `core::Str` owned 类型无法跨模块使用是硬伤）
6. **`#include` 定位**：`.cl` 内 `#` 现非词法合法字节（`#include` 触 E003 非法字符），与 `plans/01:286`
   "仅用于 C 头文件"、`plans/06` M4 `cc -E` 头导入三者的关系与豁免形态需定案
7. **extern 传播**：extern 声明是否随 import 传播（现状：不随）
8. **模块名→C 符号映射**：`plans/01:73`（`net::` 即前缀）vs `plans/02:173`（前缀策略由包自定）vs
   `plans/05:54`（生成 `cl_net_*`）三处打架定一处
9. **全限定矛盾裁决**：`plans/01:284` hygiene 要求模块路径限定（`net::Socket`）vs
   `plans/01:166`/`docs/agent-guide:55` 示例无限定
10. **import 分隔符定稿**：EBNF 已定 `::`，全部文档示例统一 `::` 禁点号（agent-guide 点号笔误已随手修）
11. **errors.md 登记模块类错误码**：模块不存在/循环导入/可见性不足等入号段规则
12. **定案回写**：以上逐条回写 `plans/01` §模块 + `docs/compiler/errors.md`，回写过审后 M1 T1 方可开工

- 落点：`plans/01-language.md` §模块、`docs/compiler/errors.md`
- 验收：12 条逐条有定案与回写 diff；`docs/agent-guide.md` 示例与规范零矛盾；`docs/iter/m1.md` T1 前置勾选本项

## TODO-L2 · 结构体接口（Rust trait 形态）——两路线 ADR 定案

- 状态：待开工（语法进 `plans/01` EBNF 须在 M1 T1 前；语义检查属 M3 `sema/mono`；先过 ADR）
- 背景：结构体接口可行，两条路线需 ADR 定案；`plans/00:54` "不引入 trait 对象/vtable 层"红线的边界需 ADR 划清。

- **路线 A（推荐，零新关键字）**：`[[interface]]` 函数指针表 struct + `[[impl(Shape)]]` 标注——
  该属性形态已被现文法接受（`plans/01:346` `attr_item := ident [ "(" ident ")" ]`）；
  本质是手动 vtable 的编译期强化（签名/完备性由 clc 校验）；静态分发单态化，显式 `dyn` 才付费
  （对齐 `plans/00:86`/`plans/00:133`）。
- **路线 B（`interface`/`impl` 上下文关键字）**：更 Rust 味，但 4→6 词须走 ADR（先例 ADR-012），
  动 `cl$` 集合 + 词法 718 断言。
- **红线边界（ADR 必答）**：接口 vtable 是显式选择加入（opt-in），drop glue 仍无 vtable——
  "不引入 trait 对象/vtable 层"铁律不破的判定标准写进 ADR。
- 落点：语法进 `plans/01-language.md` EBNF（M1 T1 前）→ 语义检查属 M3 `sema/mono`；clc 现状 M0 仅词法，窗口正好
- 验收：ADR（`plans/07`）定路线；EBNF 产生式回写；compile-fail 用例（接口未实现完/签名不符/dyn 付费点）随 M1/M3 批次落地

## TODO-L3 · const 分层定案（指针层已有，值/字段/owned 层空白）

- 状态：待开工（与 TODO-R1 三件套 const 视图联动，规范先行）
- 现状：指针层已有定义——`const T*` = 共享借用（`plans/01:115` 指针三档、`plans/01:234` 借用规则）；
  值/字段/owned 层全空白（EBNF type 产生式无 const）。
- 定案点：
  - `const T`（值不可变）与 `const T*`（共享借用）的关系与语法位
  - struct 字段级 const（声明期固定字段）是否进 MVP
  - owned 句柄的 const 视图（如 `const Str` 只读视图 vs `[]u8` 可变视图，联动 TODO-R1 矛盾 1 定案）
- 落点：`plans/01-language.md` EBNF type 产生式 + 对应语义节
- 验收：const 全层级语义表 + EBNF 产生式回写；TODO-R1 三件套 const 视图设计引用本定案

## 3. 已完成

- **TODO-S1 · agent 极简 skill——casml 用法入口（.agents/）**（2026-12-05，提交 `3636cff`）：
  `.agents/skills/casml/SKILL.md`（43 行，≤60 达标）——frontmatter 仅 `name`+`description`（触发条件：写/改/审 `.cl` 或看 clc 报错时加载）；
  一句话模型 + 最小示例（照 `examples/hello.cl`）+ 常用命令 3 条（`make build` → `clc check <file>` → `make ci`，报错先查 `docs/compiler/errors.md`）+ 权威指针表
  （`plans/01-language.md`、`docs/agent-guide.md`、`docs/compiler/errors.md`、`examples/`，只指针不复制正文防漂移）。
  验收：① 行数/secrets/指针存在性全过；② 冷启动自测 `clc check examples/hello.cl` → `ok: 20 tokens`；③ `make ci` 全绿、`compiler/` 零 diff。

