# 08 · 安全与凭证卫生（Security）

> 适用范围：仓库内全部代码、文档、示例、测试、CI 配置，以及本规划文档自身。
> 违反硬规则的提交一律阻塞；发现即清理并复盘。

## 1. 硬规则（逐条编号，原文照录）

1) **禁止任何凭证**：API Key、Secret、Token、密码、连接串、私钥、证书链、会话 ID。占位符统一用 `<redacted>` 或运行时环境变量，不用"看起来真实"的假密钥。

2) **配置外置**：地址 / 端口 / 路径走 env 或配置文件；`.gitignore` 覆盖 `.env`、`*.pem`、`*.key`、`build/`、`gen/`（冻结产物按需提交）。

3) **示例与测试只用回环地址（127.0.0.1）与保留域名（example.com）**；测试数据合成生成。

4) **日志脱敏**：`log` 库内置字段黑名单（authorization/cookie/token/password），默认打码；禁止打印完整请求头。

5) **TLS**：私钥运行时加载，路径来自 env；示例用脚本生成自签名证书，产物不入库。

6) **CI**：secrets 只经 CI 变量注入；pre-commit 与 CI 跑 gitleaks 类扫描 + clcheck `secrets` lint（高熵串、常见 key 模式）。

7) **计划 / 文档本身同样适用**：不写真实主机、账号、内网拓扑。

8) **提交前检查清单**：`git diff | grep -iE 'key|token|secret|passw|BEGIN.*PRIVATE'` 人工复核；绑定库重点审。

### 1.1 规则解读与落地要点

| 规则 | 落地文件 / 机制 | 检查时点 |
|---|---|---|
| 1) 禁止凭证 | clcheck secrets lint；`tools/check-secrets.sh` | pre-commit + CI |
| 2) 配置外置 | `.gitignore`；`cl.toml` 不写绝对路径与真实地址 | CI（仓库扫描） |
| 3) 回环 / 保留域 | 示例模板统一 `127.0.0.1:8080`；测试夹具合成生成 | code review |
| 4) 日志脱敏 | `libs/log` 黑名单字段；默认输出 `[REDACTED]` | 单元测试 |
| 5) TLS | 本地证书脚本生成自签名证书；产物入 `.gitignore` | CI 检查产物不存在 |
| 6) CI | CI 变量注入；gitleaks 类扫描（M7 接入） | 每次流水线 |
| 7) 文档 | 本文 §2 审计声明；人工清单 | 每次文档变更 |
| 8) 清单 | 人工复核命令 | 提交前 |

### 1.2 示例：允许 vs 禁止

允许（配置外置，回环地址）：

```c
// 端口 / 地址来自环境变量，缺省回环地址；无任何凭证
const char *listen = getenv("ECHO_LISTEN");
if (listen == NULL) listen = "127.0.0.1:8080";
```

禁止：

- 在源码或配置中写入任何"凭证形状"的行；需要占位时统一写 `<redacted>`。
- 用"看起来真实"的假密钥做示例（仍然会被扫描器命中，且可能被误用）。
- 在日志中打印完整请求头或环境变量快照。
- 把自签名证书 / 私钥产物提交入库。

## 2. 已审计声明

- 本规划全文（`plans/00`~`08`）不含上述任何敏感项。
- 文中出现的环境信息仅为工具链版本（gcc / clang、x86_64），**非敏感**。
- 文中所有地址均为 `127.0.0.1` 或 `example.com`；所有密钥相关表述仅为"运行时经环境变量传路径、证书脚本本地生成、产物不入库"的规则描述，**不含任何密钥内容**。
- 审计方式：`tools/check-secrets.sh` 扫描代码与配置 + 文档人工清单（§1 第 8 条）复核。

## 3. 与工具的对接（M0 现状）

`tools/check-secrets.sh` **已落地**，作为 M0 的 secrets 门禁：

| 维度 | 现状 |
|---|---|
| 扫描范围 | 代码与配置：`*.c`、`*.h`、`*.cl`、`*.toml`、`*.yml`、`*.sh`；排除脚本自身与 `.git` |
| 匹配方式 | 按"凭证形状"正则：`AKIA…`、`ghp_…`、`BEGIN … PRIVATE KEY`、`api_key=`、`password=`、`Authorization: Bearer` 等 |
| 误报控制 | 避免把标识符 / 普通词误报，例如 lexer 的 `Token` 类型、文档中的"secret 扫描"字样 |
| 文档处理 | 不做机器扫描，按 §1 第 8 条人工清单复核 |
| 退出码 | 命中即非零，CI 阻塞 |

后续接入：

- **M7**：`clcheck secrets` lint（高熵串、常见 key 模式）纳入 CI；gitleaks 类扫描接入 pre-commit。
- 两者与 `check-secrets.sh` 并行一段时间，稳定后由 clcheck 取代脚本。

## 4. 事件响应（简版）

1. 发现凭证入库：立即删除 + 轮换该凭证（在仓库外操作）+ 清理 git 历史（`git filter-repo` 类工具）。
2. 复盘：补充检测规则（正则 / lint），更新本文规则。
3. 记录：在 ADR 或 incident 文档中写明根因与修复，**不记录凭证本身**。

## 5. 与其他规划的接口

- clcheck 的 secrets 检查：`plans/04-tooling.md` §4。
- TLS 私钥路径规则：`plans/05-libs.md` §4。
- 日志脱敏实现：`libs/log`（`plans/05-libs.md` §6.5）。
- 性能与安全冲突时的取舍：安全规则优先，性能门槛通过 asm 内核 / 冻结优化达成（ADR-011），不得以关闭安全特性换性能。

## 6. 附录 A · 威胁模型（简版）

| 威胁 | 影响 | 对应规则 / 机制 |
|---|---|---|
| 凭证被提交入库 | 泄露、被扫描器抓取 | 规则 1、6、8；`check-secrets.sh` |
| 示例使用真实主机 / 内网拓扑 | 信息泄露 | 规则 3、7 |
| 日志打印完整请求头 | 会话 / 凭证泄露 | 规则 4；`libs/log` 黑名单 |
| 私钥产物入库 | 身份冒用 | 规则 2、5；`.gitignore` |
| 依赖供应链 | 恶意代码进入构建 | `cl.lock` 锁定 + 内容寻址缓存（ADR-008） |
| .c/.asm 不安全层边界失控 | 内存安全退化 | clcheck `.c` 边界模块 SAFETY 头注释 / 边界清单报表（extern 契约注解覆盖）；`.cl` 无 unsafe 逃逸口（ADR-012） |

## 7. 附录 B · `.gitignore` 最小集

```gitignore
# 凭证与环境
.env
*.pem
*.key

# 构建与生成产物
build/
gen/

# 本地工具缓存
.clbuild-cache/
vendor/
```

- 冻结产物按需提交（例如 `gen/frozen/` 下的 `--emit-c` 示例），提交前必须人工确认不含凭证。
- `.gitignore` 本身由 CI 检查是否包含上述最小集。

## 8. 附录 C · 日志脱敏实现示意

```c
// libs/log 的字段过滤（示意：纯函数，无全局状态）
typedef struct { const char *key; const char *val; } LogField;

static const char *BLACKLIST[] = {
    "authorization", "cookie", "token", "password",
};

// 命中黑名单则替换为 [REDACTED]，否则原样返回
const char *log_sanitize(const char *key, const char *val) {
    for (int i = 0; i < 4; i++) {
        if (str_eq_ci(key, BLACKLIST[i])) return "[REDACTED]";
    }
    return val;
}
```

- 匹配不区分大小写；黑名单可扩展但不可为空。
- 禁止提供"打印完整请求头"的便捷 API；调试需要时逐字段白名单输出。

## 9. 附录 D · 绑定库安全审计清单

- [ ] `.c` 边界模块（bindings/kernels/手工 C）头部有 `// SAFETY:` 不变式说明；`.cl` 内无 raw 解引用（E101）。
- [ ] extern 声明生命周期契约注解齐全（默认最严；放宽须 `[[retain]]`/`[[borrowed]]`/`[[nullable]]`/`[[noalias]]` 并附论证，B007）。
- [ ] 所有 extern 符号在 `extern` 块中显式声明类型，无隐式声明。
- [ ] 绑定文件 ≤400 行；超出按 C 库的模块边界拆分。
- [ ] 不在绑定层做凭证 / 路径 / 地址的硬编码；路径与配置由调用方传入。
- [ ] 错误码映射为 `Result`，不吞错、不 `panic`（库代码禁止 panic，ADR-006）。
- [ ] 绑定对外符号带命名空间前缀，避免与 `[[export]]` 的内部符号冲突（ADR-002 / ADR-009）。
