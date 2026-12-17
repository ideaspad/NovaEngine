# SPEC-004 工作包

[按执行阶段查看 M3 实施任务](work.md) · [功能与章节](../coverage.md) · [跨阶段归属](../../docs/TASKS.md)

[场景与交付预期](spec.md) · [集成计划](plan.md) · [登记规则](../../docs/engineering/COLLABORATION.md)

写入范围是拟议分工，实际开工时按基线确认。角色表示所需职责，负责人栏登记实际认领者。依赖列标识本阶段任务，跨阶段输入见计划。证据列链接独立记录。

移动浏览器使用同一 Web 制品复验触控、旋转、中文 HUD、焦点与换包恢复，按 DEVICE-01..04、FINAL-01..03 分设备记录。原小游戏适配层成绩仅作历史记录。

> 下表是原始登记，供旧看板复现。当前 Web 方案按[迁移规划](../retired-0020.md)解释范围及前置关系。旧平台与动画条目仅留档。

| 任务 | 需求项 | 依赖 | 角色 | 写入范围 | 状态 | 负责人 | 证据 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| TASK-004-01 | FR-004-01 | - | 玩法 | specs/004-m3/plan.md,engine/input/,shells/windows_vulkan/,shells/web/,shells/minigame_wx/ | Done | Codex+DSH | 原工程已移除，验收条件见[集成计划](plan.md) |
| TASK-004-02 | FR-004-02 | TASK-003-03 | 界面 | engine/ui/,tests/ui/ | Done | NovaLead-UI+Codex | [RmlUi 界面与字形记录](../../tests/ui/evidence.md)，弹窗[专项已退役](../../docs/adr/0022-showcase-regression.md) |
| TASK-004-03 | FR-004-03 | TASK-002-02,TASK-003-01 | 资产 | engine/asset/ | Done | Codex | [资产水合与本地内容包双端实测](../../engine/asset/evidence.md) |
| TASK-004-04 | FR-004-04 | TASK-004-03 | 集成 | tests/bundle/ | Blocked | DSH+Codex | [桌面与Web同实例换包实测](../../tests/bundle/evidence.md)（原微信小游戏项已按 [ADR-0020](../retired-0020.md) 退场） |
| TASK-004-05 | FR-004-05 | TASK-004-03 | 性能 | tests/device/ | Blocked | NovaLead | [桌面浏览器采样，待真机](../../tests/device/evidence.md) |
