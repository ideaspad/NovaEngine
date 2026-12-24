# CORE-46 任务证据记录：焦点、键鼠/手柄/触控切换、模态关闭与失焦取消捕获及单次确认实测验证

按 [核心验收矩阵 CORE-46](../../docs/engineering/CORE_ACCEPTANCE.md#core-46)、[证据模板](../../docs/templates/EVIDENCE.md) 与 [研发交付与验收标准](../../docs/engineering/DEFINITION_OF_DONE.md) 归集基线 `b5680c0` 原始实测、**Round 18（基线 `6275853`，`r18-core44-46-inp` / `r18-w13-wstack`）** 修复证据与 **Round 19 Wave B（基线 `09c7af2`，`r19-core46-47-inp`）** 最终合流接线与全量回归证据。下文完整保留历史基线反例与三档 WASM32 证据，并记录 `GAP-46-01` 与 `GAP-46-02` 全部闭合后的最终验收结论。

> **结论摘要（Round 19 Wave B，基线 `09c7af2`）**：**Done（`GAP-46-01` 与 `GAP-46-02` 全部闭合，`CORE-46 -> Done`）**
> - **Round 19 Wave B 最终收口改动（允许写集：`ui_window_stack.{hpp,cpp}`、`runtime_app_input.cpp`、`c16_suites.hpp`、`CORE-46.md`、`CORE-47.md`）**：
>   1. **`UiWindowStack` 输入模态与屏障感知手柄导航（关闭 `GAP-46-01`）**：在 [ui_window_stack.hpp](../../engine/ui/window_stack/ui_window_stack.hpp) 与 [ui_window_stack.cpp](../../engine/ui/window_stack/ui_window_stack.cpp) 新增零 STL / 零 RmlUi 的 `SetInputModality(UiInputModality)`、`GetInputModalityState()`、`ProcessGamepadNavigation(UiGamepadNavAction, bool pressed, uint64_t sequence)` 以及与物理键鼠/触控码完全隔离的规范手柄导航码编码器 `EncodeGamepadNavKeyCode` / `TryDecodeGamepadNavKeyCode`（基址 `0x1000u`）：
>      - 切入 `Gamepad` 模态时自动取消未完成指针捕获（`CancelActivePointerCapture`）、抑制鼠标悬停伪态（`ProcessMouseLeave`）、并在全部活跃窗口根同步 `data-input-modality`（`"kbm"`/`"gamepad"`/`"touch"`），确保旧指针 `Up` 返回 `captureCanceled=true, triggeredClick=false` 零误触发；
>      - `ProcessGamepadNavigation` 严格遵循模态屏障（`cachedModalBarrierIndex`）与活跃聚焦窗口（兼容顶层被动覆盖层穿透），方向/循环焦点移动跳过 `disabled` 与 `pointer-events:none; focus:none` 控件；
>      - 手柄 `Confirm` 完整接入 `EvaluateConfirmGuardClick` 武装延迟守卫与单次 `autoCloseOnDecision` 自动关窗（含按住防重入与跨关窗不向底层泄焦确认），手柄 `Cancel` 组合态优先撤销 IME、非组合态经 `ProcessBackAction` 单层关闭并防重入；失焦、系统打断与清空栈自动复位按住态。
>   2. **`Runtime2DApp` 手柄导航与模态统一路由（[runtime_app_input.cpp](../../engine/runtime_2d/runtime_app_input.cpp)）**：全部 KBM / Touch 输入入口经 `UiWindowStack::SetInputModality` 统一同步模态；`FeedKeyWithModifiers` 识别 `TryDecodeGamepadNavKeyCode` 直连 `UiWindowStack::ProcessGamepadNavigation`（含自动关窗后外部纹理视图失效与 `Update(0.0)` 同步），不干扰 `0..255` 物理键盘及 `modalInputGroup` 既有契约。
>   3. **永久回归测试（[c16_suites.hpp](../../tests/ui_window_stack/c16_suites.hpp) `WSTACK-25`）与全量实测**：
>      - Emscripten WASM32 三档 `tests/ui_window_stack/verify.py`（`wasm`, `wasm_asan`, `wasm_ubsan` + `-H` 零 STL/RmlUi 公共头审计）：**退出码 0**，`suites=25/25 checks=6863 failures=0 allocs=13820/13820 leaks=0 overall_fp=697f2f21b3c74377 parity=100%`（`PASS WSTACK-25 modal_guard=1 wheel=1 hide_focus=1 kb_confirm_guard=1 replace_theme=1 gamepad_nav=1 leaks=0 fp=7a00a0a248a3d623`）。
>      - MSVC VS 17 2022 x64 Release：`nova_runtime_ui_components_tests.exe`（**PASS**, `0 leaks`）、`nova_runtime_2d_tests.exe`（**PASS**, `0 failures`）、`nova_wave_integration_tests.exe`（**PASS**, `checks=13035 failures=0 leaks=0`）。
>      - 仓外零 STL C++20 端到端探针 `probe_r19.exe`（经 `Runtime2DApp::FeedKeyWithModifiers(EncodeGamepadNavKeyCode(...))`、`FeedPointerButton`、`FeedTouch`、`PushRuntimeUiConfirmDialog` 实跑）：`PROBE_R19_CORE46_47 checks=161 failures=0 activeCount=0 activeBytes=0 invalidDealloc=0`。
>      - 文档门禁：`python -B scripts/check_docs.py` → 退出码 `0`。
> - **Round 18 Wave A 阶段实测（基线 `6275853`，完整保留）**：
>   1. **`UiSystem` 输入模态状态机与手柄 UI 导航（`GAP-46-01` 核心层，`f1e37c0`）**：在 [ui_system.hpp](../../engine/ui/ui_system.hpp) 与 [rmlui_bridge.cpp](../../engine/ui/rmlui_bridge.cpp) / [rmlui_bridge_private.h](../../engine/ui/rmlui_bridge_private.h) 落地 `UiInputModality` / `UiGamepadNavAction` / `SetInputModality` / `GetInputModalityState` / `ProcessGamepadNavigation`；在 [windows_host.cpp](../../shells/windows_dx12/windows_host.cpp) 落地动态 `XInputGetState` `Win32GamepadPoller`。
>   2. **`GAP-46-02` 键盘确认守卫（`c421795`）**：在 `ui_window_stack.cpp` `ProcessKeyEventWithModifiers` 补齐 `EvaluateConfirmGuardClick` 与 `autoCloseOnDecision`，由 `WSTACK-25`（`kb_confirm_guard=1`）三档 WASM32 永久回归固化。
> - **历史基线 `b5680c0` 实测（轮次 1–3，完整保留）**：`tests/ui_window_stack/verify.py` Release/ASan/UBSan 三档 `21/21`（`5,410` 检查、`0` 泄漏、总指纹 `ab6f4c9f5f73f880` 逐位一致）及 `probe_core46.cpp` `206/206` 原文见下。
> - **明确未测范围（诚实标注不外推）**：物理手柄硬件与 Android/iOS/移动端真机触屏仍归跨端真机验收。

---

## 任务与预登记

| 项目 | 填写一次，变更时保留旧版本 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) 领域 `16 WindowStack`（当前 `L3`，关联领域 `14 Input` `L3`、`15 UI` `L3`）；主责 `CORE-46` / `C16-01`（`TASK-009-08`）；关联 `DATA-04`、`FIX-05`、`REC-12`、`C14-01`、`C15-01`、`C22-03`；前置 `CORE-02`（[CORE-02.md](CORE-02.md)，Blocked）、`CORE-09`（[CORE-09.md](CORE-09.md)，Blocked）；需求 `PRD-003`（[PRD](../../docs/product/PRD.md)）；模块规格 [docs/ui.md](../../docs/ui.md) §3、§5.2；台账 [core-work.md](../../specs/core-work.md)、[009-industrial/work.md](../../specs/009-industrial/work.md)；基线修订 `b5680c0e1092a132e6ebf3dfdaf44946073f4f49`（`b5680c0`）；Claim owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`；前次记录 [tests/ui_window_stack/evidence.md](../../tests/ui_window_stack/evidence.md) |
| 验收范围 | 交付物：`reports/core/CORE-46.md`（纯验收实测与证据报告，零仓内源码修改）及仓外零 STL C++20 专项探针 `%TEMP%\nova-core-46\probe\probe_core46.cpp`。正式消费者：`UiWindowStack`（[ui_window_stack.hpp](../../engine/ui/window_stack/ui_window_stack.hpp) / [ui_window_stack.cpp](../../engine/ui/window_stack/ui_window_stack.cpp)）、`Runtime2DApp` 输入与窗口栈桥（[runtime_app_input.cpp](../../engine/runtime_2d/runtime_app_input.cpp)）、`UiSystem`（[ui_system.hpp](../../engine/ui/ui_system.hpp)）。目标等级：领域 16 核心工程复核（维持 `L3`，不自行晋级）。适用目标与构建档：Emscripten `3.1.41-git` wasm32（Release `-O2` / ASan `-O1` / UBSan `-O1`，Node `v26.13.0` + `NullDevice` + `Graphics2D`）。排除/未测范围：源码修复（受 `high20-lead: C14-1220-ui` 历史 `Review` 锁阻塞）、桌面/移动浏览器真实触屏、物理手柄硬件与 Android/iOS 真机实跑 |
| 预期 | 1. **键鼠、手柄、触控切换**：键鼠、手柄、触控三类输入切换至 UI 时，指针与按键归属不串扰、同数字指针 ID 跨设备不别名、焦点状态与交互提示一致切换。<br>2. **模态关闭与失焦取消捕获**：按下底层或模态按钮期间发生模态弹出、模态关闭（`Pop`/`Close`/`Back`/遮罩点击）或窗口失焦（`OnWindowFocusLost`），当前指针捕获立即取消，旧指针 `Up` 仅结束手势且返回 `captureCanceled=true, triggeredClick=false`，底层窗口与玩法均**零穿透**。<br>3. **焦点按规则归还**：顶层退出时按 `Saved → Default → FirstFocusable → WindowRoot` 归还焦点；原焦点节点销毁时安全回退至首可聚焦节点或窗口根；中层关闭仅修复恢复链不抢顶层焦点；被动覆盖层（`pointer-events:none; focus:none`）不窃取且透明传递归还焦点。<br>4. **下一次确认仅触发一次且零泄漏**：取消/失焦/重开后首个有效确认（指针或键盘）仅触发目标动作恰好 `1` 次；`PushConfirmDialog` 未武装期阻断确认，武装后首次确认单次触发并自动关窗，退出后 `HeapAllocator` `ActiveCount == 0`、`ActiveBytes == 0`、`InvalidDeallocationCount == 0`，`NullDevice` 活跃纹理/缓冲均为 `0` |
| 输入 | 冻结源码修订 `b5680c0e1092a132e6ebf3dfdaf44946073f4f49`（工作区 `0` 本地源码修改）；锁定无补丁 RmlUi 6.1 提交 `58c751531f4c1a1eb2dc56f409b8e8a323a0c9ad`（`git status` 干净）。全部构建、缓存与探针输出隔离于 `%TEMP%\nova-core-46\`：<br>- [tests/ui_window_stack/verify.py](../../tests/ui_window_stack/verify.py)（输出 `%TEMP%\nova-core-46\ws`）：`WSTACK-01..21`（商业 4 层栈 HUD→Inventory→ItemDetail→ConfirmDialog、焦点保存/恢复/销毁回退、模态防穿透、捕获取消、50 轮零泄漏长稳、5 态异步状态机、C14-01 单捕获/次键/拖出/裁剪、C13/C15/C16 三消费者受检事务、4 层 vs 32 层成本、统一上下文 HUD、动态数据模型、主题/虚拟列表/Toast/Tab/ConfirmGuard/富文本聊天）。<br>- `%TEMP%\nova-core-46\probe\probe_core46.cpp`（SHA-256 `235DEB25FC477DFDEBED223221B06A01588B10D10DCEFEDAE0669ACFB9EA35F8`）：确定性无随机种子 4 组综合场景（`P1`/`P2P3`/`P4`/`P5`，206 项检查 + 2 项键盘确认守卫实测反例） |

---

## 阻塞声明（Legacy Claim Blocker）

开始前执行 `python -B scripts/agent_claims.py list --legacy` 与 `python -B scripts/agent_claims.py check --path ...` 核实，以下与 CORE-46 源码修复直接相关的文件仍处于 2026-12-21 `high20-lead` 的 `Review` 遗留认领中：

- `high20-lead` / `C14-1220-ui`（`Review`）：
  - `engine/ui/window_stack/ui_window_stack.hpp`
  - `engine/ui/window_stack/ui_window_stack.cpp`
  - `engine/runtime_2d/runtime_app_input.cpp`
- 关联测试目录 `tests/ui_window_stack/` 按本轮任务约束同样保持只读。

依据 `AGENTS.md` 与任务派工，本轮**未修改上述任何文件**，全部构建与专项探针均隔离在 `%TEMP%\nova-core-46\` 内完成。

---

## 运行与复测

### 轮次 1 — `tests/ui_window_stack/verify.py` Emscripten WASM32 三档全量回归（Release / ASan / UBSan）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE46-20261224-WSTACK-WASM3-01`；执行者：`core-46`（`7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；主机：Windows 10 专业版 `10.0.19045` x64，Intel Core i9-13900K |
| 构建 | 基线 `b5680c0e1092a132e6ebf3dfdaf44946073f4f49`（`0` 源码补丁）；`C:\nv41sdk\env.ps1`（Emscripten `3.1.41-git` `71634e036d20209a5d81c2b2171e145b44de1e12`）、Node `v26.13.0`、Python `3.14.6`、锁定无补丁 RmlUi `58c751531f4c1a1eb2dc56f409b8e8a323a0c9ad`（`RMLUI_FONT_ENGINE=none`, `SVG=OFF`, `LOTTIE=OFF`, `THIRDPARTY_CONTAINERS=OFF`, `BUILD_SHARED_LIBS=OFF`）；目录 `%TEMP%\nova-core-46\ws`；自有目标开关 `-std=c++20 -O2/-O1 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off`，默认 `65,536 B` 栈（Release & UBSan 开启 `-sSTACK_OVERFLOW_CHECK=2`）。<br>制品清单与 SHA-256：<br>- `wasm`: `nova_ui_window_stack_tests.js` (`73,580 B`, `329CB68569DEA8C10495A21ED3EDA9C2E0D831A77DB086B9E9B53B351CD2D0AA`), `.wasm` (`2,679,849 B`, `1640D4332C7326A0B0EEF2EB1F77B286ABABFBEDB94783BC2B1BC392687A217D`), `.map` (`15,621,695 B`), `librmlui.a` (`61,757` 符号行, `0` 禁用项)<br>- `wasm_asan`: `.js` (`116,210 B`, `0FD2769720644782F7DDE8220ED972C4ABED3017612702507B342A7AB246BCFA`), `.wasm` (`70,893,071 B`, `42A1CB2BAAC440873DFD3243FA2EF47E7A5336CD5D4A3D1BB165C2ED1994A432`), `.map` (`17,580,437 B`), `librmlui.a` (`80,000` 符号行, `0` 禁用项)<br>- `wasm_ubsan`: `.js` (`167,932 B`, `2AC6AC98B551F59BAC1BFEF1AE0132D847ECEB57F8BB600E16F890E0D085F2A4`), `.wasm` (`63,609,958 B`, `82B61E1FA7E74117824975E012389D79968957DBAFFAB32CA9F1DEE60187BEB6`), `.map` (`32,814,517 B`), `librmlui.a` (`267,268` 符号行, `0` 禁用项) |
| 环境 | Windows 10 `10.0.19045` x64，Node `v26.13.0`（wasm32 无头运行时 + `NullDevice` + `Graphics2D`）；本地离线执行；独立 `EM_CACHE`；无真实 GPU / 无触屏 / 无物理手柄 |
| 执行 | 命令：`. C:\nv41sdk\env.ps1; $outDir = Join-Path $env:TEMP 'nova-core-46\ws'; python -B tests/ui_window_stack/verify.py --output $outDir` → **退出码 0**（总耗时 `11m 43s`）：<br>- 公共头 `ui_window_stack.hpp` 与测试驱动 `test_ui_window_stack.cpp` 无 RmlUi 包含路径独立 `-H` 编译通过，0 禁用 RmlUi/STL 泄漏；<br>- 3 档输出全部零 ASan/LSan/UBSan 报错，**`21/21` 套件（`WSTACK-01..21`）、`5,410` 检查、`0` 失败、`12,577/12,577` 堆分配、`0` 泄漏、总指纹 `ab6f4c9f5f73f880` 100% 逐位一致**（`crossTargetParity=True`）；<br>- 关键套件实测行（三档一致）：<br>  - `WSTACK-02`: `saved_restore=1 destroyed_fallback_node=1 destroyed_fallback_root=1 fp=afd0095a3cca1619`<br>  - `WSTACK-03`: `modal_penetration=0 key_penetration=0 back_penetration=0 capture_cancel=1 fp=5e1d13043909b0c6`<br>  - `WSTACK-05`: `rounds=50 live_docs=0 active_geo=0 geo_compiled=1485 geo_released=1485 rhi_bufs_mid=1 rhi_bufs_shutdown=0 heap_drift=0 heap_leaks=0 fp=5fbc7d4999c24c79`<br>  - `WSTACK-07`: `dom_snapshot_per_window=1 backdrop_dismiss_no_penetration=1 fp=d132bf028e5029e2`<br>  - `WSTACK-10`: `state_machine=5 async_reopen=1 stale_reject=1 cap_guard=1 fp=a71ca7b3d18ffe62`<br>  - `WSTACK-11`: `bg_modal=1 sec_btn=1 ptr2_block=1 drag_revoke=1 clip_right=1 fp=25c243ed62df6e01`<br>  - `WSTACK-13`（Release 实测）：`shallow_push_us=8377.50 shallow_route_us=43.83 shallow_close_us=1356.10 full_push_us=85453.60 full_route_us=37.64 full_close_us=18232.90 warmup_bytes=4024 drained_bytes=4024 stack_bytes=65536`（`steady_rebuilds=0 steady_scans=0 steady_allocs=0 drain_baseline=1`）<br>  - `WSTACK-20`: `toast_policy=1 tab_focus_restore=1 confirm_routing_guard=1 fp=b15df6886ac65525` |
| 原始材料 | `%TEMP%\nova-core-46\ws\{verify_report.json,wasm_run.log,wasm_asan_run.log,wasm_ubsan_run.log,wasm_closure_public_header.log,wasm_closure_test_driver.log,wasm_rmlui_nm.log}` |

### 轮次 2 — 仓外零 STL C++20 专项探针 `probe_core46.cpp`（206 项检查 + 键盘确认守卫实测反例）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE46-20261224-PROBE-WASM-01`；执行者：`core-46` |
| 构建 | 基线 `b5680c0`；Emscripten `3.1.41-git`（`-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off -H`），严格零 STL / 零 RmlUi（`FORBIDDEN_HEADER_MATCHES=0`），链接轮次 1 已编 `libnova_ui.a`、`libnova_localization.a`、`libnova_renderer_2d.a`、`libnova_render_core.a`、`libnova_camera_2d.a`、`libnova_rhi.a`、`libnova_kernel.a`、`libnova_jobs.a`、`libnova_platform_core.a`、`librmlui.a`、`libnova_foundation.a`。<br>制品 SHA-256：<br>- `probe_core46.cpp` (`33,048 B`): `235DEB25FC477DFDEBED223221B06A01588B10D10DCEFEDAE0669ACFB9EA35F8`<br>- `probe_core46.js` (`73,455 B`): `38AF084242C60A9079E666A9F232BE5A26484B71E5629C5D5574948961DA3214`<br>- `probe_core46.wasm` (`2,025,451 B`): `14AE790FCCF021A6DC6AEEF620B45A8C0251569A9B578DD37C26287A127B3150` |
| 环境 | Windows 10 x64 + Node `v26.13.0`（wasm32，`-sSTACK_OVERFLOW_CHECK=2`，`NullDevice` + `Graphics2D`）；本地离线执行 |
| 执行 | 编译、链接并运行 `node %TEMP%\nova-core-46\probe\probe_core46.js` → **退出码 0**（`checks=206 failures=0 observed_gaps=2`）：<br>- `CASE_P1 ok=1 kbm_touch_switch=1 non_alias=1 leaks=0`<br>- `CASE_P2P3 ok=1 modal_close_cancel=1 focus_lost_cancel=1 stale_penetration=0 next_confirm_once=1 leaks=0`<br>- `CASE_P4 ok=1 saved=1 middle_close=1 fallback_node=1 fallback_root=1 passive_skip=1 leaks=0`<br>- `OBSERVED_GAP [P5b-UNARMED-KB-ENTER] unarmed_enter_actions=1 blockedConfirmAttempts=0 alive=1`<br>- `OBSERVED_GAP [P5b-ARMED-KB-ENTER-NO-AUTOCLOSE] enter1_actions=1 alive1=1 outcome1=0 enter2_actions=1`<br>- `CASE_P5 ok=1 ptr_guard_once=1 kb_unarmed_actions=1 kb_enter1=1 kb_enter2=1 kb_alive1=1 leaks=0`<br>- `PROBE_CORE46_SUMMARY checks=206 failures=0 observed_gaps=2` |
| 原始材料 | `%TEMP%\nova-core-46\probe\{probe_core46.cpp,probe_headers.log,probe_core46.log}` |

### 轮次 3 — 公共文档与脚本自动化门禁

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE46-20261224-DOCS-01`；执行者：`core-46` |
| 执行 | 1. `python -B -m unittest discover -s scripts -p "test_*.py"` → **退出码 0**（`Ran 122 tests in 108.983s`, `OK`）。<br>2. `python -B scripts/check_docs.py` → **退出码 0**（`OK 211 documents, 7 PRDs, 32 ADRs, 7 specs, 45 requirements, 45 scenarios, 45 tasks, 12 experiments, 461 execution units`） |

### 轮次 4（Round 18 修复复测）— `UiSystem` 模态/手柄导航 + `Runtime2DApp` 模态同步 + Win32 XInput 轮询全量回归

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-25`；运行号：`CORE46-R18-20261225-01`；执行者：`r18-core44-46-inp`（`7ec40b9c-a2ca-406b-9d93-fde2418fe34c`） |
| 构建 | 基线 `6275853` + Round 18 改动（`engine/ui/ui_system.hpp`、`engine/ui/rmlui_bridge.{cpp,_private.h}`、`engine/runtime_2d/runtime_app_input.cpp`、`shells/windows_dx12/windows_host.cpp`）；MSVC VS 17 2022 x64 Release + Emscripten WASM32（`C:\nv41sdk\env.ps1`）+ 锁定零补丁 RmlUi `58c75153`；临时目录 `D:\nova-tmp\r18-core44-46-inp`（验证后清理） |
| 执行 | 1. **仓外零 STL C++20 回归探针 `probe_core44_46.cpp`**：`CORE46_PROBE modality_and_gamepad_nav=OK`（`KeyboardMouse -> Gamepad` 自动抑制 hover 与切焦、`Confirm` 单次防重入、`Right`/`Down`/`Up` 方向导航跳过 `disabled`/`pointer-events:none; focus:none`、组合态 `Cancel` 撤消 IME、手柄切焦中断 IME、`Gamepad -> Touch -> KeyboardMouse` 切换计数准确、退出 `HeapAllocator` `ActiveCount=0`/`ActiveBytes=0`/`InvalidDeallocationCount=0`；全探针 `checks=157 failures=0 ok=1`）。<br>2. **MSVC VS 17 2022 x64 Release**：`ctest -C Release -R "^win32_"` **5/5 PASS**（含 `win32_display_haptics`、`win32_ime`、`win32_startup`、`win32_manifest_wiring_wave4`、`win32_glyph`）、`nova_runtime_ui_components_tests` **PASS**（0 leaks）、`nova_runtime_2d_tests` **PASS**（0 failures）、`nova_wave_integration_tests` **PASS**（`checks=12940 failures=0 leaks=0`）、`nova_ui_tests` **18/18 PASS**。<br>3. **Emscripten WASM32**：`tests/ui/verify.py`（`18/18` PASS + 4/4 公共头零 STL/RmlUi 纯度通过）、`tests/harden_ui_layout/verify.py`（`6/6` `3,382` 检查 `0` 泄漏 `100%` 复现一致）。<br>4. **文档门禁**：`python -B scripts/check_docs.py` → 退出码 `0`（`211 documents`） |

### 轮次 5（Round 19 Wave B 最终闭合复测）— `UiWindowStack` 手柄导航/模态包装 + `Runtime2DApp` 统一路由 + `WSTACK-25` 三档 WASM32 回归

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-25`；运行号：`CORE46-R19-20261225-05`；执行者：`r19-core46-47-inp`（`7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；关联前次：`CORE46-R18-20261225-01` |
| 构建 | 基线 `09c7af2` + Round 19 Wave B 改动（[ui_window_stack.hpp](../../engine/ui/window_stack/ui_window_stack.hpp)、[ui_window_stack.cpp](../../engine/ui/window_stack/ui_window_stack.cpp)、[runtime_app_input.cpp](../../engine/runtime_2d/runtime_app_input.cpp)、[c16_suites.hpp](../../tests/ui_window_stack/c16_suites.hpp)、`reports/core/CORE-46.md`、`reports/core/CORE-47.md`）；Emscripten `3.1.41-git` WASM32（`C:\nv41sdk\env.ps1`）+ MSVC `19.44.35229.0`（VS 17 2022 x64 Release）+ 锁定零补丁 RmlUi `58c75153`；全部临时构建隔离于 `D:\nova-tmp\r19-core46-47-inp`（测后完整删除）。<br>制品 SHA-256：<br>- `nova_runtime_ui_components_tests.exe`：`A3DF5E3D104DA15FBA3D476D4C2717704D59DB5E85F3B2715680E6E1EAC9B700`<br>- `nova_runtime_2d_tests.exe`：`76DC7CD15A19DD1BC5B2D12939097FD80817F1217452FD82A9F490A4616046FB`<br>- `nova_wave_integration_tests.exe`：`C2AAD41C3D461C365FA118E81F082319AEDC9797AE59FEF738BE0C4F32CEE482`<br>- 仓外端到端探针 `probe_r19.exe`：`96B426FBE5EBE69A1880126D5EFBDB1683D338A992ED72B762190FDB2FC4C0F8` |
| 执行 | 1. **Emscripten WASM32 三档全量回归**：`. C:\nv41sdk\env.ps1; python -B tests/ui_window_stack/verify.py --output D:\nova-tmp\r19-core46-47-inp\ws --rmlui-dir C:/AA/.temp/NovaEngine/deps/rmlui-58c75153` → **退出码 0**：<br>   - 公共头 `ui_window_stack.hpp` 与测试驱动 `test_ui_window_stack.cpp` 独立 `-H` 闭包检查零 STL / 零 RmlUi 泄漏，锁定 RmlUi `librmlui.a` 零 FreeType/SVG/Lottie；<br>   - `PASS WSTACK-25 modal_guard=1 wheel=1 hide_focus=1 kb_confirm_guard=1 replace_theme=1 gamepad_nav=1 leaks=0 fp=7a00a0a248a3d623`；<br>   - `ALL CHECKS PASSED: targets=3(wasm,wasm_asan,wasm_ubsan) suites=25/25 checks=6863 failures=0 allocs=13820/13820 leaks=0 overall_fp=697f2f21b3c74377 parity=100%`（默认 `65,536 B` WASM 栈，三档零 ASan/LSan/UBSan 告警）。<br>2. **MSVC VS 17 2022 x64 Release 回归**：<br>   - `nova_runtime_ui_components_tests.exe` → **退出码 0**（`PASS runtime_ui_components ... 0 leaks`）；<br>   - `nova_runtime_2d_tests.exe` → **退出码 0**（`PASS: engine/runtime_2d test suite (0 failures)`）；<br>   - `nova_wave_integration_tests.exe` → **退出码 0**（`NOVA_WAVE8_INTEGRATION_TESTS PASS checks=13035 failures=0 leaks=0`）。<br>3. **仓外零 STL C++20 `Runtime2DApp` 端到端探针 `probe_r19.exe`**：实测 `Runtime2DApp::FeedKeyWithModifiers(EncodeGamepadNavKeyCode(...))` / `FeedPointerButton` / `FeedTouch` / `PushRuntimeUiConfirmDialog` 全路径（含 KBM→Gamepad 捕获取消、旧指针 `Up` 零误触、Touch↔Gamepad 模态切换、跳过禁用/被动控件、ConfirmGuard 未武装拦截与武装后单次确认自动关窗恢复焦点、Cancel 单层关闭）：`PROBE_R19_CORE46_47 checks=161 failures=0 activeCount=0 activeBytes=0 invalidDealloc=0`。<br>4. **文档门禁**：`python -B scripts/check_docs.py` → **退出码 0**（`211 documents`）。 |

---

## 核心验收项实测明细（Round 19 闭合状态）

| 验收维度 | 测试入口与代码路径 | 实测观测 | 判定 |
| --- | --- | --- | :---: |
| 1. 键鼠、手柄、触控切换 | `WSTACK-25`（`gamepad_nav=1`）+ `probe_r19.exe` + `probe_core46` `P1` + `WSTACK-10/11` + `ui_window_stack.{hpp,cpp}` / `runtime_app_input.cpp` | **KBM ↔ Gamepad ↔ Touch 全路径通过（`GAP-46-01` 已关闭）**：鼠标 `{1,1,1}` 与触控 `{1,2,1}` 同号跨设备不别名；`UiWindowStack::SetInputModality` / `GetInputModalityState` / `ProcessGamepadNavigation` 与 `Runtime2DApp::FeedKeyWithModifiers(EncodeGamepadNavKeyCode(...))` 贯通；切入 `Gamepad` 自动取消活跃指针捕获并抑制悬停，旧指针 `Up` 返回 `captureCanceled=1, triggeredClick=0`；方向/循环导航跳过 `disabled` 与 `pointer-events:none; focus:none`，切回 `Touch` / `KeyboardMouse` 模态计数与 `data-input-modality` 一致更新 | **通过** |
| 2. 模态关闭与失焦取消捕获，旧指针零穿透 | `probe_core46` `P2`/`P3` + `WSTACK-03/07/10/11/25` | 触控/鼠标按住期间模态弹出、模态关闭、遮罩关窗、切入手柄模态、`OnWindowFocusLost`、`OnSystemInterruptionBegin` 均立即取消捕获，旧 `Up` 返回 `captureCanceled=1, triggeredClick=0`、`0` 穿透（`modal_penetration=0 key_penetration=0 back_penetration=0`）；次键不破主键捕获、第二指针禁接管、拖出移回永久撤单击、绝对定位越过裁剪右边界无像素无命中 | **通过** |
| 3. 焦点按规则归还 | `probe_core46` `P4` + `WSTACK-02/10/16/20/25` | 严格按 `Saved → Default → FirstFocusable → WindowRoot` 归还；中层关闭修复恢复链且不窃取顶层焦点；销毁或隐藏（`SetWindowElementVisible(..., false)`）获焦节点均自动回退至有效可命中控件或窗口根；被动覆盖层不窃焦且透明传递归还焦点；标签页组按页签保存/恢复焦点并跳过禁用页签 | **通过** |
| 4. 下一次确认仅触发一次（0 泄漏） | `WSTACK-25`（`kb_confirm_guard=1 gamepad_nav=1`）+ `probe_r19.exe` + `WSTACK-05/10/11/15/20` | **指针、键盘与手柄确认守卫全路径通过（`GAP-46-02` & `GAP-46-01` 均关闭）**：`PushConfirmDialog` 未武装期阻断指针点击、键盘 `Enter`/`Space` 与手柄 `Confirm`（`blockedConfirmAttempts` 准确递增、0 动作、弹窗存活）；武装后首次确认单次触发 `confirm_ok(104)` 并自动关窗、置 `outcome=Confirmed`、归还焦点；按住重入与跨关窗持键均被防抖阻断，零二次误触发。<br>**零泄漏**：`WSTACK-01..25` 三档 `13,820/13,820` 分配 `leaks=0`，`probe_r19.exe` `activeCount=0, activeBytes=0, invalidDealloc=0, liveResources=0` | **通过** |

---

## 本轮发现的工程缺口与 Wave 13 分支独立备注

### 1. 基线 `b5680c0` 发现的 2 项真实缺口（Round 18–19 已全部闭合）

1. **`GAP-46-01`（P1 · 已于 Round 18 `f1e37c0` + Round 19 Wave B 闭合 · 手柄↔键鼠/触控 UI 切换与手柄 UI 导航）**
   - **原始根因（`b5680c0`）**：`UiSystem`、`UiWindowStack` 与 `Runtime2DApp` 缺乏输入模态状态机与手柄 UI 导航路由。
   - **闭合实现与复测**：Round 18 (`f1e37c0`) 在 `UiSystem` 落地 `UiInputModality`/`UiGamepadNavAction`/`SetInputModality`/`GetInputModalityState`/`ProcessGamepadNavigation` 与 Win32 动态 `XInputGetState` `Win32GamepadPoller`；Round 19 Wave B 在 [ui_window_stack.hpp](../../engine/ui/window_stack/ui_window_stack.hpp) / [ui_window_stack.cpp](../../engine/ui/window_stack/ui_window_stack.cpp) 落地屏障感知 `SetInputModality` / `GetInputModalityState` / `ProcessGamepadNavigation` 及规范导航码 `EncodeGamepadNavKeyCode`/`TryDecodeGamepadNavKeyCode`，并在 [runtime_app_input.cpp](../../engine/runtime_2d/runtime_app_input.cpp) 全入口接通模态同步与手柄导航路由；经 `WSTACK-25` 三档 WASM32（`6,863/6,863` 检查 `0` 泄漏 `100%` 一致）及 `probe_r19.exe`（`161/161` 检查 `0` 泄漏）实测闭合。
2. **`GAP-46-02`（P1 · 已于 Round 18 `c421795` + Round 19 Wave B 闭合 · 键盘与手柄确认绕过 `PushConfirmDialog` 武装守卫与自动关窗）**
   - **原始根因（`b5680c0`）**：`ProcessKeyEventWithModifiers` 未执行 `EvaluateConfirmGuardClick` 与 `autoCloseOnDecision`，`probe_core46.cpp` 复现未武装误触发及武装后二次触发。
   - **闭合实现与复测**：Round 18 (`c421795`) 在 `ProcessKeyEventWithModifiers` 补齐键盘 `Enter`/`NumpadEnter`/`Space` 武装守卫与单次自动关窗；Round 19 Wave B 在 `ProcessGamepadNavigation(Confirm)` 同步补齐手柄武装守卫、按住防重入与跨关窗防泄确认；`WSTACK-25`（`kb_confirm_guard=1 gamepad_nav=1`）三档 WASM32 与 `probe_r19.exe` 实测全部通过。

### 2. Wave 13 跨场景与系统打断策略（已于 `c421795` 合入主线）

- 原暂存分支 `wave13/wstack-scene-policy`（`ddcbcab`）已于 Round 18 `c421795` 正式合入 `09c7af2` 主线，`WSTACK-22..24` 与 `WSTACK-25` 均已纳入 `tests/ui_window_stack/verify.py` 三档 WASM32 长期自动化回归。

---

## 分项判定与独立复核（15 项检查）

按 [十五项验收检查](../../docs/engineering/DEFINITION_OF_DONE.md) 逐项记录：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | :---: | --- |
| **01 功能** | `CORE-46` / `C16-01` / `PRD-003`：KBM/手柄/触控切换、模态关闭与失焦取消捕获、旧指针零穿透、焦点归还与单次确认 | `CORE46-R19-20261225-05`：`verify.py` 三档 `25/25` `6,863` 检查 PASS（含 `WSTACK-25` `kb_confirm_guard=1 gamepad_nav=1`）+ `probe_r19.exe` `161/161` PASS + MSVC 3 套件全通 | **通过** | `GAP-46-01` 与 `GAP-46-02` 已全部关闭 |
| **02 边界** | 32 层满栈、16 排队重开上限、同号跨设备指针防别名、次键/第二指针隔离、绝对定位裁剪右边界、手柄导航码与物理键隔离、公共头零 STL/RmlUi 纯度 | `CORE46-R19-20261225-05`（`WSTACK-10/11/25`、`-H` 闭包审计、零 FreeType/SVG/Lottie 通过） | **通过** | 无 |
| **03 错误** | 重复/空 ID、坏 RCSS、缺失文档、4 元组迟到回调 `StaleLease`、销毁上下文 `InvalidHandle`、模态下层窃焦 `InvalidState`、非法模态/手柄枚举 `InvalidArgument` | `CORE46-R19-20261225-05`（`WSTACK-01/02/06/10/17/18/20/25` 全通） | **通过** | 无 |
| **04 恢复** | 模态弹出/关闭、失焦、打断、切入手柄模态、拖出、同深度重开、旋转、换世界后取消旧捕获，下一次有效指针/键盘/手柄确认仅触发 1 次 | `CORE46-R19-20261225-05`（`WSTACK-03/04/10/11/12/20/23/24/25` + `probe_r19.exe` `161/161` 全通，指针/键盘/手柄 ConfirmGuard 均单次自动关窗恢复焦点） | **通过** | 无 |
| **05 生命周期** | 5 态窗口机、50 轮 4 层开关/热切、25 轮跨场景+嵌套打断长稳、上下文销毁零 UAF、退出归零 | `CORE46-R19-20261225-05`（`WSTACK-05/22/23/24/25` 三档 ASan 零 UAF 零泄漏） | **通过** | 无 |
| **06 内存** | Release/ASan/UBSan 零堆泄漏、零非法释放、50 轮稳态零漂移、空栈 `< 8 KiB`、默认 64 KiB WASM 栈 | `CORE46-R19-20261225-05`（三档 `13,820/13,820` `leaks=0`、`empty_bytes=4368`、`stack_bytes=65536`、`probe_r19.exe` `activeCount=0 activeBytes=0 invalidDealloc=0`） | **通过** | 无 |
| **07 并发** | `UiWindowStack` 契约限定 UI 主线程单线程拥有并修改文档与焦点（[docs/ui.md](../../docs/ui.md) §5.2） | `docs/ui.md` §5.2 明确“异步结果只向 UI 线程交付自有数据，文档与焦点只由 UI 线程修改”；无多线程并发写路径 | **N/A** | 依据：模块契约限定 UI 所属线程串行所有权；待 `@rev-r19-c` 复核确认 |
| **08 性能** | 浅栈（4 层）vs 满栈（32 层）路由/开关/焦点恢复耗时，稳态 200 帧零文档重建/零全树扫描/零堆分配 | `CORE46-R19-20261225-05`（Release `WSTACK-13`：`shallow_route_us=38.87`, `full_route_us=29.12`，`steady_rebuilds=0 steady_scans=0 steady_allocs=0`, `warmup_bytes=4368 -> drained_bytes=4368`） | **通过** | 仅 WASM Node 无头微基准；真实 GPU 宿主与移动真机帧耗时未测 |
| **09 跨端** | Windows x64 MSVC + Emscripten WASM32 三档对照；Android/iOS/物理手柄真机跨端覆盖 | 已实测 MSVC VS 17 2022 x64 Release（3 套件 + `probe_r19.exe` 全通）与 Emscripten wasm32 三档（Release/ASan/UBSan `25/25`, `6,863` 检查 100% 逐位一致 `697f2f21b3c74377`）；未测物理手柄硬件与 Android/iOS 真机触屏 | **部分通过** | 缺口：物理手柄硬件与移动端真机实跑（归跨端真机验收，不外推） |
| **10 正式集成** | `Runtime2DApp`（[runtime_app_input.cpp](../../engine/runtime_2d/runtime_app_input.cpp)）与 Win32 宿主输入贯通 `UiWindowStack` | `CORE46-R19-20261225-05`：`Runtime2DApp` 已全量接通 KBM/鼠标/滚轮/触控/手柄导航/模态切换/Back/FocusLost/ModalBarrier/ConfirmGuard，`nova_runtime_2d_tests`、`nova_runtime_ui_components_tests`、`nova_wave_integration_tests` 与 `probe_r19.exe` 全通 | **通过** | 无 |
| **11 真实制品** | 冻结基线 `09c7af2`、锁定 RmlUi `58c75153`、编译开关与全部制品 SHA-256 实跑留档 | 轮次 1–5 均仓外实编实跑留档，MSVC 4 份与历史 WASM 制品 SHA-256 均已登记 | **通过** | 覆盖开发/测试原生与 WASM 制品；正式游戏多端导出包另验 |
| **12 可观测性** | 运行号关联结构化日志、`verify_report.json`、`UiWindowStackStats` 与 `UiInputModalityState` 指标 | `CORE46-R19-20261225-05` 完整日志、三档一致指纹 `697f2f21b3c74377` 与探针统计留存 | **通过** | 无 |
| **13 自动化回归** | `tests/ui_window_stack/verify.py`、MSVC 3 套件、`scripts/check_docs.py` 退出码 `0` | `verify.py` 三档 `25/25` `6,863` 检查 `0` 泄漏（exit `0`）；MSVC `nova_runtime_ui_components_tests` / `nova_runtime_2d_tests` / `nova_wave_integration_tests`（`13,035` 检查 `0` 泄漏）（exit `0`）；`check_docs.py`（exit `0`） | **通过** | `GAP-46-01` & `GAP-46-02` 已全部固化于 `tests/ui_window_stack/c16_suites.hpp` `WSTACK-25` |
| **14 兼容** | ADR-0012 零 STL/RmlUi 公共头纯度、零 ABI 破坏、`/W4 /WX` 与 `-Wall -Wextra -Werror` | `verify.py` `-H` 闭包检查零 STL/RmlUi 泄漏；新增接口严格增量兼容现有 ABI，MSVC 与 WASM32 三档 0 警告编译通过 | **通过** | 无 |
| **15 独立复核** | 由实现者以外的复核人核对 Round 19 Wave B 差异、三档 WASM32 与 MSVC 回归结果及检查 07 N/A 依据 | 待 `@rev-r19-c` 独立复核 | **未测** | 负责人：`@rev-r19-c`；复测条件：审阅本报告、复跑 `verify.py` / MSVC 套件与 `check_docs.py` |

### 独立复核结论（待填写）

- 复核人：待 `@rev-r19-c` 填写
- 日期：待填写
- 复现命令或运行号：待填写
- 复核意见 / 分歧 / N/A 确认：待填写
