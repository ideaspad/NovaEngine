# SPEC-005 工作包

[按执行阶段查看 M4 实施任务](work.md) · [功能与章节](../coverage.md) · [跨阶段归属](../../docs/TASKS.md)

[场景与交付预期](spec.md) · [集成计划](plan.md) · [登记规则](../../docs/engineering/COLLABORATION.md)

写入范围是拟议分工，实际开工时按基线确认。角色表示所需职责，负责人栏登记实际认领者。依赖列含跨阶段任务，输入见计划。证据列链接独立记录。

原登记为 02–05、07–11，新方案只保留 02–04、07–11（`TASK-005-06` 已按 [ADR-0016](../../docs/adr/0016-drop-save.md) 移出，保留编号空位）。分别记录本地双端、Android 双 ABI、目标真机、渠道与真实大模型盲测的结果。缺失的验收证据单列。

> 下表是原始登记，供旧看板复现。当前 Web 方案按[迁移规划](../retired-0020.md)解释范围及前置关系。旧平台与动画条目仅留档。

| 任务 | 需求项 | 依赖 | 角色 | 写入范围 | 状态 | 负责人 | 证据 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| TASK-005-02 | FR-005-02 | - | 工具 | tests/blind/ | Active | Codex | [本地Probe与离线盲测实测](../../tests/blind/evidence.md)（PROBE-01..08 已 Done，`engine/ai_probe/` 已按互斥范围交接至 TASK-009-09，保留 BLIND-03 Blocked） |
| TASK-005-03 | FR-005-03 | - | 热更验证 | tests/reload/,engine/scripting/reload/ | Done | DSH | [事务热更双端72项实测](../../tests/reload/evidence.md) |
| TASK-005-04 | FR-005-04 | - | 本地化 | engine/localization/ | Done | DSH | [本地化与CLDR复数双端711项实测](../../engine/localization/evidence.md) |
| TASK-005-05 | FR-005-05 | - | 动画 | engine/animation/,tests/animation/ | Done | Codex | [原三时钟动画与12步本地重演实测（已按 ADR-0020 退场归档）](../retired-0020.md) |
| TASK-005-07 | FR-005-07 | TASK-004-03 | 资产烘焙 | tools/asset_baker/,engine/asset/cook/ | Done | Codex | [资产烘焙与双端读者111项实测](../../tools/asset_baker/evidence.md) |
| TASK-005-08 | FR-005-08 | TASK-003-03 | 二维特效 | engine/vfx/,tests/vfx2d/ | Done | NovaLead-VFX | [二维粒子与拖尾双端实测](../../tests/vfx2d/evidence.md) |
| TASK-005-09 | FR-005-09 | TASK-003-03 | 诊断 | engine/diagnostics/,tests/diagnostics/ | Done | NovaLead-Diag | [性能诊断与脱敏现场双端实测](../../tests/diagnostics/evidence.md) |
| TASK-005-10 | FR-005-10 | TASK-005-07,TASK-005-09 | 平台与导出 | templates/macos/,templates/ios/,templates/ohos/,templates/android/,templates/headless/,specs/005-m4/work.md | Active | NovaLead-Pkg | [九平台导出与Android双ABI签名实测](../../tests/export/evidence.md)（PKG-01..05/EXPORT-01..03,05,08..10/REL-01..03 已 Done，构建器/打包/测试与 6 份 Web 模板已按互斥范围交接至 TASK-009-10，保留 EXPORT-04/REL-04 Blocked 与 EXPORT-06/07 Planned） |
| TASK-005-11 | FR-005-11 | TASK-005-03,TASK-005-04,TASK-005-05,TASK-005-08 | 自动回归 | tools/qa_cli/,tests/authoring/ | Done | NovaLead-QA | [QA CLI端到端回归实测](../../tests/authoring/evidence.md) |
