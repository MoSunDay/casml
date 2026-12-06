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

# gswitch.c 关闭栈保护（R3-2/T5）：sched_g_yield 的栈帧在 G 栈上跨越线程迁移——G 在 M1 让出、可能被 M2 恢复，
# 而栈保护 canary 是每线程一份（TLS fs:0x28），恢复线程的 canary 校验必败（"stack smashing detected"）。
# 协程库惯例（libaco 同理）；M 侧代码与其它文件保持默认 -fstack-protector-strong。B6 编译 G 代码须同样处理
# （或保证跨 yield 的帧不被保护）——见 gswitch.h sched_g_yield 注释。
$(OBJDIR)/gswitch.o: CFLAGS += -fno-stack-protector

-include $(DEPS)

clean:
	rm -rf $(OBJDIR) $(LIB)
