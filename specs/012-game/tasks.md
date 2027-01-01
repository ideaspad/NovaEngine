# SPEC-012 星潮与星港双游戏重构工作包

[执行安排](plan.md) · [验收场景](spec.md) · [执行子项](work.md) · [契约](contracts/README.md) · [数据与证据](data-model.md)

每包对应同尾号的 FR 与 TEST。先查 [17 目录](contracts/layout.md) 和 [18 工程](contracts/dual-project.md)，再从 01、02、03、11 等可并行任务接续。每个子项继承父包直接前置并叠加自身条件。候选范围列出可能涉及的路径，操作前须按[协作规程](../../docs/engineering/COLLABORATION.md)核对实际写入、设备与仓外目录。

| 任务 | 需求 | 直接前置 | 责任角色 | 候选写入范围 | 状态 | 负责人 | 证据 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| TASK-012-01 | FR-012-01 | TASK-011-14,TASK-012-18 | 游戏制作与独立测试 | tests/play/acceptance/ | Done | 1bc89d64-3e71-48d1-ad1f-04f800f0e8ad | [本包证据](evidence/TASK-012-01.md) |
| TASK-012-02 | FR-012-02 | TASK-010-09,TASK-011-05,TASK-011-06 | SDK 集成 | sdk/packaging/,tools/cli/install/,tests/play/kit/ | Done | 1bc89d64-3e71-48d1-ad1f-04f800f0e8ad | [本包证据](evidence/TASK-012-02.md) |
| TASK-012-03 | FR-012-03 | TASK-011-02,TASK-011-04 | 类型生成与加载 | tools/binding_generator/,engine/asset/preview/Nova.Assets.props,sdk/packaging/authoring/,games/authoring/,tests/play/types/ | Done | 1bc89d64-3e71-48d1-ad1f-04f800f0e8ad | [本包证据](evidence/TASK-012-03.md) |
| TASK-012-04 | FR-012-04 | TASK-012-01,TASK-012-02,TASK-012-17,TASK-012-18 | 独立接收者与 SDK 集成 | tools/cli/export/,tests/play/first/ | Review | 1bc89d64-3e71-48d1-ad1f-04f800f0e8ad | [本包证据](evidence/TASK-012-04.md) |
| TASK-012-05 | FR-012-05 | TASK-012-03,TASK-011-11 | 工程工具与资产读取 | tools/asset_baker/,engine/asset/preview/,engine/bridges/resources/,games/authoring/,sdk/packaging/authoring/,tests/play/edit/ | Done | 1bc89d64-3e71-48d1-ad1f-04f800f0e8ad | [本包证据](evidence/TASK-012-05.md) |
| TASK-012-06 | FR-012-06 | TASK-011-05,TASK-011-06,TASK-011-07 | 场景框架和原生服务 | sdk/scene/,engine/library/direct/,engine/bridges/scene/,engine/asset/preview/SourceStore.cs,sdk/packaging/authoring/SceneClient/ProjectScene.cs,sdk/packaging/runtime/,tests/play/loop/ | Done | 1bc89d64-3e71-48d1-ad1f-04f800f0e8ad | [本包证据](evidence/TASK-012-06.md) |
| TASK-012-07 | FR-012-07 | TASK-011-08,TASK-011-09,TASK-011-14 | 界面、表现和图形团队 | engine/ui/library/,engine/vfx/library/,engine/rendering/glyphs/,sdk/presentation/,tests/refactor/effects/compose/native.py,tests/refactor/consumer/game/Showcase.cs,tests/play/view/ | Done | 1bc89d64-3e71-48d1-ad1f-04f800f0e8ad | [本包证据](evidence/TASK-012-07.md) |
| TASK-012-08 | FR-012-08 | TASK-012-05,TASK-012-06,TASK-012-07 | 两款游戏团队与集成测试 | games/Starfall/,games/Starport/,hosts/windows/application/,sdk/packaging/application/,engine/library/direct_preview/,tests/refactor/consumer/native.py,tests/play/acceptance/origins/,tests/play/flow/ | Done | 1bc89d64-3e71-48d1-ad1f-04f800f0e8ad | [本包证据](evidence/TASK-012-08.md) |
| TASK-012-09 | FR-012-09 | TASK-011-10,TASK-011-11,TASK-011-14 | 开发工具与独立核验 | engine/bridges/dev_session/,engine/bridges/trace/,tools/qa_cli/,tests/play/session/ | Done | 1bc89d64-3e71-48d1-ad1f-04f800f0e8ad | [本包证据](evidence/TASK-012-09.md) |
| TASK-012-10 | FR-012-10 | TASK-012-01,TASK-011-12 | 项目业务与故障测试 | tests/play/settlement/ | Done | 1bc89d64-3e71-48d1-ad1f-04f800f0e8ad | [本包证据](evidence/TASK-012-10.md) |
| TASK-012-11 | FR-012-11 | TASK-011-12 | 平台负责人和独立复核 | tests/play/risks/ | Active | 34c66c61-a3e5-4957-9805-672358909789 | [本包证据](evidence/TASK-012-11.md) |
| TASK-012-12 | FR-012-12 | TASK-012-08,TASK-012-09,TASK-012-10 | 双工程桌面集成与发行验证 | tests/play/desktop/,tools/cli/verify/,games/updates/,tests/play/flow/driver/,tests/play/flow/player/ | Active | 34c66c61-a3e5-4957-9805-672358909789 | [本包证据](evidence/TASK-012-12.md) |
| TASK-012-13 | FR-012-13 | TASK-012-12 | 非实现者与工具评测 | tests/play/handoff/ | Planned | - | - |
| TASK-012-14 | FR-012-14 | TASK-012-12 | 平台集成与设备验证 | tests/play/targets/ | Planned | - | - |
| TASK-012-15 | FR-012-15 | TASK-012-11,TASK-012-13,TASK-012-14,TASK-010-14,TASK-011-13 | 集成与独立发行复核 | tests/play/delivery/ | Planned | - | - |
| TASK-012-16 | FR-012-16 | TASK-012-01 | 产品、外部团队与独立评测 | tests/play/pilot/ | Planned | - | - |
| TASK-012-17 | FR-012-17 | - | 架构、文档和仓库工具 | AGENTS.md,README.md,docs/architecture.md,docs/architecture/repository.md,docs/architecture/host-layout.md,docs/INDEX.md,docs/TASKS.md,engine/README.md,sdk/README.md,tools/README.md,tests/README.md,samples/README.md,scripts/check_docs.py,scripts/test_repository_links.py,scripts/test_repository_layout.py,scripts/board.py,scripts/board.html,scripts/test_game_board.py | Done | 1bc89d64-3e71-48d1-ad1f-04f800f0e8ad | [本包证据](evidence/TASK-012-17.md) |
| TASK-012-18 | FR-012-18 | TASK-012-17,TASK-010-09,TASK-011-05 | 项目、工具与独立复建 | games/,tools/project_builder/nova_game.py,tools/project_builder/nova_builder/managed_game.py,tools/project_builder/nova_builder/game_content.py,tools/project_builder/build_desktop_sdk.py,tools/project_builder/windows_sdk.cmake,samples/library/cook_starfall.py,samples/library/cook_starport.py,samples/library/cook_themes.py,tests/library/gameplay/,tests/library/starfall/,tests/library/starport/,tests/library/platform/build_desktop_sdk.py,tests/library/platform/windows_sdk.cmake,tests/library/platform/test_desktop_sdk.py,tests/library/platform/test_verify_game.py,ci/library/verify_game.py,docs/engineering/LIB_GAMEPLAY.md | Done | 1bc89d64-3e71-48d1-ad1f-04f800f0e8ad | [本包证据](evidence/TASK-012-18.md) |
| TASK-012-19 | FR-012-19 | TASK-012-04 | 模块所有者与迁移复核 | framework/,hosts/,engine/,sdk/,shells/,templates/,tools/,samples/,tests/,ci/,cmake/,CMakeLists.txt | Planned | - | - |

## 交接说明

1. **工程与产品。** 17 管仓库边界和导航，核对本批并行递交的候选项目与工具路径。18 的正式独立复建与整包签收等 17 通过，交付可搬迁项目、正式源码工具及开发机验证。02 负责公开安装物，04 用同版安装物独立复验两个工程。03 可先行验证新项目声明，05 再接入内容。不要把安装物的缺件放在验证脚本里补齐。
2. **实际游戏。** 01 固定独立判据。10 先在仓外副本验证业务状态与故障。08 负责把 05 至 07 的候选纳入两款游戏，接 PLSTATE-02 的账本契约，交含星潮领取及星港起降的随包 A。09 以 A 追查真实输入。12 在封存已安装的 A 后才制作正式候选 B。独立断言、模拟账本和失败输入留在验证侧，游戏不导入测试模块。
3. **共享写入。** 17、18 涉及的共享脚本由集成者按文件交接。11、14、16 按[子范围](work.md#targets)分端调度。19 列的是涉及模块的并集，实施时先按[迁移表](contracts/layout.md#batches)缩到实际交接文件，再登记。原 LIB、REF 共享入口和设备始终以原表和实时预约为准。
4. **切换与价值。** 15 等原签收后复核同批交接，19 的清理项还要等 15。旧号不反向等新号。16 以独立作者、盲测和维护成本评价长期投入，持有公开游戏的参与者不能充任陌生样本。
