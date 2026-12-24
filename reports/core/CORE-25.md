# CORE-25 任务证据记录：跨模块固定步事务（Input / Scene / Script / Time / UI / Presentation）

> 参照 [验收矩阵 CORE-25](../../docs/engineering/CORE_ACCEPTANCE.md#core-25)、[RFC-0019 运行链提交与恢复](../../docs/rfc/0019-runtime-transactions.md)、[证据模板](../../docs/templates/EVIDENCE.md)、[完成标准](../../docs/engineering/DEFINITION_OF_DONE.md)，关联前置缺陷记录 [CORE-07（时间控制回滚）](CORE-07.md) 与 [CORE-09（平台事件与震动）](CORE-09.md)。
>
> **总判定（基线 `b5680c0`）**：**阻塞 / 部分失败（BLOCKED — 5/6 阶段跨模块事务闭环通过；Time & Haptics 阶段独立复现 2 项上游已知缺陷 [CORE-07](CORE-07.md) / [CORE-09](CORE-09.md)，且相关运行时与测试源码被 5 项历史 `Review` 认领占锁）**。
> - **既有正式回归全绿**：在 `%TEMP%\nova-core-25\build` 仓外以 MSVC x64 Release（`NOVA_RUNTIME_2D_ENABLE_UI=ON`、`NOVA_ENABLE_SPINE=OFF`、`NOVA_RUNTIME_2D_ENABLE_DASCRIPT=OFF`）干净构建并运行：
>   - `nova_runtime_2d_tests`：退出码 `0`（**35 个套件全绿、0 失败**；3 个需 daScript 的套件按构建配置显式 `SKIP`）；
>   - `nova_runtime_2d_input_transaction`：退出码 `0`（输入回滚、迟到输入、指针身份与步内切换全绿）；
>   - `nova_runtime_presentation_world_tests`：退出码 `0`（表现世界替换与 OOM 晚拒回滚零泄漏全绿）。
> - **仓外零 STL 逐段拒绝探针实测（`probe_core25.exe`，86 通过 / 4 失败 / 0 堆泄漏 / 0 GPU 残留 / `STL_SYMBOL_HITS=0`）**：
>   - **Input、Scene、Script、UI、Presentation 与 Quarantine 恢复全通（86/86）**：实证验证 `Stage::First` 输入超容拒载（33 触点 `OutOfCapacity`）、冻结输入候选重试与迟到输入隔离（`KeyJ` 仅消费 1 次，迟到 `KeySpace` 严格落入下一步）、Scene 层级环回滚与表现回执 `Ack` 回滚、Script 显式报错与忽略 `ErrorLatch` 仍中止、UI 预备阶段逆序取消（重名窗口 `AlreadyExists`）与 `Stage::PostUpdate` 模态窗/点击事件回滚及精确单次重试、Presentation 预检拒载（Scene+UI 已预备后逆序撤销）与 `PostUpdate` 回滚及 64 槽回执满载时权威模拟照常提交而表现批整批预拒、以及回滚期 `ImportState` 失败触发 `WorldQuarantined` 失败关闭与 `ApplyWorldSnapshot` 显式恢复。
>   - **Time & Haptics 阶段独立复现 4 项断言失败（归属上游 [CORE-07](CORE-07.md) 与 [CORE-09](CORE-09.md)）**：① `S5b`（`Stage::PostUpdate` 失败）：Scene/Script/Camera/UI/Presentation 均干净回滚，但 `GameplayTimeScale()` 由 `0.75` 泄漏为 `0.500000`、`GameplayHitstopRemainingSeconds()` 由 `0.040s` 泄漏为 `0.100000001s`；② `S5c`（实时帧 `AdvanceFrame(1/60)` 清故障重试）：因泄漏顿帧被冻结为 `committed=11->11`（`0` 新提交步、`hitstopRem=0.083333335s`）；③ `S5d`（正常提交步脚本发出 `TriggerHapticsPulse(0, 0.5, 0.25, 80)`）：`committed=12` 但外部接收器写入 `0` 次（`sinkTotal=0, activeRumbles=0`，脚本震动在 `runtime_script_world.cpp` 被丢入未读字段）。
> - **写集与历史占锁边界**：本任务独占写集严格限定为 `reports/core/CORE-25.md`。[runtime_app_sim.cpp](../../engine/runtime_2d/runtime_app_sim.cpp)、[runtime_ui_transaction.cpp](../../engine/runtime_2d/runtime_ui_transaction.cpp)、[runtime_script_world.cpp](../../engine/runtime_2d/runtime_script_world.cpp)、[runtime_app.cpp](../../engine/runtime_2d/runtime_app.cpp)、[test_runtime_2d.cpp](../../engine/runtime_2d/tests/test_runtime_2d.cpp) 与 [kernel.cpp](../../engine/kernel/core/kernel.cpp) 均由 2026-12-21 `high20-lead` / `high20-scene` `Review` 认领占用，本次零源码改动。

---

## 任务与预登记

| 项目 | 记录内容 |
| --- | --- |
| 归属 | 领域 `22 Runtime2D`（串联 `04 Kernel`、`06 Scene`、`14 Input`、`15 UI`、`16 WindowStack`、`18 VFX`、`20 Scripting`、`05 PAL`）；主责台账 [CORE-25](../../specs/core-work.md)；原编号 [C22-02](../../specs/009-industrial/work.md)（关联 `TASK-009-08`、`FIX-01..05`、`WIRE-01`、`P0-02`、`P1-02`、`TD-016`、`TD-026`、`TD-027`）；需求 [PRD-002 / PRD-003 / PRD-006](../../docs/product/PRD.md)；恢复契约 [RFC-0019](../../docs/rfc/0019-runtime-transactions.md)；关联前置证据 [CORE-07](CORE-07.md)、[CORE-09](CORE-09.md)；测试入口 [test_runtime_2d.cpp](../../engine/runtime_2d/tests/test_runtime_2d.cpp)；认领人 `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`（执行代理 `core-25`） |
| 验收范围 | 独占可写交付物：本证据记录 [CORE-25.md](CORE-25.md)（严格零源码修改）。只读核验源码：`engine/runtime_2d/runtime_app.cpp`、`engine/runtime_2d/runtime_app_sim.cpp`、`engine/runtime_2d/runtime_ui_transaction.cpp`、`engine/runtime_2d/runtime_script_world.cpp`、`engine/runtime_2d/runtime_presentation_commands.cpp`、`engine/runtime_2d/input_system_2d.cpp`。正式消费者：`Runtime2DApp` 固定步引擎循环（`EngineApp` 注册 `StageFirst` → `FixedDecision` → `FixedStructuralCommit` → `FixedHierarchy` → `FixedGatherInputs` → `FixedSimulate` → `StagePostUpdate` → `SealFixedStep` → `OnFixedStepCommit` / `OnFixedStepRollback`）。目标构建档：Windows x64 MSVC 19.44 Release（Null RHI，`NOVA_RUNTIME_2D_ENABLE_UI=ON`，`NOVA_ENABLE_SPINE=OFF`，`NOVA_RUNTIME_2D_ENABLE_DASCRIPT=OFF`）。排除范围：daScript 解释器/NanoAOT 真脚本热执行（另归 CORE-26/28）、Spine 2D 骨骼阶段（另归 CORE-08/37）、硬件 GPU D3D12/WebGL2/Android/iOS 真机呈现与物理手柄硬件 |
| 预期 | **正常提交**：同一步串联输入（`KeyJ`）、场景实体、脚本持久字段、UI 窗口/模型、表现实例化+精灵+补间，提交后 `committedSteps + 1`、`worldStateHash` 推进、回执数与操作数精确一致、外部副作用计数与约定一致。<br>**逐段候选拒绝（Input / Scene / Script / Time / UI / Presentation）**：任一阶段失败时 `committedSteps` 不变、`rolledBackSteps + 1`、`worldStateHash` 与全部已提交前缀（实体、脚本字段、相机、UI 栈/模态屏障、表现节点/精灵/补间、未确认回执含撤回的 `Ack`、时间倍速与顿帧）完整恢复，外部副作用（Haptics sink、已发布绘制/窗口）为 `0`；回执环满 `64` 槽时整批表现预拒而权威模拟照常提交；回滚自身失败时进入 `WorldQuarantined` 失败关闭并允许显式快照恢复。<br>**重试与迟到输入**：清故障后下一步重试冻结输入/UI 点击候选且**精确消费 1 次**；回滚后到达的迟到输入不得污染重试步，严格留待再下一步生效；再下一闲置步零重放；退出后 `HeapAllocator` 零泄漏（`ActiveCount == 0 && ActiveBytes == 0`）且 `NullDevice` 零活资源（`liveResources == 0`） |
| 输入 | 1. 既有正式测试套件：`nova_runtime_2d_tests`（35 套件）、`nova_runtime_2d_input_transaction`、`nova_runtime_presentation_world_tests`（基线 `b5680c0`）。<br>2. 仓外零 STL C++20 探针 `%TEMP%\nova-core-25\probe\probe_core25.cpp`（SHA-256：`E917821E532F2E568269AEDB5BE2AFD770B9A1781F895EC3078A4039CF111FD2`）：`Runtime2DApp` `ScriptDriven` + `ExplicitRequired` 输入映射（`KeyJ -> kActionPrimary`，`KeySpace -> kActionJump`）+ `enableUi=true`（项目 UI 文件 `ui/base.rml` / `ui/cand.rml` + `ConfigureProbeHud` 注册 `hud.ui_action`）+ `kProjectTexGuid=0x2500000000000001`（8×8 RGBA8）+ 显式空 NPAC v1 目录 + `RecordingHapticsSink` + 手柄槽 0（`gen=1`）+ `postUpdatePluginHook` + `visibilityJobHook`，固定步 `1/60s`，单线程 `workerThreadCount=0`，覆盖 `S1`–`S8` 共 90 项断言 |

---

## 固定步事务流水线核验与阻塞分析

### 1. 基线 `b5680c0` 跨模块固定步阶段顺序与回滚点

按 [runtime_app.cpp](../../engine/runtime_2d/runtime_app.cpp)（L720–L733）与 [runtime_app_sim.cpp](../../engine/runtime_2d/runtime_app_sim.cpp)（L1873–L2640）核对当前真实执行链：

| 阶段 | 执行函数与位置 | 候选写入与预检内容 | 失败时的回滚机制 | `probe_core25` 实测结论 |
| --- | --- | --- | --- | --- |
| Stage 0 (`First`) | `StageFirst`（`runtime_app_sim.cpp:L2189`） | 检查 `worldQuarantined`、导出脚本字段备份、捕获场景实体备份与前帧变换、调用 `input.BeginStep(stepInputTick)` 冻结输入候选、排空本步 UI 动作队列 | 中止于 `Stage::First`；脚本/场景/UI/表现未运行，`OnFixedStepRollback` 恢复备份与挂起 UI 动作 | **通过**（`S2a` 33 触点溢出 `OutOfCapacity`，`failedStage=0`，`scriptCalls=1->1`） |
| Stage 1 (`FixedDecision`) | `FixedDecision`（`runtime_app_sim.cpp:L2319`） | 依次执行：① `scriptHost->StepWorld(*scriptWorldCtx)`（并核验 `ErrorLatch` 与 `ImportState`）；② `ApplyStagedScriptOpsToScene`；③ `ResolveVfxEventAttachments`；④ `PrepareStagedScriptUiOps`（`runtime_ui_transaction.cpp:L2240+` 预备窗口票据/模型类型检查）；⑤ `PreflightStagedPresentationCommands`（`runtime_presentation_commands.cpp:L230+` 校验表现指令与资产目录） | 任一子步失败即 `AbortStepInStage`；`OnFixedStepRollback` 逆序撤销表现批、调用 `CancelStagedUiTransaction` 取消已预备 UI 票据、`RestoreStepEntityBackup`、`ImportState` 恢复脚本字段、`input.RollbackStep` 冻结输入候选、恢复待处理 UI 动作并保留未提交的回执 `Ack` | **通过**（`S3`、`S4a`、`S4b`、`S5a`、`S6a`、`S7a` 全通） |
| Stage 2 (`StructuralCommit` / `Hierarchy` / `GatherInputs`) | `FixedStructuralCommit` / `FixedHierarchy` / `FixedGatherInputs`（`runtime_app_sim.cpp:L2528–2565`） | 刷新场景层级与捕获相机备份（`stepCameraBackup` + `CaptureGameplayCameraBackup`） | 失败则进入 `OnFixedStepRollback` 完整回退 | **通过** |
| Stage 3 (`FixedSimulate`) | `FixedSimulate`（`runtime_app_sim.cpp:L2567–2605`） | ① `StepCameraForCurrentDriver` → `ApplyStagedGameplayCameraStep`（`runtime_script_world.cpp:L2302–2411`）；② `vfxSystem.PrepareFixedStepWithBursts`（两阶段 VFX 暂存，提交前可无损 `DiscardPreparedStep`） | 相机与 VFX 均可回滚；**但 `ApplyStagedGameplayCameraStep` 在 L2383–L2405 提前直写 `owner.kernel->SetTimeScale` / `TriggerHitstop`（CORE-07 缺陷），且仅把 `TriggerHapticsPulse` 记入未读字段 `slot->committedHapticsCount`（CORE-09 缺陷）** | **Time & Haptics 失败（受 CORE-07 / CORE-09 阻塞）** |
| Stage 4 (`PostUpdate`) | `StagePostUpdate` + 外部 `postUpdatePluginHook` / `visibilityJobHook`（`runtime_app_sim.cpp:L2607`） | 并行/内联可见性裁剪作业与后继内核插件校验 | 失败触发 `OnFixedStepRollback`：除 `KernelTimeScaleController`（CORE-07）外，Input/Scene/Script/Camera/VFX/UI/Presentation/Receipts 全部干净回滚 | **非时间模块通过；Time 泄漏（CORE-07）** |
| Stage 5 (`onSeal`) | `SealFixedStep`（`runtime_app_sim.cpp:L1873–1893`） | 唯一可拒绝封口点：核验输入/VFX 候选存在，执行 `CommitStagedUiTransaction`；若 UI 提交中途失败则 `EnterWorldQuarantine` | 提交失败触发隔离保护，防止部分生效的第三方 UI 冒充干净回滚 | **契约与隔离恢复通过（`S8`）** |
| Stage 6 (`onCommit`) | `OnFixedStepCommit`（`runtime_app_sim.cpp:L1895–1963`） | 零失败原子发布：提交 VFX、提交 `input.CommitStep`、发布 `meta`、提交回执 `Ack`（`CommitPresentationAcks`）、执行 `CommitStagedPresentationCommands`（满 64 回执槽时整批预拒而不阻断权威模拟）、发布可见性与规范哈希 | 无失败路径 | **通过（`S1`、`S7c`）；脚本震动未接入 `onCommit`（CORE-09）** |

### 2. 上游缺陷归因与历史认领阻塞（严格只读，未修改源码）

经 `python -B scripts/agent_claims.py list --legacy` 核实，以下 5 项 2026-12-21 历史 `Review` 认领（基线 `d7763f49`）锁住了相关运行时与内核文件，使本轮 CORE-25 无法合入修复：

| 阻塞项与实测反例 | 根因定位（只读文件） | 占锁认领（2026-12-21 `Review`） | 暂存修复与解阻条件 |
| --- | --- | --- | --- |
| **CORE-07 时间控制 `PostUpdate` 泄漏（探针 `S5b` / `S5c` FAIL）**：`Stage::PostUpdate` 失败后 `GameplayTimeScale()` 泄漏为 `0.500000`（原 `0.75`）、`GameplayHitstopRemainingSeconds()` 泄漏为 `0.100000001s`（原 `0.040s`）；实时帧 `AdvanceFrame(1/60)` 清故障重试被泄漏顿帧冻结为 `0` 提交步 | `engine/runtime_2d/runtime_script_world.cpp:L2383–2398`（`ApplyStagedGameplayCameraStep` 在 `FixedSimulate` 提前直调 `owner.kernel->SetTimeScale/TriggerHitstop`）、`engine/runtime_2d/runtime_app_sim.cpp:L1965–2065`、`engine/kernel/core/kernel.cpp:L1058–1075` | `high20-lead`：`C22-1220-boundaries`、`C22-1220-sim`、`C23-1220-diagnostics`、`C06-1220-scene-runtime-test`；`high20-scene`：`C04-1220-scene` | 本地暂存分支 `wave13/rt-telemetry-feel` 提交 `e420c34d27cb6db89920582e4e325e95678ed943` 已将 `stagedFeelOps` 移至 `onCommit` 的 `CommitStagedWave12FeelOps()`；需集成负责人释放上述历史 `Review` 占锁并合入后复测 `S5b`/`S5c` |
| **CORE-09 脚本震动提交黑洞（探针 `S5d` FAIL）**：正常提交步中脚本发出 `TriggerHapticsPulse(0, 0.5, 0.25, 80)` 后 `committed=12`，但 `RecordingHapticsSink` 收到 `0` 次写入、`ActiveGamepadRumbleCount() == 0` | `engine/runtime_2d/runtime_script_world.cpp:L2399–2405` 仅递增无人读取的 `slot->committedHapticsCount`，未转发至 `Runtime2DApp::TriggerGamepadHaptics` | `high20-lead`：`C22-1220-boundaries`、`C23-1220-diagnostics` | 同样已在暂存提交 `e420c34` 中经 `CommitRuntimeWave12HapticsPulse` 接线至 PAL 震动控制器；待释放占锁并合入后复测 `S5d`（并核验失败步 `0` 次、提交步 `1` 次） |

---

## 运行与复测

### 轮次 1：`CORE-25-R2D-20261224-01`（仓外构建并运行 `nova_runtime_2d_tests` 及关联事务测试）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-24`；运行号 `CORE-25-R2D-20261224-01`；执行者 `core-25`（认领人 `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；设备 `Windows-x64-Dev` |
| 构建 | 源码修订 `b5680c0e1092a132e6ebf3dfdaf44946073f4f49`（零源码补丁）；编译器 `MSVC 19.44.35229.0`（VS 2022 Build Tools `17.14.44` x64）；CMake `4.5.1` + Ninja `1.13.2`；开关 `-DCMAKE_BUILD_TYPE=Release -DNOVA_RUNTIME_2D_ENABLE_UI=ON -DNOVA_ENABLE_SPINE=OFF -DNOVA_BUILD_RUNTIME_2D_TESTS=ON`（RmlUi 6.1 `C:/AA/.temp/NovaEngine/deps/rmlui-58c75153`）；编译选项 `/O2 /Ob2 /DNDEBUG -std:c++20 -MD /W4 /permissive- /utf-8 /GR- /EHs-c- /fp:precise /Zc:__cplusplus /WX`；仓外构建目录 `%TEMP%\nova-core-25\build`；制品 SHA-256：<br>- `nova_runtime_2d_tests.exe`：`178A4CA954AB929F07DA5D5FA262DAFF2ED53E2EEAD45DB3DBF252B95143D296`<br>- `nova_runtime_2d_input_transaction.exe`：`3702A93009ABA96862E86BD21B00EF195C75E4FCCD2ABF0C4993D13CD19F841D`<br>- `nova_runtime_presentation_world_tests.exe`：`F7C6278F8FA6E691F6A4586BB5671B40CCBEEACF5A5CEF93CC51E9F8D6C5BE54` |
| 环境 | Windows 10 x64（`Microsoft Windows NT 10.0.19045.0`）；CPU `13th Gen Intel(R) Core(TM) i9-13900K`；后端 `rhi::NullDevice`（无 GPU 依赖）；Python `3.14.6`；离线本地执行 |
| 执行 | 1. `cmake -S engine/runtime_2d -B "%TEMP%\nova-core-25\build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DNOVA_RUNTIME_2D_ENABLE_UI=ON -DNOVA_ENABLE_SPINE=OFF -DNOVA_BUILD_RUNTIME_2D_TESTS=ON && cmake --build "%TEMP%\nova-core-25\build" --target nova_runtime_2d_tests --parallel` → 退出码 `0`（357/357 目标编译链接通过）。<br>2. `"%TEMP%\nova-core-25\build\bin\nova_runtime_2d_tests.exe" "%TEMP%\nova-core-25\run_tmp"` → 退出码 `0`，输出 `RUNTIME2D_PROFILE dascript=OFF ui=ON`、`PASS: engine/runtime_2d test suite (0 failures)`（**35 个套件执行通过**，含 `TestC2202MinimalRecoveryComparison`、`TestAuditP002InStepRestartPostUpdateRollback`、`TestAuditP102UiActionRollbackAndExactOnceDelivery`、`TestTd016TransactionalWindowStackOperations` 等；3 个 daScript 依赖套件按 `dascript=OFF` 显式 `SKIP`：`TestP002TransactionalScriptAndLevels`、`TestPausedScriptUi`、`TestInterpreterTransientHeaps`）。<br>3. `nova_runtime_2d_input_transaction.exe` → 退出码 `0`（`C14 Runtime2D rollback, late input, pointer identity and Wave 10 input integration PASS`）。<br>4. `nova_runtime_presentation_world_tests.exe` → 退出码 `0`（`PASS presentation world replacement and rollback`） |
| 原始材料 | 仓外完整日志：`%TEMP%\nova-core-25\nova_runtime_2d_tests.log`、`%TEMP%\nova-core-25\input_tx.log`、`%TEMP%\nova-core-25\pres_world.log` |

### 轮次 2：`CORE-25-PROBE-20261224-02`（仓外零 STL C++20 逐段拒绝探针 `probe_core25.exe`）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-24`；运行号 `CORE-25-PROBE-20261224-02`；执行者 `core-25`（`7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；关联前次基线 `CORE-25-R2D-20261224-01` 及上游反例 `CORE-07-REPRO-20261224-01` / `CORE-09-POSTFIX-20261224-02` |
| 构建 | 源码修订 `b5680c0e1092a132e6ebf3dfdaf44946073f4f49`（零仓内改动）；独立仓外源码 `%TEMP%\nova-core-25\probe\probe_core25.cpp`（SHA-256：`E917821E532F2E568269AEDB5BE2AFD770B9A1781F895EC3078A4039CF111FD2`）；MSVC x64 Release 严格选项 `/O2 /Ob2 /DNDEBUG -std:c++20 -MD /W4 /permissive- /utf-8 /GR- /EHs-c- /fp:precise /Zc:__cplusplus /WX`（零警告）；仅链接 `nova_runtime_2d.lib` 及其正式依赖；产物 `%TEMP%\nova-core-25\probe\probe_core25.exe`（SHA-256：`4F4D774DBEB35D6F2AE5B8315F4E48CCF4221632E5227D450444F205EA965F77`）；`dumpbin /symbols probe_core25.obj` 核查结果：`STL_SYMBOL_HITS=0`（严格符合 ADR-0012） |
| 环境 | 同轮次 1（Windows 10 x64，MSVC 19.44.35229.0 Release，Null RHI，软件记录接收器 `RecordingHapticsSink`，无物理手柄设备） |
| 执行 | 命令：`"%TEMP%\nova-core-25\probe\build_and_run.bat"` → 编译链接 `BUILD_OK`，运行退出码 `1`（`SUMMARY: passed=85 failed=4 (leaks: count=0 bytes=0 invalidDeallocs=0)` + `[PASS] Teardown.ZeroHeapLeaks`，合计 **86 通过 / 4 失败**，4 项失败全部集中在 Time & Haptics 阶段的上游已知缺陷 `CORE-07` 与 `CORE-09`）。详细逐段观测见下表 |
| 原始材料 | 仓外完整日志：`%TEMP%\nova-core-25\probe\probe_core25.log`；探针源码：`%TEMP%\nova-core-25\probe\probe_core25.cpp`；构建脚本：`%TEMP%\nova-core-25\probe\build_and_run.bat` |

**逐段候选拒绝探针实测矩阵（摘自 `probe_core25.log`）：**

| 场景 | 目标阶段与注入故障 | 已提交前缀对比（失败前→失败后） | 回执与外部副作用计数 | 下一步单次消费重试与迟到隔离 | 判定 |
| --- | --- | --- | --- | --- | --- |
| `S1` | 基线多模块正常提交（Input+Scene+Script+UI+Pres） | `committed=0->1`，`hash=91e605fb89fce2df`，`field0=10`，`uiDepth=1 (win_base)`，`kUuidBase` 存活 | `presBatches=1`, `presOps=3`, `activeReceipts=3`, `hapticsWrites=0` | `KeyJ` 消费 1 次 | **通过** |
| `S2a` | **Input 阶段**（`Stage::First` 33 触点溢出 `OutOfCapacity`） | `err=1 code=4 (OutOfCapacity) failedStage=0`；`scriptCalls=1->1`（未进脚本）；`committed=1->1`，`rolledBack=0->1`，`hash` 不变 | `activeReceipts=3` 不变，`hapticsWrites=0` | 恢复步投递新 `KeyJ`：`committed=1->2`，`primary=1`，`field0=10->11` | **通过** |
| `S2b` | **Input 冻结候选 + 迟到输入隔离**（`PostUpdate` 拒绝 `KeyJ` 后投递迟到 `KeySpace`） | 失败步 `committed=2->2`，`hash` 不变，`field0=11` | `hapticsWrites=0` | 重试步仅见冻结 `KeyJ`（`primary=1, jump=0, field0=12`）；再下一步才见迟到 `KeySpace`（`primary=0, jump=1, field0=22`）；再下闲置步 `primary=0, jump=0` | **通过** |
| `S3` | **Scene 阶段**（`ApplyStagedScriptOpsToScene` 层级环 `code=5`） | `committed=5->5`，`field0=22->22`，`kUuidSceneTmp` 未存活，`uiDepth=1->1`，`hash` 精确一致 | `activeReceipts=3->3`（同批 `Ack(1)` 被回滚！），`kPresSceneLow` 未建，`hapticsWrites=0` | 重试步 `KeyJ` 消费 1 次，`Ack(1)` 提交（`activeReceipts=3->2`）；再下闲置步零重放 | **通过** |
| `S4a` / `S4b` | **Script 阶段**（显式返回 `InvalidState` / 触发 `SetTimeScale(NaN)` 后忽略 `ErrorLatch` 返回 `Ok`） | 两例均中止并回滚 `field0`、临时实体、`uiDepth=1`、`hash` 精确一致 | `S4a` 同批 `Ack(2)` 与 `kPresScriptLow` 均回滚，`hapticsWrites=0` | 两例重试均精确消费 `KeyJ` 1 次 | **通过** |
| `S5a` | **Time 阶段（`FixedSimulate` 前拒绝）**：初始 `(0.75, 0.040s)`，脚本请求 `(0.5, 0.100f)` + 震动后返回错误 | `err=1`，`scale=0.750000`，`hitstopRem=0.040000000s`（完整保留） | `hapticsWrites=0` | 排空后进入 `S5b` | **通过** |
| `S5b` | **Time 阶段（`Stage::PostUpdate` `visibilityJobHook` 拒绝）** | 非时间子系统全回滚（`committed=10->10`, `field0=25->25`, `cam=(320,192)`, `uiDepth=1`, `presRolled=0->1`）；**但 `scale=0.500000`（预期 `0.75`）、`hitstopRem=0.100000001s`（预期 `0.040s`）** | `hapticsWrites=0` | 复现 [CORE-07](CORE-07.md) `PostUpdate` 时间泄漏；清状态后冻结 `KeyJ` 重试仍可单次消费 | **失败（CORE-07 阻塞）** |
| `S5c` | **Time 阶段（实时帧 `AdvanceFrame(1/60)` `PostUpdate` 失败后清故障重试）** | `failErr=1`，`retryOk=1`，**但 `committed=11->11`（预期 `12`），`scale=0.500000`，`hitstopActive=1`，`hitstopRem=0.083333335s`** | `hapticsWrites=0` | 清故障实时帧重试被泄漏顿帧冻结（复现 [CORE-07](CORE-07.md) `S3a`） | **失败（CORE-07 阻塞）** |
| `S5d` | **Haptics 外部副作用提交（正常提交步 `TriggerHapticsPulse(0,0.5,0.25,80)`）** | `committed=11->12` 提交成功 | **`sinkTotal=0, sinkActive=0, activeRumbles=0`（预期 `1`）** | 复现 [CORE-09](CORE-09.md) `A3` 脚本震动黑洞 | **失败（CORE-09 阻塞）** |
| `S6a` | **UI 阶段（Prepare 拒绝）**：先预备 `win_ui_prefix`，第 2 条重复推同名窗触发 `AlreadyExists` | `err=1 code=3`，`uiDepth=1->1`（首条预备票据逆序取消），`field0=27->27`，`kUuidUiPrepTmp` 回滚，`hash` 不变 | 无泄漏窗口/票据 | 清故障重试打开 `win_ui_prefix` 1 次、`KeyJ` 消费 1 次 | **通过** |
| `S6b` | **UI 阶段（`PostUpdate` 回滚已预备模态窗）** | `err=1`，`modal=0`，`ModalBarrierChangeCount=0->0`，`uiDepth=1`，Scene/Pres/Script 全回滚 | `kPresUiPostLow` 未发布 | 重试后 `win_ui_modal_post` 打开 1 次（`modal=1`）、`KeyJ` 消费 1 次 | **通过** |
| `S6c` | **UI 阶段（按钮点击动作 `PostUpdate` 回滚与精确单次重试）** | `ClickPointer(80,40)` 命中 `btn_probe`（`hit=1`）；失败步后 `pendingUiAfterRollback=1`（`RestoreStagedUiActionsOnRollback` 生效），`field0=29` 不变 | 失败步 0 业务副作用 | 重试步收到 `uiActions=1`（`field0=29->30, pendingUi=0`）；再下闲置步 `uiActions=0` | **通过** |
| `S7a` | **Presentation 阶段（Preflight 拒绝）**：Scene+UI 已预备后，未声明 NEF1 `0xDEAD0025` 在 `PreflightStagedPresentationCommands` 触发 `NotFound` | `err=1 code=2`，`uiDepth=1->1`、`kUuidPresPfTmp` 回滚、`field0` 恢复、`hash` 不变 | `presNodes=2->2`, `activeReceipts=4->4`, `kPresPfGoodLow` 未创建 | 去坏尾重试：`kPresPfGoodLow` 发布 1 次、`activeReceipts=4->6`、`KeyJ` 消费 1 次 | **通过** |
| `S7b` | **Presentation 阶段（`PostUpdate` 回滚已暂存表现批）** | `err=1`，`committed` 与 `hash` 不变，`kUuidPresPostTmp` 回滚 | `rolledBackPresBatches + 1`，`committedPresBatches`、`activeReceipts`、`activeTweenRoots` 全不变，`kPresPostLow` 未创建 | 重试提交 1 次，新增 1 精灵 + 1 补间 + 3 回执，`KeyJ` 消费 1 次 | **通过** |
| `S7c` | **Presentation 回执环恰好满载（64 槽）与超限隔离** | 填满至 `activeReceipts == 64` 后，同批提交 Gameplay（`field0 + 1`）+ 2 条表现指令：**权威模拟正常提交（`committed=19->20, field0=32->33`）** | 表现批在执行前整批拒绝（`overflowRej=0->2, presNodes=59->59, activeReceipts=64` 不损旧槽，`kPresOverflowRejectLow` 未创建） | 确认 4 条回执（`64->60`）后下一批表现正常发布（`60->62`） | **通过** |
| `S8` | **不可恢复回滚 → 世界隔离（`WorldQuarantined`）→ 显式快照恢复** | `OnFixedStepRollback` 中 `ImportState` 失败触发 `quarantined=1, hasRecErr=1`；后续步被 `InvalidState` 拦截（`committed` 不变） | 零部分提交 | `ApplyWorldSnapshot` 解除隔离，随后 `StepFixedTicks(1)` 正常提交 `+1` | **通过** |
| 退出清理 | `app.Shutdown()` + `dev.WaitIdle()` + `HeapAllocator` | `liveResources == 0`，`ActiveCount == 0`，`ActiveBytes == 0`，`InvalidDeallocationCount == 0` | 0 残留 | 干净退出 | **通过** |

### 轮次 3：`CORE-25-GATES-20261224-03`（仓库文档与脚本公共门禁）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-24`；运行号 `CORE-25-GATES-20261224-03`；执行者 `core-25` |
| 执行 | 1. `python -B scripts/check_docs.py` → 退出码 `0`（`OK 211 documents, 7 PRDs, 32 ADRs, 7 specs, 45 requirements, 45 scenarios, 45 tasks, 12 experiments, 461 execution units`）。<br>2. `python -B -m unittest discover -s scripts -p "test_*.py"` → 退出码 `0`（`Ran 122 tests in 29.004s OK`） |

---

## 分项判定与独立复核

按 [完成标准 15 项检查](../../docs/engineering/DEFINITION_OF_DONE.md) 逐项记录（无未经复核人确认的 N/A）：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | --- | --- |
| 01 功能 | 跨模块固定步正常提交串联 Input/Scene/Script/Time/UI/Presentation 及回执 | `CORE-25-R2D-20261224-01`（35 套件全绿）与 `CORE-25-PROBE-20261224-02`（`S1` 通过）；但 `S5d` 脚本提交震动未达外部接收器（`0` 次） | 失败 | 脚本震动提交断链归属 [CORE-09](CORE-09.md)（受 `high20-lead` `C22-1220-boundaries` 占锁阻塞）；合入 `e420c34` 后复测 `S5d` |
| 02 边界 | 33 触点输入上限、64 槽表现回执恰好满与超限、层级环、重名 UI 窗、未声明 NEF1、ADR-0012 零 STL 边界 | `CORE-25-PROBE-20261224-02`：`S2a`、`S3`、`S6a`、`S7a`、`S7c` 与 `dumpbin` `STL_SYMBOL_HITS=0` 全部通过 | 通过 | — |
| 03 错误 | 各阶段返回约定错误码（`OutOfCapacity`/`InvalidArgument`/`AlreadyExists`/`NotFound`/`InvalidState`）、忽略 `ErrorLatch` 仍中止、失败无副作用 | `CORE-25-PROBE-20261224-02`：Input/Scene/Script/UI/Presentation 全部通过；但 `S5b` `Stage::PostUpdate` 失败产生未回滚的时间状态副作用 | 失败 | `PostUpdate` 时间控制泄漏归属 [CORE-07](CORE-07.md)（受 `C22-1220-boundaries`/`C04-1220-scene` 占锁阻塞）；合入 `e420c34` 后复测 |
| 04 恢复 | 失败前后前缀一致、冻结输入与 UI 点击单次消费重试、迟到输入隔离、世界隔离后显式快照恢复 | `CORE-25-PROBE-20261224-02`：`S2a/b`、`S3`、`S4a/b`、`S5a`、`S6a/b/c`、`S7a/b/c`、`S8` 全部通过；但 `S5b`/`S5c`（`PostUpdate` 时间泄漏导致实时帧重试冻结为 `0` 步）失败 | 失败 | 核心阻塞项：依赖释放 `high20-lead` / `high20-scene` 历史占锁并合入 `wave13/rt-telemetry-feel` `e420c34` 后重跑 `S5b`/`S5c` |
| 05 生命周期 | 窗口预备取消、世界隔离与快照恢复、表现回执生命周期与 `Shutdown` 归零 | `CORE-25-R2D-20261224-01`（`nova_runtime_presentation_world_tests`、`TestC2205*`）与 `CORE-25-PROBE-20261224-02`（`S6a/b`、`S8`、`Teardown`）全部通过 | 通过 | — |
| 06 内存 | 退出零堆泄漏（`ActiveCount==0 && ActiveBytes==0 && InvalidDeallocationCount==0`）、零 GPU 残留 | `CORE-25-R2D-20261224-01` 与 `CORE-25-PROBE-20261224-02` 均实测 `count=0, bytes=0, invalidDeallocs=0, liveResources=0` | 通过 | 本轮未运行 Emscripten WASM ASan/UBSan 消毒档，待合入解阻后同批复测 |
| 07 并发 | 单线程与多线程（`workerThreadCount=0` vs `2`）下并行可见性/变换作业的固定步确定性与排空 | `CORE-25-R2D-20261224-01`：`TestWorkerThreadConfigAndDrain`（`0` vs `2` `worldMatch=1 visMatch=1 orderMatch=1`）通过；`probe_core25` 仅运行单线程 `workerThreadCount=0` | 未测 | `probe_core25` 逐段拒绝矩阵尚未在 `workerThreadCount > 0` 多线程下重复对照 |
| 08 性能 | 稳态固定步零堆分配（`steady_10_fixed_steps_allocs=0`） | `CORE-25-R2D-20261224-01` `TestC2202SceneSyncJobsAndVfxIntegration` 实测 `steady_10_fixed_steps_allocs=0`；未单跑大负载长稳帧耗分布 | 未测 | 完整帧预算与长稳性能分布归属同版工程复核与 `CORE-20` / `BUD-02..04` |
| 09 跨端 | Windows / Android / iOS / Web（WASM）四平台同输入逐段事务一致性 | 本轮仅在 Windows x64 MSVC Release（Null RHI）执行 | 未测 | 待解阻合入后补跑 Emscripten WASM `nova_runtime_2d_tests`、Web 宿主及移动端实测 |
| 10 正式集成 | 正式入口 `Runtime2DApp` + `IScriptWorldContext` + `UiWindowStack` + `PresentationBridge` 跨模块联调 | `probe_core25` 全程通过正式公共/桥接入口驱动，无绕过夹具；但 Time/Haptics 端到端接线受 5 项历史 `Review` 认领阻塞 | 阻塞 | 依赖释放 `C22-1220-sim`、`C22-1220-boundaries`、`C23-1220-diagnostics`、`C06-1220-scene-runtime-test`、`C04-1220-scene` 并合入 `e420c34` |
| 11 真实制品 | 仓外干净构建，留存修订、工具链、开关与可执行产物 SHA-256 | `CORE-25-R2D-20261224-01` 与 `CORE-25-PROBE-20261224-02` 均在 `%TEMP%\nova-core-25` 仓外独立构建并留存完整 SHA-256 | 通过 | 含 daScript 与正式宿主导出包（Web/Windows/Android/iOS）待合入后按 `C26-01` 同批构建验证 |
| 12 可观测性 | 按运行号完整留存各阶段 `committed`、`rolledBack`、`worldStateHash`、`failedStage`、`activeReceipts`、`overflowRej`、`hapticsWrites` 与时间观测 | `%TEMP%\nova-core-25\nova_runtime_2d_tests.log`、`input_tx.log`、`pres_world.log`、`probe\probe_core25.log` 全部留存 | 通过 | — |
| 13 自动化回归 | `nova_runtime_2d_tests` + `input_transaction` + `presentation_world` + `check_docs.py` + `scripts` 单测 | `CORE-25-R2D-20261224-01` 3 个引擎测试目标退出码均为 `0`（0 失败）；`CORE-25-GATES-20261224-03`：`check_docs.py`（`211 documents`）与 `scripts` 单测（`122/122 OK`）均退出码 `0` | 通过 | 待历史认领释放后，将 `probe_core25` 的 6 阶段逐段拒绝与单次重试矩阵合入 `test_runtime_2d.cpp` 常驻回归 |
| 14 兼容 | 零公共头/ABI 变更、严格遵守 ADR-0012 零 STL | 本轮仅交付证据文档，零引擎源码改动；`probe_core25.obj` 经 `dumpbin` 确认 `STL_SYMBOL_HITS=0` | 通过 | 合入 `e420c34` 时需按 `runtime_app.cpp` / `runtime_script_world.cpp` 改动重编全量 Runtime2D 消费者 |
| 15 独立复核 | 由实现者之外的复核人重跑测试与探针、核对 6 阶段结论与阻塞归因 | 待 `@rev-r3-sim` 独立复核 | 未测 | 交由 `@rev-r3-sim` 复核本证据记录、`b5680c0` 实测数据与 CORE-07/CORE-09 联动阻塞判定 |

### 独立复核记录

- 复核人：待填（`@rev-r3-sim`）
- 日期：待填
- 复现命令与运行号：待填
- 分项意见与结论：待填
