# CORE-46 任务证据记录：焦点、键鼠/手柄/触控切换、模态关闭与失焦取消捕获及单次确认实测验证

按 [核心验收矩阵 CORE-46](../../docs/engineering/CORE_ACCEPTANCE.md#core-46)、[证据模板](../../docs/templates/EVIDENCE.md) 与 [研发交付与验收标准](../../docs/engineering/DEFINITION_OF_DONE.md) 归集基线 `b5680c0` 原始实测与 **Round 18（基线 `6275853`，`r18-core44-46-inp`）** 修复与回归验证证据。下文完整保留 `b5680c0` 原始反例与三档 WASM32 证据，并追加 Round 18 在允许写集（`engine/ui/ui_system.hpp`、`engine/ui/rmlui_bridge.{cpp,_private.h}`、`engine/runtime_2d/runtime_app_input.cpp`、`shells/windows_dx12/windows_host.cpp`）中落地的输入模态切换、手柄 UI 导航与 Windows XInput 轮询实测结果，以及与同轮并行成员 `r18-w13-wstack`（`ui_window_stack.{hpp,cpp}`）和 Wave B（`runtime_app.hpp`）的明确协同边界。

> **结论摘要（Round 18，基线 `6275853`）**：**Wave A 所属写集修复 PASS（待与 `r18-w13-wstack` 的 `GAP-46-02` 及 Wave B `runtime_app.hpp` 手柄公开声明合流复测后收口为 Done）**
> - **Round 18 本任务允许写集已落地并实测通过（0 失败 / 0 泄漏）**：
>   1. **`UiSystem` 输入模态状态机与手柄 UI 导航（`GAP-46-01` 核心层）**：在 [ui_system.hpp](../../engine/ui/ui_system.hpp)（严格零 STL / 零 RmlUi、零 ABI 破坏）与 [rmlui_bridge.cpp](../../engine/ui/rmlui_bridge.cpp) / [rmlui_bridge_private.h](../../engine/ui/rmlui_bridge_private.h) 新增 `UiInputModality`（`KeyboardMouse` / `Gamepad` / `Touch`）、`UiGamepadNavAction`（`Up`/`Down`/`Left`/`Right`/`FocusNext`/`FocusPrev`/`Confirm`/`Cancel`）、`UiInputModalityState`、`SetInputModality`、`GetInputModalityState` 与 `ProcessGamepadNavigation`：
>      - 切换至 `Gamepad` 时自动触发 `ProcessMouseLeave()` 抑制悬停伪态，并在活跃文档根节点同步 `data-input-modality`（`"kbm"`/`"gamepad"`/`"touch"`）；
>      - 方向与循环焦距遍历自动跳过 `disabled`、`focus: none` 与 `pointer-events: none` 被动控件，切焦时自动中断活跃 IME 组合；
>      - `Confirm` / `Cancel` 具备按住防重入单次触发门控，组合态 `Cancel` 优先撤销 IME 预编辑不破坏已提交文本。
>   2. **`Runtime2DApp` 输入模态同步**：在 [runtime_app_input.cpp](../../engine/runtime_2d/runtime_app_input.cpp) 的 `FeedKeyWithModifiers` / `FeedWheel` / `FeedPointerMove` / `FeedPointerButton` / `ClickPointer` 同步 `KeyboardMouse`、`FeedTouch` 同步 `Touch`。
>   3. **Windows DX12 宿主 XInput 手柄轮询**：在 [windows_host.cpp](../../shells/windows_dx12/windows_host.cpp) 新增零静态库依赖的动态 `XInputGetState` `Win32GamepadPoller`（滞回死区 `12000`/`7849`、D-Pad/左摇杆/A 确认/B `ProcessBackAction`/LB·RB 切焦、连接变化同步 `Runtime2DApp::SyncGamepadConnection` 与 `WindowsDisplayHapticsBridge`、失焦/隐藏/断连/退出自动释放按住键并卸载 DLL 零泄漏）。
>   4. **Round 18 实测回归**：仓外零 STL C++20 探针 `probe_core44_46.cpp`（`CORE46_PROBE modality_and_gamepad_nav=OK`，总计 `157/157` 检查 `0` 失败 `0` 堆泄漏）、Emscripten WASM32 `tests/ui/verify.py`（`18/18` PASS）、`tests/harden_ui_layout/verify.py`（`6/6` `3,382` 检查 `0` 泄漏 `100%` 复现一致）、MSVC VS 17 2022 Release `nova_runtime_ui_components_tests` / `nova_runtime_2d_tests` / `nova_wave_integration_tests`（`12,940` 检查 `0` 泄漏）/ Win32 `ctest -C Release -R "^win32_"`（`5/5` PASS）与 `scripts/check_docs.py`（`211` 文档）全通过。
> - **明确协同与 Wave B 接线边界（按协调人 `#947` 严格遵守允许文件隔离）**：
>   1. **`GAP-46-02`（`engine/ui/window_stack/ui_window_stack.cpp:5289-5375` `ProcessKeyEventWithModifiers` 键盘确认守卫与自动关窗）**：文件归属同轮并行任务 `r18-w13-wstack`，已由 `#947` 指派其在 `ui_window_stack.{hpp,cpp}` 直接补齐 `EvaluateConfirmGuardClick` 与 `autoCloseOnDecision`，合流后与本提交共同关闭 `GAP-46-02`。
>   2. **`GAP-46-01` 剩余外层声明（`engine/runtime_2d/runtime_app.hpp` 与 `ui_window_stack.{hpp,cpp}`）**：`Runtime2DApp::FeedGamepadButton/Axis/Stick` 公开声明（需改动 `runtime_app.hpp`）及 `UiWindowStack` 手柄导航包装入口（需改动 `ui_window_stack.{hpp,cpp}`）留待 Wave B 合流接线并补跑四端/手柄端到端回归；物理手柄硬件与真机触屏仍归跨端真机验收，不外推。
> - **历史基线 `b5680c0` 实测（轮次 1–3，完整保留）**：`tests/ui_window_stack/verify.py` Release/ASan/UBSan 三档 `21/21`（`5,410` 检查、`0` 泄漏、总指纹 `ab6f4c9f5f73f880` 逐位一致）及 `probe_core46.cpp` `206/206` 原文见下。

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

---

## 核心验收项实测明细（含 Round 18 修复进度）

| 验收维度 | 测试入口与代码路径 | 实测观测 | 判定 |
| --- | --- | --- | :---: |
| 1. 键鼠、手柄、触控切换 | `probe_core46` `P1` + `WSTACK-10/11` + `runtime_app.hpp` / `runtime_app_input.cpp` / `ui_window_stack.hpp` 源码审计 | **KBM ↔ 触控通过**：键盘 `Tab`/`Enter` 切焦并单次触发；鼠标 `{1,1,1}` 与触控 `{1,2,1}` 同数字 ID 跨设备不别名、不互抢/不误取消；触控 `ProcessPointerCancel` 后旧 `Up` 零触发，切回键盘 `Enter` 单次触发。<br>**手柄→UI 未实现（`GAP-46-01`）**：`Runtime2DApp` 无 `FeedGamepadButton`/`FeedGamepadAxis`/`FeedGamepadStick` 入口，`UiWindowStack`/`UiSystem` 无手柄导航与输入模态切换状态机 | **部分通过 / 阻塞** |
| 2. 模态关闭与失焦取消捕获，旧指针零穿透 | `probe_core46` `P2`/`P3` + `WSTACK-03/07/10/11` | 触控按住 HUD 后弹模态、触控按住与 HUD 重叠的模态按钮期间 `Back` 关窗、背景先按后弹模态、`BeginCloseWindow` 关闭中、遮罩关窗、`OnWindowFocusLost` 失焦取消鼠标/触控捕获与持键抑制——所有旧 `Up` 均返回 `captureCanceled=1, triggeredClick=0`、`0` 穿透动作（`modal_penetration=0 key_penetration=0 back_penetration=0`）；次键不破主键捕获、第二指针禁接管、拖出移回永久撤单击、绝对定位越过裁剪右边界（`clipRight=240`）无像素无命中 | **通过** |
| 3. 焦点按规则归还 | `probe_core46` `P4` + `WSTACK-02/10/16/20` | 严格按 `Saved → Default → FirstFocusable → WindowRoot` 归还；中层关闭（`inventory`）修复恢复链且不窃取顶层焦点；销毁保存焦点节点回退至首可聚焦节点，销毁全部可聚焦节点回退至窗口根（`IsFocusedOnWindowRoot()==true`）；被动覆盖层（`pointer-events:none; focus:none`）不窃取焦点且模态退出穿透归还至下层活跃窗；标签页组（`WSTACK-20`）按页签保存/恢复焦点并安全跳过禁用页签 | **通过** |
| 4. 下一次确认仅触发一次（0 泄漏） | `probe_core46` `P5a`/`P5b` + `WSTACK-05/10/11/15/20` | **指针路径通过（`P5a` + `WSTACK-10/11/15/20`）**：失焦/模态关闭/同深度重开/旋转/换世界后下一次有效鼠标或触控确认仅触发 `1` 次，同一步重复点击去重；`PushConfirmDialog` 指针点击在 `0.5s` 武装前被阻断，武装后单次触发 `confirm_ok(104)` 并自动关闭、置 `outcome=Confirmed`、归还焦点。<br>**键盘路径发现真实缺口（`GAP-46-02` / `P5b`）**：键盘 `Enter (13)` 完全绕过 `EvaluateConfirmGuardClick` 与 `autoCloseOnDecision`，未武装期误触发且武装后不关窗导致可多次触发。<br>**零泄漏**：`WSTACK-01..21` 三档 `12,577/12,577` 分配 `leaks=0`（50 轮长稳 `heap_drift=0`），`probe_core46` 全部用例 `ActiveCount=0, ActiveBytes=0, LiveTexture=0, LiveBuffer=0` | **部分通过 / 阻塞** |

---

## 本轮发现的工程缺口与 Wave 13 分支独立备注

### 1. 受 `high20-lead: C14-1220-ui` 锁保护的 2 项真实缺口（基于 `b5680c0`）

1. **`GAP-46-01`（P1 · 手柄↔键鼠/触控 UI 切换与手柄 UI 导航缺失）**
   - **出处**：[engine/runtime_2d/runtime_app.hpp](../../engine/runtime_2d/runtime_app.hpp#L419-L511)、[engine/runtime_2d/runtime_app_input.cpp](../../engine/runtime_2d/runtime_app_input.cpp)、[engine/runtime_2d/input_system_2d.hpp](../../engine/runtime_2d/input_system_2d.hpp#L100-L117)、[engine/ui/window_stack/ui_window_stack.hpp](../../engine/ui/window_stack/ui_window_stack.hpp)、[shells/windows_dx12/windows_host.cpp](../../shells/windows_dx12/windows_host.cpp)、[templates/web/runtime2d_host.js.tmpl](../../templates/web/runtime2d_host.js.tmpl)。
   - **根因**：`InputSystem2D` 具备手柄玩法输入接口，但 `Runtime2DApp` 未暴露任何 `FeedGamepadButton` / `FeedGamepadAxis` / `FeedGamepadStick` 入口（仅暴露震动控制），Windows/Web 宿主亦仅轮询手柄用于震动；`UiWindowStack` 与 `UiSystem` 均无手柄导航（D-Pad/摇杆焦点移动、A 确认、B 返回）与活跃输入模态（`KBM / Gamepad / Touch`）切换契约。
   - **修复与复测条件**：`C14-1220-ui` 释放后，在 `Runtime2DApp` 接入 `FeedGamepad*` 输入并向 `UiWindowStack` 桥接规范化 UI 导航/确认/取消与活跃输入模态切换（切换时按规则取消未完成指针捕获并保留有效焦点），随后以 KBM → Gamepad → Touch → KBM 交叉轨迹回归复测。
2. **`GAP-46-02`（P1 · 键盘 `Enter` 绕过 `PushConfirmDialog` 武装守卫与单次自动关窗契约）**
   - **出处**：[engine/ui/window_stack/ui_window_stack.cpp](../../engine/ui/window_stack/ui_window_stack.cpp#L5080-L5113)（仅 `ProcessPointerUp` 调用 `EvaluateConfirmGuardClick` 并处理 `ConfirmedAutoClose` / `CanceledAutoClose`）与 [engine/ui/window_stack/ui_window_stack.cpp](../../engine/ui/window_stack/ui_window_stack.cpp#L5289-L5375)（`ProcessKeyEventWithModifiers` 直接透传至 `UiWindowStackBridge::DispatchFocusedKey`，未做任何守卫检查或自动关窗）。
   - **最小可复现证据**：`%TEMP%\nova-core-46\probe\probe_core46.cpp`（`RunCaseP5_ConfirmGuardPointerVsKeyboard` `P5b`）：
     - `OBSERVED_GAP [P5b-UNARMED-KB-ENTER] unarmed_enter_actions=1 blockedConfirmAttempts=0 alive=1`
     - `OBSERVED_GAP [P5b-ARMED-KB-ENTER-NO-AUTOCLOSE] enter1_actions=1 alive1=1 outcome1=0 enter2_actions=1`
   - **修复与复测条件**：在 `ProcessKeyEventWithModifiers` 派发可能触发按钮激活的按键（如 `Return`/`NumpadEnter`/`Space`）到获焦元素前，先对 `target->windowId` 与当前获焦元素 ID 执行 `EvaluateConfirmGuardClick`：返回 `Block` 时直接拦截且不派发给 RmlUi；返回 `ConfirmedAutoClose`/`CanceledAutoClose` 时在派发单次激活后立即执行 `CloseWindowAtOrderIndex` 并归还焦点；修复后重跑 `probe_core46.js` 应观测 `observed_gaps=0`、`kb_unarmed_actions=0`、`kb_enter1=1`、`kb_enter2=0`、`kb_alive1=0`。

### 2. 本地暂存分支 `wave13/wstack-scene-policy`（`ddcbcab`）独立备注

- 本地分支 `wave13/wstack-scene-policy` 提交 `ddcbcabb84d9811ae655b205b0aa43adc90cb1e6`（`feat(ui_window_stack): add cross-scene transition policy and OS interruption recovery (WSTACK-22..24)`，涉及 `ui_window_stack.{hpp,cpp}`、`c16_suites.hpp`、`test_ui_window_stack.cpp`、`verify.py` 共 5 文件 `+1292/-24`）新增：
  - 跨场景切换策略（`UiSceneTransitionPolicy`：`CloseOnSceneChange` / `HideAndRestore` / `PersistAcrossScenes`、`OnSceneTransitionBegin/Complete` 及 `sceneEpoch` 迟到票据拒载，`WSTACK-22`）；
  - OS/系统打断恢复（`UiInterruptionReason`/`UiInterruptionPolicy`、`OnSystemInterruptionBegin/End`、打断取消活跃捕获、嵌套幂等与武装计时暂停，`WSTACK-23`/`WSTACK-24`）。
- **边界声明**：`ddcbcab` 未合入当前核验基线 `b5680c0`，**本报告全部实测与判定严格以 `b5680c0` 为准**；核对 `ddcbcab` 补丁可见其亦未覆盖 `GAP-46-01`（手柄 UI 切换）与 `GAP-46-02`（键盘确认守卫）。

---

## 分项判定与独立复核（15 项检查）

按 [十五项验收检查](../../docs/engineering/DEFINITION_OF_DONE.md) 逐项记录：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | :---: | --- |
| **01 功能** | `CORE-46` / `C16-01` / `PRD-003`：KBM/手柄/触控切换、模态关闭与失焦取消捕获、旧指针零穿透、焦点归还与单次确认 | `CORE46-20261224-WSTACK-WASM3-01`（`21/21`, `5,410` 检查 PASS）、`CORE46-20261224-PROBE-WASM-01`（`206/206` PASS；同时复现 `GAP-46-01` 手柄 UI 切换缺失、`GAP-46-02` 键盘确认守卫绕过） | **阻塞** | `GAP-46-01`、`GAP-46-02` 位于 `high20-lead: C14-1220-ui` 锁内；解冻后由 C14/C16 负责人修复并复测 |
| **02 边界** | 32 层满栈、16 排队重开上限、同号跨设备指针防别名、次键/第二指针隔离、绝对定位裁剪右边界、公共头零 STL/RmlUi 纯度 | `CORE46-20261224-WSTACK-WASM3-01`（`WSTACK-10/11`、`-H` 闭包审计、零 FreeType/SVG/Lottie 通过）、`CORE46-20261224-PROBE-WASM-01`（`P1` 同号跨设备防别名、`FORBIDDEN_HEADER_MATCHES=0`） | **通过** | 无 |
| **03 错误** | 重复/空 ID、坏 RCSS、缺失文档、4 元组迟到回调 `StaleLease`、销毁上下文 `InvalidHandle`、模态下层窃焦 `InvalidState` | `CORE46-20261224-WSTACK-WASM3-01`（`WSTACK-01/02/06/10/17/18/20` 全通，错误码与零副作用均核实） | **通过** | 无 |
| **04 恢复** | 模态弹出/关闭、失焦、拖出、同深度重开、旋转、换世界与失败刷新后取消旧捕获，下一次有效确认仅触发 1 次 | `CORE46-20261224-WSTACK-WASM3-01`（`WSTACK-03/04/10/11/12/20` 全通）、`CORE46-20261224-PROBE-WASM-01`（`P2`/`P3`/`P5a` 指针路径全通；**`P5b` 键盘 `Enter` 绕过 `ConfirmGuard` 未自动关窗导致二次触发**） | **阻塞** | 缺口：`GAP-46-02`（`ui_window_stack.cpp:5289-5375`）；解冻 `C14-1220-ui` 修复后重跑 `probe_core46.js` 达到 `observed_gaps=0` |
| **05 生命周期** | 5 态窗口机、50 轮 4 层开关/热切、同帧字形纹理延迟销毁、上下文销毁零 UAF、退出归零 | `CORE46-20261224-WSTACK-WASM3-01`（`WSTACK-05` 50 轮 `geo=1485/1485 live_docs=0 rhi_bufs_shutdown=0`、`WSTACK-06/08/09/10` ASan 零 UAF） | **通过** | 跨场景/系统打断生命周期增强在 `ddcbcab` 暂存，尚未合入 `b5680c0` |
| **06 内存** | Release/ASan/UBSan 零堆泄漏、零非法释放、50 轮稳态零漂移、空栈 `< 8 KiB`、默认 64 KiB WASM 栈 | `CORE46-20261224-WSTACK-WASM3-01`（三档 `12,577/12,577` `leaks=0`、`empty_bytes=4024`、`heap_drift=0`、`stack_bytes=65536`）、`CORE46-20261224-PROBE-WASM-01`（`leaks=0`, `LiveTexture=0`, `LiveBuffer=0`） | **通过** | 无 |
| **07 并发** | `UiWindowStack` 契约限定 UI 主线程单线程拥有并修改文档与焦点（[docs/ui.md](../../docs/ui.md) §5.2） | `docs/ui.md` §5.2 明确“异步结果只向 UI 线程交付自有数据，文档与焦点只由 UI 线程修改”；无多线程并发写路径 | **N/A** | 依据：模块契约限定 UI 所属线程串行所有权；待 `@rev-r3-ui` 复核确认 |
| **08 性能** | 浅栈（4 层）vs 满栈（32 层）路由/开关/焦点恢复耗时，稳态 200 帧零文档重建/零全树扫描/零堆分配 | `CORE46-20261224-WSTACK-WASM3-01`（Release `WSTACK-13`：`shallow_route_us=43.83`, `full_route_us=37.64` 满栈不退化，`steady_rebuilds=0 steady_scans=0 steady_allocs=0`, `warmup_bytes=4024 -> drained_bytes=4024`） | **通过** | 仅 WASM Node 无头微基准；真实 GPU 宿主与移动真机帧耗时未测 |
| **09 跨端** | Windows / Android / iOS / Web（桌面与移动浏览器）及原生/WASM 跨档对照 | 已实测 Emscripten wasm32 三档（Release/ASan/UBSan 100% 逐位一致 `ab6f4c9f5f73f880`）；未测原生 Windows D3D12、桌面/移动浏览器真实触屏、物理手柄与 Android/iOS 真机 | **未测** | 缺口：物理手柄、真实浏览器触屏/返回与多端真机实跑；负责人：跨端真机验收人 |
| **10 正式集成** | `Runtime2DApp`（[runtime_app_input.cpp](../../engine/runtime_2d/runtime_app_input.cpp)）与宿主输入贯通 `UiWindowStack` | `Runtime2DApp` 已接通 KBM/鼠标/触控/Back/FocusLost/ModalBarrier；但手柄输入完全未接入 `Runtime2DApp` 与 `UiWindowStack`（`GAP-46-01`），且前置 `CORE-02`/`CORE-09` 仍阻塞 | **阻塞** | 依赖解冻 `C14-1220-ui` 并补齐 `GAP-46-01` 及上游 `CORE-02`/`CORE-09` 后在正式宿主联调复测 |
| **11 真实制品** | 冻结基线、锁定 RmlUi `58c75153`、编译开关与全部制品 SHA-256 实跑留档 | 轮次 1（3 档 `.js`/`.wasm` 共 6 份 SHA-256）与轮次 2（探针源码+制品 3 份 SHA-256）全部仓外实编实跑留档 | **通过** | 覆盖开发/测试 WASM 制品；正式游戏多端导出包另验 |
| **12 可观测性** | 运行号关联结构化日志、`verify_report.json`、`UiWindowStackStats` 指标与 `OBSERVED_GAP` 精确反例 | `%TEMP%\nova-core-46\ws\verify_report.json`、三档运行日志与 `%TEMP%\nova-core-46\probe\probe_core46.log` 全量留存 | **通过** | 无 |
| **13 自动化回归** | `tests/ui_window_stack/verify.py`、`scripts/check_docs.py`、`scripts` 单元测试退出码 `0` | `verify.py` 三档 `21/21` `5,410` 检查（exit `0`）；`probe_core46.js` `206/206`（exit `0`，记录 2 项缺口）；`scripts` 单测 `122/122 OK`（exit `0`）；`check_docs.py`（exit `0`） | **通过** | 待解冻 `C14-1220-ui` 修复后将 `GAP-46-01`/`GAP-46-02` 固化为 `tests/ui_window_stack/` 长期断言 |
| **14 兼容** | ADR-0012 零 STL/RmlUi 公共头纯度、零 ABI 破坏、零源码修改 | 零源码/ABI 修改；`verify.py` `-H` 闭包与 `probe_core46` `FORBIDDEN_HEADER_MATCHES=0` 全通 | **通过** | 后续新增手柄 UI 导航接口需按 ADR-0030 同步评估公共头与消费者 |
| **15 独立复核** | 由实现者以外的复核人核对差异、原始证据、Round 18 模态/手柄导航回归、Wave B 协同边界与检查 07 N/A 依据 | 待 `@rev-r18-c` 独立复核 | **未测** | 负责人：`@rev-r18-c`；复测条件：审阅本报告、复跑验证命令并核对与 `r18-w13-wstack`（`GAP-46-02`）及 Wave B（`runtime_app.hpp`）的协同边界 |

### 独立复核结论（待填写）

- 复核人：待 `@rev-r18-c` 填写
- 日期：待填写
- 复现命令或运行号：待填写
- 复核意见 / 分歧 / N/A 确认：待填写
