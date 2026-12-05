# clc 构建脚本（M0）：递归收集 src/ 下的 .c，连同仓库根 runtime/ 一起编译。
# 头文件依赖用 -MMD/-MP 生成 .d 并 -include，实现简单可靠的重编。
CC ?= cc
CFLAGS ?= -std=c11 -pedantic -Wall -Wextra -Werror -O2 -g

SRC_DIR := src
RT_DIR := ../../runtime
INCLUDES := -I$(SRC_DIR) -I$(RT_DIR)

SRCS := $(shell find $(SRC_DIR) -name '*.c') $(wildcard $(RT_DIR)/*.c)
OBJS := $(patsubst $(SRC_DIR)/%.c,build/%.o,$(filter $(SRC_DIR)/%,$(SRCS))) $(patsubst $(RT_DIR)/%.c,build/rt-%.o,$(filter $(RT_DIR)/%,$(SRCS)))
DEPS := $(OBJS:.o=.d)

.PHONY: all build clean

all: build

build: build/clc

build/clc: $(OBJS)
	$(CC) $(CFLAGS) -o $@ $(OBJS)

build/%.o: $(SRC_DIR)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(INCLUDES) -MMD -MP -c $< -o $@

build/rt-%.o: $(RT_DIR)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(INCLUDES) -MMD -MP -c $< -o $@

clean:
	rm -rf build

-include $(DEPS)
