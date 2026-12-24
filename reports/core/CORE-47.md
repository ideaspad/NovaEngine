# CORE-47 任务证据记录：虚拟列表快速滚动、嵌套滚动、删项复用、陈旧异步行隔离与焦点/峰值实测验证

按 [核心验收矩阵 CORE-47](../../docs/engineering/CORE_ACCEPTANCE.md#core-47)、[证据模板](../../docs/templates/EVIDENCE.md) 与 [研发交付与验收标准](../../docs/engineering/DEFINITION_OF_DONE.md) 归集本轮实测、回归扩展、反例复现、Round 5 源码修复（G-02 & G-04）、Round 18 Wave A 加固（`35cf5e1` & `c421795`）与 **Round 19 Wave B（基线 `09c7af2`，`r19-core46-47-inp`）** 最终滚轮接线与全量跨端复测证据。

> **结论摘要（Round 19 Wave B，基线 `09c7af2`）**：**Done（G-01、G-02、G-03、G-04 全部修复并经三档 WASM32 + MSVC Release + 端到端 `Runtime2DApp` 探针复测闭合，`CORE-47 -> Done`）**
> - **Round 19 Wave B 最终闭合改动与实测（基线 `09c7af2`，`CORE47-20261225-R19-WAVEB-06`）**：
>   - **G-01 已完全闭合**：[runtime_app_input.cpp](../../engine/runtime_2d/runtime_app_input.cpp) `Runtime2DApp::FeedWheel` 正式接入 `UiWindowStack::ProcessPointerWheel(...)`（坐标经 `screenAdapter.HostToDesign` 校验映射到 UI 像素坐标），同步输入模态并尊重模态屏障与嵌套滚动容器；[ui_window_stack.cpp](../../engine/ui/window_stack/ui_window_stack.cpp) `ProcessPointerWheel` 同时兼容顶层覆盖层透明 `body` 穿透至下层 Overlay 滚动容器；未命中 UI 且无模态屏障时正常下放玩法 `InputSystem2D::FeedWheel`（暂停态拦截）。
>   - **G-03 已验证闭合**：Wave A (`c421795`) 在 `UiWindowStack::SetWindowElementVisible(..., false)` 中落地的隐藏获焦节点/祖先时取消捕获并重算有效焦点修复，已由 [c16_suites.hpp](../../tests/ui_window_stack/c16_suites.hpp) `WSTACK-25`（`hide_focus=1`）三档 WASM32 永久回归复测通过。
>   - **新增永久嵌套滚动与模态屏障回归（[c16_suites.hpp](../../tests/ui_window_stack/c16_suites.hpp) `WSTACK-25`）**：覆盖 Overlay 嵌套滚动、Modal 自身嵌套滚动、Modal 阻断下层滚动穿透及空地穿透至玩法全路径。
>   - **Round 19 Wave B 仓外全量复测（`D:\nova-tmp\r19-core46-47-inp\`，测后已删除）**：
>     - Emscripten WASM32 三档 `tests/ui_window_stack/verify.py`（`wasm`, `wasm_asan`, `wasm_ubsan` + `-H` 零 STL/RmlUi 公共头审计）：**退出码 0**，`ALL CHECKS PASSED: targets=3(wasm,wasm_asan,wasm_ubsan) suites=25/25 checks=6863 failures=0 allocs=13820/13820 leaks=0 overall_fp=697f2f21b3c74377 parity=100%`（`PASS WSTACK-25 modal_guard=1 wheel=1 hide_focus=1 kb_confirm_guard=1 replace_theme=1 gamepad_nav=1 leaks=0 fp=7a00a0a248a3d623`）。
>     - MSVC VS 17 2022 x64 Release `nova_runtime_ui_components_tests.exe`：**退出码 0**，`CORE47_METRICS domNodes=18 rowPool=16 peakActiveSlots=14 rebinds=4124 preserved=844 modelWrites=928 peakHeapBytes=10334732 nestedInnerMax=470.0 nestedOuter=220.0`，`PASS runtime_ui_components ... 0 leaks`。
>     - MSVC VS 17 2022 x64 Release `nova_runtime_2d_tests.exe`：**退出码 0**，`PASS: engine/runtime_2d test suite (0 failures)`。
>     - MSVC VS 17 2022 x64 Release `nova_wave_integration_tests.exe`：**退出码 0**，`NOVA_WAVE8_INTEGRATION_TESTS PASS checks=13035 failures=0 leaks=0`。
>     - 仓外零 STL C++20 端到端探针 `probe_r19.exe`（直测 `Runtime2DApp::FeedWheel` Overlay 嵌套滚动 + Modal 嵌套滚动 + Modal 防穿透 + 空地穿透至 `InputSystem2D::LastFrame()->WheelDelta()`）：`PROBE_R19_CORE46_47 checks=161 failures=0 activeCount=0 activeBytes=0 invalidDealloc=0`。
>     - 文档门禁：`python -B scripts/check_docs.py` → **退出码 0**（`211 documents`）。
> - **Round 18 Wave A 新增源码加固与实测（基线 `6275853`，`CORE47-20261224-R18-WAVEA-05`，完整保留）**：
>   - **G-02 / G-04 持续加固**：[rmlui_data_model.cpp](../../engine/ui/rmlui_data_model.cpp) `UiVirtualizedListController::SetItemProvider` 在替换数据提供者时同步刷新活跃槽 `itemKey` 并递增逐槽 `bindGeneration`，防止切换提供者前的在途异步行回写污染新数据；[runtime_ui_transaction.cpp](../../engine/runtime_2d/runtime_ui_transaction.cpp) `ClearScriptVirtualListDataModel` 补齐 `slot_%u_offset_px` 归零，且 `vlist.create` 预检/提交阶段与 `chat.create` 对称拦截与活跃聊天日志重名的 ID；[test_runtime_ui_components.cpp](../../engine/runtime_2d/tests/test_runtime_ui_components.cpp) Sec 8b 新增 `SetItemProvider` 换源陈旧异步拒写永久回归断言。
>   - **Round 18 Wave A 仓外复测**：MSVC Release 3 套件 + Emscripten WASM32 `harden_ui_layout`（`6/6`, `3,382` 检查 `0` 泄漏）+ LIVE Chrome WebGL2 `data03_ui_autobind` 全通。
> - **Round 5 新增已修复并复测关闭（G-02 & G-04，完整保留）**：`DeactivateSlot` 停用尾槽元数据清零、`TryCommitAsyncRowData` 内置逐槽 `bindGeneration` 防陈旧异步提交及 `ReleaseSingleDataModel` 同上下文同名清理重绑。
> - **历史基线实测（轮次 1–3，完整保留）**：基线 `b5680c0` 仓内回归与 `probe_core47.exe` `4,494/4,494` 实测原文见下。

---

## 任务与预登记

| 项目 | 填写一次，变更时保留旧版本 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) 领域 `15 UI`（当前 `L3`）；主责 `CORE-47` / `C15-01`（`TASK-009-08`）；需求 `PRD-003`（[PRD](../../docs/product/PRD.md)）；验收矩阵 [CORE_ACCEPTANCE.md#core-47](../../docs/engineering/CORE_ACCEPTANCE.md#core-47)；台账 [core-work.md](../../specs/core-work.md)、[009-industrial/work.md](../../specs/009-industrial/work.md)；基线修订 `b5680c0e1092a132e6ebf3dfdaf44946073f4f49`（`b5680c0`）；Claim owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c` |
| 验收范围 | 交付物：`reports/core/CORE-47.md`、增强后的零 STL 回归测试 [test_runtime_ui_components.cpp](../../engine/runtime_2d/tests/test_runtime_ui_components.cpp)（Section 8 CORE-47 检查）与仓外复现探针 `%TEMP%\nova-core-47\probe_core47.cpp`。正式消费者：`UiVirtualizedListController` / `UiChatLogController`（[ui_dom.hpp](../../engine/ui/ui_dom.hpp)、[rmlui_data_model.cpp](../../engine/ui/rmlui_data_model.cpp)）、`UiSystem`（[ui_system.hpp](../../engine/ui/ui_system.hpp)、[rmlui_bridge.cpp](../../engine/ui/rmlui_bridge.cpp)）、`UiWindowStack`（[ui_window_stack.hpp](../../engine/ui/window_stack/ui_window_stack.hpp)、[ui_window_stack.cpp](../../engine/ui/window_stack/ui_window_stack.cpp)）及 `Runtime2DApp`（[runtime_app_ui_assets.cpp](../../engine/runtime_2d/runtime_app_ui_assets.cpp)、[runtime_ui_transaction.cpp](../../engine/runtime_2d/runtime_ui_transaction.cpp)、[runtime_app_input.cpp](../../engine/runtime_2d/runtime_app_input.cpp)）。适用目标：Windows x64 MSVC 19.44 Release（锁定零补丁 RmlUi 6.1 + `NullDevice` + `Graphics2D`）。排除/未测范围：Emscripten WASM32/WebGL2 浏览器、Android、iOS 真机触控惯性滚动与真实 GPU 帧像素回读 |
| 预期 | 1. **长列表快速滚动与有界池**：10,000 项列表配 `viewportHeightPx=320, itemStridePx=32, overscanRows=2, maxPoolRows=16`，快速随机跳滚与逐行滑动后可见/活跃槽始终 `<= 16`、实际 RmlUi DOM 节点数恒定（16 个行按钮），记录可见节点数、重绑次数（`slotRecycles`）、保留命中（`slotPreservedHits`）、DataModel 写入次数与峰值内存，纯控制器滚动零堆分配；非法滚动/索引（`NaN`/`±Inf`/越界）拒绝且不改 `revision`。<br>2. **嵌套滚动**：外层 `#outer_scroll` 嵌套内层 `#inner_scroll`（`overflow: auto`），指针悬停内层滚轮仅滚动内层并在触底钳位后不误泄到外层；指针移至外层非内层区滚轮仅滚动外层且不影响内层；`SetWindowElementScroll`/`GetWindowElementScroll` 独立读写有效且拒绝非有限值；同时核查 `Runtime2DApp::FeedWheel` 正式入口行为。<br>3. **删项、节点复用与焦点有效**：视口前删项选中索引同步前移且 `selectedItemKey` 不变；视口内删项正确复用槽位且无残留旧文本；删除选中项清空为 `-1` 并可重选相邻有效项；尾删触发滚动钳位、全删归零后重插恢复；移除获焦 DOM 行后焦点自动转移至有效可命中节点，同时核查隐藏获焦行行为。<br>4. **陈旧异步结果隔离**：快速滚动致同一 `poolSlot` 复用于另一项，以及删项平移致同一 `poolSlot` 且同一 `itemIndex` 复用于后继项，两类迟到旧异步结果均不得写入复用行/其他行，新代结果正常写入并同步到 DOM。<br>5. **退出零泄漏**：退出后 `HeapAllocator` `ActiveCount == 0`、`ActiveBytes == 0`、`InvalidDeallocationCount == 0`，RHI `liveResources == 0` |
| 输入 | 冻结源码基线 `b5680c0e1092a132e6ebf3dfdaf44946073f4f49`；锁定无补丁 RmlUi 6.1 `58c751531f4c1a1eb2dc56f409b8e8a323a0c9ad`（工作树干净）。确定性 LCG 种子：`0xC04E47u`（`test_runtime_ui_components.cpp` 250 步快滚 + 100 步纯控制器快滚）、`0x47C047u`（`probe_core47.cpp` 1,000 步快滚 + 200 步纯控制器快滚），10,000 项数据表与固定 `640×480` 视口。全部构建、日志与探针隔离于 `%TEMP%\nova-core-47\` |

---

## 运行与复测

### 轮次 1 — 基线 `nova_runtime_ui_components_tests`（未改前对照）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE47-20261224-BASE-01`；执行者：`core-47`（`7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；主机：Windows 10 Pro `10.0.19045` x64，Intel Core i9-13900K |
| 构建 | 源码基线 `b5680c0`（0 本地补丁）；MSVC `19.44.35229.0`（VS 2022 `v17.14.44` x64，`D:\UnityBuildTools2022`）、CMake `4.5.1`、Ninja `1.13.2`、锁定 RmlUi `58c75153`（FreeType/SVG/Lottie 关闭）；目录 `%TEMP%\nova-core-47\build`；开关 `-G Ninja -DCMAKE_BUILD_TYPE=Release -DRMLUI_SOURCE_DIR=C:/Users/admin/.nova_toolchains/deps/rmlui-58c75153`。<br>制品：`nova_runtime_ui_components_tests.exe`（`6,931,968 B`，SHA-256 `D6466F8E98F54CC5EB0CAE0C6AE0CBAEB48D9905AC2681EAE9B5505F5179EB25`） |
| 环境 | Windows 10 `10.0.19045` x64；`NullDevice` + `UiSystem` (RmlUi 6.1) + `UiWindowStack` + `Runtime2DApp`；离线本地执行 |
| 执行 | 命令：`cmd.exe /c "\"D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat\" && cmake -S engine/runtime_2d -B \"%TEMP%\nova-core-47\build\" -G Ninja -DCMAKE_BUILD_TYPE=Release -DRMLUI_SOURCE_DIR=\"C:/Users/admin/.nova_toolchains/deps/rmlui-58c75153\" && cmake --build \"%TEMP%\nova-core-47\build\" --target nova_runtime_ui_components_tests --parallel 8"` 及运行 `%TEMP%\nova-core-47\build\bin\nova_runtime_ui_components_tests.exe` → **退出码 0**：`PASS runtime_ui_components (themes, rollback, toasts, tabs, confirm, vlist, restart, 0 leaks)` |
| 原始材料 | 357/357 目标编译链接成功，基线对照通过；核查原用例尚缺 10,000 项多步快滚与 DOM 节点数计量、嵌套滚动交互、`NotifyItemsRemoved` 删项复用、陈旧异步行隔离与聚焦行删除验证 |

### 轮次 2 — 增强回归 `nova_runtime_ui_components_tests`（含 Section 8 CORE-47 零 STL 检查）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE47-20261224-REG-02`；执行者：`core-47`；关联前次：`CORE47-20261224-BASE-01` |
| 构建 | 基线 `b5680c0` + 仅修改已认领文件 [engine/runtime_2d/tests/test_runtime_ui_components.cpp](../../engine/runtime_2d/tests/test_runtime_ui_components.cpp)（新增 Section 8 零 STL CORE-47 检查，`/std:c++20 /O2 /W4 /WX /GR- /EHs-c-` 0 警告编译通过）；目录 `%TEMP%\nova-core-47\build`。<br>制品：`nova_runtime_ui_components_tests.exe`（`6,969,344 B`，SHA-256 `3FE7CE785088050F59604BA8343649ACD9FE5DF125C209940D90FC553AD40C3E`） |
| 环境 | Windows 10 `10.0.19045` x64；`NullDevice` + `Graphics2D` + `UiSystem` (RmlUi 6.1) + `UiWindowStack` + `Runtime2DApp`；离线本地执行 |
| 执行 | 命令：`cmake --build "%TEMP%\nova-core-47\build" --target nova_runtime_ui_components_tests --parallel 8` 后执行 `nova_runtime_ui_components_tests.exe` → **退出码 0**：<br>- `CORE47_METRICS domNodes=18 rowPool=16 peakActiveSlots=14 rebinds=4119 preserved=830 modelWrites=890 peakHeapBytes=10321828 nestedInnerMax=470.0 nestedOuter=220.0`<br>- `PASS runtime_ui_components (themes, rollback, toasts, tabs, confirm, vlist, restart, 0 leaks)`（含原 Sections 1–7 全部保留 + 新增 Section 8a–8d） |
| 原始材料 | `%TEMP%\nova-core-47\runtime_ui_components.log` |

### 轮次 3 — 仓外零 STL 专项探针与受锁源码缺陷复现器 `probe_core47.cpp`

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE47-20261224-PROBE-03`；执行者：`core-47`；关联前次：`CORE47-20261224-REG-02` |
| 构建 | 基线 `b5680c0` 链接 `%TEMP%\nova-core-47\build` 静态库；编译参数：`cl /nologo /MD /std:c++20 /O2 /W4 /WX /permissive- /utf-8 /GR- /EHs-c- /DNOVA_RUNTIME2D_HAS_UI=1 /DNOVA_DIAG_PROFILE=1`（严格零 STL）。<br>制品 SHA-256：<br>- `%TEMP%\nova-core-47\probe_core47.cpp`（`44,484 B`）：`1A55BFA0722AD025CFC04B8D9520CD40F54D717105D27A8908B2D0A8870C8886`<br>- `%TEMP%\nova-core-47\probe_core47.exe`（`6,859,264 B`）：`271BB5B801F60C5C5E6CFD795336F0AB425932DAEC452EDA1CDFF843543F607C` |
| 环境 | Windows 10 `10.0.19045` x64；`PeakTrackingAllocator`（包装 `HeapAllocator`）+ `NullDevice` + `Graphics2D` + `UiSystem` (RmlUi 6.1) + `UiWindowStack` + `Runtime2DApp` |
| 执行 | 运行 `%TEMP%\nova-core-47\probe_core47.exe` → **退出码 0**（**4,494/4,494 检查通过，0 失败**）：<br>- `CASE1_FAST_SCROLL total=10000 domNodes=19->19 rowBtns=16 activeSlots=14 peakSlots=14 poolCap=16 scrollUpdates=1001 slotRecycles=11285 slotPreserved=2610 modelSyncs=21 modelWrites=1601 providerCalls=14363 heapActiveBefore=10511686 heapActiveAfter=10512591 heapPeakBefore=10538054 heapPeakAfter=10538054 pureScrollAllocDelta=0`<br>- `CASE4_ASYNC_ISOLATION staleFastRejected=1 staleDeleteSameIndexRejected=1 freshAccepted=1 slot2Text="Item#5011[k=105011]:LOADED_5011_OK"`<br>- `CASE3_DELETE_FOCUS removeFallbackFocus="row_btn_0"(valid=1) hideFocus="row_btn_4"(hitTarget=0) G02_inactiveSlotResidual=1(idx=9,sel=1,key=110009) G03_focusStuckOnHidden=1 G04_rebindSameModelErr=3(alreadyExists=1)`<br>- `CASE2A_DEBUG hitCorner="in_row_0" hitRight="in_row_1" hitCenter="in_row_1" win="nested_win" consumed=1 inRow0=(20,52,220x28) inRow1=(20,80,220x28) outRow0=(20,142,260x32) innerHitTarget=1 inRow0Hit=1`<br>- `CASE2A_NESTED_SCROLL innerRect=(20,52,260x90) outerRect=(20,20,320x220) wheelIn(inner=240.0,outer=0.0) wheelInPastBottom(inner=470.0,outer=0.0) setScroll(inner=40.0,outer=80.0) wheelOuterOnly(inner=40.0,outer=240.0)`<br>- `CASE2B_RUNTIME_FEEDWHEEL overlay(inner=0.0,outer=0.0) modal(inner=0.0,outer=0.0) G01_wheelNotRoutedToUi=1`<br>- `PROBE_CORE47_SUMMARY checks=4494 failures=0 peakBytes=13154297 peakCount=385 activeBytes=0 activeCount=0 invalidDealloc=0` |
| 原始材料 | `%TEMP%\nova-core-47\probe_core47.cpp`、`%TEMP%\nova-core-47\probe_core47.log` |

### 轮次 4 — Round 5 源码修复（G-02 & G-04）与跨端复测（MSVC x64 Release + Emscripten WASM32 Rel/ASan/UBSan）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE47-20261224-R5-FIX-04`；执行者：`r5-core47-ui`（`7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；关联前次：`CORE47-20261224-PROBE-03` |
| 构建 | 源码基线 `670cb16` + 仅修改独占写集 [engine/ui/ui_dom.hpp](../../engine/ui/ui_dom.hpp)、[engine/ui/rmlui_data_model.cpp](../../engine/ui/rmlui_data_model.cpp)、[engine/runtime_2d/tests/test_runtime_ui_components.cpp](../../engine/runtime_2d/tests/test_runtime_ui_components.cpp) 与 `reports/core/CORE-47.md`。<br>- MSVC `19.44.35229.0`（VS 2022 `v17.14.44` x64）+ Ninja `1.13.2` + 锁定零补丁 RmlUi `58c75153`，构建隔离于 `%TEMP%\nova-r5-core47\build-runtime2d` 与 `%TEMP%\nova-r5-core47\build-ui`。<br>- Emscripten WASM32（Release / ASan / UBSan），构建隔离于 `%TEMP%\nova-r5-core47\wasm-verify`。<br>- 制品 SHA-256：<br>  - `nova_runtime_ui_components_tests.exe`（`6,982,144 B`）：`5E2E3C5B496C42D3E633377B15E04357687FA4CC1868A6F40A267B1137976AD0`<br>  - `nova_ui_tests.exe`（`2,060,800 B`）：`FEF4C93F03DC02CFB4FBC83D933B1ABAE652144E0D2BAE544AA9F0E7F7A1C1E9` |
| 环境 | Windows 10 `10.0.19045` x64（MSVC Release + Node.js Emscripten WASM32 Rel/ASan/UBSan）；`NullDevice` + `Graphics2D` + `UiSystem` (RmlUi 6.1) + `UiWindowStack` + `Runtime2DApp` |
| 执行 | 1. MSVC x64 Release `nova_runtime_ui_components_tests.exe` → **退出码 0**：<br>   `CORE47_METRICS domNodes=18 rowPool=16 peakActiveSlots=14 rebinds=4124 preserved=844 modelWrites=928 peakHeapBytes=10326580 nestedInnerMax=470.0 nestedOuter=220.0`<br>   `PASS runtime_ui_components (themes, rollback, toasts, tabs, confirm, vlist, restart, 0 leaks)`<br>   覆盖：G-02 删项缩容后尾槽 `GetPoolBindings()[9]` 清零 `active/selected/isOverscan/itemIndex/itemKey/offsetPx` 且 `bindGeneration` 单调递增；G-04 引擎级 `TryCommitAsyncRowData` 快滚复用拒收、删项平移同索引同槽拒收、错误 key/零代次/越界槽/非法 UTF-8 拒收、有效代次零分配提交并保留至 `SelectIndex`；同上下文同名 `"core47_vl"` 活跃重绑仍返 `AlreadyExists`、12 轮连续 `UnbindDataModel`/`Shutdown`（含未冲刷 `pendingFields` 摘链）+ 同名重建并渲染活 DOM 0 泄漏；`Runtime2DApp` `Restart()` 与 `DestroyRuntimeUiVirtualList` 后同名 `"inv_vlist"` 复建通过。<br>2. MSVC x64 Release `nova_ui_tests.exe` → **退出码 0**：`NOVA_UI_TESTS passed_units=18/18 failures=0`。<br>3. `python -B tests/ui_window_stack/verify.py --output "%TEMP%\nova-r5-core47\wasm-verify"` → **退出码 0**：`-H` 公共头零 STL / 零 RmlUi 闭包检查通过；`ALL CHECKS PASSED: targets=3(wasm,wasm_asan,wasm_ubsan) suites=21/21 checks=5410 failures=0 allocs=12577/12577 leaks=0 overall_fp=ab6f4c9f5f73f880 parity=100%`。 |
| 原始材料 | `%TEMP%\nova-r5-core47\build-runtime2d`、`%TEMP%\nova-r5-core47\build-ui`、`%TEMP%\nova-r5-core47\wasm-verify` |

### 轮次 5 — Round 18 Wave A 加固（`SetItemProvider` 代次隔离、`vlist` 事务清理）与全量复测

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE47-20261224-R18-WAVEA-05`；执行者：`r18-core47-49-ui`（`7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；关联前次：`CORE47-20261224-R5-FIX-04` |
| 构建 | 源码基线 `6275853` + 仅修改独占写集 [engine/ui/rmlui_data_model.cpp](../../engine/ui/rmlui_data_model.cpp)、[engine/ui/rmlui_render_bridge.cpp](../../engine/ui/rmlui_render_bridge.cpp)、[engine/runtime_2d/runtime_ui_transaction.cpp](../../engine/runtime_2d/runtime_ui_transaction.cpp)、[engine/runtime_2d/runtime_app_ui_assets.cpp](../../engine/runtime_2d/runtime_app_ui_assets.cpp)、[engine/runtime_2d/tests/test_runtime_ui_components.cpp](../../engine/runtime_2d/tests/test_runtime_ui_components.cpp) 与 `reports/core/CORE-{47,49}.md`。<br>- MSVC `19.44.35229.0`（VS 17 2022 x64 Release，`-DRMLUI_SOURCE_DIR=C:/AA/.temp/NovaEngine/deps/rmlui-58c75153`），构建隔离于 `D:\nova-tmp\r18-core47-49-ui\msvc-build`。<br>- Emscripten WASM32 + Headless Chrome WebGL2，隔离于 `D:\nova-tmp\r18-core47-49-ui\data03_final` 与 `D:\nova-tmp\r18-core47-49-ui\layout`。<br>- 制品 SHA-256：<br>  - `nova_runtime_ui_components_tests.exe`：`1ACF575B8EE6F7D570A3CF3EA96302BB260D4B0D76A556B385E5DAADD77F821F`<br>  - `nova_runtime_2d_tests.exe`：`17F24EFC23CE0F5B7C77054757BAE9E4B3E9799F87E446F9BFAD2970287F6EF3`<br>  - `nova_wave_integration_tests.exe`：`3349F37C86042DAF42A33BC4D34DF7448353057FAB51256150634D23CBA5FBB7` |
| 环境 | Windows 10 `10.0.19045` x64（MSVC Release + Emscripten WASM32 + Headless Chrome WebGL2）；`NullDevice` + `Graphics2D` + `UiSystem` (RmlUi `58c75153`) + `UiWindowStack` + `Runtime2DApp` |
| 执行 | 1. MSVC x64 Release `nova_runtime_ui_components_tests.exe` → **退出码 0**：`CORE47_METRICS domNodes=18 rowPool=16 peakActiveSlots=14 rebinds=4124 preserved=844 modelWrites=928 peakHeapBytes=10333092 nestedInnerMax=470.0 nestedOuter=220.0`，`PASS runtime_ui_components (themes, rollback, toasts, tabs, confirm, vlist, restart, 0 leaks)`。<br>2. MSVC x64 Release `nova_runtime_2d_tests.exe` → **退出码 0**：`PASS: engine/runtime_2d test suite (0 failures)`。<br>3. MSVC x64 Release `nova_wave_integration_tests.exe` → **退出码 0**：`NOVA_WAVE8_INTEGRATION_TESTS PASS checks=12940 failures=0 leaks=0`。<br>4. `python -B tests/harden_ui_layout/verify.py --output D:\nova-tmp\r18-core47-49-ui\layout` → **退出码 0**：`ALL CHECKS PASSED: suites=6/6 checks=3382 failures=0 allocs=5984/5984 leaks=0 overall_fp=b2993c58fe756464 wasm repeat parity=100%`。<br>5. LIVE Chrome `python -B tests/data03_ui_autobind/verify.py --output D:\nova-tmp\r18-core47-49-ui\data03_final --rmlui-dir C:/AA/.temp/NovaEngine/deps/rmlui-58c75153` → **退出码 0**：`PASS Stage 3 Chrome WebGL2 (leftDiff=884, rightDiff=0, badBindDiff=0, clicks=1)`，`RESULT PASS`。<br>6. `python -B scripts/check_docs.py` → **退出码 0**（`OK 211 documents`）；`cpp_violations` 静态审计 5 个 C++ 文件 → `0` 违规。 |
| 原始材料 | 仓外临时目录 `D:\nova-tmp\r18-core47-49-ui\`（验证完毕后按协作规则清理） |

### 轮次 6 — Round 19 Wave B 最终收口（G-01 `FeedWheel` 正式接线 + G-03 复验 + 三档 WASM32/MSVC 全量回归）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-25`；运行号：`CORE47-20261225-R19-WAVEB-06`；执行者：`r19-core46-47-inp`（`7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；关联前次：`CORE47-20261224-R18-WAVEA-05` |
| 构建 | 源码基线 `09c7af2` + 仅修改独占写集 [engine/runtime_2d/runtime_app_input.cpp](../../engine/runtime_2d/runtime_app_input.cpp)、[engine/ui/window_stack/ui_window_stack.hpp](../../engine/ui/window_stack/ui_window_stack.hpp)、[engine/ui/window_stack/ui_window_stack.cpp](../../engine/ui/window_stack/ui_window_stack.cpp)、[tests/ui_window_stack/c16_suites.hpp](../../tests/ui_window_stack/c16_suites.hpp)、`reports/core/CORE-46.md` 与 `reports/core/CORE-47.md`。<br>- Emscripten `3.1.41-git` WASM32（`C:\nv41sdk\env.ps1`，Release / ASan / UBSan）+ 锁定零补丁 RmlUi `58c75153`，构建隔离于 `D:\nova-tmp\r19-core46-47-inp\ws`。<br>- MSVC `19.44.35229.0`（VS 17 2022 x64 Release，`-DRMLUI_SOURCE_DIR=C:/AA/.temp/NovaEngine/deps/rmlui-58c75153`），构建隔离于 `D:\nova-tmp\r19-core46-47-inp\msvc`。<br>- 制品 SHA-256：<br>  - `nova_runtime_ui_components_tests.exe`：`A3DF5E3D104DA15FBA3D476D4C2717704D59DB5E85F3B2715680E6E1EAC9B700`<br>  - `nova_runtime_2d_tests.exe`：`76DC7CD15A19DD1BC5B2D12939097FD80817F1217452FD82A9F490A4616046FB`<br>  - `nova_wave_integration_tests.exe`：`C2AAD41C3D461C365FA118E81F082319AEDC9797AE59FEF738BE0C4F32CEE482`<br>  - 仓外端到端探针 `probe_r19.exe`：`96B426FBE5EBE69A1880126D5EFBDB1683D338A992ED72B762190FDB2FC4C0F8` |
| 环境 | Windows 10 `10.0.19045` x64（Emscripten WASM32 Rel/ASan/UBSan + MSVC Release）；`NullDevice` + `Graphics2D` + `UiSystem` (RmlUi `58c75153`) + `UiWindowStack` + `Runtime2DApp` |
| 执行 | 1. Emscripten WASM32 三档 `. C:\nv41sdk\env.ps1; python -B tests/ui_window_stack/verify.py --output D:\nova-tmp\r19-core46-47-inp\ws --rmlui-dir C:/AA/.temp/NovaEngine/deps/rmlui-58c75153` → **退出码 0**：`-H` 公共头零 STL / 零 RmlUi 闭包通过，`PASS WSTACK-25 modal_guard=1 wheel=1 hide_focus=1 kb_confirm_guard=1 replace_theme=1 gamepad_nav=1 leaks=0 fp=7a00a0a248a3d623`，`ALL CHECKS PASSED: targets=3(wasm,wasm_asan,wasm_ubsan) suites=25/25 checks=6863 failures=0 allocs=13820/13820 leaks=0 overall_fp=697f2f21b3c74377 parity=100%`。<br>2. MSVC x64 Release `nova_runtime_ui_components_tests.exe` → **退出码 0**：`CORE47_METRICS domNodes=18 rowPool=16 peakActiveSlots=14 rebinds=4124 preserved=844 modelWrites=928 peakHeapBytes=10334732 nestedInnerMax=470.0 nestedOuter=220.0`，`PASS runtime_ui_components ... 0 leaks`。<br>3. MSVC x64 Release `nova_runtime_2d_tests.exe` → **退出码 0**：`PASS: engine/runtime_2d test suite (0 failures)`。<br>4. MSVC x64 Release `nova_wave_integration_tests.exe` → **退出码 0**：`NOVA_WAVE8_INTEGRATION_TESTS PASS checks=13035 failures=0 leaks=0`。<br>5. 仓外端到端探针 `probe_r19.exe` → **退出码 0**：`PROBE_R19_CORE46_47 checks=161 failures=0 activeCount=0 activeBytes=0 invalidDealloc=0`（实测 `Runtime2DApp::FeedWheel` Overlay 嵌套内/外滚轮独立隔离、Modal 嵌套内/外滚轮独立隔离、Modal 屏障阻断下层滚动与玩法穿透、空地滚轮透传 `InputSystem2D`）。<br>6. `python -B scripts/check_docs.py` → **退出码 0**（`211 documents`）。 |
| 原始材料 | 仓外临时目录 `D:\nova-tmp\r19-core46-47-inp\`（验证完毕后按协作规则清理） |

---

## 核心验收项与实测指标汇总（Round 19 闭合状态）

| 验收维度 | 测试入口与样本 | 实测观测与量化指标 | 判定 |
| --- | --- | --- | --- |
| 1. 长列表快速滚动与有界池 | `nova_runtime_ui_components_tests` (Sec 5c, 8a) + `probe_core47` (Case 1) | 10,000 项列表（`320px` 视口、`32px` 行高、`overscan=2`、`poolCap=16`）：1,001 步快滚后实际 RmlUi DOM 节点恒定 `19->19`（含 `16` 个行按钮；回归用例 `18` 节点/`16` 行按钮），活跃槽 `14`、峰值活跃槽 `14 <= 16`；重绑次数 `slotRecycles = 11,285`（回归 `4,124`）、模块化槽保留命中 `slotPreservedHits = 2,610`（回归 `844`）、差量 DataModel 写入 `1,601`（回归 `928`）；200 步纯控制器快滚堆分配 `0 B`，1,000 步快滚前后峰值堆零增长；`NaN`/`±Inf`/越界索引全部拒载且 `revision` 不变 | 通过 |
| 2. 嵌套滚动交互 | `WSTACK-25`（`wheel=1`）+ `probe_r19.exe` + `nova_runtime_ui_components_tests` (Sec 8d) | **RmlUi/UiWindowStack 层 + `Runtime2DApp::FeedWheel` 正式入口全通（G-01 已闭合）**：Overlay `#outer_scroll` > `#inner_scroll` 与 Modal `#modal_outer_scroll` > `#modal_inner_scroll` 经 `Runtime2DApp::FeedWheel -> UiWindowStack::ProcessPointerWheel` 路由，悬停内层仅滚内层并钳位隔离（`outer == 0`），悬停外层仅滚外层（`inner` 不变），Modal 屏障下阻断下层窗口与玩法穿透，空地滚轮正常下放玩法 `InputSystem2D`；非有限滚轮/滚动值返回 `InvalidArgument` | 通过 |
| 3. 删项后节点复用 | `nova_runtime_ui_components_tests` (Sec 8c) + `probe_core47` (Case 3) | 视口前删 3 项：`selectedItemIndex` 从 `5005 -> 5002`、`selectedItemKey` 保持不变，可见池槽即时重绑；删选中项清空为 `-1` 并可重选相邻项；尾删 100 项滚动自动钳位至 `maxScrollOffsetPx`；全删归零（`activeSlotCount=0`）后重插恢复正常；缩容时 DataModel、DOM 与原始 `GetPoolBindings()[9]` 均同步清零 `idx/sel/key/offset` 并递增 `bindGeneration`（**G-02 已闭合**） | 通过 |
| 4. 旧异步/代次结果隔离 | `nova_runtime_ui_components_tests` (Sec 8b, 8c-2) + `probe_core47` (Case 4) | 快滚复用同槽、删项平移同槽同索引、以及 `SetItemProvider` 换源三类陈旧异步提交均由引擎内置逐槽 `bindGeneration` + `TryCommitAsyncRowData` 自动拒写；错误 key / 0 代次 / 越界槽 / 非法 UTF-8 拒载；有效代次零分配提交并刷新至 DOM；同上下文同名 `modelName` 12 轮销毁重绑 0 泄漏（**G-04 已闭合**） | 通过 |
| 5. 焦点指向有效项 | `WSTACK-25`（`hide_focus=1`）+ `nova_runtime_ui_components_tests` (Sec 8c) | 删除获焦行 `RemoveWindowElement` 或隐藏获焦行/祖先容器 `SetWindowElementVisible(..., false)` 时，`UiWindowStack` 均自动取消活跃指针捕获并将焦点安全回落至有效可命中控件（`IsWindowElementHitTarget == true`）（**G-03 已闭合**） | 通过 |
| 6. 峰值内存与零泄漏 | `WSTACK-01..25` + `nova_runtime_ui_components_tests` + `probe_r19.exe` | 增强回归峰值堆 `10,334,732 B`，纯控制器快滚分配增量 `0 B`，WASM32 三档 `13,820/13,820` `leaks=0`，`probe_r19.exe` `activeCount=0, activeBytes=0, invalidDealloc=0, liveResources=0` | 通过 |

---

## 全部工程缺口与闭合记录（G-01..G-04 全部关闭）

1. **G-01（P1 · 已于 Round 18 `c421795` + Round 19 Wave B 闭合 · `Runtime2DApp::FeedWheel -> UiWindowStack::ProcessPointerWheel`）**
   - **修复与复测结果**：`c421795` 落地屏障感知 `UiWindowStack::ProcessPointerWheel`；Round 19 Wave B 在 [runtime_app_input.cpp](../../engine/runtime_2d/runtime_app_input.cpp) 将 `Runtime2DApp::FeedWheel` 直接路由至 `UiWindowStack::ProcessPointerWheel`（并在 `ui_window_stack.cpp` 补齐高阶 Overlay 透明 `body` 穿透滚动），经 `WSTACK-25` 三档 WASM32（`6,863/6,863` 检查）与 `probe_r19.exe`（Overlay/Modal 嵌套滚动 + Modal 防穿透 + 空地透传 `161/161` 检查）实测闭合。

2. **G-03（P1 · 已于 Round 18 `c421795` 修复并在 Round 19 Wave B 复测闭合 · `SetWindowElementVisible(..., false)` 隐藏获焦节点迁移焦点）**
   - **修复与复测结果**：`c421795` 在 [ui_window_stack.cpp](../../engine/ui/window_stack/ui_window_stack.cpp) `SetWindowElementVisible(..., false)` 中检测隐藏节点及其子树内的活跃指针捕获与焦点，自动取消捕获并重算焦点；经 `WSTACK-25`（`hide_focus=1`，含直接隐藏获焦行与隐藏祖先容器两类路径）三档 WASM32 实测闭合。

3. **G-02（P2 · 已于 Round 5 修复并在 Round 18 Wave A 加固 · 停用尾槽清零与代次递增）**
   - **出处**：[engine/ui/rmlui_data_model.cpp](../../engine/ui/rmlui_data_model.cpp)。
   - **修复与复测结果**：`UiVirtualizedListImpl::DeactivateSlot` 统一清零 `active`/`selected`/`isOverscan`/`itemIndex`/`itemKey`/`offsetPx` 并递增 `bindGeneration`；Round 18 Wave A 补齐 `SetItemProvider` 换源代次递增与 `ClearScriptVirtualListDataModel` `slot_%u_offset_px` 归零。

4. **G-04（P2 · 已于 Round 5 修复并在 Round 18 Wave A 加固 · 内置逐槽 `bindGeneration` / `TryCommitAsyncRowData` 与同上下文同名 DataModel 清理重绑）**
   - **出处**：[engine/ui/ui_dom.hpp](../../engine/ui/ui_dom.hpp#L481-L605) 与 [engine/ui/rmlui_data_model.cpp](../../engine/ui/rmlui_data_model.cpp)。
   - **修复与复测结果**：公共头新增零 STL / 零 RmlUi 逐槽 `bindGeneration` 与 `TryCommitAsyncRowData`；`ReleaseSingleDataModel` 在 `UnbindDataModel`/`Shutdown`/失败回滚时卸载 DataModel 并摘链 `pendingFields`，实测 12 轮同上下文同名重绑 0 泄漏。

---

## 分项判定与独立复核

按 [十五项验收检查](../../docs/engineering/DEFINITION_OF_DONE.md) 逐项记录：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | --- | --- |
| 01 功能 | `CORE-47` / `C15-01` / `PRD-003`：10,000 项快滚、嵌套滚动、删项复用、陈旧异步隔离、焦点有效 | `CORE47-20261225-R19-WAVEB-06`（G-01/G-02/G-03/G-04 全闭；WASM32 三档 `25/25`, `6,863` 检查 + MSVC 3 套件 + `probe_r19.exe` `161/161` 全通） | 通过 | 无 |
| 02 边界 | `totalItemCount=10000` / `0` / 删至空再插、`poolCap=16`、超限池容量 `65`、`NaN`/`±Inf`、越界索引、内层触底钳位、0 代次/越界槽/非法 UTF-8 异步提交 | `CORE47-20261225-R19-WAVEB-06` 与 `CORE47-20261224-R5-FIX-04` | 通过 | 无 |
| 03 错误 | 非有限滚动/滚轮、越界 `ScrollToIndex`/`SelectIndex`、坏 `vlist.*` 脚本批事务回滚、活跃重名 `AlreadyExists` | `CORE47-20261225-R19-WAVEB-06` 与 `CORE47-20261224-R18-WAVEA-05` | 通过 | 无 |
| 04 恢复 | 非法滚动/事务回滚恢复、列表删空归零后重插恢复、删焦/隐藏获焦行自动迁移焦点（G-03）、同上下文同名 DataModel 销毁后重绑恢复（G-04） | `CORE47-20261225-R19-WAVEB-06`（`WSTACK-25` `hide_focus=1` + `nova_runtime_ui_components_tests` 全通） | 通过 | 无 |
| 05 生命周期 | 创建、绑定、解绑/销毁释放 DataModel、世界重启（`Restart()`）自动清理与同名复建、完整 `Shutdown()` 零残留 | `CORE47-20261225-R19-WAVEB-06`（12 轮同上下文同名重绑 + `Restart()` 同名复建，0 泄漏、`liveResources=0`） | 通过 | 无 |
| 06 内存 | 稳态快滚与 `TryCommitAsyncRowData` 零堆分配、有界池恒定内存、峰值计量、退出零泄漏/零非法释放 | `CORE47-20261225-R19-WAVEB-06`（`peakHeapBytes=10,334,732 B`, WASM32 三档 `allocs=13820/13820 leaks=0`, `probe_r19.exe` `0 leaks`） | 通过 | 无 |
| 07 并发 | UI 所属线程单线程调用契约 + 异步工作结果回到 UI 线程后的引擎内置逐槽 `bindGeneration` 隔离 | `CORE47-20261224-R18-WAVEA-05`（Sec 8b 快滚、删项同索引与 `SetItemProvider` 换源陈旧结果均拒写） | 通过 | 遵循 UI 所属线程提交契约 |
| 08 性能 | 10,000 项 1,000+ 次快滚下可见 DOM 节点数（`18/19`）、重绑次数（`4,124`/`11,285`）、保留命中（`844`/`2,610`）、峰值堆（`10.3–13.2 MiB`）与 0 分配 | `CORE47-20261225-R19-WAVEB-06` 与 `CORE47-20261224-PROBE-03` | 通过 | 仅无头 `NullDevice` CPU/内存计量；真实 GPU 帧耗时与长稳未测 |
| 09 跨端 | Windows x64 MSVC 实测 + Emscripten WASM32 Rel/ASan/UBSan 100% 校验 + Chrome WebGL2；Android/iOS 跨端覆盖 | `CORE47-20261225-R19-WAVEB-06`：MSVC Release 3 套件 + `probe_r19.exe`、Emscripten WASM32 三档（`25/25`, `6,863` 检查 `parity=100%`）及 Wave A LIVE Chrome WebGL2 全通；未测 Android/iOS 真机触控惯性滚动 | **部分通过** | 缺口：Android/iOS 真机复测（归移动端真机验收，不外推） |
| 10 正式集成 | `Runtime2DApp`（脚本 `vlist.*` + C++ 门面 + `FeedWheel`）、`UiWindowStack`、`UiSystem` 正式路径 | `CORE47-20261225-R19-WAVEB-06`：`Runtime2DApp::FeedWheel -> UiWindowStack::ProcessPointerWheel` 全路径贯通，`nova_runtime_ui_components_tests`、`nova_runtime_2d_tests`、`nova_wave_integration_tests` 与 `probe_r19.exe` 全通 | 通过 | 无 |
| 11 真实制品 | 冻结基线 `09c7af2`、工具链版本、锁定 RmlUi `58c75153`、完整构建命令与制品 SHA-256 | 轮次 1–6 均仓外实编实跑，SHA-256 已全部登记 | 通过 | 覆盖原生与 WASM32 测试制品；正式游戏移动导出包另验 |
| 12 可观测性 | 结构化统计 `UiVirtualListStats`/`UiVirtualListRange`、`CORE47_METRICS` 与三档一致指纹留存 | `CORE47-20261225-R19-WAVEB-06`、`overall_fp=697f2f21b3c74377` | 通过 | 无 |
| 13 自动化回归 | 文档检查、`nova_runtime_ui_components_tests`、`nova_runtime_2d_tests`、`nova_wave_integration_tests` 与 WASM32 `verify.py` | `CORE47-20261225-R19-WAVEB-06`：`verify.py` 三档 `25/25` `6,863` 检查（exit `0`）、MSVC 3 套件（exit `0`）、`probe_r19.exe`（exit `0`）、`check_docs.py`（exit `0`） | 通过 | 无 |
| 14 兼容 | ADR-0012 零 STL / 零 RmlUi 公共头边界、`/W4 /WX /GR- /EHs-c-`、`-Wall -Wextra -Werror` | `tests/ui_window_stack/verify.py` `-H` 公共头闭包检查通过；MSVC Release 与 Emscripten WASM32 三档 0 警告编译通过 | 通过 | 无 |
| 15 独立复核 | 由实现者以外的复核人核对 Round 19 Wave B 差异、G-01..G-04 闭合与全量回归证据 | 待 `@rev-r19-c` 独立复核 | 未测 | 负责人：`@rev-r19-c`；复测条件：审阅本报告并复跑 `verify.py` / MSVC 套件与 `check_docs.py` |

### 独立复核结论（待填写）

- 复核人：待 `@rev-r19-c` 填写
- 日期：待填写
- 复核意见 / 分歧 / N/A 确认：待填写
