#!/usr/bin/env bash
# bench/http-echo.sh —— examples/httpd 对照 nginx 的 HTTP echo 基准（端到端，等核口径）。
#
# 用法：bench/http-echo.sh
# 可覆盖：HTTPD_PORT=8080 NGINX_PORT=8081 WORKERS=1 RUNS=3 WRK_OPTS="-t4 -c200 -d10s"
#
# 公平性口径（examples/httpd/README.md 同步声明）：
#   - 同机 127.0.0.1；等核：httpd 单线程 vs nginx worker_processes=$WORKERS（默认 1）；
#   - 响应体逐字节一致（脚本生成 body.txt 并对两端冒烟强校验，不一致即红）；
#   - 同为 HTTP/1.1 keep-alive；wrk 参数一致。
# 数值只打印不入库：正式基准值由 M8 CI 写 bench/baseline.toml（plans/04 §7.1）。

set -euo pipefail

ROOT="$(git -C "$(dirname "$0")" rev-parse --show-toplevel)"
OUT="$ROOT/build/bench-http"
HTTPD_BIN="$ROOT/build/examples/httpd"
HTTPD_PORT="${HTTPD_PORT:-8080}"
NGINX_PORT="${NGINX_PORT:-8081}"
WORKERS="${WORKERS:-1}"
RUNS="${RUNS:-3}"
WRK_OPTS="${WRK_OPTS:--t4 -c200 -d10s}"
HTTPD_PID=""

fail() { echo "[http-echo] FAIL: $*" >&2; exit 1; }

cleanup() {
  [[ -n "$HTTPD_PID" ]] && kill "$HTTPD_PID" 2>/dev/null || true
  [[ -f "$OUT/nginx.pid" ]] && nginx -s quit -c "$OUT/nginx.conf" 2>/dev/null || true
}
trap cleanup EXIT

for dep in nginx wrk curl cc; do
  command -v "$dep" >/dev/null || fail "缺依赖 $dep（wrk 可 apt-get install -y wrk）"
done
[[ -x "$HTTPD_BIN" ]] || fail "先构建：make -C examples/httpd"

mkdir -p "$OUT"

# 响应体：与 examples/httpd RESP_BODY 逐字节一致（19 字节）
printf 'hello, casml httpd\n' > "$OUT/body.txt"
BODY="$OUT/body.txt"

start_httpd() { "$HTTPD_BIN" "$HTTPD_PORT" 2> "$OUT/httpd.log" & HTTPD_PID=$!; }

start_nginx() {
  # build/ 在仓库内（/root 下），worker 读权限需 user root；临时配置不入库
  cat > "$OUT/nginx.conf" <<CONF
user root;
worker_processes $WORKERS;
error_log $OUT/nginx-error.log warn;
pid $OUT/nginx.pid;
worker_rlimit_nofile 4096;
events { worker_connections 4096; }
http {
  access_log off;
  sendfile on;
  keepalive_timeout 65;
  keepalive_requests 100000;
  server {
    listen 127.0.0.1:$NGINX_PORT;
    root $OUT;
    location = / { try_files /body.txt =404; }
  }
}
CONF
  nginx -c "$OUT/nginx.conf"
}

probe() { # url name：就绪探测，失败回显日志尾
  local url="$1" name="$2" i
  for i in $(seq 1 50); do
    if curl -fsS -o /dev/null "$url" 2>/dev/null; then return 0; fi
    sleep 0.1
  done
  echo "[http-echo] $name 就绪探测失败：$url" >&2
  tail -5 "$OUT/httpd.log" "$OUT/nginx-error.log" 2>/dev/null || true
  return 1
}

run_wrk() { # url -> Requests/sec 数值（行首精确匹配，无缩进）
  wrk $WRK_OPTS "$1" 2>&1 | awk '$1=="Requests/sec:"{print $2}'
}

start_httpd
probe "http://127.0.0.1:$HTTPD_PORT/" httpd || exit 1
start_nginx
probe "http://127.0.0.1:$NGINX_PORT/" nginx || exit 1

# 冒烟强校验：两端响应体与 body.txt 逐字节一致
curl -fsS "http://127.0.0.1:$HTTPD_PORT/" > "$OUT/httpd.body"
curl -fsS "http://127.0.0.1:$NGINX_PORT/" > "$OUT/nginx.body"
cmp -s "$OUT/httpd.body" "$BODY" || fail "httpd 响应体与 body.txt 不一致"
cmp -s "$OUT/nginx.body" "$BODY" || fail "nginx 响应体与 body.txt 不一致"

H_VALS="$OUT/httpd.rps"
N_VALS="$OUT/nginx.rps"
: > "$H_VALS"
: > "$N_VALS"
for i in $(seq 1 "$RUNS"); do
  printf '[http-echo] run %d/%d httpd ... ' "$i" "$RUNS" >&2
  h="$(run_wrk "http://127.0.0.1:$HTTPD_PORT/")" || fail "wrk 打 httpd 失败"
  [[ -n "$h" ]] || fail "wrk 输出解析失败（httpd）"
  echo "$h" >> "$H_VALS"
  echo "$h req/s" >&2

  printf '[http-echo] run %d/%d nginx ... ' "$i" "$RUNS" >&2
  n="$(run_wrk "http://127.0.0.1:$NGINX_PORT/")" || fail "wrk 打 nginx 失败"
  [[ -n "$n" ]] || fail "wrk 输出解析失败（nginx）"
  echo "$n" >> "$N_VALS"
  echo "$n req/s" >&2
done

HM="$(sort -n "$H_VALS" | sed -n "$(((RUNS + 1) / 2))p")"
NM="$(sort -n "$N_VALS" | sed -n "$(((RUNS + 1) / 2))p")"
RATIO="$(awk -v h="$HM" -v n="$NM" 'BEGIN{ if (n+0 == 0) print "n/a"; else printf "%.2f", h/n }')"

NGINX_VER="$(nginx -v 2>&1)"
echo
echo "## httpd vs nginx（127.0.0.1，等核 worker=$WORKERS，wrk $WRK_OPTS，RUNS=$RUNS 中位数）"
echo
echo "| server | req/s |"
echo "|---|---|"
echo "| httpd（单线程 epoll ET） | $HM |"
echo "| nginx（$NGINX_VER，workers=$WORKERS） | $NM |"
echo
echo "ratio httpd/nginx = $RATIO"
echo "env: $(uname -sr) / nproc=$(nproc) / $NGINX_VER / wrk $(wrk --version 2>&1 | head -1)"
echo "（数值只打印不入库；正式基准值由 M8 CI 写 bench/baseline.toml）"
