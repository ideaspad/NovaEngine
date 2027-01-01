# NovaEngine 文档地图

**查目录与产品边界**　[仓库地图](architecture/repository.md) · [游戏](../games/README.md) · [引擎](../engine/README.md) · [SDK](../sdk/README.md) · [平台宿主](architecture/host-layout.md) · [工具](../tools/README.md) · [样例](../samples/README.md) · [验证](../tests/README.md) · [ADR-0039](adr/0039-repository-layout.md)

**星潮与星港 · PLAY**　[正式工程与随包 A](engineering/PLAY_APPLICATION.md) · [业务结果复核](../tests/play/session/results/README.md) · [四档封存](../tools/cli/verify/seal/README.md) · [独立开发与调试](../sdk/packaging/GUIDE.md) · [制作 SDK 与离线交接](engineering/PLAY_SDK.md) · [场景创作](../sdk/packaging/authoring/GUIDE.md) · [类型、编辑与分包](engineering/PLAY_AUTHORING.md) · [机库、按钮与特效](engineering/PLAY_RUNTIME.md) · [开发会话与 Agent](../tests/play/session/cli/README.md) · [画面对照](../tests/play/view/reports/README.md) · [双游戏架构](architecture/second-game.md) · [实施计划](../specs/012-game/plan.md) · [迁移对照](../specs/012-game/contracts/layout.md) · [双工程](../specs/012-game/contracts/dual-project.md) · [首件接手](../specs/012-game/contracts/first-run.md) · [玩法判据](../specs/012-game/contracts/game.md) · [19 个工作包](../specs/012-game/tasks.md) · [75 个执行子项](../specs/012-game/work.md)

**架构复审 · 639675f**　[给游戏团队与 Agent 的结论](../reports/architecture-639675f/README.md) · [职责与取舍](../reports/architecture-639675f/design.md) · [独立工程与实测反例](../reports/architecture-639675f/evidence.md) · [下一轮验证](../reports/architecture-639675f/validation.md)。原审查保留。采纳范围见 [RFC-0023](rfc/0023-second-game.md)，旧验收记录不变。

**游戏框架与 Agent 重构**　[实施与复跑](../specs/011-refactor/plan.md) · [星辉商店体验包](../tests/refactor/consumer/lab/README.md) · [双卡游戏](../tests/refactor/consumer/README.md) · [独立 C# 开发工程](../tests/refactor/consumer/sourcekit/README.md) · [目标架构](architecture/agent-native.md) · [JSON 源资产与双卡示例](../specs/011-refactor/data-model.md) · [契约索引](../specs/011-refactor/contracts/README.md) · [审查反例](architecture/agent-review.md) · [实测记录](architecture/agent-validation.md) · [研发任务](../specs/011-refactor/tasks.md)

**下一代架构和研发交接**　[负责人决定](adr/0033-engine-library.md) · [复核反例与备选](rfc/0020-engine-library.md) · [总纲、架构图和十篇详细设计](architecture.md) · [迁移对照](../specs/010-library/research.md)

| 要做的事 | 首先阅读 | 验证出口 |
| --- | --- | --- |
| 试一次从改值到验收 | [解压与上手](../tests/refactor/consumer/lab/Start.txt) · [检查自己录的画面](../tests/refactor/consumer/lab/README.md#用新录制验收) | [同一次改动的两种结果](../specs/011-refactor/evidence/TASK-011-14.md#从同一份练习检查两种意图) |
| 改一个游戏实例 | [试玩、F5 局部更新与 F6 重开](../tests/refactor/consumer/portable/README.md) · [覆盖的来源与更新](../specs/011-refactor/evidence/TASK-011-11.md#已有覆盖与非整数输入的追加验证) | [画面范围](../tests/refactor/consumer/portable/SCOPE.md) · [独立工具对照](../specs/011-refactor/evidence/TASK-011-14.md#正式一次对照的结果) |
| 窗口恢复后点击无效或多发了一份奖励 | [输入、等待与退出](../tests/refactor/consumer/wake/README.md) | [复现晚到点击](../specs/011-refactor/evidence/TASK-011-14.md#恢复时旧画面上的整次点击) · [核对实际画面](../specs/011-refactor/plan.md#窗口恢复与晚到点击) |
| 验证玩家业务更新 | [重启时选择规则](../specs/011-refactor/contracts/updates.md) | [各端实测与缺口](../specs/011-refactor/evidence/TASK-011-13.md) · [离线复验](../specs/011-refactor/plan.md#离线重验业务更新) |
| 认领开发任务 | [实施顺序与首项](../specs/010-library/plan.md)及[工作包](../specs/010-library/tasks.md) | [LIB 子项](../specs/010-library/work.md)与[范围](../specs/coverage.md) |
| 第一次实际接手 | [外部消费者与最小复验](../specs/010-library/contracts/first-consumer.md) | [领任务、受阻和独立交证](../specs/010-library/contracts/dispatch.md) |
| 定接口或接消费者 | [最低公共契约](../specs/010-library/contracts/README.md)及[数据与身份](../specs/010-library/data-model.md) | [需求与测试](../specs/010-library/spec.md)及[实验矩阵](roadmap.md) |
| 开发 C# 游戏 | [接口、场景与业务更新](rfc/0021-csharp-game-api.md) · [ADR-0034](adr/0034-csharp-game-api.md) | [接口用例](rfc/0021-csharp-game-api.md#验收与反例) · [更新契约](../specs/011-refactor/contracts/updates.md) |
| 实施 REF | [需求与验收](../specs/011-refactor/spec.md) · [Agent 与工程决策](adr/0035-agent-native.md) · [数据资产](adr/0036-data-assets.md) · [格式决定](adr/0037-structured-assets.md) | [执行子项](../specs/011-refactor/work.md) · [与现状的差距](../specs/011-refactor/research.md) |

**核心引擎研发 · 2026-12-24**　[核心研发派工台账](../specs/core-work.md) · [逐项验收](engineering/CORE_ACCEPTANCE.md)。回查 CORE-01 至 CORE-50 的依赖和证据。旧交接与各领域历史等级保留。

**未发布期**　按 [ADR-0030](adr/0030-pre-release-iteration.md) 直接修改契约并整套重建，取消前版兼容要求。[特效主规格](vfx.md) · [粒子实施拆解](../specs/vfx-plan.md) · [专项验收](engineering/VFX_ACCEPTANCE.md)。

**2026-12-20 运行链整改**　[实施与交接](../specs/maturity-work.md) · [提交与恢复](rfc/0019-runtime-transactions.md) · [设备缓存身份](../specs/c08-cache-identity.md) · [25 个领域复核](../reports/maturity-audit.md)。本批基于 `d7763f4`。RHI、脚本桥与运行时结构已变更，宿主、工具、脚本制品与测试需同版重建。

**R32 · 2026-12-18**　[历史交接](../reports/r32-status.md) · [任务台账](../specs/r32-work.md) · [25 领域 L4 复核](../reports/r32-domains.md)。基线 `7a737b2` 加 R32 改动。工程回归 46/46，性能 14/14，G16 桌面双档各 11 项通过。N04 已核四份同源包输入，待 Mac 同版验收及独立复核。25 个领域保持 L3，发布仍为 BLOCKED。

## 既有专项与证据入口

下列资料用于迁移和复测。新任务按上方 LIB 工作包分配。旧任务仍持有的写入范围必须核对，本轮不扩展表现系统。

**N03 iOS Metal**　[部署基线](adr/0031-ios-metal-baseline.md) · [能力与增强方案](rfc/0018-metal-capabilities.md) · [开发分包与命令](../specs/metal-plan.md) · [A0–A8 验收](engineering/RENDERING_ACCEPTANCE.md#ios-metal-兼容性)

**二维游戏表现**　[选型边界](adr/0029-presentation.md)确定 RmlUi、官方 Spine、自研特效与对照方向。[技术方案](rfc/0016-presentation.md)串联 01–12、RenderTexture、动态绘图和两项接入。按[实施计划](../specs/presentation-plan.md)查阶段，按[台账](../specs/presentation-work.md)回查 P00–P25，按[验收矩阵](engineering/PRESENTATION_ACCEPTANCE.md)复测。

**二维渲染整改**　从[架构一致性](adr/0025-architecture-consistency.md)、[渲染架构](rfc/0013-rendering-architecture.md)与[原生后端](rfc/0014-native-graphics.md)了解取舍。查[R32 台账](../specs/r32-work.md)与[原派工记录](../specs/rendering-work.md)，按协作规程登记，按[分包表](../specs/rendering-plan.md)查范围，按[集成契约](architecture/RUNTIME_INTEGRATION.md)交接，按[验收矩阵](engineering/RENDERING_ACCEPTANCE.md)复核。

历史 C 组从 [TASK-009-08 至 11 执行说明](../specs/009-industrial/plan.md)进入。各模块“实施决定”说明技术选择，C 组执行表规定交付结果，覆盖表规定写入范围。

- [总体架构 §4–5](architecture.md)定义各模块的职责与依赖。技术取舍随各模块规格维护，跨模块问题查[方案评审](design-review.md)。按[原实施顺序](../specs/implementation.md)查历史优先级，按[原任务表](../specs/009-industrial/work.md)查交付物。

- **[25 领域交付总表](engineering/PRODUCTION_READINESS.md)** 统一列出每个领域的实现、验收、证据和下一步。查[工作包](TASKS.md)定位负责人和写入范围，查[完成标准](engineering/DEFINITION_OF_DONE.md)确定一次交接应提供的证据。
- 从 [Runtime2D 规格](runtime-2d.md)查[原正式调用链](architecture/RUNTIME_INTEGRATION.md)、[游戏职责](architecture/GAME_BOUNDARY.md)和[失败恢复](architecture/FAILURE_RECOVERY.md)。
- 验收前核对[性能预算](engineering/PERFORMANCE_BUDGET.md)、[兼容与迁移](engineering/COMPATIBILITY.md)、[本地隔离构建与终审回读](operations/DEPLOYMENT.md)和[独立作者及设备验证](engineering/PRODUCTION_VALIDATION.md)。

[项目入口与子系统目录](../README.md) · [Agent 入口](../AGENTS.md) · [历史交接](HANDOFF.md) · [任务索引](TASKS.md) · [变更记录](../CHANGELOG.md)

[Claude Code 入口](../CLAUDE.md) 和 [Cursor 规则](../.cursor/rules/nova.mdc) 只指向公共指南。若工具从父仓库启动，显式提供本项目根的 AGENTS.md 路径。

## 按问题取用上下文

| 要解决的问题 | 权威位置 | 维护责任与触发条件 |
| --- | --- | --- |
| 为什么做、给谁用、需要哪些能力 | [PRD](product/PRD.md) · [项目原则](CONSTITUTION.md) | 产品负责人确认目标，集成负责人同步范围变化 |
| 怎样判定、分母是什么 | [实验矩阵与预算](roadmap.md) §2–4 · [非功能需求](architecture/NFR.md) | 验证负责人在实验前登记条件，改口径另开基线 |
| 哪些技术仍有争议 | [LIB 需要实测的选择](../specs/010-library/research.md#需要实测后再决定) · [选型评审 D1、D2、D5](design-review.md) · [RFC](rfc/README.md) · [ADR](adr/README.md)（现行平台与原生图形：[ADR-0024](adr/0024-four-platform-delivery.md)、[ADR-0026](adr/0026-native-graphics.md) Windows DX12 / Android GLES3+Vulkan / iOS Metal） | 提案人记录备选，决策负责人记录结论与替代关系 |
| 系统依赖和职责 | [总纲及运行图](architecture.md) · [25 保留领域 / 10 排除系统与四方边界](architecture/EXTENSIONS.md) · [边界图](architecture/diagrams/boundaries.md) · [领域](architecture/DOMAIN.md) · [术语](GLOSSARY.md) | 架构负责人维护跨模块边界，模块负责人维护各自规格 |
| 基础库迁什么、第三方如何接入 | [Godot Core 迁移](foundation.md) · [内存](memory.md) · [任务调度](job-system.md) · [第三方边界](third-party.md) | 自有基础类型和依赖桥分开核对，实验范围见[迁移记录](../probes/foundation/evidence.md) |
| 数据、兼容与调用 | [数据模型](architecture/DATA_MODEL.md) · [API](architecture/API.md) | 接口提供方和消费者共同审查，具体字段以链接的模块章节为准 |
| 各模块何时做、依赖什么 | [LIB 依赖](../specs/010-library/plan.md#按依赖推进) · [原实施安排与 D4](../specs/implementation.md) · [分阶段计划](../specs/README.md) | 跨阶段安排集中维护，各阶段 plan.md 细化执行与依赖 |
| 当前进度与缺口 | [REF 任务状态](../specs/011-refactor/work.md) · [LIB 任务状态](../specs/010-library/work.md) · [既有 25 领域交付总表](engineering/PRODUCTION_READINESS.md) · [任务登记](TASKS.md) | 各领域只维护一行结论，具体负责人、状态和证据来源保留在原任务行 |
| 怎样并行开发 | [分工与冲突处理](engineering/COLLABORATION.md) · [工程约定](engineering/CONVENTIONS.md) · [交接模板](templates/HANDOFF.md) | 集成负责人分配写入权，任务负责人交还证据 |
| 怎样编写和评审 C++ | [C++ 编码规范](engineering/CPP_STYLE.md) | 模块负责人按改动核对命名、所有权、错误、跨端边界及回归用例 |
| 质量、安全和债务 | [Testing & CI 工业级体系](engineering/TESTING.md) · [本地验证指南](../ci/README.md) · [ADR-0023](adr/0023-drop-remote-ci-repro.md) · [证据模板](templates/EVIDENCE.md) · [安全](engineering/SECURITY.md) · [技术债](engineering/TECH_DEBT.md) · [完成标准](engineering/DEFINITION_OF_DONE.md) | 测试与独立复核人检查，未决风险保留关闭条件 |
| 构建交付与异常恢复 | [交付](operations/DEPLOYMENT.md) · [排障](operations/RUNBOOK.md) | 发布负责人按平台、版本和产物分别留证 |

## 信息如何流转

```mermaid
flowchart LR
    P["PRD 目标"] --> S["SPEC 行为与 TEST 场景"]
    R["RFC 备选"] --> A["ADR 决策记录"]
    A --> S
    M["总纲与模块契约"] --> S
    S --> T["同一 TASK · 实现与验收条件"]
    T --> V["一份证据 · 正常、失败、恢复与预算"]
    V --> D["领域交付总表 · 复核结论与缺口"]
    D -->|缺口回到原任务| T
    D --> H["交接与变更"]
    D -->|逐制品审查| G["授权负责人决定是否发布"]
    V -->|反例| R
```

技术方案说明能力边界、方案取舍、接口、算法与故障语义。运行时顺序、硬件能力档和协议版本属于技术契约。研发分期、开发优先级、并行安排与工作包统一放在 `specs/`。

`docs/roadmap.md` 沿用原路径，维护实验编号、输入、反例和预算口径。原 §5 里程碑和各模块分期见[实施安排](../specs/implementation.md)。各阶段的 `spec.md` 定义行为与验收，`plan.md` 记录实施方法，`tasks.md` 登记工作包，`work.md` 记录具体执行子项。查[功能覆盖](../specs/coverage.md)、[审查与看板](engineering/WORK.md)及[实现方案补充](engineering/IMPLEMENTATION.md)。

## 维护规则

- 编号代表同一事项的历史。拆分时保留原行并指向后继，禁止重新分配旧编号。候选、批准、实现与验收分别记录。签字以可核对的决定为准。
- 同一事实只在一处改定义。索引、图和摘要指向定义。发现冲突先给出来源、基线、受影响的测试和临时处理，产品取舍由产品负责人确认，技术分歧走 RFC，实验事实保留原记录。
- 变更与相应规范、用例、迁移和交接一并评审。每次集成检查新增文件能否从本页经相对链接到达。每个里程碑复核过期提案、未关闭债务、缺测和新工具入口。
