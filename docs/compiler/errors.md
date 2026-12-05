# 错误码登记表（compiler/errors）

诊断格式：`<path>:<line>:<col>: error E00<n>: <message>`
行与列均从 1 开始；列按字节计（当前词法仅接受 ASCII，字节 = 字符）。

## 登记表

| 错误码 | 含义 | 触发示例 | 引入里程碑 |
|--------|------|----------|------------|
| E001 | 未终止的块注释 | `/* foo`（直到 EOF 都没有 `*/`）；位置报注释起点 | M0 |
| E002 | 未终止的字符串字面量 | `"abc`（行尾或 EOF 前没有闭合引号）；位置报字符串起点 | M0 |
| E003 | 非法字符 | 词法器无法识别的字节，如 `@` | M0 |
| E004 | cl$ 转义非法 | `cl$foo`（`cl$` 后不是 4 个上下文关键字拼写之一）；`cl$unsafe` 亦为 E004（unsafe 已非关键字，ADR-012）；位置报转义序列起点 | M0 |
| E101 | raw T* 在 .cl 内解引用 | `*p`（p 为 raw T*）；诊断提示下沉 .c | M1 |
| E102 | 使用未定值变量 | `int x; return x;`；无隐式零初始化 | M1 |
| E103 | 所有权逃逸通道 | owned 值强转 `raw T*`/整数/`void*`（含隐式退化）、`raw` 指针算术、变参 `...` 形参传 owned 值 | M2 |
| E104 | union 含 owned 字段 | `union U { owned Buf *b; long n; }`——活跃字段不可跟踪，drop 顺序不可判定 | M2 |
| E105 | 字段部分 move 后父值整体操作 | `move(s.a)` 后对 `s` 整体 move（含赋值/传参/`return`）或取址；父值仅可等待作用域结束 drop 剩余字段（glue 跳过已 move 字段） | M2 |
| E106 | [[must_use]] 返回值未处理 | `foo();` 丢弃 Result | M3 |
| E107 | 未标记的指针来源 | 普通 `.cl` 内声明/调用返回指针的 extern，如 `FILE *f = fopen("a", "r");`；资源获取必须经 bindings 层 `owned`/`[[borrowed]]` 标记（G2 唯一提升点，02 §3.1）——**无标记即编译错** | M1 |
| B001 | 借用冲突 | 唯一借用期间存在共享借用（见 plans/03 §6） | M2 |
| B002 | use-after-move | move 后读取/再次 move/取址 | M2 |
| B003 | 控制流跳过/绕过 drop | goto 越过局部 owned 声明；switch 穿越 owned fallthrough | M2 |
| B004 | static/全局持有 owned | `static owned Buf *g;` | M2 |
| B005 | 回调/函数指针期限违规 | 传给 C 的回调捕获栈借用 | M2 |
| B006 | arena 指针逃逸 | arena 来源指针存入 owned 字段 | M2 |
| B007 | extern 生命周期契约违规 | 向 [[retain(1)]] 形参传借用值 | M4 |
| B008 | 借用逃逸 | `int *f(void) { int x; return &x; }` 返回局部地址；借用（取址结果、extern 借用返回值）存入比被借者活得久的容器（static/全局/owned 字段/回调环境） | M2 |

E1xx / B0xx 为计划诊断（号码已预留、尚未实现）；实现落地时含义以本表为准，不得改号。

## 稳定承诺

- 已登记的错误码含义**永不变更**：E001 永远表示未终止块注释。
- 新增错误只能追加新号码，**禁止复用**已发布（哪怕已废弃）的号码。
- 诊断格式（前缀 + `error E00n:`）保持稳定，compile-fail 测试依赖错误码断言。
- message 文本可改进措辞，但错误码与位置语义不变。
- 诊断必须可教学：每条 E/B 诊断的 message 至少含三要素——一句话规则、最小修复示例（代码）、文档锚点（如 `02` §3.1）；compile-fail 可断言 message 中的规则关键字。目标：不了解 casml 的贡献者/AI 靠报错文本即可学会生命周期规则（速查见 `docs/agent-guide.md`）。

## 号段扩展规则

| 号段 | 归属 | 启用 |
|------|------|------|
| E0xx | 词法（lexer） | M0 |
| E1xx | 前端语义（parser / 类型 / 定值 / 非空规则） | M1 起 |
| E2xx | 语义 / 所有权检查 | M2 起 |
| E3xx | 代码生成 / 后端 | M3 起 |
| E9xx | 编译器内部错误（bug） | 按需 |
| B0xx | 借检（borrowck：loan 冲突 / use-after-move / drop 绕过） | M2 起 |

规则：每个阶段只在自己的号段内从小到大分配；跨号段需先修订本表。
废弃错误码时保留号码并在表中标注“保留”，不得重新分配。
