# SPEC-011 工作包

[计划及职责](plan.md) · [验收](spec.md) · [45 个子项](work.md) · [范围](../coverage.md) · [总表](../../docs/TASKS.md)

每个包对应同尾号的验收。依赖列为完成上一包才能开始的条件，附加依赖见子项。路径含拟新增目录，描述上限，实际写入按精确文件登记。执行状态按下表与[子项](work.md)同步。单项通过不改变默认模板和发行入口，切换条件见 TASK-011-15。

| 任务 | 需求 | 直接前置 | 责任角色 | 候选写入范围 | 状态 | 负责人 | 证据 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| TASK-011-01 | FR-011-01 | TASK-010-11,TASK-010-12 | 游戏样例与验证 | tests/refactor/baseline/,tests/refactor/fixtures/ | Done | ref-game | [本包证据](evidence/TASK-011-01.md) |
| TASK-011-02 | FR-011-02 | TASK-010-04 | 类型与 SDK | engine/reflection/,tools/binding_generator/,tests/refactor/types/ | Done | ref-types | [本包证据](evidence/TASK-011-02.md) |
| TASK-011-03 | FR-011-03 | TASK-011-02,TASK-010-08 | 资源格式 | tools/asset_baker/,tests/refactor/data/ | Done | 0995209c-aea7-45f5-bca2-0816fc1192fe | [本包证据](evidence/TASK-011-03.md) |
| TASK-011-04 | FR-011-04 | TASK-011-03,TASK-010-10 | 开发宿主与资源 | engine/asset/,engine/bridges/resources/,tools/asset_baker/,tests/refactor/load/ | Done | 66117df4-d0dd-4b57-b98e-e08d4809bd2f | [本包证据](evidence/TASK-011-04.md) |
| TASK-011-05 | FR-011-05 | TASK-010-01,TASK-010-05 | 原生运行时 | engine/library/,engine/bridges/scene/,engine/scene/library/,tests/refactor/native/,engine/rendering/library/src/graphics.cpp | Done | 16179327-f25a-41e2-a7ec-63058f710127 | [本包证据](evidence/TASK-011-05.md) |
| TASK-011-06 | FR-011-06 | TASK-011-02,TASK-011-05,TASK-010-06 | 托管 SDK | sdk/scene/,tests/refactor/scene/ | Done | a4440453-13ed-4bad-9943-bd8dfd56afbf | [本包证据](evidence/TASK-011-06.md) |
| TASK-011-07 | FR-011-07 | TASK-011-04,TASK-011-06 | 场景框架 | sdk/scene/,tests/refactor/instances/ | Done | a4440453-13ed-4bad-9943-bd8dfd56afbf | [本包证据](evidence/TASK-011-07.md) |
| TASK-011-08 | FR-011-08 | TASK-011-04,TASK-011-05 | UI | engine/ui/,sdk/presentation/ui/,tests/refactor/ui/ | Done | 1d010cf2-ed16-4a36-8969-4cb46069fa10 | [本包证据](evidence/TASK-011-08.md) |
| TASK-011-09 | FR-011-09 | TASK-011-04,TASK-011-05 | VFX 与绘制 | engine/vfx/,engine/rendering/,sdk/presentation/vfx/,tests/refactor/effects/ | Done | 42d057e0-1bb6-4218-a7ec-8d82d281645e | [本包证据](evidence/TASK-011-09.md) |
| TASK-011-10 | FR-011-10 | TASK-011-01,TASK-010-11,TASK-010-12 | 开发会话 | engine/bridges/dev_session/,engine/bridges/trace/,tools/qa_cli/,tests/refactor/session/ | Done | ref-observe | [本包证据](evidence/TASK-011-10.md) |
| TASK-011-11 | FR-011-11 | TASK-011-04,TASK-011-10 | 工程工具 | tools/qa_cli/,tools/asset_baker/,tests/refactor/edits/ | Done | 70e2933d-6107-4a1d-b581-5ae72a0b7982 | [本包证据](evidence/TASK-011-11.md) |
| TASK-011-12 | FR-011-12 | TASK-010-06 | 语言运行时 | probes/refactor/startup/,tests/refactor/startup/ | Done | 13547f12-105f-45aa-b5f9-fff9cb0881f8 | [本包证据](evidence/TASK-011-12.md) |
| TASK-011-13 | FR-011-13 | TASK-011-12 | 平台与交付 | probes/refactor/targets/,tests/refactor/targets/,probes/refactor/startup/Host/VerifiedPackage.cs | Active | 1bc89d64-3e71-48d1-ad1f-04f800f0e8ad | [本包证据](evidence/TASK-011-13.md) |
| TASK-011-14 | FR-011-14 | TASK-011-07,TASK-011-08,TASK-011-09,TASK-011-11 | 独立游戏与验证 | tests/refactor/consumer/,tests/refactor/acceptance/,engine/library/direct_preview/ | Done | d39060c2-a42d-4aa9-bb7a-06d1689cd43e | [本包证据](evidence/TASK-011-14.md) |
| TASK-011-15 | FR-011-15 | TASK-011-13,TASK-011-14,TASK-010-14 | 集成与独立复核 | templates/library/,sdk/csharp/,engine/modules/managed/,engine/modules/coreclr/,engine/scripting/,tools/project_builder/,shells/,cmake/library/,ci/library/,samples/library/,tests/refactor/release/ | Planned | - | - |
