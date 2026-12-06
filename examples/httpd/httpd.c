// examples/httpd —— 最小 HTTP/1.1 echo 服务器（.c tier-passthrough 基线）。
//
// 定位（诚实边界）：
//   - 这是 C 基线实体，不是 clc/.cl 语言成果。casml 当前处 M0（仅词法器），.cl 无法编译运行；
//   - 仓库铁律 2 允许 tier 直通（.cl <-> .c/.asm 双向迁移）：M6 libs/net L1 事件循环落地后，
//     本文件的连接管理逻辑将原样迁为 .cl（接口对齐 libs/net），此处仅作可跑、可基准的参照物；
//   - 基准对照入口：bench/http-echo.sh（httpd vs nginx，等核口径，数值只打印不入库）。
//
// SAFETY 不变式（ADR-012）：
//   - 仅监听 127.0.0.1（示例纪律，永不暴露外网）；
//   - 零凭证：无任何密钥/口令/连接串（全仓库安全约束）；
//   - 所有 FD 非阻塞（listen 与 conn 皆然），单线程事件循环，无锁；
//   - 关闭路径收敛：对端 EOF / send 错误 / 头超限 400 / want_close 四条路径统一走 close_conn；
//   - 请求头封顶 8 KiB（rbuf 定长，超限回 400 并关闭，无动态放大）。
//
// 不接 libs/sched：M6 netpoller 落地前，单线程 epoll 是可复现性最好的基准形态（无调度噪声）。

#define _GNU_SOURCE /* accept4、memmem：-std=c11 严格模式下不默认暴露 */

#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <unistd.h>

#define RBUF_CAP   8192u
#define MAX_EVENTS 1024
#define BACKLOG    512

static const char RESP_BODY[] = "hello, casml httpd\n"; /* 19 字节，与基准 nginx body 逐字节一致 */

static char RESP_OK[256];    /* keep-alive：HTTP/1.1 长连接/流水线路径 */
static char RESP_CLOSE[256]; /* HTTP/1.0：写完即关 */
static char RESP_BAD[256];   /* 头超限：400 + 关 */

typedef struct {
  int    fd;
  size_t rlen;         /* rbuf 内未消费字节数 */
  size_t sent;         /* 当前响应已发送字节数 */
  bool   want_close;
  bool   want_out;     /* 已挂 EPOLLOUT */
  const char *resp;
  size_t resp_len;
  char   rbuf[RBUF_CAP];
} conn_t;

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig) { (void)sig; g_stop = 1; }

/* 统一关闭路径：epoll 摘除 + close + 释放。返回 -1 供调用方中断。 */
static int close_conn(int epfd, conn_t *c) {
  epoll_ctl(epfd, EPOLL_CTL_DEL, c->fd, NULL);
  close(c->fd);
  free(c);
  return -1;
}

static bool epoll_mod(int epfd, conn_t *c, uint32_t events) {
  struct epoll_event ev = { .events = events | EPOLLET, .data.ptr = c };
  return epoll_ctl(epfd, EPOLL_CTL_MOD, c->fd, &ev) == 0;
}

static void set_response(conn_t *c, const char *resp) {
  c->resp = resp;
  c->resp_len = strlen(resp);
  c->sent = 0;
}

/* 发送循环：返回 0 全部写完（非 want_close）；1 部分写、已挂 EPOLLOUT；-1 连接已关闭。 */
static int flush_conn(int epfd, conn_t *c) {
  while (c->sent < c->resp_len) {
    ssize_t n = send(c->fd, c->resp + c->sent, c->resp_len - c->sent, MSG_NOSIGNAL);
    if (n > 0) { c->sent += (size_t)n; continue; }
    if (n < 0 && errno == EINTR) continue;
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      if (!c->want_out) {
        c->want_out = true;
        if (!epoll_mod(epfd, c, EPOLLIN | EPOLLOUT)) return close_conn(epfd, c);
      }
      return 1;
    }
    return close_conn(epfd, c); /* send 错误（含 EPIPE/ECONNRESET） */
  }
  if (c->want_out) { /* 写完一轮：摘 EPOLLOUT */
    c->want_out = false;
    if (!epoll_mod(epfd, c, EPOLLIN)) return close_conn(epfd, c);
  }
  if (c->want_close) return close_conn(epfd, c);
  return 0;
}

/* 消费 rbuf 内完整请求（支持流水线），装配响应。
 * 待发响应未清空（sent < resp_len）时不动，余量留 rbuf 由写完后续处理。 */
static bool process_buffered(conn_t *c) {
  bool have = false;
  while (!c->want_close && c->sent >= c->resp_len) {
    char *end = memmem(c->rbuf, c->rlen, "\r\n\r\n", 4);
    if (!end) break;
    char *eol = memmem(c->rbuf, c->rlen, "\r\n", 2); /* 请求行终止符，必在 end 之前 */
    size_t line_len = (size_t)(eol - c->rbuf);
    bool http10 = line_len >= 9 && memcmp(c->rbuf + line_len - 9, "HTTP/1.0", 8) == 0;
    size_t used = (size_t)(end - c->rbuf) + 4;
    c->rlen -= used;
    memmove(c->rbuf, c->rbuf + used, c->rlen);
    if (http10) c->want_close = true;
    set_response(c, c->want_close ? RESP_CLOSE : RESP_OK);
    have = true;
  }
  return have;
}

/* ET 契约：读到 EAGAIN 才罢；返回 -1 表示连接已关闭。 */
static int on_readable(int epfd, conn_t *c) {
  bool got = false;
  bool overflow = false;
  for (;;) {
    if (c->rlen == RBUF_CAP) { overflow = true; break; } /* 头满无终止符 */
    ssize_t n = recv(c->fd, c->rbuf + c->rlen, RBUF_CAP - c->rlen, 0);
    if (n > 0) { c->rlen += (size_t)n; got = true; continue; }
    if (n == 0) return close_conn(epfd, c);              /* 对端 EOF */
    if (errno == EINTR) continue;
    if (errno == EAGAIN || errno == EWOULDBLOCK) break;
    return close_conn(epfd, c);                          /* recv 错误 */
  }
  if (overflow) { /* 400 + 关（尽量把错误页发出） */
    c->want_close = true;
    set_response(c, RESP_BAD);
    return flush_conn(epfd, c);
  }
  if (!got) return 0;
  for (;;) { /* 处理 + 发送，直到流水线余量清空或写挂起 */
    if (!process_buffered(c)) return 0;
    int r = flush_conn(epfd, c);
    if (r != 0) return r;
    if (c->rlen == 0) return 0;
  }
}

/* 续写挂起的响应，随后按 ET 契约处理 rbuf 流水线余量。 */
static int on_writable(int epfd, conn_t *c) {
  for (;;) {
    int r = flush_conn(epfd, c);
    if (r != 0) return r; /* -1 已关；1 仍部分写 */
    if (c->rlen == 0 || !process_buffered(c)) return 0;
  }
}

static int on_accept(int epfd, int lfd) {
  for (;;) { /* ET 契约：accept 到 EAGAIN */
    int fd = accept4(lfd, NULL, NULL, SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (fd < 0) {
      if (errno == EINTR) continue;
      return 0; /* EAGAIN 或瞬时资源类错误：本轮结束，下轮事件再试 */
    }
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    conn_t *c = calloc(1, sizeof *c);
    if (!c) { close(fd); return 0; }
    c->fd = fd;
    struct epoll_event ev = { .events = EPOLLIN | EPOLLET, .data.ptr = c };
    if (epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &ev) != 0) { close(fd); free(c); }
  }
}

int main(int argc, char **argv) {
  int port = argc > 1 ? atoi(argv[1]) : 8080;
  if (port <= 0 || port > 65535) {
    fprintf(stderr, "usage: %s [port]\n", argv[0]);
    return 1;
  }

  /* 预计算三张响应（body 无 % 字符，snprintf 安全） */
  snprintf(RESP_OK, sizeof RESP_OK,
           "HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\nContent-Length: %zu\r\n"
           "Connection: keep-alive\r\n\r\n%s", sizeof RESP_BODY - 1, RESP_BODY);
  snprintf(RESP_CLOSE, sizeof RESP_CLOSE,
           "HTTP/1.0 200 OK\r\nContent-Type: text/plain\r\nContent-Length: %zu\r\n"
           "Connection: close\r\n\r\n%s", sizeof RESP_BODY - 1, RESP_BODY);
  snprintf(RESP_BAD, sizeof RESP_BAD,
           "HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");

  signal(SIGPIPE, SIG_IGN); /* 写对端已关连接走 MSG_NOSIGNAL + 此兜底 */
  struct sigaction sa = { .sa_handler = on_signal, .sa_flags = 0 };
  sigemptyset(&sa.sa_mask);
  sigaction(SIGINT, &sa, NULL);
  sigaction(SIGTERM, &sa, NULL);

  int lfd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  if (lfd < 0) { perror("socket"); return 1; }
  int one = 1;
  setsockopt(lfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);

  struct sockaddr_in addr = { .sin_family = AF_INET, .sin_port = htons((uint16_t)port) };
  addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK); /* SAFETY：仅本机回环 */
  if (bind(lfd, (struct sockaddr *)&addr, sizeof addr) != 0) { perror("bind"); return 1; }
  if (listen(lfd, BACKLOG) != 0) { perror("listen"); return 1; }

  int epfd = epoll_create1(EPOLL_CLOEXEC);
  if (epfd < 0) { perror("epoll_create1"); return 1; }
  struct epoll_event lev = { .events = EPOLLIN | EPOLLET, .data.ptr = NULL };
  if (epoll_ctl(epfd, EPOLL_CTL_ADD, lfd, &lev) != 0) { perror("epoll_ctl"); return 1; }

  fprintf(stderr, "httpd listening on 127.0.0.1:%d\n", port);

  struct epoll_event evs[MAX_EVENTS];
  int rc = 0;
  while (!g_stop) {
    int n = epoll_wait(epfd, evs, MAX_EVENTS, -1);
    if (n < 0) {
      if (errno == EINTR) continue; /* 信号打断：循环头检查 g_stop 优雅退出 */
      perror("epoll_wait");
      rc = 1;
      break;
    }
    for (int i = 0; i < n; i++) {
      if (evs[i].data.ptr == NULL) { on_accept(epfd, lfd); continue; }
      conn_t *c = evs[i].data.ptr;
      uint32_t e = evs[i].events;
      if (e & (EPOLLERR | EPOLLHUP)) { close_conn(epfd, c); continue; }
      if ((e & EPOLLIN) && on_readable(epfd, c) < 0) continue;
      if ((e & EPOLLOUT) && on_writable(epfd, c) < 0) continue;
    }
  }
  close(lfd);
  close(epfd);
  return rc;
}
