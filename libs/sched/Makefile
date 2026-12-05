# libs/sched —— 用户轻量进程 sched（GMP）构建入口（R3-1/T1）。
# 产物：build/libsched.a（仓库根 build/，git 忽略）。
# 纪律：-Wall -Wextra -Werror；ASan/LSan 只进测试目标（见 tests/run.sh）。

ROOT := $(abspath $(dir $(lastword $(MAKEFILE_LIST)))../..)
BUILD := $(ROOT)/build
OBJDIR := $(BUILD)/obj/sched
LIB := $(BUILD)/libsched.a

CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra -Werror
CPPFLAGS ?= -I.

SRCS := $(wildcard *.c)
OBJS := $(patsubst %.c,$(OBJDIR)/%.o,$(SRCS))
DEPS := $(OBJS:.o=.d)

.PHONY: all clean
all: $(LIB)

$(LIB): $(OBJS)
	@mkdir -p $(dir $@)
	ar rcs $@ $^

$(OBJDIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(CPPFLAGS) -MMD -MP -c $< -o $@

-include $(DEPS)

clean:
	rm -rf $(OBJDIR) $(LIB)
