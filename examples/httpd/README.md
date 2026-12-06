# examples/httpd —— 最小 HTTP/1.1 echo 服务器（.c 基线）

## 是什么

单线程 epoll（边缘触发）+ HTTP/1.1 keep-alive 的 echo 服务器，作为 **tier-passthrough
的 `.c` 基线实体**：可跑、可基准，用于给 M6 `libs/net` 事件循环与 M8 基准体系提供对照物。

## 不是什么（诚实边界）

- **不是 clc/.cl 语言成果**。casml 当前处 M0（仅词法器），`.cl` 无法编译运行；
- 仓库铁律 2 允许 tier 直通（`.cl <-> .c/.asm` 双向迁移）：M6 `libs/net` L1 落地后，
  本目录连接管理逻辑将原样迁为 `.cl`，届时 `.c` 版降级为迁移对照；
- 不接 `libs/sched`：M6 netpoller 落地前，单线程 epoll 是可复现性最好的基准形态。

## 运行

```bash
make -C examples/httpd          # 产物 build/examples/httpd（git 忽略）
build/examples/httpd 8080       # 仅监听 127.0.0.1:8080
curl http://127.0.0.1:8080/
```

## 基准

```bash
bench/http-echo.sh              # httpd 对照 nginx，等核口径，3 次取中位数
```

公平性口径：同机 127.0.0.1；httpd 单线程 vs nginx `worker_processes=1`（等核，可
`WORKERS=4` 覆盖观察多 worker，仅报告不入库）；响应体逐字节一致（脚本冒烟强校验）；
同为 HTTP/1.1 keep-alive；wrk 参数一致。**数值只打印不入库**——正式基准值由 M8 CI
写 `bench/baseline.toml`（plans/04 §7.1），此处是量级对照而非门禁。

## SAFETY（ADR-012）

仅 127.0.0.1；零凭证；全 FD 非阻塞；四关闭路径收敛（EOF / send 错误 / 头超限 400 /
want_close 统一走 `close_conn`）；请求头封顶 8 KiB。
