# RFC-0009 收缩交付范围及迁移计划

状态：Implemented & Verified（2026-12-16 Wave A/B 收口），范围决定见 [ADR-0020](../adr/0020-core-scope.md)。**Wave A（W1–W5 源码/模板/构建器/测试清理 + Android Native 真机验证）与 Wave B（CI 30/30、终审 53 套件与文档零断链收口）已全部实施并经独立复核；本轮真实测试暴露的 7 项引擎待修缺陷与产品放行阻塞项如实记录于[当前交接](../HANDOFF.md)与[25 领域交付总表](../engineering/PRODUCTION_READINESS.md)。**

## 选择与代价

同时维护多套发行壳、渠道分包及自研动画，会占用核心运行时、渲染恢复和内容工作流的开发时间。项目负责人选择在后续实施时彻底清理相关源码、模板和依赖，迁移受影响的样例与测试。仅隐藏构建开关仍会留下维护成本。删除全部 Windows 开发能力则会丢失本机回归与 GPU 对照，两者均未采用。

优先让正式 Web 游戏中的输入、脚本、世界、UI、资源和渲染可以一起运行、一起恢复。重点核对[正式消费者](../architecture/RUNTIME_INTEGRATION.md)和[失败后的下一次实际操作](../architecture/FAILURE_RECOVERY.md)。新作品应能在无需修改引擎、模板和构建器的条件下改变规则与界面。

## 当批迁移顺序与结果

下表保留 Wave A/B 原批次的结论与失败项。原双工程专项已退役，见 [ADR-0022](../adr/0022-showcase-regression.md)。

| 顺序 | 待处理的生产者与消费者 | 迁移和验收 |
| --- | --- | --- |
| 1. 冻结基线 | 构建器、工程清单、导出模板、当批三款游戏工程、终审清单 | **已完成**：记录原修订、配置、依赖、输入轨迹、失败样本和制品摘要；保留原任务与需求编号 |
| 2. 迁移交付入口 | Web 模板、项目构建器、平台策略及发布清单 | **已完成（W1/W2 独立复核通过）**：移除 `templates/windows/`、`shells/minigame_wx/`、`templates/minigame_{wx,tt}/`、`probes/wx/`；旧目标/Profile/`animJson` 明确返回 `rc=2` 且保留上一目录 |
| 3. 解除动画依赖 | 核心构建图、Runtime2D、脚本绑定、资源烘焙、样例及测量程序 | **已完成（W3/W4 独立复核通过）**：删除 `engine/animation/`、`tests/animation/`、`tests/anim_blend/`；玩法迁移至 `fixedStepEvents`、`kWorldSnapshotSchemaVersion=2u`，补齐 `OnDeviceLost`/`RebindDevice`，链接图 `0` 动画符号 |
| 4. 迁移验证 | GAME-01/02、CHECK-01..04、WIRE-04、DATA-06、BUD、SUST、PILOT | **已完成工程迁移（W4/W5 + Android 真机 + 专项测试）**：历史交付回归与 14 组测试与 Android Native 真机（Redmi K20 Pro `4be26c9c`）复核通过；`WIRE-04`/`BUD-01`/`BUD-03`/`T09` 诚实保留失败与缺口，禁止靠删减反例通过 |
| 5. 核对依赖和成本 | 干净重建、最终链接、资源包、CI、终审与看板 | **已完成（Wave B 收口）**：根工程双端 CTest 30/30 仓外干净重建通过、终审 53 套件 + `uncategorized == 0`、`--gate-mode release` 严格 fail-closed（exit 2）、全仓文档 0 断链 |

## 迁移失败与回退

若 Web 仍引用平台专用文件、旧工程静默丢失规则、暂停改变权威步数或基础回归丢失覆盖，停止该批迁移并恢复配套源码、模板、工程、工具及原制品。记录首个差异后重测。原有小游戏或 Windows 成绩仅说明原配置。任何新预算和产品批准都需单独确认。
