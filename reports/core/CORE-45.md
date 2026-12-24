# CORE-45 任务证据记录：UI 布局、屏幕旋转/DPI/安全区适配、裁剪与命中同步及拒绝回滚实测验证

按 [核心验收矩阵 CORE-45](../../docs/engineering/CORE_ACCEPTANCE.md#core-45)、[证据模板](../../docs/templates/EVIDENCE.md) 与 [研发交付与验收标准](../../docs/engineering/DEFINITION_OF_DONE.md) 归集本轮实测、反例、故障注入与仓外零 STL C++20 探针证据。本任务独占写集严格限定为 `reports/core/CORE-45.md`（零修改 `engine/ui/`、`engine/runtime_2d/runtime_ui_transaction.cpp`、`tests/harden_ui_layout/` 及任何其他仓内源码，完整保留 2026-12-21 `high20-*` 历史 `Review` 锁）。

> **结论摘要**：**PASS（核心验收项全部实测通过、0 泄漏；另如实留档 2 项受锁源码侧 P2 契约细节 G-01 / G-02，及跨端真机未覆盖边界 G-03）。**
> - **已实测通过**：
>   - `tests/harden_ui_layout/verify.py`（Emscripten WASM32，仓外 `%TEMP%\nova-core-45\ul`）：**6/6 套件、3,382/3,382 断言通过、0 失败、`allocs=5982/5982`、0 泄漏、`overall_fp=b2993c58fe756464`**，Node 复跑 100% 确定性一致，`-H` 零 STL/RmlUi 包含闭包与零 FreeType/LunaSVG/rlottie 审计全通过。
>   - `tests/ui/verify.py`（Emscripten WASM32，仓外 `%TEMP%\nova-core-45\ui_wasm`）：**18/18 单元通过**（含 `TestContextViewport`、`TestGEOM02`、`TestViewportLayoutRetry`、`TestMenuLayoutRetry`、`UI-01..03`、`GEOM-01..03`、`FONT-01..06`、`MODEL-01..04`、`HUD-01..02`），`G11-CORE/HUD`、`C15-ATLAS/LOCALE/SERVER/COST`（64 KiB 栈 + `-sSTACK_OVERFLOW_CHECK=2`）与 **4/4 公共头** 零 STL/RmlUi/Win32 纯度全通过，**0 失败、0 泄漏**。
>   - `engine/runtime_2d` MSVC x64（仓外 `%TEMP%\nova-core-45\r2d_msvc`）：`nova_runtime_2d_tests.exe` **35/35 进程内套件全通过**（含 `TestC2203PalLifecycleAndCameraSafeArea` 与 `TestC11SafeHudReflow` 安全区拒绝、捕获取消、分数安全区 `ceil/floor` 重排与 `InsetAll` 跨比例输入）+ `nova_runtime_gameplay_w10_tests.exe` **ALL PASSED**（覆盖 `StageDisplayMetrics`/`CommitDisplayMetrics`/`RollbackDisplayMetrics`），**0 失败、0 泄漏**。
>   - 仓外零 STL C++20 专项探针 `%TEMP%\nova-core-45\probe_core45.cpp`（`/W4 /WX /EHs-c- /GR-`）：**4/4 套件、352/352 断言通过、0 失败、0 堆泄漏、0 RHI 纹理/缓冲泄漏**，逐项实测旋转（横/竖/横右）、DPI（`1.0`/`1.5`/`2.0`/`3.0` 截顶 `maxDpr=2.0`）与安全区变化同步更新布局、裁剪（`scissorRect` 与世界画布 0 泄漏）及命中（含溢出裁剪尾部拒点），以及非法布局/坏样式/瞬态字形测量失败拒绝与恢复后点击精确落回实际绘制控件。
> - **如实留档的受锁源码 P2 细节与范围边界（未改源码）**：
>   - **G-01（P2）**：原始 `UiSystem::SetContextViewport` + 失败 `UpdateViewportLayout` 在瞬态字形测量失败时安全门禁输入与绘制（`inputEnabled=0`、`RenderContext` 拒绘 0 项），但 `ctx->width/height/dpr/viewport` 在 `UpdateViewportLayout` 失败前已被覆写，导致裸 `UiSystem::CaptureDomSnapshot` 暴露候选尺寸直至调用方显式回滚；正式消费者 `Runtime2DApp::UpdateSurface` 已内置完整回滚（回滚失败则进世界隔离）。
>   - **G-02（P2）**：`Runtime2DAppImpl::ApplyUiViewport`（[runtime_app_render.cpp](../../engine/runtime_2d/runtime_app_render.cpp#L1145-L1164)）向 `UiSystem::SetContextViewport` 透传未截顶的 `metrics.rawDpr` 而非 `adapter.Layout().effectiveDpr`（`rawDpr > maxDpr` 时 `dp` 单位按 `rawDpr` 缩放而帧缓冲按 `effectiveDpr` 截顶）。
>   - **G-03（范围声明）**：本轮实测基于 Windows x64（`NullDevice` + `Graphics2D`）与 Emscripten WASM32（Node `v26.13.0` + `NullDevice`），不含物理 GPU 截帧回读（D3D12/WebGL2/GLES3/Vulkan/Metal）及 Android/iOS/移动浏览器真机旋转实跑，不得外推。领域 `15 UI` 维持 `L3`。

---

## 任务与预登记

| 项目 | 填写一次，变更时保留旧版本 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) 领域 `15 UI`（当前 `L3`）与关联领域 `11 Camera2D`（当前 `L3`）；主责 `CORE-45` / `C15-01`（`TASK-009-08`）；关联 `C11-01`、`C16-01`、`C22-03`、`GEOM-02`、`UI-02/03`；需求 `PRD-003`、`PRD-005`（[PRD](../../docs/product/PRD.md)）；台账 [core-work.md](../../specs/core-work.md)、[009-industrial/work.md](../../specs/009-industrial/work.md)；基线修订 `b5680c0e1092a132e6ebf3dfdaf44946073f4f49`（`b5680c0`）；Claim owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`；前次记录 [tests/harden_ui_layout/evidence.md](../../tests/harden_ui_layout/evidence.md)、[tests/ui/evidence.md](../../tests/ui/evidence.md) |
| 验收范围 | 交付物：`reports/core/CORE-45.md`（纯验收实测与证据报告，零仓内源码修改）及仓外零 STL C++20 专项探针 `%TEMP%\nova-core-45\probe_core45.cpp`。正式消费者：`UiSystem`（[rmlui_bridge.cpp](../../engine/ui/rmlui_bridge.cpp)、[rmlui_render_bridge.cpp](../../engine/ui/rmlui_render_bridge.cpp)）、`UiWindowStack`（[ui_window_stack.cpp](../../engine/ui/window_stack/ui_window_stack.cpp)）、`camera::ScreenAdapter`（[screen_adapter.cpp](../../engine/camera/2d/screen_adapter.cpp)）与 `Runtime2DApp`（[runtime_app_render.cpp](../../engine/runtime_2d/runtime_app_render.cpp)、[runtime_app.cpp](../../engine/runtime_2d/runtime_app.cpp)）。适用目标：Emscripten wasm32（Node `v26.13.0` + `NullDevice` + `Graphics2D`）、Windows x64 MSVC `19.44`（RmlUi 6.1 + `NullDevice` + `Graphics2D`）。排除/未测范围：物理 Android（GLES3/Vulkan 真机）、iOS（Metal 真机）、移动真机浏览器及真实物理 GPU 像素回读 |
| 预期 | 1. **旋转、DPI 与安全区同步更新布局/裁剪/命中**：横屏（`800×480`）↔ 竖屏（`480×800`）↔ 横右（`960×540`）、DPR（`1.0`/`1.5`/`2.0`/`3.0` 配合 `maxDpr=2.0`）与对称/非对称/分数安全区（`WorldFullBleed_UIInset`、`InsetAll`）变化后，`GetElementRect`、`CaptureDomSnapshot`、`UiDrawRecord` 实际绘制平移与 `overflow: hidden` 裁剪矩形 `scissorRect` 同步更新（误差 `<=0.05 px`），`Graphics2D::ClipStackDepth() == 0` 且不向世界画布泄漏裁剪态；可见控件命中触发准确动作，溢出裁剪尾部与旧布局残留坐标均不误触发。<br>2. **布局拒绝保留旧快照**：非法视口尺寸/DPR/越界安全区、畸形 RCSS/RML、非法 `SetSafeAreaInsets`/`UpdateSurface`/`StageAndCommitDisplayMetrics`、显式 `RollbackDisplayMetrics` 与设备丢失提交均拒绝并完整保留旧快照、`layoutVersion`/`SurfaceVersion`、`ColorTexture` 与持握指针捕获；裸 `UiSystem::UpdateViewportLayout` 瞬态字形测量失败门禁输入与绘制，经回滚后恢复旧快照。<br>3. **恢复后点击落在绘制控件上且零泄漏**：旋转/安全区提交即刻取消进行中捕获（旧坐标晚到抬起 0 误触）；故障清除并恢复后，首次鼠标与触控点击精准命中新绘制控件且仅生效一次；退出后 `HeapAllocator` 活跃计数/字节/非法释放全为 `0`，`NullDevice` 活跃纹理与缓冲全为 `0` |
| 输入 | 冻结源码修订 `b5680c0e1092a132e6ebf3dfdaf44946073f4f49`，工作区源码零修改。锁定无补丁 RmlUi 6.1 提交 `58c751531f4c1a1eb2dc56f409b8e8a323a0c9ad`（`rmluiDirty=false`）。全部构建、缓存与探针输出隔离于 `%TEMP%\nova-core-45\`：<br>- `tests/harden_ui_layout/test_harden_ui_layout.cpp`：6 组加固套件 + 600 步确定性 `XorShift64` 状态机模糊测试（seed `0x2026121555494C59`）。<br>- `tests/ui/test_ui.cpp`：18 单元 + `G11-CORE/HUD` + `C15-ATLAS/LOCALE/SERVER/COST`（含 `TestContextViewport`、`TestGEOM02`、`TestViewportLayoutRetry`、`TestMenuLayoutRetry`）。<br>- `engine/runtime_2d/tests/test_runtime_2d.cpp` 与 `test_runtime_gameplay_w10.cpp`：完整 Runtime2D（`enableUi=true`）含 `TestC2203PalLifecycleAndCameraSafeArea`、`TestC11SafeHudReflow` 与 `DisplayMetrics` 事务。<br>- `%TEMP%\nova-core-45\probe_core45.cpp`（SHA-256 `1D66E167D101D894...`）：4 组确定性专项测试（352 项检查） |

---

## 运行与复测

### 轮次 1 — `tests/harden_ui_layout/verify.py`（Emscripten WASM32，必跑入口）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE45-20261224-HARDEN-UL-WASM-01`；执行者：`core-45`（`7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；主机：Windows 10 `10.0.19045` x64，Intel Core i9-13900K |
| 构建 | 基线 `b5680c0`（0 补丁）；Emscripten `3.1.56 (57b21b8fdcbe)`、CMake `4.5.1`、Ninja `1.13.2`、Node `v26.13.0`、锁定无补丁 RmlUi `58c751531f4c1a1eb2dc56f409b8e8a323a0c9ad`（`rmluiDirty=false`）；独立输出与 `EM_CACHE` 位于 `%TEMP%\nova-core-45\ul`。<br>制品 SHA-256：<br>- `harden_ui_layout.js` (`71,813 B`): `1A25BD1566A77FCB27D219C0445B6FBB8B37C093899621475A9B9347CF2E946D`<br>- `harden_ui_layout.wasm` (`2,191,198 B`): `5B4066BB4F644D1BAD26A60315FC6BA79EF999A168D33F79D37D3E5589204DF5` |
| 环境 | Windows 10 `10.0.19045` x64 + Node `v26.13.0`（wasm32 无头运行时）；离线本地执行 |
| 执行 | 命令：`$env:NOVA_TOOLCHAIN_ROOT="C:\Users\admin\.nova_toolchains"; $env:EM_CONFIG="C:\Users\admin\.nova_toolchains\emsdk\.emscripten"; python -B tests/harden_ui_layout/verify.py --output "$env:TEMP\nova-core-45\ul"` → **退出码 0**（7m 40s，含独立冷 `EM_CACHE` 构建）：<br>- 自有测试 `-H` 包含闭包（无 RmlUi 路径）通过，零 RmlUi / 禁用 STL 头泄漏；<br>- `CMakeCache.txt`、`harden_ui_layout.map`（`15,297,598 B`）与 `librmlui.a`（`60,996` 符号行）审计通过，零 FreeType / LunaSVG / rlottie 符号；<br>- 6/6 套件与 Node 两次运行 100% 一致：`MODEL_BINDING_HARDEN` (`634`, `6bd06ebbcb979156`)、`ELEMENT_HANDLE_LIFECYCLE` (`49`, `5f444ae60fc40c4f`)、`GLYPH_CACHE_DIRTY_RECT_EVICTION` (`390`, `b5c469e57be2fff8`)、`TOFU_FALLBACK_HARDEN` (`61`, `ce8f7c56c078b9fd`)、`LOCALE_SWITCH_HIT_TEST_CAPTURE_FREEZE` (`183`, `20533da8494e5c54`)、`DETERMINISTIC_STATE_FUZZ` (`2065`, `44d9d5c9f1a08234`)；汇总：`HARDEN_UI_LAYOUT suites=6/6 checks=3382 failures=0 allocs=5982/5982 leaks=0 overall_fp=b2993c58fe756464`、`wasm repeat parity=100%` |
| 原始材料 | `%TEMP%\nova-core-45\ul\{verify_report.json,wasm_run_tests.log,wasm_run_tests_repeat.log,wasm_header_closure.log,wasm_rmlui_nm.log}` |

### 轮次 2 — `tests/ui/verify.py`（Emscripten WASM32，视口/裁剪/DPI/重排重试全回归）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE45-20261224-UI-WASM-01`；执行者：`core-45` |
| 构建 | 基线 `b5680c0`；Emscripten `3.1.56`、CMake `4.5.1`、Ninja `1.13.2`、Node `v26.13.0`、锁定 RmlUi `58c75153`（`rmluiDirty=false`）；默认 64 KiB 栈 + `-sSTACK_OVERFLOW_CHECK=2`；输出位于 `%TEMP%\nova-core-45\ui_wasm`。<br>制品 SHA-256：<br>- `nova_ui_tests.js` (`71,877 B`): `162101D6183FD179E1A19A507F5AB0674DFFF6CB6B0B54758920D6AEF173226B`<br>- `nova_ui_tests.wasm` (`2,356,409 B`): `879E1EFC7B0A16228B8CBB60A60FB16812DDC5FD9019E02D8FCAF69FC9983226` |
| 环境 | Windows 10 `10.0.19045` x64 + Node `v26.13.0`；离线本地执行 |
| 执行 | 命令：`$env:NOVA_TOOLCHAIN_ROOT="C:\Users\admin\.nova_toolchains"; $env:EM_CONFIG="C:\Users\admin\.nova_toolchains\emsdk\.emscripten"; python -B tests/ui/verify.py --output "$env:TEMP\nova-core-45\ui_wasm"` → **退出码 0**（5m 19s）：<br>- 4/4 公共头（`glyph_atlas.hpp`、`ui.hpp`、`ui_dom.hpp`、`ui_system.hpp`）无 RmlUi 路径独立 `-fsyntax-only -H` 通过，零 RmlUi/STL/Win32 泄漏；`nova_ui_tests.map`（`15,377,320 B`）与 `librmlui.a`（`60,996` 行）零 FreeType/SVG/Lottie；<br>- 运行输出：`C15_STACK bytes=65536`、`PASS G11-CORE`、`PASS G11-HUD pairs=20 hits=2`、`PASS C15-ATLAS`、`PASS C15-LOCALE ... surface=1 oldDOM=7 focus=1 hit=1 firstClicks=8 retry=1 retired=1`、`PASS C15-SERVER rollback=321`、`PASS C15-COST cells=500 frames_per_case=20`、`PASS UI-01..03`、`PASS GEOM-01..03`（含 `TestContextViewport`、`TestGEOM02 scissor_sets=1 xform_sets=1 world_clip_leak=0`、`TestViewportLayoutRetry`、`TestMenuLayoutRetry`）、`PASS FONT-01..06`、`PASS MODEL-01..04`、`PASS HUD-01..02`、`NOVA_UI_TESTS passed_units=18/18 failures=0` |
| 原始材料 | `%TEMP%\nova-core-45\ui_wasm\{verify_report.json,costs.json,costs.txt,wasm_run_tests.log}` |

### 轮次 3 — `engine/runtime_2d` MSVC x64 正式集成回归（含 `TestC2203PalLifecycleAndCameraSafeArea` 与 `TestC11SafeHudReflow`）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE45-20261224-R2D-MSVC-01`；执行者：`core-45` |
| 构建 | 基线 `b5680c0`；MSVC `19.44.35229.0`（VS 2022 `v17.14.44` x64，`D:\UnityBuildTools2022`）、CMake `4.5.1`、Ninja `1.13.2`、RmlUi `58c75153`；目录 `%TEMP%\nova-core-45\r2d_msvc`；开关 `-G Ninja -DCMAKE_BUILD_TYPE=Release -DNOVA_RUNTIME_2D_ENABLE_UI=ON -DNOVA_BUILD_RUNTIME_2D_TESTS=ON -DRMLUI_SOURCE_DIR=C:/Users/admin/.nova_toolchains/deps/rmlui-58c75153`。<br>制品 SHA-256：<br>- `nova_runtime_2d_tests.exe` (`7,670,272 B`): `82CC66E4007D21053F7450FA9367A3CFF01CA01CC3D030B0FC1F05F039573429`<br>- `nova_runtime_gameplay_w10_tests.exe` (`6,904,320 B`): `28B3F1FFD29439DA64285331560E34C89EAD6888B6814C1D059332413C48ECCC` |
| 环境 | Windows 10 `10.0.19045` x64；`NullDevice` + `Graphics2D` + 真实 RmlUi 6.1 HUD 与 `UiWindowStack`；离线执行 |
| 执行 | 1. `%TEMP%\nova-core-45\r2d_msvc\bin\nova_runtime_2d_tests.exe` → **退出码 0**（**35/35 进程内套件全通过**，无 daScript 2 项）：关键输出 `C11 rejected surface=1->1 captures=1`、`C11 bar=(8,26,784) action=(431,65)` → `C11 bar=(8,68,784) action=(431,107)` → `C11 bar=(105,68,655) action=(528,107)`、`C11 InsetAll host=(511,143) design=(574.67,62.67) scale=0.75`、`RUNTIME2D_SUITE TestC11SafeHudReflow`、`PASS: engine/runtime_2d test suite (0 failures)`。<br>2. `%TEMP%\nova-core-45\r2d_msvc\bin\nova_runtime_gameplay_w10_tests.exe` → **退出码 0**：`nova_runtime_gameplay_w10_tests: ALL PASSED (W10 + W12 + CORE-07, 0 leaks)`（覆盖 `StageDisplayMetrics`/`CommitDisplayMetrics`/`RollbackDisplayMetrics` 与非法安全区拒绝） |
| 原始材料 | `%TEMP%\nova-core-45\r2d_msvc_run.log`、`%TEMP%\nova-core-45\r2d_w10_run.log` |

### 轮次 4 — 仓外零 STL C++20 专项探针 `probe_core45.cpp`（4 套件 352 项检查）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE45-20261224-PROBE-01`；执行者：`core-45` |
| 构建 | 基线 `b5680c0`；MSVC `19.44.35229.0` x64；编译选项 `/nologo /MD /std:c++20 /O2 /W4 /WX /permissive- /utf-8 /GR- /EHs-c- /fp:precise /Zc:__cplusplus /DNOVA_RUNTIME2D_HAS_UI=1 /DNOVA_RUNTIME2D_HAS_AI_PROBE=1 /DNOVA_DIAG_PROFILE=1`（严格零 STL），链接轮次 3 静态库（`nova_runtime_2d.lib`、`nova_ui.lib`、`nova_camera_2d.lib`、`nova_renderer_2d.lib`、`nova_rhi.lib`、`nova_foundation.lib`、`rmlui.lib` 等）。<br>制品 SHA-256：<br>- `probe_core45.cpp` (`46,607 B`): `1D66E167D101D894C56C0F4A9CA93DCA907DD95015FBA249F7DFCA0D18D72112`<br>- `probe_core45.exe` (`6,940,672 B`): `EDBC6E3F99C19C20B20E0761209EDD380F99CB540BC37E4C6843C7C8E6370018` |
| 环境 | Windows 10 `10.0.19045` x64；`UiSystem` + `UiWindowStack` + `Runtime2DApp` + `camera::ScreenAdapter` + `Graphics2D` + `NullDevice` + 自定义零 STL `FaultableRasterizer` |
| 执行 | 运行 `%TEMP%\nova-core-45\probe_core45.exe` → **退出码 0**（**352/352 断言通过，0 失败，0 堆/RHI 泄漏**）：<br>- **Suite 1 (`SUITE1_UI_SYNC`, 146/146)**：4 组连续屏幕状态 `land_1x (800×480@1.0, safe 20,40,740,400)` → `land_2x (800×480@2.0)` → `port_1_5x_notch (480×800@1.5, safe 16,64,440,680)` → `port_1_5x_safe_shift (480×800@1.5, safe 32,96,408,620)`，每态实测 `dp` 按钮、`px` 右下角锚定按钮、`overflow: hidden` 裁剪区 `GetElementRect` / `CaptureDomSnapshot` / `UiDrawRecord` 平移与 `scissorRect` 全量同步，`ClipStackDepth()==0` 且后续世界矩形 `clipStateId==0`，溢出裁剪尾部点击 0 触发（`clippedTailEvents=0`），旧锚点坐标 0 误触，新绘制三控件命中 `hits=3`。<br>- **Suite 2 (`SUITE2_REJECTION_RECOVERY`, 65/65)**：(2A) 11 组非法 `SetContextViewport`（0/负尺寸、`0`/`-2`/`NaN`/`Inf` DPR、负/空/越界安全区）全部返回 `InvalidArgument` 并 100% 保留旧 `UiDomSnapshot`/`layoutVersion`/绘制/点击；(2B) 畸形 RCSS/缺失外链 RML 拒绝并保留旧快照；(2C) `font-size: 16dp` 切至 `480×800@2.0` 期间注入光栅器故障 → `UpdateViewportLayout` 返回 `InvalidState`，输入与渲染双门禁（`inputEnabled=0`、`RenderContext` 拒绘 `Items().IsEmpty()`），同时如实观测到裸 `UiSystem` 候选尺寸写入（`raw_ui_reject_snapshot w=480 h=800 dpr=2.00 inputEnabled=0 mutatedBeforeRollback=1`，见 G-01）；显式回滚至 State A 后点击即刻恢复，清故障切入 State B 后首次点击精准命中新绘制控件。<br>- **Suite 3 (`SUITE3_WINDOW_STACK_SYNC`, 40/40)**：`UiWindowStack` 持握 `#ws_ok` 期间执行横屏→竖屏 `480×800@2.0` + 安全区切换与 `OnSurfaceChanged(2)`，立即取消捕获（`pointerCaptureCancellations>=1`），旧坐标晚到抬起 0 触发；竖屏渲染 `scissorRect=(48,96,180,72)` 与绘制坐标同步，裁剪尾部点击 0 触发，可见区与新绘制 `#ws_ok` 点击准确触发 `902`/`901`。<br>- **Suite 4 (`SUITE4_RUNTIME2D_E2E`, 101/101)**：`Runtime2DApp` 正式链路验证非法 `SetSafeAreaInsets`/`UpdateSurface`/`StageAndCommitDisplayMetrics` 与显式 `RollbackDisplayMetrics` 保留旧 `SurfaceVersion`、`ColorTexture`、HUD 布局与持握捕获；横→竖 `480×800@2.0`（`fb=960×1600, effDpr=2.0`）→ 横右分数安全区 `{60,24,96.25,31.5}`（`ceil/floor` 整像素 `bar=(105,68,815)`）→ `InsetAll+Expand`（`rawDpr=3.0` 截顶 `effDpr=2.0`, `fb=1600×960`）→ 设备丢失回滚与 `RebindDevice` 恢复；每次提交均取消旧捕获、旧坐标不误触，鼠标与触控点击精准命中新绘制按钮且分数恰好 `+10` |
| 原始材料 | `%TEMP%\nova-core-45\probe_core45.cpp`、`%TEMP%\nova-core-45\probe_core45.log` |

---

## 核心验收项实测明细

| 验收维度 | 输入与测试入口 | 实测观测 | 判定 |
| --- | --- | --- | --- |
| 1. 旋转、DPI 与安全区同步更新布局、裁剪及命中 | `probe_core45` Suite 1/3/4 + `tests/ui` (`TestContextViewport`, `TestGEOM02`) + `nova_runtime_2d_tests` (`TestC11SafeHudReflow`) | 跨 4 组旋转/DPI/安全区切换：`btn_dp`（`dp` 单位随 DPR 同步缩放：`80×32` → `160×64` → `120×48`）、`btn_anchor`（`px` 随安全区右下角同步重排）、`clip_box` `scissorRect`（`40,120,100,40` → `60,200,200,80` → `46,184,150,60` → `62,216,150,60`）与 `UiDomSnapshot`/`UiDrawRecord` 逐像素同步；世界画布 `clipStateId==0` 无裁剪泄漏；溢出裁剪尾部点击 0 触发、旧坐标 0 误触、新控件命中率 100%；`Runtime2DApp` 分数安全区 `{60,24,96.25,31.5}` 按 `ceil/floor` 落于整像素安全区内 | 通过 |
| 2. 布局拒绝保留旧快照 | `probe_core45` Suite 2/4 + `tests/harden_ui_layout` (`ELEMENT_HANDLE_LIFECYCLE`, `LOCALE_SWITCH_HIT_TEST_CAPTURE_FREEZE`) + `tests/ui` (`TestViewportLayoutRetry`) + `nova_runtime_2d_tests` (`TestC11SafeHudReflow`) | 非法 `SetContextViewport`（11 负例）、畸形 RCSS/RML、非法 `SetSafeAreaInsets`/`UpdateSurface`/`StageAndCommitDisplayMetrics`、显式 `RollbackDisplayMetrics` 与设备丢失提交均拒绝，100% 保留旧 `UiDomSnapshot`/`layoutVersion`/`SurfaceVersion`/`ColorTexture` 与持握捕获；`Runtime2DApp::UpdateSurface` 在 UI 布局失败时自动执行 `ApplyUiViewport(screenAdapter)+UpdateViewportLayout` 回滚（裸 `UiSystem` 瞬态字形失败元数据变更留档见 G-01） | 通过（含 G-01 留档） |
| 3. 恢复后实际点击落在绘制控件上且零泄漏 | `probe_core45` Suite 1–4 + `tests/harden_ui_layout` (6/6, 3,382 checks) + `tests/ui` (18/18) + `nova_runtime_2d_tests` (35/35) | 旋转/安全区提交立即取消旧捕获（`pointerCaptureCancellations>=1`, 晚到抬起 0 触发）；故障恢复后 `UiDrawRecord` 实际绘制平移与控件 `hitRect` 误差 `<=0.05 px`，鼠标与触控点击准确命中绘制控件并仅触发一次动作；全 4 轮次均满足 `HeapAllocator ActiveCount==0 / ActiveBytes==0 / InvalidDeallocationCount==0` 且 `NullDevice LiveTextureCount==0 / LiveBufferCount==0` | 通过 |

---

## 本轮发现的工程细节与边界留档（未改受锁源码）

因 `engine/ui/`、`engine/runtime_2d/runtime_ui_transaction.cpp` 与 `tests/harden_ui_layout/` 处于 2026-12-21 `high20-*` 历史 `Review` 锁，本任务严格遵守独占写集未修改任何源码，以下观测如实留档供解冻后评估：

1. **G-01（P2 · 裸 `UiSystem::SetContextViewport` + 失败 `UpdateViewportLayout` 在调用方显式回滚前已覆写上下文视口元数据）**
   - **出处**：[engine/ui/rmlui_bridge.cpp](../../engine/ui/rmlui_bridge.cpp#L1827-L1875)（`SetContextViewport` 与 `ApplyPendingViewport`）、[engine/ui/rmlui_bridge.cpp](../../engine/ui/rmlui_bridge.cpp#L2259-L2267)（`UpdateViewportLayout`）。
   - **实测观测**：`probe_core45` Suite 2C 在 `800×480@1.0` 有效态向 `480×800@2.0` 切换并注入 `FaultableRasterizer` 瞬态故障时，`UpdateViewportLayout` 正确返回 `ErrorCode::InvalidState` 并门禁输入与绘制（`IsInputEnabled==false`、`RenderContext` 拒绘 0 项），但因 `SetContextViewport` 与 `ApplyPendingViewport` 在 `RunLayoutPass` 前已写入候选参数，`CaptureDomSnapshot` 观测到 `raw_ui_reject_snapshot w=480 h=800 dpr=2.00 inputEnabled=0 mutatedBeforeRollback=1`，需由调用方显式回滚（`SetContextViewport(old) + UpdateViewportLayout()`）。
   - **正式消费者现状**：正式入口 `Runtime2DApp::UpdateSurface`（[runtime_app_render.cpp](../../engine/runtime_2d/runtime_app_render.cpp#L3149-L3160)）在 `SurfaceCommit::Finish` 失败分支已实现显式回滚（若回滚亦失败则进入世界隔离）。若希望裸 `UiSystem::UpdateViewportLayout` 自身具备事务回滚语义，解冻后可在 `ApplyPendingViewport` 前暂存旧 `(width, height, dpr, viewport)` 并在失败时自动恢复。
2. **G-02（P2 · `Runtime2DAppImpl::ApplyUiViewport` 传入 `metrics.rawDpr` 而非截顶后的 `effectiveDpr`）**
   - **出处**：[engine/runtime_2d/runtime_app_render.cpp](../../engine/runtime_2d/runtime_app_render.cpp#L1145-L1164)。
   - **实测观测**：当 `rawDpr=3.0f` 且 `maxDpr=2.0f`（`probe_core45` Suite 4D）时，`camera::ScreenAdapter` 将 `effectiveDpr` 截顶为 `2.0f`（`framebufferSize=1600×960`），而 `ApplyUiViewport` 将 `metrics.rawDpr`（`3.0f`）传入 `uiSystem.SetContextViewport`。对于 `px` 布局（如默认 HUD）命中与绘制仍完全一致，但若工程 RCSS 使用 `dp` 单位且设备 `rawDpr > maxDpr`，UI 密度倍率与 `ScreenAdapter::effectiveDpr` 会存在差异。解冻后应按文档契约确认 `ApplyUiViewport` 应使用 `effectiveDpr` 还是 `rawDpr` 并补齐单测。
3. **G-03（跨端与物理 GPU 覆盖边界）**
   - 本轮全部执行位于 Windows x64（`NullDevice` + `Graphics2D`）与 Emscripten WASM32（Node `v26.13.0` + `NullDevice`），未在真实物理 GPU（Windows D3D12、桌面/移动 WebGL2、Android GLES3/Vulkan、iOS Metal）及真实移动设备旋转/刘海屏上执行像素回读验证，不得外推。

---

## 分项判定与独立复核

按 [十五项验收检查](../../docs/engineering/DEFINITION_OF_DONE.md) 逐项记录：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | --- | --- |
| 01 功能 | `CORE-45` / `C15-01` / `PRD-003,005`：旋转、DPI、安全区变化同步更新布局、裁剪及命中，点击命中绘制控件 | `CORE45-20261224-HARDEN-UL-WASM-01`（6/6, 3,382 项）、`CORE45-20261224-UI-WASM-01`（18/18 + C15）、`CORE45-20261224-R2D-MSVC-01`（35/35 + W10）、`CORE45-20261224-PROBE-01`（4/4, 352 项） | 通过 | `rawDpr > maxDpr` 下 `ApplyUiViewport` 透传口径留档见 G-02 |
| 02 边界 | 空/零/负尺寸、非有限/非正 DPR、越界安全区、分数安全区 `ceil/floor` 边界、溢出裁剪尾部、64 键/8 模型/512 字段上限、零 STL/RmlUi 纯度 | `CORE45-20261224-HARDEN-UL-WASM-01`（`-H` 零 STL/RmlUi、零 FreeType/SVG/Lottie）、`CORE45-20261224-UI-WASM-01`（4/4 公共头纯度）、`CORE45-20261224-PROBE-01`（11 组非法视口 + 分数安全区 + 裁剪尾部拒点） | 通过 | 无 |
| 03 错误 | 注入非法视口/安全区/DPR、畸形 RCSS/RML、瞬态字形测量失败、设备丢失提交，核对错误码与零半成品绘制 | `CORE45-20261224-PROBE-01`（Suite 2A/2B/2C/4A/4E，返回 `InvalidArgument`/`CompileFailed`/`InvalidState`/`DeviceLost`，失败态 `Items().IsEmpty()`）、`CORE45-20261224-R2D-MSVC-01`（`C11 rejected surface=1->1 captures=1`） | 通过 | 裸 `UiSystem` 瞬态字形失败元数据变更留档见 G-01 |
| 04 恢复 | 拒绝后保留旧快照，旋转/安全区变更取消旧捕获，故障清除恢复后鼠标/触控点击落在绘制控件上且仅生效一次 | `CORE45-20261224-PROBE-01`（Suite 2/3/4 全通：旧捕获取消、晚到抬起 0 触发、回滚及恢复后首次点击 `+10` 一次）、`CORE45-20261224-UI-WASM-01`（`TestViewportLayoutRetry`、`TestMenuLayoutRetry`、`C15-LOCALE`）、`CORE45-20261224-R2D-MSVC-01`（`TestC11SafeHudReflow`） | 通过 | 裸 `UiSystem` 依赖调用方回滚（见 G-01）；正式 `Runtime2DApp` 路径已闭环 |
| 05 生命周期 | 上下文/文档/元素代际句柄失效、设备丢失重绑、退出清理、延迟销毁回收 | `CORE45-20261224-HARDEN-UL-WASM-01`（`ELEMENT_HANDLE_LIFECYCLE`、`DETERMINISTIC_STATE_FUZZ` 600 步）、`CORE45-20261224-UI-WASM-01`（`GEOM-03 deferred_reclaimed=9 epoch_rebuilt=4`）、`CORE45-20261224-PROBE-01`（Suite 4E `OnDeviceLost` → `RebindDevice` 恢复，退出 `LiveTextureCount==0 / LiveBufferCount==0`） | 通过 | 无 |
| 06 内存 | 退出 0 堆泄漏、0 非法释放、64 KiB WASM 栈溢出保护 | `CORE45-20261224-HARDEN-UL-WASM-01`（`allocs=5982/5982 leaks=0`）、`CORE45-20261224-UI-WASM-01`（`C15_STACK bytes=65536`, `-sSTACK_OVERFLOW_CHECK=2`, `0 leaks`）、`CORE45-20261224-PROBE-01`（4/4 套件 `ActiveCount==0 / ActiveBytes==0 / InvalidDeallocationCount==0`） | 通过 | 无 |
| 07 并发 | 线程归属（`UiSystem`、`UiWindowStack` 与 `Runtime2DApp::UpdateSurface` 契约限定主/UI 所属线程串行帧边界调用） | [rmlui_bridge.cpp](../../engine/ui/rmlui_bridge.cpp) 与 [runtime_app_render.cpp](../../engine/runtime_2d/runtime_app_render.cpp#L3096) 明确限定帧边界单线程所有权，无多线程并发写入 UI 布局路径 | N/A | 依据：模块契约限定 UI 线程帧边界串行调用；待 `@rev-r3-ui` 独立复核确认 |
| 08 性能 | 同帧多变更批处理重排 `<=1` 及 500 格 C15-COST 成本采样 | `CORE45-20261224-UI-WASM-01`（`UI-03 batched_relayout_delta=1`，`C15-COST cells=500 frames_per_case=20`，`costs.json` 留存）、`CORE45-20261224-HARDEN-UL-WASM-01`（32 字段 + Resize 单次重排 `<=1`） | 通过 | 仅无头/模拟帧成本；真实 GPU 与移动真机 30 分钟长稳未测 |
| 09 跨端 | Emscripten WASM32（Node 两次复跑 100% 指纹一致）与 Windows x64 MSVC 实跑；Android/iOS/移动浏览器分列 | 已测 Emscripten wasm32（Node `v26.13.0` repeat parity 100%）与 Windows x64 MSVC `19.44`；未测物理 Android、iOS、桌面/移动浏览器真实渲染 | 未测 | 缺口：物理 Android/iOS 与桌面/移动浏览器真机旋转/安全区实跑（见 G-03）；负责人：跨端真机验收人；复测条件：真机及 GPU 宿主流水线就绪后补录 |
| 10 正式集成 | 正式 `UiSystem` → `UiWindowStack` → `camera::ScreenAdapter` → `Runtime2DApp` 完整消费链 | `CORE45-20261224-R2D-MSVC-01`（35/35 + W10）与 `CORE45-20261224-PROBE-01`（Suite 3/4）经正式 `Runtime2DApp::UpdateSurface` / `StageAndCommitDisplayMetrics` / `RenderFrame` / `ClickPointer` / `FeedPointerButton` / `FeedTouch` 实测通过；未在正式外部游戏与物理 GPU 截帧验证 | 部分通过 | 正式游戏制品与真实 GPU 端到端显示回读归后续 `CORE-50` 及外部游戏验收 |
| 11 真实制品 | 记录冻结修订 `b5680c0`、锁定 RmlUi `58c75153`、编译开关与全部 8 项产物 SHA-256 并实跑 | 上述 4 轮次全部基于 `b5680c0` 仓外编译并实跑，全部 8 项 JS/WASM/EXE/CPP 产物大小与 SHA-256 已登记 | 通过 | 覆盖开发/测试 WASM 与原生制品；正式游戏发行包另验 |
| 12 可观测性 | 运行号关联结构化日志、`verify_report.json`、`costs.json`、确定性指纹与 `HudLayoutInfo`/`UiDrawRecord` 实测坐标 | 4 轮次原始日志、`verify_report.json`、`costs.json` 与 `probe_core45.log` 全留存于 `%TEMP%\nova-core-45\` | 通过 | 无 |
| 13 自动化回归 | 文档检查、脚本单测及本轮全部 4 轮次回归退出码 `0` | `tests/harden_ui_layout/verify.py` (0)、`tests/ui/verify.py` (0)、`nova_runtime_2d_tests.exe` 35/35 (0)、`nova_runtime_gameplay_w10_tests.exe` (0)、`probe_core45.exe` 352/352 (0)；`python -B scripts/check_docs.py`（`211 documents`, exit `0`）；`python -B -m unittest discover -s scripts -p "test_*.py"`（`122/122 OK`, 41.079s, exit `0`） | 通过 | 无 |
| 14 兼容 | 零源码/ABI 变更、ADR-0012 零 STL 边界、4/4 公共头纯度与锁定无补丁 RmlUi 6.1 | 零源码改动；`tests/harden_ui_layout/verify.py` 与 `tests/ui/verify.py` `-H` 纯度及符号审计全通过；`probe_core45.cpp` 在 `/W4 /WX /EHs-c- /GR-` 下严格零 STL 编译通过 | 通过 | 无 |
| 15 独立复核 | 由实现者以外的复核人核对差异、原始证据、G-01/G-02 与检查 07 N/A 依据 | 待 `@rev-r3-ui` 独立复核 | 未测 | 负责人：`@rev-r3-ui`；复测条件：审阅本报告、核对 G-01/G-02 与检查 07 N/A 依据并按需复跑仓外命令 |

### 独立复核结论（待填写）

- 复核人：待 `@rev-r3-ui` 填写
- 日期：待填写
- 复核意见 / 分歧 / N/A 确认：待填写
