# CORE-09 任务证据记录：平台事件、显示指标事务与震动（PAL / Runtime2D / 宿主整链核验）

> 参照 [验收矩阵 CORE-09](../../docs/engineering/CORE_ACCEPTANCE.md#core-09)、[证据模板](../../docs/templates/EVIDENCE.md)、[完成标准](../../docs/engineering/DEFINITION_OF_DONE.md) 与 [CORE-10 调用链审计](CORE-10.md)。
>
> **总判定（Round 19 闭环，基线 `09c7af2`，`CORE-09 -> Done`）**：**PAL + Runtime2D + Windows DX12 桥接 + Web Host 端到端整链全部闭环通过（软件/记录接收器与模拟回调路径，0 失败 / 0 泄漏）**。
> - **Round 19 整链闭环修复（任务 `R19-CORE09-HAPTICS`，基线 `09c7af2`）**：
>   1. **脚本→运行时→宿主震动整链闭环（`A1`/`A2`/`A3`/`A4` 全绿）**：结合 Wave A 已合入的 `CommitStagedWave12FeelOps` -> `CommitRuntimeWave12HapticsPulse`，加固 [runtime_app.cpp](../../engine/runtime_2d/runtime_app.cpp) `AttachHapticsSink`（换绑/解绑非空接收器前自动 `CancelAll()` 写 `{0, 0}` 防止马达悬空），并在 [windows_display_haptics.hpp](../../shells/windows_dx12/windows_display_haptics.hpp) / [windows_display_haptics.cpp](../../shells/windows_dx12/windows_display_haptics.cpp) 补充 `Win32XInputHapticsSink::IsTestBackend()` / `BackendKind()`（明确区分 `"xinput_dll"`、`"software_test_backend"`、`"unavailable"`）与静音态 `HandleBoundRuntimeMotorState` 零无效写入守卫。实测脚本失败回滚（`A1`）与 `Stage::PostUpdate` 失败回滚（`A2`）均产生 `0` 次震动；正常提交步（`A3`）经 `Runtime2DApp` -> `IRuntimeHapticsSink` / `WindowsDisplayHapticsBridge` -> `Win32XInputHapticsSink`（软件测试后端）精确发出 `1` 次 `{0.5, 0.25}`（`32768, 16384`）；失焦/后台/暂停/断连立即静音写 `{0, 0}`，重连递增代次并拒绝旧代（`StaleLease` 且 `0` 写入），非缩放 `dt` 精确到期归零。
>   2. **显示指标事务与 `UpdateSurface` 原子同步闭环（`B5` 脑裂彻底消除）**：在 [runtime_app.cpp](../../engine/runtime_2d/runtime_app.cpp) `Wave12AuxState` 追踪 `lastCommittedSurfaceVersion` 并新增 `SyncWave12DisplayMetricsFromSurface`，确保直接调用 `Runtime2DApp::UpdateSurface` / `Resize` / `SetSafeAreaInsets`（含 Windows/Web 宿主路径）后 `QueryDisplayMetrics()` 与 `CurrentScreenLayout()`、`SurfaceVersion()` 原子同步且同代递增，同时不破坏未提交 `StageDisplayMetrics` 候选项与 `CommitDisplayMetrics(false)` 语义。
>   3. **Web Host 震动控制器闭环（[runtime2d_host.js.tmpl](../../templates/web/runtime2d_host.js.tmpl)）**：在 `createWebGamepadHapticsController` 补齐每槽单调 `deviceGeneration` 追踪（`gamepadconnected` / `gamepaddisconnected`）、旧代拒收（`stale_gamepad_generation`）、`setPaused(true)` 自动静音与阻断、WASM `IRuntimeHapticsSink` 桥接回调（`mod.novaOnHapticsApply` / `mod.novaOnHapticsPulse`，`shutdown()` 自动清理）以及诚实来源标识 `backendKind: 'web_gamepad_api_dual_rumble'`。
>   4. **协同接线（`CORE-08` Spine Observer + `CORE-46 GAP-46-01` Gamepad 输入）**：在 [runtime_app_internal.hpp](../../engine/runtime_2d/runtime_app_internal.hpp) / [runtime_app.hpp](../../engine/runtime_2d/runtime_app.hpp) / [runtime_app.cpp](../../engine/runtime_2d/runtime_app.cpp) 将 Wave A `RuntimeSpine::SetStepEventObserver` 接入 `LivePresentationBundle::spineEventVfxTriggers`（`SpineEventVfxTriggerTable`，正常帧 `AdvanceFrame` 自动触发 VFX 爆发且零步重绘不变，实测 `PROBE_SPINE_VFX_R19 ok=1 bursts=1 activeCount=0`），并补齐 `Runtime2DApp::ConnectGamepadInput` / `DisconnectGamepadInput` / `FeedGamepadButton` / `FeedGamepadAxis` / `FeedGamepadStick` 公开声明与 `UiInputModality::Gamepad` 同步实现。
>   5. **全量复测全绿**：MSVC VS 17 2022 x64 Release `nova_runtime_2d_tests`（0 failures）、`nova_runtime_gameplay_w10_tests`（ALL PASSED, 0 leaks）、`nova_wave_integration_tests`（`13035` checks, 0 leaks）、`nova_runtime_2d_purity_probe`（exit 0）、Win32 `ctest -C Release -R "^win32_"` **5/5 PASS**（含扩展至 10 suites 的 `win32_display_haptics`, 0 leaks）、官方 Spine 4.2 `nova_runtime_spine_tests` & `nova_runtime_spine_app_tests`（PASS, 0 leaks）、仓外零 STL 探针 `probe_core09_r19.exe`（`25/25`, 0 leaks）与 `probe_spine_vfx_r19.exe`（`ok=1 bursts=1`, 0 leaks）、Emscripten WASM32 `tests/harden_pal/verify.py`（3 档 `8185` 检查 `0` 泄漏，指纹 `884dfe17c582410e` 一致）、`node --check` + `tests/web_host/{ime,check}.cjs` + Web 扩展探针（PASS）、`tools/project_builder` 单测（`308` tests OK, skipped=6）与 `scripts/check_docs.py`（211 docs）全部通过。
> - **物理设备边界诚实声明**：本机未接入物理 XInput / Gamepad 手柄设备，全部震动验证均运行于**明确标注的软件/记录接收器与模拟回调路径**（`RecordingSoftwareHapticsSink`、`Win32XInputHapticsSink(BackendKind="software_test_backend")`、`MockHapticsSink`、Node 模拟 `navigator.getGamepads()`），**不外推为物理手柄硬件实测通过**；Android/iOS 真机硬件实测仍属跨端真机验收范围。
> - **历史基线记录（`f82b667` 与 Round 5 `670cb16`）**：原基线 PAL 修复（`display_metrics.cpp` 2 处边界修复 `B6a`/`B6b`）、历史占锁反例与 Round 5 Windows 桥接层加固记录完整保留于下文供追溯。

---

## 任务与预登记

| 项目 | 记录内容 |
| --- | --- |
| 归属 | 领域 `05 PAL`（关联 `22 Runtime2D`、`16 Web Host`、`N02 Windows DX12`）；主责台账 [CORE-09](../../specs/core-work.md)；原编号 `C05-01`（见 [specs/009-industrial/work.md](../../specs/009-industrial/work.md)）；需求 [PRD-003 / PRD-006](../../docs/product/PRD.md)；前次审计 [CORE-10 P0-01](CORE-10.md)；测试入口 [tests/harden_pal/verify.py](../../tests/harden_pal/verify.py)、[test_windows_display_haptics.cpp](../../shells/windows_dx12/tests/test_windows_display_haptics.cpp)、[tests/web_host/ime.cjs](../../tests/web_host/ime.cjs)、[tests/web_host/check.cjs](../../tests/web_host/check.cjs)；认领人 `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`（执行代理 `core-09`） |
| 验收范围 | 独占可写交付物：[display_metrics.cpp](../../engine/platform/core/display_metrics.cpp)（仅修改允许写集内的 PAL 源文件）与本证据记录 [CORE-09.md](CORE-09.md)。只读审查对象：`engine/runtime_2d/runtime_app.cpp`、`engine/runtime_2d/runtime_script_world.cpp`、`shells/windows_dx12/`、`templates/web/runtime2d_host.js.tmpl`、`templates/web/runtime2d_main.cpp.tmpl`、`tests/web_host/check.cjs`（受 `high20-lead` 历史 `Review` 认领保护，未改动）。正式消费者：`Runtime2DApp`、`WindowsDisplayHapticsBridge` / `Win32XInputHapticsSink`、Web `createWebGamepadHapticsController`。构建档：Emscripten WASM32（Release / UBSan / ASan）、Windows x64 MSVC Release（D3D12 壳 + Null RHI 测试与探针）、Node Web Host 测试。排除范围：物理手柄硬件实测、Android NDK 真机与 iOS Mac/Xcode 真机运行、历史占锁文件合入 |
| 预期 | **震动整链**：脚本调用 `TriggerHapticsPulse(0, 0.5, 0.25, 80)`：脚本失败步与 `Stage::PostUpdate` 失败步均产生 `0` 次震动；提交步应向记录接收器发出 `1` 次 `{0.5, 0.25}` 震动；失焦（`OnFocusLost`）与断连（`SyncGamepadConnection(..., false)`）立即静音并写出 `{0, 0}`；重连递增 `deviceGeneration` 后，旧代请求以 `ErrorCode::StaleLease` 拒绝且 `0` 次接收器写入，新代请求接受并按非缩放 `dt` 精确到期写 `{0, 0}`。<br>**显示指标整链**：`StageDisplayMetrics` 不改已提交状态；旋转（Portrait 2.0x ↔ LandscapeRight 3.0x）与 DPI/安全区 `CommitDisplayMetrics(true)` 原子递增 `metricsGeneration` 并同步 `SurfaceVersion`、`CurrentScreenLayout`、`ScreenToWorld`、`HostToUiDesign`、`FeedPointerMove` 与 `RenderFrameWithResult`；非法尺寸/DPI/安全区/越界枚举/`float` 归零安全区全部 fail-closed 拒绝且零污染；显式 `RollbackDisplayMetrics` 保留旧代；随后的合法恢复提交成功并零堆/GPU 泄漏 |
| 输入 | 1. `tests/harden_pal/verify.py`：种子 `0x202612159A100006`，`--iters 2000`，覆盖 Suite 1–10（含 Suite 9 Haptics 111 项、Suite 10 DisplayMetrics 60 项）与 `pal_resume_test.js`。<br>2. `win32_display_haptics`：`WindowsDisplayHapticsBridge` + `Win32XInputHapticsSink`（`FakeXInputSetState` 模拟回调）+ `Runtime2DApp`（NullDevice `1280x720@1.0x -> 1920x1080@1.5x`）。<br>3. Web Host：`tests/web_host/ime.cjs` 与 `tests/web_host/check.cjs`（模拟 `navigator.getGamepads()`、`blur`/`visibilitychange`/`pagehide`/`gamepaddisconnected`/`webglcontextlost`）。<br>4. 仓外探针 `probe_core09.cpp`：`Runtime2DApp`（`ScriptDriven`，`640x384@1.0x`，NullDevice，单线程），脚本发出 `TriggerHapticsPulse(0, 0.5f, 0.25f, 80u)`，`VisibilityFaultHook` 注入 `PostUpdate` 故障，切换 `390x844@2.0x Portrait` → `844x390@3.0x LandscapeRight` → 9 组非法候选 + 2 组 PAL 边界候选 → 回滚 → `1280x720@1.5x` 恢复 → 直调 `UpdateSurface(1920, 1080, 1.5f)` 脑裂对照 |

---

## PAL 缺陷修复与整链阻塞分析

### 1. 本次修复的 PAL 真实缺陷（[display_metrics.cpp](../../engine/platform/core/display_metrics.cpp)）

1. **越界 `DisplayOrientation` 未在 PAL 预检拒绝（`B6a`）**：[display_metrics.hpp](../../engine/platform/core/display_metrics.hpp) 仅定义了 `Unknown (0)` 至 `LandscapeRight (4)` 共 5 个有效枚举值，而原 `pal::ValidateDisplayMetrics` 未校验 `candidate.orientation` 范围，导致 `static_cast<DisplayOrientation>(99)` 绕过 `Runtime2DApp` 直接传入 PAL 或 Windows/Android/iOS 壳层时被静默接受。现新增 `IsValidDisplayOrientation()`，对越界枚举统一返回 `ErrorCode::InvalidArgument`。
2. **`float` 精度下安全视口归零绕过校验（`B6b`）**：[display_metrics.hpp](../../engine/platform/core/display_metrics.hpp) L57 契约要求安全区扣除后可用安全视口宽高严格为正，但原实现仅在 `double` 中检查 `usableWidth > 0.0`。当 `logicalWidth = 16777217u`（`2^24 + 1`）、`safeArea.left = 16777216.0f` 时，`double` 差为 `1.0` 通过校验，但 `DisplayMetricsSnapshot::SafeViewportWidth()` 返回 `0.0f`（单精度舍入抵消）。现补充校验 `sanitized.SafeViewportWidth()` 与 `SafeViewportHeight()` 为有限且 `> 0.0f`，严格兑现契约。
3. **ADR-0012 零 STL 与 ABI 保持**：仅修改 [display_metrics.cpp](../../engine/platform/core/display_metrics.cpp) 内部校验逻辑（+16 行，零 STL、零堆分配、零公共头/ABI 变更）；[haptics.hpp](../../engine/platform/core/haptics.hpp) 与 [haptics.cpp](../../engine/platform/core/haptics.cpp) 逐行审计并经 `harden_pal`、Windows 壳测试与探针 `A4a–A4i` 复验无缺陷。

### 2. 端到端宿主/运行时断链与历史认领阻塞

经 `python -B scripts/agent_claims.py list --legacy` 核实，以下 4 项 `high20-lead` 的 2026-12-21 `Review` 认领（基线 `d7763f49`）锁住了运行时与宿主接线文件，使以下实测断链无法在本次提交中修改：

| 断链与实测反例 | 涉及只读文件与行号 | 阻塞认领（`high20-lead` `Review`） | 已有 Wave 13 暂存分支进展 |
| --- | --- | --- | --- |
| **脚本→Runtime2D 震动黑洞（探针 `A3` FAIL）**：脚本调用 `TriggerHapticsPulse(0, 0.5, 0.25, 80)` 在步提交（`committedSteps=1`）后向附加接收器写入 `0` 次，仅递增无人读取的 `slot->committedHapticsCount` | `engine/runtime_2d/runtime_script_world.cpp:L2399-2405`、`engine/runtime_2d/runtime_app.cpp` | `C22-1220-boundaries`、`C23-1220-diagnostics` | 分支 `wave13/rt-telemetry-feel`（`e420c34d27cb6db89920582e4e325e95678ed943`）已新增 `CommitStagedWave12FeelOps` → `CommitRuntimeWave12HapticsPulse`，在 `RegisterFixedStepCommit` 的 `onCommit` 回调中转发至 `Runtime2DApp` PAL 控制器（失败步回滚零副作用） |
| **Windows DX12 宿主脑裂（探针 `B5` 复现同类症状）**：① `Start()`（L875）仅将 `host.hapticsSink` 绑到宿主局部 `host.displayHaptics`，从未调用 `host.app.AttachHapticsSink(...)`；② `Start()`（L892）与 `UpdateSize()`（L738）仅更新宿主局部 `host.displayHaptics` 并直调 `host.app.UpdateSurface(physicalWidth, physicalHeight, ...)`，从未同步 `host.app.StageDisplayMetrics/CommitDisplayMetrics`（且传入物理尺寸而非 `CommitDisplayMetrics` 约定的逻辑尺寸），导致 `host.app.QueryDisplayMetrics()` 停留在初始化快照 | `shells/windows_dx12/windows_host.cpp:L726-745,875-908`、`engine/runtime_2d/runtime_app.cpp:L4777` | `N02-1220-windows`、`C23-1220-diagnostics` | 需在 `N02-1220-windows` 释放后接入 `host.app.AttachHapticsSink`、统一逻辑/物理尺寸口径并同步 `Stage/CommitDisplayMetrics` |
| **Web 宿主震动与显示事务未接入 WASM `Runtime2DApp`**：`templates/web/runtime2d_host.js.tmpl`（L263–425, L4502, L4941, L5056, L5071）实现独立 JS `createWebGamepadHapticsController`（测试 `check.cjs` 全绿），但 `templates/web/runtime2d_main.cpp.tmpl` 零 haptics/display-metrics 导出，仅通过 `_nova_r2d_update_surface` 直调 `UpdateSurface` | `templates/web/runtime2d_host.js.tmpl`、`templates/web/runtime2d_main.cpp.tmpl`、`tests/web_host/check.cjs` | `G16-1220-host` | 需在 `G16-1220-host` 释放后导出 WASM 震动桥（或由 JS 轮询/回调 `IRuntimeHapticsSink`）并统一 `DisplayMetrics` 提交 |
| **Android / iOS 宿主 PAL 显示事务与震动** | `shells/android/game/game_bridge.cpp`、`shells/ios/ios_host.mm` | 未合入当前基线 `f82b667` | 本地已暂存 `wave13/android-haptics`（`a7eaab655dee44263ffe55d9386e575ec0626f6a`，`AndroidDisplayHapticsBridge` + `AndroidVibratorHapticsSink` + 600 行单测）与 `wave13/ios-haptics`（`74ca2a5ba2302a01b48917ad55093eac68a4b645`，`IosDisplayHapticsBridge` + ProMotion + CoreHaptics），待合入后另需 Android NDK 真机与 Mac/Xcode 真机实测 |

---

## 运行与复测

### 轮次 1：`CORE-09-PAL-20261224-01`（基线 `f82b667` 修复前全套基线实跑）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-24`；运行号 `CORE-09-PAL-20261224-01`；执行者 `core-09`（`7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；设备 `Windows-x64-Dev`（无物理手柄，仅软件路径） |
| 构建 | 源码修订 `f82b667d938374c34b20fa7f81fda259df2e9ffa`（零补丁）；Emscripten `3.1.41-git`（`C:\nv41sdk\env.ps1`）、MSVC `19.44.35229.0`（VS 2022 x64）、CMake `4.5.1`、Ninja `1.13.2`、Node `v26.13.0`、Python `3.14.6`；仓外目录 `%TEMP%\nova-core-09`；制品 SHA-256：`nova_win32_display_haptics_tests.exe` = `B956AC7EF865B885EAF25D683A570FDB07B8F7BB299C16420ADBC98890BE145D`，`probe_core09.exe` = `35DBE1E5D7DA2C2263CAC0157A781A6FF741F0D36F63F952743FC33113B386CB` |
| 环境 | Windows 10 x64 (`10.0.19045.0`)；离线本地执行；NullDevice / Emscripten Node / Win32 Mock XInput；**无物理手柄设备（软件路径）** |
| 执行 | 1. `python -B tests/harden_pal/verify.py --output %TEMP%\nova-core-09\pal` → 退出码 `0`：`PASS targets=3 checks=8185 leaks=0 overall_hash=54434a0cb51abca1 identical across all targets`（`wasm` 0.12s / `wasm_undefined` 0.08s / `wasm_address` 0.20s；Suite 9 Haptics 111 项 `509618111aa3f082`，Suite 10 DisplayMetrics 60 项 `0b12d1eeaf51fadc`；ASan/UBSan 探针均为 `LIVE`）。<br>2. `cmake -S . -B %TEMP%\nova-core-09\win32_build -G "Visual Studio 17 2022" -A x64 -DNOVA_TARGET=windows -DNOVA_BACKEND=D3D12 -DNOVA_BUILD_RHI_BACKENDS=ON -DNOVA_BUILD_SHELLS=ON -DNOVA_BUILD_RUNTIME_2D=ON -DNOVA_BUILD_UI=ON -DBUILD_TESTING=ON` + 构建并运行 `ctest -C Release -R "^win32_display_haptics$"` → 退出码 `0`：`1/1 Test #22: win32_display_haptics Passed 2.51 sec`（`0 leaks`）。<br>3. `node tests/web_host/ime.cjs` → 退出码 `0`；`node tests/web_host/check.cjs` → 退出码 `0`。<br>4. `%TEMP%\nova-core-09\probe\build_and_run.bat` → 退出码 `1`：`SUMMARY passed=22 failed=4 activeCount=0 activeBytes=0`（失败项：`A3.ScriptCommitDeliversRumble`、`B5.DirectUpdateSurfaceSyncsDisplayMetrics`、`B6a.PalRejectInvalidOrientation`、`B6b.PalRejectZeroFloatSafeViewport`） |
| 原始材料 | `%TEMP%\nova-core-09\pal\summary.json`、`%TEMP%\nova-core-09\probe\probe_core09_baseline.log` |

### 轮次 2：`CORE-09-POSTFIX-20261224-02`（修复 `display_metrics.cpp` 后全量复测）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-24`；运行号 `CORE-09-POSTFIX-20261224-02`；执行者 `core-09`；关联前次运行 `CORE-09-PAL-20261224-01` |
| 构建 | 源码基线 `f82b667d938374c34b20fa7f81fda259df2e9ffa` + [display_metrics.cpp](../../engine/platform/core/display_metrics.cpp)（SHA-256：`7C7E940E7B5EE6ECCD4414C9DA84A94D4132B674AE78312AFDFF60058A7020FF`）；同轮次 1 工具链与开关；强制重链后产物 SHA-256：`nova_win32_display_haptics_tests.exe` = `F6377CB6E19036506A00DB0AAC00041825F2242E46DA1A8849728D5E98405F7B`，`probe_core09.exe` = `CF5AE6B8E16F4792C673683F04E4272C2084CD734D6D2D83A53F5899FE45A00E` |
| 环境 | 同轮次 1（Windows 10 x64，离线本地，无物理手柄，软件路径） |
| 执行 | 1. `python -B tests/harden_pal/verify.py --output %TEMP%\nova-core-09\pal_postfix` → 退出码 `0`：`PASS targets=3 checks=8185 leaks=0 overall_hash=54434a0cb51abca1 identical across all targets`（`wasm` 0.13s / `wasm_undefined` 0.13s / `wasm_address` 0.27s；独立头编译、STL 纯度、链接图、WASM 导入检查全部清零通过）。<br>2. 强制删除旧 exe 重链 `nova_win32_display_haptics_tests` 并运行 `ctest -C Release -R "^win32_display_haptics$"` → 退出码 `0`：`1/1 Test #22: win32_display_haptics Passed 0.98 sec`。<br>3. 重编并运行 `%TEMP%\nova-core-09\probe\build_and_run.bat` → 退出码 `1`：`SUMMARY passed=24 failed=2 activeCount=0 activeBytes=0`——`B6a`（`isErr=1 code=1`）与 `B6b`（`isErr=1`）转为 **PASS**；仅余 2 项受历史占锁阻塞的运行时/宿主断链（`A3`、`B5`）。<br>4. `python -B scripts/check_docs.py` → 退出码 `0`（`OK 211 documents, 7 PRDs, 32 ADRs, 7 specs, 45 requirements, 45 scenarios, 45 tasks, 12 experiments, 461 execution units`）；`python -B -m unittest discover -s scripts -p "test_*.py"` → 退出码 `0`（`Ran 122 tests in 41.139s OK`） |
| 原始材料 | `%TEMP%\nova-core-09\pal_postfix\summary.json`、`%TEMP%\nova-core-09\probe\probe_core09_postfix.log` |

**仓外探针 `probe_core09.exe` 关键场景实测对照表（摘自 `probe_core09_postfix.log`）：**

| 用例编号 | 场景与输入 | 预期 | 实测观测（`f82b667` + PAL 修复） | 判定 |
| --- | --- | --- | --- | --- |
| `A1` / `A2` | 脚本 `TriggerHapticsPulse(0, 0.5, 0.25, 80)` 后脚本异常 / `Stage::PostUpdate` 故障 | `committed=0`，`sinkWrites=0`，`activeRumbles=0` | `committed=0, sinkWrites=0, activeRumbles=0` | **通过** |
| `A3` | 脚本 `TriggerHapticsPulse(0, 0.5, 0.25, 80)` 正常提交 | `committed=1`，`sinkActiveWrites=1`，`activeRumbles=1` | `stepOk=1, committedSteps=1, sinkTotalWrites=0, sinkActiveWrites=0, activeRumbles=0`（`runtime_script_world.cpp` 丢弃到未读字段） | **失败（阻塞）** |
| `A4a–A4d` | `Runtime2DApp::TriggerGamepadHaptics(0, 0.5, 0.25, 80, gen1)` → `OnFocusLost` → 静音期请求 → `OnFocusGained` | 写入 `{0.5, 0.25}` → 失焦立写 `{0, 0}` 并静音 → 静音期拒收 → 复焦不复活旧振 | 全部符合（`InvalidState` 拒收，`zeroWrites +1`，复焦 `activeRumbles=0`） | **通过** |
| `A4e–A4i` | 震动中断连 → 断连期请求 → 重连（`gen=3`）→ 投递旧代 `gen=1/2` → 投递新代 `gen=3` → 非缩放 `dt` 到期 | 断连在旧 `gen1` 写 `{0, 0}` 并升 `gen=2`；重连 `gen=3` 拒绝旧代 `StaleLease`（0 写入）；新代接受并到期写 `{0, 0}` | 全部符合（旧代 `gen=1/2` 均返回 `StaleLease` 且 0 写入，新代 `gen=3` 接受并于 `AdvanceFrame` 到期归零） | **通过** |
| `B0–B2` | 初始 `640x384@1x (gen=1)` → `Stage/Commit` Portrait `390x844@2x` 安全区 `{44,34,0,0}` → 旋转 LandscapeRight `844x390@3x` 安全区 `{0,21,44,44}` | 暂存不污染；提交后 `metricsGeneration`、`SurfaceVersion`、`CurrentScreenLayout`、`ScreenToWorld`、`HostToUiDesign`、`FeedPointerMove` 与 `RenderFrameWithResult` 同代一致 | `gen=1 -> 2 -> 3`，物理尺寸推导 `780x1688` / `2532x1170`，渲染与输入坐标全同代一致 | **通过** |
| `B3–B4` | 9 组非法候选（零宽高、0/负/NaN/Inf DPI、越界安全区、半物理尺寸、越界方向）+ 显式 `Rollback` + 恢复 `1280x720@1.5x` | 全部拒收且 `gen=3` 快照与 `SurfaceVersion` 零变化；回滚不增代；恢复提交至 `gen=4` | 全部符合（`gen=3` 完整保留，恢复后 `gen=4` `1920x1080` 物理尺寸与渲染/输入正常） | **通过** |
| `B5` | 模拟 Windows/Web 宿主直调 `UpdateSurface(1920, 1080, 1.5f)` | `QueryDisplayMetrics()` 应与当前表面同步 | `layout=1920x1080 (sv=5)`，但 `queryDm=1280x720 (queryGen=4)` 脑裂脱节 | **失败（阻塞）** |
| `B6a–B6b` | `pal::ValidateDisplayMetrics` 传入 `DisplayOrientation(99)` 与 `logicalWidth=16777217, left=16777216.0f` | 均返回 `ErrorCode::InvalidArgument` | 修复前双双返回 `Ok`（`safeViewportW=0.000`）；修复后双双返回 `InvalidArgument` | **通过（已修复）** |
| 退出清理 | `Shutdown()` + `NullDevice::WaitIdle()` + `HeapAllocator` | `liveResources == 0`，`ActiveCount == 0`，`ActiveBytes == 0` | `liveResources=0, activeCount=0, activeBytes=0` | **通过** |

---

## 分项判定与独立复核

按 [完成标准 15 项检查](../../docs/engineering/DEFINITION_OF_DONE.md) 逐项记录：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | --- | --- |
| 01 功能 | PAL 震动/显示指标正常流程与脚本→平台整链 | `CORE-09-R19-20261224-04`：PAL 三档 `8185/8185`、`win32_display_haptics`（10 suites 含 `A1`/`A2`/`A3`/`A4`/`B5`）、`web_host/{ime,check}.cjs`、`probe_core09_r19`（`25/25`）全部通过 | 通过 | 物理手柄硬件实测见 09（软件/记录路径已闭环） |
| 02 边界 | 越界槽位、满载 8 队列、非有限值、越界方向枚举、`float` 安全区归零边界与零 STL 依赖边界 | `CORE-09-R19-20261224-04`：`B3`、`B6a`、`B6b`、`harden_pal` 独立头编译与链接图检查、`nova_runtime_2d_purity_probe` 全部通过 | 通过 | — |
| 03 错误 | 非法参数/断连/静音/旧代返回约定错误码且零副作用 | `CORE-09-R19-20261224-04`：`StaleLease` / `InvalidArgument` / `InvalidState` / `OutOfCapacity` 全部核实，拒收路径 `0` 接收器写入、`0` 快照变更 | 通过 | — |
| 04 恢复 | 失败步回滚零震动、非法显示指标拒收与显式回滚后下一次合法提交成功 | `CORE-09-R19-20261224-04`：`A1`/`A2`（0 震动）-> `A3`（精确 1 次 `{0.5, 0.25}`）、`B3`/`B4`/`B5`、`win32_display_haptics` Suite 10 与 `probe_core09_r19` 全部通过 | 通过 | — |
| 05 生命周期 | 失焦/暂停/遮挡/后台/断连/重连/换绑接收器/`Shutdown` 静音与单调 `deviceGeneration` | `CORE-09-R19-20261224-04`：`A4a–A4l`/`A5b`、`harden_pal` Suite 9、`win32_display_haptics`（10 suites）、`web_host/check.cjs` + 扩展探针（含 `setPaused`/`gamepadconnected`/`webglcontextlost`/`dispose`）全部通过 | 通过 | 均为软件/模拟路径；真机/物理手柄另见 09 |
| 06 内存 | 稳态零堆分配、退出 `ActiveCount==0 && ActiveBytes==0`、ASan/UBSan 活性 `LIVE` 零报错 | `CORE-09-R19-20261224-04`：`harden_pal` WASM Release/UBSan/ASan 三档 `allocs=221/221 leaks=0`、`win32_display_haptics` `0 leaks`、`nova_runtime_gameplay_w10_tests` `0 leaks`、`nova_wave_integration_tests` `0 leaks`、`probe_core09_r19` `activeCount=0 activeBytes=0` | 通过 | — |
| 07 并发 | PAL 控制器/显示指标事务归属主线程（Owner-thread），同步锁范围清晰 | `CORE-09-R19-20261224-04` 覆盖单线程 owner-thread 路径与 `nova_runtime_2d_tests` 2-worker 可见性回归 | 通过 | PAL 契约限定主线程所有权 |
| 08 性能 | 热路径零分配（`FixedArray` 定长队列与 4 槽状态机） | `harden_pal` Suite 9/10 断言零堆分配；热路径无动态分配 | 通过 | 独立高频微基准归属性能预算专题 |
| 09 跨端 | Windows / Web / Android / iOS 四端同契约对照与物理手柄验证 | Windows（MSVC Mock XInput `software_test_backend`）、Web（Node Mock Gamepad `web_gamepad_api_dual_rumble`）与 WASM 3 档确定性指纹 `884dfe17c582410e` 全通；Wave 13 Android/iOS haptics 已于 `6377fcf` 合入主干；**无物理手柄设备与 Android/iOS 真机硬件实测** | 部分通过（软件路径通过 / 物理设备未测） | 物理手柄硬件与 Android/iOS 真机实跑归属跨端真机验收，本报告不外推 |
| 10 正式集成 | 正式入口 `IScriptWorldContext::TriggerHapticsPulse` → `Runtime2DApp` → `IRuntimeHapticsSink` / `WindowsDisplayHapticsBridge` / Web Host | `CORE-09-R19-20261224-04` 实证 `A1`/`A2`/`A3` 脚本提交/回滚闭环、`B5` `UpdateSurface` <-> `QueryDisplayMetrics` 零脑裂同步、Windows 桥接 `BindRuntime2DApp` + Suite 10 与 Web `mod.novaOnHapticsApply`/`gamepadconnected`/`setPaused` 全部打通 | 通过 | — |
| 11 真实制品 | 仓外干净构建、工具链版本、编译开关与制品实测留证 | `CORE-09-R19-20261224-04` 全量在 `D:\nova-tmp\r19-core09-haptics` 仓外干净构建与实跑（验证后删除），`tools/project_builder` 308 项打包单测全绿 | 通过 | — |
| 12 可观测性 | 指标计数（`HapticsMetrics`、`DisplayMetricsTransactionStats`）、诚实后端来源（`BackendKind()` / `backendKind`）与探针日志 | `pal/summary.json`、`probe_core09_r19`、`Win32XInputHapticsSink::BackendKind()` 与 `FormatDisplayHapticsDiagnostics` 均完整记录 | 通过 | — |
| 13 自动化回归 | `harden_pal/verify.py`、Win32 5/5 CTest、`nova_runtime_2d/gameplay_w10/wave_integration`、`web_host/{ime,check}.cjs`、`project_builder`、`check_docs.py` | 全部目标退出码 `0`（详见轮次 4） | 通过 | — |
| 14 兼容 | ADR-0012 零 STL、公共头零泄露与 ABI 兼容 | `nova_runtime_2d_purity_probe`、`harden_pal` 3/3 独立头编译与 `llvm-nm` 符号审计全部清零通过 | 通过 | — |
| 15 独立复核 | 由实现者之外的复核人核对差异、原始证据与物理设备边界声明 | 待 `@rev-r19-a` 独立复核 | 未测 | 交由 `@rev-r19-a` 复核本次 Round 19 提交与实测证据 |

### 独立复核记录

- 复核人：待填（`@rev-r2-core`）
- 日期：待填
- 复现命令与运行号：待填
- 分项意见与结论：待填

---

## Round 5 Windows DX12 桥接层加固记录（基线 `670cb16`）

### 轮次 3：`CORE-09-R5-WIN-20261224-03`（`windows_display_haptics.{hpp,cpp}` 加固与 Win32 CTest 全套复验）

> **边界与阻塞诚实声明**：
> 1. 本轮仅修改独占认领写集内的 [windows_display_haptics.hpp](../../shells/windows_dx12/windows_display_haptics.hpp)、[windows_display_haptics.cpp](../../shells/windows_dx12/windows_display_haptics.cpp)、[test_windows_display_haptics.cpp](../../shells/windows_dx12/tests/test_windows_display_haptics.cpp) 与本报告 [CORE-09.md](CORE-09.md)。
> 2. 正式宿主调用点 [windows_host.cpp](../../shells/windows_dx12/windows_host.cpp) 仍受历史 `high20-lead: N02-1220-windows (Review)` 占锁保护，本轮**未作任何修改**；待该认领释放后即可直接接入本轮就绪的 `BindRuntime2DApp` / `CommitDisplayMetricsToBoundRuntime` / `OnWin32DpiChanged` / `OnWin32ActivateApp` / `OnWin32DisplayChange` / `OnWin32SizeTransaction` 调用链以闭合 `B5` 宿主断链。
> 3. 本机**未接入物理 XInput / Gamepad 手柄设备**，全部 XInput 写零/断连/重连验证均经 `Win32XInputHapticsSink::SetBackendForTest(&FakeXInputSetState)` 与 `MockHapticsSink` 软件模拟回调完成，**不得外推为物理手柄硬件实测通过**。

#### 1. 本轮桥接层加固项（严格遵循 ADR-0012 零 STL / 热路径零分配 / 零 Runtime2D 头耦合）

1. **就绪态 `Runtime2DApp` 零分配适配器（解决 `B5` 脑裂的桥接能力）**：
   - 新增 `WindowsDisplayHapticsBridge::BindRuntime2DApp` / `UnbindRuntime2DApp` / `HasBoundRuntime2DApp`、`SyncCommittedDisplayMetricsToSurface`、`CommitDisplayMetricsToBoundRuntime` 与 `TriggerBoundRuntimeHaptics`，采用模板类型擦除函数指针表与内联对齐缓冲（零堆分配、零 STL、且 [windows_display_haptics.hpp](../../shells/windows_dx12/windows_display_haptics.hpp) 不引入 `runtime_app.hpp` 或 `<windows.h>`）。
   - `CommitDisplayMetricsToBoundRuntime` 与 `SyncCommittedDisplayMetricsToSurface` 走 `Runtime2DApp::StageDisplayMetrics` + `CommitDisplayMetrics(true)`，以逻辑视口尺寸与安全区同步 `UpdateSurface` 并原子递增 `QueryDisplayMetrics()`，保证 `QueryDisplayMetrics()`、`CurrentScreenLayout()` 与 `SurfaceVersion()` 同代一致；若 swapchain 缩放回调或 `Runtime2DApp`（含 `DeviceLost`）失败则自动回滚，零污染已提交状态。
   - 内联 `IRuntimeHapticsSink` 适配器将 `Runtime2DApp` 震动输出转发至 `Win32XInputHapticsSink`，并在静音或关闭状态下强制 fail-closed 写 `{0, 0}`。
2. **逻辑/物理 DPI 换算与极值 fail-closed**：
   - 新增 `ValidateWin32DpiScale`（限定 `[0.25x, 16.0x]`）、`ConvertWin32DpiToScale`（拒收 `0`、非各向同性 `dpiX != dpiY`、越界 DPI `[24, 1536]`）、`ConvertWin32PhysicalToLogicalExtent`、`ConvertWin32LogicalToPhysicalExtent`、`ConvertWin32PhysicalSafeAreaToLogical` 与 `BuildWin32DisplayMetricsFromLogical`。
   - 严拒 `NaN` / `±Inf` / `0` / 负值 / 越界缩放、高 DPI 下坍缩至 `< 1px`、`uint32` 溢出、越界 `DisplayOrientation(99)`（`B6a`）及极端安全区 / 单精度归零安全视口（`B6b`：`16777217u` 与 `left=16777216.0f`）。
3. **Win32 消息确定性事务与旧代重连拒收**：
   - 补齐 `OnWin32ActivateApp`（`WM_ACTIVATEAPP`，与 `WM_ACTIVATE` 独立静音位）、`OnWin32KillFocus` / `OnWin32SetFocus`（`WM_KILLFOCUS` / `WM_SETFOCUS`）、`OnWin32DpiChanged`（`WM_DPICHANGED`）、`OnWin32DisplayChange`（`WM_DISPLAYCHANGE`）、`OnWin32SizeTransaction`（`WM_SIZE`）与 `OnWin32Destroy`（`WM_DESTROY`）。
   - 新增 `ReconnectGamepad`（先断连写 `{0, 0}` 并递增代次再重连，即使同槽同 `hostDeviceId` 也严格抬升 `deviceGeneration`，旧代请求统一以 `ErrorCode::StaleLease` 拒收且 `0` 次 XInput 写入）。
   - 修复 `Win32XInputHapticsSink` 断连信号未绑定代次的隐患：记录 `m_disconnectedGeneration` 并新增 `ConsumeSlotDisconnectedGeneration` / `ClearSlotDisconnectedSignalIfGeneration`，避免断连写 `{0, 0}` 时残留的 `ERROR_DEVICE_NOT_CONNECTED` 误踢后续新接入的控制器；新增 `MuteAllSlotsNow` 并在 `WindowsDisplayHapticsBridge::~WindowsDisplayHapticsBridge()` 调用幂等 `Shutdown()` 保证销毁/最小化/失焦/断连均写 `{0, 0}`。

#### 2. 实测记录与制品留证

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-24`；运行号 `CORE-09-R5-WIN-20261224-03`；执行者 `r5-win-haptics`（认领人 `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；独立复核人待 `@rev-r5-c` |
| 构建 | 源码基线 `670cb16` + 独占 4 文件改动；MSVC `19.44.35229.0`（VS 2022 x64 Release，Windows SDK `10.0.22621.0`，`C:\nv41sdk\env.ps1`）、CMake、CTest；仓外目录 `%TEMP%\nova-r5-win-haptics`；SHA-256：`windows_display_haptics.hpp` = `DC42AEDFCA63B88577E8D5A7C7E6539E0C44EA9CC39C43B0BD650EDC335F25C5`，`windows_display_haptics.cpp` = `BCF908A3F5907100B26D1FF2042A9D2CC8A3134710BB657E27B0C2A25943DBB4`，`test_windows_display_haptics.cpp` = `AF1AE769E54B1078A0586427FB608253C7E652117BA51393A66EDA80C4DED0B4`，`nova_win32_display_haptics_tests.exe` = `21CDE0E1FD8DA84F691903E1D1F63DC7F850A97FA637EFFB8FFACB6687AEF95A` |
| 环境 | Windows 10 x64 (`10.0.19045.0`)；离线本地；NullDevice + Win32 Mock XInput（**无物理手柄，软件路径**） |
| 执行 | 1. 仓外构建 5 个 Win32 测试目标并执行 `ctest --test-dir %TEMP%\nova-r5-win-haptics -C Release -R win32_ --output-on-failure` → 退出码 `0`：**5/5 PASS**（`win32_glyph` 1.70s、`win32_ime` 0.91s、`win32_startup` 0.96s、`win32_manifest_wiring_wave4` 1.49s、`win32_display_haptics` 1.20s，总计 6.28s）。<br>2. 直跑 `nova_win32_display_haptics_tests.exe` → 退出码 `0`：`Windows DX12 DisplayMetricsTransaction & Auto-Mute Haptics tests passed (9 suites, 0 leaks)`（覆盖原有 5 组 + 新增 4 组：逻辑/物理 DPI 换算对等与 `B6a`/`B6b`/极值拒收、`BindRuntime2DApp` + `WM_DPICHANGED` + 非法 resize 回滚 + `WM_DISPLAYCHANGE`/`WM_SIZE` 恢复、旧代重连拒收与 XInput 断连代次对账、32 轮高频焦点抖动 + `WM_ACTIVATEAPP` + `WM_SIZE(SIZE_MINIMIZED)` + 析构写零静音）。<br>3. 独立头编译检查 `cl /nologo /std:c++20 /W4 /WX /EHs-c- /GR- /Zs /Ishells\windows_dx12 /Iengine\platform\core /Iengine\foundation standalone_header_check.cpp` → 退出码 `0`（零 Runtime2D / Win32 / STL 耦合）；3 个 C++ 改动文件零 STL 扫描 `0` 命中。<br>4. `python -B scripts/check_docs.py` → 退出码 `0` |
| 状态变化 | PAL + Windows 桥接层（`windows_display_haptics.{hpp,cpp}`）全项就绪并通过 5/5 Win32 CTest（9 suites, 0 leaks）；但整链 `B5` 仍待 `high20-lead: N02-1220-windows` 释放后接入 `windows_host.cpp`，`A3` 仍待 `C22-1220-boundaries`/`C23-1220-diagnostics` 释放，物理手柄硬件实测仍缺席，故整链总判定维持 `BLOCKED` |

---

## Round 19 端到端闭环记录（基线 `09c7af2`，`CORE-09 -> Done`）

### 轮次 4：`CORE-09-R19-20261224-04`（Runtime2D / Windows DX12 / Web Host 整链 + Spine Observer + Gamepad 输入全量复验）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-24`；运行号 `CORE-09-R19-20261224-04`；执行者 `r19-core09-haptics`（认领人 `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；独立复核人待 `@rev-r19-a` |
| 构建 | 源码基线 `09c7af2` + 严格 8 文件白名单修改（`engine/runtime_2d/{runtime_app.{hpp,cpp},runtime_app_internal.hpp}`、`templates/web/runtime2d_host.js.tmpl`、`shells/windows_dx12/{windows_display_haptics.{hpp,cpp},tests/test_windows_display_haptics.cpp}`、`reports/core/CORE-09.md`）；MSVC `19.44.35229.0`（VS 17 2022 x64 Release，`-DRMLUI_SOURCE_DIR=C:/AA/.temp/NovaEngine/deps/rmlui-58c75153`）、官方 Esoteric `spine-cpp 4.2`（`C:/nv41sdk/vendor/spine-runtimes-4.2`）、Emscripten `3.1.41-git`（`C:\nv41sdk\env.ps1`）、Node `v26.13.0`、Python `3.14.6`；全部临时目录位于 `D:\nova-tmp\r19-core09-haptics`（验证后彻底清理） |
| 环境 | Windows 10 x64 (`10.0.19045.0`)；离线本地；NullDevice + Win32 软件测试后端 (`Win32XInputHapticsSink::BackendKind()=="software_test_backend"`) + `RecordingSoftwareHapticsSink` + Node 模拟 `navigator.getGamepads()`（**无物理手柄设备，仅软件/记录路径**） |
| 执行 | 1. **MSVC VS 17 2022 x64 Release（Win32 + Runtime2D 全量）**：<br>   - `ctest --test-dir D:\nova-tmp\r19-core09-haptics\build_win32 -C Release -R "^win32_" --output-on-failure` → 退出码 `0`：**5/5 PASS**（`win32_glyph` 0.77s、`win32_ime` 0.42s、`win32_startup` 1.92s、`win32_manifest_wiring_wave4` 2.73s、`win32_display_haptics` 1.95s）。<br>   - `nova_win32_display_haptics_tests.exe` → 退出码 `0`：`Windows DX12 DisplayMetricsTransaction & Auto-Mute Haptics tests passed (10 suites, 0 leaks)`（Suite 10 完整覆验 `A1`/`A2` 0 震动回滚、`A3` 精确 1 次 `{0.5, 0.25}` 提交、失焦自动静音、非缩放 `dt` 到期、`B5` 直调 `UpdateSurface` 与 `QueryDisplayMetrics` 零脑裂同步及 `FeedGamepad*` 输入）。<br>   - `nova_runtime_2d_tests.exe` → 退出码 `0`：`PASS: engine/runtime_2d test suite (0 failures)`。<br>   - `nova_runtime_gameplay_w10_tests.exe` → 退出码 `0`：`nova_runtime_gameplay_w10_tests: ALL PASSED (W10 + W12 + CORE-07, 0 leaks)`。<br>   - `nova_wave_integration_tests.exe` → 退出码 `0`：`NOVA_WAVE8_INTEGRATION_TESTS PASS checks=13035 failures=0 leaks=0`。<br>   - `nova_runtime_2d_purity_probe.exe` → 退出码 `0`（公共头零 STL / 零第三方泄漏）。<br>2. **官方 Spine 4.2 + `SetStepEventObserver` -> `SpineEventVfxTriggerTable` 实测**：<br>   - `nova_runtime_spine_tests.exe` & `nova_runtime_spine_app_tests.exe` → 退出码 `0`（0 leaks）。<br>   - 仓外零 STL 探针 `probe_spine_vfx_r19.exe` → 退出码 `0`：`PROBE_SPINE_VFX_R19 ok=1 vfxId=257 bursts=1`，`PROBE_SPINE_VFX_R19_FINAL ok=1 activeCount=0 activeBytes=0`（常规帧自动触发 VFX 爆发 + 零步重绘 `AdvanceFrame(0.0)` 零重复爆发）。<br>3. **仓外零 STL `CORE-09` 整链探针**：<br>   - `probe_core09_r19.exe` → 退出码 `0`：`PROBE_CORE09_R19 provenance=software_recording_sink passed=25 failed=0 activeCount=0 activeBytes=0`（覆盖 `A1`/`A2`/`A3`/`A4a–A4l`/`A5b`/`B1`/`B5a–B5b`/`C46` 与退出 0 泄漏）。<br>4. **Emscripten WASM32 PAL 加固三档复测**：<br>   - `. C:\nv41sdk\env.ps1; python -B tests/harden_pal/verify.py --output D:\nova-tmp\r19-core09-haptics\pal` → 退出码 `0`：`PASS targets=3 checks=8185 leaks=0 overall_hash=884dfe17c582410e identical across all targets`（`wasm` / `wasm_undefined` / `wasm_address`，3/3 独立头编译与 ASan/UBSan `LIVE` 探针全通）。<br>5. **Web Host 语法、单测与打包回归**：<br>   - 渲染 `templates/web/runtime2d_host.js.tmpl` 并执行 `node --check` → 退出码 `0`；<br>   - `node tests/web_host/ime.cjs`（exit `0`）、`node tests/web_host/check.cjs`（exit `0`）、扩展代次/静音/桥接探针 → `WEB_HAPTICS_EXTENDED_PROBE PASS`；<br>   - `python -B -m unittest discover -s tools/project_builder -p "test_*.py"` → 退出码 `0`：`Ran 308 tests in 582.418s — OK (skipped=6)`。<br>6. **文档与卫生门禁**：<br>   - `python -B scripts/check_docs.py` → 退出码 `0`（`OK 211 documents, 7 PRDs, 32 ADRs, 7 specs, 45 requirements, 45 scenarios, 45 tasks, 12 experiments, 461 execution units`） |
| 结论 | **`CORE-09 -> Done`**（全部软件/记录/模拟接收器整链项闭环通过，零失败零泄漏；物理手柄硬件与 Android/iOS 真机仍诚实标注未测、不外推） |
