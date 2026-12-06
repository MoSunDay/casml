# docs —— 实现细节文档

语言规范以 `plans/01` 为准；本目录承接从 plans 逐步迁入的实现细节文档，
并作为错误码等“对外契约”的权威登记处。

## 索引

| 文档 | 内容 |
|------|------|
| [compiler/errors.md](compiler/errors.md) | 错误码登记表、诊断格式与号段扩展规则 |
| [agent-guide.md](agent-guide.md) | 给不了解 casml 的人/AI 的单页速查：标记模型、资源规则、报错修复表 |
| [iter/m1.md](iter/m1.md) | M1（clc MVP）迭代准备清单：验收逐条、任务分解、约束与自检命令 |
| [iter/backlog.md](iter/backlog.md) | 迭代待办：TODO-R1 数据结构内置官方库（参考 redis；含三件套/Set=Dict 与 str·dict 矛盾定案点）、TODO-R2 ae 事件循环作 net 后端框架、TODO-R3 用户轻量进程 sched（GMP、零新关键字纯库 API；含无畏并发 B6 ADR 必答）、TODO-L1 import 命名空间 P0 定案（M1 T1 前置硬门）、TODO-L2 结构体接口两路线 ADR、TODO-L3 const 分层定案、TODO-S1 agent 极简 skill（已完成——.agents/skills/casml/SKILL.md） |
| [iter/batches.md](iter/batches.md) | TODO-R3 批次编排：B1–B9 批次总表、R3-1 – R3-5 迭代表、B6 ADR 先行检查项（零新关键字/4 词不动）、B009/flush 补丁、验收与提交流程 |
| [iter/r3-1.md](iter/r3-1.md) | R3 迭代一（B1 骨架 + B2 M/P 启动）落地规划：验收清单、任务分解 T1–T7、约束与自检命令 |
| [iter/r3-2.md](iter/r3-2.md) | R3 迭代二（B3 调度循环 + B4 work-stealing + B5 ucontext）落地规划：验收清单、任务分解 T1–T8、约束与自检命令 |
| [bench/http-echo.md](bench/http-echo.md) | httpd 对照 nginx 基准报告：验收环境与手段、实测参考值（等核 ratio 3.93，非门禁）、比 nginx 快的 7 个要点、引用时必须携带的诚实话术、M6 迁移验收判据（层 A 语言/层 B 抽象分离归因） |

## 约定

- 新写的实现文档放 `docs/`；`plans/` 保留规划、路线图与决策记录。
- 从 plans 迁入时，在原文件顶部留下指向 docs 的指针，避免双份漂移。
- 错误码变更必须先改 `compiler/errors.md`（契约先于实现）。
