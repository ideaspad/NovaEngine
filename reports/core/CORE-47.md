# CORE-47 任务证据记录：虚拟列表快速滚动、嵌套滚动、删项复用、陈旧异步行隔离与焦点/峰值实测验证

按 [核心验收矩阵 CORE-47](../../docs/engineering/CORE_ACCEPTANCE.md#core-47)、[证据模板](../../docs/templates/EVIDENCE.md) 与 [研发交付与验收标准](../../docs/engineering/DEFINITION_OF_DONE.md) 归集本轮实测、回归扩展、反例复现与零 STL C++20 探针证据。本任务独占写集严格限定为 `reports/core/CORE-47.md` 与 `engine/runtime_2d/tests/test_runtime_ui_components.cpp`（未修改受 `high20-audio`/`high20-lead` `Review` 锁占用的 `engine/ui/` 及其他源码）。

> **结论摘要**：**PARTIAL PASS / BLOCKED（10,000 项虚拟列表快速滚动、有界 16 行 RmlUi DOM 节点池、纯控制器稳态 0 分配、RmlUi `UiSystem::ProcessPointerWheel` 嵌套滚动隔离、删项/插入与行节点复用、消费端 `(poolSlot, itemIndex, itemKey)` 守卫下跨快滚复用与删项同索引复用的陈旧异步结果隔离、`RemoveWindowElement` 焦点自动回落与全链路 0 泄漏全部实测通过；另通过仓外零 STL 复现器 `probe_core47.cpp` 确证 2 项 P1 + 2 项 P2 位于受锁/写集外源码中的真实缺口 G-01..G-04，需解冻后修复再复测关闭）。**
> - **已实测通过**：
>   - 仓内增强回归目标 `nova_runtime_ui_components_tests.exe`（MSVC x64 Release，含新增零 STL Section 8 CORE-47 检查）：**退出码 0**，`CORE47_METRICS domNodes=18 rowPool=16 peakActiveSlots=14 rebinds=4119 preserved=830 modelWrites=890 peakHeapBytes=10321828 nestedInnerMax=470.0 nestedOuter=220.0`，`PASS runtime_ui_components ... 0 leaks`。
>   - 仓外零 STL 专项探针与缺陷复现器 `%TEMP%\nova-core-47\probe_core47.exe`：**4,494/4,494 断言通过、0 失败、0 泄漏**（`peakBytes=13,154,297 B`, `peakCount=385`, `activeBytes=0`, `activeCount=0`, `invalidDealloc=0`）；1,001 次 10,000 项快滚中 DOM 节点恒定 `19->19`（`16` 个按钮行）、`peakSlots=14/16`、`slotRecycles=11,285`、`slotPreserved=2,610`、`modelWrites=1,601`、200 步纯控制器快滚 `pureScrollAllocDelta=0 B`、1,000 步滚动前后峰值堆 `10,538,054 B -> 10,538,054 B`（零增长）。
> - **诚实保留缺口（受锁/写集外，仓外可重复复现，未改主源码）**：
>   - **G-01（P1）**：`Runtime2DApp::FeedWheel`（[runtime_app_input.cpp](../../engine/runtime_2d/runtime_app_input.cpp#L385-L406)）从未将滚轮事件路由至 `UiWindowStack` 或 `UiSystem::ProcessPointerWheel`（且 [ui_window_stack.hpp](../../engine/ui/window_stack/ui_window_stack.hpp) 无 `ProcessPointerWheel` 入口），导致经正式宿主 `FeedWheel` 驱动的 Overlay 与 Modal 嵌套滚动窗口滚动量均为 `0.0`。
>   - **G-03（P1）**：`UiWindowStack::SetWindowElementVisible(..., false)`（[ui_window_stack.cpp](../../engine/ui/window_stack/ui_window_stack.cpp#L7418-L7468)）隐藏当前获焦行节点（如回收池行置为 `display: none`）时未取消指针捕获且未重算焦点，导致 `GetFocusedElementId()` 滞留在不可见且非命中目标的隐藏元素（`hideFocus="row_btn_4"(hitTarget=0)`）；对比 `RemoveWindowElement` 已能正确自动回落至有效行 `"row_btn_0"`。
>   - **G-02（P2）**：`UiVirtualizedListController::NotifyItemsRemoved`（[rmlui_data_model.cpp](../../engine/ui/rmlui_data_model.cpp#L1351-L1356)）在列表缩容停用尾槽时仅置 `b.active = false`，未清零 `b.itemIndex`/`b.itemKey`/`b.selected`/`b.offsetPx`（与 `RecomputeWindow` 滚出停用路径 [rmlui_data_model.cpp](../../engine/ui/rmlui_data_model.cpp#L1022-L1030) 不一致），导致原始 `GetPoolBindings()[9]` 残留 `idx=9,sel=1,key=110009`（DataModel 与 DOM 文本镜像正常清空）。
>   - **G-04（P2）**：`UiVirtualizedListController`（[ui_dom.hpp](../../engine/ui/ui_dom.hpp#L481-L591)）尚无引擎内置逐槽 `bindGeneration` 与异步行回写票据接口（陈旧异步隔离依赖消费端按 `(poolSlot, itemIndex, itemKey)` + `revision` 校验后再 `InvalidateItem`/`SyncDataModel`）；且 `UiSystem` 缺少 `DestroyDataModel`，同一 `UiContext` 销毁 `UiVirtualizedListController` 后复用同名 `modelName` 重绑返回 `ErrorCode::AlreadyExists`（脚本侧经 `UiWindowStack::EnsureDataModel` 复用正常）。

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

---

## 核心验收项与实测指标汇总

| 验收维度 | 测试入口与样本 | 实测观测与量化指标 | 判定 |
| --- | --- | --- | --- |
| 1. 长列表快速滚动与有界池 | `nova_runtime_ui_components_tests` (Sec 5c, 8a) + `probe_core47` (Case 1) | 10,000 项列表（`320px` 视口、`32px` 行高、`overscan=2`、`poolCap=16`）：1,001 步快滚后实际 RmlUi DOM 节点恒定 `19->19`（含 `16` 个行按钮；回归用例 `18` 节点/`16` 行按钮），活跃槽 `14`、峰值活跃槽 `14 <= 16`；重绑次数 `slotRecycles = 11,285`（回归 `4,119`）、模块化槽保留命中 `slotPreservedHits = 2,610`（回归 `830`）、差量 DataModel 写入 `1,601`（回归 `890`）；200 步纯控制器快滚堆分配 `0 B`，1,000 步快滚前后峰值堆 `10,538,054 B -> 10,538,054 B`（零增长）；`NaN`/`±Inf`/越界索引全部拒载且 `revision` 不变 | 通过 |
| 2. 嵌套滚动交互 | `nova_runtime_ui_components_tests` (Sec 8d) + `probe_core47` (Case 2A, 2B) | **RmlUi/UiSystem 层（Case 2A）**：`#outer_scroll`（`320×220`）嵌套 `#inner_scroll`（`260×90`），悬停内层滚轮仅滚动内层（`inner=240.0, outer=0.0`），持续滚过内层底部后钳位并严格隔离（`inner=470.0, outer=0.0`）；悬停外层非内层区滚轮仅滚动外层（`inner=40.0, outer=240.0`）；`Set/GetWindowElementScroll` 独立读写有效且拒绝 `NaN`/`Inf`。<br>**Runtime2DApp 正式入口（Case 2B）**：经 `Runtime2DApp::FeedWheel` 向 Overlay 与 Modal 嵌套滚动窗口投递滚轮，实测 `overlay(inner=0.0,outer=0.0)`、`modal(inner=0.0,outer=0.0)`（**缺陷 G-01**） | 部分通过（底层 RmlUi 通过；正式 `FeedWheel` 存在 **G-01**） |
| 3. 删项后节点复用 | `nova_runtime_ui_components_tests` (Sec 8c) + `probe_core47` (Case 3) | 视口前删 3 项：`selectedItemIndex` 从 `5005 -> 5002`、`selectedItemKey` 保持不变，可见池槽即时重绑；删选中项清空为 `-1` 并可重选相邻项；尾删 100 项滚动自动钳位至 `maxScrollOffsetPx`；全删归零（`activeSlotCount=0`）后重插恢复正常；缩容时 DataModel 与 DOM 停用槽文本清为空串。另检出原始 `GetPoolBindings()` 停用尾槽残留元数据（**缺口 G-02**） | 部分通过（核心复用与 DOM/DataModel 正确；原始槽结构存在 **G-02**） |
| 4. 旧异步/代次结果隔离 | `nova_runtime_ui_components_tests` (Sec 8b) + `probe_core47` (Case 4) | (A) 快滚复用同槽：原第 2 项（`poolSlot=2`）跳至第 5000 行使第 5010 项（`5010 % 16 == 2`）复用 `poolSlot=2`，旧异步结果被拒（`staleFastRejected=1`），DOM `#row_btn_2` 保持 `Item#5010` 零污染。<br>(B) 删项平移同槽同索引：删除第 5010 项后第 5011 项平移入同索引 `5010` 且同槽 `2`，旧异步结果（同槽同索引但旧 `itemKey`）被拒（`staleDeleteSameIndexRejected=1`），新异步结果成功写入（`freshAccepted=1`, `Item#5011[k=105011]:LOADED_5011_OK`）。<br>另核查引擎尚未内置逐槽 `bindGeneration`/异步回写 API 及同上下文同名重绑限制（**缺口 G-04**） | 部分通过（消费端 key+slot 守卫隔离实测通过；引擎内置票据见 **G-04**） |
| 5. 焦点指向有效项 | `nova_runtime_ui_components_tests` (Sec 8c) + `probe_core47` (Case 3F) | 删除当前获焦 DOM 行 `RemoveWindowElement("vlist_win", "row_btn_3")` 后，`UiWindowStack` 自动将焦点回落至有效可命中行 `"row_btn_0"`（`valid=1`）。**但**通过 `SetWindowElementVisible("vlist_win", "row_btn_4", false)` 隐藏当前获焦行节点时，焦点滞留在已隐藏且非命中目标的 `"row_btn_4"`（`hitTarget=0`，**缺陷 G-03**） | 部分通过（删节点自动回落通过；隐藏节点存在 **G-03**） |
| 6. 峰值内存与零泄漏 | `nova_runtime_ui_components_tests` (Sec 8) + `probe_core47` (Summary) | 增强回归峰值堆 `10,321,828 B`，探针总峰值堆 `13,154,297 B`（`peakCount=385`），纯控制器快滚分配增量 `0 B`，全过程结束 `ActiveCount=0`、`ActiveBytes=0`、`InvalidDeallocationCount=0`、RHI `liveResources=0` | 通过 |

---

## 本轮发现的工程缺口（源码核查 + 仓外最小可复现证据）

因 `engine/ui/` 处于 `high20-audio`/`high20-lead` `Review` 锁，且 `engine/runtime_2d/runtime_app_input.cpp` 不在本任务独占写集内，本任务严格未改动上述文件，已全部在 `%TEMP%\nova-core-47\probe_core47.cpp` 中完成最小可复现留档：

1. **G-01（P1 · `Runtime2DApp::FeedWheel` 未路由滚轮事件到 UI 窗口栈与嵌套滚动容器）**
   - **出处**：[engine/runtime_2d/runtime_app_input.cpp](../../engine/runtime_2d/runtime_app_input.cpp#L385-L406)（`Runtime2DApp::FeedWheel`）及 [engine/ui/window_stack/ui_window_stack.hpp](../../engine/ui/window_stack/ui_window_stack.hpp#L555-L584)（缺失 `UiWindowStack::ProcessPointerWheel`）。
   - **根因**：`Runtime2DApp::FeedWheel` 仅在 `HasActiveModalBarrier()` 时直接返回 `Success()` 吞掉滚轮（连 Modal 窗口自身也收不到滚轮），非 Modal 状态下直接把滚轮发给玩法输入 `m_impl->input.FeedWheel(...)`，从未对命中的 UI 窗口（Overlay 或 Modal）调用 `UiSystem::ProcessPointerWheel`。
   - **最小复现与实测**：`probe_core47.cpp` Case 2B 在活跃 `Runtime2DApp` 中推入含 `#outer_scroll` > `#inner_scroll` 的 Overlay 与 Modal 窗口，将指针移至 `#inner_scroll` 中心并投递 5 次 `FeedWheel(0, 3, ...)`，实测输出：`CASE2B_RUNTIME_FEEDWHEEL overlay(inner=0.0,outer=0.0) modal(inner=0.0,outer=0.0) G01_wheelNotRoutedToUi=1`。
   - **修复与复测条件**：在 `UiWindowStack` 新增屏障感知的 `ProcessPointerWheel(x, y, deltaX, deltaY, modifiers, sequence)`（先命中可交互窗口并更新 hover 链再转发 `ProcessMouseWheel`，Modal 屏障下仅允许屏障及以上窗口滚动、阻断穿透到玩法），并接入 `Runtime2DApp::FeedWheel`；修复后复跑 `probe_core47.exe` 应观测 `overlay(inner>0, outer==0)`、`modal(inner>0, outer==0)` 且 `G01_wheelNotRoutedToUi=0`。

2. **G-03（P1 · `UiWindowStack::SetWindowElementVisible(..., false)` 隐藏获焦行节点时不迁移焦点）**
   - **出处**：[engine/ui/window_stack/ui_window_stack.cpp](../../engine/ui/window_stack/ui_window_stack.cpp#L7418-L7468)（对比同文件 `RemoveWindowElement` 第 [7696–7717](../../engine/ui/window_stack/ui_window_stack.cpp#L7696-L7717) 行）。
   - **根因**：虚拟列表采用固定池行节点复用模型，当数据缩容或行失活时常将闲置池节点设为不可见（`display: none`）。`SetWindowElementVisible(winId, elId, false)` 仅设置 `Display::None` 并更新文档，未检查被隐藏元素（或其后代）是否为当前获焦或指针捕获目标，导致焦点悬空停留在不可见节点上。
   - **最小复现与实测**：`probe_core47.cpp` Case 3F 聚焦 `"row_btn_4"` 后调用 `SetWindowElementVisible("vlist_win", "row_btn_4", false)`，实测输出：`hideFocus="row_btn_4"(hitTarget=0) G03_focusStuckOnHidden=1`。
   - **修复与复测条件**：在 `SetWindowElementVisible(..., false)` 中仿照 `RemoveWindowElement` 检测当前焦点/指针捕获是否位于 `el` 或其子树内；若是则取消捕获并调用 `ResolveFocusTarget(ws, true)` + `ApplyFocusToWindow(...)`。修复后复跑 `probe_core47.exe` 应观测 `G03_focusStuckOnHidden=0` 且新焦点满足 `IsWindowElementHitTarget == true`。

3. **G-02（P2 · `UiVirtualizedListController::NotifyItemsRemoved` 停用尾槽时未清空原始 `UiVirtualListRowBinding` 字段）**
   - **出处**：[engine/ui/rmlui_data_model.cpp](../../engine/ui/rmlui_data_model.cpp#L1351-L1356)（对比 `RecomputeWindow` 停用循环第 [1022–1030](../../engine/ui/rmlui_data_model.cpp#L1022-L1030) 行）。
   - **根因**：`NotifyItemsRemoved` 先置 `poolBindings[s].active = false`，随后 `RecomputeWindow` 的 Loop 1 判断 `if (!stillInWindow && b.active)` 被跳过，导致缩容后不再使用的尾槽虽 `active == false`（且 DataModel 镜像正确写出 `active=false, index=-1, selected=false, text=""`），但原始 `GetPoolBindings()[s]` 仍保留旧 `itemIndex`/`itemKey`/`selected`/`offsetPx`。
   - **最小复现与实测**：`probe_core47.cpp` Case 3E（10 项选中第 9 项后删除第 5 项缩容至 9 项），实测输出：`G02_inactiveSlotResidual=1(idx=9,sel=1,key=110009)`。
   - **修复与复测条件**：在 `NotifyItemsRemoved`（及 `NotifyItemsInserted`）停用槽位时同步清零 `selected`/`isOverscan`/`itemIndex`/`itemKey`/`offsetPx`，复测 `G02_inactiveSlotResidual=0`。

4. **G-04（P2 · 虚拟列表缺少内置逐槽代次/异步行回写接口，且同上下文销毁重绑同名 DataModel 报 `AlreadyExists`）**
   - **出处**：[engine/ui/ui_dom.hpp](../../engine/ui/ui_dom.hpp#L481-L591)（`UiVirtualListRowBinding` / `UiVirtualizedListController`）与 [engine/ui/rmlui_data_model.cpp](../../engine/ui/rmlui_data_model.cpp#L559-L561)（`UiSystem::CreateDataModel` 无对应 `DestroyDataModel`）。
   - **实测观测**：`probe_core47.cpp` Case 4C 实测销毁 `UiVirtualizedListController` 后于同一 `UiContext` 以同名 `"vlist10k"` 重绑返回 `ErrorCode::AlreadyExists`（`G04_rebindSameModelErr=3(alreadyExists=1)`）；同时引擎未提供内置单槽 `slotGeneration` / `CommitAsyncRowResult` 接口，当前依赖调用方用 `(poolSlot, itemIndex, itemKey)` + `revision` 校验后再调用 `InvalidateItem`/`SyncDataModel`。
   - **修复与复测条件**：在 `UiVirtualListRowBinding` 增加单调递增的 `slotGeneration`（每次复用/清空递增）并提供 `TryInvalidateBoundItem(poolSlot, slotGeneration, itemKey)` 或票据校验接口；按需补齐 `UiSystem::RemoveDataModel` 或允许 `BindToDataModel` 安全重用/重绑既有模型。

---

## 分项判定与独立复核

按 [十五项验收检查](../../docs/engineering/DEFINITION_OF_DONE.md) 逐项记录：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | --- | --- |
| 01 功能 | `CORE-47` / `C15-01` / `PRD-003`：10,000 项快滚、嵌套滚动、删项复用、陈旧异步隔离、焦点有效 | `CORE47-20261224-REG-02`（退出码 `0`，新增 Sec 8 全通过）与 `CORE47-20261224-PROBE-03`（`4,494/4,494` 通过，确证 `G-01..G-04`） | **部分通过** | 缺口：**G-01**（`FeedWheel` 未进 UI）、**G-03**（隐藏获焦行焦点滞留）、**G-02/G-04**；负责人：`high20-lead`/`high20-audio` 解冻 `engine/ui/` 后由 `C15-01` 修复 |
| 02 边界 | `totalItemCount=10000` / `0` / 删至空再插、`poolCap=16`、超限池容量 `65`、`NaN`/`±Inf`、越界索引、内层触底钳位 | `CORE47-20261224-REG-02`（Sec 5c, 8a–8d）与 `CORE47-20261224-PROBE-03`（Case 1, 2A, 3C） | 通过 | 无 |
| 03 错误 | 非有限滚动/滚轮、越界 `ScrollToIndex`/`SelectIndex`、坏 `vlist.*` 脚本批事务回滚 | `CORE47-20261224-REG-02`（`InvalidArgument` 拒载且 `revision` 不变、NaN 脚本事务整体回滚）与 `CORE47-20261224-PROBE-03` | 通过 | 无 |
| 04 恢复 | 非法滚动/事务回滚后原状态保留且下一步成功；列表删空归零后重插恢复；删焦节点自动转移焦点 | `CORE47-20261224-REG-02`（Sec 5c, 8c）与 `CORE47-20261224-PROBE-03`（Case 3） | **部分通过** | 隐藏获焦行未迁移焦点（**G-03**）；同上下文同名模型重绑报 `AlreadyExists`（**G-04**） |
| 05 生命周期 | 创建、绑定、世界重启（`Restart()`）自动清理、销毁与完整 `Shutdown()` 零残留 | `CORE47-20261224-REG-02`（Sec 6, 8）与 `CORE47-20261224-PROBE-03`（`liveResources=0`） | 通过 | 同上下文无重启销毁重绑同名 `modelName` 见 **G-04** |
| 06 内存 | 稳态快滚零堆分配、有界池恒定内存、峰值计量、退出零泄漏/零非法释放 | `CORE47-20261224-REG-02`（`peakHeapBytes=10,321,828 B`, 100 步纯滚动 `0` 分配, `0 leaks`）与 `CORE47-20261224-PROBE-03`（`peakBytes=13,154,297 B`, 200 步纯滚动 `pureScrollAllocDelta=0`, `ActiveCount=0`, `ActiveBytes=0`, `InvalidDeallocationCount=0`） | 通过 | 无 |
| 07 并发 | UI 所属线程单线程调用契约 + 异步工作结果回到 UI 线程后的陈旧票据隔离 | `CORE47-20261224-REG-02`（Sec 8b）与 `CORE47-20261224-PROBE-03`（Case 4A/4B 跨快滚与删项同索引陈旧结果均拒写） | **部分通过** | 当前仅消费端守卫验证通过，引擎尚未内置多线程安全/逐槽代次异步回写 API（见 **G-04**） |
| 08 性能 | 10,000 项 1,000+ 次快滚下可见 DOM 节点数（`18/19`）、重绑次数（`4,119`/`11,285`）、保留命中（`830`/`2,610`）、峰值堆（`10.3–13.2 MiB`）与 0 分配 | `CORE47-20261224-REG-02` 与 `CORE47-20261224-PROBE-03` | 通过 | 仅无头 `NullDevice` CPU/内存计量；真实 GPU 帧耗时与长稳未测 |
| 09 跨端 | Windows x64 MSVC 实测；WASM/Web、Android、iOS 跨端覆盖 | 已测 Windows x64 MSVC 19.44 Release；未测 Emscripten WASM32、Android、iOS 与移动浏览器触控滚动 | 未测 | 缺口：WASM32、Android、iOS 跨端复测；复测条件：补齐各端构建并执行同回归 |
| 10 正式集成 | `Runtime2DApp`（脚本 `vlist.*` + C++ 门面 + `FeedWheel`）、`UiWindowStack`、`UiSystem` 正式路径 | `CORE47-20261224-REG-02`（脚本 `vlist.*` 与 C++ 门面通过）与 `CORE47-20261224-PROBE-03`（Case 2B 复现 `FeedWheel` 未进 UI） | **失败** | 缺口：**G-01**（`Runtime2DApp::FeedWheel` 未路由滚轮到 UI，Overlay/Modal 滚轮均为 `0.0`）；修复后复跑 Case 2B 通过方可晋级 |
| 11 真实制品 | 冻结基线 `b5680c0`、工具链版本、锁定 RmlUi `58c75153`、完整构建命令与 3 份制品 SHA-256 | 轮次 1–3 均在仓外 `%TEMP%\nova-core-47\` 编译实跑，SHA-256 已全部登记 | 通过 | 覆盖原生开发/测试制品；正式游戏 Web/移动导出包另验 |
| 12 可观测性 | 结构化统计 `UiVirtualListStats`/`UiVirtualListRange`、`CORE47_METRICS` 与完整原始日志留存 | `%TEMP%\nova-core-47\runtime_ui_components.log`、`%TEMP%\nova-core-47\probe_core47.log` | 通过 | 无 |
| 13 自动化回归 | 文档检查、脚本单测与增强后 `nova_runtime_ui_components_tests` 及 `probe_core47` | `nova_runtime_ui_components_tests.exe`（exit `0`）、`probe_core47.exe`（4,494/4,494, exit `0`）；`python -B scripts/check_docs.py`（`OK 211 documents`, exit `0`）；`python -B -m unittest discover -s scripts -p "test_*.py"`（`NOVA_SCRIPT_TEST_WORKERS=4`, `NOVA_SCRIPT_TEST_OVERLAP=1`, `122/122 OK`, `14.530s`, exit `0`） | 通过 | 无 |
| 14 兼容 | ADR-0012 零 STL 边界、`/W4 /WX /GR- /EHs-c-`、公共 API/ABI 零破坏 | 仅修改测试与证据文件，零公共头/ABI 变更；`test_runtime_ui_components.cpp` 与 `probe_core47.cpp` 严格零 STL 编译通过 | 通过 | 无 |
| 15 独立复核 | 由实现者以外的复核人核对差异、原始指标、`G-01..G-04` 复现与判定 | 待 `@rev-r3-ui` 独立复核 | 未测 | 负责人：`@rev-r3-ui`；复测条件：审阅本报告、核对 `test_runtime_ui_components.cpp` 改动与 `G-01..G-04` 源码出处及复现结论 |

### 独立复核结论（待填写）

- 复核人：待 `@rev-r3-ui` 填写
- 日期：待填写
- 复核意见 / 分歧 / N/A 确认：待填写
