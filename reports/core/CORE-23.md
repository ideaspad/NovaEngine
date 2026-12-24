# CORE-23 任务证据记录：Prefab 与组件生命周期（Prefab & Component Lifecycle）

依据 [核心研发验收矩阵 CORE-23](../../docs/engineering/CORE_ACCEPTANCE.md#core-23)、[任务证据模板](../../docs/templates/EVIDENCE.md)、[研发交付与验收标准](../../docs/engineering/DEFINITION_OF_DONE.md) 与 [验证指南](../../docs/engineering/TESTING.md) 记录本次同版实跑、缺陷修复与复测证据。本轮在独占认领范围 `engine/scene/prefab/` 内定位并修复了 5 项边界/事务/诊断缺陷（`D1`–`D5`，严格零 STL，遵守 [ADR-0012](../../docs/adr/0012-stl-boundary.md)），修复前后均保留可复现探针与 4 目标实测记录。

## 任务与预登记

| 项目 | 记录内容 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) 领域 `06 Scene`；主责 `CORE-23` / 原主责 [C06-01](../../specs/009-industrial/work.md)；前置 `CORE-17`（[CORE-17](CORE-17.md)）；需求 `PRD-002`、`PRD-004`；核心规格 `PREFAB-01..04`、`SCENE-SWITCH-01`、`PREFAB-BATCH-TRANSACTIONAL`、`POOL-01..05`（[场景契约](../../docs/scene.md)、[组件与 Prefab 树契约](../../docs/architecture/presentation/components.md)）；前次记录 [engine/scene/evidence.md](../../engine/scene/evidence.md) |
| 验收范围 | 交付物：[prefab.cpp](../../engine/scene/prefab/prefab.cpp)（修复 `D1`–`D5`）与本证据报告 `reports/core/CORE-23.md`。独占写集仅限 `engine/scene/prefab/` 与 `reports/core/CORE-23.md`；`engine/scene/components/`、`engine/scene/tests/` 与 `engine/scene/presentation/` 均为只读实跑核验（前两者由遗留 `high20-lead: C06-1220-scene-core(Review)` 占用，严禁修改）。正式消费者：`nova_scene`（`InstantiatePrefab`、`SpawnPrefabBatch`、`SwitchScene`、`UnloadSceneWorld`、`ComponentPool`、`PresentationScene`/`PrefabInstancePool`）、`engine/scene/tests/`（`nova_scene_tests`）及 `engine/runtime_2d/tests/test_wave_integration.cpp`。适用目标：Windows x64 MSVC Release、Emscripten wasm32 Release / UBSan / ASan（Node 宿主）。排除范围：Android/iOS 真机端、GPU 渲染与 Runtime2D 全链集成（按单列未测，不外推） |
| 预期 | 1. **同源多实例独立性**：从同一嵌套 Prefab 模板（含字段、变换、层级、内外目标引用）批量或单次生成的多个实例完全独立，修改任一实例的变换、`Attributes`、2D 组件或销毁该实例均不影响兄弟实例与 `PrefabLibrary` 模板。2. **末项失败整批原子回滚**：在 `InstantiatePrefab` / `SpawnPrefabBatch` / `SwitchScene` / `ComponentPool` / `InstantiatePrefabTreeBatch` 的最后一项/最后一个组件注入容量耗尽（恰好满与超一项）、OOM、非法覆写、重复 UUID、提交后 `Refresh()` 变换溢出或 `PostUpdate` 钩子失败时，整批原子回滚——0 泄漏槽位、依赖租约/引用计数全部归还、原实体/代次/空闲槽/高水位/层级（含预存脏节点）逐位还原、0 虚假 `onDestroy` 回调、`PrefabReport::error` 一致记录错误；`SwitchScene` 预检失败保留旧场景完好。3. **恢复与旧句柄不可复活**：解除故障后立即再实例化成功；销毁旧实例并在同槽位重建新实例后，旧实体句柄、旧组件句柄与旧池实例句柄永久失效，所有读写/重挂/添加组件/销毁请求均被拒绝且不误伤新占位对象 |
| 输入 | 1. 现有套件 `nova_scene_tests`（[scene_tests.cpp](../../engine/scene/tests/scene_tests.cpp)，43 用例，含 `PREFAB-01..04`、`SCENE-SWITCH-01`、`BATCH-ROLLBACK-01`、`POOL-01..05`、`WP04-COMPONENTS-2D`、`WP04-POOL-O1-DEFERRED`、`PREFAB-BATCH-TRANSACTIONAL`）。2. 独立纯度验证脚本 [engine/scene/verify.py](../../engine/scene/verify.py)（16 公共头独立编译、链接图与 WASM 导入纯度、8 步规范轨迹与变异体差分）。3. 仓外零 STL C++20 专项探针 `%TEMP%\nova-core-23\probe\probe_core23.cpp`（SHA-256 `30AF3553B1632AD6E4AA20BA969C5118EDCD967055C6FBE5E21D80BF5AF775E4`），分 5 套（`S1_INDEPENDENCE`、`S2_BATCH_ROLLBACK`、`S3_COMPONENT_LIFECYCLE`、`S4_PRESENTATION_PREFAB`、`S5_DEFECT_PROBES`），共 318 项断言 |

## 发现与修复的缺陷（`engine/scene/prefab/prefab.cpp`）

| 缺陷编号 | 位置与根因 | 修前最小反例与实测 | 修复方案（严格零 STL） | 修后复测 |
| --- | --- | --- | --- | --- |
| `D1` | `InstantiatePrefab`、`SwitchScene`、`UnloadSceneWorld` 缺少 `!world.Entities().Capacity()` 检查（仅 `SpawnPrefabBatch` 具备） | 未调用 `Initialize()` 的 `SceneWorld` 传入全禁用节点的 `InstantiatePrefab`、空 `SceneAsset` 的 `SwitchScene` 及 `UnloadSceneWorld` 均误返回 `Ok`；正常 `InstantiatePrefab` 误报 `OutOfCapacity`（修前探针 `S5_DEFECT_PROBES:640,644,649,652` 4 项失败） | 三个入口统一补齐 `!world.Entities().Capacity()` 守卫，返回 `ErrorCode::InvalidState` 并在 `PrefabReport` 记入 `WorldStateInvalid` | 4 项断言全通过（4 目标一致） |
| `D2` | `SwitchScene` 预检容量仅按 `Capacity() - RetiredCount()` 计算，未扣除即将因 `UnloadSceneWorld` 销毁而永久退役的 `kMaxGeneration` 活实体（`WillRetireOnDestroy`），亦未核对 `Attributes` 池容量 | 若旧场景有 `K > 0` 个处于 `kMaxGeneration` 的活实体，新场景占满 `Capacity() - RetiredCount()` 时会通过预检、销毁旧场景后再在提交期报 `OutOfCapacity` 破坏旧场景保留契约 | 卸载前扫描 `0..HighWaterMark()` 累计 `WillRetireOnDestroy(h)`，取实体剩余可用上限与 `Attributes` 池上限的较小值作为 `postUnloadCap` | 代码逻辑闭环，`nova_scene_tests` 与 4 目标探针全通过 |
| `D3` | `SwitchScene` 仅校验 `entry.instanceId` 不重复，未在卸载旧场景前校验不同条目间派生 `EntityUUID` 唯一性 | 构造 `instanceId=1/2` 且通过 `InvMix64` 使派生 UUID 碰撞的两个条目调用 `SwitchScene`：修前通过预检并执行 `UnloadSceneWorld` 销毁旧实体（`destroys=1`、`oldScenePreserved=false`、`oldSceneCleared=true`、`AliveCount=0`）后才在提交期报 `DuplicateKey`（修前探针 `S5_DEFECT_PROBES:710,711,712` 3 项失败） | 在卸载旧场景前增加与 `SpawnPrefabBatch` 同构的 O(N) 开放寻址哈希表跨条目 UUID 查重；冲突时记录 `PrefabConflictReason::DuplicateUuid`、置 `oldScenePreserved=true` 并直接返回 `ErrorCode::DuplicateKey` | 旧场景 0 `onDestroy`、`oldScenePreserved=true`、`oldSceneCleared=false`、旧实体与分数完好 |
| `D4` | `PushExpandFrame`、`ExpandPrefabIterative` 与 `SwitchScene` 多处 `OutOfMemory` 返回路径未调用 `RecordConflict` | 在 `AllocationGate` 逐次 OOM 扫描下，调用返回 `ErrorCode::OutOfMemory` 时 `PrefabReport::error` 仍为 `ErrorCode::Ok`（修前探针 `S5_DEFECT_PROBES:739,760,781` 共 32 次失败：`InstantiatePrefab` 7 处、`SpawnPrefabBatch` 14 处、`SwitchScene` 11 处） | 所有 staging / 扩展 / 预留 OOM 返回路径统一调用 `RecordConflict(report, PrefabConflictReason::OutOfMemory, ErrorCode::OutOfMemory, ...)`（先写 `report->error` 再尝试追加 conflict） | 全量 OOM 扫描 0 失败、0 内存泄漏、`report.error.code == OutOfMemory` 100% 一致 |
| `D5` | `EncodeCookedPrefabFields` 将 64 位 `size_t totalBytes` 直接截断为 `uint32_t` 传入 `PrepareColumn` | 64 位平台当字符串总长度超过 `UINT32_MAX` 时存在 32 位静默截断及后续 `memcpy` 越界风险（源码静态审计定位） | `PrepareColumn` 前增加 `if (totalBytes > UINT32_MAX) return Fail(ErrorCode::Overflow, "npf1 size");` | `PREFAB-04` 与 4 目标构建零告警通过 |

## 运行与复测

全部构建目录、探针源码、二进制与日志均隔离在仓外 `%TEMP%\nova-core-23\`（实际路径 `C:\Users\admin\AppData\Local\Temp\nova-core-23\`），源码工作树仅变更认领写集。

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；执行者：`core-23`（Claim owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；运行号：`CORE23-20261224-f82b667`；宿主：`Microsoft Windows NT 10.0.19045.0` x64；前次记录：[engine/scene/evidence.md](../../engine/scene/evidence.md) |
| 构建 | 起始基线：`f82b667`；工具链：MSVC `19.44.35229.0`（VS 2022 BuildTools `D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat`）、Emscripten `emcc 3.1.41-git (71634e036d20209a5d81c2b2171e145b44de1e12)`（`C:\nv41sdk\env.ps1`）、CMake `4.5.1`、Ninja `1.13.2`、Node `v26.13.0`、Python `3.14.6`；编译开关：MSVC `/std:c++20 /O2 /MD /W4 /WX /permissive- /utf-8 /GR- /EHs-c-`，WASM `-std=c++20 -Wall -Wextra -Werror -fno-rtti -fno-exceptions -ffp-contract=off`（Release `-O2`，UBSan/ASan `-O1 -g -fno-sanitize-recover=all`） |
| 环境 | 离线本地 Windows x64 开发机；无 GPU / 真机依赖（纯无头 CPU 与 Node WASM 场景/内存/生命周期验证）；独立构建目录 `%TEMP%\nova-core-23\` |
| 执行 | 修前探针 `probe_core23_msvc_prefix.exe` 退出码 `1`（复现 `D1/D3/D4` 共 39 处失败，`checks=312 failures=39 digest=7e4b75a04e440247`）；修后全部 7 项回归命令退出码 `0`，0 失败、0 跳过、0 内存泄漏、0 Sanitizer 报错 |
| 原始材料 | 1. `%TEMP%\nova-core-23\probe\probe_core23.cpp`（SHA-256 `30AF3553B1632AD6E4AA20BA969C5118EDCD967055C6FBE5E21D80BF5AF775E4`，`cpp_violations` 0 违规）及 5 份产物（修前 `probe_core23_msvc_prefix.exe`，修后 `probe_core23_msvc.exe`、`probe_core23_wasm.js`、`probe_core23_wasm_undefined.js`、`probe_core23_wasm_address.js`）。2. `%TEMP%\nova-core-23\msvc_scene\` 与 `%TEMP%\nova-core-23\wasm_scene\`（规范输出统一 LF 后的 SHA-256 均为 `96471a1bc070bc19f4848619f62ccd644b342b42a63781b56b2b1b36912135ca`）。3. `%TEMP%\nova-core-23\scene_verify\`（`commands.log`、`sources.json`、`.map`、`.imports`、`.trace`） |

### 实跑命令与观测汇总

| 运行项 | 目标 / 构建档 | 实际命令（仓根执行） | 退出码 | 实测结果与指纹 |
| --- | --- | --- | ---: | --- |
| R0 修前基线复现 | Windows x64 MSVC Release（`f82b667` 修前） | `vcvars64.bat && cl ... probe_core23.cpp /Fe:probe_core23_msvc_prefix.exe /link nova_scene.lib nova_foundation.lib && probe_core23_msvc_prefix.exe` | `1` | 复现 39 项失败：`D1` 4 项（未初始化世界误过）、`D3` 3 项（`SwitchScene` 碰撞 UUID 销毁旧场景）、`D4` 32 项（OOM 未填 `report.error`）；`S1..S4` 全过；`allocs=1099/1099 active=0/0B` |
| R1 `nova_scene_tests` (MSVC 修后) | Windows x64 MSVC 19.44 Release | `vcvars64.bat && cmake --build "%TEMP%\nova-core-23\msvc_scene" --target nova_scene_tests -j 4 && nova_scene_tests.exe` | `0` | `43/43 passed`（含 `PREFAB-01..04`、`SCENE-SWITCH-01`、`BATCH-ROLLBACK-01`、`POOL-01..05`、`PREFAB-BATCH-TRANSACTIONAL`）；规范轨迹 SHA-256 `96471a1bc070bc19f4848619f62ccd644b342b42a63781b56b2b1b36912135ca` |
| R2 `nova_scene_tests` (WASM 修后) | Emscripten wasm32 Release + Node v26.13.0 | `. C:\nv41sdk\env.ps1; cmake --build "$env:TEMP\nova-core-23\wasm_scene" --target nova_scene_tests -j 4; node ...\nova_scene_tests.js` | `0` | `43/43 passed`；规范轨迹与 MSVC 逐字节一致（SHA-256 `96471a1bc070bc19f4848619f62ccd644b342b42a63781b56b2b1b36912135ca`） |
| R3 `engine/scene/verify.py` (修后) | Emscripten wasm32 Release 隔离纯度验证 | `. C:\nv41sdk\env.ps1; python -B engine/scene/verify.py --output "$env:TEMP\nova-core-23\scene_verify"` | `0` | 16 份公共头（含 `prefab.hpp`）独立编译通过；链接图 0 禁止依赖；WASM 导入 7 项纯净；`43/43 passed`；`wasm trace ae6919e1...` / `wasm mutant b5ff4cb8...` / 变异体第 3 步 `Total` 差异精准命中；源码无漂移 |
| R4 `probe_core23` (MSVC 修后) | Windows x64 MSVC 19.44 Release | `vcvars64.bat && cl /nologo /MD /std:c++20 /O2 /W4 /WX /permissive- /utf-8 /GR- /EHs-c- ... probe_core23.cpp ... && probe_core23_msvc.exe` | `0` | `CORE23_PROBE checks=318 failures=0 allocs=1155/1155 active=0/0B invalid=0 cross=0 digest=136aba198bc67d45` |
| R5 `probe_core23` (WASM Release 修后) | Emscripten wasm32 Release + Node v26.13.0 | `. C:\nv41sdk\env.ps1; em++ -std=c++20 -O2 -Wall -Wextra -Werror -fno-rtti -fno-exceptions -ffp-contract=off ... && node ...\probe_core23_wasm.js` | `0` | `CORE23_PROBE checks=318 failures=0 allocs=1155/1155 active=0/0B invalid=0 cross=0 digest=136aba198bc67d45`（与 MSVC 逐位一致） |
| R6 `probe_core23` (WASM UBSan + ASan 修后) | Emscripten wasm32 UBSan & ASan（`-fno-sanitize-recover=all`） | `. C:\nv41sdk\env.ps1; em++ -std=c++20 -O1 -g -fsanitize={undefined,address} -fno-sanitize-recover=all ... && node ...` | `0` | UBSan 与 ASan 双档均 `0` 报错，输出完全一致：`checks=318 failures=0 allocs=1155/1155 active=0/0B invalid=0 cross=0 digest=136aba198bc67d45` |
| R7 静态零 STL + 文档/脚本门禁 | Python 3.14.6 | `python -B scripts/check_docs.py` + `python -B -m unittest discover -s scripts -p "test_*.py"` + `check_docs.cpp_violations` | `0` | `prefab.hpp`/`prefab.cpp`/`probe_core23.cpp` 均 `ZERO_STL_VIOLATIONS 0`；`check_docs.py` 输出 `OK 211 documents, 7 PRDs, 32 ADRs, 7 specs, 45 requirements, 45 scenarios, 45 tasks, 12 experiments, 461 execution units`；`scripts` 单测 `Ran 122 tests in 54.704s, OK` |

## 分项判定与独立复核

按[十五项检查](../../docs/engineering/DEFINITION_OF_DONE.md)逐项判定。未覆盖项诚实标注 `未测` 或附依据的 `N/A`，待独立复核人确认。

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | --- | --- |
| 01 功能 | `CORE-23` 同源多实例独立性、嵌套 Prefab、覆写、NPF1 编解码、场景切换与批量实例化（`PRD-002`/`PRD-004`） | `CORE23-20261224-f82b667`：R1/R2 (`43/43`)、R4/R5/R6 (`S1_INDEPENDENCE`、`S4_PRESENTATION_PREFAB`)，0 失败 | 通过 | 无 |
| 02 边界 | 容量恰好满与超一项、空批、全禁用节点、未初始化世界（`D1`）、`kMaxGeneration` 退役容量预估（`D2`）、NPF1 32 位尺寸上界（`D5`） | R1/R2 (`PREFAB-BATCH-TRANSACTIONAL`、`PREFAB-04`)、R4–R6 (`S2_BATCH_ROLLBACK`、`S4_PRESENTATION_PREFAB`、`S5_DEFECT_PROBES`) | 通过 | `D2` 在 `SceneWorld` 默认 `initialGeneration=1` 下未跑满 `16.7M` 销毁循环，已通过代码审计与 `CORE-17` 的 `EntityRegistry` 退役验证闭合 |
| 03 错误 | 末项容量不足、非法覆写、批内/世界重复 UUID、跨条目 `SwitchScene` 派生 UUID 碰撞（`D3`）、OOM 诊断报告（`D4`）、`PostUpdate` 钩子拒绝 | R0 复现 `D1/D3/D4` 39 项失败；R4–R6 修后 `S2`/`S3`/`S4`/`S5` 全部返回约定错误码且 0 副作用 | 通过 | 无 |
| 04 恢复 | 所有失败注入（容量、覆写、重复 UUID、OOM、`Refresh()` 溢出、末组件构造失败、`PostUpdate` 失败）后旧状态/预存脏节点/旧场景完好，清故障后立即再实例化成功 | R1/R2 (`PREFAB-03`、`SCENE-SWITCH-01`、`PREFAB-BATCH-TRANSACTIONAL`)、R4–R6 (`S2e`  exact-full 恢复、`S3` 末组件回滚后重装成功、`S4` 清钩子后成功、`S5` OOM 扫描后全部成功) | 通过 | 无 |
| 05 生命周期 | 末项/末组件失败撤销整批、依赖引用/租约全部归还、0 虚假 `onDestroy`、销毁后同槽重建代次递增且旧实体/组件/池句柄不可复活 | R4–R6：`S2` 0 虚假 `onDestroy` + 同槽重建 `gen 2->3` + 旧句柄全部 `InvalidHandle`；`S3` `LeaseLedger` 末组件失败后 `activeRefs` 归零回基线 + 旧句柄拒绝；`S4` `ComponentRef` `InvalidHandle`、`PoolInstanceRef` `StaleLease` | 通过 | 无 |
| 06 内存 | 退出零泄漏、分配/释放严格配对、0 非法/跨域释放、Emscripten WASM UBSan/ASan 0 报错 | R4–R6 四档均 `allocs=1155/1155`、`active=0/0B`、`invalid=0`、`cross=0`；WASM UBSan/ASan 均退出码 `0` | 通过 | Windows 原生 MSVC `/fsanitize=address` 未单跑，已以同源 Emscripten WASM ASan+UBSan 覆盖 |
| 07 并发 | 多线程并发 Prefab/场景写入 | `SceneWorld`/`PrefabLibrary`/`ComponentPool` 契约为 Owner 线程单写（[world.hpp](../../engine/scene/world/world.hpp)） | N/A | 依据：场景结构修改为 Owner 线程独占契约，跨世界异步任务隔离归 `CORE-15`/`CORE-24`；待复核人确认 N/A |
| 08 性能 | 场景与 Prefab 预算与长稳采样 | 本任务聚焦生命周期与原子回滚正确性；`nova_scene_tests` `SCALE-20K-50K`（50K 实体 5–8 ms）通过 | N/A | 依据：稳定帧分配与长稳预算归 `CORE-20` 与 `soak_2d_lifecycle`；待复核人确认 N/A |
| 09 跨端 | 同源构建同输入跨平台逐位一致 | R1 vs R2：`nova_scene_tests` 规范轨迹 SHA-256 同为 `96471a1b...`；R4/R5/R6：MSVC x64 Release 与 WASM Release/UBSan/ASan 四档 `digest=136aba198bc67d45` 逐位一致 | 通过 | Android/iOS 真机端归发布批次，不外推 |
| 10 正式集成 | Runtime2D 等上层正式消费者联测 | 本轮覆盖 `nova_scene` 正式库与 `nova_scene_tests`，未单独构建运行 `engine/runtime_2d/tests/test_wave_integration.cpp` | 未测 | 负责人：集成阶段或 `CORE-25`；复测条件：在 `runtime_2d` 构建中复跑 `test_wave_integration` 核验 `SpawnPrefabBatch` 消费路径 |
| 11 真实制品 | 源码基线、工具链、编译开关、单头独编、链接图与 WASM 导入纯度可追溯 | R3 (`engine/scene/verify.py`) 验证 16 头独立编译、`.map` 零越界依赖与 7 项最小 WASM 导入；R7 核验 `cpp_violations == 0` | 通过 | 无 |
| 12 可观测性 | 运行号、修前/修后输出、命令、退出码、探针 SHA-256 与摘要完整归档 | 已记录修前（39 败）与修后（4 目标 318/318 过）全部原始摘要与路径 | 通过 | 无 |
| 13 自动化回归 | 文档、脚本单测与模块测试全绿 | R1–R7 全退出 `0` | 通过 | 无 |
| 14 兼容 | 公共头文件 `prefab.hpp` 零布局/签名破坏 | `engine/scene/prefab/prefab.hpp` 零改动；仅内部实现 `prefab.cpp` 收紧守卫与诊断一致性 | 通过 | 无 |
| 15 独立复核 | 由实现者以外的复核人复核差异、证据、N/A 依据并重跑反例与回归 | 待 `@rev-r2-scene` 独立复核 | 未测 | 负责人：`@rev-r2-scene`；复测条件：核对写集仅含 `engine/scene/prefab/prefab.cpp` 与 `reports/core/CORE-23.md`，独立复跑 `nova_scene_tests`、`engine/scene/verify.py` 及 `probe_core23.cpp` |

## 非认领范围源码审计观察（只读记录，不修改）

- **`engine/scene/presentation/prefab_tree.cpp`（已于 Round 5 `r5-core23-ptree` 闭环修复，见下文）**：原 `InstantiatePrefabTreeBatch`（基线 `670cb16` 原 L2147–L2172）在 `scene.CommitBatch(...)` 发布实体与组件之后才对 `instances`、`outInst.nodes`、`outInst.components` 执行 `Reserve()`，且未预先预留 `BatchCommitReceipt`。下文记录 Round 5 完整修复与 4 目标复测证据。
- **`engine/scene/presentation/presentation_hierarchy.cpp`（只读观察，不在本轮写集内）**：`PresentationScene::CommitBatch` Phase 2e（[presentation_hierarchy.cpp](../../engine/scene/presentation/presentation_hierarchy.cpp#L1390-L1419)）在 Phase 2c 已创建新实体并写入 `m_nodes` 之后仍存在基于 `scene.m_alloc` 的 `PrepareColumn(candCompLiveRef, ...)` 与 `m_components.Add` 字段克隆分配；若 `scene` 自身分配器在 Phase 2e 触发 OOM 仍可能残留部分实体。本轮严守独占写集未修改该文件，建议后续由 `PresentationScene` 核心包前移 Phase 2e 预留。

## Round 5 后置修复记录（`r5-core23-ptree`，`prefab_tree.cpp` + `instance_pool.cpp`）

本轮（基线 `670cb16`，独占写集 `engine/scene/presentation/prefab_tree.{hpp,cpp}`、`engine/scene/presentation/instance_pool.cpp`、`reports/core/CORE-23.md`，Owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）闭环修复 `InstantiatePrefabTreeBatch` 的 `CommitBatch` 后置 OOM 孤儿实体缺陷及同批审计发现的 7 项边界/OOM/状态一致性缺陷（严格零 STL，`prefab_tree.hpp` 零 ABI 改动）。

### 修复清单（严格零 STL，遵守 ADR-0012）

| 编号 | 位置与根因 | 修复方案 | 复测结果 |
| --- | --- | --- | --- |
| `R5-D1` | [prefab_tree.cpp](../../engine/scene/presentation/prefab_tree.cpp#L2189-L2277) `InstantiatePrefabTreeBatch` 在 `scene.CommitBatch(...)` 之后调用 `instances.Reserve(count)` 与 `outInst.{nodes,components}.Reserve(...)`，且未预留 `BatchCommitReceipt` 导致 `CommitBatch` Phase 2c/2e 在 OOM 下静默丢弃 `TempEntityBinding`/`TempComponentBinding` | 在 `scene.CommitBatch(...)` 之前一次性预计算并预留 `cmds`、`instances`、每个 `outInst.nodes` / `outInst.components` 及 `receipt.{entities,components,notifications}`，并校验 `totalNodes`/`totalComps`/`baseInstanceId + count` 上界；`CommitBatch` 成功后发布与 `RefIndex` 原地回填严格零分配（`postCommitAllocs=0`） | 修前 `S1` N-th OOM 扫出孤儿实体、槽位泄漏与静默成功；修后 32 个分配点单点+连续 OOM 全 0 孤儿、0 泄漏、立即恢复通过 |
| `R5-D2` | [prefab_tree.cpp](../../engine/scene/presentation/prefab_tree.cpp#L1614-L1616) `PrefabSourceLibrary::Expand(kInvalidAssetGuid)` 跳过 `while` 循环后对空 `variantChain` 执行 `Data()[Size()-1]` 空指针越界 | 入口增加 `if (!IsValidAssetGuid(assetGuid))` 守卫，返回 `ErrorCode::InvalidArgument` 并填写 `outDiag` | `S3a` 通过（MSVC + WASM Release/UBSan/ASan） |
| `R5-D3` | [prefab_tree.cpp](../../engine/scene/presentation/prefab_tree.cpp#L1953-L1964) `ApplyCallerOverridesToTree` 在 `ValidatePrefabTree` 之后运行且未校验 `RefIndex` 越界及 `hasRefTarget`，可在回填阶段越界读 `tree.refs` | 拒绝编译树上的 `ov.hasRefTarget` 并校验 `ov.fieldValue.refIndex < tree.refs.Size()` | `S3b` 通过（0 越界、0 副作用） |
| `R5-D4` | `prefab_tree.cpp` 多处 `Clone`/`FromString` 失败直接返回 `GetError()` 未填写 `PrefabTreeDiagnostic`，及 `EncodePrefabTreeNptr` 两处 32 位尺寸截断风险（L410/L484） | 统一经 `FailDiag` 填充 `outDiag`；补齐 `valueBlob.Size() > UINT32_MAX` 与 `CheckAddSize(prefix, bodyBytes, totalOutBytes) <= UINT32_MAX` 守卫 | `S1`/`S2`/`S3d`/`S3e` 全量 OOM 扫描 `diag.code == OutOfMemory` 100% 一致 |
| `R5-D5` | [instance_pool.cpp](../../engine/scene/presentation/instance_pool.cpp#L109-L120) `AcquireFromBucket` 依赖隐式预留；`RequestAsync`（L200-L220）在 `m_tickets` 扩容前自增 `m_nextRequestId` | `AcquireFromBucket` 在 `InstantiatePrefabTree` 前显式 `bucket.slots.Reserve(bucket.maxSlots)`；`RequestAsync` 先预留 `m_tickets` 并守卫 `UINT64_MAX` 溢出后再递增 `m_nextRequestId` | `S2a`/`S2b` 通过（OOM 后 `requestId` 仍严格从 `1` 递增） |
| `R5-D6` | [instance_pool.cpp](../../engine/scene/presentation/instance_pool.cpp#L325-L345) `Release` 先递增 `slot.generation`/清空 `slot.instance` 后忽略 `scene.CommitBatch(Destroy)` 返回值，导致销毁 OOM 时实体滞留场景而槽位被回收 | 先执行 `scene.CommitBatch(Destroy)`，失败时立即返回错误并保持槽位 `Active`/句柄完好；成功后再推进代次、清空实例与流转状态；补齐 `CompleteTail` `tailGeneration` 回绕防零与 `HotReplace` `catalogEpoch` 溢出守卫 | `S2c`/`S2d` 通过（销毁 OOM 零孤儿、重试即回收） |

### Round 5 实跑验证（仓外 `%TEMP%\nova-r5-core23\`）

探针源码：`%TEMP%\nova-r5-core23\probe\probe_r5_ptree.cpp`（SHA-256 `ABB1F29EEF708A90DA63D0A210B3B5B5004581CBC68FCEF4E1F037DA2C2C35A9`，`cpp_violations == 0`）。

| 运行项 | 目标 / 构建档 | 退出码 | 实测结果与摘要 |
| --- | --- | ---: | --- |
| R5-0 修前基线复现 | MSVC 19.44 x64 Release（基线 `670cb16`，`--safe-prefix`） | `1` | `S1_BASELINE totalAllocs=36`；`R5_PTREE_PROBE checks=2861 failures=251 digest=777b0306c19492c9`（精确复现 post-`CommitBatch` 孤儿实体、`receipt` 静默丢绑定、`RequestAsync` ID 泄漏、`Release` 吞错与 `outDiag` 缺失） |
| R5-1 `nova_p04_scene_tests` + `nova_scene_tests` (MSVC 修后) | MSVC 19.44 x64 Release (`/W4 /WX /GR- /EHs-c-`) | `0` | `P04 scene tests: 6/6 passed (active_bytes=0)`；`nova_scene_tests: 43/43 passed`（规范轨迹 SHA-256 `96471a1bc070bc19f4848619f62ccd644b342b42a63781b56b2b1b36912135ca`） |
| R5-2 `probe_r5_ptree` (MSVC 修后) | MSVC 19.44 x64 Release | `0` | `S1_BASELINE totalAllocs=32 allocsAtPostUpdate=32 postCommitAllocs=0`；`R5_PTREE_PROBE checks=3200 failures=0 digest=4b185070ca96d04b` |
| R5-3 `nova_p04_scene_tests` + `nova_scene_tests` + `probe_r5_ptree` (WASM Release) | Emscripten 3.1.41 wasm32 Release + Node v26.13.0 | `0` | `P04 scene tests: 6/6 passed (active_bytes=0)`；`nova_scene_tests: 43/43 passed`；`S1_BASELINE totalAllocs=32 allocsAtPostUpdate=32 postCommitAllocs=0`；`R5_PTREE_PROBE checks=3200 failures=0 digest=4b185070ca96d04b`（与 MSVC 逐位一致） |
| R5-4 `probe_r5_ptree` (WASM UBSan + ASan) | Emscripten 3.1.41 wasm32 `-fsanitize={undefined,address} -fno-sanitize-recover=all` | `0` | UBSan 与 ASan 双档均 `0` 报错，输出逐位一致：`postCommitAllocs=0`、`R5_PTREE_PROBE checks=3200 failures=0 digest=4b185070ca96d04b` |
| R5-5 `engine/scene/verify.py` (WASM 纯度) | Emscripten 3.1.41 wasm32 Release | `0` | 16 份公共头（含 `prefab_tree.hpp`、`instance_pool.hpp`）独立编译通过；7 项最小 WASM 导入；`43/43 passed 96471a1b...`；变异体第 3 步 `Total` 差异命中；源码无漂移 |
| R5-6 零 STL 与文档门禁 | Python 3.14.6 | `0` | `prefab_tree.hpp` / `prefab_tree.cpp` / `instance_pool.cpp` / `probe_r5_ptree.cpp` 均 `ZERO_STL_VIOLATIONS 0`；`python -B scripts/check_docs.py` 退出 `0` |
