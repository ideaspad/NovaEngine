# SPEC-006 工作包

[验收场景](spec.md) · [子项](work.md) · [复测计划](plan.md)

> 下表是原始登记，供旧看板复现。当前 Web 方案按[迁移规划](../retired-0020.md)解释范围及前置关系。旧平台与动画条目仅留档。

| 任务 | 需求项 | 依赖 | 角色 | 写入范围 | 状态 | 负责人 | 证据 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| TASK-006-01 | FR-006-01 | TASK-005-11 | M4 基准 | specs/006-m5/plan.md | Blocked | Codex | [原基准已退役](plan.md)，四档性能与实际呈现缺证 |
| TASK-006-02 | FR-006-02 | TASK-005-11,TASK-001-03 | M4 设备复核 | tests/final-device/ | Blocked | NovaLead | [浏览器局部验证，真机缺席](../../tests/final-device/evidence.md) |
| TASK-006-03 | FR-006-03 | TASK-005-11 | M5 独立复核 | tests/final-review/,specs/006-m5/work.md | Planned | Codex | [终审矩阵](../../tests/final-review/evidence.md)，[GAME 缺证，CHECK 单独复核](work.md)（已释放 tests/final-review/ 交 TASK-009-11） |
| TASK-006-04 | FR-006-04 | TASK-006-01,TASK-006-02,TASK-006-03 | M5 终审 | reports/m5/ | Blocked | NovaLead | [未放行](../../reports/m5/audit.md) |
