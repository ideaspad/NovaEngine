# SPEC-010 工作包登记

[接手顺序](plan.md) · [需求与验收](spec.md) · [逐项派工](work.md) · [写入范围](../coverage.md) · [任务总表](../../docs/TASKS.md)

下列包号对应各自的主要设计，跨包接口以[公共契约](contracts/README.md)为准。路径含拟新增目录，用于检查重叠，实际写入须另行登记精确文件。共享 CMake、导出清单和本表由集成负责人串行更新。13 的包级前置列共用交付，另按[分端子项](work.md#分端写入范围)逐行等待 07 同端的独立签收。各端可独立开工，13 整包关闭仍需 07 整包通过。

[01、02 应用帧](../../docs/architecture/target/runtime.md) · [03、14 装配](../../docs/architecture/target/modules.md) · [04 公开声明](../../docs/architecture/target/metadata.md) · [05 场景](../../docs/architecture/target/scene.md) · [06 语言](../../docs/architecture/target/language.md) · [07、13 平台](../../docs/architecture/target/platforms.md) · [08 源资产](../../docs/architecture/target/assets.md) · [09 工程](../../docs/architecture/target/project.md) · [10 驻留](../../docs/architecture/target/delivery.md) · [11、12 开发会话](../../docs/architecture/target/devtools.md)

| 任务 | 需求 | 直接前置 | 责任角色 | 候选写入范围 | 状态 | 负责人 | 证据 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| TASK-010-01 | FR-010-01 | - | 公共契约 | engine/library/public/,engine/library/src/,tests/library/embed/,cmake/library/ | Done | lib26-lead | [本包证据](evidence/TASK-010-01.md) |
| TASK-010-02 | FR-010-02 | TASK-010-01 | 运行时 | engine/kernel/,engine/library/,engine/input/,tests/library/frame/ | Done | lib26-lead | [本包证据](evidence/TASK-010-02.md) |
| TASK-010-03 | FR-010-03 | TASK-010-01 | 模块系统 | engine/extension/,engine/bridges/registration/,tools/project_builder/nova_builder/modules/,tests/library/modules/ | Done | lib26-lead | [本包证据](evidence/TASK-010-03.md) |
| TASK-010-04 | FR-010-04 | TASK-010-03 | 类型系统 | engine/reflection/,tools/binding_generator/,tests/library/metadata/ | Done | lib26-lead | [本包证据](evidence/TASK-010-04.md) |
| TASK-010-05 | FR-010-05 | TASK-010-02,TASK-010-04 | 场景集成 | engine/scene/,engine/bridges/scene/,tests/library/world/ | Done | lib26-lead | [本包证据](evidence/TASK-010-05.md) |
| TASK-010-06 | FR-010-06 | TASK-010-02,TASK-010-04 | 语言运行时 | engine/scripting/,engine/modules/coreclr/,sdk/csharp/,tests/library/language/ | Done | lib26-lead | [本包证据](evidence/TASK-010-06.md) |
| TASK-010-07 | FR-010-07 | TASK-010-01 | 平台验证 | tests/library/managed/,probes/library_managed/ | Active | lib27-coord | [本包证据](evidence/TASK-010-07.md) |
| TASK-010-08 | FR-010-08 | TASK-010-01 | 资产工具 | tools/asset_baker/,tools/project_builder/nova_builder/assets/,tests/library/assets/ | Done | lib26-lead | [本包证据](evidence/TASK-010-08.md) |
| TASK-010-09 | FR-010-09 | TASK-010-04,TASK-010-08 | 工具链 | tools/project_builder/,tools/asset_baker/,templates/library/,tests/library/build/,tests/library/.gitignore | Done | lib26-lead | [本包证据](evidence/TASK-010-09.md) |
| TASK-010-10 | FR-010-10 | TASK-010-05,TASK-010-09 | 资源与显示 | engine/library/public/nova/frame.hpp,engine/library/src/runtime.cpp,engine/scene/library/,engine/asset/,engine/bridges/resources/,engine/rendering/,tests/library/resources/ | Done | lib26-lead | [本包证据](evidence/TASK-010-10.md) |
| TASK-010-11 | FR-010-11 | TASK-010-02,TASK-010-04 | 开发工具 | tools/qa_cli/,engine/ai_probe/,engine/diagnostics/,engine/bridges/dev_session/,shells/headless/,tests/library/session/ | Done | lib26-lead | [本包证据](evidence/TASK-010-11.md) |
| TASK-010-12 | FR-010-12 | TASK-010-10,TASK-010-11 | 渲染诊断 | engine/bridges/trace/,engine/bridges/dev_session/,engine/ai_probe/,engine/rendering/,engine/scene/library/,engine/asset/library/,engine/bridges/resources/,cmake/library/NovaRuntimeConfig.cmake.in,engine/extension/package/NovaModulesConfig.cmake.in,engine/reflection/package/NovaMetadataConfig.cmake.in,tools/qa_cli/,tools/project_builder/nova_builder/dev_watch.py,tests/library/trace/,tests/library/resources/run_isolated.py,tests/library/resources/graphics/build_web.py,tests/final-review/verify.py,tests/final-review/test_final_review.py | Done | lib27-coord | [本包证据](evidence/TASK-010-12.md) |
| TASK-010-13 | FR-010-13 | TASK-010-06,TASK-010-10,TASK-010-12 | 平台集成 | shells/windows_dx12/,shells/android/,shells/ios/,shells/web/,templates/library/,engine/modules/managed/,engine/modules/coreclr/,engine/scripting/,sdk/csharp/,tools/project_builder/,tests/library/platform/,ci/library/,tests/final-review/verify.py,tests/final-review/test_final_review.py | Active | lib27-coord | [本包证据](evidence/TASK-010-13.md) |
| TASK-010-14 | FR-010-14 | TASK-010-07,TASK-010-13 | 独立复核 | CMakeLists.txt,cmake/,engine/kernel/,engine/modules/dascript/,engine/runtime_2d/,engine/scripting/,engine/extension/,tools/binding_generator/,tools/project_builder/,templates/library/,templates/web/,templates/native/,shells/,ci/,tests/library/audit/,tests/final-review/,tests/runtime/,tests/dascript_aot/,tests/reload_dascript/,tests/web_host/,tests/export/,scripts/library/,scripts/test_ctest_discovery.py | Planned | - | - |

**并行与历史预约**　01 从 `cmake/library/` 独立配置，02 接入同一库，测试 Host 放在各自测试目录。根 CMake、共享注册、旧平台模板与正式交付入口另按[共用文件交接](../presentation-plan.md#写者交接)确认。历史目录上界与精确锁的区别见[领任务示例](contracts/dispatch.md)。07、13 的端内目录见[分端写集](work.md#分端写入范围)。09、13 的新模板在 `templates/library/`，不得修改 [TASK-005-10](../005-m4/tasks.md) 仍持有的模板目录。14 只能接手已经交回的路径，逐项盘点其他旧调用方，需触及原保留目录时由原负责人交接后更新范围。安装目标、共享 SDK、工程解析器和证据索引由集成负责人登记后串行维护。

若需超出范围，先按[协作规程](../../docs/engineering/COLLABORATION.md)更新本表、分组与预约。受限平台调查可以和语言接入并行。Windows 的首接方向已定，不能等桌面产品完成后才开始 Web 风险验证。

**R01 集成整改**　[影响与迁移](contracts/integration-r01.md)涵盖本表各包的补充回归。既往验收状态仅对应原批次。

**R02 游戏集成**　[范围与迁移](contracts/integration-r02.md)覆盖 World、托管、表现、构建及设备验证。

**R03 通用工程**　[影响与验收](contracts/integration-r03.md)覆盖单包工具链和运行链复验。
