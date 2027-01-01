# 交付规格索引

**当前主线**　[SPEC-012 星潮与星港双游戏重构](012-game/plan.md) 在 LIB 与 REF 基础上增加 PLAY。按 [ADR-0039](../docs/adr/0039-repository-layout.md) 从[目录](012-game/contracts/layout.md)与[两款工程](012-game/contracts/dual-project.md)出发，验证独立安装、编辑、运行、业务冷启和公开接手。仓外原创与盲测分开验证。看[验收](012-game/spec.md)、[19 包](012-game/tasks.md)及[75 项](012-game/work.md)。

**目标架构重构**　先读 [SPEC-011 计划](011-refactor/plan.md) 和[任务表](011-refactor/tasks.md)。执行 `python -B scripts/board.py --phase REF`，从普通工程、声明、原生直绘、冷启动四项准备工作起步。

**已有 LIB 工作**　从 [SPEC-010 交接](010-library/plan.md)进入 LIB 独立阶段。首项按[消费者验收](010-library/contracts/first-consumer.md)和[登记示例](010-library/contracts/dispatch.md)执行。新需求和旧基线的差异见[迁移对照](010-library/research.md)。下列 CORE、专项和早期规格按原编号追溯。

**核心研发子项 · 2026-12-24**　[核心研发派工台账](core-work.md) · [逐项验收](../docs/engineering/CORE_ACCEPTANCE.md)。本批沿用 TASK-009-08 至 11 的原需求和验收编号，按 CORE 编号配对交付与用例。

**未发布期**　按 [ADR-0030](../docs/adr/0030-pre-release-iteration.md) 直接修改契约并整套重建，取消前版兼容要求。[特效主规格](../docs/vfx.md) · [粒子实施拆解](vfx-plan.md) · [专项验收](../docs/engineering/VFX_ACCEPTANCE.md)。

[二维表现设计](../docs/rfc/0016-presentation.md)按[实施计划](presentation-plan.md)分阶段交付。[P00–P25 台账](presentation-work.md)记录依赖和写者，[V00–V17](../docs/engineering/PRESENTATION_ACCEPTANCE.md)记录复测要求。

[派工台账](rendering-work.md)登记 WP、G、N 的实际锁和依赖。[二维渲染分包与交接](rendering-plan.md)沿用原功能编号和 WP。由[渲染架构](../docs/rfc/0013-rendering-architecture.md)与[原生后端](../docs/rfc/0014-native-graphics.md)定义跨层契约，由[验收矩阵](../docs/engineering/RENDERING_ACCEPTANCE.md)追溯各平台证据。

历史实施包 [TASK-009-08 至 11](009-industrial/tasks.md) 复用 SPEC-009。按[先后顺序](implementation.md)、[执行说明](009-industrial/plan.md)、[子项清单](009-industrial/work.md)和[各组写入范围](coverage.md)分派。

从 [25 领域交付总表](../docs/engineering/PRODUCTION_READINESS.md)查当前状态、缺口与证据。从[实施安排](implementation.md)查每个里程碑应同时验证的质量要求。研发与工业化共用一次交付和同一组原始记录。

[ADR-0020](../docs/adr/0020-core-scope.md) 保留离线二维范围、25 个核心领域并移出小游戏与自研动画。[ADR-0024](../docs/adr/0024-four-platform-delivery.md)（取代 [ADR-0021](../docs/adr/0021-drop-native-windows.md)，当前不支持鸿蒙）确立 **Windows、Android、iOS、Web（WASM + WebGL2，桌面与移动浏览器同一制品分测）均为正式游戏交付与开发验证目标**。已退役的内置工程与专项按 [ADR-0022](../docs/adr/0022-showcase-regression.md) 保留历史记录。

[产品需求](../docs/product/PRD.md) · [实验矩阵与判据](../docs/roadmap.md) · [协作规则](../docs/engineering/COLLABORATION.md) · [下一份规格模板](TEMPLATE.md)

M0–M5 表示交付里程碑。每个里程碑按涉及的能力选用 SPEC-009 的 IA–IE、IG 质量要求。按[工作包入口](../docs/TASKS.md)查登记位置、负责人和依赖，跨阶段任务只在原表登记。

| 阶段 | 规格 | 设计输入 | 执行 |
| --- | --- | --- | --- |
| LIB | [SPEC-010 库式 Runtime](010-library/spec.md) | [复核](010-library/research.md) · [交接](010-library/plan.md) · [模型](010-library/data-model.md) · [契约](010-library/contracts/README.md) | [任务](010-library/tasks.md) · [子项](010-library/work.md) |
| REF | [SPEC-011 游戏框架与 Agent](011-refactor/spec.md) | [基线](011-refactor/research.md) · [计划](011-refactor/plan.md) · [模型](011-refactor/data-model.md) · [契约](011-refactor/contracts/README.md) | [任务](011-refactor/tasks.md) · [子项](011-refactor/work.md) |
| M0 | [SPEC-001 选型探针与 Web 同壳组合](001-m0/spec.md) | [调研](001-m0/research.md) · [计划](001-m0/plan.md) · [模型](001-m0/data-model.md) · [契约](001-m0/contracts/README.md) | [任务](001-m0/tasks.md) |
| M1 | [SPEC-002 无头模拟、脚本与生命周期](002-m1/spec.md) | [调研](002-m1/research.md) · [计划](002-m1/plan.md) · [模型](002-m1/data-model.md) · [契约](002-m1/contracts/README.md) | [任务](002-m1/tasks.md) |
| M2 | [SPEC-003 RHI 与二维渲染](003-m2/spec.md) | [调研](003-m2/research.md) · [计划](003-m2/plan.md) · [模型](003-m2/data-model.md) · [契约](003-m2/contracts/README.md) | [任务](003-m2/tasks.md) |
| M3 | [SPEC-004 正式工程回放与跨端换包](004-m3/spec.md) | [调研](004-m3/research.md) · [计划](004-m3/plan.md) · [模型](004-m3/data-model.md) · [契约](004-m3/contracts/README.md) | [任务](004-m3/tasks.md) |
| M4 | [SPEC-005 本地 AI、二维工具链与恢复](005-m4/spec.md) | [调研](005-m4/research.md) · [计划](005-m4/plan.md) · [模型](005-m4/data-model.md) · [契约](005-m4/contracts/README.md) | [任务](005-m4/tasks.md) |
| M5 | [SPEC-006 二维交付与跨阶段评估](006-m5/spec.md) | [调研](006-m5/research.md) · [计划](006-m5/plan.md) · [模型](006-m5/data-model.md) · [契约](006-m5/contracts/README.md) | [任务](006-m5/tasks.md) |
| M0–M5 共用 | [SPEC-009 质量与验收要求](009-industrial/spec.md) | [依据](009-industrial/research.md) · [适用条件](009-industrial/plan.md) · [记录](009-industrial/data-model.md) · [契约](009-industrial/contracts/README.md) | [任务](009-industrial/tasks.md) · [子项](009-industrial/work.md) |

[LIB 与历史 D4](implementation.md) · [按技术章节查任务](coverage.md)
