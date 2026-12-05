# 仓库根构建入口（M0 + libs）。
.PHONY: build test ci clean

build:
	$(MAKE) -C compiler/clc
	$(MAKE) -C libs/sched

# tests/run.sh 已包含凭证扫描，ci 直接复用 test，避免重复扫描。
test: build
	./tests/run.sh

ci: test

clean:
	$(MAKE) -C compiler/clc clean
	$(MAKE) -C libs/sched clean
	rm -rf build
