---
name: casml
description: casml 语言用法入口。当要写、改或审 .cl 文件，或需要解读 clc 编译报错时加载本 skill；提供最小示例、常用命令与权威文档指针。
---

# casml 用法入口

**一句话模型**：casml = C 的超集 + 4 个上下文标记词（`owned` / `move` / `import` / `raw`）+ 1 条资源规则。
无标记的指针都是借用、不拥有；`owned` 值由编译器自动释放（全路径恰好一次、声明逆序），不写 `free`。

## 最小示例（与 `examples/hello.cl` 一致）

```c
import core;

int main(void) {
    core::println("hello, casml");
    return 0;
}
```

## 常用命令（3 条）

| 步骤 | 命令 | 说明 |
|---|---|---|
| 构建 | `make build` | 构建编译器（clc）与库 |
| 检查 | `compiler/clc/build/clc check <file>` | 检查单个 `.cl` 文件；报错先查 `docs/compiler/errors.md` |
| 全量 | `make ci` | 测试 + secrets 扫描，提交前必绿 |

## 权威文档指针（本文只指路，不复制正文，防漂移）

| 问题 | 权威位置 |
|---|---|
| 语言语义（标记词、所有权、Result） | `plans/01-language.md` |
| 单页速查：标记词速查、资源规则、报错修复表 | `docs/agent-guide.md` |
| 错误码含义与修复示例 | `docs/compiler/errors.md` |
| 可编译示例 | `examples/` |

## 硬纪律

- 禁 class、纯函数式；新增文件 ≤400 行。
- 代码与提交零凭证（key/secret/token/密码/连接串）。
- 语义冲突时以 `plans/01-language.md` 为准，勿在本文件复制规范正文。
