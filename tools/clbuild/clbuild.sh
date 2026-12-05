#!/usr/bin/env bash
#
# clbuild：M0 薄封装。build/test/audit 可用；fmt/doc 计划 M7 实现。
#
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"

usage() {
    cat >&2 <<'USAGE'
usage: clbuild [--verbose] <command>

options:
  --verbose   verbose output; audit 回显每条实际执行的 cc 命令（CI 必开，plans/02 §1.1）

commands:
  build   build the compiler (make -C compiler/clc)
  test    run tests (tests/run.sh)
  audit   tier passthrough audit: command snapshot diff + object sha256 + flag whitelist
          (plans/02 §1.1, plans/04 §6.2; M1 起覆盖全 tier)
  fmt     format sources      (not implemented until M7)
  doc     build docs          (not implemented until M7)
USAGE
}

VERBOSE=""
if [ "${1:-}" = "--verbose" ]; then
    VERBOSE="--verbose"
    shift
fi
cmd="${1:-}"

case "$cmd" in
    build)
        make -C "$ROOT/compiler/clc"
        ;;
    test)
        "$ROOT/tests/run.sh"
        ;;
    audit)
        shift
        # 透传 --verbose 与其余参数（如 --update-baseline）。
        exec "$ROOT/tools/clbuild/audit.sh" ${VERBOSE:+"$VERBOSE"} "$@"
        ;;
    fmt | doc)
        echo "clbuild: $cmd: not implemented until M7" >&2
        exit 2
        ;;
    *)
        usage
        exit 2
        ;;
esac
