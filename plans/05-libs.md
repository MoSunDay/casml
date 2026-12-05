# 05 · 标准库与生态库（libs）

> 所有库都在本仓库 `libs/` 下，构成 casml 的"标准库 + 生态库"。
> 硬约束：单文件 ≤400 行；禁止 class，纯函数风格；对外 C ABI、对内 `.cl` 安全。

## 1. 总原则

1. **全部以库存在**：语言内置只有最小核心（原语类型、指针、控制流），其余能力一律在 `libs/`。
2. **`.cl` 为主，热路径 `.asm` / `.c` 内核**：默认用 `.cl` 写；仅当 bench 证明必要时，把热循环下沉为 `.asm` / `.c`，`.cl` 侧做安全封装（见 §5）。
3. **目录按模块拆分**：每个模块一个目录，单文件 ≤400 行；超过即按职责再拆，禁止"大杂烩"文件。
4. **纯函数风格**：不使用 class / OOP；不可变数据优先；状态经参数与返回值传递；回调使用 `void (*)(void *ctx, ...)` + ctx，无闭包。
5. **错误处理**：可恢复错误用 `Result`；不可恢复用 `panic`（= abort，ADR-006）。
6. **符号可见性**：默认内部可见，只有 `[[export]]` 外露（ADR-009，与 C 相反）。

## 2. 库总表（原文照录）

| 库 | 模块 | 里程碑 |
|---|---|---|
| core | alloc(system/arena/pool)、mem、str、fmt、result/option、panic、sync(atomic/mutex/cond)、time、bits | M3 |
| collections | vec、map(开放寻址)、ringbuf、smallvec | M6 |
| io | file、bufreader/bufwriter、poll 抽象 | M6 |
| net | loop(epoll→io_uring/kqueue)、tcp/udp、dns、http/1.1、ws、h2(后续)、tls 绑定 | M6 |
| sched | 用户轻量进程（GMP 调度、channel；纯库 API 零新关键字，写法类似 Java 虚拟线程）；依赖 libc，运行时参考 Go | M7+（ADR 先行；B1–B2 已落地 R3-1：`libs/sched/` 无锁 runq、M 池零锁零自旋） |
| log / json / cli / test | 结构化日志、JSON、参数解析、测试框架（纯函数风格） | M6 |
| kernels | memcpy/memcmp/crc32c/utf8 校验等 `.asm` + `.cl` 封装 | M5 |
| bindings/ | 第三方 C 库绑定约定（每绑定 ≤400 行；.c 边界模块头部 `// SAFETY:` 不变式，ADR-012） | M4+ |

补充说明：

- core 的 `alloc` 三种分配器可互换：`system`（malloc/free）、`arena`（批量释放）、`pool`（定长复用）。`owned` 值的 deallocator 由 `[[drop]]` 绑定唯一确定，禁止跨分配器释放（分配器配对，ADR-013 G4）；arena 来源指针不得存入 `owned` 字段逃逸（B006）。
- net 的 loop 首期 epoll，接口预留 `io_uring` / `kqueue` 后端位，不承诺时间点。事件循环采用 redis ae 架构（主循环与平台后端文件分离，参考 `link_repos/redis/src/ae*.c`，git 忽略不提交）。
- `h2` 标注"后续"，不进 M6 验收范围。
- 参考实现仓库：redis 浅克隆至 `link_repos/redis`（git 忽略，永不提交）；数据结构内置清单与 ae 事件循环 TODO 见 `docs/iter/backlog.md`。
- sched 零新关键字铁律（GMP 运行时与 channel 全为纯库 API，`owned`/`move`/`import`/`raw` 4 词集合与词法/语法不动）及批次编排见 `docs/iter/backlog.md` TODO-R3 与 `docs/iter/batches.md`。

## 3. 网络框架落点：`libs/net`

"之前的网络框架"整体迁移至 `libs/net`，保持**三层抽象**：

```text
┌──────────────────────────────────────┐
│ L3 协议层：http/1.1、ws、dns          │  ← .cl
├──────────────────────────────────────┤
│ L2 传输层：tcp/udp、tls 绑定          │  ← .cl + bindings
├──────────────────────────────────────┤
│ L1 事件层：loop(epoll)               │  ← .cl（热路径可 .asm）
└──────────────────────────────────────┘
```

接口示意（原文照录）：

```c
// libs/net/net.h（自动生成的 C 消费者头）
typedef struct cl_net_Loop cl_net_Loop;
cl_net_Loop *cl_net_loop_new(void);
int  cl_net_listen(cl_net_Loop *, const char *ip, u16 port);
void cl_net_run(cl_net_Loop *);

// libs/net/tcp.cl（.cl 内部，受借检保护）
[[export]] int net_listen(Loop *lp, const char *ip, u16 port);
[[export]] void net_run(Loop *lp);
```

迁移注意：

- 旧框架中的回调若带闭包语义，一律改为 `ctx` 显式传参。
- 对外暴露的函数名保持稳定；内部重构不影响 C 消费者。
- 监听地址 / 端口一律由调用方传入（示例默认 `127.0.0.1:8080`）。

## 4. 接口与安全原则

1. **对外 C ABI + 对内 `.cl` 安全**：边界函数使用 `[[export]]` + `[[repr(C)]]`，边界内部享受借检与 `Result`。
2. **回调用 `void (*)(void *ctx, ...)` + ctx**：无闭包、无捕获；生命周期由调用方保证，API 文档必须写明 ctx 的有效范围（ADR-004）。
3. **TLS**：私钥 / 证书路径运行时传入（环境变量），不入库；示例用脚本生成自签名证书，产物加入 `.gitignore`（见 `plans/08-security.md`）。
4. **绑定约定**：每个绑定 ≤400 行；绑定以 `.c` 模块为不安全层，模块头附 `// SAFETY:` 不变式与 extern 生命周期契约注解（`02` §3.1）；extern 必须显式声明（clcheck 强制）；C 资源经 `owned` 包装类型进入所有权体系（`[[drop(fn)]]` 绑定析构，`01` §3.3、ADR-013）。

## 5. 性能注记

- net / kernels 的热路径允许 `.asm` 内核 + `.cl` 安全封装，这是"≥ Rust 基线"门槛（ADR-011）的主要兑现点。
- `core.alloc` 提供 arena / pool 以减少 malloc 压力：连接级 arena、消息级 pool，热路径零系统分配。
- 所有性能主张必须进入 `bench/`，并对照 `bench/baseline.toml`（见 `plans/04-tooling.md` §7）。
- `.asm` 内核必须附 C 可调用原型与测试；x86-64 优先，其余平台回退 `.c` 实现。

## 6. 模块细则（节选）

### 6.1 core

| 模块 | 关键 API（示意） | 备注 |
|---|---|---|
| alloc.system | `sys_alloc(size) -> *u8`、`sys_free(p)` | 直接包装 malloc/free |
| alloc.arena | `arena_new() -> Arena`、`arena_alloc(&a, size)`、`arena_free_all(&a)` | 批量释放，O(1) |
| alloc.pool | `pool_new(slot_size, slots)`、`pool_get` / `pool_put` | 定长槽位复用 |
| str | `str_from(ptr, len)`、`str_eq`、`str_find` | 非拥有切片，借检保护 |
| result/option | `Result[T, E]`、`Option[T]` | 是否入 core 泛型待定（见 07 开放问题 Q2） |
| sync | `atomic_u32`、`Mutex[T]`、`Cond` | 基于 C11 atomics / pthread 绑定 |
| bits / time | 位运算辅助、单调时钟 | 纯函数，无全局状态 |

### 6.2 collections

- `vec`：连续数组，扩容策略 1.5×；`smallvec` 内联 N 个元素避免堆分配。
- `map`：开放寻址（线性探测），键支持整数 / 字符串哈希，负载因子 0.75。
- `ringbuf`：首期无锁 SPSC，MPSC 后置。

### 6.3 io

- `file`：open / read / write / close 的薄封装，返回 `Result`。
- `bufreader` / `bufwriter`：固定缓冲，减少 syscall；与 net 的 loop 共用 poll 抽象。

### 6.4 net 细节

- loop：`loop_new()`、`loop_run()`、`loop_stop()`；epoll 首期，接口不暴露 backend 细节。
- tcp：`listen` / `connect` / `accept` / `send` / `recv`；udp：`bind` / `sendto` / `recvfrom`。
- dns：首期仅 `getaddrinfo` 绑定（阻塞），异步解析后置。
- http/1.1：解析器与路由器分离，路由表为纯数据，处理器为纯函数 + ctx。
- tls：绑定 OpenSSL（`openssl = { system = true }`），仅暴露握手 / 读写，不管理证书文件。

### 6.5 log / json / cli / test

- log：结构化字段（key-value），内置字段黑名单脱敏（见 08）。
- json：零拷贝解析器 + DOM 两种 API，错误用 `Result`。
- cli：声明式参数表，生成帮助文本；监听地址示例默认 `127.0.0.1`。
- test：纯函数风格断言 + compile-fail 注册；不使用类与继承式 fixture。

### 6.6 kernels

| 内核 | 说明 | 封装 |
|---|---|---|
| memcpy / memcmp | 大块拷贝 / 比较，SSE2 / AVX2 分支 | `.cl` 安全封装做长度 / 空指针检查 |
| crc32c | CRC-32C（Castagnoli），硬件指令可用时启用 | 用于校验与哈希 |
| utf8 校验 | SIMD 加速 UTF-8 合法性检查 | `str` 模块依赖 |

## 7. 目录布局

```text
libs/
├── core/
├── collections/
├── io/
├── net/
├── log/
├── json/
├── cli/
├── test/
├── kernels/
└── bindings/
```

每个库目录内再按模块拆子目录；根目录只放 `cl.toml`（若独立成包）与 `README.md`。

## 8. 使用示例

### 8.1 C 消费者调用 `libs/net`

```c
// consumer.c —— C 侧只依赖自动生成的 net.h
#include "net.h"

int main(void) {
    cl_net_Loop *lp = cl_net_loop_new();
    if (lp == NULL) return 1;
    // 仅监听回环地址；端口由配置 / 环境变量决定
    if (cl_net_listen(lp, "127.0.0.1", 8080) != 0) return 1;
    cl_net_run(lp);
    return 0;
}
```

### 8.2 `.cl` 处理器注册（纯函数 + ctx）

```c
// apps/echo.cl —— 处理器无闭包，状态经 ctx 传递
fn on_request(void *ctx, Request *req, Response *res) -> void {
    Config *cfg = (Config *)ctx;
    response_set_body(res, req->body);
    log_info("echo", cfg->name);   // 日志字段受黑名单脱敏保护
}

[[export]] int app_main(int argc, char **argv) {
    Config cfg = config_from_env();          // 地址 / 端口来自 env
    Loop *lp = loop_new();
    http_handle(lp, "/echo", on_request, &cfg);
    return loop_run(lp);
}
```

- 上面仅为接口示意，语法以 M1 解析器落地为准。
- `on_request` 不捕获任何环境状态；`cfg` 的有效期由 `app_main` 保证（ADR-004）。

## 9. 稳定性与演进策略

| 层级 | 稳定性承诺 | 变更方式 |
|---|---|---|
| `[[export]]` C ABI | 一旦发布即冻结 | 只增不改；破坏性变更必须新版本号并保留旧符号 |
| `.cl` 公开 API | 里程碑内稳定 | 跨里程碑可改，需在 changelog 记录 |
| 内部实现 | 无承诺 | 随时重构，测试套为准 |

- 弃用流程：标注 `[[deprecated]]` → 两个里程碑缓冲 → 删除；`[[deprecated]]` 是否进入语言特性待 M3 评审。
- 冻结产物（`--emit-c` 输出）视为 ABI 的一部分，修改冻结示例必须走 ADR。
