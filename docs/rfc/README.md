# 方案提议与评审

[RFC-0024 用星潮和星港校验整个工程目录](0024-repository-layout.md) 已结案。[ADR-0039](../adr/0039-repository-layout.md) 采纳双游戏主线、工程边界和分批迁移。

[RFC-0023 用第二款独立游戏检验引擎的交付边界](0023-second-game.md) 已结案。[ADR-0038](../adr/0038-second-game.md) 采纳独立项目交付，样本选择由 RFC-0024 更新。

[RFC-0022 从游戏内容的可验证修改出发重构 NovaEngine](0022-agent-native.md) 的工程边界与资产入口由 [ADR-0035](../adr/0035-agent-native.md)、[ADR-0036](../adr/0036-data-assets.md) 采纳，格式由 [ADR-0037](../adr/0037-structured-assets.md) 细化。保留[实验与反例](../architecture/agent-validation.md)。

[RFC-0021 面向游戏团队的 C# API 与场景开发体验](0021-csharp-game-api.md) 的场景与业务更新边界由 [ADR-0034](../adr/0034-csharp-game-api.md) 采纳。实现及验收见 [SPEC-011](../../specs/011-refactor/plan.md)。

[RFC-0020 库式引擎与游戏开发工作流](0020-engine-library.md) 的职责与范围由 [ADR-0033](../adr/0033-engine-library.md) 采纳。实现细节和四端路径进入 [SPEC-010](../../specs/010-library/spec.md) 验证。

[RFC-0018 Metal 设备能力、基础绘制与可选增强](0018-metal-capabilities.md) 评审中。[ADR-0031](../adr/0031-ios-metal-baseline.md) 的构建与部署下限已定，按 [N03 任务表](../../specs/metal-plan.md)交接。

[RFC-0017 Android Vulkan 渲染与呈现能力分开选择](0017-android-vulkan-capabilities.md) 为草案。现行双路径沿用 [ADR-0028](../adr/0028-android-vulkan11.md)，先按 [N01 矩阵](../engineering/RENDERING_ACCEPTANCE.md#android-vulkan-版本覆盖)补齐真机证据。

[RFC-0016 二维游戏表现与运行时集成](0016-presentation.md) 评审中。关联 [ADR-0029](../adr/0029-presentation.md)、[执行计划](../../specs/presentation-plan.md)和[验收矩阵](../engineering/PRESENTATION_ACCEPTANCE.md)。

[RFC-0015 Android Vulkan 1.1 兼容与验证](0015-android-vulkan11.md) 已采纳，关联 [ADR-0028](../adr/0028-android-vulkan11.md)。

[RFC-0014 原生图形后端与工具链](0014-native-graphics.md) · 文档定稿 · Windows、Android、iOS 图形适配、制品和验收，关联 [ADR-0026](../adr/0026-native-graphics.md)。

[RFC-0013 二维渲染架构整改与兼容迁移](0013-rendering-architecture.md) · 文档定稿 · [实施分包](../../specs/rendering-plan.md)和[验收矩阵](../engineering/RENDERING_ACCEPTANCE.md)已同步。G01 六项契约与技术规格同时交付。定稿表示设计完整，正式架构决定以 [ADR 登记册](../adr/README.md) 为准。

[RFC-0012 离线 2D Web 核心精简加固与端到端闭环实施方案](0012-p0-lean-playable-web-core.md)（`Accepted` · Phase A/B 待实施，含两阶段 15 个并行工作包 `WP-00` 至 `WP-14`、公共契约迁移、写集边界及垂直切片验收标尺）。

[RFC-0011 工程与测试迁移（已撤销）](0011-showcase-regression.md)

[RFC-0010 彻底移出 Native Windows 运行与验证目标迁移计划](0010-drop-native-windows.md) 历史 Wave 1–5 清理归档；对应决定 [ADR-0021](../adr/0021-drop-native-windows.md) 已由 [ADR-0024](../adr/0024-four-platform-delivery.md) 取代，现行确立 Windows、Android、iOS、Web 四平台均为正式游戏交付与开发验证目标。

[RFC-0009 收缩交付范围及迁移计划](0009-core-scope.md) 的范围讨论已关闭并完成 Wave A/B 实施与复核，结论见 [ADR-0020](../adr/0020-core-scope.md)。

[RFC-0008 核心运行时与工程判据](0008-production.md) 已结案。采用调用方驱动、按操作提交和证据分层。见 [ADR-0017 至 0019](../adr/README.md)。

[RFC-0004 研发阶段顺序](0004-priorities.md) 已关闭，原顺序已由 [RFC-0006](0006-offline-2d.md) 和 [ADR-0015](../adr/0015-offline-2d.md) 取代。[RFC-0007 移出存档与持久化系统](0007-drop-save.md) 已关闭，结论记入 [ADR-0016](../adr/0016-drop-save.md)。

当前决定见 [RFC-0003 基础库与第三方依赖边界](0003-foundation.md)。[RFC-0002](0002-no-stl.md) 保留原禁令的历史依据。

[评审中 RFC-0019 正式游戏运行链的提交与恢复](0019-runtime-transactions.md) · [开放提案 RFC-0001](0001-m0.md) · [草案 RFC-0005 统一 EntityHandle / EntityRef](0005-entity-handle-unification.md) · [模板](TEMPLATE.md) · [决策登记册](../adr/README.md)

跨模块契约、核心依赖、业务目标、兼容或发行策略变更先记录方案。由集成负责人分配唯一编号，提案人写 Draft，列生产者与消费者，进入 In Review 时请相关负责人以同一判据比较。保留反对意见、缺失证据和尚未答复的问题。记录采纳、部分采纳、拒绝或撤回及其依据，标记 Closed。涉及架构的结论进入 ADR，需求与用例同步更新。局部实现修复沿用已有决定。
