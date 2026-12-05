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

- 状态：B1–B2 已落地（R3-1 完成，2026-12-05：`libs/sched/` 骨架与依赖机检、G/M/P 结构体、无锁 runq、M 池零锁零自旋起停；迭代分配见 `docs/iter/batches.md` §2，落地规划见 `docs/iter/r3-1.md`；R3-2 落地规划已备（docs/iter/r3-2.md），待开工，M7+ ADR 先行）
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

- 落点：`libs/sched/`（目录按模块拆分：GMP 调度内核热路径 `.c` + `.cl` 安全封装；单文件 ≤400 行；禁 class 纯函数式）。
- 验收（并入 M7 对应里程碑）：`examples/channels` 全过（spawn/send/recv/close/join + 关闭残留消息逆序释放断言）；百万 G bench（创建/切换/回收）进 `bench/` 对照 `bench/baseline.toml`；LSan 零泄露；shutdown 全量释放（G 栈 mmap、P 结构、Chan 缓冲）；零新关键字回归——词法 718 断言零回归、`keyword_compat.cl` 不动。

## TODO-S1 · agent 极简 skill——casml 用法入口（.agents/）

- 状态：待开工（docs-only 小项，不占 B1–B9 批次；可与 R3-2 并行）
- 动机：权威用法文档已齐（速查 `docs/agent-guide.md`、规范 `plans/01-language.md`、错误码 `docs/compiler/errors.md`、示例 `examples/`），但 agent 冷启动不知道该读哪份；按 Agent Skills 约定放极简入口，进仓库即知“这门语言怎么用、权威在哪”。
- 落点：`.agents/skills/casml/SKILL.md`（目录随本任务新建并提交；`.gitignore` 未忽略 `.agents`，可直接提交）。
- 形态（极简硬约束：正文 ≤60 行、只指针不复制正文，防与权威文档双份漂移）：
  - frontmatter 仅 `name` + `description` 两个字段（description 写清触发条件：写/改/审 `.cl` 或看 clc 报错时加载）；
  - 一句话模型 + 最小示例（照 `examples/hello.cl`）；
  - 常用命令 3 条：`make build` → `compiler/clc/build/clc check <file>` → `make ci`；报错先查 `docs/compiler/errors.md`；
  - 指针表：`plans/01-language.md`、`docs/agent-guide.md`、`docs/compiler/errors.md`、`examples/`。
- 验收：① SKILL.md ≤60 行、secrets 扫描绿、指针目标全部存在；② 冷启动自测——仅凭 SKILL.md 完成 `clc check examples/hello.cl` 得 `ok:`；③ `make ci` 全绿、`git diff <基线>..HEAD -- compiler/` 为空（docs-only 不碰编译器）。

## 3. 已完成

（暂无）
