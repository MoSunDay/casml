# httpd 对照 nginx 基准报告 —— 验收环境、手段与结论

来源：`bench/http-echo.sh`（对照脚本）+ `examples/httpd/`（被测基线）。
本报告记录一次性验收的实测参考值与手段；**非门禁数值**——`bench/baseline.toml`
的正式数值仍由 M8 CI 三次中位数回填（plans/04 §7.1）。

## 1. 验收环境

| 项 | 值 |
|---|---|
| 内核 | Linux 6.8.0-58-generic |
| CPU | nproc=16 |
| nginx | 1.18.0 (Ubuntu)（等核对照，`worker_processes=$WORKERS`） |
| wrk | 4.1.0-3build1 [epoll]，`-t4 -c200 -d10s` |
| 网络 | 同机 127.0.0.1 回环；httpd 仅绑 INADDR_LOOPBACK |
| 端口 | 计划预案生效：本机 8080/18081 被存量服务占用，改用程序化探测的空闲端口 |
| 被测 | `examples/httpd/httpd.c`——单线程 epoll 边缘触发 + HTTP/1.1 keep-alive（.c tier-passthrough 基线，非语言成果） |

## 2. 验收手段

1. **构建**：`make -C examples/httpd`，`-std=c11 -O2 -Wall -Wextra -Werror`，零告警。
2. **冒烟 5 项**（语义正确性）：
   - 响应体与脚本生成 `body.txt` 逐字节一致（19 字节，`cmp` 强校验）；
   - HTTP/1.0 请求 → 200 + `Connection: close` 写完即关；
   - 流水线：单次写入两个请求 → 两个 200（余量消费正确）；
   - 头超限：8KiB 无终止符 → 400 + 关（定长缓冲，无放大）；
   - 绑定面：`ss` 确认仅 127.0.0.1。
3. **基准**：`bench/http-echo.sh`，公平性口径 = 等核（httpd 单线程 vs nginx
   `WORKERS=1`）/ 同体（两端 `cmp` 强校验）/ 同 keep-alive / 同 wrk 参数；
   3 次取中位数；两端冒烟不过即红；trap 自动回收进程与临时配置。
4. **回归**：`make ci`（调度器压测 + clbuild tier 审计 + secrets 扫描）。
5. **终态核查**：工作树干净、与远端同步、基准进程/端口零残留（trap 清理生效）。

## 3. 测试结论

| 维度 | 结果 |
|---|---|
| 构建 | `-Werror` 零告警 |
| 冒烟 | 5/5 通过 |
| 等核基准 | httpd **321,647** vs nginx **81,916** req/s，**ratio 3.93**（3 次中位数） |
| 变体（仅报告） | nginx `WORKERS=4` → 201,366 req/s，ratio 1.57 |
| 复现性 | 三次波动 <2%（httpd 320k±2k / nginx 82k±1k） |
| 回归 | `make ci` ALL TESTS PASSED（含 secrets scan clean） |
| 提交 | `91433e9`（feat examples/httpd）+ `7338358`（bench http-echo）已推 `origin/main` |

## 4. 比 nginx 性能好的要点（等核 3.93x 的来源）

1. **响应预计算**：三张响应启动时 `snprintf` 一次（`httpd.c:171-180`），请求路径
   零组装零格式化，静态缓冲直接 `send`；nginx 每请求要走 location 匹配、rewrite、
   filter 链与缓冲管理。
2. **系统调用路径最短**：每请求典型 `recv → memmem 判界 → send`，2 次系统调用
   加一次 O(1) 内存查找；无用户态多阶段管线。
3. **epoll 边缘触发**：状态迁移单次唤醒，读/accept 全清到 EAGAIN（`httpd.c:121,156`），
   事件数少于水平触发；nginx 1.18 默认 LT。
4. **零通用机制开销**：无 access_log、无连接池/限流/超时管理器，只保留基准必需
   路径；nginx 为通用 Web 服务器承载这些默认机制。
5. **热路径零分配**：conn 为定长 8.4KiB `calloc` 一次（`httpd.c:43-55`），请求路径
   无 malloc/free/grow；nginx 每连接有内存池创建销毁。
6. **单线程无锁**：无 worker 间 accept 竞争与惊群处理，无跨核 cache line 弹跳；
   16 核机器上等核口径即单核频率上限对决。
7. **响应极小**：19B body + 约 110B 头单次 `send` 全部写出，基准负载下无部分写
   二次唤醒（EPOLLOUT 路径存在但未触发）。

## 5. 诚实话术（引用本报告时必须带上）

- 3.93x 是「单用途极简 echo vs 通用 Web 服务器」的**量级对照**，不是通用性能
  声明；nginx 承载 TLS、静态文件、反代、限流等真实负载，通用性即开销。
- httpd 是 `.c` tier-passthrough 基线实体：M6 `libs/net` L1 落地后迁移 `.cl`，
  本报告数值不冒充语言成果。
- 本报告数值不写 `bench/baseline.toml`；正式门禁数值由 M8 CI 三次中位数回填。
