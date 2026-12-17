# SPEC-002 工作包

[按执行阶段查看 M1 实施任务](work.md) · [功能与章节](../coverage.md) · [跨阶段归属](../../docs/TASKS.md)

[场景与交付预期](spec.md) · [集成计划](plan.md) · [登记规则](../../docs/engineering/COLLABORATION.md)

写入范围是拟议分工，实际开工时按基线确认。角色表示所需职责，负责人栏登记实际认领者。M1 只做进程内输入回放。证据列链接独立记录。

| 任务 | 需求项 | 依赖 | 角色 | 写入范围 | 状态 | 负责人 | 证据 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| TASK-002-01 | FR-002-01 | - | 内核 | engine/foundation/,engine/kernel/,shells/headless/,CMakeLists.txt,engine/platform/core/ | Done | DSH+Codex | [Foundation与无头内核双端实测](../../shells/headless/evidence.md) |
| TASK-002-02 | FR-002-02 | TASK-002-01 | 场景 | engine/scene/ | Done | Codex | [Scene多世界与回放双端实测](../../engine/scene/evidence.md) |
| TASK-002-03 | FR-002-03 | TASK-002-02 | 脚本 | engine/scripting/,engine/extension/,engine/reflection/,engine/modules/dascript/,tools/binding_generator/ | Done | DSH+Codex | [反射扩展与daScript双端实测](../../engine/modules/dascript/evidence.md) |
| TASK-002-05 | FR-002-05 | TASK-002-02,TASK-002-03 | 测试 | tests/runtime/ | Done | Runtime-QA+Codex | [运行时检测器模糊测试与交叉回放实测](../../tests/runtime/evidence.md) |
