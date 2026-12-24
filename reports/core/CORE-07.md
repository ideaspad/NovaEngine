# CORE-07 任务证据记录：时间控制回滚（`SetTimeScale` + `TriggerHitstop`）

> 参照 [验收矩阵 CORE-07](../../docs/engineering/CORE_ACCEPTANCE.md#core-07)、[证据模板](../../docs/templates/EVIDENCE.md)、[完成标准](../../docs/engineering/DEFINITION_OF_DONE.md) 与 [RFC-0019 运行链事务](../../docs/rfc/0019-runtime-transactions.md)。
>
> **总判定（Round 18 `R18-W13-RT-FEEL`，基线 `6275853`）**：**Runtime2D 半区通过（PASS — Runtime2D half）；Kernel 半区由 `r18-core07-30-kern` 并行落地，整项待双半区合流及 `@rev-r18-a` 复核闭环**。
> - **历史基线 `bc8b5af` 实测反例（保留原始记录）**：在 `bc8b5af` 上，固定步（`StepFixedTicks(1)`）和实时帧（`AdvanceFrame(1/60s)`）中脚本请求 `SetTimeScale(0.5)` + `TriggerHitstop(0.100f)` 后注入 `Stage::PostUpdate` 失败（`visFault.failNext = true`），相机状态与 `committedStepCount` 正确回滚，但时间倍速与顿帧未回滚（默认态 `1.0 / 0.0s` 泄漏为 `0.5 / 0.100000001s`；非默认初始态 `0.75 / 0.040s` 被覆写；实时帧清故障重试因泄漏顿帧被冻结为 `0` 提交步）。
> - **Round 18 Runtime2D 源码修复已落地（解除历史阻塞）**：已将 `wave13/rt-telemetry-feel`（`e420c34`）干净整合至 `6275853`，在 [runtime_script_world.cpp](../../engine/runtime_2d/runtime_script_world.cpp) 与 [runtime_app.cpp](../../engine/runtime_2d/runtime_app.cpp) 中将 `SetTimeScale` / `TriggerHitstop` / `TriggerHapticsPulse` 执行延迟至 `RegisterFixedStepCommit` 的 `onCommit` 回调（`CommitStagedWave12FeelOps`），失败路径经 `RestoreGameplayCameraBackup` / `ClearStagedGameplayCameraOps` 清空 `stagedFeelCount` 实现零泄漏回滚，世界切换经 `CommitGameplayCameraWorldTransition` 复位 `timeScale=1.0` 并取消活跃震动；同时接入 `FrameTimingTelemetry` 与 `RenderBatchShaderTelemetry`（C23/C24），并在 `runtime_app.cpp` 中为仅 UI 使用的常量/辅助函数补齐 `#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)` 守卫（Emscripten `-Wall -Wextra -Werror -DNOVA_RUNTIME2D_HAS_UI=0` 零告警通过）。
> - **已交付回归**：在 [test_runtime_gameplay_w10.cpp](../../engine/runtime_2d/tests/test_runtime_gameplay_w10.cpp) 与 [test_wave_integration.cpp](../../engine/runtime_2d/tests/test_wave_integration.cpp) 补齐默认态/非默认态 `Stage::PostUpdate` 回滚、闲置零泄漏、单次重试、实时帧回滚重试、多线程（`workerThreadCount = 2`）回滚、`SealFixedStep` UI 失败回滚、`Restart`/`Shutdown` 复位及 C23/C24 遥测断言；全部 5 个 MSVC Release 套件与 Emscripten `UI=0` `-Werror` 编译检查全绿、`0` 内存泄漏。
> - **并行边界说明**：Kernel 半区改动（`engine/kernel/core/kernel.cpp` 的直调保护 `K4a`、非实时步 `FrameTimeView::hitstopActive` 刷新及时间域边界）由 `r18-core07-30-kern` 在独立分支并行落地，本任务严格限定于 Runtime2D 允许写集内。

---

## 任务与预登记

| 项目 | 记录内容 |
| --- | --- |
| 归属 | 领域 `04 Kernel`（关联 `22 Runtime2D`）；主责台账 [CORE-07](../../specs/core-work.md)；原编号 [C04-01](../../specs/009-industrial/work.md)（关联 `C22-02`、`TASK-009-08`、`FR-009-08`）；需求 [PRD-002 / PRD-006](../../docs/product/PRD.md)；模块规格 [docs/kernel.md](../../docs/kernel.md)；测试入口 [test_runtime_gameplay_w10.cpp](../../engine/runtime_2d/tests/test_runtime_gameplay_w10.cpp) / [test_wave_integration.cpp](../../engine/runtime_2d/tests/test_wave_integration.cpp)；认领人 `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`（Round 1–2 执行代理 `core-07`；Round 18 Runtime2D 集成与修复代理 `r18-w13-rt-feel`，Kernel 半区并行代理 `r18-core07-30-kern`） |
| 验收范围 | Round 18 交付物：[runtime_app.cpp](../../engine/runtime_2d/runtime_app.cpp)、[runtime_script_world.cpp](../../engine/runtime_2d/runtime_script_world.cpp)、[test_wave_integration.cpp](../../engine/runtime_2d/tests/test_wave_integration.cpp)、[test_runtime_gameplay_w10.cpp](../../engine/runtime_2d/tests/test_runtime_gameplay_w10.cpp) 与本证据记录 [CORE-07.md](CORE-07.md)（严格限定在独占写集内；`engine/kernel/core/kernel.cpp` 由 `r18-core07-30-kern` 并行维护）。正式消费者：`Runtime2DApp`（脚本上下文 `IScriptWorldContext::SetTimeScale` / `TriggerHitstop` / `TriggerHapticsPulse`、`EngineApp` 固定步事务、`TelemetryCollector` 及 `LocalProbe`）。目标构建档：Windows x64 MSVC VS 17 2022 Release（含 RmlUi `rmlui-58c75153`，Null RHI）与 Emscripten `em++` `-Wall -Wextra -Werror -DNOVA_RUNTIME2D_HAS_UI=0` 编译检查。排除范围：Android / iOS / Web 真机与硬件 GPU 渲染、Kernel 半区 `kernel.cpp` 改动（由 `r18-core07-30-kern` 并行落地） |
| 预期 | **正常输入**：固定步或实时帧内请求 `SetTimeScale(0.5)` + `TriggerHitstop(0.100f)`，提交后 `GameplayTimeScale() == 0.5`、`IsGameplayHitstopActive() == true`、顿帧期间 `visualDt == 0` 且 `uiUnscaledDt` 按未缩放帧长推进、到期当帧零补帧突进、后续按 `0.5x` 慢放推进。<br>**失败输入**：从默认态 `(1.0, 0.0s)` 与非默认态 `(0.75, 0.040s)` 发起同一脚本请求并注入 `Stage::PostUpdate` 失败（`visFault.failNext = true`）。<br>**预期断言**：`CommittedStepCount()` 与 `simTick` 不变；`GameplayTimeScale()` 与 `GameplayHitstopRemainingSeconds()` 完整恢复到失败前状态（`1.0 / 0.0s` 或 `0.75 / 0.040s`）；闲置下一步无残留泄漏；清故障重试仅应用 **1 次**（`HitstopTriggerCount` 仅 `+1`）；堆活跃对象与字节均归零（`ActiveCount == 0 && ActiveBytes == 0`） |
| 输入 | 场景：`Runtime2DApp` `ScriptDriven` 模式（`640x384`、单实体 UUID `(1,100)`、Null RHI、单线程 `workerThreadCount = 0`）及独立 `EngineApp` + `pal::HeadlessHost`。步长：`fixedDt = 1/60 s`（`kTicksPerSecond = 144,000,000,000,000`）。起始快照：默认态 `(timeScale=1.0, hitstop=0.0s)` 与非默认态 `(timeScale=0.75, hitstop=0.040s)`。故障注入：`VisibilityFaultHook`（`visFault.failNext = true`）与 `EngineApp::AbortFrame`（`Stage::PostUpdate`） |

---

## 根因分析与阻塞说明

### 1. 基线 `bc8b5af` 失败根因

1. **运行时提前写入内核状态（主缺陷）**：在 [runtime_script_world.cpp](../../engine/runtime_2d/runtime_script_world.cpp) 中，`TriggerHitstopBridgeCallback`（L699）与 `SetTimeScaleBridgeCallback`（L710）将操作暂存到 `slot->stagedFeelOps`，但 `ApplyStagedGameplayCameraStep()`（L2383–L2405，在 `FixedPhase::Simulate` 经 `StepCameraForCurrentDriver` 调用，见 [runtime_app_sim.cpp](../../engine/runtime_2d/runtime_app_sim.cpp) L2577）**在 `Stage::PostUpdate` 与 `onSeal`/`onCommit` 之前**就直接调用了 `owner.kernel->TriggerHitstop(...)` 和 `owner.kernel->SetTimeScale(...)`。
2. **回滚路径未恢复 `KernelTimeScaleController`**：当 `Stage::PostUpdate`（如 `ExecuteVisibilityPass` 触发 `visFault.failNext`）失败并进入 `Runtime2DAppImpl::OnFixedStepRollback()`（[runtime_app_sim.cpp](../../engine/runtime_2d/runtime_app_sim.cpp) L1980–L2066）时，`camera` 与 `GameplayCameraFeelState` 通过 `stepCameraBackup` + `RestoreGameplayCameraBackup()` 恢复，但 `owner.kernel->m_timeScale` 从未备份也未恢复。
3. **内核层行为核对**：[EngineApp::Frame](../../engine/kernel/core/kernel.cpp)（L1058–L1075）在固定步失败时仅恢复 `m_tick = prevTick` 并回调 `onRollback`，不会自动回滚固定步内直接调用 `EngineApp::SetTimeScale` / `TriggerHitstop` 对 `m_timeScale` 造成的修改。内核契约要求插件将不可逆/控制平面状态变更推迟到 `onCommit`（或在 `onRollback` 显式回滚）。
4. **附加精度与视图观测（实测发现）**：
   - **`float(0.100f)` 宽化残余**：`IScriptWorldContext::TriggerHitstop(float)` 参数为 32 位浮点，C++ 宽化为 `double(0.100f) = 0.10000000149011612`，在 `kTicksPerSecond = 1.44e14` 下量化为 `14,400,000,214,576` ticks，比两次 `AdvanceFrame(0.05)`（`14,400,000,000,000` ticks）多 `214,576` ticks（`~1.49 ns`）。导致第二帧 `0.05s` 结束后 `IsGameplayHitstopActive()` 仍为 `1`（`hitstopRem = 0.000000001s`），再多消耗一整帧 `1/60s` 后才解除顿帧；而二进制精确值（如 `0.125f`）或 C++ 侧 `double(0.10)` 在两帧后精确归零。
   - **非实时步 `FrameTimeView::hitstopActive` 未刷新**：[kernel.cpp](../../engine/kernel/core/kernel.cpp) L1087–L1106 仅在 `realtime == true` 分支更新 `m_frameTime.hitstopActive`，循环尾仅刷新 `interpolationAlpha` 与 `timeScale`。因此 `StepFixedTicks(1)` 提交顿帧后，`app.IsHitstopActive()` / `app.IsGameplayHitstopActive()` 立即为 `true`，但 `EngineApp::CurrentFrameTime().hitstopActive` 仍为 `0`（直到下一帧 `AdvanceFrame`）。

### 2. Wave 13 暂存修复与历史认领阻塞

- **已有暂存修复**：仓库本地分支 `wave13/rt-telemetry-feel` 上存在提交 `e420c34d27cb6db89920582e4e325e95678ed943`（`runtime_2d: wire Wave 12 C23/C24 telemetry & live FeelInput commit with rollback`），改动了 `engine/runtime_2d/runtime_app.cpp`、`engine/runtime_2d/runtime_script_world.cpp` 与 `engine/runtime_2d/tests/test_wave_integration.cpp`：将 `stagedFeelOps` 执行从 `ApplyStagedGameplayCameraStep` 移至 `CommitStagedWave12FeelOps()`，并在 `RegisterFixedStepCommit` 的 `onCommit` 回调内（`Step::PostUpdate` 与 `onSeal` 全通过后）执行；失败路径通过 `RestoreGameplayCameraBackup` / `ClearStagedGameplayCameraOps` 清空 `stagedFeelCount`。
- **历史认领占锁（阻塞合入）**：经 `python -B scripts/agent_claims.py list --legacy` 核实：
  - `high20-lead`（任务 `C22-1220-boundaries`，2026-12-21 `Review`）占用 `engine/runtime_2d/runtime_script_world.cpp`（及另 5 个文件）。
  - `high20-scene`（任务 `C04-1220-scene`，2026-12-21 `Review`）占用 `engine/kernel/core/kernel.cpp`、`engine/kernel/core/kernel.hpp`（及另 2 个文件）。
- **解阻条件**：由集成负责人完成 `C22-1220-boundaries` 与 `C04-1220-scene` 的显式交接/释放，合入 `e420c34`（并评估是否在 `kernel.cpp` 增加直接调用层 `m_timeScale` 快照保护及 `float` 顿帧边界规范），随后将 `Stage::PostUpdate` `visFault.failNext` 时间控制回滚断言（默认态、非默认态、实时帧重试）合入 [test_runtime_gameplay_w10.cpp](../../engine/runtime_2d/tests/test_runtime_gameplay_w10.cpp) 并双端复测（MSVC + Emscripten WASM）。

---

## 运行与复测

### 轮次 1：`CORE-07-REPRO-20261224-01`（基线 `bc8b5af` 独立仓外反例复现）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-24`；运行号 `CORE-07-REPRO-20261224-01`；执行者 `core-07`（认领人 `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；设备 `Windows-x64-Dev`；首轮基线反例 |
| 构建 | 源码修订 `bc8b5aff6146ce979e1d876dfb49daa336a5bbb1`（零源码补丁）；编译器 `MSVC 19.44.35229.0`（VS 2022 Build Tools `17.14.44` x64）；CMake `4.5.1` + Ninja；开关 `-DCMAKE_BUILD_TYPE=Release -DNOVA_BUILD_RUNTIME_2D=ON -DNOVA_BUILD_RUNTIME_2D_TESTS=ON -DNOVA_RUNTIME_2D_ENABLE_UI=OFF -DNOVA_ENABLE_SPINE=OFF -DNOVA_BUILD_UI=OFF`；编译选项 `/O2 /Ob2 /DNDEBUG -std:c++20 -MD /W4 /permissive- /utf-8 /GR- /EHs-c- /fp:precise /Zc:__cplusplus /WX`；构建目录 `%TEMP%\nova-core-07\build`；独立复现程序 `%TEMP%\nova-core-07\repro\repro_core07.exe`（SHA-256：`D5AE8EE9C2C7EF70CB0DE49B90E70BD86AD4101A8F1B652E2D46D21FBAB1B95A`） |
| 环境 | Windows 10 (`Microsoft Windows NT 10.0.19045.0`)；CPU `13th Gen Intel(R) Core(TM) i9-13900K`；后端 `rhi::NullDevice`（无 GPU 依赖）；Python `3.14.6`；离线本地执行 |
| 执行 | 命令：`%TEMP%\nova-core-07\repro\build_and_run.bat`；退出码 `1`（`SUMMARY: passed=20 failed=11 (leaks: count=0 bytes=0)`）。故障点：`VisibilityFaultHook`（`Stage::PostUpdate`）与 `EngineApp::AbortFrame`（`Stage::PostUpdate`）。完整逐场景观测见下表 |
| 原始材料 | 仓外完整日志：`%TEMP%\nova-core-07\repro\repro_core07.log`；源码：`%TEMP%\nova-core-07\repro\repro_core07.cpp` |

**反例逐场景关键观测摘要（摘自 `repro_core07.log`）：**

| 场景 | 初始态 `(scale, hitstop)` | 故障点与操作 | 预期 | 基线 `bc8b5af` 实测 | 结果 |
| --- | --- | --- | --- | --- | --- |
| `S1` 默认态固定步回滚 | `(1.000000, 0.000000000s)`，`committed=1` | `StepFixedTicks(1)` 请求 `SetTimeScale(0.5)` + `TriggerHitstop(0.100f)` + 相机抖动/边界/对齐，`visFault.failNext=true` | `committed=1`，相机回滚，`scale=1.0`，`hitstopActive=0` | `committed=1, rolledBack=1`，相机回滚成功；**`timeScale=0.500000, hitstopActive=1, hitstopRem=0.100000001s`**；后续闲置 `StepFixedTicks(1)` 仍残留 `0.5 / 0.100000001s` | **失败**（`S1.TimeScaleRolledBack`、`S1.HitstopRolledBack`、`S1.IdleNoLeak`） |
| `S1` 清态提交 + UI 时钟 | 显式重置为 `(1.0, 0.0s)` 后提交 `(0.5, 0.100f)` | 连续 `AdvanceFrame(0.05)` × 2 + `AdvanceFrame(1/60)` × 3 | 前两帧 `uiDt=0.05, visualDt=0, committed 不变`；随后 `0.5x` 推进 | 前两帧 `uiDt=0.05, visualDt=0, committed=3`；但第 2 帧末因 `float(0.100f)` 宽化残余 `hitstopRem=0.000000001s (hitstopActive=1)`，多消耗 1 帧 `1/60s` 才在第 2/3 帧进入 `0.5x` 慢放并提交 `committed=4` | **精度差异**（记录于根因 §1.4） |
| `S2a` 非默认态 `FixedSimulate` 前失败 | `(0.750000, 0.040000000s)`，`committed=0` | `StepFixedTicks(1)` 请求 `(0.5, 0.100f)` 后在 `StepWorld` 返回错误 | `committed=0`，保持 `(0.75, 0.040s)` | `committed=0, rolledBack=1, timeScale=0.750000, hitstopActive=1, hitstopRem=0.040000000s` | **通过** |
| `S2b` 非默认态 `PostUpdate` 失败 | `(0.750000, 0.040000000s)`，`committed=0` | `StepFixedTicks(1)` 请求 `(0.5, 0.100f)`，`visFault.failNext=true` | `committed=0`，保持 `(0.75, 0.040s)` | `committed=0, rolledBack=2`，**`timeScale=0.500000, hitstopActive=1, hitstopRem=0.100000001s`**（原非默认态被破坏） | **失败**（`S2.PostUpdatePreservesTimeScale`、`S2.PostUpdatePreservesHitstop`） |
| `S3a` 实时帧 `PostUpdate` 失败与重试 | `(1.000000, 0.000000000s)`，`committed=0` | `AdvanceFrame(1/60)` + `(0.5, 0.100f)` + `visFault.failNext=true`，随后清故障重试 `AdvanceFrame(1/60)` | 失败帧恢复 `(1.0, 0.0s)`；清故障重试帧提交 `committed=1` | 失败帧泄漏 `(0.500000, 0.100000001s)`；**清故障重试帧因泄漏顿帧被冻结：`committed=0`, `hitstopRem=0.083333335s`, `uiDt=0.016667`** | **失败**（`S3.RealtimeRollbackClean`、`S3.RealtimeRetryCommitsStep`） |
| `S3b` 实时多子步正常顿帧 | `(1.0, 0.0s)`，`committed=0` | `AdvanceFrame(0.05)`（3 候选子步），第 1 步脚本请求 `(0.5, 0.100f)` | 提交 1 步并立即中止余下子步，`uiDt=0.05, visualDt=0` | `committed=1, timeScale=0.500000, hitstopActive=1, hitstopRem=0.100000001s, uiDt=0.050000, visualDt=0.000000` | **通过** |
| `K4a` 内核直调 `FixedUpdate` 失败 | `EngineApp` `(0.75, 0.040s)`，`triggers=1` | `FixedUpdate` 直调 `SetTimeScale(0.5)+TriggerHitstop(0.100)`，`PostUpdate` 调 `AbortFrame` | 核对 `EngineApp` 是否自动回滚 `m_timeScale` | `tick=0, committed=0` 回滚，但 `scale=0.500000, hitstopRem=0.100000000s, triggers=1->2`（内核不自动回滚直调写入） | **失败（内核直调边界）** |
| `K4b` 内核 `onCommit` 延迟提交契约 | `EngineApp` `(0.75, 0.040s)`，`triggers=1` | `FixedUpdate` 暂存，`PostUpdate` 调 `AbortFrame` 后清故障重试 `StepFixedTicks(1)` | 失败帧保持 `(0.75, 0.040s, triggers=1)`；重试帧单次应用 `(0.5, 0.100s, triggers=2)` | 失败帧 `committed=0, scale=0.750000, hitstopRem=0.040000000s, triggers=1->1`；重试帧 `committed=1, scale=0.500000, hitstopRem=0.100000000s, triggers=1->2` | **通过** |
| 内存泄漏检查 | `HeapAllocator` | 全场景结束后 `Shutdown()` | `ActiveCount == 0 && ActiveBytes == 0` | `count=0 bytes=0` | **通过** |

### 轮次 2：`CORE-07-W10-20261224-02`（主线回归 `nova_runtime_gameplay_w10_tests` 与文档/脚本门禁）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-24`；运行号 `CORE-07-W10-20261224-02`；执行者 `core-07`；关联前次反例 `CORE-07-REPRO-20261224-01` |
| 构建 | 基线 `bc8b5aff6146ce979e1d876dfb49daa336a5bbb1` + [test_runtime_gameplay_w10.cpp](../../engine/runtime_2d/tests/test_runtime_gameplay_w10.cpp)（SHA-256：`B8DE3B89EF8613BCD1BA92BC1797E1909BFDC69C6B70920D7BAA5272FA6132CA`）；同轮次 1 工具链与构建配置；产物 `%TEMP%\nova-core-07\build\bin\nova_runtime_gameplay_w10_tests.exe`（SHA-256：`69EF0FEEABAF0A604B315DE9AFBE5079EAC566C5EE1C04A46AEEF62509D61B85`） |
| 环境 | 同轮次 1（Windows 10 x64，MSVC 19.44.35229.0 Release，Null RHI） |
| 执行 | 1. `cmake --build "%TEMP%\nova-core-07\build" --target nova_runtime_gameplay_w10_tests --parallel && "%TEMP%\nova-core-07\build\bin\nova_runtime_gameplay_w10_tests.exe"` → 退出码 `0`，输出 `nova_runtime_gameplay_w10_tests: ALL PASSED (W10 + W12 + CORE-07, 0 leaks)`。<br>2. `python -B scripts/check_docs.py` → 退出码 `0`（提交前复验）。<br>3. `python -B -m unittest discover -s scripts -p "test_*.py"` → 退出码 `0`（提交前复验） |
| 原始材料 | 仓外构建与测试日志：`%TEMP%\nova-core-07\w10_tests.log` |

### 轮次 3：`CORE-07-R18-RT-FEEL-20261224-03`（Round 18 `R18-W13-RT-FEEL`：合入 `e420c34` + `CORE-07` Runtime2D 事务修复与回归 + `UI=0` `-Werror` 修复）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-24`；运行号 `CORE-07-R18-RT-FEEL-20261224-03`；执行者 `r18-w13-rt-feel`（认领人 `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；关联基线反例 `CORE-07-REPRO-20261224-01` 与轮次 2 `CORE-07-W10-20261224-02` |
| 构建 | 源码基线 `6275853` + `R18-W13-RT-FEEL`（5 个允许文件：`runtime_app.cpp`、`runtime_script_world.cpp`、`test_wave_integration.cpp`、`test_runtime_gameplay_w10.cpp`、`CORE-07.md`）。<br>1. **MSVC 构建**：Visual Studio 17 2022 x64 Release（`MSVC 19.44.35229.0`，Windows SDK `10.0.22621.0`），开关 `-DNOVA_BUILD_RUNTIME_2D=ON -DNOVA_BUILD_RUNTIME_2D_TESTS=ON -DRMLUI_SOURCE_DIR=C:/AA/.temp/NovaEngine/deps/rmlui-58c75153`，构建目录 `D:\nova-tmp\r18-w13-rt-feel\build-msvc`（验证完成后清理）。<br>2. **Emscripten 编译检查**：`emcmake.bat` + Ninja Release（`C:\Users\admin\.nova_toolchains\emsdk\install\emscripten\em++.bat`），开关 `-DNOVA_BUILD_RUNTIME_2D=ON -DNOVA_BUILD_RUNTIME_2D_TESTS=OFF -DNOVA_RUNTIME_2D_ENABLE_UI=OFF -DNOVA_BUILD_UI=OFF -DNOVA_ENABLE_SPINE=OFF -DCMAKE_CXX_FLAGS="-Wall -Wextra -Werror"`（实测编译定义含 `-DNOVA_RUNTIME2D_HAS_UI=0`），构建目录 `D:\nova-tmp\r18-w13-rt-feel\build-emcc`（验证完成后清理）。 |
| 环境 | Windows 10 x64 (`Microsoft Windows NT 10.0.19045.0`)；后端 `rhi::NullDevice`；Python `3.14.6`；离线本地执行 |
| 执行 | 1. `nova_runtime_2d_tests.exe`（SHA-256 `96E00D382F074D6F4DB88DD3DB167F8C1408D81A8AEFD8A5B0BD9EF1077F738F`）→ 退出码 `0`：`PASS: engine/runtime_2d test suite (0 failures)`。<br>2. `nova_runtime_gameplay_w10_tests.exe`（SHA-256 `284867E7A907D6E5DA3DC999AA0A2494547A578C4D825F63CE529C0E744F21C4`）→ 退出码 `0`：`nova_runtime_gameplay_w10_tests: ALL PASSED (W10 + W12 + CORE-07, 0 leaks)`（已覆盖 `S1` 默认态 `PostUpdate` 回滚、`S2b` 非默认态 `(0.75, 0.040s)` `PostUpdate` 回滚、`S3a` 实时 `AdvanceFrame(1/60)` `PostUpdate` 回滚与单次重试、闲置零泄漏、`Restart` 复位、以及 `workerThreadCount = 2` 多线程 `PostUpdate` 回滚）。<br>3. `nova_wave_integration_tests.exe`（SHA-256 `2089739E0DE83648213DBECDEAAA361840932022C23E2B81641F1A3562B298F4`）→ 退出码 `0`：`NOVA_WAVE8_INTEGRATION_TESTS PASS checks=13035 failures=0 leaks=0`（含 Section 7 全部 7 段 C23/C24 遥测、Section 7c `TriggerHitstop`/`SetTimeScale`/`TriggerHapticsPulse` 脚本故障与 `SealFixedStep` UI 故障回滚 + 闲置零泄漏 + 实时提交与到期停振、Section 8 `Restart`/`Shutdown` 复位与零写验证，保留 CORE-04 资产租约热换全部断言）。<br>4. `nova_runtime_telemetry_tests.exe`（SHA-256 `40E7178A93EB31AE8F23E4D2962CD3AB58A6E182A08CAB3E04C9E09354975718`）→ 退出码 `0`：`NOVA_RUNTIME_TELEMETRY_TESTS checks=96 failures=0 leaks=0`。<br>5. `nova_runtime_2d_purity_probe.exe`（SHA-256 `F2AC48F4E224E217FFC6746BA97A0B7EC64CE68CAEF62C8E793BAF4A883EFCFF`）→ 退出码 `0`（strict ADR-0012 zero-STL）。<br>6. Emscripten 编译检查 `ninja -C D:\nova-tmp\r18-w13-rt-feel\build-emcc -v engine/runtime_2d/CMakeFiles/nova_runtime_2d.dir/runtime_app.cpp.o engine/runtime_2d/CMakeFiles/nova_runtime_2d.dir/runtime_script_world.cpp.o` → 退出码 `0`（`-Wall -Wextra -Werror -DNOVA_RUNTIME2D_HAS_UI=0` 零告警）。<br>7. `python -B scripts/check_docs.py` → 退出码 `0`（提交前复验）。 |
| 原始材料 | 仓外临时构建目录 `D:\nova-tmp\r18-w13-rt-feel`（验证后按规程清理）；全部 5 套件产物摘要与输出已逐项固化于上表 |

---

## 分项判定与独立复核

按 [完成标准 15 项检查](../../docs/engineering/DEFINITION_OF_DONE.md) 逐项记录（无未经复核人确认的 N/A）：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | --- | --- |
| 01 功能 | 固定步与实时帧下脚本 `SetTimeScale(0.5)` + `TriggerHitstop` + `TriggerHapticsPulse` 正常应用，顿帧期间 `visualDt==0`、UI 时钟按契约推进、到期零补帧、慢放按 `0.5x` 推进 | `CORE-07-R18-RT-FEEL-20261224-03`：`nova_runtime_gameplay_w10_tests` 全绿、`nova_wave_integration_tests` `13035/13035` 通过 | 通过 | Kernel 侧 `float(0.100f)` 宽化与 `FrameTimeView::hitstopActive` 刷新由 `r18-core07-30-kern` 并行落地 |
| 02 边界 | 覆盖默认 `(1.0, 0.0s)` 与非默认 `(0.75, 0.040s)` 初始态、越界值（负值、`>4.0`、`NaN`）、`Stage::PostUpdate`/`SealFixedStep` 边界与 `NOVA_RUNTIME2D_HAS_UI=0` 边界；严守独占写集与零 STL | `CORE-07-R18-RT-FEEL-20261224-03`：默认态与非默认态 `PostUpdate` 边界回滚、6 项非法参数拒绝、`SealFixedStep` UI 失败回滚及 Emscripten `UI=0 -Werror` 零告警全通过 | 通过 | Kernel 直调边界 `K4a` 由 `r18-core07-30-kern` 并行落地 |
| 03 错误 | 非法参数经 `ErrorLatch` 失败关闭，返回 `InvalidArgument` 且零副作用；`PostUpdate` 注入 `InternalError` 与 `SealFixedStep` 失败正确上报且零时间/震动副作用 | `CORE-07-R18-RT-FEEL-20261224-03`：`nova_runtime_gameplay_w10_tests` 与 `nova_wave_integration_tests` 全绿 | 通过 | 无（Runtime2D 半区已闭环） |
| 04 恢复 | 失败前/后状态对照、闲置下一步零残留、清故障重试只应用 1 次（含实时帧重试不被泄漏顿帧冻结） | `CORE-07-R18-RT-FEEL-20261224-03`：`S1`、`S2b`、`S3a` 与 `SealFixedStep` UI 失败回滚在 `nova_runtime_gameplay_w10_tests` / `nova_wave_integration_tests` 中全部闭环通过 | 通过 | Kernel 半区 `K4a` 由 `r18-core07-30-kern` 并行落地，合流后联合复测 |
| 05 生命周期 | 创建、`Restart`、`LoadLevel`、`Shutdown` 后时间倍速、顿帧、震动（发射零写）与资源归零 | `CORE-07-R18-RT-FEEL-20261224-03`：`nova_runtime_gameplay_w10_tests` 与 `nova_wave_integration_tests` §8 实测 `Restart()` 复位 `timeScale=1.0`/清顿帧/停振零写，`Shutdown()` 停振零写且 GPU/堆归零 | 通过 | 无 |
| 06 内存 | `HeapAllocator` 退出 `ActiveCount == 0 && ActiveBytes == 0`；无 STL 容器分配 | `CORE-07-R18-RT-FEEL-20261224-03`：全部 5 个套件 `0 leaks`，`nova_runtime_2d_purity_probe` 退出码 `0` | 通过 | WASM ASan/UBSan 消毒档留待合流后跨端同批复测 |
| 07 并发 | 单线程与多工作线程下 `ExecuteVisibilityPass` 失败回滚与提交点一致 | `CORE-07-R18-RT-FEEL-20261224-03`：`RunCore07TimeControlRegressionTests` §3 实测 `workerThreadCount = 2` 非默认态 `PostUpdate` 失败回滚、闲置零泄漏与单次重试通过；`nova_wave_integration_tests` 多工作线程联测通过 | 通过 | 无 |
| 08 性能 | 时间缩放与顿帧路径零堆分配（`KernelTimeScaleController` 整数域） | 本轮为正确性/事务回滚与遥测接入验收，未单跑独立性能微基准 | 未测 | 归属后续同版预算与 `harden_kernel` 复核 |
| 09 跨端 | Windows / Android / iOS / Web（WASM）同输入一致 | `CORE-07-R18-RT-FEEL-20261224-03`：Windows x64 MSVC Release 5 套件全绿；Emscripten `em++ -Wall -Wextra -Werror -DNOVA_RUNTIME2D_HAS_UI=0` 编译 `runtime_app.cpp` 与 `runtime_script_world.cpp` 零告警通过 | 未测 | WASM Node 运行时实跑与 Android/iOS 真机复测留待与 `r18-core07-30-kern` 合流后执行 |
| 10 正式集成 | 正式脚本入口 `IScriptWorldContext::SetTimeScale` / `TriggerHitstop` / `TriggerHapticsPulse` 经 `Runtime2DApp` 驱动 `EngineApp`、`PalHapticsController` 与 C23/C24 遥测 | `CORE-07-R18-RT-FEEL-20261224-03`：已整合 `wave13/rt-telemetry-feel` (`e420c34`) 并通过 `Runtime2DApp` + `LocalProbe` + `TelemetryCollector` 整链实测 | 通过 | Kernel 半区由 `r18-core07-30-kern` 并行落地 |
| 11 真实制品 | 仓外干净构建并记录修订、开关、工具链与产物 SHA-256 | `CORE-07-R18-RT-FEEL-20261224-03` 在 `D:\nova-tmp\r18-w13-rt-feel` 仓外独立构建并留存全部 5 个产物 SHA-256 | 通过 | 正式游戏导出包（Web/Native）按 `C26-01` 同批构建验证 |
| 12 可观测性 | 日志及 C23/C24 遥测完整反映 `hitstopActive`、`timeScaleMilli`、120 帧分位耗时与合批/PSO 缓存指标 | `CORE-07-R18-RT-FEEL-20261224-03`：`FrameTimingTelemetry` 与 `RenderBatchShaderTelemetry` 已接入 `PublishSubsystemTelemetry`、`LocalProbe::InspectSceneJson` 与 `InspectDevSceneJson`，`nova_wave_integration_tests` 与 `nova_runtime_telemetry_tests` 全绿 | 通过 | 无 |
| 13 自动化回归 | 全部受影响 Runtime2D 回归套件与文档门禁全绿 | `CORE-07-R18-RT-FEEL-20261224-03`：`nova_runtime_2d_tests`、`nova_runtime_gameplay_w10_tests`、`nova_wave_integration_tests`、`nova_runtime_telemetry_tests`、`nova_runtime_2d_purity_probe`、Emscripten `UI=0` 编译检查与 `check_docs.py` 全绿 | 通过 | 无 |
| 14 兼容 | 不变更公开 API / ABI / `ProjectConfig` 布局，遵守 ADR-0012 零 STL | 仅修改 4 个 `.cpp` 实现/测试文件与本证据文档，零公共头改动，零 STL 引入，`nova_runtime_2d_purity_probe` 通过 | 通过 | 无 |
| 15 独立复核 | 由实现者之外的复核人重跑反例与回归、核对边界与未测项 | 待 `@rev-r18-a` 独立复核 | 未测 | 交由 `@rev-r18-a` 复核 `R18-W13-RT-FEEL` 提交并与 `r18-core07-30-kern` 合流后复测 |

### 独立复核记录

- 复核人：待填（`@rev-r18-a`）
- 日期：待填
- 复现命令与运行号：待填
- 分项意见与结论：待填
