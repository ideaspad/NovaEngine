# CORE-44 任务证据记录：输入法组合、焦点切换/撤销/提交/字素安全删除与平台-合成事件分离实测验证

按 [核心验收矩阵 CORE-44](../../docs/engineering/CORE_ACCEPTANCE.md#core-44)、[证据模板](../../docs/templates/EVIDENCE.md) 与 [研发交付与验收标准](../../docs/engineering/DEFINITION_OF_DONE.md) 归集本轮实测、反例、平台输入法与合成事件分测及仓外零 STL C++20 探针证据。本任务独占写集严格限定为 `reports/core/CORE-44.md`（零修改 `engine/ui/`、`engine/runtime_2d/runtime_app_input.cpp`、`tests/ui/` 及任何仓内源码，完整保留 2026-12-21 `high20-*` `Review` 锁）。

> **结论摘要**：**CONDITIONAL PASS / BLOCKED（平台 IME 代次门控、无重复提交、撤销/候选关闭后下一次有效输入、稳态字素簇安全删除及全部既有自动化套件实测通过；另在受 `high20-*` Review 锁保护的 `engine/ui/rmlui_bridge.cpp` 中复现 4 项合成事件/直调 `UiSystem` 路径缺口 D-01..D-04，且 Android Java 宿主单测因本机无 JDK 跳过、真机/真浏览器交互 IME 未实测）。**
> - **既有套件实测通过**：
>   - `tests/ui/verify.py`（Emscripten `3.1.56` WASM32 + Node `v26.13.0`）：**18/18 单元 PASS**（含 `FONT-06 ime_separated=1 failed_theme_preserved=1`、`G11-CORE/HUD`、`C15-ATLAS/LOCALE/SERVER/COST`、4/4 公共头零 STL/RmlUi 纯度、零 FreeType/SVG/Lottie、64 KiB 栈溢出检查）。
>   - `shells/windows_dx12` `win32_ime`（MSVC `19.44.35229.0` x64）：`ctest -R win32_ime` **1/1 PASS**；`nova_win32_ime_tests.exe --private-context` 真实 Win32 `imm32.dll` 隐藏窗口私密 `HIMC` 组合/候选框定位 **PASS**；原生 MSVC `nova_ui_tests.exe` **18/18 PASS**。
>   - Web 宿主：`node tests/web_host/ime.cjs` **PASS**；`node tests/web_host/check.cjs` **PASS**（覆盖 64 位 `hi/lo` 焦点代次、`compositionend` 后防重复 `input`/`insertFromComposition`/`insertText` 吞并、`blur`/空提交撤销、`beforeinput`/`input` 去重、ZWJ 家庭 Emoji 与组合音标原子删除、过时代次拒绝）。
>   - Android 宿主契约：`python -B -m unittest -v tests/android/test_game_ime.py` **1 PASS / 1 SKIPPED**（`test_native_generation_and_retry` MSVC x64 C++20 JNI 桥代次/重试/释放契约 **PASS**；`test_connection_callbacks` 因本机无 JDK `javac`/`java` 跳过；非真机边界明确单列）。
>   - 仓外零 STL C++20 专项探针 `%TEMP%\nova-core-44\probe_core44.cpp`：**393/393 检查通过、0 堆泄漏、0 非法释放**，完整分测 **平台 IMM32 + `ImeSession` + `Runtime2DApp`**、**`Runtime2DApp` + `UiWindowStack`** 与 **直调 `UiSystem` 合成事件** 三条链路。
> - **诚实保留缺口（源码受 `high20-*` Review 锁，未修改源码）**：
>   - **D-01 / D-01b（P1）**：直调 `UiSystem::ProcessPointerClick` 在组合输入中点击另一 `<input>` 切焦时未调用 `InterruptImeOnFocusChange`，导致 `GetImeState.composing` 滞留 `true`，紧随其后的合成 `VK_BACK` 绕过字素簇处理器跌落至 RmlUi `WidgetTextInput`，将 25 字节 ZWJ 家庭 Emoji 劈裂（`26 -> 22 B`，残留孤立 ZWJ）。（`Runtime2DApp` + `UiWindowStack` 及平台代次门控可拦截迟到提交。）
>   - **D-02（P1）**：直调 `UiSystem::ProcessPointerClick` 组合中点击非可编辑控件再点回同一 `<input>` 时，`ctx->focusedElement` 未清除，导致即使 `TextInputGeneration` 已递增，无代次门控的合成 `ImeCommitComposition` 仍能误写入旧提交（`"BASEZOMBIE"`）。（`Runtime2DApp` + `UiWindowStack` 实测返回 `ErrorCode::StaleLease (27)`，平台宿主按代次拒绝。）
>   - **D-03 / D-03b（P1）**：`ctx->ime.composing == true` 期间，合成 `ProcessKeyEvent(VK_BACK)` 跳过 `DispatchFocusedKey` 字素簇分支直接跌落至 `Rml::Context::ProcessKeyDown(KI_BACK)`，在预编辑活跃时篡改已提交文本并劈裂 ZWJ 簇（`26 -> 22 B`）；直调 `UiSystem::DeleteTextBackward` 同样在组合态篡改已提交文本（与 Web 桥 `if (gTextSession.composing) return -1` 不一致；平台 Win32 IMM32 因 `VK_PROCESSKEY -> 0`、Web 因 `handleKeyDown` 吞并 `composing/keyCode=229` 掩盖了该路径）。
>   - **D-04（P2）**：`UiSystem::ImeCommitComposition`（[rmlui_bridge.cpp](../../engine/ui/rmlui_bridge.cpp#L3218-L3220)）将 `UiImeState::committedValue`（`UiFixedText<256>`）上限误用于活体 `<textarea>`/`<input>`，导致文本达 255+ 字节后（如 260 字节）所有 IME 提交被 `OutOfCapacity` 永久拒绝，而 `ProcessTextInput`/`ReplaceTextSelection` 正常。

---

## 任务与预登记

| 项目 | 填写一次，变更时保留旧版本 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) 领域 `15 UI`（当前 `L3`）；主责 `CORE-44` / `C15-01`（`TASK-009-08`）；关联 `FONT-06`、`C13-01`、`C16-01`；需求 `PRD-003`（[PRD](../../docs/product/PRD.md)）；台账 [core-work.md](../../specs/core-work.md)、[009-industrial/work.md](../../specs/009-industrial/work.md)；基线修订 `b5680c0e1092a132e6ebf3dfdaf44946073f4f49`（`b5680c0`）；Claim owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`；前次记录 [tests/ui/evidence.md](../../tests/ui/evidence.md) |
| 验收范围 | 交付物：`reports/core/CORE-44.md`（纯验收实测与证据报告，零仓内源码修改）及仓外零 STL C++20 探针 `%TEMP%\nova-core-44\probe_core44.cpp`。正式消费者：`UiSystem`（[ui_system.hpp](../../engine/ui/ui_system.hpp)、[rmlui_bridge.cpp](../../engine/ui/rmlui_bridge.cpp)）、`Runtime2DApp`（[runtime_app_input.cpp](../../engine/runtime_2d/runtime_app_input.cpp)）、Windows DX12 宿主（[windows_ime.hpp](../../shells/windows_dx12/windows_ime.hpp)、[windows_host.cpp](../../shells/windows_dx12/windows_host.cpp)）、Web 宿主（[runtime2d_host.js.tmpl](../../templates/web/runtime2d_host.js.tmpl)、[runtime2d_main.cpp.tmpl](../../templates/web/runtime2d_main.cpp.tmpl)）、Android JNI 桥（[game_bridge.cpp](../../shells/android/game/game_bridge.cpp)、[GameActivity.java.tmpl](../../templates/android/GameActivity.java.tmpl)）。适用目标：Windows x64 MSVC 19.44（真实 `imm32.dll` 私密 `HIMC` + `NullDevice`）、Emscripten wasm32（Node `v26.13.0`）、Web 宿主 JS 模拟 DOM（Node `v26.13.0`）、Android JNI C++ 宿主单测。排除/未测范围：Android Java `InputConnection` 宿主回归（本机无 JDK）、Android/iOS 真机软键盘（Gboard / `UITextInput`）及桌面/移动真实浏览器系统输入法交互测试 |
| 预期 | 1. **组合输入切焦**：程序切焦、指针点击切焦、失焦至非可编辑控件/窗口失焦（`OnFocusLost`/`WM_KILLFOCUS`/`blur`）及文档关闭均应中断旧组合，递增 `TextInputGeneration`，拒绝旧代次/迟到提交写入新控件。<br>2. **撤销与提交无重复写入**：预编辑（`preedit`）严格独立于已提交文本；正常提交仅写入一次，拦截浏览器紧随 `compositionend` 的 `input`（`insertFromComposition`/`insertText`）及 Win32 `WM_IME_COMPOSITION` 返 `0` 避免 `WM_CHAR` 回声；撤销（`ImeCancelComposition` / 空提交 / `blur`）不污染已提交文本且幂等。<br>3. **字素簇安全删除**：`Backspace`/`Delete`、选区替换及 `maxlength` 截断均不得劈裂 UTF-8 多字节码点、组合音标（`e\u0301`）、25 字节 ZWJ 家庭 Emoji（`👨‍👩‍👧‍👦`）、地区旗帜（`🇨🇳`）或肤色修饰 Emoji（`👍🏽`）。<br>4. **候选关闭后下一次有效输入**：正常提交、撤销、容量/编码错误拒绝及焦点切换恢复后，下一次普通文本输入与新一轮组合输入均成功。<br>5. **平台输入法与合成事件分测**：显式区分 OS/宿主代次门控 IME 链路（Win32 `HIMC`+`ImeSession`、Web `createWebTextInput`、Android JNI `generation`）与直调 `UiSystem`/`Runtime2DApp` 合成事件链路，如实记录行为差异 |
| 输入 | 冻结基线 `b5680c0e1092a132e6ebf3dfdaf44946073f4f49`（0 源码补丁），锁定零补丁 RmlUi 6.1 提交 `58c751531f4c1a1eb2dc56f409b8e8a323a0c9ad`。全部仓外输出隔离于 `%TEMP%\nova-core-44\`：<br>- `tests/ui/verify.py`（WASM32）：UI-01..03、GEOM-01..03、FONT-01..06、MODEL-01..04、HUD-01..02、G11/C15。<br>- `shells/windows_dx12/tests/test_windows_ime.cpp`（默认 + `--private-context`）：`ImeSession` 代次/重试/取消策略、`ImeCaret` 夹逼/NaN 拒绝与真实 `imm32.dll` `COMPOSITIONFORM`/`CANDIDATEFORM`。<br>- `tests/web_host/ime.cjs` & `tests/web_host/check.cjs`：隐藏 `<textarea>`、`compositionstart/update/end`、防双写、软键盘 `beforeinput`/`input` 去重、ZWJ/组合音标选区与删除、64 位 `hi/lo` 过时代次。<br>- `tests/android/test_game_ime.py`：`game_bridge.cpp` JNI `textGeneration`/`textCaret`/`editOperation`（`Retry=0/Accepted=1/Stale=2`、`JNI_ABORT` 释放计数）。<br>- `%TEMP%\nova-core-44\probe_core44.cpp`（SHA-256 `E7FB1177BF71B6B0...`）：确定性 3 大套件（Suite A 合成 `UiSystem`、Suite B `Runtime2DApp` + `UiWindowStack`、Suite C 平台 Win32 IMM32 + `ImeSession` + `Runtime2DApp`），共 393 项断言 |

---

## 运行与复测

### 轮次 1 — `tests/ui/verify.py` Emscripten WASM32（含公共头零 STL/RmlUi 纯度与第三方裁剪审计）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE44-20261224-UI-WASM-01`；执行者：`core-44`（`7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；主机：Windows 10 `10.0.19045.0` x64 |
| 构建 | 基线 `b5680c0`（0 补丁）；Emscripten `3.1.56 (57b21b8fdcbe3ebb523178b79465254668eab408)`、CMake `4.5.1`、Ninja `1.13.2`、Node `v26.13.0`、锁定零补丁 RmlUi `58c751531f4c1a1eb2dc56f409b8e8a323a0c9ad`（`rmluiDirty=false`）；独立目录 `%TEMP%\nova-core-44\ui_wasm`（含隔离 `em_cache`）；默认 64 KiB 栈 + `-sSTACK_OVERFLOW_CHECK=2`。<br>制品 SHA-256：<br>- `nova_ui_tests.js` (`71,877 B`): `162101D6183FD179E1A19A507F5AB0674DFFF6CB6B0B54758920D6AEF173226B`<br>- `nova_ui_tests.wasm` (`2,356,409 B`): `26F5C7EA6142EE70C886571255998772CFD92BB14ABB56EA2B8402D1D71C4146`<br>- `nova_ui_tests.map` (`15,377,320 B`): `10FA05C3557828F7A9B90811014174EFED9FF76D4085CCBAEB95051CCFC46FD1` |
| 环境 | Windows 10 `10.0.19045.0` x64 + Node `v26.13.0`（wasm32 无头运行时）；离线本地执行 |
| 执行 | 命令：`python -B tests/ui/verify.py --output "%TEMP%\nova-core-44\ui_wasm"` → **退出码 0**（5m 43s）：<br>- 4/4 公共头（`glyph_atlas.hpp`、`ui.hpp`、`ui_dom.hpp`、`ui_system.hpp`）无 RmlUi 包含路径 `-fsyntax-only -H` 通过，零 STL/RmlUi/Win32 泄漏；<br>- `CMakeCache.txt`、`nova_ui_tests.map` 与 `librmlui.a` `emnm` 审计零 FreeType / LunaSVG / rlottie；<br>- 实测输出：`C15_STACK bytes=65536`、`PASS G11-CORE`、`PASS G11-HUD`、`PASS C15-ATLAS`、`PASS C15-LOCALE`、`PASS C15-SERVER rollback=321`、`PASS C15-COST cells=500 frames_per_case=20`、`PASS FONT-06 ime_separated=1 failed_theme_preserved=1`、`NOVA_UI_TESTS passed_units=18/18 failures=0` |
| 原始材料 | `%TEMP%\nova-core-44\ui_wasm.log`、`%TEMP%\nova-core-44\ui_wasm\{verify_report.json,costs.json,costs.txt,wasm_run_tests.log}` |

### 轮次 2 — `shells/windows_dx12` `win32_ime`（CTest + `--private-context` 真实 IMM32）与 MSVC x64 `nova_ui_tests`

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE44-20261224-WIN32-IME-01`；执行者：`core-44` |
| 构建 | 基线 `b5680c0`；MSVC `19.44.35229.0`（VS 2022 `v17.14.44` x64，`D:\UnityBuildTools2022`）、CMake `4.5.1`、Ninja `1.13.2`、RmlUi `58c75153`；目录 `%TEMP%\nova-core-44\win32_dx12_msvc`；开关 `-G Ninja -DCMAKE_BUILD_TYPE=Release -DNOVA_TARGET=windows -DNOVA_BACKEND=D3D12 -DNOVA_BUILD_RHI_BACKENDS=ON -DNOVA_BUILD_UI=ON -DNOVA_BUILD_UI_TESTS=ON -DNOVA_BUILD_SHELLS=ON -DBUILD_TESTING=ON`。<br>制品 SHA-256：<br>- `nova_win32_ime_tests.exe` (`15,360 B`): `28ED41960CF8C4532710A295C6F966DA2DA8D293BAD92178CDF5BE7295A3FA1B`<br>- `nova_ui_tests.exe` (`2,060,800 B`): `228EA5B5E8A03CEF1FD3AEAC8009A322C9B7F8D4F56A2DCDFE600271BCCD7E77` |
| 环境 | Windows 10 `10.0.19045.0` x64；真实 Win32 `imm32.dll` / `user32.dll`（非激活隐藏 `HWND`）与 `NullDevice` + `Graphics2D` |
| 执行 | 1. `ctest --test-dir "%TEMP%\nova-core-44\win32_dx12_msvc" -R win32_ime --output-on-failure --verbose` → **退出码 0**（**1/1 PASS**，1.15 s）：`Win32 IME generation, rejection and caret checks passed`。<br>2. `"%TEMP%\nova-core-44\win32_dx12_msvc\shells\windows_dx12\nova_win32_ime_tests.exe" --private-context` → **退出码 0**：`Win32 IME generation, rejection and caret checks passed` + `Private IMM32 composition and candidate positions verified`（实测 `ImmCreateContext` / `ImmAssociateContext` / `PositionIme` / `ImmGetCompositionWindow` `CFS_POINT (88,17)` / `ImmGetCandidateWindow` `CFS_EXCLUDE (88,43)` / `ImmDestroyContext`）。<br>3. `"%TEMP%\nova-core-44\win32_dx12_msvc\engine\ui\nova_ui_tests.exe"` → **退出码 0**：`PASS FONT-06 ime_separated=1 failed_theme_preserved=1`、`NOVA_UI_TESTS passed_units=18/18 failures=0` |
| 原始材料 | `%TEMP%\nova-core-44\win32_ime_msvc.log`、`%TEMP%\nova-core-44\win32_ime_private.log`、`%TEMP%\nova-core-44\ui_msvc.log` |

### 轮次 3 — Web 宿主 `tests/web_host/ime.cjs` 与 `tests/web_host/check.cjs`

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE44-20261224-WEB-HOST-01`；执行者：`core-44` |
| 构建 | 基线 `b5680c0`；加载模板 [templates/web/runtime2d_host.js.tmpl](../../templates/web/runtime2d_host.js.tmpl) 并静态核对 [templates/web/runtime2d_main.cpp.tmpl](../../templates/web/runtime2d_main.cpp.tmpl) 零 STL 导出表 |
| 环境 | Windows 10 x64 + Node `v26.13.0`（独立 `vm` + 模拟 DOM `EventTarget` / `textarea` + 模拟 WASM 内存替换/增长；非真实浏览器系统 IME） |
| 执行 | 1. `node tests/web_host/ime.cjs` → **退出码 0**：`Web IME, cluster-safe selection, shortcut routing, and theme ID checks passed`（验证 `compositionstart/update/end` 吞并方向键、防 `insertFromComposition`/`insertText` 重复提交、空 `compositionend` 与 `blur` 撤销、`Ctrl+A`/`Cmd+A`、25 字节 ZWJ 家庭 Emoji 与 `e\u0301` 组合音标选区/单次 Backspace 原子删除、64 位 `hi/lo` 切焦拒收旧节点回调、软键盘 `beforeinput`/`input` 去重与物理键不双发、中止后 0 堆分配残留）。<br>2. `node tests/web_host/check.cjs` → **退出码 0**：`Standalone Web host, IME/selection, AsyncVFS, and theme checks passed` |
| 原始材料 | `%TEMP%\nova-core-44\web_ime.log`、`%TEMP%\nova-core-44\web_check.log` |

### 轮次 4 — Android 宿主 IME 契约 `tests/android/test_game_ime.py`（明确非真机边界）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE44-20261224-ANDROID-HOST-01`；执行者：`core-44` |
| 构建 | 基线 `b5680c0`；MSVC `19.44.35229.0` x64（`/nologo /std:c++20 /W4 /WX /GR-`）从 [shells/android/game/game_bridge.cpp](../../shells/android/game/game_bridge.cpp) 提取真实 JNI 函数编译运行；无本地 JDK（`JAVA_HOME` 为空，`javac`/`java` 不可用） |
| 环境 | Windows 10 x64 宿主离线单测；**非 Android 真机 / 无 Android SDK / 无模拟器 / 无真实 Gboard IME** |
| 执行 | 命令：`cmd.exe /c "\"D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat\" && python -B -m unittest -v tests/android/test_game_ime.py"` → **退出码 0**（3.268 s，**Ran 2 tests: 1 OK, 1 skipped**）：<br>- `test_native_generation_and_retry`：**ok**（验证 `textGeneration`、`textCaret`、`editOperation` 代次错配返回 `Stale=2`、`OutOfCapacity`/`InvalidArgument` 返回 `Retry=0`、`StaleLease` 返回 `Stale=2` 且不记错误、`JNI_ABORT` 字节数组精确 5 次释放零泄漏）。<br>- `test_connection_callbacks`：**skipped**（`'JDK unavailable for the host InputConnection regression'`，未能在宿主执行 [GameActivity.java.tmpl](../../templates/android/GameActivity.java.tmpl) 的 Java `InputConnection` 状态机回归） |
| 原始材料 | `%TEMP%\nova-core-44\android_ime.log` |

### 轮次 5 — 仓外零 STL C++20 专项探针 `probe_core44.cpp`（平台 IMM32 vs `Runtime2DApp` vs 合成 `UiSystem` 三链路分测）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE44-20261224-PROBE-01`；执行者：`core-44` |
| 构建 | 基线 `b5680c0`；先在 `%TEMP%\nova-core-44\win32_dx12_msvc` 增编 `nova_runtime_2d.lib`（`-DNOVA_BUILD_RUNTIME_2D=ON -DNOVA_RUNTIME_2D_ENABLE_UI=ON`，114/114 步退出码 0），再用 MSVC `19.44.35229.0` x64 `/nologo /MD /std:c++20 /O2 /W4 /WX /EHs-c- /GR- /utf-8 /DNOVA_RUNTIME2D_HAS_UI=1` 编译 `%TEMP%\nova-core-44\probe_core44.cpp`（严格零 STL），链接 `nova_runtime_2d.lib`、`nova_ui.lib`、`rmlui.lib`、`nova_foundation.lib` 等全部原生静态库及 `imm32.lib`/`user32.lib`/`dwrite.lib`。<br>制品 SHA-256：<br>- `probe_core44.cpp` (`36,272 B`): `E7FB1177BF71B6B06B788C89267259CF122EE58F5B22B0181D4F070D6A90CC89`<br>- `probe_core44.exe` (`6,953,984 B`): `6E8D8A3C237675CF47B04C705F487AB2C86DEC820C651153A1D4073BF494C0C5` |
| 环境 | Windows 10 `10.0.19045.0` x64；真实 `imm32.dll` 私密 `HIMC` + `Runtime2DApp` (`NullDevice`) + `UiSystem` (RmlUi 6.1) + `HeapAllocator` 泄漏核算 |
| 执行 | 运行 `%TEMP%\nova-core-44\probe_core44.exe` → **退出码 0**（**393/393 检查通过、0 失败、0 泄漏**）：<br>- `SUITE_A_DONE checks=311 failures=0`（直调 `UiSystem` 合成事件）<br>- `RUNTIME2D_CLICK_NONEDIT_RETURN_COMMIT code=27`（`Runtime2DApp` + `UiWindowStack` 点击非可编辑按钮再点回，拒绝过期提交返回 `ErrorCode::StaleLease`）<br>- `SUITE_BC_DONE checks=390 failures=0`（`Runtime2DApp` 输入管线 + 真实 Win32 IMM32 `ImeSession`/`PositionIme`/`ImmNotifyIME`）<br>- `PROBE_CORE44_GAPS d01_click_composing=1 d01b_click_bs_split=1 d02_blur_return_stale=1 d03_comp_key_bs=1 d03b_comp_direct_del=1 d04_ta_255_ime=1`<br>- `PROBE_CORE44_SUMMARY checks=393 failures=0 activeCount=0 activeBytes=0 invalidFree=0 ok=1` |
| 原始材料 | `%TEMP%\nova-core-44\probe_core44.cpp`、`%TEMP%\nova-core-44\probe_core44.log`、`%TEMP%\nova-core-44\runtime2d_build.log` |

---

## 平台输入法 vs 合成事件分测对比矩阵

| 验证维度 | 平台 IME 路径（OS/宿主代次门控） | 合成事件路径（`Runtime2DApp` / 直调 `UiSystem`） | 实测结论与差异 |
| --- | --- | --- | --- |
| 1. 组合中切焦（A → B、失焦至非可编辑、窗口失焦、关文档） | **Win32** (`probe_core44` Suite C2 + `win32_ime`)：`ImeSession::Accept(gen)` 检测 `platGenB != platGenA` 立即拒绝并取消（`canceled=true`），调 `ImmNotifyIME(CPS_CANCEL)` + `app.ImeCancelComposition()`。<br>**Web** (`ime.cjs`)：64 位 `hi/lo` 变动时 `sync()` 卸载旧 `<textarea>` 并 `abort()`，旧节点迟到 `compositionend`/`beforeinput` 零写入。<br>**Android JNI** (`test_game_ime.py`)：`editOperation` 核对 `generation` 错配直接返 `Stale=2` | **程序切焦 `FocusElement(b)`**：调用 `InterruptImeOnFocusChange`，`composing=false`，迟到 `ImeCommitComposition` 返回 `StaleLease`（通过）。<br>**`Runtime2DApp::OnFocusLost`**：经 `UiWindowStack::OnFocusLost` 调 `InterruptHostTextInput` 递增代次并中断组合，恢复后旧提交返回 `StaleLease`（通过）。<br>**`Runtime2DApp::ClickPointer` 切焦**：经 `UiWindowStack::SyncContextState` 中断组合，非可编辑往返提交返回 `StaleLease (27)`（通过）。<br>**直调 `UiSystem::ProcessPointerClick`**：**复现 D-01 / D-01b / D-02**（未中断 `ctx->ime.composing` 与 `focusedElement`） | **平台门控与 `Runtime2DApp` 路径通过；直调 `UiSystem` 指针切焦存在 D-01/D-01b/D-02 缺口** |
| 2. 组合撤销（`Cancel` / 空提交 / `blur`） | **Win32** (`windows_host.cpp` `WM_IME_ENDCOMPOSITION` / `GCS_COMPSTR` 空字节 / `WM_KILLFOCUS`) 与 **Web** (`ime.cjs` 空 `compositionend` 与 `blur`) 均调用 `ImeCancelComposition`，已提交文本零篡改 | `UiSystem::ImeCancelComposition` 与 `Runtime2DApp::ImeCancelComposition` 清空 `composing`/`preeditText` 且支持幂等二次调用；空预编辑 `ImeSetComposition("")` 清空组合态；畸形 UTF-8/嵌入 NUL/超长输入拒绝且保留原预编辑可重试 | **双路径全部通过** |
| 3. 组合提交无重复写入 | **Win32**：`WindowProc` 消费 `WM_IME_COMPOSITION` 返回 `0` 阻断系统合成 `WM_CHAR`，`WM_IME_ENDCOMPOSITION` 仅做幂等 `ImeCancelComposition`（Suite C3 验证单次写入 `"新"`）。<br>**Web**：`compositionend` 写入后设立 `justCommittedText` 拦截紧随其后的 `insertFromComposition` 与 WebKit `insertText` 事件（`ime.cjs` 验证 `"你好"` 单次写入） | `UiSystem::ImeSetComposition` 仅写 `data-ime-preedit` 属性不写入控件值，`ImeCommitComposition` 清预编辑并单次转调 `ProcessTextInput`（Suite A1/B1 + `FONT-06` 验证 `"Hi你好"` 单次写入）。**注**：`<textarea>` 已存 ≥255 字节时触发 **D-04**（`OutOfCapacity` 拒绝提交） | **常规长度双路径通过；≥255 B `<textarea>` 存在 D-04 缺口** |
| 4. 删字符（字素簇安全）与组合态按键拦截 | **Win32**：真实 IMM32 组合态按键下发 `VK_PROCESSKEY`，`windows_host.cpp:KeyCode` 映射为 `0` 丢弃，不进入 `FeedKeyWithModifiers`。<br>**Web**：`handleKeyDown` 在 `active.composing \|\| ev.isComposing \|\| keyCode === 229` 时直接吞并；非组合态 `Backspace`/`Delete` 与 `Shift+Arrow` 对 `e\u0301`（3 B）与 25 B ZWJ 家庭 Emoji 原子操作 | **非组合态**（Suite A5/B3）：`SnapToGraphemeBoundary`/`PrevGraphemeCluster`/`NextGraphemeCluster` 对 52 B 混合样本（ASCII + `e\u0301` + `👨‍👩‍👧‍👦` + `🇨🇳` + `👍🏽` + `你好`）全部内部字节偏移对齐无劈裂；单次 `VK_BACK`/`VK_DELETE`、`Shift+Arrow` 选区替换、`maxlength=4` 截断均 100% 字素簇安全，且编辑态物理键不泄漏至玩法 `InputRouter`。<br>**组合态**（Suite A4）：**复现 D-03 / D-03b**——合成 `ProcessKeyEvent(VK_BACK)` 跌落 RmlUi 劈裂 ZWJ（`26 -> 22 B`），直调 `DeleteTextBackward` 亦篡改已提交文本 | **非组合态双路径通过；组合态合成按键/直调删除存在 D-03/D-03b 缺口** |
| 5. 候选关闭后下一次有效输入 | **Win32**（Suite C3）：容量溢出 `Action::Retry` 后同代重试提交成功、`WM_IME_ENDCOMPOSITION` 结束会话后下一次 `WM_CHAR`（`FeedTextInput("!")`）成功。<br>**Web**（`ime.cjs`）：撤销/`blur`/恢复焦点后下一次 `beforeinput`/`insertText`/`insertFromPaste` 与新组合均成功 | **Suite A1/A2/A3a/B1/B2/B4**：正常提交、显式撤销、畸形拒绝恢复、程序切焦、`OnFocusLost -> OnFocusGained` 后，下一次普通文本输入（`ProcessTextInput`/`FeedTextInput`）与新一轮组合提交均成功 | **双路径全部通过** |

---

## 本轮发现的工程缺口（源码核查 + 最小可复现证据）

因 `engine/ui/`、`engine/runtime_2d/runtime_app_input.cpp` 与 `tests/ui/` 处于 2026-12-21 `high20-*` `Review` 锁，本任务严格遵守独占写集未修改任何源码，将 4 项已实测复现的缺口与 1 项环境限制如实留档：

1. **D-01 / D-01b（P1 · 直调 `UiSystem::ProcessPointerClick`/`ProcessPointerButton` 指针切焦未中断活跃组合，导致紧随的 `Backspace` 劈裂 ZWJ 字素簇）**
   - **出处**：[engine/ui/rmlui_bridge.cpp](../../engine/ui/rmlui_bridge.cpp#L1685-L1692)（`ContextKeyboard::OnActivate`）、[engine/ui/rmlui_bridge.cpp](../../engine/ui/rmlui_bridge.cpp#L2837-L2895)（`ProcessPointerClick`）、[engine/ui/rmlui_bridge.cpp](../../engine/ui/rmlui_bridge.cpp#L2962-L3017)（`DispatchFocusedKey`）。
   - **根因**：`FocusElement()` 显式调用 `InterruptImeOnFocusChange(*ctx, el)`，但指针点击切焦仅由 RmlUi 内部触发 `ContextKeyboard::OnDeactivate`/`OnActivate` 更新 `keyboard.generation`，既未清除 `ctx->ime.composing`/`preeditText` 也未清理旧控件 `data-ime-preedit`。在直调 `UiSystem`（未经过 `UiWindowStack::SyncContextState`）时，点击另一 `<input>` 后 `ctx->ime.composing` 仍为 `true`；紧接着按下 `VK_BACK` 时 `DispatchFocusedKey` 第 2962 行 `!ctx->ime.composing` 为假，按键跌落至 RmlUi 原生 `WidgetTextInput`，按单码点删除 4 字节而非整簇 25 字节。
   - **最小复现与观测**：`%TEMP%\nova-core-44\probe_core44.cpp` Suite A3b，实测日志：
     - `OBSERVED_GAP D-01: ProcessPointerClick focus-switch left GetImeState.composing=1 preedit='click_pre' focusedElementId='in_b'`
     - `OBSERVED_GAP D-01b: Backspace after pointer-click focus-switch bypassed cluster handler! len=22 (expected 1 'Q')`
   - **修复与复测条件**：在 `ContextKeyboard::OnActivate`/`OnDeactivate`（或在 `ProcessPointerClick`/`ProcessPointerButton` 焦点变化检测处）统一调用 `InterruptImeOnFocusChange` 并同步 `ctx->focusedElement`；修复后重跑 `probe_core44.exe` 应观测 `d01_click_composing=0 d01b_click_bs_split=0`。
2. **D-02（P1 · 直调 `UiSystem` 指针点击非可编辑元素再点回原 `<input>` 后允许陈旧合成 `ImeCommitComposition` 写入）**
   - **出处**：[engine/ui/rmlui_bridge.cpp](../../engine/ui/rmlui_bridge.cpp#L3074-L3086)（`InterruptImeOnFocusChange`）与 [engine/ui/rmlui_bridge_private.h](../../engine/ui/rmlui_bridge_private.h#L696-L702)（`ContextKeyboard::OnDeactivate`）。
   - **根因**：点击非可编辑 `<button>` 时 `OnDeactivate` 仅将 `keyboard.generation` 归零，未调用 `InterruptImeOnFocusChange(*ctx, nullptr)` 且未重置 `ctx->focusedElement`。随后点回同一 `<input>`（新代次 `genAfterReturn != genBeforeBlur`）并调 `ImeCommitComposition("ZOMBIE")` 时，`SyncEditableFocus` 比较 `ctx.focusedElement == &element` 误判焦点未变而跳过中断，放行陈旧提交。（注：`Runtime2DApp` + `UiWindowStack` 经 `SyncContextState` 已拦截并返回 `ErrorCode::StaleLease (27)`。）
   - **最小复现与观测**：`%TEMP%\nova-core-44\probe_core44.cpp` Suite A3c，实测日志：`OBSERVED_GAP D-02: Pointer-click to non-editable button then back to same input allowed stale ImeCommitComposition! text='BASEZOMBIE'`。
   - **修复与复测条件**：在 `ContextKeyboard::OnDeactivate`（及 `SyncEditableFocus` 比较 `keyboard.generation` 变化）时触发 `InterruptImeOnFocusChange(*ctx, nullptr)`；修复后重跑 `probe_core44.exe` 应观测 `d02_blur_return_stale=0`。
3. **D-03 / D-03b（P1 · 组合输入态下合成 `ProcessKeyEvent(VK_BACK)` 跌落 RmlUi 劈裂 ZWJ 簇，直调 `DeleteTextBackward` 亦篡改已提交文本）**
   - **出处**：[engine/ui/rmlui_bridge.cpp](../../engine/ui/rmlui_bridge.cpp#L2962-L3017)（`DispatchFocusedKey`）与 [engine/ui/rmlui_bridge.cpp](../../engine/ui/rmlui_bridge.cpp#L3777-L3849)（`DeleteTextBackward`/`DeleteTextForward`）。
   - **根因**：`DispatchFocusedKey` 在 `ctx->ime.composing == true` 时仅跳过自研字素簇编辑分支，却未提前返回拦截编辑键（`KI_BACK`/`KI_DELETE`/`KI_LEFT`/`KI_RIGHT`/`KI_HOME`/`KI_END` 等），导致合成按键直接落入 `ctx->rmlContext->ProcessKeyDown` 篡改预编辑背后的已提交文本并按单码点劈裂 ZWJ 簇；同时 `DeleteTextBackward`/`DeleteTextForward`/`DeleteTextSelection`/`ReplaceTextSelection`/`MoveTextCaret`/`SelectAllText` 均未检查 `ctx->ime.composing`。
   - **最小复现与观测**：`%TEMP%\nova-core-44\probe_core44.cpp` Suite A4，实测日志：
     - `OBSERVED_GAP D-03: ProcessKeyEvent(VK_BACK) during composing==true fell through to RmlUi and mutated committed text! before=26 after=22`
     - `OBSERVED_GAP D-03b: UiSystem::DeleteTextBackward succeeded during composing==true and mutated text='KEE'`
   - **修复与复测条件**：`ctx->ime.composing == true` 时在 `DispatchFocusedKey` 吞并编辑/导航键（不落入 RmlUi）并在直调编辑 API 中返回 `ErrorCode::InvalidState`（与 Web 桥一致）；修复后重跑 `probe_core44.exe` 应观测 `d03_comp_key_bs=0 d03b_comp_direct_del=0`。
4. **D-04（P2 · `<textarea>`/`<input>` 超过 254 字节后 `UiSystem::ImeCommitComposition` 被 256 字节快照上限错误阻断）**
   - **出处**：[engine/ui/rmlui_bridge.cpp](../../engine/ui/rmlui_bridge.cpp#L3218-L3220) 与 [engine/ui/ui_dom.hpp](../../engine/ui/ui_dom.hpp#L284)。
   - **根因**：`UiImeState::committedValue` 为 256 字节诊断快照（`UiFixedText<256>`）。对 `editable != nullptr` 的真表单控件，`ImeCommitComposition` 实际通过 `ProcessTextInput` 写入 RmlUi DOM，却仍在第 3218 行按 `sizeof(ctx->ime.committedValue.data) - ctx->ime.committedValue.length` 拒绝提交，导致 `<textarea>` 已输入 260 字节后所有 IME 提交均失败（`OutOfCapacity`）。
   - **最小复现与观测**：`%TEMP%\nova-core-44\probe_core44.cpp` Suite A6，实测日志：`OBSERVED_GAP D-04: ImeCommitComposition rejected with OutOfCapacity when textarea already holds >=255 bytes (len=260)`。
   - **修复与复测条件**：对 `editable != nullptr` 分支按单次提交负载长度及控件自身 `maxlength` 校验，仅在非表单回退分支受 `UiFixedText<256>` 限制；修复后重跑 `probe_core44.exe` 应观测 `d04_ta_255_ime=0`。
5. **环境与跨端覆盖边界（诚实单列）**：
   - 本机未安装 JDK（`javac`/`java` 缺失），`tests/android/test_game_ime.py::test_connection_callbacks` 跳过；Android/iOS 真机与真实桌面/移动浏览器系统输入法（微软拼音/日语 IME/Gboard/iOS 软键盘）未实测，不得外推。

---

## 分项判定与独立复核

按 [十五项验收检查](../../docs/engineering/DEFINITION_OF_DONE.md) 逐项记录：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | --- | --- |
| 01 功能 | `CORE-44` / `C15-01` / `PRD-003` / `FONT-06`：组合预编辑分离、单次提交、撤销、字素簇安全删除、候选关闭后下一次有效输入 | `CORE44-20261224-UI-WASM-01`（18/18 PASS）、`CORE44-20261224-WIN32-IME-01`（`win32_ime` + `--private-context` + `nova_ui_tests` 18/18 PASS）、`CORE44-20261224-WEB-HOST-01`（`ime.cjs` + `check.cjs` PASS）、`CORE44-20261224-PROBE-01`（Suite A1/A2/A5/B1..B4/C1..C3 全通过） | **部分通过** | 平台路径与 `Runtime2DApp` 稳态功能全通过；直调 `UiSystem` 组合态/指针切焦存在 **D-01..D-04** |
| 02 边界 | 空串、嵌入式 NUL、非法 UTF-8、128 B 预编辑/256 B 提交上限、`maxlength=4` 截断、64 位 `hi/lo` 代次切分、`ImeCaret` 负值/NaN/Inf/零尺寸、4/4 公共头零 STL/RmlUi 隔离 | `CORE44-20261224-UI-WASM-01`（4/4 公共头纯度 + `FONT-06`）、`CORE44-20261224-WIN32-IME-01`（`ImeCaret` 边界全拒绝）、`CORE44-20261224-WEB-HOST-01`（64 位 `hi/lo` 防 JS Number 碰撞）、`CORE44-20261224-PROBE-01`（52 B 混合簇全部内部字节偏移对齐 + `maxlength=4` 不劈裂；`<textarea>` ≥255 B 暴露 **D-04**） | **部分通过** | 缺口：**D-04**（`engine/ui/rmlui_bridge.cpp:3218-3220`）；`high20-*` 解冻后由 `C15-01` 修复并复测 |
| 03 错误 | 注入坏 UTF-8、嵌入 NUL、超长预编辑/提交、`StaleLease`、非可编辑/只读控件、关闭文档后迟到提交，核对错误码与零副作用 | `CORE44-20261224-PROBE-01`（`InvalidArgument`、`OutOfCapacity`、`StaleLease`、`InvalidState` 全核对）、`CORE44-20261224-ANDROID-HOST-01`（`Retry=0/Stale=2`）、`CORE44-20261224-WIN32-IME-01`（`ImeSession::Resolve` 策略全覆盖） | **部分通过** | 直调 `UiSystem` 组合态 `VK_BACK` 与 `DeleteTextBackward` 未拒绝（**D-03/D-03b**） |
| 04 恢复 | 错误拒绝保旧预编辑可重试、撤销/`blur`/失焦/切焦/文档重开后下一次普通输入与新组合均成功、无重复提交 | `CORE44-20261224-PROBE-01`（Suite A2/A3a/B2/B4/C2/C3 重试与候选关闭后下一次输入全通过）、`CORE44-20261224-WEB-HOST-01`（`ime.cjs` 撤销/`blur`/恢复焦点后输入通过）、`CORE44-20261224-UI-WASM-01`（`FONT-06` 失败换肤保值保焦通过） | **部分通过** | 直调 `UiSystem` 指针点击切焦/往返存在 **D-01/D-01b/D-02**；`high20-*` 解冻修复后复跑 `probe_core44.exe` 核实全部 `d0*=0` |
| 05 生命周期 | 跨上下文同名元素隔离、多轮关闭/重开代次单调递增、`OnFocusLost` 刷新代次、隐藏 `<textarea>` 与私密 `HIMC` 销毁清理 | `CORE44-20261224-UI-WASM-01`（`FONT-06` 双上下文同名 `#editable` 2 轮重开隔离）、`CORE44-20261224-PROBE-01`（`CloseDocument`、`OnFocusLost -> OnFocusGained`、`ImmAssociateContext`/`ImmDestroyContext` 还原清理）、`CORE44-20261224-WEB-HOST-01`（`AbortController` 卸载旧 `<textarea>`） | 通过 | 无 |
| 06 内存 | 退出零堆泄漏、零非法释放、JNI 字节数组 `JNI_ABORT` 完整释放、Web 桥 `_malloc`/`_free` 平衡、64 KiB WASM 栈检查 | `CORE44-20261224-PROBE-01`（`HeapAllocator`: `activeCount=0, activeBytes=0, invalidFree=0`）、`CORE44-20261224-WEB-HOST-01`（`outstanding === 0`）、`CORE44-20261224-ANDROID-HOST-01`（`env.releases == 5`）、`CORE44-20261224-UI-WASM-01`（`C15_STACK bytes=65536`, `-sSTACK_OVERFLOW_CHECK=2`） | 通过 | 无 |
| 07 并发 | 线程归属（`UiSystem`、`ContextKeyboard`、`Runtime2DApp` IME、Win32 `WindowProc` IMM32、Web 主线程 DOM、Android Activity Looper 均契约限定 UI 主线程串行） | [rmlui_bridge.cpp](../../engine/ui/rmlui_bridge.cpp#L1686) 与 [GameActivity.java.tmpl](../../templates/android/GameActivity.java.tmpl#L29) 明确限定 UI 所属主线程串行，无跨线程并发写入 IME 状态 | N/A | 依据：全部平台与核心 IME 契约均为 UI 主线程单线程模型；待独立复核人确认 |
| 08 性能 | 稳态 UI 布局与 500 格 `C15-COST` 帧成本基线未退化 | `CORE44-20261224-UI-WASM-01` 与 `CORE44-20261224-WIN32-IME-01`（`PASS C15-COST cells=500 frames_per_case=20`，`costs.json` 留存） | 通过 | 无真实 GPU 帧与移动端长稳采集 |
| 09 跨端 | Windows IMM32、Web（Node 宿主模拟 DOM + WASM32）、Android JNI C++ 宿主单测、Android Java / 真机、iOS 分列记录 | 已测 Windows x64（MSVC + 真实 `imm32.dll`）、Emscripten wasm32（Node）、Web 宿主模拟 DOM（Node）、Android JNI C++ 宿主单测；**未测** Android Java `InputConnection`（无 JDK 跳过）、Android/iOS 真机软键盘与真实桌面/移动浏览器系统 IME | 未测 | 缺口：安装 JDK 补跑 `test_connection_callbacks`，并在真机/真实浏览器上验证系统输入法；负责人：跨端真机验收人 |
| 10 正式集成 | `Runtime2DApp`（`runtime_app_input.cpp`）+ `UiWindowStack` + `UiSystem` + `windows::ImeSession` + Web `createWebTextInput` 正式入口 | `CORE44-20261224-PROBE-01` Suite B/C 经正式 `Runtime2DApp` + `windows_ime.hpp` + `imm32.dll` 端到端验证；`CORE44-20261224-WEB-HOST-01` 经正式模板 `runtime2d_host.js.tmpl` 验证；尚无正式外部游戏窗口与真系统输入法端到端验证 | 部分通过 | 正式游戏窗口内真系统输入法交互归后续 `CORE-50` 与端到端宿主实测 |
| 11 真实制品 | 冻结修订 `b5680c0`、锁定零补丁 RmlUi `58c75153`、全量构建命令、开关与 7 项产物 SHA-256 均已登记并实跑 | 上述 5 轮次全部基于 `b5680c0` 仓外编译运行，全部制品 SHA-256 见上表 | 通过 | 覆盖原生/WASM 测试制品与 Web 模板；Android APK / iOS IPA 未构建 |
| 12 可观测性 | 运行号关联全部原始日志、`verify_report.json`、`costs.json`、`UiImeState` 与结构化探针摘要 | 全部 5 轮次日志与制品留存于 `%TEMP%\nova-core-44\` | 通过 | 无 |
| 13 自动化回归 | 文档检查、脚本单测及 5 轮次回归退出码 `0` | `tests/ui/verify.py` (0)、`ctest -R win32_ime` (0)、`nova_win32_ime_tests --private-context` (0)、MSVC `nova_ui_tests` (0)、`ime.cjs` (0)、`check.cjs` (0)、`test_game_ime.py` (1 OK / 1 skipped, 0)、`probe_core44.exe` (393/393, 0)；`python -B scripts/check_docs.py`（`211 documents`, exit `0`）；`python -B -m unittest discover -s scripts -p "test_*.py"`（`122/122 OK`, `41.458s`, exit `0`） | 部分通过 | `test_game_ime.py::test_connection_callbacks` 因本机无 JDK 跳过；`probe_core44.exe` 同步留档 D-01..D-04 |
| 14 兼容 | 零源码/API/ABI 变更、ADR-0012 零 STL 边界、RmlUi 零补丁锁及 Web 模板导出表检查 | 4/4 `engine/ui/*.hpp` 公共头纯度通过、`runtime2d_main.cpp.tmpl` 零 STL 导出正则通过、`probe_core44.cpp` `/W4 /WX /EHs-c- /GR-` 严格零 STL 通过 | 通过 | 无 |
| 15 独立复核 | 由实现者以外的复核人核对差异、原始证据、D-01..D-04 复现、Android JDK 跳过边界与检查 07 N/A 依据 | 待 `@rev-r3-ui` 独立复核 | 未测 | 负责人：`@rev-r3-ui`；复测条件：审阅本报告、确认 D-01..D-04 与检查 07 N/A 依据并按需复跑仓外命令 |

### 独立复核结论（待填写）

- 复核人：待 `@rev-r3-ui` 填写
- 日期：待填写
- 复核意见 / 分歧 / N/A 确认：待填写
