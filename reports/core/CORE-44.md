# CORE-44 任务证据记录：输入法组合、焦点切换/撤销/提交/字素安全删除与平台-合成事件分离实测验证

按 [核心验收矩阵 CORE-44](../../docs/engineering/CORE_ACCEPTANCE.md#core-44)、[证据模板](../../docs/templates/EVIDENCE.md) 与 [研发交付与验收标准](../../docs/engineering/DEFINITION_OF_DONE.md) 归集本轮实测、反例、平台输入法与合成事件分测及仓外零 STL C++20 探针证据。基线 `b5680c0` 初次验收（保留于下文历史轮次 1–5）暴露了 4 项合成事件/直调 `UiSystem` 缺口 `D-01..D-04`；**Round 18（基线 `6275853`，`r18-core44-46-inp`）已在 `engine/ui/rmlui_bridge.{cpp,_private.h}`、`engine/ui/ui_system.hpp`、`engine/runtime_2d/runtime_app_input.cpp` 与 `shells/windows_dx12/windows_{host.cpp,ime.hpp}` 中全部修复并完成回归闭环**。

> **结论摘要（Round 18，基线 `6275853`）**：**PASS / Done（`D-01/D-01b`、`D-02`、`D-03/D-03b`、`D-04` 4 项缺陷全部修复并经零 STL C++20 回归探针 `157/157` 实测清零且 `0` 堆/RHI 泄漏；Emscripten WASM32 `tests/ui` 18/18、`tests/harden_ui_layout` 6/6 3,382 检查、MSVC VS 17 2022 Release `nova_ui_tests` 18/18、`nova_runtime_ui_components_tests`、`nova_runtime_2d_tests`、`nova_wave_integration_tests` 12,940 检查、Win32 `ctest -C Release -R "^win32_"` 5/5 含 `win32_ime` 及 `--private-context` 真实 IMM32、Web 宿主 `ime.cjs`/`check.cjs`、Android JNI C++ 宿主单测与 `check_docs.py` 全通过。环境边界诚实单列：本机无 JDK 导致 Android Java `test_connection_callbacks` 跳过，Android/iOS 真机与真实桌面/移动浏览器系统 IME 未在无头桌面 CI 上实测，不外推。）**
> - **Round 18 修复闭环**：
>   - **D-01 / D-01b（已修复）**：`ContextKeyboard` 绑定所属 `ContextSlot* owner` 并记录 `imeCompositionGen`；`ContextKeyboard::OnDeactivate` / `OnActivate`、`ProcessPointerClick`、`ProcessPointerButton` 与 `CloseDocument` 统一同步焦点并触发 `InterruptImeOnFocusChange`，清零旧控件 `data-ime-preedit`、`composing` 与 `preeditText` 并置 `imeInterrupted=true`；指针点击切焦后紧随的 `VK_BACK` 命中字素簇处理器，原子删除整簇 25 字节 ZWJ 家庭 Emoji（`26 -> 1 'Q'`），迟到提交返 `ErrorCode::StaleLease`。
>   - **D-02（已修复）**：`ContextKeyboard::OnDeactivate` 在点击非可编辑控件失焦时立即中断组合并清空 `focusedElement`/`focusedElementOwner`；点回同一 `<input>` 时新代次下 `imeInterrupted` 保持 `true`，过时代次/无代次合成 `ImeCommitComposition("ZOMBIE")` 返回 `ErrorCode::StaleLease`，文本保持 `"BASE"`，新一轮 `ImeSetComposition` 后恢复提交。
>   - **D-03 / D-03b（已修复）**：`UiWindowStackBridge::DispatchFocusedKey` 在 `ctx->ime.composing == true` 期间吞并编辑/导航/提交键（`KI_BACK`/`KI_DELETE`/`KI_LEFT`/`KI_RIGHT`/`KI_UP`/`KI_DOWN`/`KI_HOME`/`KI_END`/`KI_PRIOR`/`KI_NEXT`/`KI_RETURN`/`KI_NUMPADENTER`/`Ctrl+{A,X,V,Z,Y}`），不跌落 RmlUi `WidgetTextInput`；直调 `SetTextSelection`/`SelectAllText`/`MoveTextCaret`/`DeleteTextSelection`/`ReplaceTextSelection`/`DeleteTextBackward`/`DeleteTextForward` 在组合态均返回 `ErrorCode::InvalidState`，撤销后恢复字素簇原子删除。
>   - **D-04（已修复）**：`UiSystem::ImeCommitComposition` 对活体表单控件（`editable != nullptr`）仅按单次提交负载上限（`< 256 B`，保留 `FONT-06` 256 B `OutOfCapacity` 语义）校验，允许已存 `260 B` 的 `<textarea>` 正常提交中文至 `266 B`；非表单 `<div>` 回退分支仍受 `UiFixedText<256>` 总容量保护。
>   - **Win32 宿主加固**：`windows_ime.hpp` 增加 `ImeSession::IsActive()`；`windows_host.cpp` 在活跃组合态阻断偶发 `WM_CHAR` 回声双写，失焦/候选结束同步清零 `caretSet`/`surrogateOwner` 并在失焦已离焦时保底调用 `ImeCancelComposition()`。
>   - **协同附带（CORE-49 G-02，按 `#945`）**：在 `engine/ui/rmlui_bridge.cpp` 中完成 `LoadFontFaceFromMemory` 字体二进制头预检（SFNT/OTTO/ttcf/wOFF/wOF2，拒绝损坏字节返 `IncompatibleContent` 且不递增版本，合法头递增 `BumpAllFaceVersions()`）与 `SetRasterizer` 标脏全部活跃上下文并失效文档布局（`UpdateViewportLayout` 立即检出故障光栅器），探针 `CORE49_G02_PROBE font_header_and_dirty=OK` 验证通过。
> - **历史基线 `b5680c0`（轮次 1–5 原始反例留档）**：下文完整保留 `b5680c0` 全部实测与 `D-01..D-04` 原始复现日志，不删减历史记录。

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

### 轮次 6（Round 18 修复复测）— 全量 MSVC VS 17 2022 Release + Emscripten WASM32 + 仓外零 STL 回归探针 `probe_core44_46.cpp`

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-25`；运行号：`CORE44-R18-20261225-01`；执行者：`r18-core44-46-inp`（`7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；主机：Windows 10 `10.0.19045.0` x64 |
| 构建 | 基线 `6275853` + Round 18 修复（限定写集 `engine/ui/rmlui_bridge.{cpp,_private.h}`、`engine/ui/ui_system.hpp`、`engine/runtime_2d/runtime_app_input.cpp`、`shells/windows_dx12/windows_{host.cpp,ime.hpp}`）；MSVC `19.44.35229.0`（VS 17 2022 x64 Release）与 `C:\nv41sdk\env.ps1` Emscripten WASM32 + 锁定零补丁 RmlUi `58c75153`（`C:/AA/.temp/NovaEngine/deps/rmlui-58c75153`）；全部临时目录隔离于 `D:\nova-tmp\r18-core44-46-inp` 并在收尾删除 |
| 执行 | 1. **MSVC VS 17 2022 x64 Release**（`-DNOVA_TARGET=windows -DNOVA_BACKEND=D3D12 -DNOVA_BUILD_RHI_BACKENDS=ON -DNOVA_BUILD_UI=ON -DNOVA_BUILD_UI_TESTS=ON -DNOVA_BUILD_RUNTIME_2D=ON -DNOVA_RUNTIME_2D_ENABLE_UI=ON -DNOVA_BUILD_RUNTIME_2D_TESTS=ON -DNOVA_BUILD_SHELLS=ON -DBUILD_TESTING=ON -DRMLUI_SOURCE_DIR=C:/AA/.temp/NovaEngine/deps/rmlui-58c75153`）：<br>   - `ctest --test-dir D:\nova-tmp\r18-core44-46-inp\msvc -C Release -R "^win32_" --output-on-failure --verbose` → **5/5 PASS**（`win32_glyph`, `win32_ime`, `win32_startup`, `win32_manifest_wiring_wave4`, `win32_display_haptics`，退出码 `0`）；<br>   - `nova_win32_ime_tests.exe --private-context` → **PASS**（`Private IMM32 composition and candidate positions verified`，退出码 `0`）；<br>   - `nova_ui_tests.exe` → **18/18 PASS**（`PASS FONT-06 ime_separated=1 failed_theme_preserved=1`，`failures=0`，退出码 `0`）；<br>   - `nova_runtime_ui_components_tests.exe` → **PASS**（`themes, rollback, toasts, tabs, confirm, vlist, restart, 0 leaks`，退出码 `0`）；<br>   - `nova_runtime_2d_tests.exe` → **PASS**（`0 failures`，退出码 `0`）；<br>   - `nova_wave_integration_tests.exe` → **PASS**（`checks=12940 failures=0 leaks=0`，退出码 `0`）。<br>2. **仓外零 STL C++20 回归探针** `D:\nova-tmp\r18-core44-46-inp\probe\probe_core44_46.cpp`（`/MD /std:c++20 /O2 /W4 /WX /EHs-c- /GR- /utf-8`）→ **退出码 `0`**：<br>   - `CORE44_PROBE d01_d04=OK`（覆盖 D-01 指针点击切焦、D-01b 切焦后 `VK_BACK` 原子删除 25 B ZWJ 家庭 Emoji、D-02 失焦至非可编辑 `<button>` 后点回同一 `<input>` 拒收 `StaleLease`、D-03 组合态 10 项编辑/导航/提交键 + `Ctrl+A` 拦截零劈裂、D-03b 7 项直调编辑/选区 API 返 `InvalidState`、D-04 260 B `<textarea>` 正常提交至 266 B 且 256 B 单次提交仍返 `OutOfCapacity`、`ProcessPointerButton` 切焦与 `CloseDocument` 组合中断、0 堆泄漏）；<br>   - `CORE49_G02_PROBE font_header_and_dirty=OK`（坏字体头返 `IncompatibleContent` 零版本递增、合法 SFNT 递增版本、`SetRasterizer` 标脏布局即刻拦截故障光栅器并恢复、0 堆泄漏）；<br>   - `CORE46_PROBE modality_and_gamepad_nav=OK`；<br>   - `PROBE_CORE44_46_SUMMARY checks=157 failures=0 ok=1`。<br>3. **Emscripten WASM32**（`C:\nv41sdk\env.ps1`）：<br>   - `python -B tests/ui/verify.py --output D:\nova-tmp\r18-core44-46-inp\ui` → **退出码 `0`**（4/4 公共头零 STL/RmlUi 独立编译通过、`NOVA_UI_TESTS passed_units=18/18 failures=0`、0 泄漏）；<br>   - `python -B tests/harden_ui_layout/verify.py --output D:\nova-tmp\r18-core44-46-inp\layout` → **退出码 `0`**（`suites=6/6 checks=3382 failures=0 allocs=5984/5984 leaks=0 overall_fp=b2993c58fe756464 wasm repeat parity=100%`）。<br>4. **跨宿主与文档门禁**：<br>   - `node tests/web_host/ime.cjs` & `node tests/web_host/check.cjs` → **PASS**（退出码 `0`）；<br>   - `python -B -m unittest -v tests/android/test_game_ime.py` → **1 PASS / 1 SKIPPED**（`test_native_generation_and_retry` ok；`test_connection_callbacks` 无 JDK 跳过）；<br>   - `python -B scripts/check_docs.py` → **退出码 `0`**（`OK 211 documents, 7 PRDs, 32 ADRs, 7 specs, 45 requirements, 45 scenarios, 45 tasks, 12 experiments, 461 execution units`） |

---

## 平台输入法 vs 合成事件分测对比矩阵（Round 18 修复后）

| 验证维度 | 平台 IME 路径（OS/宿主代次门控） | 合成事件路径（`Runtime2DApp` / 直调 `UiSystem`） | 实测结论与差异 |
| --- | --- | --- | --- |
| 1. 组合中切焦（A → B、失焦至非可编辑、窗口失焦、关文档） | **Win32** (`win32_ime` + `windows_host.cpp`)：`ImeSession::Accept(gen)` 检测代次变更立即拒绝并取消，`ImmNotifyIME(CPS_CANCEL)` + `app.ImeCancelComposition()`，活跃态阻断偶发 `WM_CHAR`。<br>**Web** (`ime.cjs`)：64 位 `hi/lo` 变动卸载旧 `<textarea>` 并 `abort()`。<br>**Android JNI** (`test_game_ime.py`)：代次错配返 `Stale=2` | **程序切焦 `FocusElement(b)`**、**`Runtime2DApp::OnFocusLost`**、**`Runtime2DApp::ClickPointer`**、**直调 `UiSystem::ProcessPointerClick`/`ProcessPointerButton`** 与 **`CloseDocument`**：Round 18 后均统一中断组合、清 `data-ime-preedit` 与 `focusedElement`、递增代次，迟到提交与非可编辑往返旧提交均返 `ErrorCode::StaleLease`（D-01/D-01b/D-02 全部关闭） | **双路径全部通过** |
| 2. 组合撤销（`Cancel` / 空提交 / `blur`） | **Win32** (`WM_IME_ENDCOMPOSITION` / 空 `GCS_COMPSTR` / `WM_KILLFOCUS`) 与 **Web** (`ime.cjs` 空 `compositionend` 与 `blur`) 均调用 `ImeCancelComposition`，清零 `caretSet`，已提交文本零篡改 | `UiSystem::ImeCancelComposition` 与 `Runtime2DApp::ImeCancelComposition` 幂等清空组合态与 `imeCompositionGen`；畸形 UTF-8/嵌入 NUL/超长输入拒绝且保留原预编辑可重试 | **双路径全部通过** |
| 3. 组合提交无重复写入 | **Win32**：`WM_IME_COMPOSITION` 返 `0` 阻断系统合成 `WM_CHAR`，`Host::Character` 在 `ime.IsActive()` 期间拦截偶发回声。<br>**Web**：`justCommittedText` 拦截紧随 `compositionend` 的 `insertFromComposition`/`insertText` | `ImeSetComposition` 仅写 `data-ime-preedit`，`ImeCommitComposition` 清预编辑后单次转调 `ProcessTextInput`；Round 18 修复 D-04 后 `260 B` `<textarea>` 正常提交至 `266 B`（单次 256 B 仍返 `OutOfCapacity`） | **双路径全部通过** |
| 4. 删字符（字素簇安全）与组合态按键拦截 | **Win32**：`VK_PROCESSKEY -> 0`；**Web**：`handleKeyDown` 吞并 `composing/keyCode=229` | **非组合态**：52 B 混合样本与 25 B ZWJ 家庭 Emoji 原子删除；**组合态**（Round 18 修复 D-03/D-03b）：`DispatchFocusedKey` 吞并编辑/导航/提交键，7 项直调编辑/选区 API 返回 `InvalidState`，零劈裂、零篡改 | **双路径全部通过** |
| 5. 候选关闭后下一次有效输入 | **Win32** / **Web**：撤销/`blur`/结束会话/恢复焦点后下一次普通输入与新一轮组合均成功 | 正常提交、显式撤销、畸形拒绝恢复、指针/程序切焦、失焦恢复后下一次普通输入与新组合均成功 | **双路径全部通过** |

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
| 01 功能 | `CORE-44` / `C15-01` / `PRD-003` / `FONT-06`：组合预编辑分离、单次提交、撤销、字素簇安全删除、候选关闭后下一次有效输入 | `CORE44-R18-20261225-01`（`tests/ui` 18/18、`harden_ui_layout` 6/6、`win32_*` 5/5 + `--private-context`、`nova_ui_tests` 18/18、`nova_runtime_ui_components_tests`、`nova_runtime_2d_tests`、`nova_wave_integration_tests` 12,940、`ime.cjs`/`check.cjs`、`probe_core44_46` 157/157 PASS） | **通过** | `b5680c0` 遗留 D-01..D-04 已在 Round 18 全部修复关闭 |
| 02 边界 | 空串、嵌入式 NUL、非法 UTF-8、128 B 预编辑/256 B 单次提交上限、≥255 B `<textarea>` 持续提交、`maxlength=4` 截断、64 位 `hi/lo` 代次切分、`ImeCaret` 负值/NaN/Inf/零尺寸、4/4 公共头零 STL/RmlUi 隔离 | `CORE44-R18-20261225-01`（4/4 公共头纯度通过、`D-04` 260→266 B 提交通过且 256 B 单次提交仍返 `OutOfCapacity`、`CORE49_G02` 坏字体头拒绝） | **通过** | D-04 已修复关闭 |
| 03 错误 | 注入坏 UTF-8、嵌入 NUL、超长预编辑/提交、`StaleLease`、非可编辑/只读控件、关闭文档后迟到提交、组合态编辑 API `InvalidState` | `CORE44-R18-20261225-01`（`InvalidArgument`、`OutOfCapacity`、`StaleLease`、`InvalidState` 全核对，D-03/D-03b 全通过） | **通过** | D-03/D-03b 已修复关闭 |
| 04 恢复 | 错误拒绝保旧预编辑可重试、撤销/`blur`/失焦/指针切焦/往返非可编辑控件/文档关闭后下一次普通输入与新组合均成功、无重复提交 | `CORE44-R18-20261225-01`（D-01/D-01b/D-02 全部实测恢复通过，`FONT-06` 通过） | **通过** | D-01/D-01b/D-02 已修复关闭 |
| 05 生命周期 | 跨上下文同名元素隔离、多轮关闭/重开代次单调递增、`OnFocusLost` 刷新代次、隐藏 `<textarea>` 与私密 `HIMC` 销毁清理 | `CORE44-20261224-UI-WASM-01`（`FONT-06` 双上下文同名 `#editable` 2 轮重开隔离）、`CORE44-20261224-PROBE-01`（`CloseDocument`、`OnFocusLost -> OnFocusGained`、`ImmAssociateContext`/`ImmDestroyContext` 还原清理）、`CORE44-20261224-WEB-HOST-01`（`AbortController` 卸载旧 `<textarea>`） | 通过 | 无 |
| 06 内存 | 退出零堆泄漏、零非法释放、JNI 字节数组 `JNI_ABORT` 完整释放、Web 桥 `_malloc`/`_free` 平衡、64 KiB WASM 栈检查 | `CORE44-20261224-PROBE-01`（`HeapAllocator`: `activeCount=0, activeBytes=0, invalidFree=0`）、`CORE44-20261224-WEB-HOST-01`（`outstanding === 0`）、`CORE44-20261224-ANDROID-HOST-01`（`env.releases == 5`）、`CORE44-20261224-UI-WASM-01`（`C15_STACK bytes=65536`, `-sSTACK_OVERFLOW_CHECK=2`） | 通过 | 无 |
| 07 并发 | 线程归属（`UiSystem`、`ContextKeyboard`、`Runtime2DApp` IME、Win32 `WindowProc` IMM32、Web 主线程 DOM、Android Activity Looper 均契约限定 UI 主线程串行） | [rmlui_bridge.cpp](../../engine/ui/rmlui_bridge.cpp#L1686) 与 [GameActivity.java.tmpl](../../templates/android/GameActivity.java.tmpl#L29) 明确限定 UI 所属主线程串行，无跨线程并发写入 IME 状态 | N/A | 依据：全部平台与核心 IME 契约均为 UI 主线程单线程模型；待独立复核人确认 |
| 08 性能 | 稳态 UI 布局与 500 格 `C15-COST` 帧成本基线未退化 | `CORE44-20261224-UI-WASM-01` 与 `CORE44-20261224-WIN32-IME-01`（`PASS C15-COST cells=500 frames_per_case=20`，`costs.json` 留存） | 通过 | 无真实 GPU 帧与移动端长稳采集 |
| 09 跨端 | Windows IMM32、Web（Node 宿主模拟 DOM + WASM32）、Android JNI C++ 宿主单测、Android Java / 真机、iOS 分列记录 | 已测 Windows x64（MSVC + 真实 `imm32.dll`）、Emscripten wasm32（Node）、Web 宿主模拟 DOM（Node）、Android JNI C++ 宿主单测；**未测** Android Java `InputConnection`（无 JDK 跳过）、Android/iOS 真机软键盘与真实桌面/移动浏览器系统 IME | 未测 | 缺口：安装 JDK 补跑 `test_connection_callbacks`，并在真机/真实浏览器上验证系统输入法；负责人：跨端真机验收人 |
| 10 正式集成 | `Runtime2DApp`（`runtime_app_input.cpp`）+ `UiWindowStack` + `UiSystem` + `windows::ImeSession` + Web `createWebTextInput` 正式入口 | `CORE44-20261224-PROBE-01` Suite B/C 经正式 `Runtime2DApp` + `windows_ime.hpp` + `imm32.dll` 端到端验证；`CORE44-20261224-WEB-HOST-01` 经正式模板 `runtime2d_host.js.tmpl` 验证；尚无正式外部游戏窗口与真系统输入法端到端验证 | 部分通过 | 正式游戏窗口内真系统输入法交互归后续 `CORE-50` 与端到端宿主实测 |
| 11 真实制品 | 冻结修订 `b5680c0`、锁定零补丁 RmlUi `58c75153`、全量构建命令、开关与 7 项产物 SHA-256 均已登记并实跑 | 上述 5 轮次全部基于 `b5680c0` 仓外编译运行，全部制品 SHA-256 见上表 | 通过 | 覆盖原生/WASM 测试制品与 Web 模板；Android APK / iOS IPA 未构建 |
| 12 可观测性 | 运行号关联全部原始日志、`verify_report.json`、`costs.json`、`UiImeState` 与结构化探针摘要 | 全部 5 轮次日志与制品留存于 `%TEMP%\nova-core-44\` | 通过 | 无 |
| 13 自动化回归 | 文档检查、脚本单测及全套回归退出码 `0` | Round 18：`tests/ui/verify.py` (18/18, 0)、`tests/harden_ui_layout/verify.py` (6/6 3,382, 0)、MSVC `ctest -C Release -R "^win32_"` (5/5, 0)、`nova_win32_ime_tests --private-context` (0)、MSVC `nova_ui_tests` (18/18, 0)、`nova_runtime_ui_components_tests` (0)、`nova_runtime_2d_tests` (0)、`nova_wave_integration_tests` (12,940, 0)、`probe_core44_46.exe` (157/157, 0)、`ime.cjs` (0)、`check.cjs` (0)、`test_game_ime.py` (1 OK / 1 skipped, 0)、`check_docs.py` (211 docs, 0) | **通过** | `test_game_ime.py::test_connection_callbacks` 因本机无 JDK 跳过（已诚实单列）；D-01..D-04 全部关闭 |
| 14 兼容 | ADR-0012 零 STL/RmlUi 公共头边界、零 ABI 破坏、RmlUi 零补丁锁及 Web 模板导出表检查 | Round 18：4/4 `engine/ui/*.hpp` 公共头无 RmlUi 路径独立编译通过、`probe_core44_46.cpp` `/W4 /WX /EHs-c- /GR-` 严格零 STL 通过、`git diff --check` 0 告警 | **通过** | 无 |
| 15 独立复核 | 由实现者以外的复核人核对差异、原始证据、D-01..D-04 修复复测、Android JDK 跳过边界与检查 07 N/A 依据 | 待 `@rev-r18-c` 独立复核 | 未测 | 负责人：`@rev-r18-c`；复测条件：审阅本报告、独立复跑验证命令并确认 D-01..D-04 闭环 |

### 独立复核结论（待填写）

- 复核人：待 `@rev-r18-c` 填写
- 日期：待填写
- 复核意见 / 分歧 / N/A 确认：待填写
