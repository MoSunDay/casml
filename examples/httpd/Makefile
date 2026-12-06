# examples/httpd —— 最小 HTTP/1.1 echo 服务器（.c tier-passthrough 基线）构建入口。
# 产物：build/examples/httpd（仓库根 build/，git 忽略）。
# 纪律：与 libs/sched 同款 -Wall -Wextra -Werror；示例仅监听 127.0.0.1（ADR-012）。

ROOT := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))../..)
BUILD := $(ROOT)/build
BIN := $(BUILD)/examples/httpd

CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror

.PHONY: all clean
all: $(BIN)

$(BIN): httpd.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -o $@ $<

clean:
	rm -f $(BIN)
