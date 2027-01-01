# 架构决策登记册

[ADR-0039 按交付职责组织仓库，以星潮和星港验证重构](0039-repository-layout.md) 已接受。见[仓库地图](../architecture/repository.md)和[迁移顺序](../../specs/012-game/contracts/layout.md)。

[ADR-0038 以第二款独立游戏验收默认开发路径](0038-second-game.md) 已接受。保留独立消费、可迁移 SDK 与技术排险，工作样本和实施顺序按 ADR-0039 调整。

[ADR-0033 库式引擎、应用所有权与 AI 开发边界](0033-engine-library.md) 为后续研发依据。A02 已取代，A03–A05、A09 仅保留适用部分。领域 19–22 的名称、驱动和事务范围按[总纲](../architecture.md)读取。

[ADR-0034 C# 场景框架与业务逻辑更新边界](0034-csharp-game-api.md) 已接受。默认提供可选 C# 框架，独立更新业务实现，重启生效。见[接口行为](../rfc/0021-csharp-game-api.md)。

[ADR-0035 面向 Agent 的工程、运行与验证边界](0035-agent-native.md) 已接受。明确外部工具权限、观察依据、表现契约和分端验证。见[目标架构](../architecture/agent-native.md)。

[ADR-0036 四类内容沿用序列化数据资产](0036-data-assets.md) 已接受。只确定资产编写方式，保留 [ADR-0033](0033-engine-library.md) 的游戏代码与程序化创建入口。

[ADR-0037 结构化资产的 JSON 源格式、层级与稳定寻址](0037-structured-assets.md) 已接受。见[实例覆盖示例](../../specs/011-refactor/data-model.md)。以上增量均由 [SPEC-011](../../specs/011-refactor/plan.md) 排期。

[ADR-0022 内置工程和专项回归方案（已撤销）](0022-showcase-regression.md)

[A01–A10 原始定义](../architecture.md) · [D1、D2、D5 技术评审](../design-review.md) · [提案](../rfc/README.md) · [新增模板](TEMPLATE.md)

每个文件的状态行是该决定的状态来源。编号按已有候选一一映射，后续新决定继续递增。Approved 的实验范围与 Accepted 的架构选择分开记录。

| 原编号 | 记录 | 主要定义 |
| --- | --- | --- |
| A01 | [ADR-0001 跨端核心与离线宿主](0001-platform.md) | [platform](../platform.md) |
| A02 | [ADR-0002 脚本抽象与双路径（已取代）](0002-scripting.md) | [scripting](../scripting.md) |
| A03 | [ADR-0003 双平面微内核](0003-kernel.md) | [kernel](../kernel.md) |
| A04 | [ADR-0004 多世界与混合实体](0004-scene.md) | [scene](../scene.md) |
| A05 | [ADR-0005 玩法对象和批量调用](0005-scripting.md) | [scripting](../scripting.md) |
| A06 | [ADR-0006 二维绘制与中文 UI](0006-ui.md) | [ui](../ui.md) |
| A07 | [ADR-0007 二维画序与离屏合成](0007-render-graph.md) | [renderer-2d](../renderer-2d.md) |
| A08 | [ADR-0008 分级 RHI 和离线 Shader](0008-rhi.md) | [rhi](../rhi.md) |
| A09 | [ADR-0009 本地 Probe 与盲测](0009-ai-probe.md) | [ai-probe](../ai-probe.md) |
| A10 | [ADR-0010 按实验与反例判定](0010-roadmap.md) | [验证标准](../roadmap.md) |

## 工程决策

- [ADR-0032 运行时的提交、恢复与表现目标](0032-runtime-transactions.md) 提议中。

- [ADR-0031 iOS Metal 构建与部署基线](0031-ios-metal-baseline.md) 已接受。Xcode 27 起，最低 iOS / iPadOS 15.0。对应 [N03 开发交接](../../specs/metal-plan.md)。

- [ADR-0030 首次正式发布前允许破坏式迭代](0030-pre-release-iteration.md) 局部修订 ADR-0017、0026 的跨版本义务。

- [ADR-0029 二维表现的选型与实现边界](0029-presentation.md) 已接受（2026-12-18）。确定 RmlUi、官方 Spine、自研特效及行为对照，部分修订 ADR-0006、ADR-0020。[RFC-0016](../rfc/0016-presentation.md) 仍在评审。

- [ADR-0027 纳入鸿蒙为第五正式交付目标（已撤销）](0027-five-platform-delivery.md) 已撤销（Superseded，2026-12-17）。当前不支持鸿蒙（HarmonyOS NEXT / `ohos`），回归现行 [ADR-0024](0024-four-platform-delivery.md) 四平台范围。
- [ADR-0028 Android Vulkan 1.1 基线](0028-android-vulkan11.md) 已接受，取代 ADR-0026 中 Android Vulkan 的最低版本。
- [ADR-0026 原生图形后端与工具链](0026-native-graphics.md) 已接受（Accepted，2026-12-17）。确立 Windows 原生图形后端采用 Direct3D 12（DX12，非 Vulkan），保留 WebGL2。Android Vulkan 下限由 ADR-0028 修订。另记录 iOS Metal 推荐路线与 [RFC-0014](../rfc/0014-native-graphics.md) 的替代及撤回条件。
- [ADR-0025 保持整个引擎的架构一致性](0025-architecture-consistency.md) 已接受（2026-12-17）。第三方接入和替换须核对对象身份、生命周期、资源管理与调度。技术选型另行评审。
- [ADR-0024 确立 Windows、Android、iOS、Web 四平台正式交付与开发验证目标](0024-four-platform-delivery.md) 已接受（Accepted，2026-12-17）。取代 [ADR-0021](0021-drop-native-windows.md) 并修订 [ADR-0020](0020-core-scope.md) 的平台交付边界，确立 Windows、Android、iOS、Web（WASM + WebGL2）均为正式游戏交付与开发验证目标（当前不支持鸿蒙与小游戏）。
- [ADR-0023 纯核心仓库的本地工程门禁范围](0023-drop-remote-ci-repro.md) 已接受（Accepted，2026-12-17）。保留本地隔离构建、性能门禁、原子发布恢复和同版本终审。

- [ADR-0021 彻底移出全部 Native Windows 运行与验证目标](0021-drop-native-windows.md) 已由 [ADR-0024](0024-four-platform-delivery.md) 取代（Superseded；保留历史 Wave 1–5 实施与清理记录）。历史迁移方案与任务映射见 [RFC-0010](../rfc/0010-drop-native-windows.md) 与 [retired-0021](../../specs/retired-0021.md)。
- [ADR-0020 聚焦二维核心与 Web 交付](0020-core-scope.md) 已接受并完成 Wave A/B 实施（25 领域、移出小游戏与自研动画继续有效；平台交付边界已由 [ADR-0024](0024-four-platform-delivery.md) 扩展为四平台）。历史清理与复测边界见 [RFC-0009](../rfc/0009-core-scope.md)。

- [ADR-0012 自有代码禁用 STL，第三方内部可使用](0012-stl-boundary.md) 和 [ADR-0013 从 Godot 迁移 Foundation](0013-godot-foundation.md) 已接受。依据见 [RFC-0003](../rfc/0003-foundation.md)。
- [ADR-0011 原全项目禁令](0011-no-stl.md) 已被 ADR-0012 取代。[历史记录](../rfc/0002-no-stl.md)保留原复测条件。

- [ADR-0014 研发顺序与验收边界](0014-priorities.md) 已由 [ADR-0015 离线二维范围](0015-offline-2d.md) 取代。
- [ADR-0016 现阶段不包含存档与持久化系统](0016-drop-save.md) 已接受，在 ADR-0015 离线二维范围基础上移出存档系统。依据见 [RFC-0007](../rfc/0007-drop-save.md)。

## 离线二维核心实施决定

[RFC-0008](../rfc/0008-production.md) 的三项工程决定已采纳。既有预算、公共 ABI 与发布授权范围保持不变。实施与复核在 [SPEC-009](../../specs/009-industrial/work.md) 单独登记。

- [ADR-0017 引擎与游戏分离](0017-game-boundary.md) 规定游戏入口、规则归属与独立制作验证。
- [ADR-0018 跨模块事务提交与失败恢复](0018-failure-recovery.md) 规定失败边界和恢复后的操作验证。
- [ADR-0019 任务、能力成熟度与发布判定分离](0019-production-gates.md) 规定如何从原始证据判断可交付范围。

## 生命周期

- Proposed 记录上下文、驱动因素、备选、代价、验证和重审条件。可列已有建议和反例。
- Accepted 或 Rejected 需要决定人、日期、适用范围、依据与复测要求。实验通过不会自动批准选型。
- Superseded 保留原决定与生效历史，链接已接受的新 ADR。后继记录反向引用前任，迁移活跃规格并保留历史证据。禁止覆盖旧理由或回收编号。
