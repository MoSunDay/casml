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

## 3. 已完成

（暂无）
