# NovaEngine 协作入口

适用于含本文件、`engine/`、`scripts/`、`specs/` 的 NovaEngine 项目根及子树，旧文档称 GameEngine。先读 [README](README.md) 和[旧实现交接](docs/HANDOFF.md)，后者用于核对历史基线与占用。先从[仓库地图](docs/architecture/repository.md)和[任务索引](docs/TASKS.md)确认归属。**双游戏主线从 [SPEC-012 PLAY](specs/012-game/plan.md)进入**，按[目录迁移](specs/012-game/contracts/layout.md)与[双工程契约](specs/012-game/contracts/dual-project.md)复核。框架任务沿用 [SPEC-011 REF](specs/011-refactor/plan.md)。库与平台任务从 [SPEC-010 交接](specs/010-library/plan.md)进入，按 [ADR-0033](docs/adr/0033-engine-library.md)、[LIB 子项](specs/010-library/work.md)和[登记及交证示例](specs/010-library/contracts/dispatch.md)执行。多 Agent 指参与研发的协作者，区别于运行时的游戏 AI 和本地 Probe。

## 共享工作区

所有 Agent、开发者和自动化任务共用本指南，直接在项目主工作区开发。每个独立写入者使用唯一且稳定的负责人标识，格式自定，无需登记工具类型或团队。缺少现成标识时可运行 `python -B scripts/agent_claims.py new-id` 生成一次并在会话中复用。

开始前运行 `python -B scripts/agent_claims.py list --legacy`，同时核对任务表和 Git 差异。按[多 Agent 协作规程](docs/engineering/COLLABORATION.md)登记任务、准确路径与独占资源，成功后再写入。已有登记、归属不明或并发变化的路径先保留，等待明确交接。构建、缓存和实测输出按任务在仓外隔离。将可复用的实现和测试整合回本工作区。

## 子代理调度

NovaEngine 每个会话最多并行运行 32 个子代理（subagent），主代理另计。主代理统一拆分和调度任务。独立任务充足且环境允许时并行启动 32 个子代理。任务较少时按需启动，环境并发上限较低时按实际可用名额分批执行。子代理不重复扩派。共享文件写入和独占设备仍按协作流程串行交接。

## 接任务

1. 从 [总索引](docs/INDEX.md) 找到权威文档。读 [项目原则](docs/CONSTITUTION.md)、[需求](docs/product/PRD.md) 对应行和 [总纲](docs/architecture.md) §4.1、§5。按任务取相关模块、[决策](docs/adr/README.md)、阶段 spec 和验收用例，保留原始编号。
2. 查看 `git rev-parse --show-toplevel`、`git status --short --untracked-files=all -- .` 和相关文件差异。Git 根可能位于上一级。记录实际基线，未跟踪的现有文件也属于他人工作。
3. 走 [协作流程](docs/engineering/COLLABORATION.md)。从 [任务索引](docs/TASKS.md) 找工作包，由集成负责人统一登记负责人、写入范围、基线和依赖。先对齐契约，涉及同一文件或共享实验环境时安排串行交接。仅凭可见空闲状态不能覆盖别人的更改。
4. 需求与实现有冲突时列出各自出处、最小反例和影响。保留冲突项，继续独立工作。重大变更按 [RFC](docs/rfc/README.md) 和 ADR 记录，已明确的授权沿用原范围。

## 开发与交付

- 自有 C++ 禁用 STL，包括工具、测试、自有生成代码、适配层及[从 Godot 迁入的基础库](docs/foundation.md)。第三方内部可使用 STL。按 Godot 的用法区分容器与底层原语，保留类型特征、移动语义和线程原语，不全局禁用标准库头。编写或评审 C++ 时阅读 [C++ 编码规范](docs/engineering/CPP_STYLE.md) 和 [ADR-0012](docs/adr/0012-stl-boundary.md)，按 §7 分开检查自有目标、私有桥接、公共头和组合产物。
- 实现成本、存量代码和缺少现成库不能作为放宽已定要求的依据。先验证满足要求的实现路径，保留失败输入与结果。确有阻塞时说明具体依赖、替代方案和复测条件，继续推进可独立完成的部分。
- 复用已有边界。公共 API、ABI、核心依赖、业务规则、发布能力和预算变更先写影响与迁移方案。文档中的 C++ 片段、工具路径和版本候选需经验证。
- 不删减失败用例，不扩大依赖方向，不硬编码凭据，不将模拟、桌面或静态档结果外推。只改认领范围，保留并发差异。提交时按授权逐路径核对。
- 在项目根用 Python 3.11+ 执行 `python scripts/check_docs.py` 和 `python -B -m unittest discover -s scripts -p "test_*.py"`。M0 探针构建和回归命令统一维护在 [测试指南](docs/engineering/TESTING.md)。
- 对照 [完成标准](docs/engineering/DEFINITION_OF_DONE.md)，交付文件、用例、实际命令、环境、结果、缺口与下一步。任务负责人回报本任务，集成负责人合并共享索引、交接和变更记录。
