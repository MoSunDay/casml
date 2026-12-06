# libs/sched —— libc 依赖纪律（B1/T2）

> 上游：`docs/iter/r3-1.md` §5 约束、`docs/iter/batches.md` §2 R3-1、ADR-012（`.c` 边界模块头部 `// SAFETY:` 不变式）
> 机检单一来源：`tools/check-sched-deps.sh` 顶部白名单数组——**扩依赖必须同一提交内改脚本 + 本文件**，否则机检红。

## 允许清单（白名单，除此之外零依赖）

| 头文件 | 用途 | 状态 |
|---|---|---|
| `pthread.h` | M 内核线程：`pthread_create`/`pthread_join`/`pthread_self` | B2 起 |
| `semaphore.h` | M park 阻塞原语：`sem_wait`/`sem_post`（零忙等挂起） | B2 起 |
| `stdatomic.h` | 无锁 runq / 生命周期状态机（C11 atomics，唯一同步原语） | B2 起 |
| `sys/mman.h` | G 栈分配：`mmap(MAP_STACK)`/`munmap` 严格配对 | B2 起 |
| `time.h` | `clock_gettime`（bench/测试计时）+ `clock_nanosleep`（spawn/偷取失败的**有界休眠退避**；**不用忙等循环**） | R3-2 启用（T3 spawn 退避；§5 授权项） |
| `sys/epoll.h` | netpoller（B8 才允许使用） | 预留 |
| `ucontext.h` | G 执行上下文：`getcontext`/`makecontext`（T3 G 引导 + trampoline）、`swapcontext`/`setcontext`（T5 switchto、测试泵） | R3-2 启用（§5 授权项；ASan fiber 注解见下） |
| `stddef.h`/`stdint.h`/`stdbool.h`/`limits.h`/`string.h`/`errno.h` | 基础类型与 `memset`/`memcpy`/`EINTR` | B1 起 |

引号包含（`"config.h"` 等）仅限本目录内头文件，机检校验存在性。

非 libc 依赖说明：ASan fiber 注解 `__sanitizer_start_switch_fiber` / `__sanitizer_finish_switch_fiber`
以 `__attribute__((weak))` 声明引入（`libs/sched/fiber_asan.h`，R3-2/T3 方案 A），不 include 任何 sanitizer 头；
非 ASan 构建下符号为 NULL、运行期判空跳过，白名单外零依赖纪律不破。

## 红线（机检非零退出）

1. **禁裸 syscall**：`syscall(`、`SYS_*` 常量一律禁止，libc 封装内已含系统调用。
2. **禁内联 asm**：`asm`/`__asm__`（内核态语义归 libc；`libs/kernels` 的 `.asm` 另走 M5 通道）。
3. **禁锁**：`pthread_mutex_*`、`pthread_cond_*`、`pthread_rwlock_*`、`pthread_spin_*` 一律禁止——同步只允许 C11 atomics + POSIX sem（评审修正 2026-12-05：无锁优先，锁是性能负债）。
4. **禁自旋/忙等**：`sched_yield(` 轮询一律禁止；等待只有两种形态——`sem_wait` 阻塞 park、`clock_nanosleep` 有界退避（B4）。

## 不变式要求（ADR-012）

每个 `.c` 文件头部必须有 `// SAFETY:` 注释块，声明：并发契约（谁写谁读、什么序）、
内存配对义务（mmap/munmap、sem_init/sem_destroy）、错误传播路径（返回码语义）。
