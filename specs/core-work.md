# 核心引擎研发与派工台账

**2026-12-25 · 起始基线 `ad91a17` / 当前核验基线 `d7eb419` · 50 Done · 0 Blocked · 0 Planned（Round 1–21 全部完成；`CORE-01`–`CORE-50` 全部 50/50 经独立复核正式转 `Done`，全部 9/9 P0 闭环，全部 7/7 Wave 13 代码分支合入主线，脚本绑定动态审计 `P0=0 / P1=0 / LAYOUT_MISMATCH=0 / MISSING_API=0`；汇总见 [同版工程复核](../reports/core/CORE-FINAL-AUDIT.md)）。** 本页接续 [Wave 11 交接](../docs/HANDOFF.md) 和 [运行链整改](maturity-work.md)。后续状态以各行登记为准。先把离线二维引擎的功能、基础设施和跨模块正确性做好，保留必要的性能、设备和异常验证。独立游戏、盲测、商业签名与渠道准备留给后续阶段，原验收责任和发布门禁不变。

[按编号查验收](../docs/engineering/CORE_ACCEPTANCE.md) · [原 C 组任务](009-industrial/work.md) · [候选范围](coverage.md) · [协作规程](../docs/engineering/COLLABORATION.md) · [测试指南](../docs/engineering/TESTING.md) · [完成标准](../docs/engineering/DEFINITION_OF_DONE.md)

## 从这里接手

**先确认源码版本。** 本批按共享工作区 `ad91a17` 编写。发布台账时远端主线基线为 `67e1e34`，本次仅同步文档。跨机器接手先运行 `git log -1 ad91a17` 并核对所需功能和用例是否已包含在当前分支。若版本较早，先做不依赖后续代码的任务，涉及 Wave 1–12 增量的部分等源码同步后复验。验收矩阵中以代码格式标出的新增测试路径按上述共享基线定位，不能因旧版本缺文件就认定功能缺失。

1. **先核对当前版本。** 从仓库根目录读 [README](../README.md) 和 [交接](../docs/HANDOFF.md)，按 [AGENTS](../AGENTS.md) 核对原则、需求、架构、原 C 组及对应模块。运行下列命令，查看目标文件差异和未跟踪文件。新提交先按同一反例复验，已修且有覆盖就交复核证据，无需重复实现。
2. **按依赖派工。** 表中前置为 CORE 两位尾号，逗号分隔表示全部需要，横线表示本批无前置。上游需交付可复测的契约、修订和结果。表中首列链接指向同号用例。源码列与用例中的测试入口只供定位，写入前逐文件核对 [覆盖表](coverage.md)、[渲染台账](rendering-work.md)、[表现台账](presentation-work.md) 和实际预约。目录不能整包占用。
3. **集成负责人单写本表。** 按 [协作规程](../docs/engineering/COLLABORATION.md) 先认领本页，再在该行登记负责人、完整基线或可追溯的登记号、精确写集及独占资源、前置结果。执行者使用自己的稳定标识，取得源码与测试写权后才开工。新测试、生成器、公共头、构建清单及设备也要列出。证据、构建和缓存按任务分开，原始输出存仓外。执行者交回结果，由集成负责人统一更新链接及状态。
4. **按证据推进。** Planned → Ready → Active → Review → Done。Ready 已核依赖和环境，Active 已成功登记。Blocked 写明冲突持有人、缺口和恢复条件。Review 和 Blocked 仍占用已领路径，显式交接或释放后再接管。独立复核通过才可登记 Done。旧看板不自动统计本批，原 C 组历史状态保持不动。

```powershell
git rev-parse --show-toplevel
git rev-parse HEAD
git status --short --untracked-files=all -- .
python -B scripts/agent_claims.py list --legacy
python -B scripts/board.py
```

例如，CORE-02 的输入匹配子项可从下列精确路径开始。先由集成负责人核定清单。没有现成标识时执行一次 `python -B scripts/agent_claims.py new-id`，把结果赋给 `$owner`，后续复用。若需扩大范围，先单独登记新增文件。

```powershell
git diff HEAD -- engine/input/input_router.cpp engine/input/tests/test_input.cpp
python -B scripts/agent_claims.py check --path engine/input/input_router.cpp --path engine/input/tests/test_input.cpp
python -B scripts/agent_claims.py claim CORE-02-input --owner $owner --path engine/input/input_router.cpp --path engine/input/tests/test_input.cpp --note "C14-01 chord order and consumption"
```

## 首轮调度

| 优先级 | 可并行开始的部分 | 等待明确交接的部分 |
| --- | --- | --- |
| P0 | 01 构建器配置、02 输入匹配、03 资源限制、05 实体身份、07 内核回滚、10 只读追踪 | 04 接 03，06 接 05。01 的双桥改动与 05、06 排队，07 先验证内核再接运行时 |
| P1 | 08 先用现有 Spine 集成用例复现，11、12、15、19 可分开审查基础设施 | 09 接 07 的提交边界。17 先定具体句柄文件，避开 11、12 的写集 |
| 空闲并行 | 31 设备、33 合批、34 着色器、39 绘制、41 字形可独立准备输入 | 39 与 08 共享表现命令文件，先后交接。所有设备、端口和构建目录按实际分配隔离 |

**共享文件顺序**　同一文件只设一位写者。下列顺序仅用于冲突调度，独立的实现和反例可提前做。若交给同一集成人合入，各包交付契约差异和各自测试，不同时改公共文件。

- 脚本接口、daScript 桥和 Web NanoAOT 模板依次由 05 → 06 → 01 → 07 → 09 → 08 → 27 → 28 合入实际涉及部分。包括 `script_world_api.hpp`、`runtime_script_world.cpp`、`script_bridge_das.cpp` 及 `runtime2d_nano_aot_*`。同一用例文件也遵守交接顺序。
- `runtime_project_textures.cpp` 按 03 → 04 → 35，底层资产管理器按 03 → 04 → 29。热换结果由 49 复用。
- `runtime_app.hpp`、`runtime_app.cpp`、`runtime_app_internal.hpp`、共享 CMake 和 `test_wave_integration.cpp` 由集成负责人逐次指定写者。模拟、表现、UI 汇合时用 25、40、50 的用例复测。
- 公共 API、ABI、依赖或预算变化先写影响、所有权、错误及消费者迁移方案，重大变更走 [RFC](../docs/rfc/README.md) 和 ADR。按 [ADR-0030](../docs/adr/0030-pre-release-iteration.md) 同代整套重建，不自行放宽上限。自有 C++ 按 [CPP_STYLE §7](../docs/engineering/CPP_STYLE.md) 和 [ADR-0012](../docs/adr/0012-stl-boundary.md) 复核。

## 追溯与登记

CORE 是本批子项编号。原编号列给出主责，跨领域改动仍须与相应 C 组交接。按 [工业化规格](009-industrial/spec.md) 和 [原任务](009-industrial/tasks.md) 沿用同尾号的 FR、TEST、TASK。C01–C23（17 空缺）对应 009-08，C24 对应 009-09，C25 对应 009-10，C26 对应 009-11。PRD 列省去 `PRD-0` 前缀。08、37、38、40、50 另核 [P00–P25 与 V00–V17](../docs/engineering/PRESENTATION_ACCEPTANCE.md)，涉及设备恢复和渲染的行同时核 [渲染验收](../docs/engineering/RENDERING_ACCEPTANCE.md)。

每行末列按“负责人 / 登记号与基线 / 证据链接与复核人”更新。登记号须可查到逐文件写集和资源，跨机器交接另附清单。无负责人时保持空缺，不把起始基线冒作新任务的实际基线。

## 1 优先修正与接入

| 子项与用例 | 主责原编号 | PRD | 前置 | 源码定位（仓库相对路径） | 状态 | 负责人 / 登记 / 证据 |
| --- | --- | --- | --- | --- | --- | --- |
| [CORE-01](../docs/engineering/CORE_ACCEPTANCE.md#core-01) 输入配置贯通 | C25-01 | 01,04 | — | `tools/project_builder/nova_builder/action_map.py` `engine/runtime_2d/input_system_2d.cpp` | Done | `7ec40b9c` / `R19-CORE01-E2E@09c7af2`（`4ffbc2d`+`878492b` 贯通摇杆校准/配置档/64 位连招至 Runtime2D 与 Web/Native 模板并修 `SetLastError*` 前向声明，8/8 模板+9 阶段 Web Shipping NanoAOT+308/308 全过） / [CORE-01](../reports/core/CORE-01.md)（`rev-r19-a` 复核） |
| [CORE-02](../docs/engineering/CORE_ACCEPTANCE.md#core-02) 组合键与消费顺序 | C14-01 | 03,06 | — | `engine/input/input_router.cpp` | Done | `7ec40b9c` / `R18-CORE02-INPUT@6275853`（`913e7c6` 全部 5 场景+时间戳+`consumeOnTrigger`+回滚+失焦修复，`1,838`+`139,158`x3+`12,940` 全过） / [CORE-02](../reports/core/CORE-02.md)（`rev-r18-a` 复核） |
| [CORE-03](../docs/engineering/CORE_ACCEPTANCE.md#core-03) 纹理限制与预算 | C12-01 | 02,04 | — | `engine/asset/asset_manager.cpp` `engine/runtime_2d/runtime_project_textures.cpp` | Done | `7ec40b9c` / `R19-CORE03-35-R2D@09c7af2`（`de516fd`+`c1567e7` 对齐构建器/Asset/Runtime2D 2048² 16 MiB+NRG1 预算与默认 4 MiB 环分带上传，RHI+双真机 GPU 12/12+308/308 全过） / [CORE-03](../reports/core/CORE-03.md)（`rev-r19-a` 复核） |
| [CORE-04](../docs/engineering/CORE_ACCEPTANCE.md#core-04) 资源公开接口与热换 | C12-01 | 02,04 | 03 | `engine/runtime_2d/runtime_project_textures.cpp` `engine/asset/` | Done | `7ec40b9c` / `R19-CORE04-PUBHDR@09c7af2`（`b9350ac` 正式公开 `runtime_asset_api.hpp` 12 API+`nova_asset` PUBLIC+`DecodeNrg1View`，215/215 公共头+外部消费+Shipping+`asset_stress` 全过） / [CORE-04](../reports/core/CORE-04.md)（`rev-r19-a` 复核） |
| [CORE-05](../docs/engineering/CORE_ACCEPTANCE.md#core-05) 脚本实体完整身份 | C20-01 | 01,06 | — | `engine/runtime_2d/script_bridge_das.cpp` `templates/web/runtime2d_nano_aot_module.das` | Done | `7ec40b9c` / `R18-CORE05-UUID@6275853`（`42fc2c3` 双端 128-bit UUID 零截断与同低 64 位无碰撞对等通过，LIVE Chrome AOT+`verify_world_bridge` 全过） / [CORE-05](../reports/core/CORE-05.md)（`rev-r18-a` 复核） |
| [CORE-06](../docs/engineering/CORE_ACCEPTANCE.md#core-06) 空间查询对等 | C06-01 | 01,06 | 05 | `engine/scene/world/world.cpp` `engine/runtime_2d/runtime_script_world.cpp` `templates/web/runtime2d_nano_aot_host.cpp.tmpl` | Done | `7ec40b9c` / `R19-CORE06-22-SPAT@09c7af2`（`3246a75`+`ee53211` 修复全部 6 处空间对等分歧、零 ULP 顶向下矩阵与 `active`/`layerMask`/精准 AABB，Scene 43/43+stress+LIVE Chrome AOT 全过） / [CORE-06](../reports/core/CORE-06.md)（`rev-r19-a` 复核） |
| [CORE-07](../docs/engineering/CORE_ACCEPTANCE.md#core-07) 时间控制回滚 | C04-01 | 02,06 | — | `engine/kernel/core/kernel.cpp` `engine/runtime_2d/runtime_script_world.cpp` | Done | `7ec40b9c` / `R18-CORE07-30-KERN`+`R18-W13-RT-FEEL@6275853`（`be0f9b9`+`7be5d56` 合入 Wave 13 `rt-telemetry-feel` 并修复 Kernel+Runtime2D `TimeScale`/`Hitstop` 原子回滚，3,845+13,035 项全过） / [CORE-07](../reports/core/CORE-07.md)（`rev-r18-a` 复核） |
| [CORE-08](../docs/engineering/CORE_ACCEPTANCE.md#core-08) Spine 正式入口 | C22-03 | 03,05 | — | `engine/runtime_2d/presentation/spine/runtime_spine.cpp` `engine/runtime_2d/runtime_presentation_commands.cpp` | Done | `7ec40b9c` / `R19-CORE08-28-SCR@09c7af2`（`ee53211`+`878492b`+`cc5522d` 贯通 20 项双桥 Spine 正式入口、事件→VFX 观察者与 `>UINT32_MAX` 预检，官方 Spine 4.2+`verify_world_bridge` 222/222 全过） / [CORE-08](../reports/core/CORE-08.md)（`rev-r19-a` 复核） |
| [CORE-09](../docs/engineering/CORE_ACCEPTANCE.md#core-09) 平台事件与震动 | C05-01 | 03,06 | 07 | `engine/platform/core/` `engine/runtime_2d/runtime_app.cpp` `shells/windows_dx12/` `templates/web/runtime2d_host.js.tmpl` | Done | `7ec40b9c` / `R19-CORE09-HAPTICS@09c7af2`（`878492b` 闭环震动回滚/提交/失焦静音/B5 表面同步与 Web 代次桥接，Win32 5/5+PAL 8,185x3+Web Host 全过；诚实标注软件记录槽/无物理手柄） / [CORE-09](../reports/core/CORE-09.md)（`rev-r19-a` 复核） |
| [CORE-10](../docs/engineering/CORE_ACCEPTANCE.md#core-10) Wave 1–12 调用链核对 | C26-01 | 06,07 | — | 只读 | Done | `7ec40b9c` / `CORE-10@bc8b5af`（`3cfc369`） / [CORE-10](../reports/core/CORE-10.md)（`rev-core-p0` 复核） |

## 2 基础设施

| 子项与用例 | 主责原编号 | PRD | 前置 | 源码定位（仓库相对路径） | 状态 | 负责人 / 登记 / 证据 |
| --- | --- | --- | --- | --- | --- | --- |
| [CORE-11](../docs/engineering/CORE_ACCEPTANCE.md#core-11) 容器、文本与数学边界 | C01-01 | 04,06 | — | `engine/foundation/sequence/` `engine/foundation/text/` `engine/foundation/math/` | Done | `7ec40b9c` / `CORE-11@bc8b5af`（`2413196` 修 `array.hpp`） / [CORE-11](../reports/core/CORE-11.md)（`rev-core-infra` 复核） |
| [CORE-12](../docs/engineering/CORE_ACCEPTANCE.md#core-12) 分配失败注入 | C02-01 | 04,06 | — | `engine/foundation/memory/` | Done | `7ec40b9c` / `CORE-12@bc8b5af`（`153b072` 修 `lease.hpp`） / [CORE-12](../reports/core/CORE-12.md)（`rev-core-infra` 复核） |
| [CORE-13](../docs/engineering/CORE_ACCEPTANCE.md#core-13) 分域记账与峰值 | C02-01 | 04,06 | 12 | `engine/foundation/accounting/` | Done | `7ec40b9c` / `R5-CORE13@670cb16`（`7b86bbe` 修 `memory_residency.hpp` D-01..D-04，0/20k 撕裂通过） / [CORE-13](../reports/core/CORE-13.md)（`rev-r5-a` 复核） |
| [CORE-14](../docs/engineering/CORE_ACCEPTANCE.md#core-14) 帧临时内存 | C02-01 | 04,06 | 12 | `engine/foundation/memory/` | Done | `7ec40b9c` / `CORE-14@f82b667`（`03c5f5e` 修 `lease.hpp` 2 处 ABA 缺陷） / [CORE-14](../reports/core/CORE-14.md)（`rev-r2-core` 复核） |
| [CORE-15](../docs/engineering/CORE_ACCEPTANCE.md#core-15) 任务取消与排空 | C03-01 | 04,06 | — | `engine/kernel/jobs/` | Done | `7ec40b9c` / `R18-CORE15-16-JOBS@6275853`（`3d7fb02` 修复 `ClearAll` 排空与取消链路，60 矩阵+12 并发+`check04` 全过） / [CORE-15](../reports/core/CORE-15.md)（`rev-r18-b` 复核） |
| [CORE-16](../docs/engineering/CORE_ACCEPTANCE.md#core-16) 多线程确定性归并 | C03-01 | 01,06 | 15 | `engine/kernel/jobs/` | Done | `7ec40b9c` / `R18-CORE15-16-JOBS@6275853`（`3d7fb02` 修复 F1 规范首错归并，0/1/2/4/8 线程与 WASM 逐位一致） / [CORE-16](../reports/core/CORE-16.md)（`rev-r18-b` 复核） |
| [CORE-17](../docs/engineering/CORE_ACCEPTANCE.md#core-17) 句柄与代次 | C01-01 | 04,06 | — | `engine/foundation/` `engine/scene/world/` | Done | `7ec40b9c` / `CORE-17@bc8b5af`（`89a3e11` 零缺陷复验） / [CORE-17](../reports/core/CORE-17.md)（`rev-core-infra` 复核） |
| [CORE-18](../docs/engineering/CORE_ACCEPTANCE.md#core-18) 初始化与重复重启 | C22-05 | 02,04 | 12,15 | `engine/runtime_2d/runtime_app.cpp` | Done | `7ec40b9c` / `CORE-18@f82b667`（`2b45247` 777 OOM+25 轮重启+434k 项零泄漏通过） / [CORE-18](../reports/core/CORE-18.md)（`rev-r2-core` 复核） |
| [CORE-19](../docs/engineering/CORE_ACCEPTANCE.md#core-19) 公共头与依赖隔离 | C26-01 | 04,06 | — | `ci/` | Done | `7ec40b9c` / `CORE-19@bc8b5af`（`158904d` 214 头+9 负例） / [CORE-19](../reports/core/CORE-19.md)（`rev-core-infra` 复核） |
| [CORE-20](../docs/engineering/CORE_ACCEPTANCE.md#core-20) 稳定帧分配 | C02-01 | 04,06 | 13,14,16 | `engine/foundation/accounting/` `engine/diagnostics/` | Done | `7ec40b9c` / `R19-CORE20-MEM@09c7af2`（`e32bde1` 修复 `bud02` Chrome 159.0.8154.113+stdlib PNG+诊断加固，真机 Chrome BUD-02 185/185+`diagnostics` 7 头 0 泄漏+`harden_diag`+`memory_domains` 4,272 全过） / [CORE-20](../reports/core/CORE-20.md)（`rev-r19-b` 复核） |

## 3 场景与运行时

| 子项与用例 | 主责原编号 | PRD | 前置 | 源码定位（仓库相对路径） | 状态 | 负责人 / 登记 / 证据 |
| --- | --- | --- | --- | --- | --- | --- |
| [CORE-21](../docs/engineering/CORE_ACCEPTANCE.md#core-21) 实体与层级变换 | C06-01 | 01,06 | 17 | `engine/scene/hierarchy/` | Done | `7ec40b9c` / `CORE-21@f82b667`（`b915f2f` 修 `hierarchy.cpp` keepWorld 溢出） / [CORE-21](../reports/core/CORE-21.md)（`rev-r2-scene` 复核） |
| [CORE-22](../docs/engineering/CORE_ACCEPTANCE.md#core-22) 空间索引与批量查询 | C06-01 | 01,06 | 06,21 | `engine/scene/world/` | Done | `7ec40b9c` / `R19-CORE06-22-SPAT@09c7af2`（`3246a75` 修复 `DEFECT-CORE22-01` 溢出与零分配空间网格 5.8x–370x 加速，Scene 43/43+`scene_stress` 3 档 1,000 步全过） / [CORE-22](../reports/core/CORE-22.md)（`rev-r19-a` 复核） |
| [CORE-23](../docs/engineering/CORE_ACCEPTANCE.md#core-23) Prefab 与组件生命周期 | C06-01 | 02,04 | 17 | `engine/scene/prefab/` `engine/scene/components/` | Done | `7ec40b9c` / `CORE-23@f82b667`（`a081241` 修 `prefab.cpp` D1–D5） / [CORE-23](../reports/core/CORE-23.md)（`rev-r2-scene` 复核） |
| [CORE-24](../docs/engineering/CORE_ACCEPTANCE.md#core-24) 多世界切换 | C06-01 | 02,06 | 15,17 | `engine/scene/world/` | Done | `7ec40b9c` / `CORE-24@f82b667`（`0e5140f` 43.9k+328 项零泄漏通过） / [CORE-24](../reports/core/CORE-24.md)（`rev-r2-scene` 复核） |
| [CORE-25](../docs/engineering/CORE_ACCEPTANCE.md#core-25) 跨模块固定步事务 | C22-02 | 02,03,06 | 02,04,07,24 | `engine/runtime_2d/runtime_app_sim.cpp` `engine/runtime_2d/runtime_ui_transaction.cpp` | Done | `7ec40b9c` / `R19-CORE25-TX@09c7af2`（`5667d3d` 闭环全部 6/6 段跨模块固定步回滚与 0/2 线程复测，`runtime_2d` 36/36+`wave_integration` 13,060+`soak_2d_lifecycle` 478,609 全过） / [CORE-25](../reports/core/CORE-25.md)（`rev-r19-b` 复核） |
| [CORE-26](../docs/engineering/CORE_ACCEPTANCE.md#core-26) 脚本热换与迁移 | C21-01 | 02,04 | 04,18 | `engine/scripting/` `engine/reflection/` | Done | `7ec40b9c` / `CORE-26@f82b667`（`66982a3` 补强 Phase 0b 矩阵 4,308 项通过） / [CORE-26](../reports/core/CORE-26.md)（`rev-r2-scene` 复核） |
| [CORE-27](../docs/engineering/CORE_ACCEPTANCE.md#core-27) 绑定覆盖与类型 | C19-01 | 01,04 | 01,05,08,09 | `engine/reflection/` `engine/runtime_2d/script_world_api.hpp` | Done | `7ec40b9c` / `R19-CORE27-BIND`+`R20-CORE27-*`+`R21-CORE27-AUDIT-SYNC@306b65d`（`255fee8`+`0f861e0`+`006bbb4`+`5f925c7`+`d7eb419` 闭环 90 方法 `ok=81/defect=0/missing=0`、282/282 双桥、61/61 常量含 29 `SCRIPT_ERR_*`、64 位输入/f64 `dt`/`NovaErrorCode`/`EntityUuid`/`Optional<T>`，`P0=0 P1=0`+WIRE-07 376/ASan/UBSan 全过） / [CORE-27](../reports/core/CORE-27.md)（`rev-r20-code`+`rev-r21-audit` 复核） |
| [CORE-28](../docs/engineering/CORE_ACCEPTANCE.md#core-28) 解释执行与 AOT 差分 | C20-01 | 01,06 | 06,25,26,27 | `engine/runtime_2d/script_bridge_das.cpp` `templates/web/runtime2d_nano_aot_module.das` | Done | `7ec40b9c` / `R19-CORE08-28-SCR@09c7af2`（`ee53211` 闭环 U1–U4+1024 槽容量+222/222 双桥对等，真双 VM 差分+`reload_dascript`+LIVE Chrome `dascript_aot` 0 像素差全过） / [CORE-28](../reports/core/CORE-28.md)（`rev-r19-a` 复核） |
| [CORE-29](../docs/engineering/CORE_ACCEPTANCE.md#core-29) 异步资源取消 | C12-01 | 02,04 | 04,15,24 | `engine/asset/` `engine/platform/core/` | Done | `7ec40b9c` / `CORE-29@b5680c0`（`f36babf` 读前/读中/回调前取消+200 轮槽复用零缺陷） / [CORE-29](../reports/core/CORE-29.md)（`rev-r3-sim` 复核） |
| [CORE-30](../docs/engineering/CORE_ACCEPTANCE.md#core-30) 时间域与回放 | C04-01 | 01,06 | 07,25 | `engine/kernel/core/` `engine/runtime_2d/presentation/time/` | Done | `7ec40b9c` / `R19-CORE30-36-39@09c7af2`（`07f1d68`+`be0f9b9` 闭环 K-D1 与 K-D5 视觉/UI 时间域解耦及恢复基线重置，8/8 `test_tween_painter_w10`+`gameplay_w10` 全过） / [CORE-30](../reports/core/CORE-30.md)（`rev-r19-b` 复核） |

## 4 图形与表现

| 子项与用例 | 主责原编号 | PRD | 前置 | 源码定位（仓库相对路径） | 状态 | 负责人 / 登记 / 证据 |
| --- | --- | --- | --- | --- | --- | --- |
| [CORE-31](../docs/engineering/CORE_ACCEPTANCE.md#core-31) 设备与资源代次 | C07-01 | 05,06 | — | `engine/rendering/rhi/` | Done | `7ec40b9c` / `CORE-31@bc8b5af`（`e102e64` Null+双端通过；真 GPU 待验） / [CORE-31](../reports/core/CORE-31.md)（`rev-core-gfx` 复核） |
| [CORE-32](../docs/engineering/CORE_ACCEPTANCE.md#core-32) RenderGraph 部分提交 | C09-01 | 05,06 | 31 | `engine/rendering/core/` | Done | `7ec40b9c` / `CORE-32@f82b667`（`c7c1c03` Null+Chrome WebGL2 0 像素差通过） / [CORE-32](../reports/core/CORE-32.md)（`rev-r2-gfxui` 复核） |
| [CORE-33](../docs/engineering/CORE_ACCEPTANCE.md#core-33) 二维排序与合批 | C10-01 | 05,06 | — | `engine/rendering/renderer_2d/` | Done | `7ec40b9c` / `CORE-33@bc8b5af`（`ef2cdc2` Null+Chrome WebGL2 通过） / [CORE-33](../reports/core/CORE-33.md)（`rev-core-gfx` 复核） |
| [CORE-34](../docs/engineering/CORE_ACCEPTANCE.md#core-34) Shader 与管线缓存 | C08-01 | 04,05 | — | `engine/rendering/shader/` | Done | `7ec40b9c` / `CORE-34@bc8b5af`（`22f2ee1` D3D12+WebGL2+WASM32 通过；P2 G-01/02 留档） / [CORE-34](../reports/core/CORE-34.md)（`rev-core-gfx` 复核） |
| [CORE-35](../docs/engineering/CORE_ACCEPTANCE.md#core-35) 纹理上传与替换 | C12-01 | 02,05 | 03,04,31 | `engine/runtime_2d/runtime_project_textures.cpp` `engine/rendering/rhi/` | Done | `7ec40b9c` / `R19-CORE03-35-R2D@09c7af2`（`de516fd` 修复 `DEF-35-01/02/03` 失败重试不涨版+租约延迟回收+0 隐式 `WaitIdle`，双真机 GPU 12/12+`catalog_texture_transaction` 全过） / [CORE-35](../reports/core/CORE-35.md)（`rev-r19-a` 复核） |
| [CORE-36](../docs/engineering/CORE_ACCEPTANCE.md#core-36) 离屏目标与多视口 | C11-01 | 03,05 | 32 | `engine/camera/` `engine/runtime_2d/presentation/targets/` | Done | `7ec40b9c` / `R19-CORE30-36-39@09c7af2`（`07f1d68`+`c1567e7` 解阻并完成 P13 509+Camera2D 8,172+31,295x3+LIVE Chrome WebGL2 `td030` 4 腿全过，0 泄漏） / [CORE-36](../reports/core/CORE-36.md)（`rev-r19-b` 复核） |
| [CORE-37](../docs/engineering/CORE_ACCEPTANCE.md#core-37) Spine 姿态与事件 | C22-04 | 03,05 | 08 | `engine/bridges/spine_2d/` `engine/runtime_2d/presentation/spine/` | Done | `7ec40b9c` / `R18-CORE37-SPINE@6275853`（`cc5522d` 修复 D1–D3、JSON 空指针与 `>64` 事件溢出，官方 Spine 4.2 + P03/P16/P20 318 项全过） / [CORE-37](../reports/core/CORE-37.md)（`rev-r18-b` 复核） |
| [CORE-38](../docs/engineering/CORE_ACCEPTANCE.md#core-38) 粒子、拖尾与组合效果 | C18-01 | 03,05 | 08 | `engine/vfx/` `engine/runtime_2d/presentation/vfx/` `engine/runtime_2d/runtime_vfx_transaction.cpp` | Done | `7ec40b9c` / `R18-CORE38-VFX@6275853`（`bb49c4e` 修复 D1 去重/D2 代次防护及 CPU/System 边界，7 套件+真机 D3D12/WebGL2 `vfx_e2e_gpu` 全过） / [CORE-38](../reports/core/CORE-38.md)（`rev-r18-b` 复核） |
| [CORE-39](../docs/engineering/CORE_ACCEPTANCE.md#core-39) 动态绘制与几何缓存 | C10-01 | 05 | — | `engine/runtime_2d/runtime_presentation_commands.cpp` | Done | `7ec40b9c` / `R19-CORE30-36-39@09c7af2`（`07f1d68` 落地 `Painter2D` 64 KiB 复用区+`GeometryCache2D` 接入 Runtime2D，`total_allocs=0` 零稳态分配+`cache_hits_delta=40`+双端纯头全过） / [CORE-39](../reports/core/CORE-39.md)（`rev-r19-b` 复核） |
| [CORE-40](../docs/engineering/CORE_ACCEPTANCE.md#core-40) 组合帧与恢复 | C22-04 | 03,05 | 32,33,34,35,36,37,38,39 | `engine/runtime_2d/runtime_app_render.cpp` | Done | `7ec40b9c` / `R19-CORE40-50-E2E@09c7af2`（`5cc5a89` 6 处尾故障零双步+18 轮重绑零增长+LIVE Slang `7/7`+官方 Spine 4.2+真机 RTX 3060 Ti D3D12/Chrome WebGL2 12/12 与 VFX 5/5 全过） / [CORE-40](../reports/core/CORE-40.md)（`rev-r19-b` 复核） |

## 5 UI 与文字

| 子项与用例 | 主责原编号 | PRD | 前置 | 源码定位（仓库相对路径） | 状态 | 负责人 / 登记 / 证据 |
| --- | --- | --- | --- | --- | --- | --- |
| [CORE-41](../docs/engineering/CORE_ACCEPTANCE.md#core-41) 字形缓存与回退 | C13-01 | 03,05 | — | `engine/ui/glyph_atlas.cpp` `engine/ui/rmlui_font_bridge.cpp` | Done | `7ec40b9c` / `R18-CORE41-GLYPH@6275853`（`8fdbc67` 修复 G-01 紧张色图预算回滚与字体恢复，WASM 18/18+真机 Chrome `data03`+`win32_glyph`+`font_runs` 5/5 全过） / [CORE-41](../reports/core/CORE-41.md)（`rev-r18-c` 复核） |
| [CORE-42](../docs/engineering/CORE_ACCEPTANCE.md#core-42) Unicode 排版 | C13-01 | 03 | 41 | `engine/localization/complex_text.cpp` | Done | `7ec40b9c` / `R19-CORE42-43-UI@09c7af2`（`00d60e5`+`450584d` 将 UAX #29/#14 完整接入 UI/Win32/WebCanvas 字体桥，UI 18/18+Unicode 24,311+`font_runs` 5/5+真机 Chrome 全过；保持 `certified=false`） / [CORE-42](../reports/core/CORE-42.md)（`rev-r19-c` 复核） |
| [CORE-43](../docs/engineering/CORE_ACCEPTANCE.md#core-43) 双向文本与整形 | C13-01 | 03 | 42 | `engine/localization/` | Done | `7ec40b9c` / `R19-CORE42-43-UI@09c7af2`（`00d60e5`+`450584d` 将 UAX #9 隔离/重排与自动段向接入 `PlanRun`/`QueryParagraphLayout`/DirectWrite/WebCanvas，`loc_bidi` 64/64+10,105x3+真机 Chrome 全过；保持 `certifiedShaping=false`） / [CORE-43](../reports/core/CORE-43.md)（`rev-r19-c` 复核） |
| [CORE-44](../docs/engineering/CORE_ACCEPTANCE.md#core-44) 输入法与编辑 | C15-01 | 03 | 42 | `engine/ui/` `engine/runtime_2d/runtime_app_input.cpp` | Done | `7ec40b9c` / `R18-CORE44-46-INP@6275853`（`f1e37c0` 修复 D-01..D-04 合成中断/StaleLease/编辑拦截/256B textarea，Win32 IMM32+WASM+157/54 对抗探针全过） / [CORE-44](../reports/core/CORE-44.md)（`rev-r18-c` 复核） |
| [CORE-45](../docs/engineering/CORE_ACCEPTANCE.md#core-45) 布局与屏幕适配 | C15-01 | 03,05 | 09,41 | `engine/ui/` `engine/runtime_2d/runtime_ui_transaction.cpp` | Done | `7ec40b9c` / `CORE-45@b5680c0`（`fede31c` 3,382+352 项旋转/DPI/安全区/回滚零泄漏通过；2 项 P2 留档） / [CORE-45](../reports/core/CORE-45.md)（`rev-r3-ui` 复核） |
| [CORE-46](../docs/engineering/CORE_ACCEPTANCE.md#core-46) 焦点与事件分派 | C16-01 | 03 | 02,09 | `engine/ui/window_stack/` `engine/runtime_2d/runtime_app_input.cpp` | Done | `7ec40b9c` / `R19-CORE46-47-INP@09c7af2`（`56dcd2c`+`878492b` 闭环 `UiWindowStack` 手柄导航/模态切换/防误触确认/取消去抖与 `FeedGamepad*`，3 档 25/25 6,863 项+161 项端到端探针全过） / [CORE-46](../reports/core/CORE-46.md)（`rev-r19-c` 复核） |
| [CORE-47](../docs/engineering/CORE_ACCEPTANCE.md#core-47) 虚拟列表与滚动 | C15-01 | 03 | 45 | `engine/ui/` | Done | `7ec40b9c` / `R19-CORE46-47-INP@09c7af2`（`56dcd2c`+`35cf5e1` 闭环 `FeedWheel`→`ProcessPointerWheel` 嵌套滚动/模态拦截与虚拟列表池，25/25 6,863 项+`runtime_ui_components` 全过） / [CORE-47](../reports/core/CORE-47.md)（`rev-r19-c` 复核） |
| [CORE-48](../docs/engineering/CORE_ACCEPTANCE.md#core-48) 跨窗口生命周期 | C16-01 | 03,06 | 45,46 | `engine/ui/window_stack/` `engine/runtime_2d/runtime_ui_transaction.cpp` | Done | `7ec40b9c` / `R18-W13-WSTACK@6275853`（`c421795` 合入 Wave 13 `wstack-scene-policy` 并修复 `<nova-view>` 模态穿透 G-01，3 档 25/25 6,735 项+P20 10/10 全过） / [CORE-48](../reports/core/CORE-48.md)（`rev-r18-c` 复核） |
| [CORE-49](../docs/engineering/CORE_ACCEPTANCE.md#core-49) UI 热换与恢复 | C15-01 | 02,03 | 04,48 | `engine/runtime_2d/runtime_app_ui_assets.cpp` `engine/ui/` | Done | `7ec40b9c` / `R19-CORE49-JOINT@09c7af2`（`cfe4eb2`+`35cf5e1` 闭环活动主题原地 `ReplaceTheme`+字体+图集联合原子热换与 G-01a..G-04，LIVE Chrome `data03`+`harden_ui_layout` 3,382 全过） / [CORE-49](../reports/core/CORE-49.md)（`rev-r19-c` 复核） |
| [CORE-50](../docs/engineering/CORE_ACCEPTANCE.md#core-50) UI 与表现综合回归 | C22-03 | 03,05,06 | 30,40,43,44,47,49 | `engine/runtime_2d/runtime_app_render.cpp` `engine/runtime_2d/runtime_ui_transaction.cpp` | Done | `7ec40b9c` / `R19-CORE40-50-E2E@09c7af2`（`5cc5a89` 修复 `DEFECT-CORE50-01` `RenderPipeline::m_committedVersions` 跨重绑 `+0 B` 增长，24/18/12 轮重绑+官方 Spine 4.2+真机双 GPU 全过） / [CORE-50](../reports/core/CORE-50.md)（`rev-r19-b` 复核） |

## 6 同版工程复核

由 C26-01 冻结清单，C26-02 组织独立回读。按[验收矩阵末节](../docs/engineering/CORE_ACCEPTANCE.md#同版工程复核)核对全部 50 行，分列已验证、失败、未测、阻塞和经复核的 N/A。没有额外 CORE 编号。CORE-10 的早期审查可先交，最终复核引用更新后的证据，不把只读审查计成修复。本轮 50/50 汇总与阻塞解除清单见 [CORE-FINAL-AUDIT](../reports/core/CORE-FINAL-AUDIT.md)。

**交接消息模板**

```text
CORE-xx / 原 C 组 / PRD / 负责人 / 复核人
HEAD 与本地差异 / 预约号 / 逐文件写集和独占资源 / 上游版本
最小输入与预期 / 修前结果 / 修后结果 / 失败后的下一次有效操作
正式入口和消费者 / 受影响模板、宿主与测试 / 实际命令、环境和证据链接
未覆盖条件 / 阻塞与恢复步骤 / 交给谁、哪些文件仍被占用
```
