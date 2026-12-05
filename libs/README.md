# libs —— 规划中的标准库

sched 已开始落地（R3-1 起，落点 `libs/sched/`）；其余库为规划目标（里程碑定义见 plans/06）。

| 库 | 一句话 | 目标里程碑 |
|----|--------|-----------|
| `core` | alloc（system/arena/pool）、mem、str、fmt、result/option、panic、sync、time、bits | M3 |
| `collections` | vec、map（开放寻址）、ringbuf、smallvec | M6 |
| `io` | file、bufreader/bufwriter、poll 抽象 | M6 |
| `net` | loop（epoll → io_uring/kqueue）、tcp/udp、dns、http/1.1、ws、tls 绑定（示例仅使用 127.0.0.1） | M6 |
| `sched` | 用户轻量进程（GMP 调度、channel；纯库 API 零新关键字，写法类似 Java 虚拟线程）；依赖 libc，运行时参考 Go | M7+（ADR 先行；B1–B2 已落地 R3-1：`libs/sched/` 无锁 runq、M 池零锁零自旋） |
| `log` | 结构化日志 | M6 |
| `json` | JSON 编解码 | M6 |
| `cli` | 命令行参数解析 | M6 |
| `test` | 测试框架（纯函数风格）、compile-fail 支持 | M6（compile-fail 框架本体在 M2） |
| `kernels` | memcpy/memcmp/crc32c/utf8 校验等 `.asm` + `.cl` 封装 | M5 |
| `bindings` | 第三方 C 库绑定约定（每绑定 ≤400 行；.c 边界模块头部 `// SAFETY:` 不变式，ADR-012） | M4+ |

里程碑编号以 `plans/06` 为准；上表与 `plans/05` §2 库总表保持同步。

## 原则

- 一切库都以 C ABI 可用为目标；能绑定现有 C 库就不手写替代品。
- 库的公开 API 属于兼容性契约，变更需走 ADR（见 plans/07-adr）。
