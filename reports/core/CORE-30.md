# CORE-30 任务证据记录：时间域与 30/60/120 FPS 等时回放

> 参照 [验收矩阵 CORE-30](../../docs/engineering/CORE_ACCEPTANCE.md#core-30)、[证据模板](../../docs/templates/EVIDENCE.md)、[完成标准](../../docs/engineering/DEFINITION_OF_DONE.md)、[内核记账](../../docs/kernel.md)、[表现时间与事件](../../docs/architecture/presentation/time-events.md) 与关联记录 [CORE-07](CORE-07.md)。
>
> **总判定（基线 `09c7af2`，Round 19 `R19-CORE30-36-39` 闭合 `K-D5` 后）**：**表现时钟（`P05-D1..D6`）+ 内核 `K-D1` / `CORE-07` 回滚 + 运行时渲染分域接线 `K-D5` 全链路闭环通过（DONE / ALL PASS，0 失败、0 泄漏、0 STL 违规）**。
> - **历史基线 `b5680c0`（已保留，见轮次 1–3）**：在独占写集 `engine/runtime_2d/presentation/time/` 中修复并验证 **6 项表现时钟缺陷（`P05-D1`–`P05-D6`）**（`probe_core30` 四档 `114/114` 逐字节一致、`P05` 双端 `8/8` / `1,080` 项检查全绿、零 STL 符号），并定位只读内核缺陷 `K-D1`。
> - **Round 18（基线 `6275853`，`R18-CORE07-30-KERN`）已修复并通过**：修复 `K-D1` 帧内顿帧丢时记账与 `CORE-07` 固定步时间态原子回滚，四档（WASM Release / UBSan / ASan / MSVC x64 Release）`CORE07_CORE30_KERNEL checks=3845 failures=0 leaks=0` 与 `harden_kernel` 三档 `11,901` 项全绿。
> - **Round 19（基线 `09c7af2`，`R19-CORE30-36-39`）闭合 `K-D5` 并端到端回归全绿**：
>   1. **运行时分域透传 `K-D5` 已修复**：[runtime_app_render.cpp](../../engine/runtime_2d/runtime_app_render.cpp) 在 `StageUpdate` / `AdvanceLivePresentationFrame` 中先由 `WorldClockController` 执行 `P05` 宿主阻塞与恢复首帧基线重置，再与内核 `FrameTimeView`（含 `timeScale`、`hitstopActive` 与固定步抑制）严格分域合并为 `effectiveVisualSec` 与 `effectiveUiSec`，统一驱动 `lastClockState`、`Camera2D`、RmlUi `uiWindowStack` / `uiSystem`、`TweenEngine`、`Spine`、`LiveVfx` 及 `UiPresentationBridge`（宿主阻塞及 `5.0 s` 恢复首帧对世界与 UI 均严格置零，慢放 `0.5x` / 顿帧 / 手动暂停下世界与 UI 严格隔离）。
>   2. **常驻端到端回归全绿**：在 [test_tween_painter_w10.cpp](../../tests/presentation/integration/test_tween_painter_w10.cpp) 新增 `TestCore30Kd5ClockDomainPassthrough`（覆盖慢放 `0.5x`、顿帧 `0.10 s`、宿主阻塞、`5.0 s` 后台恢复首帧零泄漏与后续正常恢复），连同 MSVC x64 Release `test_tween_painter_w10`（8/8 套件 0 泄漏）、`nova_runtime_2d_tests`（0 失败）、`nova_wave_integration_tests`（`13,035` 项 0 失败 0 泄漏）、`nova_runtime_gameplay_w10_tests`（W10 + W12 + CORE-07 0 泄漏）、`nova_p23_live_runtime_e2e`（0 泄漏）及 `scripts/check_docs.py` 全量通过。
>   3. **保留边界说明**：`K-D2` / `K-D3` / `K-D4` 属既定帧边界设计契约（共同前缀 `firstDigestDiffTick=0`）。

---

## 任务与预登记

| 项目 | 记录内容 |
| --- | --- |
| 归属 | 领域 `04 Kernel`（关联 `22 Runtime2D` 表现时间域 `P05`）；主责台账 [CORE-30](../../specs/core-work.md)；原编号 [C04-01](../../specs/009-industrial/work.md)（关联 `P05`、`TASK-009-08`、`FR-009-08`、`V11`）；需求 [PRD-001 / PRD-006](../../docs/product/PRD.md)；模块规格 [docs/kernel.md](../../docs/kernel.md) 与 [docs/architecture/presentation/time-events.md](../../docs/architecture/presentation/time-events.md)；测试入口 [tests/harden_kernel/verify.py](../../tests/harden_kernel/verify.py) 与 [tests/presentation/P05/test_p05_time.cpp](../../tests/presentation/P05/test_p05_time.cpp)；前次关联记录 [CORE-07](CORE-07.md)；认领人 `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`（执行代理 `core-30`） |
| 验收范围 | 本次交付物（严格限定在独占写集内）：[time_types.hpp](../../engine/runtime_2d/presentation/time/time_types.hpp)、[clock_domains.hpp](../../engine/runtime_2d/presentation/time/clock_domains.hpp)、[clock_domains.cpp](../../engine/runtime_2d/presentation/time/clock_domains.cpp) 及本证据记录 [CORE-30.md](CORE-30.md)。**只读未改路径**：`engine/kernel/core/`、`tests/harden_kernel/`（历史 `high20-scene: C04-1220-scene(Review)` 占锁）及 `engine/runtime_2d/runtime_app_render.cpp`。正式消费者：`EngineApp`、`WorldClockController`、`PlaybackRootState` 及 `Runtime2DApp` 表现时钟消费者。目标构建档：Windows x64 MSVC Release + Emscripten WASM Release / UBSan / ASan（Node 无头运行器）。排除范围：Android / iOS / 桌面与移动真机浏览器长稳与真实 rAF 呈现时间戳、只读内核 `K-D1` 源码修改 |
| 预期 | **正常与等时输入**：在 `fixedDt = 1/60 s`、`maxFrameDelta = 0.25 s`、`maxSubSteps = 4` 下，分别以 **30 FPS (`1/30 s`)、60 FPS (`1/60 s`)、120 FPS (`1/120 s`)** 喂入等总时长轨迹，涵盖常态、慢放 (`0.5x` 及非二进有理 `0.3x`)、手动暂停/恢复、宿主后台阻塞/恢复、对齐与跨帧顿帧 (`100 ms` / `40 ms` / 帧内触发) 及最大补步/最大帧长裁剪 (`120 ms` / `500 ms`)。<br>**预期断言**：<br>1. 共同提交前缀上权威模拟状态摘要逐位一致（`firstDigestDiffTick == 0`）；<br>2. 帧长与补步裁剪满足严格整数守恒 `beginAcc + input == committed*h + endAcc + clampDrop + substepDrop`；<br>3. `UiUnscaled` 在手动暂停与顿帧期间按未缩放受限帧长连续推进，但在宿主后台阻塞及后台恢复首帧必须为 `0`（不把后台间隔喂给前台 UI/墙钟）；<br>4. 暂停/抑制帧绝不增加丢弃时间；纯重绘 `BeginRedrawOnly` 反映实时暂停状态且 `ComputeSubstepPlan` + `ApplySubstepPlan` 对根状态零变更；非二进定点倍率在 30/60/120 FPS 间零截断漂移；<br>5. 退出时 `HeapAllocator` 活跃对象与字节均为 `0`，遵守 ADR-0012 零 STL |
| 输入 | 固定确定性输入序列（无外部随机数）：<br>- 探针源码：`%TEMP%\nova-core-30\probe_core30.cpp`（SHA-256：`D8D44F6742F057B48675B4743F5A2F2202FE744F6BEA0DA84B0281D79BC8D4A9`）；<br>- 步长：`fixedDt = 1/60 s`（Kernel `2,400,000,000,000` ticks @ `1.44e14/s`；P05 `24,000,000` units @ `1.44e9/s`），表现根子步 `h = 1/120 s` (`12,000,000` units)，`maxFrameDelta = 0.25 s`，`maxSubSteps = 4`；<br>- 7 组场景：`T1` 常态 1.0s、`T2a/b/c/d` 慢放 `0.5x` / 帧内切速 / 非二进 `0.3x`、`T3a/b` 手动暂停与恢复（原始基线 vs 零增量基线）、`T4a/b/c` 顿帧（对齐 `100ms` / 跨帧 `40ms` / 帧内 `tick=15` 触发 `100ms`）、`T5a/b` 裁剪（`120ms` 补步上限 / `500ms` 帧长+补步双上限）、`T6a/b` 综合端到端轨迹、`T7` 表现时钟 `P05-D1..D6` 反例（含手动暂停叠加宿主阻塞恢复 `T7-D1d/D1e`） |

---

## 缺陷分析与修复摘要

### 1. 已在独占写集 `engine/runtime_2d/presentation/time/` 修复的 6 项真实缺陷

| 缺陷号 | 文件与位置 | 修复前实测反例（`CORE-30-BEFORE-01`） | 根因与零 STL 修复 | 修复后实测（`CORE-30-AFTER-01/02`） |
| --- | --- | --- | --- | --- |
| `P05-D1` | [clock_domains.hpp](../../engine/runtime_2d/presentation/time/clock_domains.hpp)、[clock_domains.cpp](../../engine/runtime_2d/presentation/time/clock_domains.cpp) | `SetHostBlocked(true)` 后再 `SetHostBlocked(false)` 并送入 `5.0 s` 恢复首帧（无论阻塞期是否有帧、亦无论恢复当帧是否仍处于手动暂停），`uiUnscaledDeltaUnits = 360,000,000`（`250 ms`）、`wallDeltaUnits = 360,000,000`，将后台挂起间隔泄漏进前台 UI 与墙钟（违背 [time-events.md §2](../../docs/architecture/presentation/time-events.md)） | 原代码未区分 `m_wasHostBlocked` 与手动暂停 `m_wasPaused`，仅在 `m_hostBlocked == true` 当帧置零 `uiDelta`。新增 `m_wasHostBlocked` 状态位，在 `SetHostBlocked(true)` 及阻塞帧置位；在解除宿主阻塞后的首个前景帧（含仍处于 `m_manualPaused` 的 `if (paused)` 分支）立即消费 `m_wasHostBlocked` 并清零当帧 `uiDelta` / `wallDeltaUnits`（`baselineResetFrame=true`），既阻止后台时间泄漏，也确保后续手动暂停帧与手动恢复首帧的 UI 连续推进 | `T7-D1a/D1b/D1d/D1e`：所有宿主阻塞恢复首帧（非暂停与手动暂停态）均 `vis=0, ui=0, wall=0, drop=0, br=1`；后续手动暂停帧与手动恢复帧 `ui=24,000,000, wall=24,000,000` 正常推进 |
| `P05-D2` | [clock_domains.cpp](../../engine/runtime_2d/presentation/time/clock_domains.cpp) | `SetManualPaused(true)` 下输入 `1e12 s` 有限超大帧长，返回 `droppedOverflowUnits = 360,000,000`（违背暂停期不增加丢时契约） | `BeginRealtimeFrame(double)` 在 `SecondsToTimeUnits` 溢出回退分支将 `overflowDrop` 无条件加到 `m_droppedOverflowUnits`，未检查 `m_batchSuppressed`。增加 `&& !m_batchSuppressed` 守卫 | `T7-D2`：`ManualPaused + 1e12s` 下 `droppedOverflowUnits == 0` |
| `P05-D3` | [clock_domains.cpp](../../engine/runtime_2d/presentation/time/clock_domains.cpp) | 对 `BeginRedrawOnly()`（`isRedrawOnly == true`）执行 `ComputeSubstepPlan` + `ApplySubstepPlan` 后，根被改写为 `hasConsumedAnySeq=1, lastConsumedSeq=1, pendingBoundaryInit=0, silentSeekPending=0`，导致同序号正式 `Update` 被误判 `alreadyConsumed` 跳过 | `ComputeSubstepPlan` 对 `obs.isRedrawOnly` 返回 `alreadyConsumed = false`。改为 `obs.isRedrawOnly` 直接设置 `plan.alreadyConsumed = true`，使 `ApplySubstepPlan` 成为严格零变更只读操作 | `T7-D3`：`hasConsumed=0, lastSeq=0, pendingInit=1, silentSeek=1`，随后正式 `Update` 正常执行 |
| `P05-D4` | [clock_domains.cpp](../../engine/runtime_2d/presentation/time/clock_domains.cpp) | `active == false` 的未激活播放根经历 `ComputeSubstepPlan` + `ApplySubstepPlan` 后，`pendingBoundaryInit` 与 `silentSeekPending` 被清零 | `ApplySubstepPlan` 无条件清零两标志。改为仅在 `if (root.active)` 时清零 | `T7-D4`：未激活根保持 `pendingInit=1, silentSeek=1` |
| `P05-D5` | [time_types.hpp](../../engine/runtime_2d/presentation/time/time_types.hpp)、[clock_domains.cpp](../../engine/runtime_2d/presentation/time/clock_domains.cpp) | 非二进倍率 `0.3x`（`rateFixed = 19661 / 65536`）播放 `1.0 s`：30/60 FPS `unwrapped = 432,004,380`，120 FPS `unwrapped = 432,004,320`（**每秒产生 `60` 时间单位跨刷新率漂移**，违背 [time-events.md §3.3](../../docs/architecture/presentation/time-events.md) “保留乘法除余”） | `ScaleDeltaUnitsChecked` 每帧直接右移 `16` 位丢弃 Q16.16 余数。新增 128 位受检 `ScaleDeltaUnitsWithRemainderChecked` 与 `PlaybackRootState::scaleFractionRemainder` / `SubstepPlan::newScaleFractionRemainder` 逐帧进位（`Seek`/`Restart`/清积压变向时清零，`ValidatePlaybackRoot` 校验 `< kRateScale`） | `T2d`：30/60/120 FPS 全部精确等于 `floor(1.44e9 * 19661 / 65536) = 432,004,394`（`30-60=0, 60-120=0`） |
| `P05-D6` | [clock_domains.cpp](../../engine/runtime_2d/presentation/time/clock_domains.cpp) | 恢复首帧后再 `SetManualPaused(true)` 并调用 `BeginRedrawOnly()`，返回过时字段 `worldPaused=0, baselineResetFrame=1` | `BeginRedrawOnly()` 直接拷贝 `m_currentObservation` 未刷新暂停/阻塞态及基线重置标志。改为显式填入 `m_manualPaused`、`m_hostBlocked` 并置 `baselineResetFrame = false` | `T7-D6`：`worldPaused=1, baselineReset=0` |

### 2. 只读内核与运行时实测分歧定位（未改源码，留待解锁）

| 编号 | 落点（只读） | 触发条件与首个分歧点 | 30 / 60 / 120 FPS 实测对照 | 归类与解阻条件 |
| --- | --- | --- | --- | --- |
| `K-D1` | [kernel.cpp](../../engine/kernel/core/kernel.cpp#L1090-L1110) | `T4c`：`FixedUpdate` 在奇数步 `tick=15`（30 FPS 第 8 帧第 1/2 子步）触发 `100 ms` 顿帧 | 修复前（`b5680c0`）：30 FPS `dropSec=0, consMismatch=1, missingTicks=2,400,000,000,000`；**修复后（`6275853` R18）**：30 FPS 第 8 帧精确记入 `substepDroppedTicks=2,400,000,000,000`（`1/60 s`）、`consMismatch=0`、`ticks=65`，60/120 FPS `ticks=66, dropSec=0, consMismatch=0`，公共前缀 `1..65` 模拟摘要 `0` 差异 | **已修复并常驻回归（Round 18 `R18-CORE07-30-KERN`）**：见 [test_harden_kernel.cpp](../../tests/harden_kernel/test_harden_kernel.cpp) `TestKd1MidFrameHitstopAccounting` 与轮次 4 实测 |
| `K-D2` | [kernel.cpp](../../engine/kernel/core/kernel.cpp#L920-L1085) | `T2b`：`FixedUpdate` 在奇数步 `tick=15`（30 FPS 第 8 帧第 1/2 子步）调用 `SetTimeScale(0.5)` | 30 FPS：`ticks=38, backlog=0, visDt=0.633333`；60/120 FPS：`ticks=37, backlog=0.5 step, visDt=0.625000`。首分歧：`tick=16`（30 FPS 第 8 帧第 2 子步仍消费帧初按 `1.0x` 预充的累加器），公共前缀 `1..37` 模拟摘要 0 差异 | **设计边界（帧初预充缩放）**：帧内变速仅影响下一帧累加器，待解阻内核时评估是否在 `FixedUpdate` 变速后重算同帧余量 |
| `K-D3` | [kernel.cpp](../../engine/kernel/core/kernel.cpp#L252-L290) | `T4b`：`t=0.5s` 触发非帧长整倍跨帧顿帧 `40 ms`（总时长 `1.2s`） | 30 FPS：2 帧 (`66.67ms`)，`ticks=68, visDt=1.133333`；60 FPS：3 帧 (`50.00ms`)，`ticks=69, visDt=1.150000`；120 FPS：5 帧 (`41.67ms`)，`ticks=69 + 0.5 step, visDt=1.158333`；三档 `uiDt=1.200000` 一致、公共前缀 `1..68` 摘要 0 差异 | **已定设计契约**：[docs/kernel.md §3.3](../../docs/kernel.md) 明确到期当帧 `scaledDt = 0` 防止补帧突进，顿帧时长按 `ceil(d/dt)*dt` 量化到帧边界 |
| `K-D4` | [kernel.cpp](../../engine/kernel/core/kernel.cpp#L881-L889)、[clock_domains.cpp](../../engine/runtime_2d/presentation/time/clock_domains.cpp#L150-L160) | `T3a`：`0.5s` 运行 → `0.2s` 手动暂停 → `0.5s` 原始实时恢复（不插零增量重置帧） | 30 FPS：`ticks=58, visDt=0.966667`；60 FPS：`ticks=59, visDt=0.983333`；120 FPS：`ticks=59 + 0.5 step, visDt=0.991667`；三档 `dropSec=0, uiDt=1.200000` 一致、公共前缀 `1..58` 摘要 0 差异；插入 `dt=0` 恢复基线帧（`T3b`）时三档严格 `60 / 60 / 60` 一致 | **已定设计契约**：恢复首实时帧执行基线重置（`suppressed=true`），吞去 `1/fps` 恢复首帧；确定性等时回放应在恢复边界显式插入 `Tick(0)` 基线重置 |
| `K-D5` | [runtime_app_render.cpp](../../engine/runtime_2d/runtime_app_render.cpp) | `StageUpdate` 与 `AdvanceLivePresentationFrame` 表现时钟分域接线 | 修复前：直接将 `ft.uiUnscaledDt` 喂给 `WorldClockController` 且未将 `obs`（含宿主阻塞与恢复首帧置零）及内核 `ft.visualDt`（含 `timeScale`/`hitstop`）分域透传给 `lastClockState`/UI/Tween/Spine/VFX/`UiPresentationBridge`；**修复后（`09c7af2` R19）**：`0.5x` 慢放世界 `+50`/UI `+100`、顿帧 `0.10 s` 世界 `+0`/UI `+100`、宿主阻塞与 `5.0 s` 恢复首帧双域严格 `0.0 s`（零后台时间泄漏）、次帧双域干净恢复 | **已修复并常驻回归（Round 19 `R19-CORE30-36-39`）**：见 [test_tween_painter_w10.cpp](../../tests/presentation/integration/test_tween_painter_w10.cpp) `TestCore30Kd5ClockDomainPassthrough` 与轮次 5 实测 |

---

## 运行与复测

### 轮次 1：`CORE-30-HK-20261224-01`（只读内核硬化回归与固定步事务矩阵）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-24`；运行号 `CORE-30-HK-20261224-01`；执行者 `core-30`（认领人 `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；设备 `Windows-x64-Dev` |
| 构建 | 源码修订 `b5680c0e1092a132e6ebf3dfdaf44946073f4f49`（内核与测试零改动）；Emscripten `3.1.41-git (71634e036d20209a5d81c2b2171e145b44de1e12)`（`NOVA_TOOLCHAIN_ROOT=C:\nv41sdk`）；CMake `4.5.1`；Ninja `1.13.2`；Node `v26.13.0`；Python `3.14.6`；隔离缓存 `%TEMP%\nova-core-30\em_cache_seeded`；目标架构 `wasm32-emscripten`（Release + UBSan + ASan 三档） |
| 环境 | Windows 10 (`10.0.19045`)；离线本地执行；Node `v26.13.0` 无头执行 |
| 执行 | 1. `python -B tests/harden_kernel/verify.py --output "%TEMP%\nova-core-30\hk"` → 退出码 `0`：`[ADR-0012] zero-STL scan OK (5 files)`，UBSan `LIVE (defect_exit=1, clean_exit=0)`，ASan `LIVE (defect_exit=1, clean_exit=0)`；`wasm`、`wasm_undefined`、`wasm_address` 三档均 `checks=11806 failures=0 leaks=0 allocs=12860/12860 overall_hash=3ae998e41e8fe0b7`（`fixed_step_hash=0304ef318232e036`）。<br>2. `python -B tests/harden_kernel/verify_fixed_step.py --output "%TEMP%\nova-core-30\hk_fixed"` → 退出码 `0`：`NOVA_HARDEN_KERNEL_PASS checks=11806 failures=0 leaks=0 reload_cycles=200 overall_hash=3ae998e41e8fe0b7`、`PASS C04 fixed=72 display=8 reference=2 shutdown=3` |
| 原始材料 | 摘要与命令日志：`%TEMP%\nova-core-30\hk\summary.json`、`%TEMP%\nova-core-30\hk\commands.log`、`%TEMP%\nova-core-30\hk_fixed\fixed_step.log` |

### 轮次 2：`CORE-30-BEFORE-20261224-02`（修复前基线 `b5680c0` 探针复现）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-24`；运行号 `CORE-30-BEFORE-20261224-02`；执行者 `core-30`；修复前基线反例 |
| 构建 | 源码修订 `b5680c0e1092a132e6ebf3dfdaf44946073f4f49`（零补丁）；MSVC `19.44.35229.0`（VS 2022 Build Tools x64）；参数 `/std:c++20 /O2 /Ob2 /DNDEBUG /MD /W4 /WX /permissive- /utf-8 /GR- /EHs-c- /fp:precise /Zc:__cplusplus`；输出 `%TEMP%\nova-core-30\probe_msvc_before\probe_core30.exe` |
| 环境 | Windows 10 x64；离线本地执行 |
| 执行 | `%TEMP%\nova-core-30\probe_msvc_before\probe_core30.exe` → 退出码 `1`：`CORE30_PROBE_SUMMARY checks=106 failures=8`。全部 8 项失败精确命中 `P05-D1`（`D1a/D1b` 2 项）、`P05-D2`（1 项）、`P05-D3`（2 项）、`P05-D4`（1 项）、`P05-D5`（`T2d` 60 单位漂移 1 项）与 `P05-D6`（1 项）；并复现只读内核 `K-D1`（`T4c` `consMismatch=1, missingTicks=2400000000000`） |
| 原始材料 | 修复前完整轨迹日志：`%TEMP%\nova-core-30\probe_msvc_before.log` |

### 轮次 3：`CORE-30-AFTER-20261224-03`（修复后四档双平台验证 + P05 套件 + 门禁）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-24`；运行号 `CORE-30-AFTER-20261224-03`；执行者 `core-30`；关联前次失败 `CORE-30-BEFORE-20261224-02` |
| 构建 | 基线 `b5680c0e1092a132e6ebf3dfdaf44946073f4f49` + 独占写集补丁（3 文件）：<br>- [time_types.hpp](../../engine/runtime_2d/presentation/time/time_types.hpp)（SHA-256：`E632FD8A61FC128EA7C88D8F26D0C2151B44D3865DE62F5069688B8D0B56D303`）<br>- [clock_domains.hpp](../../engine/runtime_2d/presentation/time/clock_domains.hpp)（SHA-256：`72C9E09CE46A19CC1D1842AFFA23BE18AE0E5E2261B33BE6F8B7879C6E3D0CFC`）<br>- [clock_domains.cpp](../../engine/runtime_2d/presentation/time/clock_domains.cpp)（SHA-256：`4739936C28C4082D61AC2518117A8EDA83AEE8D1EB6625D8C763A168EC9A88F0`）<br>制品清单与摘要：<br>- MSVC `probe_core30.exe`：`EE262B4677A885CAF8A2717CA58CDA21D565FF795A42D72F68C784B084A8C029`<br>- WASM Release `probe_core30.wasm`：`CE7C99AA2B5A33C1662E9311A8494E7D6869A3801699C03A04840E791B5D382E`<br>- MSVC `nova_p05_time_tests.exe`：`3B9F0ABF10F72552F52088FBF4FBBCDF4DAB458EC8D0DBF61C35B2AC1BDF2D50`<br>- WASM `nova_p05_time_tests.wasm`：`53FB44090D0852523A39269D55F7AC8730772217A0072D990F5A0E075B8E4749`<br>编译参数：MSVC `/std:c++20 /O2 /W4 /WX /GR- /EHs-c- /fp:precise`；Emscripten `-std=c++20 -O2/-O1 -Wall -Wextra -Werror -fno-rtti -fno-exceptions -ffp-contract=off -DNOVA_SINGLE_THREADED=1`（另跑 `-fsanitize=undefined` 与 `-fsanitize=address`） |
| 环境 | 同轮次 1 & 2（Windows 10 x64 + Node `v26.13.0` + Emscripten `3.1.41-git` + MSVC `19.44.35229.0`） |
| 执行 | 1. `probe_core30` 四档实跑全部退出码 `0`：`CORE30_PROBE_SUMMARY checks=114 failures=0`（MSVC Release / WASM Release / WASM UBSan / WASM ASan 四档完整标准输出 `BIT_EXACT_MATCH = True`）。<br>2. `tests/presentation/P05`（`nova_p05_header_purity` + `nova_p05_time_tests`）MSVC 与 WASM 双端全部退出码 `0`：`P05 summary: 8/8 cases passed (1080 checks, 0 failures)`。<br>3. `llvm-nm -C libnova_presentation_time.a` 符号纯度检查：`TOTAL_SYMBOLS=232, FORBIDDEN_STL_HITS=0`；源码零 STL 扫描 `12` 文件 `PASS`。<br>4. `python -B scripts/check_docs.py` → 退出码 `0`（提交前复验）。<br>5. `python -B -m unittest discover -s scripts -p "test_*.py"` → 退出码 `0`（`Ran 122 tests in 40.618s, OK`） |
| 原始材料 | 仓外完整日志：`%TEMP%\nova-core-30\probe_msvc_after.log`、`%TEMP%\nova-core-30\probe_wasm_rel.log`、`%TEMP%\nova-core-30\probe_wasm_ubsan.log`、`%TEMP%\nova-core-30\probe_wasm_asan.log`、`%TEMP%\nova-core-30\p05_msvc_after.log`、`%TEMP%\nova-core-30\p05_wasm_after.log` |

**30 / 60 / 120 FPS 等时回放实测对照总表（摘自 `CORE-30-AFTER-20261224-03` 四档逐字节一致输出）：**

| 场景 | 轨迹输入 | 30 FPS `(ticks / drop / vis / ui)` | 60 FPS `(ticks / drop / vis / ui)` | 120 FPS `(ticks / drop / vis / ui)` | 公共前缀首差 / 结论 |
| --- | --- | --- | --- | --- | --- |
| `T1` 常态 `1.0s` | `1.0x`, `1.000s` | `60 / 0 / 1.000 / 1.000` | `60 / 0 / 1.000 / 1.000` | `60 / 0 / 1.000 / 1.000` | `prefix=60, diff=0`, `hash=e3e56c38879b07c2`（**完全一致**） |
| `T2a` 常速慢放 `0.5x` | `0.5x`, `1.000s` | `30 / 0 / 0.500 / 1.000` | `30 / 0 / 0.500 / 1.000` | `30 / 0 / 0.500 / 1.000` | `prefix=30, diff=0`, `hash=ce7e33a5a64ee932`（**完全一致**） |
| `T2b` 帧内切慢放 | `tick=15` 切 `0.5x` | `38 / 0 / 0.633 / 1.000` | `37+0.5 / 0 / 0.625 / 1.000` | `37+0.5 / 0 / 0.625 / 1.000` | `prefix=37, diff=0`；30 FPS 第 8 帧预充差 `+1` 步（`K-D2`） |
| `T2c/T2d` 表现根 `0.5x` / `0.3x` | `PlaybackRoot`, `1.0s` | `0.5x: 720M` / `0.3x: 432,004,394` | `0.5x: 720M` / `0.3x: 432,004,394` | `0.5x: 720M` / `0.3x: 432,004,394` | 修复 `P05-D5` 后 30/60/120 **零漂移**（修复前差 60 单位） |
| `T3a` 手动暂停+原始恢复 | `0.5s`+停`0.2s`+`0.5s` | `58 / 0 / 0.967 / 1.200` | `59 / 0 / 0.983 / 1.200` | `59+0.5 / 0 / 0.992 / 1.200` | `prefix=58, diff=0`；恢复首帧重置吞 `1/fps`（`K-D4`），UI 全程 `1.200s` |
| `T3b` 手动暂停+`dt=0` 基线 | 同 `T3a`+`Tick(0)` | `60 / 0 / 1.000 / 1.200` | `60 / 0 / 1.000 / 1.200` | `60 / 0 / 1.000 / 1.200` | `prefix=60, diff=0`, `hash=e3e56c38879b07c2`（**完全一致**） |
| `T4a` 对齐顿帧 `100ms` | `t=0.5s` 顿 `0.100s` | `66 / 0 / 1.100 / 1.200` | `66 / 0 / 1.100 / 1.200` | `66 / 0 / 1.100 / 1.200` | `prefix=66, diff=0`, `hash=da03aded276f41d9`（**完全一致**） |
| `T4b` 跨帧顿帧 `40ms` | `t=0.5s` 顿 `0.040s` | `68 / 0 / 1.133 / 1.200` | `69 / 0 / 1.150 / 1.200` | `69+0.5 / 0 / 1.158 / 1.200` | `prefix=68, diff=0`；到期零补帧量化 `ceil(40/dt)*dt`（`K-D3`） |
| `T4c` 帧内顿帧 `100ms` | `tick=15` 顿 `0.100s` | `65 / 0.017 / 1.067 / 1.200`（R18 修复后） | `66 / 0 / 1.083 / 1.200` | `66 / 0 / 1.092 / 1.200` | `prefix=65, diff=0`, **`consMismatch=0`**（R18 修复 `K-D1`：30 FPS 第 8 帧精确记入 `1` 整步丢弃） |
| `T5a` 补步上限 `120ms` | `0.2s`+`120ms`+`0.5s` | `46 / 0.050 / 0.820 / 0.820` | `46 / 0.050 / 0.820 / 0.820` | `46 / 0.050 / 0.820 / 0.820` | `prefix=46, diff=0`, `consMismatch=0`, `hash=4e2d0be569a9c426`（**完全一致**） |
| `T5b` 帧长+补步 `500ms` | `0.2s`+`500ms`+`0.5s` | `46 / 0.433 / 0.950 / 0.950` | `46 / 0.433 / 0.950 / 0.950` | `46 / 0.433 / 0.950 / 0.950` | `prefix=46, diff=0`, `consMismatch=0`, `hash=4e2d0be569a9c426`（**完全一致**） |
| `T6b` 综合对齐全场景 | 常+`0.5x`+顿+停+`120ms` | `37 / 0.050 / 0.670 / 1.120` | `37 / 0.050 / 0.670 / 1.120` | `37 / 0.050 / 0.670 / 1.120` | `prefix=37, diff=0`, `consMismatch=0`, `hash=68e3f235eb0ed8fa`（**完全一致**） |

### 轮次 4：`CORE-30-R18-20261225-04`（Round 18 内核 `K-D1` 与 `CORE-07` 时间控制原子回滚修复 + 双工具链验证）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-25`；运行号 `CORE-30-R18-20261225-04`；执行者 `r18-core07-30-kern`（认领人 `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；关联前次 `K-D1` 反例 `CORE-30-BEFORE-20261224-02` 及 [CORE-07](CORE-07.md) `K4a` 反例 |
| 构建 | 基线 `6275853` + `R18-CORE07-30-KERN` 独占写集补丁（零 ABI 变更、严格 ADR-0012 零 STL）：<br>- [kernel.hpp](../../engine/kernel/core/kernel.hpp)（SHA-256：`A07775A4A774277AA90A3588395EB69EC1F00174E79508A785775EB5BBD748ED`）<br>- [kernel.cpp](../../engine/kernel/core/kernel.cpp)（SHA-256：`AA708C64C2B58BE97CDCC61EE7CB4DE09B9AD590FBE4F37AD92C541F4A6CBF56`）<br>- [test_harden_kernel.cpp](../../tests/harden_kernel/test_harden_kernel.cpp)（SHA-256：`0312CE09EDB9867C6B44DE3E74E6CD586528300753D7775767145EE2B047192C`）<br>- [verify_fixed_step.py](../../tests/harden_kernel/verify_fixed_step.py)（SHA-256：`42B22FE9746F6BEBA2E0329C2D344252D1DAE8D6FFA86C12B59CE7E51B67B872`）<br>工具链：Emscripten `3.1.41-git`（`C:\nv41sdk\env.ps1`，CMake `4.5.1`，Ninja `1.13.2`，Node `v26.13.0`）+ Visual Studio 17 2022 MSVC `19.44.35229.0` x64 Release（`-DRMLUI_SOURCE_DIR=C:/AA/.temp/NovaEngine/deps/rmlui-58c75153`）；仓外临时目录 `D:\nova-tmp\r18-core07-30-kern`（交付前已清理） |
| 环境 | Windows 10 x64 (`10.0.19045`)；Python `3.14.6`；离线本地执行 |
| 执行 | 1. `python -B tests/harden_kernel/verify.py --output D:\nova-tmp\r18-core07-30-kern\hk` → 退出码 `0`：`[ADR-0012] zero-STL scan OK (6 files)`，UBSan/ASan 自检均 `LIVE`；`wasm`、`wasm_undefined`、`wasm_address` 三档均 `checks=11901 failures=0 leaks=0 allocs=12877/12877 overall_hash=c6769b043ab31ae4`（`PASS targets=3`）。<br>2. `python -B tests/harden_kernel/verify_fixed_step.py --output D:\nova-tmp\r18-core07-30-kern\fs` → 退出码 `0`：`NOVA_HARDEN_KERNEL_PASS checks=11901 failures=0 leaks=0 reload_cycles=200 overall_hash=c6769b043ab31ae4`、`PASS C04 fixed=72 display=8 reference=2 shutdown=3`、`PASS CORE07_CORE30_KERNEL checks=3845 failures=0 leaks=0`。<br>3. `test_harden_kernel.cpp` 额外交叉验证：Emscripten WASM UBSan（`-fsanitize=undefined -fno-sanitize-recover=all`）、WASM ASan（`-fsanitize=address -fno-sanitize-recover=all`）及 MSVC x64 Release（`/W4 /WX /GR- /EHs-c-`）三档全部退出码 `0`：`PASS CORE07_CORE30_KERNEL checks=3845 failures=0 leaks=0`。<br>4. MSVC VS 17 2022 x64 Release 回归：<br>   - `nova_runtime_gameplay_w10_tests.exe` → 退出码 `0`：`nova_runtime_gameplay_w10_tests: ALL PASSED (W10 + W12 + CORE-07, 0 leaks)`；<br>   - `nova_runtime_2d_tests.exe` → 退出码 `0`：`PASS: engine/runtime_2d test suite (0 failures)`；<br>   - `nova_wave_integration_tests.exe` → 退出码 `0`：`NOVA_WAVE8_INTEGRATION_TESTS PASS checks=12940 failures=0 leaks=0`。<br>5. `python -B scripts/check_docs.py` → 退出码 `0` |
| 原始材料 | 仓外验证日志于 `D:\nova-tmp\r18-core07-30-kern`（验收完成后按要求清理）；常驻自动化回归已入库 [test_harden_kernel.cpp](../../tests/harden_kernel/test_harden_kernel.cpp) 与 [verify_fixed_step.py](../../tests/harden_kernel/verify_fixed_step.py) |

### 轮次 5：`CORE-30-R19-20261225-05`（Round 19 `K-D5` 运行时分域透传闭合 + 端到端全量回归）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-25`；运行号 `CORE-30-R19-20261225-05`；执行者 `r19-core30-36-39`（认领人 `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；关联前次 `K-D5` 缺口记录 |
| 构建 | 基线 `09c7af2` + `R19-CORE30-36-39` 补丁（严格 ADR-0012 零 STL、零公共 ABI 破坏）：<br>- [runtime_app_render.cpp](../../engine/runtime_2d/runtime_app_render.cpp)（SHA-256：`DA8218F326DB3F329E98C9BA4090912280AB61713B5A3579B7832233595FF8E5`）<br>- [test_tween_painter_w10.cpp](../../tests/presentation/integration/test_tween_painter_w10.cpp)（SHA-256：`580DB983776492022E2A25FA55A11E9F8D00544B3777C701E540CACBE9DD7756`）<br>工具链：Visual Studio 17 2022 MSVC `19.44.35229.0` x64 Release（`-DRMLUI_SOURCE_DIR=C:/AA/.temp/NovaEngine/deps/rmlui-58c75153`）+ Emscripten `3.1.41-git`（`C:\nv41sdk\env.ps1`）；仓外目录 `D:\nova-tmp\r19-core30-36-39`（交付前已清理） |
| 环境 | Windows 10 x64 (`10.0.19045`)；Python `3.14.6`；离线本地执行 |
| 执行 | 1. `test_tween_painter_w10.exe` → 退出码 `0`：`PASS test_tween_painter_w10 (8/8 suites: ... + CORE-30 K-D5, 0 leaks)`（`TestCore30Kd5ClockDomainPassthrough` 验证慢放 `0.5x`、顿帧 `0.10 s`、宿主阻塞、`5.0 s` 恢复首帧零泄漏与次帧双域恢复）。<br>2. `nova_runtime_2d_tests.exe` → 退出码 `0`：`PASS: engine/runtime_2d test suite (0 failures)`。<br>3. `nova_wave_integration_tests.exe` → 退出码 `0`：`NOVA_WAVE8_INTEGRATION_TESTS PASS checks=13035 failures=0 leaks=0`。<br>4. `nova_runtime_gameplay_w10_tests.exe` → 退出码 `0`：`nova_runtime_gameplay_w10_tests: ALL PASSED (W10 + W12 + CORE-07, 0 leaks)`。<br>5. `nova_p23_live_runtime_e2e.exe` → 退出码 `0`：`PASS nova_p23_live_runtime_e2e (4node=0 nef1=0 vfxQuads=0 spriteSegs=1 novaViewCb=18 qWin=1/1 leaks=0)`。<br>6. `python -B scripts/check_docs.py` → 退出码 `0`（0 断链、0 STL 违规） |
| 原始材料 | 仓外临时目录 `D:\nova-tmp\r19-core30-36-39`（验收后已清理）；常驻回归已入库 [test_tween_painter_w10.cpp](../../tests/presentation/integration/test_tween_painter_w10.cpp) |

---

## 分项判定与独立复核

按 [完成标准 15 项检查](../../docs/engineering/DEFINITION_OF_DONE.md) 逐项记录：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | --- | --- |
| 01 功能 | 30/60/120 FPS 等时轨迹覆盖常态、慢放、暂停/恢复、顿帧与补步上限；比较固定步、丢时、表现与 UI 时钟 | `CORE-30-AFTER-20261224-03`（`probe_core30` `114/114` + `P05` `1,080/1,080`）与 `CORE-30-HK-20261224-01`（`harden_kernel` `11,806/11,806`） | 通过 | `presentation/time/` 六项缺陷已闭合；内核帧内顿帧丢时记账归入 02/03 阻塞项 |
| 02 边界 | 帧长上限 `250ms`、子步上限 `4`、非二进倍率 `0.3x`、后台阻塞恢复、纯重绘与未激活根边界、帧内顿帧丢时守恒、严格零 STL 与写集隔离 | `CORE-30-AFTER-20261224-03` 修复并全绿 `P05-D1..D6`；`CORE-30-R18-20261225-04` 修复 [kernel.cpp](../../engine/kernel/core/kernel.cpp#L1090-L1110) `K-D1` 并通过 `T4c`（30/60/120 FPS 全帧 `consMismatch=0`）与 `clamp+hitstop`/`onCommit` 复合边界回归 | 通过 | 无 |
| 03 错误 | 非有限数（NaN/±Inf）、负时间、非法倍率/余数、越界容量与步号溢出均失败关闭零副作用 | `CORE-30-HK-20261224-01`（`harden_kernel` Suite 6/7）、`CORE-30-AFTER-20261224-03`（`P05` Case 1/5/7 + `T7-D2`）与 `CORE-30-R18-20261225-04` 全绿 | 通过 | 无 |
| 04 恢复 | 失败前与修复后同输入对照；固定步 `First`/`FixedUpdate`/`PostUpdate`/`onSeal`/步中 `Shutdown` 失败原子回滚 `TimeScale`/`Hitstop`，下一次有效步按失败前时间态执行 | `CORE-30-BEFORE-20261224-02` → `CORE-30-AFTER-20261224-03` 与 `CORE-30-R18-20261225-04` 完整对照；`verify_fixed_step.py` 72 项固定步故障回滚与 `test_harden_kernel.cpp` `3,845` 项检查四档全绿 | 通过 | 无 |
| 05 生命周期 | 创建、重初始化、切世界、`RestartPlayback`、销毁后状态与代次归零 | `CORE-30-HK-20261224-01`（200 轮重载零增长）与 `CORE-30-AFTER-20261224-03`（`P05` Case 4/6/7 + `probe_core30` 每场景干净停机销毁）全绿 | 通过 | 无 |
| 06 内存 | 退出 `ActiveCount == 0 && ActiveBytes == 0`，热路径零堆分配，WASM ASan/UBSan 零报错 | `CORE-30-HK-20261224-01`（`allocs=12860/12860, active=0/0`，ASan/UBSan `LIVE`）与 `CORE-30-AFTER-20261224-03`（`probe_core30` WASM ASan/UBSan 0 错 0 泄漏） | 通过 | 无 |
| 07 并发 | 单线程与多工作线程下时间域与回放一致 | 本轮验证为单线程确定性时钟/回放核心（`workers = 0` / `-DNOVA_SINGLE_THREADED=1`） | 未测 | 关联 CORE-16 / `Runtime2D` 多工作线程端到端联测 |
| 08 性能 | 整数时间域零堆分配；120 帧耗时分位数计算零堆分配 | `CORE-30-HK-20261224-01` 验证 `KernelTimeScaleController` 与 `FrameTimingRing` 0 堆分配；未单独执行 30 分钟长稳基准 | 未测 | 长稳帧时分布归属 `SUST-02` 与同版性能门禁 |
| 09 跨端 | 同源同输入在四端目标（Windows、Android、iOS、Web 桌面与移动浏览器）下逐位一致 | `CORE-30-AFTER-20261224-03`：Windows MSVC x64 Release 与 Node Emscripten WASM32 Release / UBSan / ASan 四档 `probe_core30` 输出 `BIT_EXACT_MATCH = True`（`114/114`），`P05` 双端 `1,080/1,080` 一致；**Android、iOS、桌面浏览器与移动浏览器真机均未实跑** | 未测 | 已完成 Windows 原生 x64 + Node WASM32 无头逐位对照；按 [ADR-0024](../../docs/adr/0024-four-platform-delivery.md) 与 [证据模板](../../docs/templates/EVIDENCE.md) 待补齐四端正式宿主及真机浏览器实跑后才可判通过 |
| 10 正式集成 | `EngineApp`、`WorldClockController` 及 `Runtime2DApp` 消费链 | `CORE-30-R19-20261225-05`：已在 [runtime_app_render.cpp](../../engine/runtime_2d/runtime_app_render.cpp) 闭合 `K-D5` 四域分域透传，`test_tween_painter_w10`（`TestCore30Kd5ClockDomainPassthrough`）、`nova_runtime_2d_tests`、`nova_wave_integration_tests`、`nova_runtime_gameplay_w10_tests` 与 `nova_p23_live_runtime_e2e` 全部通过且 0 泄漏 | 通过 | 无 |
| 11 真实制品 | 仓外干净构建并记录修订、开关、工具链与 SHA-256 | `CORE-30-HK-20261224-01` 与 `CORE-30-AFTER-20261224-03` 均在 `%TEMP%\nova-core-30` 仓外独立构建并记录完整制品 SHA-256 | 通过 | 正式游戏 Web/Native 导出包随 `C26-01` 同批构建验证 |
| 12 可观测性 | 每场景记录 `frames`、`ticks`、`backlog`、`dropped`、`visDt`、`uiDt`、`consMismatch`、`firstDigestDiffTick` 与完整摘要 | `probe_msvc_before.log`、`probe_msvc_after.log`、`probe_wasm_*.log`、`hk/summary.json` 完整留存 | 通过 | 无 |
| 13 自动化回归 | `harden_kernel` + `verify_fixed_step`（含 `test_harden_kernel.cpp`）+ `P05` + MSVC Runtime2D 套件 + `check_docs.py` 全绿 | `CORE-30-R18-20261225-04`：`verify.py` 三档 `11,901` 项、`verify_fixed_step.py` `C04(72/8/2/3)` + `CORE07_CORE30_KERNEL(3,845×4 档)`、MSVC `nova_runtime_gameplay_w10_tests` / `nova_runtime_2d_tests` / `nova_wave_integration_tests(12,940)` 及 `check_docs.py` 全部退出码 `0` | 通过 | `P05-D1..D6` 回归仍可按需转入 `tests/presentation/P05/test_p05_time.cpp` |
| 14 兼容 | 不破坏公共 API / 既有行为，遵守 ADR-0012 零 STL | `kernel.hpp` 零结构/ABI 变更，`verify.py` 6 文件零 STL 扫描与 `llvm-nm` 符号/WASM 导入纯度全绿；`libnova_presentation_time.a` `0` 禁用 STL 符号（232 符号） | 通过 | 无 |
| 15 独立复核 | 由实现者之外的复核人重跑探针与套件、核对补丁与阻塞判定 | 待 `@rev-r19-b` 独立复核 Round 19 `K-D5` 补丁 | 未测 | 交由 `@rev-r19-b` 复核 Round 19 提交与 `K-D5` 端到端回归 |

### 独立复核记录

- 复核人：待填（`@rev-r19-b`）
- 日期：待填
- 复现命令与运行号：待填
- 分项意见与结论：待填
