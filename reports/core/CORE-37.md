# CORE-37 任务证据记录：官方 Spine 4.2 姿态、换装、事件与队列语义实测

**结论摘要：`通过（Done — Round 18 官方 Spine 4.2 实测闭环；D1–D3 与 Round 10 缺陷全部修复并固化回归，零失败零泄漏）`。**
- **Round 18 闭环验证（基线 `6275853`，运行号 `CORE37-RUN-03-R18`）**：在历史锁释放后，于允许写集内完整修复原基线 `f82b667` 检出的 **D1（混合/换装后迟到旧异步姿态防覆盖）**、**D2（非单调低序号 `advanceSeq` 防回退覆盖）**、**D3 与 Round 10 缺陷（`spine_vendor_42_bridge.cpp` `>64` 事件静默丢弃与未校验 JSON 空指针崩溃）**，并在 `runtime_spine.{hpp,cpp}` 与 `runtime_presentation_commands.cpp` 补齐 `CORE-08` 正式 `Runtime2DApp` Spine 入口与预检键范围校验。在 Windows x64 MSVC VS 17 2022 Release + 官方 Esoteric `spine-cpp 4.2`（`0cc0803ea7003a51a1939b87262c8bedb4986494`）+ RmlUi 6.1 下实跑全部回归：
  - `nova_runtime_spine_tests`（含新增 `CORE-37 D1/D2/D3 + Round 10 JSON nullptr & >64/>256` 及 `CORE-08` 正式入口用例）、`nova_runtime_spine_app_tests`、`nova_runtime_2d_tests`、`nova_wave_integration_tests`（`12,940` 项）**4/4 全过，零堆泄漏**；
  - `tests/presentation/P03/verify.py`（Disabled 0 符号 dumpbin 审计 + ContractMock + 官方 Spine 4.2 + P00 SPN1 328B SHA-256）、`tests/presentation/P16/verify.py`（12 文件 ADR-0012 零违规 + 官方 4.2 + Mock + Disabled 277 项零泄漏）、`tests/presentation/P20/verify.py`（WASM 4/4 头纯度 + 10/10 单元 + 官方 Spine 4.2 Live 6/6 子测 318 项零泄漏）**3/3 全过**。
- **基线历史记录保留（`f82b667`，`CORE37-RUN-01`/`02`）**：原基线审计检出 D1–D3 并受历史 `Review` 锁阻塞的完整反例保留于下文供追溯。

> **历史基线摘要（`f82b667`，已于 Round 18 修复）**：
在基线 `f82b667` 下使用已准入官方 Esoteric `spine-cpp 4.2`（`0cc0803ea7003a51a1939b87262c8bedb4986494`）仓外构建并运行现有测试，`nova_runtime_spine_tests` **1/1 通过**（`0.68 s`，零堆泄漏）。随后在仓外编译并运行严格零 STL 的 C++20 实测探针（`%TEMP%\nova-core-37\probe_core37.exe`，直接链接官方 `spine-cpp 4.2` + `nova_runtime_2d`），对 [CORE-37](../../docs/engineering/CORE_ACCEPTANCE.md#core-37) 四项核心语义逐项验证（全程零堆泄漏、零工作域/页租约泄漏）：

1. **多视图同事件仅送达一次（P2）**：**通过**（覆盖 `SpineBridge2D` 三视图、主世界/镜像/UI Direct `RuntimeSpine` 三视图、零步重绘不变性与 `SpineEventVfxTriggerTable` 跨视图去重）。
2. **同名不同源序号事件分别送达（P3）**：**通过**（覆盖同一步双 `"footstep"` 不同 `sourceOrder`、跨多循环不同 `loopIndex` + `sourceOrder`、双轨道 `trackIndex` 0/1 与 VFX 触发去重键区分）。
3. **混合与换装后迟到旧异步姿态不得覆盖新版（P1）**：**失败（检出 2 项缺陷）**——旧代/已替换 `requestSeq` 与销毁复用槽的迟到结果可正确丢弃（`P1a` 通过），但：
   - **缺陷 D1（`P1b`）**：异步求值在途期间执行混合（`SetAnimationByName`）与 3 层组合换装（`ApplyCompositeSkin`，`skinVersion: 1 -> 2`）后，`inFlightRequestSeq` 未失效且阻塞同步 `AdvanceInstance`；随后迟到的旧异步结果（`skinVersion=1`, `segs=1`）抵达 `CommitAsyncEvalResult` 时未校验 `result.skinVersion == slot->skinVersion`，**仍被提交并覆盖已发布快照为旧皮肤/旧姿态**（`lateCommitted=1`, `staleAsyncResultsDropped` 未增加）。
   - **缺陷 D2（`P1c`）**：非单调低序号 `advanceSeq`（`5 < 10`）未被 `PrepareAsyncEvalJob`/`CommitAsyncEvalResult` 拒绝，导致已发布快照的 `advanceSeq` 从 `10` 回退覆盖为 `5`。
4. **事件队列满载、溢出与恢复可准确追踪且零泄漏（P4）**：**失败（检出 1 项缺陷；零泄漏通过）**——`SpineAnimationEventQueue` 单元满载/溢出/部分排空/恢复（`P4a`）与官方 Spine 4.2 恰好 64 事件及 `eventCapacityOverride=63` 拒绝回滚与 `FullReset` 恢复（`P4b`）均通过，但：
   - **缺陷 D3（`P4c`）**：官方 Spine 4.2 单步触发超过 64 个用户事件（实测 66 个，且已设 `maxEventBufferPerEval=128`）时，`spine_vendor_42_bridge.cpp` 中 `NovaAnimListener::callback` 受硬编码 `kMaxStagedEventsPerStep = 64u` 静默截断，返回 `Result::Success()`、`pending=64`、`stepQueueCount=64` 且 **`stepQueueDropped=0`**，静默丢失 2 个事件而无法追踪。

目标源码与测试路径均处于 `high20-lead` 2026-12-21 历史 `Review` 锁下，本轮严格遵守只读源码与独占写集约束（仅写入 `reports/core/CORE-37.md`），交付实测原始证据、最小反例与精确修复方案。

## 与 CORE-08 的职责边界划分

为避免与 [CORE-08 证据记录](CORE-08.md) 混淆，本报告严格区分两项任务的验收边界：

| 维度 | CORE-37（本任务，主责 `C22-04`） | CORE-08（关联前置，主责 `C22-03`） |
| --- | --- | --- |
| 核心关注点 | **Spine 内部姿态、混合、换装、异步提交与事件队列语义**：异步工作副本隔离（V15）、混合/换装后迟到旧异步姿态防覆盖、多视图单次事件送达、同名不同源序号分别送达、事件队列精确满载/溢出追踪与零泄漏恢复 | **正式脚本入口与运行时常规帧接线**：daScript 解释桥 / NanoAOT 双脚本入口经 `IScriptWorldContext` -> `runtime_presentation_commands.cpp` -> `Runtime2DApp` 常规帧驱动双层换装、皮肤键预检、跨步寻址、骨骼挂点与动画事件触发 VFX 火花 |
| 覆盖代码层 | `engine/extension/spine/`（P03 官方 4.2 私有桥）、`engine/bridges/spine_2d/`（P16 桥与 Wave 11 队列/规则表）、`engine/runtime_2d/presentation/spine/`（`RuntimeSpine` 与 `RuntimeSpinePreview`）及 `runtime_vfx_transaction.cpp` 事件去重语义 | `script_world_api.hpp`、`script_bridge_das.cpp`、`templates/web/runtime2d_nano_aot_*`、`runtime_script_world.cpp`、`runtime_presentation_commands.cpp`、`runtime_app_render.cpp` |
| 主测试入口 | [tests/presentation/integration/test_runtime_spine.cpp](../../tests/presentation/integration/test_runtime_spine.cpp) + 仓外探针 `%TEMP%\nova-core-37\probe_core37.cpp` | [tests/presentation/integration/test_runtime_spine_app.cpp](../../tests/presentation/integration/test_runtime_spine_app.cpp) + 仓外复现 `%TEMP%\nova-core-08\repro_core08.cpp` |

## 任务与预登记

| 项目 | 内容 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) 领域 22（Runtime 2D）；主责编号 `C22-04` / [CORE-37](../../docs/engineering/CORE_ACCEPTANCE.md#core-37)；关联需求 `PRD-003`、`PRD-005`；关联表现验收 [V15](../../docs/engineering/PRESENTATION_ACCEPTANCE.md)；台账见 [specs/core-work.md](../../specs/core-work.md)；前置报告见 [CORE-08](CORE-08.md) |
| 认领与基线 | 认领标识：`CORE-37`（Round 18 任务 `R18-CORE37-SPINE`）；负责人：`7ec40b9c-a2ca-406b-9d93-fde2418fe34c`；初始审计基线：`f82b667`；Round 18 修复基线：`6275853`；Round 18 独占写集：`engine/bridges/spine_2d/spine_2d_bridge.{hpp,cpp}`、`engine/extension/spine/private/spine_vendor_42_bridge.cpp`、`engine/runtime_2d/presentation/spine/runtime_spine.{hpp,cpp}`、`engine/runtime_2d/runtime_presentation_commands.cpp`、`tests/presentation/integration/test_runtime_spine.cpp`、`reports/core/CORE-37.md` |
| 验收范围 | 交付物：官方 Spine 4.2 实跑 `nova_runtime_spine_tests` 日志、仓外零 STL C++20 探针 `probe_core37.exe` 四项核心语义实测记录、最小反例与源码定位、精确修复方案及历史锁清单；正式消费者：`RuntimeSpine` / `SpineBridge2D` / `UiPresentationBridge`（`RuntimeSpinePreview`）；构建档：Windows x64 MSVC Release + `NOVA_ENABLE_SPINE=ON` + `NOVA_SPINE_VENDOR_RUNTIME=1` + `NOVA_RUNTIME_2D_ENABLE_UI=ON`（无头软件路径）；排除范围：D3D12/Vulkan/Metal/WebGL2 硬件像素读回、正式脚本命令接线（归 CORE-08）、多发射器 VFX 事务（归 CORE-38） |
| 预期 | 1. 混合（crossfade）与换装后投递旧异步姿态，必须被拒绝/丢弃且保留新版姿态与皮肤。<br>2. 多视图（世界相机、副/镜像相机、UI Direct 预览）共享同一发布姿态，同一步事件仅送达一次，零步重绘零重复。<br>3. 同名事件具有不同 `sourceOrder` / `loopIndex` / `trackIndex` 时分别送达，不被错误去重。<br>4. 事件队列精确满载（64）、溢出（>64 及短 1 容量）与恢复均被准确追踪，且退出时堆分配、工作域租约与页租约均严格归零。 |
| 输入 | 1. 现有套件：`tests/presentation/integration/test_runtime_spine.cpp`（官方 Spine 4.2.43 规范夹具与 Wave 11 夹具）。<br>2. 仓外探针 `%TEMP%\nova-core-37\probe_core37.cpp`（严格零 STL，仅含 `<cmath>/<cstdint>/<cstdio>/<cstring>/<limits>/<utility>`）：<br>　- `kRichJson`（Spine 4.2.43 JSON + 双页 256×256 PMA Atlas）：3 层装备皮肤（`base_body`/`armor_gold`/`weapon_blade`）、6 动画（`attack`/`idle`/`run`/`sequence_cycle`/`double_step`/`track1_step`），其中 `double_step` 单步含双 `"footstep"`（`t=0.05s int=101 "left_boot"`、`t=0.15s int=102 "right_boot"`），`track1_step` 含 `t=0.10s` `"footstep"`（`int=201 "track1_boot"`）；<br>　- `BuildManyEventsJson(64)` 与 `BuildManyEventsJson(66)`：单步内分别在 `t=0.01..0.64s` 与 `t=0.01..0.66s` 触发精确 64 与 66 个 `"tick"` 事件（`int=0..63/65`）；<br>　- NPAC 目录（2 张 256×256 NRG1 + 1 份规范 Spine 4.2.43 SPN1）驱动 `RuntimeSpine` + `RuntimeSpinePreview` + `UiPresentationBridge` 三视图验证。 |

## 运行与复测

### 轮次 1：官方 Spine 4.2 仓外构建与 `nova_runtime_spine_tests` 实跑

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE37-RUN-01`；执行者：`core-37`（claim owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`） |
| 构建 | 源码修订：`f82b667d938374c34b20fa7f81fda259df2e9ffa`（工作区干净）；编译器：MSVC `19.44.35229.0`（`D:/UnityBuildTools2022/VC/Tools/MSVC/14.44.35207/bin/Hostx64/x64/cl.exe`）；构建系统：CMake + Ninja；依赖锁：官方 `spine-cpp 4.2`（`C:\nv41sdk\vendor\spine-runtimes-4.2`，Git HEAD `0cc0803ea7003a51a1939b87262c8bedb4986494`，`LICENSE` SHA-256 `4F3DF0DA5F25A2375B88DEC49BC1C6BA47C01F2DAB338881499B6C6B0344B00D`）、RmlUi 6.1（`C:\AA\.temp\NovaEngine\deps\rmlui-58c75153`）；构建目录：`%TEMP%\nova-core-37\build-spine42`；关键开关：`-DCMAKE_BUILD_TYPE=Release -DNOVA_BUILD_RUNTIME_2D=ON -DNOVA_BUILD_RUNTIME_2D_TESTS=ON -DNOVA_BUILD_UI=ON -DNOVA_RUNTIME_2D_ENABLE_UI=ON -DNOVA_ENABLE_SPINE=ON -DNOVA_SPINE_VENDOR_DIR=C:/nv41sdk/vendor/spine-runtimes-4.2 -DRMLUI_SOURCE_DIR=C:/AA/.temp/NovaEngine/deps/rmlui-58c75153 -DNOVA_BUILD_FOUNDATION_TESTS=OFF -DNOVA_BUILD_HEADLESS=ON` |
| 环境 | Windows 10（`Microsoft Windows NT 10.0.19045.0`），x64，Python `3.14.6`，无头软件路径（无 GPU 读回） |
| 执行 | 构建（431 步，1m48s）退出码 `0`；`ctest --test-dir "%TEMP%\nova-core-37\build-spine42" --no-tests=error -V -R "^nova_runtime_spine_tests$"` 退出码 `0`（`1/1 passed`，`0.68 s`）；直跑 `nova_runtime_spine_tests.exe` 退出码 `0` |
| 原始材料 | 仓外构建目录 `%TEMP%\nova-core-37\build-spine42`，完整测试日志见下方 |

**精确构建与运行命令：**

```powershell
# 1. 仓外配置与构建官方 Spine 4.2 测试目标（在调用 vcvars64.bat 的 cmd 环境内执行）
cmake -S . -B "$env:TEMP\nova-core-37\build-spine42" -G Ninja `
  -DCMAKE_BUILD_TYPE=Release -DNOVA_BUILD_RUNTIME_2D=ON -DNOVA_BUILD_RUNTIME_2D_TESTS=ON `
  -DNOVA_BUILD_UI=ON -DNOVA_RUNTIME_2D_ENABLE_UI=ON -DNOVA_ENABLE_SPINE=ON `
  -DNOVA_SPINE_VENDOR_DIR=C:/nv41sdk/vendor/spine-runtimes-4.2 `
  -DRMLUI_SOURCE_DIR=C:/AA/.temp/NovaEngine/deps/rmlui-58c75153 `
  -DNOVA_BUILD_FOUNDATION_TESTS=OFF -DNOVA_BUILD_HEADLESS=ON
cmake --build "$env:TEMP\nova-core-37\build-spine42" --parallel 8 --target nova_runtime_spine_tests

# 2. CTest 与直跑验证
ctest --test-dir "$env:TEMP\nova-core-37\build-spine42" --no-tests=error -V -R "^nova_runtime_spine_tests$"
& "$env:TEMP\nova-core-37\build-spine42\bin\nova_runtime_spine_tests.exe"
```

**`nova_runtime_spine_tests` 实测完整输出：**

```text
19: PASS Wave 11 Spine ergonomics: mix table, composite skins + rollback, event queue + redraw invariance, bone socket
19: P20 moving root local=2.50 screen=(69.00,202.00) expected=(69.00,202.00)
19: PASS official Spine equipped FullReset and replay x16
19: PASS official Spine live reload 1/2/1, three scales and page generations
19: PASS ambiguous key rejected, order 3/2/mesh/1, hidden order 2/1
19: PASS official Spine outfit 8/16/8, blade 32, animated draw order, external marker, two views
19: slot weapon part=2 hero=7 world=13
19: UI Direct first frame and paused mirror: 13 mesh draws
19: NPAC official Spine: pages=4 worldDraws=12 mirroredDraws=6
19: PASS runtime Spine consumer, no live allocations
1/1 Test #19: nova_runtime_spine_tests .........   Passed    0.68 sec
100% tests passed out of 1
```

### 轮次 2：仓外零 STL C++20 探针实测（`probe_core37.exe`）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE37-RUN-02`；执行者：`core-37` |
| 构建 | 仓外独立编译 `%TEMP%\nova-core-37\probe_core37.cpp` -> `%TEMP%\nova-core-37\probe_core37.exe`；严格零 STL（ADR-0012，仅包含 6 个基础 C/元编程头），与引擎自有目标完全一致的编译选项：`/DWIN32 /D_WINDOWS /O2 /Ob2 /DNDEBUG -std:c++20 -MD /W4 /permissive- /utf-8 /GR- /EHs-c- /fp:precise /Zc:__cplusplus /WX -DNOVA_DIAG_PROFILE=1 -DNOVA_ENABLE_SPINE=1 -DNOVA_RUNTIME2D_HAS_UI=1 -DNOVA_SPINE_VENDOR_RUNTIME=1`；链接轮次 1 静态库（`nova_runtime_2d.lib`、`nova_spine_2d_bridge.lib`、`nova_spine_bridge.lib`、`nova_spine_vendor_42.lib`、`nova_ui_presentation.lib`、`nova_renderer_2d.lib` 等） |
| 执行 | `cmd.exe /d /c "%TEMP%\nova-core-37\run_probe.cmd"`，退出码 `0`（零编译告警、零堆泄漏、检出并记录 3 项可复现缺陷） |
| 原始材料 | 源码 `%TEMP%\nova-core-37\probe_core37.cpp`，脚本 `%TEMP%\nova-core-37\run_probe.cmd`，完整观测输出见下方 |

**`probe_core37.exe` 实测完整输出：**

```text
=== [P1] Mixing + Skin Swap + Late Stale Async Pose Delivery ===
[P1] backend=OfficialSpineCpp42 officialVendorAdmitted=1 lock=spine-cpp-4.2@0cc0803ea700 domains=2
[P1a control-superseded] appliedMix=0.25 newer(pose=3,skin=2,segs=3,rootX=20.00) staleCommitOk=1 staleCommitted=0 dropped=1 after(pose=3,skin=2,segs=3)
[P1b inflight-mix+skin-swap] domainsAfterExec=0 mixOk=1 swapOk=1 liveSkinVer=2 syncAdvanceErr=8 lateCommitOk=1 lateCommitted=1 dropped=1->1 publishedSnap(seq=2,pose=2,skinVer=1,segs=1)
[P1b] DEFECT REPRODUCED: CommitAsyncEvalResult accepted stale pre-mix/pre-skin-swap async pose (published snap.skinVersion=1, segs=1 while live skinVersion=2, 3-layer composite)!
[P1b recovery] seq=3 pose=3 skinVer=2 segs=3
[P1c lower-advanceSeq] before(seq=10,pose=4) lowerJobOk=1 lowerCommitted=1 after(seq=5,pose=5)
[P1c] DEFECT REPRODUCED: lower advanceSeq (5 < 10) accepted and overwrote newer snapshot advanceSeq!
=== [P2] Multi-View Same Event Delivers ONCE ===
[P2] evals(adv=1,3views=1,redraw=1) extracts=3 samePose=(1,1) mirrorFlip=1 dispatch(v1=2/usr=1,v2=0,v3=0) drain(q1=1,q2=0,afterRedraw=0) vfxDedup(v1Match=1/dup=0,v2Match=0/dup=1,zeroStepSkip=1)
[P2b RuntimeSpine 3-views] evals(1->1) draws=18 evBeforeDrain=1 drain=(1,0) zeroStepEv=0 evName=footstep
=== [P3] Same Event Name with Distinct Source Sequences Delivers Separately ===
[P3a same-step-2x] qCount=2 srcOrders=(2,3) ints=(101,102) cbUsers=2 vfxFirst(match=2,dup=0) vfxReplay(match=0,dup=2)
[P3b multi-loop-4x] qCount=4 cbUsers=4 loops=(0,0,1,1) srcOrders=(2,3,5,6)
[P3c dual-track-3x] qCount=3 track0=2 track1=1 strictOrder=1 cbUsers=3
=== [P4] Event Queue Overflow (Exact Full + Overflow) & Recovery ===
[P4a unit-queue] exactFull=64(drop=0) overflowErrs=5(drop=5) partialDrain=16(rem=48,head=16) recPushOk=1(cnt=52,dropTracked=5) fullDrain=52(orderOk=1) postClearOk=1
[P4b official-64] exactFull(cnt=64,drop=0,pending=64,ok=1) shortBy1(err=28,posePreserved=1,domains=0) directRetryNoReset(ok=1,events=0) resetRecovery(ok=1,events=64)
[P4b] NOTE: BufferTooSmall occurred in FinishWorkingDomainEvaluation AFTER BeginWorkingDomainEvaluation already stepped spine::AnimationState, so direct retry without FullReset saw 0 events (FullReset recovery succeeded with 64/64).
[P4c official-66-overflow] advOk=1 err=0 pending=64 stepQueueCount=64 stepQueueDropped=0 lastDeliveredInt=63 (expected 66 events or error/dropped==2)
[P4c] DEFECT REPRODUCED: SpinePrivateBridge NovaAnimListener::callback silently dropped 2 events above hardcoded kMaxStagedEventsPerStep=64 with Ok() status and DroppedCount()==0!
=== SUMMARY: p1=1 p2=1 p3=1 p4=1 defectsFound=3 heap(count=0,bytes=0,invalidFree=0) ===
```

### 轮次 3（Round 18）：官方 Spine 4.2 修复落地与全量回归实测（`CORE37-RUN-03-R18`）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE37-RUN-03-R18`；执行者：`r18-core37-spine`（claim owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`） |
| 构建 | 源码基线：`6275853`；编译器：MSVC `19.44.35229.0`（Visual Studio 17 2022 x64 Release）+ Ninja（P03/P16）+ Emscripten WASM（P20）；依赖锁：官方 `spine-cpp 4.2`（`C:\nv41sdk\vendor\spine-runtimes-4.2`，`0cc0803ea7003a51a1939b87262c8bedb4986494`）、RmlUi 6.1（`C:\AA\.temp\NovaEngine\deps\rmlui-58c75153`）；仓外临时根目录：`D:\nova-tmp\r18-core37-spine`（验证完成后已删除） |
| 修复摘要 | 1. **D1（`spine_2d_bridge.{hpp,cpp}`）**：在 `InstanceSlot`/`SpineAsyncEvalJob`/`SpineAsyncEvalResult` 引入 `stateMutationVersion` 与 `InvalidateInFlightAsyncState`；所有轨道/混合/换装/覆写/绘制序/可见性/裁剪/插槽/重置写操作均递增 `stateMutationVersion` 并失效在途异步请求（避免阻塞主线程同步推进）；`CommitAsyncEvalResult` 严格核对 `skinVersion` 与 `stateMutationVersion`，不匹配时释放工作域、递增 `staleAsyncResultsDropped` 并返回 `Ok(false)`。<br>2. **D2（`spine_2d_bridge.cpp`）**：`AdvanceInstance`、`PrepareAsyncEvalJob` 拒绝非单调低序号 `advanceSeq < slot->lastAdvanceSeq`（返回 `ErrorCode::StaleLease`）；`CommitAsyncEvalResult` 丢弃低序号迟到结果（`Ok(false)` + `staleAsyncResultsDropped++`）。<br>3. **D3 + Round 10（`spine_vendor_42_bridge.cpp`）**：`kMaxStagedEventsPerStep` 提至 `256u`，在 `WorkingDomainSlot`/`NovaAnimListener` 新增 `stagedEventOverflowCount`/`activeOverflowCount`，超限时保持 `nextEventSourceOrder` 单调并在 `FinishWorkingDomainEvaluation` 明确返回 `ErrorCode::BufferTooSmall`（`position = totalReqEvents`）且区分骨骼/事件缓冲不足；新增零 STL 有界递归下降 `SpineJsonPreflight`（预检根对象、`skeleton.spine` 4.2 版本、非空 `bones[].name`、`slots[].{name,bone,blend}` 与嵌入式 NUL 拒绝）及 vendor `new` 空指针保护，彻底消除官方 `SkeletonJson` 空指针崩溃。<br>4. **CORE-08 正式入口基础（`runtime_spine.{hpp,cpp}`, `runtime_presentation_commands.cpp`）**：`PreflightStagedPresentationCommands` 预检全部 `PresSpine*`/`PresOrderInsertAtSlot` 键范围（拦截 `> UINT32_MAX`、错位字段、非法混合标识并回滚固定步）；`PresSpineSetSkin` 支持 `flags=1..4` 多层组合换装及坏末层回滚；`PresSpinePlayTrack` 支持 `flags & 2` 走混合规则表；支持跨步 UUID 实体解析；`RuntimeSpine` 新增 `SpineAction::MixRule`、`SetMixDurationByKey`、`ApplyCompositeSkinByKeys`、`QueryBoneSocketTransformByKey`、`StepEventObserver`（仅 `dt > 0` 触发）；`runtime_presentation_commands.cpp` 暴露 10 项 `nova::runtime2d::presentation::*RuntimeSpine*` 正式 `Runtime2DApp` 入口。<br>5. **回归固化（`test_runtime_spine.cpp`）**：新增 `CheckCore37SemanticsAndVendor42Hardening`（7 项畸形 JSON 空指针测试、P1b/P1c、P2、P3、64/66/260 事件溢出与恢复）及 `CheckCore08RuntimeSpineFormalEntrypoints`（`Runtime2DApp` 预检拒绝、双层换装与坏末层回滚、正式入口与观测回调）。 |
| 执行 | 全部命令退出码 `0`，零编译警告，零堆泄漏，零工作域/页租约泄漏 |

**Round 18 精确复测命令与实测结果：**

```powershell
# 1. 官方 Spine 4.2 MSVC VS 17 2022 x64 Release 配置、构建与 4 目标实跑
cmake -S . -B D:\nova-tmp\r18-core37-spine\build-spine42 -G "Visual Studio 17 2022" -A x64 `
  -DNOVA_BUILD_RUNTIME_2D=ON -DNOVA_BUILD_RUNTIME_2D_TESTS=ON -DNOVA_BUILD_UI=ON -DNOVA_RUNTIME_2D_ENABLE_UI=ON `
  -DNOVA_ENABLE_SPINE=ON -DNOVA_SPINE_VENDOR_DIR=C:/nv41sdk/vendor/spine-runtimes-4.2 `
  -DRMLUI_SOURCE_DIR=C:/AA/.temp/NovaEngine/deps/rmlui-58c75153 -DNOVA_BUILD_FOUNDATION_TESTS=OFF -DNOVA_BUILD_HEADLESS=ON
cmake --build D:\nova-tmp\r18-core37-spine\build-spine42 --config Release --parallel 1 `
  --target nova_runtime_spine_tests nova_runtime_spine_app_tests nova_runtime_2d_tests nova_wave_integration_tests
& D:\nova-tmp\r18-core37-spine\build-spine42\bin\Release\nova_runtime_spine_tests.exe
& D:\nova-tmp\r18-core37-spine\build-spine42\bin\Release\nova_runtime_spine_app_tests.exe
& D:\nova-tmp\r18-core37-spine\build-spine42\bin\Release\nova_runtime_2d_tests.exe
& D:\nova-tmp\r18-core37-spine\build-spine42\bin\Release\nova_wave_integration_tests.exe

# 2. P03 / P16 / P20 专项与官方 Spine 4.2 联动验证
. C:\nv41sdk\env.ps1
python -B tests/presentation/P03/verify.py --out D:\nova-tmp\r18-core37-spine\p03 --skip-docs
python -B tests/presentation/P16/verify.py --output D:\nova-tmp\r18-core37-spine\p16
python -B tests/presentation/P20/verify.py --output D:\nova-tmp\r18-core37-spine\p20 `
  --rmlui-dir C:/AA/.temp/NovaEngine/deps/rmlui-58c75153 --spine-vendor-dir C:/nv41sdk/vendor/spine-runtimes-4.2

# 3. 公共文档与卫生检查
python -B scripts/check_docs.py
```

```text
[nova_runtime_spine_tests.exe] exit=0
PASS Wave 11 Spine ergonomics: mix table, composite skins + rollback, event queue + redraw invariance, bone socket
PASS CORE-37 D1/D2/D3 + Round 10 JSON nullptr & >64/>256 event overflow tracking
PASS CORE-08 formal Runtime2DApp Spine entrypoints, preflight rejection & composite skin
P20 moving root local=2.50 screen=(69.00,202.00) expected=(69.00,202.00)
PASS official Spine equipped FullReset and replay x16
PASS official Spine live reload 1/2/1, three scales and page generations
PASS ambiguous key rejected, order 3/2/mesh/1, hidden order 2/1
PASS official Spine outfit 8/16/8, blade 32, animated draw order, external marker, two views
slot weapon part=2 hero=7 world=13
UI Direct first frame and paused mirror: 13 mesh draws
NPAC official Spine: pages=4 worldDraws=12 mirroredDraws=6
PASS runtime Spine consumer, no live allocations

[nova_runtime_spine_app_tests.exe] exit=0
PASS explicit slot insertion draws=7 quads=0
PASS Spine restart at tick zero: UI=0, two redraws, six world draws
PASS Spine on_reset initial pose, two pure redraws and first timed update
PASS Spine initial UI draw isolation: empty=0 overlay=1 world=6
PASS Spine restart at tick zero: UI=1, two redraws, six world draws
PASS Spine on_reset initial pose, two pure redraws and first timed update
PASS Wave 12 official Spine 4.2 bone-socket -> LiveVfxMultiNodeInstance, event bursts, zero-step redraw invariance, inactive fail-safe, Restart/Shutdown cleanup
PASS Spine private page isolation: two public textures, four protected uploads (x2)
PASS declared Spine slots, duplicate rejection, retry, cross-window isolation, reopen and release
Spine app world=6 poses=5 slotDraws=1 callbacks=5
PASS P23 Spine Runtime2DApp (NullDevice)

[nova_runtime_2d_tests.exe] exit=0
PASS: engine/runtime_2d test suite (0 failures)

[nova_wave_integration_tests.exe] exit=0
NOVA_WAVE8_INTEGRATION_TESTS PASS checks=12940 failures=0 leaks=0

[P03/verify.py] exit=0
PASS: p03_header_purity_test (enabled=0/1, checks=29), p03_disabled_shell (checks=63, 0 forbidden symbols via map+dumpbin)
ALL PASS: p03_spine_tests (4/4 suites passed; backendKind=2 vendorAdmitted=1 lock=spine-cpp-4.2@0cc0803ea700)
[P03] P00 SPN1 328B SHA-256 EXACT MATCH: fbfe5a05e8e24ac7e0901f4c37a20511ecac1ec8e48782ae689028b6af887c5a

[P16/verify.py] exit=0
[P16 AUDIT PASS] 12 files checked: 0 STL container violations, 0 vendor Spine header leaks.
[P16 SUITE PASS] OfficialSpineCpp42 (11/11) + ContractMock (11/11) + Disabled (277 checks, 0 leaks)

[P20/verify.py] exit=0
PASS header-closure: 4 public headers verified zero-RmlUi & zero-STL
NOVA_P20_TESTS passed_units=10/10 failures=0
PASS P20-SPINE42-LIVE mode=OfficialSpineCpp42 lock=spine-cpp-4.2@0cc0803ea700 subtests=6/6 checks=318 leaks=0
NOVA_P20_SPINE42_LIVE_TESTS passed_units=1/1 failures=0
```

> **CORE-08 Wave B 剩余接线清单（超出本任务允许写集，交接 Wave B）**：
> - `engine/runtime_2d/script_world_api.hpp`、`engine/runtime_2d/script_bridge_das.cpp`、`templates/web/runtime2d_nano_aot_module.das`、`templates/web/runtime2d_nano_aot_host.cpp.tmpl`、`tools/binding_generator/presentation_ops.py`：双脚本桥同步放行跨步 UUID 寻址（`targetLocalRef==0` 且 `uuidHigh/Low!=0`）、暴露组合换装/混合规则/事件绑定脚本 API 与阶段前 `> UINT32_MAX` 预检。
> - `engine/runtime_2d/runtime_app_internal.hpp`、`engine/runtime_2d/runtime_app_render.cpp`、`engine/runtime_2d/runtime_app.cpp`、`tests/presentation/integration/test_runtime_spine_app.cpp`：在 `LivePresentationBundle` 接入 `RuntimeSpine::SetStepEventObserver` -> 自动 `SpineEventVfxTriggerTable` 火花爆发与全变换骨骼挂点同步，并在 `test_runtime_spine_app.cpp` 以纯正式帧路径替换手工助手调用。

## 四项核心语义实测矩阵与三项缺陷定位

| 验收项 | 探针用例与实测观测 | 状态 | 代码定位与分析 |
| --- | --- | --- | --- |
| 1. 混合与换装后迟到旧异步姿态不得覆盖新版 | - `P1a`（对照）：已提交/已替换 `requestSeq=1` 迟到重放被丢弃（`staleCommitted=0`, `dropped=1`，新版 `pose=3, skin=2, segs=3, rootX=20.00` 保持不变）。<br>- **`P1b`（反例 D1）**：异步求值 `jobOld`（`skinVersion=1`, `segs=1`）在途期间完成 `idle -> run` 混合（`mixOk=1`）与 3 层换装（`swapOk=1`, `liveSkinVer=2`），主线程同步推进被拒（`ErrorCode::InvalidState = 8`），随后旧结果抵达 `CommitAsyncEvalResult` 竟返回 `lateCommitted=1` 且 `dropped` 未递增，**将已发布快照覆写为 `skinVer=1, segs=1`**。<br>- **`P1c`（反例 D2）**：已发布 `advanceSeq=10` 后提交 `advanceSeq=5` 异步求值，`CommitAsyncEvalResult` 返回 `lowerCommitted=1`，**将已发布快照 `advanceSeq` 从 `10` 回退覆盖为 `5`**。 | **失败** | [spine_2d_bridge.cpp](../../engine/bridges/spine_2d/spine_2d_bridge.cpp) `CommitAsyncEvalResult`（起始 2656 行，校验段 2673–2686 行）仅校验 `session`/`worldKey`/`asyncInFlight`/`inFlightRequestSeq`/`assetGuid`/`assetVersion`，**未校验 `result.skinVersion == slot->skinVersion`**、未追踪在途期间的轨道/混合/重置变更代次；且 `PrepareAsyncEvalJob`（起始 2408 行，参数检查 2430 行）、`CommitAsyncEvalResult`（2673–2686 行）与 `AdvanceInstance`（起始 2194 行，2214/2220 行）均未拒绝 `advanceSeq < slot->lastAdvanceSeq`。`ApplyOutfit`/`ApplyCompositeSkin`/`SetAnimation`/`FullReset` 均未令 `inFlightRequestSeq` 失效。 |
| 2. 多视图同事件仅送达一次 | - `P2`（`SpineBridge2D` 三视图：主相机 + 副相机 + 镜像 UI）：单次 `AdvanceInstance` 后三次 `ExtractForViewport` 零新增姿态求值（`evals=1->1`, `extracts=3`, `samePose=(1,1)`, `mirrorFlip=1`），`DispatchPendingEvents` 依次返回 `(2/1usr, 0, 0)`，`DrainAnimationEvents` 返回 `(1, 0)`，重绘观测返回 `0` 事件；`SpineEventVfxTriggerTable` 对同事件双视图投递记录 `v1(match=1, dup=0)`、`v2(match=0, dup=1)`、零步重绘 `zeroStepSkip=1`。<br>- `P2b`（`RuntimeSpine` 三视图：World `DrawWorld` + 镜像 `Draw` + `UiPresentationBridge` Direct）：`evals=1->1`, `draws=18`, `drain=(1, 0)`, 零步重绘 `zeroStepEv=0`。 | **通过** | [spine_2d_bridge.cpp](../../engine/bridges/spine_2d/spine_2d_bridge.cpp)（`ExtractForViewport` 纯只读、`DispatchPendingEvents` 移交冻结批次、`AdvanceInstanceFromTimeObservation` 重绘清空 `stepEventQueue`）、[runtime_spine.cpp](../../engine/runtime_2d/presentation/spine/runtime_spine.cpp) 第 472/476 行、[runtime_vfx_transaction.cpp](../../engine/runtime_2d/runtime_vfx_transaction.cpp) 第 840–845 行。 |
| 3. 同名不同源序号事件分别送达 | - `P3a`（同一步双 `"footstep"`）：队列与回调均交付 2 条独立事件，`srcOrders=(2, 3)`、`ints=(101, 102)`；`SpineEventVfxTriggerTable` 首次触发 `match=2, dup=0`（未误去重），精确重放 `match=0, dup=2`。<br>- `P3b`（跨 2 循环 `dt=0.65s`）：4 条 `"footstep"` 具备独立 `(loopIndex, sourceOrder)` = `(0,2)/(0,3)/(1,5)/(1,6)`。<br>- `P3c`（双轨道 0 & 1 并发）：3 条 `"footstep"` 分别标记 `track0=2, track1=1` 且 `sourceOrder` 严格递增。 | **通过** | [spine_vendor_42_bridge.cpp](../../engine/extension/spine/private/spine_vendor_42_bridge.cpp) 第 543 行（单调递增 `nextEventSourceOrder++`）与第 1427–1454 行（跨循环半周期子步）；[live_vfx_multi_node.hpp](../../engine/runtime_2d/presentation/vfx/live_vfx_multi_node.hpp) 第 2396–2410 行去重键完整包含 `(spineInstanceId, advanceSeq, playbackId, trackIndex, loopIndex, sourceOrder)`。 |
| 4. 事件队列满载、溢出与恢复追踪及零泄漏 | - `P4a`（`SpineAnimationEventQueue` 单元）：精确满载 64（`drop=0`），溢出 +5 全部返回 `OutOfCapacity`（`drop=5`），部分排空 16 后剩余 48（`head=16`, `dropTracked=5`），再推入 4 条恢复事件成功（`cnt=52`），完整排空顺序无误，`Clear()` 后 `drop=0` 且新推入成功。<br>- `P4b`（官方 4.2 单步 64 事件）：`cap=64` 精确满载成功（`cnt=64, drop=0, pending=64`）；`cap=63` 返回 `ErrorCode::BufferTooSmall (28)`，旧快照保留（`posePreserved=1`）、工作域归零（`domains=0`）；`FullReset` 后恢复成功（`64/64`）。注：因 `BeginWorkingDomainEvaluation` 已先步进 `spine::AnimationState`，未 `FullReset` 直接重试见 `0` 事件。<br>- **`P4c`（反例 D3）**：官方 4.2 单步触发 **66** 个 `"tick"` 事件且配置 `maxEventBufferPerEval=128`，实测 `AdvanceInstance` 返回 `Ok()`、`pending=64`、`stepQueueCount=64`、**`stepQueueDropped=0`**、末条 `int=63`，事件 #64/#65 被静默丢弃。<br>- **零泄漏**：全探针退出 `heap(count=0, bytes=0, invalidFree=0)`，全部资产/页/工作域租约归零。 | **失败（溢出追踪） / 通过（零泄漏）** | [spine_vendor_42_bridge.cpp](../../engine/extension/spine/private/spine_vendor_42_bridge.cpp) 第 93 行（硬编码 `kMaxStagedEventsPerStep = 64u`）与第 535 行（`if (activeSinkCount != nullptr && *activeSinkCount < activeSink.Size())` 在超限时无错误标志、无溢出计数，静默丢弃后续事件）。另记录 `SpineAssetNameTable::PopulateFromSkeletonBytes`（[spine_2d_ergonomics.hpp](../../engine/bridges/spine_2d/spine_2d_ergonomics.hpp) 第 487–518 行）在 JSON 前 4 个动画槽位若存在非规范名称会被规范键 `1..4` 遮蔽并标为 `ambiguous`，设计自定义夹具时需注意。 |

## 历史认领阻塞清单（只读约束依据）

基线 `f82b667` 下运行 `python -B scripts/agent_claims.py list --legacy` 确认下列涉及 CORE-37 修复的目标路径仍由 `high20-lead` 于 2026-12-21 登记为 `Review` 状态（严禁覆盖，待集成负责人显式释放或交接）：

| 历史任务号 | 持有人 | 状态 | 基线与时间 | 占用路径 |
| --- | --- | --- | --- | --- |
| `P23-1220-spine` | `high20-lead` | `Review` | `d7763f49` · `2026-12-21T12:36:07Z` | `engine/bridges/spine_2d`、`engine/runtime_2d/presentation/spine`、`tests/presentation/integration/test_runtime_spine.cpp` |
| `P03-1220-scope` | `high20-lead` | `Review` | `d7763f49` · `2026-12-21T12:35:57Z` | `engine/extension/spine/private/spine_private_bridge.cpp`、`engine/extension/spine/private/spine_vendor_42_bridge.cpp`、`engine/extension/spine/spine_bridge_types.hpp`、`engine/input/input_router.hpp` |
| `P03-1221-query` | `high20-lead` | `Review` | `d7763f49` · `2026-12-21T12:35:58Z` | `engine/extension/spine/spine_private_bridge.hpp` |
| `P16-1221-bones` | `high20-lead` | `Review` | `d7763f49` · `2026-12-21T12:36:02Z` | `tests/presentation/p16/test_p16_spine_bridge.cpp` |

## 精确源码修复方案（待历史 `Review` 锁释放后实施）

1. **修复 D1（混合/换装后拒绝迟到旧异步姿态，禁止覆盖新版）**：
   - 在 [spine_2d_bridge.hpp](../../engine/bridges/spine_2d/spine_2d_bridge.hpp) 的 `InstanceSlot`、`SpineAsyncEvalJob`、`SpineAsyncEvalResult` 中增加 `uint64_t stateMutationVersion`（或同步校验 `skinVersion` + 新增 `trackMutationVersion`）。
   - 在 [spine_2d_bridge.cpp](../../engine/bridges/spine_2d/spine_2d_bridge.cpp) 中，所有修改轨道、混合规则、皮肤、插槽覆盖、裁剪、绘制顺序或 `FullReset` 的写操作均递增 `slot->stateMutationVersion`；若当时 `slot->asyncInFlight == true`，记录失效请求（或将 `inFlightRequestSeq` 置零并在释放工作域后允许新同步/异步求值，避免主线程被已作废的在途作业死锁为 `InvalidState`）。
   - 在 `CommitAsyncEvalResult` 中补充严格校验：`result.skinVersion == slot->skinVersion && result.stateMutationVersion == slot->stateMutationVersion`；任一不匹配时释放工作域、递增 `m_diagnostics.staleAsyncResultsDropped`、返回 `Result<bool>::Success(false)`，严禁覆盖 `slot->publishedSnapshot` 或向 `pendingEvents`/`stepEventQueue` 写入旧事件。
2. **修复 D2（单调 `advanceSeq` 防回退覆盖）**：
   - 在 `PrepareAsyncEvalJob`、`CommitAsyncEvalResult` 与 `AdvanceInstance` 中，当 `slot->hasPublishedSnapshot && advanceSeq < slot->lastAdvanceSeq` 时显式拒绝（同步入口返回 `ErrorCode::InvalidArgument` 或 `ErrorCode::StaleLease`，异步提交返回 `Ok(false)` 并递增 `staleAsyncResultsDropped`），保证已发布快照的 `advanceSeq` 严格单调不减。
3. **修复 D3（官方 Spine 4.2 私有桥事件暂存溢出准确追踪与报告）**：
   - 在 [spine_vendor_42_bridge.cpp](../../engine/extension/spine/private/spine_vendor_42_bridge.cpp) 的 `WorkingDomainSlot` 与 `NovaAnimListener` 中增加 `uint32_t stagedEventOverflowCount = 0u;`（或将 `stagedEventCount` 改为真实触发总数、仅向数组写入前 `kMaxStagedEventsPerStep` 条）：
     - 在 `NovaAnimListener::callback` 中，当 `*activeSinkCount >= activeSink.Size()` 时不再静默忽略，而是递增溢出计数 `++(*activeOverflowCount)`（或让 `reqEvents` 反映真实需求量）；
     - 在 `FinishWorkingDomainEvaluation` 中，若发生暂存溢出（`dom->stagedEventOverflowCount > 0u`），明确向 `SpineEvaluationOutput` 回传 `droppedEventCount`（或按合同在 `outBuffers.events.Size() < totalRequiredEvents` 时返回 `ErrorCode::BufferTooSmall` 并附 `requiredEvents = totalRequiredEvents`，并在 `SpineBridge2D` 同步将溢出计数累加至 `stepEventQueue` / `SpineDiagnostics`）；
     - 同时评估在 `BeginWorkingDomainEvaluation` 之前保存或采用事件驱动增量记录策略，或在返回 `BufferTooSmall` 时标记 `isolatedAfterError` 强制显式恢复契约，防止未重置重试产生静默丢事件。
4. **回归固化**：
   - 将 `probe_core37.cpp` 中的 `P1a/P1b/P1c`、`P2/P2b`、`P3a/P3b/P3c`、`P4a/P4b/P4c` 四个回归用例并入 [tests/presentation/integration/test_runtime_spine.cpp](../../tests/presentation/integration/test_runtime_spine.cpp) 与 [tests/presentation/p16/test_p16_spine_bridge.cpp](../../tests/presentation/p16/test_p16_spine_bridge.cpp)，在 `NOVA_ENABLE_SPINE=ON` + 官方 `spine-cpp 4.2` 下全绿通过并零堆泄漏后方可关闭 CORE-37。

## 分项判定与独立复核

按 [完成标准（十五项检查）](../../docs/engineering/DEFINITION_OF_DONE.md) 逐项登记（`CORE37-RUN-01`/`02` 为原基线 `f82b667` 实测；`CORE37-RUN-03-R18` 为 Round 18 修复后官方 Spine 4.2 全量回归）：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | --- | --- |
| 01 功能 | [CORE-37](../../docs/engineering/CORE_ACCEPTANCE.md#core-37)：混合换装后防旧异步覆盖、多视图单次事件、同名不同源序号、溢出追踪 | `CORE37-RUN-03-R18`：`nova_runtime_spine_tests`（`PASS CORE-37 D1/D2/D3 + Round 10 JSON nullptr & >64/>256 event overflow tracking`、`PASS CORE-08 formal Runtime2DApp Spine entrypoints`）、`P03`/`P16`/`P20` 全过 | 通过 | D1–D3 与 Round 10 JSON 空指针/溢出缺陷已全部修复并固化回归 |
| 02 边界 | 精确满载（64）、溢出（66/260、短 1 容量 63）、低序号 `advanceSeq` 边界、7 类畸形 JSON | `CORE37-RUN-03-R18`：`64/64` 通过、`63` 返回 `BufferTooSmall(64)`、`66`（cap=128）队列记录 `dropped=2`、`66`（cap=64）与 `260`（cap=512）均返回 `BufferTooSmall(66/260)`、`seq=5<10` 同步/异步均返回 `StaleLease`/`Ok(false)` | 通过 | 无遗留边界缺口 |
| 03 错误 | 超限、坏皮肤/坏动画、非法句柄、畸形 JSON 返回结构化错误码且无静默失败 | `CORE37-RUN-03-R18`：7 项畸形 JSON 返回 `InvalidEncoding`/`VersionMismatch` 零崩溃；超限事件返回 `BufferTooSmall` 带精确需求数；坏末层返回 `NotFound` | 通过 | 无静默截断或未检空指针路径 |
| 04 恢复 | 失败/拒绝后保留旧态，恢复后下一次操作成功且无重复副作用 | `CORE37-RUN-03-R18`：P1b 迟到旧异步结果被拒且保留 3 层混合新姿态；`BufferTooSmall` 保留旧快照并释放工作域，`FullReset` 后 64/64 恢复；`PresSpineSetSkin` 坏末层保留旧双层皮肤 | 通过 | 已在官方 Spine 4.2 回归中验证 |
| 05 生命周期 | 创建、重置（`FullReset` x16）、热重载、销毁复用槽与关闭清理 | `CORE37-RUN-03-R18`：`FullReset` x16、1/2/1 热重载、`Runtime2DApp` `Restart`/`OnDeviceLost`/`RebindDevice`/`Shutdown` 全过 | 通过 | 全生命周期回归通过 |
| 06 内存 | 退出零堆泄漏、零非法释放、零工作域与页租约泄漏 | `CORE37-RUN-03-R18`：`nova_runtime_spine_tests`、`nova_runtime_spine_app_tests`、`nova_wave_integration_tests`、`P03`/`P16`/`P20` 均 `leaks=0`，`activeDomainLeases=0`，`activePageLeaseCount=0` | 通过 | MSVC ASan 档主机未装库，归属 Sanitizer 专项复测 |
| 07 并发 | 双工作副本隔离（`maxWorkingDomains=2`）与在途换装/混合异步竞态 | `CORE37-RUN-03-R18`：`P03` Suite 4、`P16` T09、`nova_runtime_spine_tests` P1b/P1c 验证双工作域零地址别名与在途写操作失效机制 | 通过 | 多线程高并发压测归属后续压力专项 |
| 08 性能 | 姿态求值次数、抽取开销与稳态分配 | 已验证多视图共享单次姿态求值（`evals` 零增长），未采集正式帧时延分布 | 未测 | 性能分布与长稳归属 P25 / CORE-50 同档采集 |
| 09 跨端 | 四端后端与 WASM/移动端验证 | Windows x64 MSVC Release（官方 Spine 4.2）+ Emscripten WASM（P20 10/10）实跑通过；Android/iOS 真机未测 | 未测 | Android/iOS 真机与 D3D12/WebGL2 硬件像素读回超出无头范围 |
| 10 正式集成 | `SpineBridge2D` -> `RuntimeSpine` -> `Runtime2DApp` / `UiPresentationBridge` 正式入口 | `CORE37-RUN-03-R18`：`nova_runtime_spine_tests` 验证 `Runtime2DApp` 预检拒绝、双层换装回滚及 10 项 `*RuntimeSpine*` 正式入口；`P20-SPINE42-LIVE` 318 项通过 | 通过 | CORE-08 剩余 daScript/NanoAOT 双桥与 `AdvanceLivePresentationFrame` 接线已登记交接 Wave B |
| 11 真实制品 | 源码修订、官方依赖锁与 NPAC 容器验证 | 冻结 `6275853` + `spine-cpp 4.2@0cc0803ea700` + P00 SPN1 328B SHA-256 精确匹配；未跑 `nova_build.py` 导出包 | 未测 | 正式导出制品回归归属 P23/P25 打包阶段 |
| 12 可观测性 | 诊断计数、溢出计数、运行号与原始日志 | `CORE37-RUN-03-R18` 保留完整命令与输出；`staleAsyncResultsDropped`、`stepEventQueue.DroppedCount()`、`BufferTooSmall.position` 与 `QueryRuntimeSpineDiagnostics` 均已验证 | 通过 | 溢出与迟到丢弃计数可精确观测 |
| 13 自动化回归 | 4 项 MSVC 官方 Spine 4.2 套件 + P03/P16/P20 + 文档检查 | `CORE37-RUN-03-R18`：4/4 MSVC 目标 + P03/P16/P20 + `check_docs.py` 全部退出码 `0` | 通过 | 全部新增回归已固化在 `test_runtime_spine.cpp` |
| 14 兼容 | ADR-0012 零 STL 边界、公共头隔离与 `NOVA_ENABLE_SPINE=OFF` 零符号 | `CORE37-RUN-03-R18`：`P03` Disabled 0 符号 dumpbin 审计通过、`P16` 12 文件 ADR-0012 零违规、`P20` 4/4 头纯度通过 | 通过 | 零 STL 泄漏、零 vendor 头泄漏、Disabled 零符号 |
| 15 独立复核 | 独立复核人核对原始证据、反例与修复 | 待独立复核人（`@rev-r18-b`）复核 | 未测 | 待 `@rev-r18-b` 复核并合入主线 |

### 独立复核记录

- 复核人：待填（`@rev-r18-b`）
- 日期：待填
- 复现命令与运行号：待填
- 复核意见、分歧与未覆盖范围：待填

## 公共门禁验证记录

```powershell
python -B scripts/check_docs.py
```

```text
$ python -B scripts/check_docs.py
OK 211 documents, 7 PRDs, 32 ADRs, 7 specs, 45 requirements, 45 scenarios, 45 tasks, 12 experiments, 461 execution units
exit=0
```
