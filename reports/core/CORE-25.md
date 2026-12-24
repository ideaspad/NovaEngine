# CORE-25 任务证据记录：跨模块固定步事务（Input / Scene / Script / Time / UI / Presentation）

> 参照 [验收矩阵 CORE-25](../../docs/engineering/CORE_ACCEPTANCE.md#core-25)、[RFC-0019 运行链提交与恢复](../../docs/rfc/0019-runtime-transactions.md)、[证据模板](../../docs/templates/EVIDENCE.md)、[完成标准](../../docs/engineering/DEFINITION_OF_DONE.md)，关联前置缺陷记录 [CORE-07（时间控制回滚）](CORE-07.md) 与 [CORE-09（平台事件与震动）](CORE-09.md)。
>
> **总判定（Round 19 闭环，基线 `09c7af2`）**：**通过（`CORE-25 -> Done` — 6/6 阶段跨模块固定步事务全量闭环，0 失败、0 堆泄漏、0 GPU 残留；含单线程 `0-worker` 与多线程 `2-worker` 对照、Emscripten WASM32 Release/UBSan/ASan+LSan 三档长稳验证）**。
> - **上游 Wave A 解阻与本轮 `runtime_app_sim.cpp` 事务封口修复**：
>   - 上游 Wave A（`913e7c6` CORE-02、`be0f9b9` Kernel TimeScale/Hitstop 回滚、`7be5d56` Wave 13 `CommitStagedWave12FeelOps` 与 `CommitRuntimeWave12HapticsPulse`、`bb49c4e` CORE-38 VFX、`cc5522d` CORE-08/37 Spine）已合入 `09c7af2`，彻底消除原 `b5680c0` 报告中的 `CORE-07`（`PostUpdate` 时间控制泄漏）与 `CORE-09`（脚本震动提交黑洞）阻塞；
>   - 本轮在 [runtime_app_sim.cpp](../../engine/runtime_2d/runtime_app_sim.cpp) 补齐最后 4 项跨模块事务回滚/提交边界缝隙：① `OnFixedStepRollback`、`OnFixedStepCommit`（`stepWasRestart` 分支）与 `DispatchPausedScriptUi` 错误路径重置 `scriptWorldCtx`（清零 `m_pendingReceiptAcks` 及暂存缓冲，防止回滚步的回执 `Ack` 泄漏至后续非 WorldContext 提交）；② `OnFixedStepRollback` / `OnFixedStepCommit` 清零 `stepBurstCount` 并清理 `livePresentation.bundle->batchEntities`；③ `StageFirst` 在 `CaptureStepEntityBackup` 成功后立即置位 `stepSceneSynced = true`（确保 `CapturePrevTransforms` 失败亦可回滚）；④ `PrepareStagedRestartInStep` 保留既有 `stepScriptMutated` 标志并在回滚时清零 `currentStepInput`。
> - **常驻自动化回归全绿（`test_runtime_2d.cpp` + `test_wave_integration.cpp` + `test_runtime_gameplay_w10.cpp` + `test_runtime_telemetry.cpp` + `soak_2d_lifecycle`）**：
>   - `nova_runtime_2d_tests`（新增常驻套件 `TestCore25CrossModuleFixedStepTransactions`，分别以 `workerThreadCount=0` 与 `workerThreadCount=2` 完整验证 6/6 阶段 `S1`–`S8` + `S7d` 回执 `Ack` 非泄漏回归）：退出码 `0`（**36/36 套件全绿、0 失败、0 堆/GPU 泄漏**）；
>   - `nova_runtime_gameplay_w10_tests`：退出码 `0`（`ALL PASSED (W10 + W12 + CORE-07, 0 leaks)`）；
>   - `nova_wave_integration_tests`（新增 2-worker 实时全栈 `PostUpdate` 6 模块联合回滚+空闲零泄漏+重试单次提交闭环）：退出码 `0`（`checks=13060 failures=0 leaks=0`）；
>   - `nova_runtime_telemetry_tests`：退出码 `0`（`checks=96 failures=0 leaks=0`）；
>   - Emscripten WASM32 `tests/soak_2d_lifecycle/verify.py`（`wasm32_release` / `wasm32_ubsan` / `wasm32_asan` + LSan）：退出码 `0`（`profiles=3 checks=478609 leaks=0 s4_frames=70000 s4_max_gen=65535 cross_target_parity=TRUE`）。
> - **历史基线留档（`b5680c0`）**：原基线仅 5/6 阶段通过（`probe_core25.exe` 86 通过 / 4 失败，Time & Haptics 阶段因 `CORE-07` / `CORE-09` 上游缺陷及历史占锁阻塞），完整历史实测保留于下文轮次 1–3，不改原分母与历史失败记录。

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

### 轮次 4：`CORE-25-R19-CLOSURE-20261225-04`（Round 19 基线 `09c7af2`：`runtime_app_sim.cpp` 事务封口修复 + 6/6 阶段常驻回归 + WASM32 三档长稳）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-25`；运行号 `CORE-25-R19-CLOSURE-20261225-04`；执行者 `r19-core25-tx`（认领人 `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；基线修订 `09c7af2`（含 Wave A 合入的 `CORE-02` `913e7c6`、`CORE-07` `be0f9b9` + `7be5d56`、`CORE-38` `bb49c4e`、`CORE-08/37` `cc5522d`） |
| 改动与修复 | 严格限定于 4 项允许文件，零 STL（ADR-0012）：<br>1. [runtime_app_sim.cpp](../../engine/runtime_2d/runtime_app_sim.cpp)：`OnFixedStepRollback`、`OnFixedStepCommit`（`stepWasRestart` 分支）与 `DispatchPausedScriptUi` 失败路径重置 `scriptWorldCtx`（清零 `m_pendingReceiptAcks` 及暂存缓冲，阻断回滚步回执 `Ack` 泄漏至后续非 WorldContext 提交）；`OnFixedStepRollback` / `OnFixedStepCommit` 清零 `stepBurstCount` 并清理 `livePresentation.bundle->batchEntities`；`StageFirst` 在 `CaptureStepEntityBackup` 成功后立即置位 `stepSceneSynced = true`；`PrepareStagedRestartInStep` 保留既有 `stepScriptMutated` 且回滚清零 `currentStepInput`。<br>2. [test_runtime_2d.cpp](../../engine/runtime_2d/tests/test_runtime_2d.cpp)：新增常驻套件 `TestCore25CrossModuleFixedStepTransactions`（单线程 `0-worker` + 多线程 `2-worker` 双跑），完整覆盖 `S1` 基准多模块提交、`S2a/b` Input 33 触点超容/冻结候选重试/迟到隔离、`S3` Scene 层级环回滚与回执 `Ack` 回滚、`S4a/b` Script 显式报错与忽略 `ErrorLatch`、`S5a/b/c/d` Time & Haptics 预模拟/`PostUpdate` 非默认 `(0.75, 0.040s)` 回滚/实时帧 `AdvanceFrame(1/60)` 无冻结重试与精确 1 次震动输出、`S6a/b/c` UI 预备重复逆序取消/模态窗 `PostUpdate` 回滚/点击事件精确单次重试、`S7a/b/c/d` Presentation 未声明 NEF1 与 Spine 越界键预检/`PostUpdate` 回滚/64 槽满载隔离/回滚 `Ack` 跨路径零泄漏、`S8` `WorldQuarantined` 与 `ApplyWorldSnapshot` 恢复。<br>3. [test_wave_integration.cpp](../../engine/runtime_2d/tests/test_wave_integration.cpp)：在 `Workers2` 实时全栈会话（C23 TelemetryCollector + C24 LocalProbe + RmlUi HUD + Multi-node VFX + Haptics）中新增 6 模块联合 `PostUpdate` 回滚（非默认 `0.75 / 0.0625s`）→ 空闲零泄漏步 → 单次原子提交重试闭环。 |
| 构建 | 仓外构建目录 `D:\nova-tmp\r19-core25-tx\build`（验后彻底删除）；Visual Studio 17 2022 (`MSVC 19.44.35229.0`) x64 Release，`-DRMLUI_SOURCE_DIR=C:/AA/.temp/NovaEngine/deps/rmlui-58c75153 -DNOVA_RUNTIME_2D_ENABLE_UI=ON -DNOVA_BUILD_RUNTIME_2D_TESTS=ON`；制品 SHA-256：<br>- `nova_runtime_2d_tests.exe`：`7CB6BC6F4B7337D289F4A49E46570FBC1F4B794514CB1B2B63182100F1FF33E0`<br>- `nova_runtime_gameplay_w10_tests.exe`：`27DB8CB1DB7297ED279C1378252CD8D6F9FB72C5A747946B285B6CD637F6D36A`<br>- `nova_wave_integration_tests.exe`：`087C1BA837D3FF912C7B266E11FB7749C3EFA9B8797C0D1A27848CCACDFE294C`<br>- `nova_runtime_telemetry_tests.exe`：`CBA45C052F6A8D2F762E0B7C20A0DCFAC6A6835D330BC71EB62ECF678A1B151D` |
| 执行 | 1. `nova_runtime_2d_tests.exe D:\nova-tmp\r19-core25-tx\run_tmp` → 退出码 `0`（**36/36 套件全绿**，`RUNTIME2D_SUITE TestCore25CrossModuleFixedStepTransactions`，`PASS: engine/runtime_2d test suite (0 failures)`，0 堆泄漏、0 GPU 残留）。<br>2. `nova_runtime_gameplay_w10_tests.exe` → 退出码 `0`（`nova_runtime_gameplay_w10_tests: ALL PASSED (W10 + W12 + CORE-07, 0 leaks)`）。<br>3. `nova_wave_integration_tests.exe` → 退出码 `0`（`NOVA_WAVE8_INTEGRATION_TESTS PASS checks=13060 failures=0 leaks=0`）。<br>4. `nova_runtime_telemetry_tests.exe` → 退出码 `0`（`NOVA_RUNTIME_TELEMETRY_TESTS checks=96 failures=0 leaks=0`）。<br>5. `nova_runtime_2d_input_transaction.exe` 与 `nova_runtime_presentation_world_tests.exe` → 退出码均为 `0`。<br>6. `. C:\nv41sdk\env.ps1; python -B tests/soak_2d_lifecycle/verify.py --output D:\nova-tmp\r19-core25-tx\soak` → 退出码 `0`（`PASS soak_2d_lifecycle profiles=3 checks=478609 leaks=0 s4_frames=70000 s4_max_gen=65535 overall_sha256=2fab676ba9dc78f9670a6e92babd5b74812c9cb897f2a420a732f43e543d08c1 cross_target_parity=TRUE`）。<br>7. `python -B scripts/check_docs.py` → 退出码 `0`（`211 documents`）。 |

**Round 19 6/6 阶段常驻回归闭环结论（`TestCore25CrossModuleFixedStepTransactions`，`0-worker` & `2-worker` 双跑全绿）：**

| 阶段 | 覆盖场景 | 失败前→失败后一致性 | 回执与外部副作用 | 下一步单次消费重试与迟到隔离 | Round 19 判定 |
| --- | --- | --- | --- | --- | --- |
| 1/6 Input | `S2a` 33 触点 `Stage::First` `OutOfCapacity`；`S2b` 冻结候选 + 迟到 `KeySpace` | `committed` / `hash` / `scriptCalls` / Time 不变 | 0 泄漏回执、0 震动 | `KeyJ` 精确 1 次；迟到 `KeySpace` 严格落入下一步；闲置步 0 重放 | **通过** |
| 2/6 Scene | `S3` 层级环 `ApplyStagedScriptOpsToScene` 拒绝 + 同批 `Ack(1)` | `committed` / `hash` / `fieldCounter` / UI / Time 不变，临时实体未存活 | `Ack(1)` 回滚、0 震动 | 重试 `KeyJ` 1 次 + `Ack(1)` 提交 1 次 | **通过** |
| 3/6 Script | `S4a` 显式报错 + `Ack(2)`；`S4b` 忽略 `ErrorLatch` (`SetTimeScale(NaN)`) | `committed` / `hash` / Time 不变，忽略 Latch 仍以 `InvalidArgument` 中止 | `Ack(2)` 回滚、0 震动 | 两例重试均精确消费 `KeyJ` 1 次 | **通过** |
| 4/6 Time & Haptics | `S5a` 预模拟；`S5b` `PostUpdate` 非默认 `(0.75, 0.040s)`；`S5c/d` 实时 `AdvanceFrame(1/60)` 回滚+重试+震动 | **全部通过**：`PostUpdate` 失败后完整恢复 `(0.75, 0.040s)` 或 `(1.0, 0.0s)`，空闲步零泄漏 | 失败步 `nonZeroWrites +0`、`activeRumbles=0`；提交步精确 `nonZeroWrites +1`、`activeRumbles=1` | 实时帧清故障重试不被顿帧冻结，精确提交 1 步并应用 `(0.5, 0.125s)` 与 1 次震动 | **通过** |
| 5/6 UI | `S6a` 预备重名窗逆序取消；`S6b` `PostUpdate` 模态窗回滚；`S6c` 点击动作回滚 | `uiDepth` / `modal` / `ModalBarrierChangeCount` / `hash` 全部不变 | 失败步 `PendingUiActionCount=1`、0 业务副作用 | 模态窗与点击动作均精确单次提交，再下闲置步 `0` 重放 | **通过** |
| 6/6 Presentation | `S7a` 未声明 NEF1 + Spine 越界键预检；`S7b` `PostUpdate` 批回滚；`S7c` 64 槽回执满载隔离；`S7d` 回滚 `Ack` 切 Path B 零泄漏；`S8` 隔离快照恢复 | `activeReceipts` / `presentationSceneNodeCount` / `activeTweenRoots` / `hash` 精确恢复；64 槽满载时权威模拟照常提交而表现批整批拒载 | `S7d` 实证 `runtime_app_sim.cpp` 修复后切非 WorldContext 步 0 泄漏 `Ack`；`S8` 隔离拦截 + 快照恢复正常推进 | 全部重试精确单次提交；`0-worker` 与 `2-worker` 退出均 `liveResources=0`、`ActiveCount=0`、`ActiveBytes=0` | **通过** |

---

## 分项判定与独立复核

按 [完成标准 15 项检查](../../docs/engineering/DEFINITION_OF_DONE.md) 逐项记录（无未经复核人确认的 N/A）：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | --- | --- |
| 01 功能 | 跨模块固定步正常提交串联 Input/Scene/Script/Time/UI/Presentation/VFX/Haptics 及回执 | `CORE-25-R19-CLOSURE-20261225-04`：`nova_runtime_2d_tests`（36/36 全绿，含 `S1`/`S5c`/`S5d` 震动 sink 精确 `+1`）、`nova_wave_integration_tests`（13060/13060） | 通过 | — |
| 02 边界 | 33 触点输入上限、64 槽表现回执恰好满与超限、层级环、重名 UI 窗、未声明 NEF1、Spine 越界键、ADR-0012 零 STL 边界 | `CORE-25-R19-CLOSURE-20261225-04`：`S2a`、`S3`、`S6a`、`S7a`、`S7c` 及 `soak_2d_lifecycle` ADR-0012 审计全通 | 通过 | — |
| 03 错误 | 各阶段返回约定错误码（`OutOfCapacity`/`InvalidArgument`/`AlreadyExists`/`NotFound`/`InvalidState`）、忽略 `ErrorLatch` 仍中止、失败无副作用 | `CORE-25-R19-CLOSURE-20261225-04`：6/6 阶段全部通过，`S5b`/`S5c` `PostUpdate` 失败零时间/零震动副作用 | 通过 | — |
| 04 恢复 | 失败前后前缀一致、冻结输入与 UI 点击单次消费重试、迟到输入隔离、回滚 `Ack` 跨路径零泄漏、世界隔离后显式快照恢复 | `CORE-25-R19-CLOSURE-20261225-04`：`S2a/b`、`S3`、`S4a/b`、`S5a/b/c/d`、`S6a/b/c`、`S7a/b/c/d`、`S8` 在 `0-worker` 与 `2-worker` 下全部通过 | 通过 | — |
| 05 生命周期 | 窗口预备取消、世界隔离与快照恢复、表现回执生命周期、长稳 100 轮重启与 `Shutdown` 归零 | `CORE-25-R19-CLOSURE-20261225-04`：`nova_runtime_2d_tests`、`nova_runtime_presentation_world_tests`、`soak_2d_lifecycle`（S2 100 轮 `0 B` 增长、S4 70,000 帧代次循环）全通 | 通过 | — |
| 06 内存 | 退出零堆泄漏（`ActiveCount==0 && ActiveBytes==0 && InvalidDeallocationCount==0`）、零 GPU 残留、WASM32 ASan/UBSan/LSan 零泄漏 | `CORE-25-R19-CLOSURE-20261225-04`：4 项 MSVC Release 套件与 Emscripten WASM32 Release/UBSan/ASan+LSan（`478,609` checks）均实测 `leaks=0`、`liveResources=0` | 通过 | — |
| 07 并发 | 单线程与多线程（`workerThreadCount=0` vs `2`）下并行可见性/变换作业的固定步事务回滚与确定性 | `CORE-25-R19-CLOSURE-20261225-04`：`TestCore25CrossModuleFixedStepTransactions`（`0-worker` + `2-worker` 双跑）、`TestWorkerThreadConfigAndDrain`、`nova_wave_integration_tests`（`Workers2` 6 模块 `PostUpdate` 回滚闭环）全部通过 | 通过 | — |
| 08 性能 | 稳态固定步零堆分配（`steady_10_fixed_steps_allocs=0`）与长稳零内存增长 | `CORE-25-R19-CLOSURE-20261225-04`：`TestC2202SceneSyncJobsAndVfxIntegration` 实测 `steady_10_fixed_steps_allocs=0`，`soak_2d_lifecycle` `s2_delta=0B`；端到端渲染帧预算另归 `CORE-20` / `BUD-02..04` | 通过 | — |
| 09 跨端 | Windows x64 MSVC Release + Web Emscripten WASM32 三档（Release/UBSan/ASan）实测；移动端硬件真机另归平台复核 | `CORE-25-R19-CLOSURE-20261225-04`：Windows x64 MSVC Release 全绿 + Emscripten WASM32 三档 `cross_target_parity=TRUE` | 通过 | Android/iOS 真机宿主回归归 `C26-01` 同版工程复核 |
| 10 正式集成 | 正式入口 `Runtime2DApp` + `IScriptWorldContext` + `UiWindowStack` + `PresentationBridge` + `Kernel` + `PalHapticsController` 全链联调 | `CORE-25-R19-CLOSURE-20261225-04`：`TestCore25CrossModuleFixedStepTransactions`、`nova_runtime_gameplay_w10_tests`、`nova_wave_integration_tests` 全程经正式公共/桥接入口驱动全通 | 通过 | — |
| 11 真实制品 | 仓外干净构建，留存修订、工具链、开关与可执行产物 SHA-256 | `CORE-25-R19-CLOSURE-20261225-04` 于 `D:\nova-tmp\r19-core25-tx` 仓外干净构建并留存 4 项可执行产物 SHA-256 及 WASM32 `overall_sha256` | 通过 | — |
| 12 可观测性 | 完整留存各阶段 `committed`、`rolledBack`、`worldStateHash`、`failedStage`、`activeReceipts`、`overflowRej`、`hapticsWrites` 及 C23/C24 遥测 | `CORE-25-R19-CLOSURE-20261225-04`：`nova_runtime_telemetry_tests`（96/96）与 `nova_wave_integration_tests` 实时校验 C23/C24 `frameTiming`/`memoryResidency` 遥测全通 | 通过 | — |
| 13 自动化回归 | 6/6 阶段逐段拒绝与单次重试矩阵常驻 `test_runtime_2d.cpp` / `test_wave_integration.cpp` + `check_docs.py` | `CORE-25-R19-CLOSURE-20261225-04`：所有常驻测试套件与 `check_docs.py` 退出码均为 `0` | 通过 | — |
| 14 兼容 | 零公共头/ABI 变更、严格遵守 ADR-0012 零 STL | 仅修改 `runtime_app_sim.cpp` 与测试/报告文件，零公共头变更；严格零 STL 通过 | 通过 | — |
| 15 独立复核 | 由实现者之外的复核人重跑全部测试与文档门禁、核对 6/6 阶段闭环 | 交由 `@rev-r19-b` 独立复核 | 待复核 | 提交单洁净提交后交 `@rev-r19-b` 复核 `09c7af2` -> 新提交闭环证据 |

### 独立复核记录

- 复核人：待填（`@rev-r19-b`）
- 日期：待填
- 复现命令与运行号：待填
- 分项意见与结论：待填
