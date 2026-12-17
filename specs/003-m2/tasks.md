# SPEC-003 工作包

[按执行阶段查看 M2 实施任务](work.md) · [功能与章节](../coverage.md) · [跨阶段归属](../../docs/TASKS.md)

[场景与交付预期](spec.md) · [集成计划](plan.md) · [登记规则](../../docs/engineering/COLLABORATION.md)

写入范围是拟议分工，实际开工时按基线确认。角色表示所需职责，负责人栏登记实际认领者。依赖列标识本阶段任务，跨阶段输入见计划。证据列链接独立记录。

| 任务 | 需求项 | 依赖 | 角色 | 写入范围 | 状态 | 负责人 | 证据 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| TASK-003-01 | FR-003-01 | - | RHI | engine/rendering/rhi/,engine/rendering/core/,tools/shader_compiler/ | Done | DSH+Codex | [RHI与三后端双端实测](../../engine/rendering/rhi/evidence.md) |
| TASK-003-02 | FR-003-02 | TASK-003-01 | 渲染验证 | tests/rhi/ | Done | DSH | [三后端一致性与Golden像素实测](../../tests/rhi/evidence.md) |
| TASK-003-03 | FR-003-03 | TASK-003-01 | 二维 | engine/rendering/renderer_2d/,engine/camera/2d/ | Done | Camera2D+Renderer2D | [二维相机与渲染器双端实测](../../engine/rendering/renderer_2d/evidence.md) |
