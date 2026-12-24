# CORE-09 任务证据记录：平台事件、显示指标事务与震动（PAL / Runtime2D / 宿主整链核验）

> 参照 [验收矩阵 CORE-09](../../docs/engineering/CORE_ACCEPTANCE.md#core-09)、[证据模板](../../docs/templates/EVIDENCE.md)、[完成标准](../../docs/engineering/DEFINITION_OF_DONE.md) 与 [CORE-10 调用链审计](CORE-10.md)。
>
> **总判定（基线 `f82b667` + PAL 边界修复）**：**PAL 层通过（修复 2 处 `ValidateDisplayMetrics` 边界缺陷并三档复验全绿）；端到端脚本→运行时→宿主整链为 FAIL / BLOCKED（受 4 项 `high20-lead` 历史 `Review` 占锁阻塞，且无物理手柄设备仅覆盖软件/模拟接收器路径）**。
> - **PAL 层实测与修复**：[haptics.hpp](../../engine/platform/core/haptics.hpp) / [haptics.cpp](../../engine/platform/core/haptics.cpp) 无缺陷（连接/断连/热插拔、单调 `deviceGeneration`、重连拒绝旧代 `StaleLease`、四类静音位、非缩放 `dt` 到期与零分配全部通过）；在 [display_metrics.cpp](../../engine/platform/core/display_metrics.cpp) 中发现并修复 2 处真实 fail-closed 缺陷（① `ValidateDisplayMetrics` 接受越界 `DisplayOrientation(99)` 枚举值；② `logicalWidth = 16777217u, safeArea.left = 16777216.0f` 时 `double` 差为 `1.0` 通过但 `SafeViewportWidth()` 在 `float` 下坍缩为 `0.0f`）。修复后 `tests/harden_pal/verify.py`（WASM Release / UBSan / ASan 三档 `8185` 检查 `0` 失败 `0` 泄漏，指纹 `54434a0cb51abca1` 一致）、`win32_display_haptics`（MSVC x64 Release CTest `1/1` 通过）与仓外零 STL 探针 `B6a`/`B6b` 全部通过。
> - **整链实测反例（阻塞在历史占锁，不可修改）**：仓外零 STL C++20 探针在 `f82b667` 上实证复现 2 项端到端断链：① `A3` 脚本发出 `TriggerHapticsPulse(0, 0.5, 0.25, 80)` 提交成功（`committedSteps=1`）后，`sinkTotalWrites=0` / `activeRumbles=0`——[runtime_script_world.cpp](../../engine/runtime_2d/runtime_script_world.cpp) L2399–2405 仅递增无人读取的 `slot->committedHapticsCount`，从未调用 `Runtime2DApp::TriggerGamepadHaptics`；② `B5` 宿主直调 `UpdateSurface(1920, 1080, 1.5f)` 后 `CurrentScreenLayout` 升至 `1920x1080`（`sv=5`），但 `QueryDisplayMetrics()` 停留在旧快照 `1280x720 gen=4`，与 Windows [windows_host.cpp](../../shells/windows_dx12/windows_host.cpp)（未调 `AttachHapticsSink` 与 `Stage/CommitDisplayMetrics`，且传 `physicalWidth/Height` 给 `UpdateSurface`）及 Web [runtime2d_host.js.tmpl](../../templates/web/runtime2d_host.js.tmpl)（纯 JS 独立震动控制器，未接 WASM `Runtime2DApp`）的宿主脑裂一致。
> - **物理设备边界声明**：本机未接入物理 XInput / Gamepad 手柄设备，全部震动验证均运行于**软件/记录接收器与模拟回调路径**（`RecordingRuntimeHapticsSink`、`SpyHapticsSink`、`MockHapticsSink`、`FakeXInputSetState`、Node 模拟 `navigator.getGamepads()`），**不得外推为物理手柄硬件实测通过**。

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
| 01 功能 | PAL 震动/显示指标正常流程与脚本→平台整链 | `CORE-09-POSTFIX-20261224-02`：PAL 三档 `8185/8185`、`win32_display_haptics`、`web_host`、`A4a–A4i`/`B0–B2` 通过；但脚本→Runtime2D `A3` 震动未送达（`0` 次） | 失败 | 脚本震动提交断链受 `C22-1220-boundaries` / `C23-1220-diagnostics` 占锁阻塞，待合入 `wave13/rt-telemetry-feel` (`e420c34`) 后复测 |
| 02 边界 | 越界槽位、满载 8 队列、非有限值、越界方向枚举、`float` 安全区归零边界与零 STL 依赖边界 | `CORE-09-POSTFIX-20261224-02`：`B3`、`B6a`、`B6b`（修复后转绿）、`harden_pal` 独立头编译与链接图检查全部通过 | 通过 | — |
| 03 错误 | 非法参数/断连/静音/旧代返回约定错误码且零副作用 | `CORE-09-POSTFIX-20261224-02`：`StaleLease` / `InvalidArgument` / `InvalidState` / `OutOfCapacity` 全部核实，拒收路径 `0` 接收器写入、`0` 快照变更 | 通过 | — |
| 04 恢复 | 失败步回滚零震动、非法显示指标拒收与显式回滚后下一次合法提交成功 | `CORE-09-POSTFIX-20261224-02`：`A1`、`A2`、`B3`、`B4a`、`B4b`、`win32_display_haptics`、`harden_pal` Suite 9/10 全部通过；但正常提交后脚本触发仍因 `A3` 断链未达接收器 | 阻塞 | 依赖释放 `C22-1220-boundaries` / `C23-1220-diagnostics` 并合入 `e420c34` 后复测脚本“失败步→重试提交步 1 次震动” |
| 05 生命周期 | 失焦/暂停/遮挡/后台/断连/重连/`Shutdown` 静音与单调 `deviceGeneration` | `CORE-09-POSTFIX-20261224-02`：`A4b–A4i`、`harden_pal` Suite 9、`win32_display_haptics`、`web_host/check.cjs`（含 `webglcontextlost`/`dispose`）全部通过 | 通过 | 均为软件/模拟路径；真机/物理手柄另见 09/10 |
| 06 内存 | 稳态零堆分配、退出 `ActiveCount==0 && ActiveBytes==0`、ASan/UBSan 活性 `LIVE` 零报错 | `CORE-09-POSTFIX-20261224-02`：`harden_pal` WASM Release/UBSan/ASan 三档 `allocs=218/218 leaks=0`（Suite 9/10 严格 0 分配）、`win32_display_haptics` `0 leaks`、`probe_core09` `activeCount=0 activeBytes=0` | 通过 | — |
| 07 并发 | PAL 控制器/显示指标事务归属主线程（Owner-thread），同步锁范围清晰 | `CORE-09-POSTFIX-20261224-02` 仅执行单线程 `workerThreadCount=0` 路径 | 未测 | 多线程 `workerThreadCount > 0` 下与 `Runtime2DApp` 并行变换/可见性的联合回归待合入后补测 |
| 08 性能 | 热路径零分配（`FixedArray` 定长队列与 4 槽状态机） | `harden_pal` Suite 9/10 断言零堆分配；未单跑独立高频微基准 | 未测 | 归属后续性能预算专题复核 |
| 09 跨端 | Windows / Web / Android / iOS 四端同契约对照与物理手柄验证 | Windows（MSVC Mock XInput）与 Web（Node Mock Gamepad）软件路径通过；WASM 3 档确定性指纹 `54434a0cb51abca1` 一致；**无物理手柄设备**，Android（`wave13/android-haptics`）与 iOS（`wave13/ios-haptics`）未合入且未在真机/Mac 实跑 | 阻塞 | 需合入 Wave 13 Android/iOS 分支并补齐物理手柄（Win/Web）与 Android/iOS 真机实测 |
| 10 正式集成 | 正式入口 `IScriptWorldContext::TriggerHapticsPulse` → `Runtime2DApp` → Windows/Web 正式宿主 | 实测确认 3 处断链：`A3` 脚本→Runtime2D、`B5` Windows/Web 直调 `UpdateSurface` 与 `QueryDisplayMetrics` 脱节、Windows 未调 `AttachHapticsSink` / Web 未接 WASM 震动；全部受 `high20-lead` 4 项 `Review` 认领阻塞 | 阻塞 | 依赖集成负责人协调释放 `C22-1220-boundaries`、`C23-1220-diagnostics`、`N02-1220-windows`、`G16-1220-host`，合入 `e420c34` 及宿主接线后复测 |
| 11 真实制品 | 仓外干净构建、工具链版本、编译开关与制品 SHA-256 留证 | `CORE-09-PAL-20261224-01` 与 `CORE-09-POSTFIX-20261224-02` 均在 `%TEMP%\nova-core-09` 仓外完成，留存完整 SHA-256 与日志 | 通过 | 正式游戏导出包（Windows/Web/Android/iOS）需待宿主接线合入后按 `C26-01` 同批构建验证 |
| 12 可观测性 | 指标计数（`HapticsMetrics`、`DisplayMetricsTransactionStats`）、诊断行与完整探针观测日志 | `pal_postfix/summary.json`、`probe_core09_postfix.log` 与 `FormatDisplayHapticsDiagnostics` 实测完整记录代次、拒绝原因与静音计数 | 通过 | — |
| 13 自动化回归 | `harden_pal/verify.py`、`win32_display_haptics`、`web_host/{ime,check}.cjs`、`check_docs.py`、`scripts` 单测 | `harden_pal`（3 档 `8185` 检查）、`win32_display_haptics`（`1/1`）、`ime.cjs` & `check.cjs`、`check_docs.py`（`211 docs`）与 `scripts` 单测（`122/122`）均退出码 `0` | 通过 | 建议待 `high20-lead` 占锁释放后将 `B6a`/`B6b` 边界断言补入 `pal_harden_runner.cpp`，将 `A3`/`B5` 整链回归补入 `test_runtime_gameplay_w10.cpp` 与 `test_windows_display_haptics.cpp` |
| 14 兼容 | ADR-0012 零 STL、公共头与 ABI 兼容、无破坏性结构体变更 | `engine/platform/core/display_metrics.cpp` 零公共头/ABI 变更、`harden_pal` `llvm-nm` 与独立头编译全绿、零 STL 符号 | 通过 | 后续统一 Windows `UpdateSurface` 逻辑/物理像素口径时需同步核对 `test_windows_display_haptics.cpp` 与 `windows_host.cpp` |
| 15 独立复核 | 由实现者之外的复核人核对差异、原始证据与阻塞结论 | 待 `@rev-r2-core` 独立复核 | 未测 | 交由 `@rev-r2-core` 复核本次 PAL 修复、探针反例与阻塞项 |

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
