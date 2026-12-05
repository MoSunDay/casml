#!/bin/sh
#
# 凭证形状扫描（M0）：按“凭证形状”正则扫描源码，命中即失败。
#
# 范围：*.c *.h *.cl *.toml *.yml *.sh（排除本脚本自身与 .git/build/out/gen）。
# 说明：*.md 文档类按 plans/08 第 8 条的人工清单复核，不在本脚本自动扫描范围。
# 命中时只打印 file:line，不回显行内容，避免把疑似凭证写进日志。
#
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

FOUND=0

if command -v git >/dev/null 2>&1 && git rev-parse --is-inside-work-tree >/dev/null 2>&1; then
    # --cached --others：同时覆盖已暂存与未跟踪文件（M0 阶段尚未提交）。
    FILES=$(git ls-files --cached --others --exclude-standard -- \
        '*.c' '*.h' '*.cl' '*.toml' '*.yml' '*.sh' 2>/dev/null |
        grep -v '^tools/check-secrets\.sh$' || true)
else
    FILES=$(find . -type f \
        \( -name '*.c' -o -name '*.h' -o -name '*.cl' -o -name '*.toml' \
           -o -name '*.yml' -o -name '*.sh' \) \
        -not -path './.git/*' -not -path './build/*' \
        -not -path './out/*' -not -path './gen/*' \
        -not -path './link_repos/*' \
        -not -path './tools/check-secrets.sh' | sed 's|^\./||' || true)
fi

if [ -z "$FILES" ]; then
    echo "secrets scan: no candidate files"
    exit 0
fi

# $1 = 模式描述，$2 = ERE（大小写不敏感）
scan() {
    hits=$(printf '%s\n' "$FILES" | xargs -r -d '\n' grep -Eni -- "$2" 2>/dev/null | cut -d: -f1-2 || true)
    if [ -n "$hits" ]; then
        printf 'secrets scan: SUSPECT (%s):\n' "$1" >&2
        printf '%s\n' "$hits" >&2
        FOUND=1
    fi
}

scan 'AWS Access Key ID' 'AKIA[0-9A-Z]{16}'
scan 'GitHub token' 'ghp_[A-Za-z0-9]{20,}'
scan 'Slack token' 'xox[baprs]-[A-Za-z0-9-]{10,}'
scan 'PEM private key' 'BEGIN [A-Z ]*PRIVATE KEY'
scan 'api key assignment' "api[_-]?key['\"]?[[:space:]]*[:=]"
scan 'password assignment' "password['\"]?[[:space:]]*[:=]"
scan 'Bearer credential' 'Authorization:[[:space:]]*Bearer[[:space:]]+[A-Za-z0-9._-]{10,}'
scan 'hardcoded secret' "secret['\"]?[[:space:]]*[:=][[:space:]]*['\"][^'\"]{8,}"

if [ "$FOUND" -ne 0 ]; then
    echo "secrets scan: FAILED" >&2
    exit 1
fi

echo "secrets scan: clean"
