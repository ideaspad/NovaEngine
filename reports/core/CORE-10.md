# CORE-10 · Wave 1–12 调用链只读核对报告

> [!IMPORTANT]
> **只读审计声明**：本报告严格按 [CORE-10 验收条目](../../docs/engineering/CORE_ACCEPTANCE.md#core-10) 与 [任务台账](../../specs/core-work.md) 执行源码级只读核对，不修改任何源码或测试，不将只读审查计为缺陷修复。基线为 `bc8b5af`（完整覆盖 `67e1e34..ad91a17` 全部 12 个 Wave，重点逐行核验 `0fc5557..ad91a17` Wave 12 增量）。所有状态严格限定为 `已接通` / `部分接通` / `仅测试` / `未找到` / `待运行`。

---

## 一、P0 反例优先回传（供集成负责人立即路由）

以下 8 项 P0 级调用链断裂、无头自由函数、静默截断或回滚泄漏已在 `bc8b5af` 源码中逐符号核实，建议立即按责任包路由：

| 编号 | 严重度 | 责任包 | 现象与最小源码反例（文件与行号） | 当前判定 | 建议恢复回归入口 |
| --- | --- | --- | --- | --- | --- |
| **P0-01** | P0 | **CORE-09** | **脚本 → Runtime2D → 平台震动三段断链 + Windows/Web 宿主脑裂**：① `engine/runtime_2d/runtime_script_world.cpp:L2399-2405` 提交 `StagedWave12FeelOpKind::TriggerHapticsPulse` 仅递增全仓无人读取的 `slot->committedHapticsCount` 与 `lastHaptics*`，**从未调用** `Runtime2DApp::TriggerGamepadHaptics` / `PalHapticsController::RequestPulse`；② `shells/windows_dx12/windows_host.cpp:L875` 仅将 `Win32XInputHapticsSink` 绑定到宿主局部 `host.displayHaptics`，从未调用 `host.app.AttachHapticsSink(...)` 或 `host.app.StageDisplayMetrics/CommitDisplayMetrics`（`AttachHapticsSink` 全仓仅测试调用）；③ `templates/web/runtime2d_main.cpp.tmpl` 零 haptics/display 导出，`templates/web/runtime2d_host.js.tmpl`（`4bb7130`）为纯 JS 独立震动控制器，未接通 WASM `Runtime2DApp`。 | `部分接通`（脚本与宿主各断一处） | `shells/windows_dx12/tests/test_windows_display_haptics.cpp`、`tests/web_host/check.cjs`、`engine/runtime_2d/tests/test_runtime_gameplay_w10.cpp` |
| **P0-02** | P0 | **CORE-01** | **Wave 10/11 `action_map.py` 产出 `(void)` 死常量 + `comboId` 64→32 位截断 + `atlas.json` 元数据无运行消费**：① `tools/project_builder/nova_builder/action_map.py:L510-567` 生成 `projectAnalogCalibration`、`projectInputProfiles`、`projectCombos` 后直接写 `(void)projectAnalogCalibration;` / `(void)projectInputProfiles;` / `(void)projectCombos;`，从未注入 `ProjectConfig` 或 `InputSystem2D`，且单动作 `analogCalibration` 未参与代码生成；② `engine/runtime_2d/runtime_script_world.cpp:L672`、`script_bridge_das.cpp:L2445`、`runtime2d_nano_aot_module.das:L3180`、`runtime2d_nano_aot_host.cpp.tmpl:L809` 均以 `uint32_t` 承载 `comboId`，静默截断 `action_map.py` 生成的 64 位 ID（如 `dash_strike = 9337575035492887576ull`）；③ `atlas_tiles.py`（`0ed53cd`）与 `scaffold.py`（`069edf8`）的 `nineSlice`/`flipbook` 仅在 `pipeline.py` 校验，导出宿主零消费。 | `部分接通`（仅构建器校验，运行时丢弃） | `tools/project_builder/test_action_map.py`、`tools/project_builder/test_e2e_scaffold_game.py`、`engine/runtime_2d/tests/test_input_transaction.cpp` |
| **P0-03** | P0 | **CORE-07** | **Wave 12 时间缩放/停顿在 `StepFixedTicks` PostUpdate 失败回滚时状态泄漏**：`engine/runtime_2d/runtime_script_world.cpp:L2385-2398` 在 `ApplyStagedGameplayCameraStep` 中直接执行 `owner.kernel->TriggerHitstop(...)` 与 `owner.kernel->SetTimeScale(...)`，但 `CaptureGameplayCameraBackup` / `RestoreGameplayCameraBackup`（`L2260-2278`）及 `engine/runtime_2d/runtime_app_sim.cpp:L2006-2012` 未保存/恢复 `KernelTimeScaleController` 的倍速与停顿余量；后续阶段（如 `visFault.failNext`）失败触发回滚后，步数回退但倍速与停顿持续生效。 | `部分接通` | `engine/runtime_2d/tests/test_runtime_gameplay_w10.cpp`、`tests/harden_kernel/harden_kernel.cpp` |
| **P0-04** | P0 | **CORE-04** / **CORE-03** / **CORE-39** / **CORE-19** | **Wave 2/5/10 大量无公共头自由函数（60+ 符号）与仅测试消费 + 2048² 纹理封装超默认上限**：① `engine/runtime_2d/runtime_project_textures.cpp:L1418-1736`（`ConfigureRuntime2DAssetBudget`、`AcquireRuntime2DProjectTextureLease`、`BeginRuntime2DProjectTextureReload`、`TrimRuntime2DHostMemory` 等 10+ 符号，Wave 10 `1f58327`）无任何公开头声明，仅 `test_wave_integration.cpp` 手抄前向声明调用（`QueryRuntime2DMemoryResidencyReport` 由 `runtime_app.cpp:L16` 内部前向声明）；② `runtime_presentation_commands.cpp:L1303-1485` 与 `runtime_app_render.cpp:L3675-3842`（`SubmitRuntimeTweenSequence`/`Group`、`EnqueueRuntimeRoundedRectAA`/`NineSlice` 等 19 符号，Wave 10 `f4604f8`）无头声明且仅 `test_tween_painter_w10.cpp` 调用；③ `runtime_app_ui_assets.cpp:L4430-5172`（UI 主题/VList/Toast/Tab/Confirm/RichText/Chat ~30 符号）无公开头，导致 `windows_manifest_wiring.cpp`、`game_bridge.cpp`、`runtime2d_main.cpp.tmpl:L25-88` 被迫手工前向声明并复制 `UiChatLogStats`/`UiVirtualListRange` 布局；④ `runtime_project_textures.cpp:L481-496` 对 2048² RGBA8 追加 8 B `'NRG1'` 头得 `16,777,224 B`，超出 `engine/asset/asset_manager.hpp:L146` 默认 `maxBytes = 16,777,216 B`。 | `仅测试`（资产热换/收缩、组合补间、Painter2D）；`部分接通`（UI 门面） | `engine/runtime_2d/tests/test_wave_integration.cpp`、`tests/presentation/integration/test_tween_painter_w10.cpp`、`tests/asset_stress/`、`tests/abi_compat/` |
| **P0-05** | P0 | **CORE-08** / **CORE-37** / **CORE-38** | **Wave 11–12 Spine 人体工学/骨骼挂点/事件→VFX 及 Wave 1–5 VFX Compute/Analytic/多节点统一覆盖均为"仅测试"**：① `SpineMixRuleTable`、`SpineCompositeSkinSpec`、`SpineAnimationEventQueue`、`QueryBoneSocketTransform`（`f18201c`）及 `SyncRuntimeSpineVfxSocketAttachment`、`DrainRuntimeSpineEventsToVfx`（`dce599d`）在 `Runtime2DApp` 主循环、`runtime_presentation_commands.cpp` 和双脚本桥中均零调用，仅 `test_runtime_spine.cpp`/`test_runtime_spine_app.cpp` 手动调用；② `ComputeParticleRuntime` 动态覆盖/拉伸/Flipbook/两级级联（`89ed1e7`/`3ea3bbe`/`8838fc6`）、`AnalyticEmitter` 扩展（`dfd0907`）与 `LiveVfxMultiNodeInstance::ApplyUnifiedOverrides`/`BuildNodeUniformSnapshot`（`64b8b98`/`ff9006f`）在 `Runtime2DApp` 主链路与四端宿主中均零调用。 | `仅测试` | `tests/presentation/integration/test_runtime_spine_app.cpp`、`tests/presentation/integration/test_runtime_spine.cpp`、`tests/presentation/runtime_vfx/` |
| **P0-06** | P0 | **CORE-05** / **CORE-06** | **daScript + NanoAOT 190 函数桥存在 128→64 位实体身份截断与空间查询过滤分歧**：① `world_find_nearest_entity`（`script_bridge_das.cpp:L2295`、`runtime2d_nano_aot_module.das:L2874`）仅返回 `uint64_t`（低 64 位），无法区分未命中 `0` 与 `EntityUUID(1, 0)`，也无法区分 `(1, 7)` 与 `(2, 7)`；② NanoAOT `world_query_count_in_rect`/`radius`/`find_nearest`（`runtime2d_nano_aot_module.das:L2802-2912`）仅基于 512 实体快照检查 `alive != 0`，缺失 `engine/scene/world/world.cpp:L1434-1569` 的 `active` 与 `layerMask` 过滤。 | `部分接通` | `tests/reload_dascript/test_world_modes.cpp`、`tests/reload_dascript/verify_world_bridge.py`、`tests/reload_dascript/verify.py` |
| **P0-07** | P0 | **CORE-34** / **CORE-30** / **CORE-33** / **CORE-20** | **Wave 12 C23/C24 `FrameTiming` & `RenderBatchShader` 遥测与 Wave 11 C08 `shader_inspector` / `PipelineCacheTelemetry` 零运行时接线 + 正式宿主未挂载遥测与 Probe**：① `engine/runtime_2d/runtime_app.cpp:L4172-4300` `PublishSubsystemTelemetry()` 仅推送 5 域，**未调用** Wave 12 `UpdateFrameTiming` / `UpdateRenderBatchShader`（仅测试调用）；② `InspectShaderPackageSummary`、`PipelineCache::Prewarm`/`Telemetry`/`HasRuntimeHitch`（`c11865f`）仅在 `test_shader_diagnostics.cpp` 调用；③ `AttachTelemetryCollector`、`EnableDevObservation`、`InspectDevSceneJson` 在 Windows/Web/Android/iOS 正式宿主中均零调用。 | `仅测试` | `tests/project_shader_recovery/test_shader_diagnostics.cpp`、`engine/runtime_2d/tests/test_runtime_telemetry.cpp`、`tests/ai_probe/verify.py`、`tests/diagnostics/verify.py` |
| **P0-08** | P0 | **CORE-42** / **CORE-43** / **CORE-23** / **CORE-19** | **复杂文本平台桥（`loc::LayoutParagraph` / Android `StaticLayout` / iOS `CoreText`）、iOS 清单契约及 `SpawnPrefabBatch` 未接入正式 UI/宿主**：① `loc::LayoutParagraph`（`58374eb`）、`AndroidFont::CaretForUtf8Index/HitTestPosition/QuerySelectionRects`（`2d318e9`）、`CoreText::LayoutParagraph/CaretForUtf8Index/HitTestPosition/QuerySelectionRects`（`affad42`）在 `engine/ui/`（`UiSystem`）与宿主主循环中零调用；② `shells/ios/ios_host.mm` 未包含或调用 `shells/ios/ios_host_manifest.hpp`（`c26ac8c`）与 `metal_player_contract.hpp`（且 Mac/Xcode/真机处于 `待运行`）；③ `SceneWorld::SpawnPrefabBatch`（`d416033`）仅测试调用。 | `仅测试` / `待运行` | `tests/loc_bidi/`、`tests/android/test_android_text_bridge.py`、`shells/ios/tests/`、`engine/scene/tests/scene_tests.cpp` |

---

## 二、任务预登记与核查范围（参照 `docs/templates/EVIDENCE.md`）

| 项目 | 记录内容 |
| --- | --- |
| 归属 | 领域 `C26`（`C26-01`），主责 `CORE-10`，关联 `PRD-006`、`PRD-007`，引用 [交接记录](../../docs/HANDOFF.md)、[工程欠项](../../docs/engineering/TECH_DEBT.md)、[核心验收矩阵](../../docs/engineering/CORE_ACCEPTANCE.md#core-10) |
| 审计基线 | `HEAD = bc8b5af`（共享开发基线；审计提交范围 `67e1e34..ad91a17`，共 80+ 提交，覆盖 Wave 1 至 Wave 12；重点细查 `0fc5557..ad91a17` Wave 12 7 个功能提交与 1 个文档同步提交） |
| 验收范围 | 全量静态调用链核对（只读）：覆盖全部 17 个 Wave 1–12 能力大类，逐项核实公开头文件/正式入口符号、正式消费者（`engine/runtime_2d/`、`shells/windows_dx12/`、`shells/android/`、`shells/ios/`、`templates/web/`、`templates/native/`、`tools/`）、实际接线状态、缺失/断链反例与责任 `CORE-xx` 包 |
| 状态口径 | 严格五值枚举：`已接通`（公开声明且由正式运行时/宿主/模板/CLI 主链路消费）、`部分接通`（链路局部接通但存在缺失环节/类型截断/回滚缺口/无头声明或跨端未齐）、`仅测试`（仅在测试文件或仓内单测中直接调用，正式运行时/宿主零消费）、`未找到`（文档宣称但源码无对应符号或实现）、`待运行`（代码或契约已落地但因外部硬件/工具链如 Mac/Xcode/Android NDK/真机未实编实跑） |
| 排除范围 | 不执行源码修改、不放宽预算或门禁、不以单测或主机契约替代真机实测结论 |

---

## 三、Wave 1–12 全量调用链核对清册

### 3.1 UI 文本排版：C13 复杂文本、DirectWrite、Android StaticLayout、iOS CoreText、Web Canvas 与 IME

| # | 能力项 | Wave & 提交 | 公开头 / 正式入口符号 | 核查的正式运行时 / 宿主 / 模板消费者 | 状态 | 缺口事实、恢复测试与责任包 |
| --- | --- | --- | --- | --- | --- | --- |
| 1 | C13 复杂文本契约与段落排版（`certified=false`） | W1 `58374eb`, `cc8e451` | `engine/localization/complex_text.hpp`: `loc::LayoutParagraph`, `loc::ParagraphLayoutResult` | `engine/ui/`、`engine/runtime_2d/`、`shells/` 均**零调用**；仅 `engine/localization/tests/`、`tests/loc_bidi/`、`test_wave_integration.cpp` 调用 | `仅测试` | 仅独立库与测试调用，未接入 `UiSystem` 正式排版链路；测试 `tests/loc_bidi/test_loc_bidi_main.cpp`；责任包 **CORE-42 / CORE-43** |
| 2 | DirectWrite 复杂排版与 RGBA8 彩色 Emoji 接入 RmlUi | W1 `2ea85d2`; W2 `e4a8e35` | `engine/ui/glyph_atlas.hpp`: `DynamicGlyphAtlas`（RGBA8 彩色字形）；`engine/ui/internal/win32_glyph.hpp`: `Win32GlyphRasterizer`；`engine/ui/ui_system.hpp`: `UiSystem::QueryParagraphLayout` | `engine/ui/rmlui_font_bridge.cpp`（71 处 DWrite 调用、RGBA8 上传）、`engine/ui/rmlui_bridge.cpp:L3885-4065`、`shells/windows_dx12/windows_host.cpp:L891`（传入 `host.glyphs`） | `已接通` | Windows RmlUi 正式路径已接通，复杂文本/RTL 保持诚实 `certified=false`；测试 `tests/font_runs/dwrite_bridge_tests.cpp`、`tests/font_runs/ui_host.cpp`；责任包 **CORE-41 / CORE-42 / CORE-43** |
| 3 | C15 字素簇安全文本编辑与 Web Canvas 字形回退 | W1 `e2fc964`; W3 `fdb9a34` | `engine/ui/ui_system.hpp`: `MoveTextCaret`, `DeleteTextBackward`；`engine/ui/glyph_atlas.hpp`: `WebCanvasGlyphRasterizer`；`templates/web/runtime2d_main.cpp.tmpl`: `nova_r2d_text_select_all`, `nova_r2d_text_move_caret`, `nova_r2d_text_delete*`, `nova_r2d_text_selection_json` | `engine/ui/rmlui_bridge.cpp:L2964-3778`、`engine/runtime_2d/runtime_app.cpp`（`WebCanvasGlyphRasterizer`）、`templates/web/runtime2d_host.js.tmpl`（含 `compositionend` 双提交防护） | `已接通` | Web 宿主与 `UiSystem` 均已接通；测试 `tests/web_host/check.cjs`、`tests/web_host/ime.cjs`、`test_wave_integration.cpp`；责任包 **CORE-42 / CORE-44** |
| 4 | Android `StaticLayout` 复杂文本 JNI 桥 | W2 `2d318e9` | `shells/android/game/android_font.hpp`: `AndroidFont::LayoutParagraph`, `CaretForUtf8Index`, `HitTestPosition`, `QuerySelectionRects`；`templates/android/GameActivity.java.tmpl`: `layoutCaretForOffset`, `layoutHitTest` | `shells/android/game/android_font.cpp` 通过 JNI 调用 Java `StaticLayout`，但 `engine/ui/`（`UiSystem`）与 `shells/android/game/game_bridge.cpp` **零调用**上述 4 个复杂布局方法（仅 `test_android_text_bridge_jni.cpp` Mock JNI 调用）；Android NDK 实编与真机未验 | `待运行` | 未接通 `UiSystem` 排版接口（且 NDK/真机未实测）；测试 `tests/android/test_android_text_bridge.py`、`test_android_text_bridge_jni.cpp`；责任包 **CORE-42 / CORE-43** |
| 5 | iOS `CoreText` 复杂文本排版契约 | W1 `affad42` | `shells/ios/core_text_layout.hpp`、`shells/ios/core_text.hpp`: `CoreText::LayoutParagraph`, `CaretForUtf8Index`, `HitTestPosition`, `QuerySelectionRects` | `shells/ios/ios_host.mm` 仅将 `CoreText m_glyph` 作为基础光栅器传入，**零调用** `CoreText` 复杂排版/光标/选区方法，`engine/ui/` 亦零调用；仅 Windows 宿主机测 `core_text_layout.hpp` 纯算法（`MAC-HANDOFF-REQUIRED`） | `待运行` | 未接通 `UiSystem` 排版接口且无 Mac/Xcode 实编与真机验证；测试 `shells/ios/tests/core_text_layout_test.cpp`；责任包 **CORE-42 / CORE-43** |

---

### 3.2 UI 主题、游戏组件（Toast/Tab/Confirm/VList）、安全富文本与虚拟化聊天日志

| # | 能力项 | Wave & 提交 | 公开头 / 正式入口符号 | 核查的正式运行时 / 宿主 / 模板消费者 | 状态 | 缺口事实、恢复测试与责任包 |
| --- | --- | --- | --- | --- | --- | --- |
| 6 | 事务性 UI 主题令牌与运行时主题挂载/切换 | W1 `645c399`; W2 `07dcd47`; W3 `fdb9a34`; W4 `c81aa8a`; W5 `4ea8649`; W6 `c26ac8c` | 底层 `engine/ui/window_stack/ui_window_stack.hpp`；Runtime2D 门面 `MountRuntimeUiThemeConfigJson`、`SwitchRuntimeUiTheme`（定义于 `runtime_app_ui_assets.cpp:L4430,4514`，**无公开头声明**）；Web `nova_r2d_switch_ui_theme` | Windows `windows_manifest_wiring.cpp:L1921-1954`（冷启挂载 JSON + 切换）、Android `game_bridge.cpp:L267-276`（冷启挂载 JSON + 切换）、Web `runtime2d_main.cpp.tmpl:L1850,2357`（仅 `SwitchRuntimeUiTheme`，**未调用 `MountRuntimeUiThemeConfigJson`**）、`runtime_ui_transaction.cpp:L1722`（`"__nova_ui"` `theme.switch`）；iOS `ios_host.mm` 未接入 | `部分接通` | ① Runtime2D 门面未在 `runtime_app.hpp` 声明，各宿主手抄前向声明；② Web 启动仅切换内置主题，未挂载项目 `ui/themes.json`；③ iOS `ios_host.mm` 未接入 `ios_host_manifest.hpp`；测试 `engine/runtime_2d/tests/test_runtime_ui_components.cpp`、`tests/web_host/check.cjs`、`shells/windows_dx12/tests/test_windows_manifest_wiring_wave4.cpp`；责任包 **CORE-49 / CORE-19** |
| 7 | 虚拟列表、Toast、Tab、Confirm 游戏 UI 组件与 `"__nova_ui"` 事务桥 | W1 `645c399`; W2 `07dcd47`; W3 `21d8faa` | `engine/ui/ui_dom.hpp`: `VirtualizedListController`；`ui_window_stack.hpp`: `ToastQueue`, `TabGroup`, `ConfirmDialog`；`script_world_api.hpp`: `QueryUiStateFeedback`, `LastUiConfirmResult`, `QueryUiVirtualListRange`；Runtime2D 自由函数（`runtime_app_ui_assets.cpp:L4576-4828`，**无公开头声明**） | `engine/runtime_2d/runtime_ui_transaction.cpp:L1720-2000` 完整接通 `"__nova_ui"` 脚本事务命令（`toast.*`/`tab.select`/`confirm.*`/`vlist.*`）；`runtime_app.cpp:L4194-4209` 采集 UI 遥测；但 C++ 侧自由函数（`CreateRuntimeUiVirtualList`、`SelectRuntimeUiTab`、`PushRuntimeUiConfirmDialog` 等）仅测试直接调用 | `部分接通` | 脚本 `"__nova_ui"` 事务链路与只读反馈已接通，但 C++ 门面函数未在任何公开头声明且无正式 C++ 宿主消费者；测试 `engine/runtime_2d/tests/test_runtime_ui_components.cpp`、`tests/ui_window_stack/test_ui_window_stack.cpp`；责任包 **CORE-47 / CORE-48 / CORE-19** |
| 8 | 零 STL 安全富文本净化与虚拟化聊天日志（含 Web 桥） | W4 `94cc66d`; W5 `db0171e`; W7 `77691a8` | `engine/ui/ui_dom.hpp`: `ParseSafeRichText`, `RenderRichTextToSafeRml`, `UiChatLogController`；Runtime2D 自由函数 `SetRuntimeUiRichText`, `CreateRuntimeUiChatLog` 等（`runtime_app_ui_assets.cpp:L4852-5142`，**无公开头声明**）；Web `nova_r2d_ui_rich_text_set`, `nova_r2d_chat_*` | `engine/runtime_2d/runtime_ui_transaction.cpp:L2076-2230`（`"__nova_ui"` `richtext.set`/`chat.*`）、`templates/web/runtime2d_main.cpp.tmpl:L2388-2605` + `runtime2d_host.js.tmpl:L4024-4077`（`setRichText`/`createChatLog`/`pushChatMessage`/`chatStats`） | `部分接通` | Web 与 `"__nova_ui"` 脚本桥已接通，但 `runtime2d_main.cpp.tmpl:L25-88` 被迫手工镜像 `UiChatLogStats`/`UiVirtualListRange` 并手抄前向声明（缺乏公开头 ABI 契约）；Windows/Android/iOS 宿主无直接调用；测试 `test_runtime_ui_components.cpp`、`tests/web_host/check.cjs`、`ime.cjs`；责任包 **CORE-47 / CORE-19** |

---

### 3.3 VFX：多节点、Analytic、Compute、NEF1 创作工具与 Spine 骨骼挂点/事件桥

| # | 能力项 | Wave & 提交 | 公开头 / 正式入口符号 | 核查的正式运行时 / 宿主 / 模板消费者 | 状态 | 缺口事实、恢复测试与责任包 |
| --- | --- | --- | --- | --- | --- | --- |
| 9 | VFX GPU Compute 多组计划、着色器动态覆盖、统一缓冲与两级级联 | W1 `89ed1e7`; W3 `3ea3bbe`; W4 `8838fc6` | `engine/vfx/compute/compute_runtime.hpp`: `ComputeParticleRuntime`, `SetInstanceDynamicOverrides`, `SetInstanceStretchBillboard`, `SetInstanceFlipbook`, `SetCascadeDispatchLimits`；`compute_backend_matrix.hpp`；`compute_kernels.hpp` | `engine/runtime_2d/` 与 `shells/` **零引用** `ComputeParticleRuntime`、`SetInstanceDynamicOverrides`、`SetInstanceStretchBillboard`、`SetInstanceFlipbook`、`SetCascadeDispatchLimits`、`ComputeBackendMatrix`（全仓仅 `engine/vfx/tests/` 与 `tests/presentation/` 5 个测试文件调用） | `仅测试` | Wave 1/3/4 Compute 增强未接入 `Runtime2DApp` / `WindowsVfxBackend` / `Android` 正式执行路径；测试 `engine/vfx/tests/test_vfx_compute_plan.cpp`、`tests/presentation/runtime_vfx/test_vfx_compute_overrides.cpp`；责任包 **CORE-38** |
| 10 | VFX Analytic 多发射器切片、拉伸与 Flipbook 扩展 | W1 `dfd0907`, `29b1b0c` | `engine/vfx/analytic/analytic_runtime.hpp`: `AnalyticEmitter`, `AnalyticRuntime`；`analytic_eval.hpp` | `engine/runtime_2d/` 与 `shells/` **零调用** `engine/vfx/analytic/`（`windows_manifest_wiring.cpp` 仅枚举路由标签 `Analytic`，未实例化 `AnalyticRuntime`）；仅 `test_vfx_analytic_expanded.cpp`、`test_p17_analytic.cpp`、`vfx_webgl2_e2e.cpp` 调用 | `仅测试` | Analytic 运行时扩展未接入 `Runtime2DApp` 正式渲染路径；测试 `engine/vfx/analytic/tests/test_vfx_analytic_expanded.cpp`；责任包 **CORE-38** |
| 11 | Runtime2D 多节点 VFX、事务动态覆盖与三路径统一（CPU/Analytic/Compute） | W1 `64b8b98`; W2 `febca69`; W5 `ff9006f` | `engine/runtime_2d/presentation/vfx/live_vfx_multi_node.hpp`: `LiveVfxMultiNodeInstance`, `ApplyUnifiedOverrides`, `BuildNodeUniformSnapshot`；`vfx_canvas_output.hpp`: `VfxRuntimeOverrideTable`, `StageFlipbook`, `StageStretch`；`runtime_vfx_transaction.cpp:L415-674`（**无公开头声明**） | `engine/runtime_2d/runtime_app_sim.cpp`、`runtime_app_render.cpp`、`runtime_presentation_commands.cpp` 对 `LiveVfxMultiNodeInstance`、`ApplyUnifiedOverrides`、`EvaluateRuntimeNef1PlanTransaction`、`StageRuntimeVfxOverrideTransaction` **均零调用**；仅 `test_runtime_vfx_bridge.cpp`、`test_wave_integration.cpp`、`test_runtime_spine_app.cpp` 调用 | `仅测试` | 多节点事务覆盖与三路径统一辅助函数独立于 `Runtime2DApp` 主渲染与表现命令流；测试 `tests/presentation/runtime_vfx/test_runtime_vfx_bridge.cpp`、`test_wave_integration.cpp`；责任包 **CORE-38** |
| 12 | VFX Schema-2 创作诊断、NEF1 预检、`init-preset` 与 `inspect` CLI | W1 `d2d51a0`; W2 `e64e338`; W3 `400ea0d`; W4 `038dac3` | `engine/vfx/data/nef1_cook_cli.cpp`（`init-preset`/`inspect`/`preflight`）；`tools/project_builder/nova_build.py`（`vfx-preflight`/`vfx-init`） | `tools/project_builder/nova_builder/dev_watch.py`（`run_vfx_preflight`）、`plugin_scaffold.py`（`vfx-init`）、`tools/qa_cli/qa_core/pipeline.py`（`preflight` 接入）均已正式调用 | `已接通` | 离线工具链 CLI、增量监视与 QA 预检均已接通；测试 `engine/vfx/tests/test_vfx_data_loader.cpp`、`tools/project_builder/test_dx_workflow.py`、`test_e2e_scaffold_game.py`；责任包 **CORE-38** |
| 13 | Spine 2D 人体工学（混合表/组合皮肤/事件队列/骨骼挂点）与 Spine→多节点 VFX 桥 | W11 `f18201c`; W12 `dce599d` | `engine/bridges/spine_2d/spine_2d_ergonomics.hpp`: `SpineMixRuleTable`, `SpineCompositeSkinSpec`, `SpineAnimationEventQueue`, `SpineBoneSocketTransform`；`runtime_spine.hpp`: `QueryBoneSocketTransform`；`live_vfx_multi_node.hpp`: `SyncRuntimeSpineVfxSocketAttachment`, `DrainRuntimeSpineEventsToVfx` | `Runtime2DApp` 帧循环（`runtime_app_sim.cpp`/`runtime_app_render.cpp`）、`runtime_presentation_commands.cpp` 及双脚本桥均**零调用**；仅 `test_runtime_spine.cpp` 与 `test_runtime_spine_app.cpp` 直接手工驱动 | `仅测试` | 对应 **P0-05**，未通过正式 `Runtime2DApp` 帧步进或脚本表现命令驱动；测试 `tests/presentation/integration/test_runtime_spine_app.cpp`、`test_runtime_spine.cpp`；责任包 **CORE-08 / CORE-37 / CORE-38** |

---

### 3.4 Jobs `workerThreads` 与两阶段并行消费

| # | 能力项 | Wave & 提交 | 公开头 / 正式入口符号 | 核查的正式运行时 / 宿主 / 模板消费者 | 状态 | 缺口事实、恢复测试与责任包 |
| --- | --- | --- | --- | --- | --- | --- |
| 14 | C03 `WorkerPolicy` 与 Runtime2D 两阶段并行变换/可见性消费 | W1 `c4d0721` | `engine/kernel/jobs/jobs.hpp`: `WorkerPolicy`, `ParallelForRange`；`engine/runtime_2d/runtime_app.hpp`: `InitializeWithWorkers`, `ReconfigureWorkerThreads`, `QueryJobDiagnostics` | `engine/runtime_2d/runtime_app_sim.cpp:L573,636` 正式执行两阶段 `jobs::ParallelForRange` 变换与可见性消费；`runtime_app.cpp:L4183` 上报 `JobPoolTelemetry` | `已接通` | Runtime2D 核心两阶段并行消费已接通，原生多核与单线程确定性归并由后续压力项复核；测试 `tests/job_stress/runtime2d_mt_parity.cpp`、`tests/check04_job_gameplay/`；责任包 **CORE-15 / CORE-16** |
| 15 | 四端宿主清单 `runtime.workerThreads` 接线 | W2 `4fe6c12`; W5 `4ea8649`; W6 `c26ac8c` | `shells/windows_dx12/windows_worker_config.hpp`、`templates/native/native_package.cpp.tmpl`、`templates/web/runtime2d_main.cpp.tmpl`、`shells/android/game/startup_diagnostics.hpp`、`shells/ios/ios_host_manifest.hpp` | Windows `windows_host.cpp:L665` + `windows_manifest_wiring.cpp:L1695`（已接通）；Native `native_package.cpp.tmpl:L255-315`（已接通）；Web `runtime2d_main.cpp.tmpl:L1454-1481`（解析并显式钳位为 0 线程，已接通）；Android `game_bridge.cpp:L241-249`（已接通源码，NDK/真机 `待运行`）；iOS `shells/ios/ios_host.mm` **未引入或调用** `ios_host_manifest.hpp`（且 Mac `待运行`） | `部分接通` | Windows/Native/Web 已接通，Android 代码已接但待 NDK 实跑，iOS `ios_host.mm` 未接线；测试 `tests/job_stress/manifest_worker_wiring.cpp`、`tests/android/test_android_host_manifest.cpp`、`shells/ios/tests/ios_host_manifest_test.cpp`；责任包 **CORE-15 / CORE-16 / CORE-18** |

---

### 3.5 Reflection Schema 演进与 C21 C99 插件加载器

| # | 能力项 | Wave & 提交 | 公开头 / 正式入口符号 | 核查的正式运行时 / 宿主 / 模板消费者 | 状态 | 缺口事实、恢复测试与责任包 |
| --- | --- | --- | --- | --- | --- | --- |
| 16 | C19 跨版本 Schema 演进、Diff、迁移与别名热重载接线 | W1 `87e5b7f`; W2 `69ce1b9` | `engine/reflection/registry/schema_evolution.hpp`: `CompareSchemas`, `MigrateRecord`；`engine/modules/dascript/reload/dascript_reload.hpp` | `engine/modules/dascript/reload/dascript_reload.cpp:L1833` 正式调用 `MigrateRecord` 完成字段别名热迁移；`CompareSchemas` 仅测试与 `schema_evolution.cpp` 内部调用 | `已接通` | 热重载主路径已接通 `MigrateRecord`；坏字段表/版本错配恢复归专项验收；测试 `engine/reflection/tests/test_schema_evolution.cpp`、`tests/reload_dascript/test_dascript_ergonomics.cpp`、`test_wave_integration.cpp`；责任包 **CORE-26 / CORE-27** |
| 17 | C21 ABI 区间协商、依赖排序与纯 C99 动态插件加载器 | W1 `8b27204`; W3 `551cd75`; W4 `c81aa8a`; W5 `4ea8649`; W6 `c26ac8c` | `engine/extension/nova_extension_api.h`、`nova_extension_reload.h`、`nova_extension_loader.h`: `NovaDynamicPlugin_Open`, `NovaDynamicPlugin_LoadIntoHost`, `NovaDynamicPlugin_UpgradeInHost` | Windows `windows_manifest_wiring.cpp:L1969` + `windows_plugin_wiring.hpp:L925`（冷启 SHA-256 预检 + DLL 加载 + 逆序卸载，已接通）；Android `game_bridge.cpp:L291` + `startup_diagnostics.hpp`（源码已接，默认需 `NOVA_ANDROID_WITH_EXTENSION_LOADER` 且 NDK/真机未验）；iOS `ios_host_manifest.hpp` 仅静态合规契约，未接入 `ios_host.mm`；热升级 `NovaDynamicPlugin_UpgradeInHost` 仅测试调用 | `部分接通` | Windows 冷启加载已接通；动态热升级（`UpgradeInHost`）仅测试；Android 待 NDK 真机实测；iOS 未入 `ios_host.mm`；测试 `engine/extension/tests/test_dynamic_plugin_loader.cpp`、`shells/windows_dx12/tests/test_windows_manifest_wiring_wave4.cpp`、`tests/android/test_android_host_manifest.cpp`；责任包 **CORE-26 / CORE-19** |

---

### 3.6 daScript + NanoAOT 190 函数桥与脚本热重载人体工学

| # | 能力项 | Wave & 提交 | 公开头 / 正式入口符号 | 核查的正式运行时 / 宿主 / 模板消费者 | 状态 | 缺口事实、恢复测试与责任包 |
| --- | --- | --- | --- | --- | --- | --- |
| 18 | daScript 结构化诊断、状态保持热重载与 Shipping 剔除的 Dev Inspect | W1 `650ee4e`; W2 `69ce1b9` | `engine/modules/dascript/dascript_diagnostics.hpp`: `StructuredScriptDiagnostic`；`dascript_language.hpp`；`dascript_reload.hpp` | `engine/runtime_2d/script_bridge_das.cpp` 已接通诊断记录、别名迁移与 `DevInspect`；`runtime_app.cpp:L4259-4274` 汇总 `ScriptHotReloadTelemetry` | `已接通` | 解释器侧热重载与结构化诊断已接通，Shipping 剔除已有单测；测试 `tests/reload_dascript/test_dascript_ergonomics.cpp`、`test_shipping_exclusion.cpp`；责任包 **CORE-26 / CORE-28** |
| 19 | daScript + NanoAOT 1:1 190 函数玩法桥（Wave 11 空间/相机 + Wave 12 停顿/倍速/震动/缓冲/连招） | W11 `0b8f6c3`; W12 `9aea86f` | `engine/runtime_2d/script_bridge_das.cpp`（实测 `addExtern` 精确 **190** 项）；`templates/web/runtime2d_nano_aot_module.das`（实测 `def public` 精确 **190** 项）；`templates/web/runtime2d_nano_aot_host.cpp.tmpl`；`engine/runtime_2d/script_world_api.hpp` | 导出 Web/Native 宿主通过 `DasScriptHost2D` 与 `Runtime2DNanoAotHost` 消费全部 190 项导出，但核查发现 4 处实质断链/缺陷：① `world_find_nearest_entity` 截断 128 位 UUID 至低 64 位（**P0-06**）；② NanoAOT 空间查询缺失 `active`/`layerMask` 过滤（**P0-06**）；③ `input_has_combo_match` 截断 64 位 `comboId` 至 `uint32_t`（**P0-02**）；④ `haptics_pulse` 仅递增未读计数未驱动 PAL（**P0-01**）且 `gameplay_trigger_hitstop`/`set_time_scale` 缺回滚（**P0-03**） | `部分接通` | 导出数量 190=190 对齐，但存在身份/连招截断、空间查询语义分歧、震动黑洞与时间回滚缺陷；测试 `tests/reload_dascript/verify_world_bridge.py`、`verify.py`、`test_world_modes.cpp`；责任包 **CORE-01 / CORE-05 / CORE-06 / CORE-07 / CORE-09 / CORE-27 / CORE-28** |

---

### 3.7 Scene 空间查询与批量预制体、Camera2D 手感、Tween 与 Painter2D

| # | 能力项 | Wave & 提交 | 公开头 / 正式入口符号 | 核查的正式运行时 / 宿主 / 模板消费者 | 状态 | 缺口事实、恢复测试与责任包 |
| --- | --- | --- | --- | --- | --- | --- |
| 20 | C06 确定性 2D 空间查询（矩形/圆形/最近） | W9 `d416033`; W10 `49a5875`; W11 `0b8f6c3` | `engine/scene/world/spatial_query.hpp`、`world.hpp`: `SceneWorld::QueryEntitiesInRect`, `QueryEntitiesInRadius`, `FindNearestEntity`；`script_world_api.hpp` | `engine/runtime_2d/runtime_script_world.cpp:L421-446` 经 `GameplayProvider` 接入 `ScriptWorldContext` 与双脚本桥 | `部分接通` | 解释桥直连 `SceneWorld`，但 `FindNearestEntity` 返回值在双脚本桥截断为低 64 位且 NanoAOT 快照缺少 `active`/`layerMask`（见 **P0-06**）；测试 `engine/scene/tests/scene_tests.cpp`、`engine/runtime_2d/tests/test_runtime_gameplay_w10.cpp`；责任包 **CORE-05 / CORE-06 / CORE-22** |
| 21 | C06 事务性批量预制体生成 `SpawnPrefabBatch` | W9 `d416033` | `engine/scene/prefab/prefab.hpp`: `SpawnPrefabBatch`, `PrefabBatchSpawnItem` | `engine/runtime_2d/` 生产代码及脚本桥均**零调用**；仅 `engine/scene/tests/scene_tests.cpp` 与 `test_wave_integration.cpp` 调用 | `仅测试` | 尚未接入 Runtime2D 或脚本正式生成入口；测试 `engine/scene/tests/scene_tests.cpp`、`test_wave_integration.cpp`；责任包 **CORE-23** |
| 22 | C11 Camera2D 手感（Trauma 曲线、死区矩形/前瞻、缩放+震动安全边界、像素对齐） | W9 `33a745f`; W10 `49a5875`; W11 `0b8f6c3` | `engine/camera/2d/camera2d_controller.hpp`、`camera2d_system.hpp`: `TraumaCurve`, `AddShakeImpulse`, `SetDeadzoneRect`, `ClampCameraPositionToBounds`, `SnapPositionToPixelGrid`；`script_world_api.hpp`: `AddCameraTrauma`, `SetCameraWorldBounds`, `SetCameraPixelSnap`, `ResetCameraShake` | `engine/runtime_2d/runtime_script_world.cpp:L2280-2380`、`script_bridge_das.cpp:L2709-2712`、`runtime2d_nano_aot_module.das`、`runtime_app.cpp:L578-582`（顿帧期间继续按 `uiUnscaledDt` 推进震动） | `已接通` | 完整贯通 C11 → `ScriptWorldContext` → 双脚本桥 → `Runtime2DApp`；测试 `engine/camera/2d/tests/test_camera2d.cpp`、`test_runtime_gameplay_w10.cpp`、`tests/harden_camera2d/`；责任包 **CORE-36** |
| 23 | Presentation Tween 贝塞尔缓动、重复/往返与组合序列/并行组 | W9 `1b608f3`; W10 `f4604f8` | `engine/presentation/tween/tween_sequence.hpp`: `TweenSequencePlan`, `TweenGroup`；`runtime_presentation_commands.cpp:L1303-1485`: `SubmitRuntimeTweenSequence`, `SubmitRuntimeTweenGroup`, `SetRuntimeTweenPlaybackRate`, `ReverseRuntimeTween`, `SeekRuntimeTween`（**无公开头声明**） | `engine/runtime_2d/` 正式主循环、宿主、模板及双脚本桥均**零调用**上述 10 个 Runtime2D 组合补间自由函数；仅 `tests/presentation/integration/test_tween_painter_w10.cpp` 手抄前向声明并调用 | `仅测试` | 对应 **P0-04**，无公开头声明且未暴露至正式脚本/宿主消费者；测试 `engine/presentation/tween/tests/test_tween_sequences.cpp`、`tests/presentation/integration/test_tween_painter_w10.cpp`；责任包 **CORE-39 / CORE-27** |
| 24 | C10 `Painter2D` 程序化形状（AA 圆角、径向冷却、贝塞尔、虚线、九宫格）与叠加队列 | W9 `22aeb9c`; W10 `f4604f8` | `engine/rendering/renderer_2d/geometry/painter_2d.hpp`、`dynamic_mesh.hpp`: `BuildNineSliceMesh`；`runtime_app_render.cpp:L3675-3842`: `EnqueueRuntimeRoundedRectAA`..`EnqueueRuntimeNineSlice`（9 个自由函数，**无公开头声明**） | 渲染帧虽会刷新叠加队列，但入队 API 在 `engine/runtime_2d/`、宿主、模板与脚本桥中均**零调用**，仅 `tests/presentation/integration/test_tween_painter_w10.cpp` 手抄前向声明并调用 | `仅测试` | 对应 **P0-04**，无公开头与正式生产者入口；测试 `engine/rendering/renderer_2d/geometry/tests/test_painter2d_shapes.cpp`、`tests/presentation/integration/test_tween_painter_w10.cpp`；责任包 **CORE-39** |

---

### 3.8 Input 改键/配置档/摇杆整形/缓冲/连招

| # | 能力项 | Wave & 提交 | 公开头 / 正式入口符号 | 核查的正式运行时 / 宿主 / 模板消费者 | 状态 | 缺口事实、恢复测试与责任包 |
| --- | --- | --- | --- | --- | --- | --- |
| 25 | C14 事务性改键、命名配置档与摇杆整形 | W9 `ad15939`; W10 `6bb3fd1`; W10 `0ed53cd`; W11 `069edf8` | `engine/input/action_map.hpp`: `BeginRebind`, `ShapeAnalogStick2D`；`input_router.hpp`: `RegisterProfile`, `SwitchProfile`；`engine/runtime_2d/input_system_2d.hpp` | `InputSystem2D` 已包装底层接口，但**无正式宿主或脚本入口**调用 `BeginRebind`/`SwitchProfile`/`SetAnalogStickConfig`；`tools/project_builder/nova_builder/action_map.py:L510-543` 生成的 `projectAnalogCalibration`/`projectInputProfiles` 被 `(void)` 直接丢弃（**P0-02**） | `部分接通` | 底层与 `InputSystem2D` 已接，但构建器导出产物未消费且无脚本/宿主调用链；测试 `engine/input/tests/test_input.cpp`、`engine/runtime_2d/tests/test_input_transaction.cpp`、`tools/project_builder/test_action_map.py`；责任包 **CORE-01 / CORE-02** |
| 26 | C14 `ActionInputBuffer`（土狼窗）与 `InputSequenceMatcher`（连招/和弦） | W9 `ad15939`; W10 `6bb3fd1`; W12 `9aea86f` | `engine/input/input_router.hpp`: `ActionInputBuffer`, `InputSequenceMatcher`；`script_bridge_das.cpp:L2718-2719`: `input_consume_buffered`, `input_has_combo_match`；`runtime2d_nano_aot_module.das:L3162-3180` | `Runtime2DApp` / `InputSystem2D` 在固定步推进缓冲与连招并暴露给双脚本桥，但：① 构建器生成的 `projectCombos` 被 `(void)` 丢弃，正式导出工程永远无注册连招（**P0-02**）；② 双桥 `comboId` 截断为 `uint32_t`（**P0-02**）；③ `InputSequenceMatcher::Evaluate` 同帧按压释放顺序与 `consumeOnTrigger` 需复现验收（CORE-02） | `部分接通` | 导出配置未注册 + 64→32 位 ID 截断导致正式游戏连招不可用；测试 `engine/input/tests/test_input.cpp`、`test_input_transaction.cpp`、`tests/reload_dascript/test_world_modes.cpp`；责任包 **CORE-01 / CORE-02** |

---

### 3.9 Asset 驻留分级/热重载与 Memory 直方图/宿主收缩

| # | 能力项 | Wave & 提交 | 公开头 / 正式入口符号 | 核查的正式运行时 / 宿主 / 模板消费者 | 状态 | 缺口事实、恢复测试与责任包 |
| --- | --- | --- | --- | --- | --- | --- |
| 27 | C12 三档资产驻留优先级、项目纹理事务热重载与分类驻留账本 | W9 `44e2f9d`; W10 `1f58327` | `engine/asset/asset_manager.hpp`: `AssetResidencyTier`, `BeginAssetReload`, `QueryResidencyBreakdown`；Runtime2D 自由函数 `ConfigureRuntime2DAssetBudget`, `SetRuntime2DProjectTextureResidencyTier`, `AcquireRuntime2DProjectTextureLease`, `Begin/Commit/RollbackRuntime2DProjectTextureReload`（`runtime_project_textures.cpp:L1462-1736`，**无公开头声明**） | `runtime_project_textures.cpp` 在启动时对核心 UI/初始纹理内部记账，但上述全部外层配置/租约/热换 API **无任何公开头声明且在正式宿主中零调用**，仅 `test_wave_integration.cpp` 手抄前向声明调用；另 2048² RGBA8 封装 `16,777,224 B > 16,777,216 B` 默认上限（**P0-04**） | `仅测试` | 仅内部初始化记账，对外配置/租约/热换能力未公开且仅测试调用；测试 `engine/asset/tests/test_asset.cpp`、`engine/runtime_2d/tests/test_wave_integration.cpp`、`tests/asset_stress/`；责任包 **CORE-03 / CORE-04 / CORE-29 / CORE-35** |
| 28 | C02 8 桶尺寸分桶直方图、分域驻留报告与 `HostMemoryTrimCoordinator` | W9 `50c8cf0`; W10 `1f58327`, `7b9bf47`; W11 `5ab7c59` | `engine/foundation/accounting/memory_residency.hpp`、`host_memory_trim.hpp`；Runtime2D `QueryRuntime2DMemoryResidencyReport`、`TrimRuntime2DHostMemory`（`runtime_project_textures.cpp:L1418-1439`，**无公开头声明**） | `engine/runtime_2d/runtime_app.cpp:L16,4290` 内部前向声明并调用 `QueryRuntime2DMemoryResidencyReport` 推送 C23 `MemoryResidencyTelemetry`；但 `TrimRuntime2DHostMemory` 在全部正式宿主（Windows/Web/Android/iOS）中**零调用**，仅 `test_wave_integration.cpp` 调用 | `部分接通` | 驻留报告已接通内部遥测，显式宿主收缩 `TrimRuntime2DHostMemory` 无公开头且仅测试调用；物理 OS RSS 仍开放；测试 `engine/foundation/tests/test_accounting.cpp`、`test_wave_integration.cpp`；责任包 **CORE-04 / CORE-13 / CORE-20** |

---

### 3.10 Renderer2D 量化 Y-Sort 与 `BatchBreakStats`

| # | 能力项 | Wave & 提交 | 公开头 / 正式入口符号 | 核查的正式运行时 / 宿主 / 模板消费者 | 状态 | 缺口事实、恢复测试与责任包 |
| --- | --- | --- | --- | --- | --- | --- |
| 29 | C10 `SortingMode2D::QuantizedYSort` 与 `BatchBreakStats` 断批统计 | W10 `fb3227b`; W11 `5ab7c59`; W12 `4bb7130` | `engine/rendering/renderer_2d/sorting_group2d.hpp`、`batcher2d.hpp`；`engine/runtime_2d/renderer_2d.hpp:L471-475`: `SetRuntimeWorldYSortRange`, `ClearRuntimeWorldYSortRange`, `IsRuntimeWorldYSortEnabled`, `QueryRuntimeLastBatchBreakStats` | `engine/runtime_2d/runtime_app_render.cpp:L3364-3384`；Web `templates/web/runtime2d_main.cpp.tmpl:L2612-2670` + `runtime2d_host.js.tmpl:L4227-4271`（`batchStats`/`setWorldYSort`/`clearWorldYSort`）；但 Windows/Android/iOS 宿主、双脚本桥及 `PublishSubsystemTelemetry` 均未消费 | `部分接通` | 公开声明在 `renderer_2d.hpp` 且 Web 宿主已接通，但 `PublishSubsystemTelemetry` 未将 `BatchBreakStats` 推入 Wave 12 `RenderBatchShaderTelemetry`（**P0-07**），原生宿主与脚本桥未暴露；测试 `engine/rendering/renderer_2d/tests/test_renderer2d.cpp`、`test_wave_integration.cpp`、`tests/web_host/check.cjs`；责任包 **CORE-33 / CORE-40** |

---

### 3.11 Kernel 顿帧/慢动作与 `FrameTimingRing`

| # | 能力项 | Wave & 提交 | 公开头 / 正式入口符号 | 核查的正式运行时 / 宿主 / 模板消费者 | 状态 | 缺口事实、恢复测试与责任包 |
| --- | --- | --- | --- | --- | --- | --- |
| 30 | C04 `KernelTimeScaleController`（顿帧/时间缩放） | W11 `8b31a6f`; W12 `588ca6e`, `9aea86f` | `engine/kernel/core/kernel.hpp`: `KernelTimeScaleController`, `SetTimeScale`, `TriggerHitstop`；`runtime_app.hpp:L405-410`: `SetGameplayTimeScale`, `TriggerGameplayHitstop`；双脚本桥 `gameplay_trigger_hitstop`, `gameplay_set_time_scale` | `runtime_app.cpp:L4564-4595`、`runtime_app_sim.cpp:L1606`（切世界清停顿）、`runtime_script_world.cpp:L2385-2398`、双脚本桥已接通；但 PostUpdate 失败回滚时**未恢复**倍速与停顿状态（**P0-03**） | `部分接通` | 正常路径已贯通至双脚本桥，但事务回滚泄漏未闭环；测试 `tests/harden_kernel/harden_kernel.cpp`、`engine/runtime_2d/tests/test_runtime_gameplay_w10.cpp`；责任包 **CORE-07 / CORE-30** |
| 31 | C04 `FrameTimingRing` 120 帧分位数环 | W11 `8b31a6f`; W12 `588ca6e` | `engine/kernel/core/kernel.hpp`: `FrameTimingRing`, `FrameTimingSummary`；`runtime_app.hpp:L413`: `QueryFrameTimingSummary`, `ResetFrameTiming` | `runtime_app.cpp:L402,546-568,650-730` 在固定步与渲染阶段自动采样写入 `aux->frameTimingRing`，但 `QueryFrameTimingSummary` 在全部正式宿主与 `PublishSubsystemTelemetry` 中**零调用**（仅 `test_runtime_gameplay_w10.cpp` 读取） | `部分接通` | 采样写入已接通帧循环，但读取出口未接入 C23 `UpdateFrameTiming` 遥测（**P0-07**）或任何正式宿主；测试 `tests/harden_kernel/harden_kernel.cpp`、`test_runtime_gameplay_w10.cpp`；责任包 **CORE-30 / CORE-20** |

---

### 3.12 PAL 震动与显示指标事务

| # | 能力项 | Wave & 提交 | 公开头 / 正式入口符号 | 核查的正式运行时 / 宿主 / 模板消费者 | 状态 | 缺口事实、恢复测试与责任包 |
| --- | --- | --- | --- | --- | --- | --- |
| 32 | C05 `PalHapticsController` 生命周期联动震动 | W11 `b0cb641`; W12 `588ca6e`, `9aea86f`, `c14f88b`, `4bb7130` | `engine/platform/core/haptics.hpp`: `PalHapticsController`；`runtime_app.hpp:L417-430`: `TriggerGamepadHaptics`, `AttachHapticsSink`；`shells/windows_dx12/windows_display_haptics.hpp`: `Win32XInputHapticsSink`；Web `runtime2d_host.js.tmpl` | `runtime_app.cpp:L509-523,585` 已在 `Runtime2DApp` 内部联动生命周期静音与 tick，但：① 脚本 `haptics_pulse` 提交未调用 `TriggerGamepadHaptics`（**P0-01**）；② Windows `windows_host.cpp` 未调用 `host.app.AttachHapticsSink`（**P0-01**）；③ Web `runtime2d_main.cpp.tmpl` 零震动导出，JS 端纯独立实现（**P0-01**）；④ Android/iOS 未接 | `部分接通` | 各分段独立存在但端到端（脚本 → Runtime2D → 平台硬件）完全断开；测试 `tests/harden_pal/pal_harden_runner.cpp`、`shells/windows_dx12/tests/test_windows_display_haptics.cpp`、`tests/web_host/check.cjs`；责任包 **CORE-09** |
| 33 | C05 `DisplayMetricsTransaction` 多屏 DPI / 安全区旋转原子事务 | W11 `b0cb641`; W12 `588ca6e`, `c14f88b` | `engine/platform/core/display_metrics.hpp`: `DisplayMetricsTransaction`；`runtime_app.hpp:L432-438`: `QueryDisplayMetrics`, `StageDisplayMetrics`, `CommitDisplayMetrics`, `RollbackDisplayMetrics` | `windows_host.cpp:L726-745,877-908` 使用宿主独立 `host.displayHaptics` 完成 Win32 DPI/尺寸事务并调 `host.app.UpdateSurface`，但**从未调用** `host.app.StageDisplayMetrics/CommitDisplayMetrics`（导致 `host.app.QueryDisplayMetrics()` 始终停留在初始化快照）；Web/Android/iOS 未接入 | `部分接通` | Windows 宿主与 `Runtime2DApp` 维护两份不同步的 `DisplayMetricsTransaction`；测试 `tests/harden_pal/pal_harden_runner.cpp`、`test_windows_display_haptics.cpp`、`test_runtime_gameplay_w10.cpp`；责任包 **CORE-09 / CORE-45** |

---

### 3.13 C08 着色器包检查器与 `PipelineCacheTelemetry`

| # | 能力项 | Wave & 提交 | 公开头 / 正式入口符号 | 核查的正式运行时 / 宿主 / 模板消费者 | 状态 | 缺口事实、恢复测试与责任包 |
| --- | --- | --- | --- | --- | --- | --- |
| 34 | C08 NVSH v1/v2 C++ 检查器与 `PipelineCacheTelemetry` 运行期卡顿指标 | W11 `c11865f` | `engine/rendering/shader/shader_inspector.hpp`: `InspectShaderPackageSummary`；`engine/rendering/core/pipeline_cache.hpp`: `PipelineCache::Prewarm`, `Telemetry`, `HasRuntimeHitch`, `PipelineCacheTelemetry` | 全仓 `engine/runtime_2d/`、`engine/rendering/`（实现外）与 `shells/` 均**零调用**；仅 `tests/project_shader_recovery/test_shader_diagnostics.cpp` 调用 | `仅测试` | 对应 **P0-07**，未接入 `Runtime2DApp` 着色器加载预热与 Wave 12 `RenderBatchShaderTelemetry`；测试 `tests/project_shader_recovery/test_shader_diagnostics.cpp`；责任包 **CORE-34** |
| 35 | C25 纯 Python `nova_build.py shader-inspect` CLI | W12 `d868868` | `tools/project_builder/nova_build.py`（`shader-inspect`）；`tools/project_builder/nova_builder/shader_inspect.py` | 已正式注册为 `nova_build.py shader-inspect` 离线检查子命令（独立于 C++ `shader_inspector.cpp`） | `已接通` | 纯 Python 离线工具已接通；不替代运行时管线缓存绑定验证；测试 `tools/project_builder/test_dx_workflow.py`；责任包 **CORE-34** |

---

### 3.14 C23 `TelemetryCollector` 与 C24 AI Probe

| # | 能力项 | Wave & 提交 | 公开头 / 正式入口符号 | 核查的正式运行时 / 宿主 / 模板消费者 | 状态 | 缺口事实、恢复测试与责任包 |
| --- | --- | --- | --- | --- | --- | --- |
| 36 | C23 5 域实时遥测（Jobs/UI/VFX/Scripting/MemoryResidency）与 C24 `InspectSceneJson` 暴露 | W3 `3130eaf`; W4 `37bf4e5`; W10 `7b9bf47`; W11 `5ab7c59` | `engine/diagnostics/telemetry.hpp`（严格保持 7 公共头，Shipping 0 符号）；`engine/ai_probe/ai_probe.hpp`；`engine/runtime_2d/runtime_app.hpp:L707-715`: `AttachTelemetryCollector`, `EnableDevObservation`, `InspectDevSceneJson` | `runtime_app.cpp:L4172-4300` `PublishSubsystemTelemetry()` 已在固定步/渲染帧完成时自动推送 5 域至已挂载的 `TelemetryCollector` 并暴露给 `LocalProbe::InspectSceneJson()`；但 **4 个正式宿主均未调用 `AttachTelemetryCollector` / `EnableDevObservation`**（仅测试挂载） | `部分接通` | Runtime2D → C23 → C24 5 域闭环已通，但正式开发壳尚未默认挂载观察器；测试 `engine/runtime_2d/tests/test_runtime_telemetry.cpp`、`test_wave_integration.cpp`、`tests/ai_probe/verify.py`、`tests/diagnostics/verify.py`；责任包 **CORE-20 / CORE-19** |
| 37 | Wave 12 C23/C24 `FrameTimingTelemetry` 与 `RenderBatchShaderTelemetry` | W12 `30f3c5c` | `engine/diagnostics/telemetry.hpp`: `FrameTimingTelemetry`, `RenderBatchShaderTelemetry`, `UpdateFrameTiming`, `UpdateRenderBatchShader`；`engine/ai_probe/ai_probe.cpp:L591-612,1412-1417` | `engine/runtime_2d/runtime_app.cpp` `PublishSubsystemTelemetry()` 及全部宿主均**零调用** `UpdateFrameTiming` / `UpdateRenderBatchShader`；仅 `tests/diagnostics/test_diagnostics.cpp` 与 `tests/ai_probe/test_ai_probe_telemetry.cpp` 手动喂入模拟数据 | `仅测试` | 对应 **P0-07**，实时 `Runtime2DApp` 的 `FrameTimingRing` 与 `BatchBreakStats` 未接入 C23/C24；测试 `tests/diagnostics/verify.py`、`tests/ai_probe/verify.py`；责任包 **CORE-30 / CORE-33 / CORE-34** |

---

### 3.15 C25 Project Builder、SDK 打包、本地化 i18n、增量监视、QA CLI 与 iOS/Metal 契约

| # | 能力项 | Wave & 提交 | 公开头 / 正式入口符号 | 核查的正式运行时 / 宿主 / 模板消费者 | 状态 | 缺口事实、恢复测试与责任包 |
| --- | --- | --- | --- | --- | --- | --- |
| 38 | C25 DX 工作流 CLI（`init`/`doctor`/`check`/`dev`/`vfx-init`/`plugin-init`/`vfx-preflight`） | W1 `b70c059`; W2 `e64e338`; W3 `fb3dd7b`; W4 `038dac3`; W5 `230b557`; W6 `262aeae`; W8 `789a0be` | `tools/project_builder/nova_build.py`、`scaffold.py`、`doctor.py`、`dev_watch.py`、`plugin_scaffold.py`、`pipeline.py` | 全部子命令已正式注册于 `nova_build.py` 并在仓外 E2E 脚手架工程流水线串联执行（含 `ui/themes.json` 与 `vfx/*.effect.json` 增量监视） | `已接通` | CLI 工具与外部工程流水线已接通（注：`starter-2d` 输入配置与图集元数据的运行时消费缺陷已在 #25/#26/#42 单列）；测试 `tools/project_builder/test_dx_workflow.py`、`test_e2e_scaffold_game.py`；责任包 **CORE-01** |
| 39 | C25 正式 SDK 打包、兼容协商与 `upgrade-check`（含 C++ `release_checklist.hpp`） | W1 `bbf657b`; W2 `e64e338` | `tools/project_builder/nova_build.py`（`sdk pack`/`verify`/`upgrade-check`）、`sdk_pack.py`；`engine/packaging/release_checklist.hpp`: `VerifyExternalConsumerManifest` | Python `nova_build.py sdk *` 已接通；C++ `VerifyExternalConsumerManifest` 仅在 `tests/export/test_packaging_runtime.cpp` 调用（外部渠道与正式兼容年限属 TD-006 产品待决） | `部分接通` | Python SDK CLI 已接通；C++ `VerifyExternalConsumerManifest` 无正式宿主消费者（仅测试）；测试 `tools/project_builder/test_sdk_pack.py`、`tests/export/verify.py`；责任包 **CORE-19** |
| 40 | 本地化审计、`{placeholder}` 对等、伪本地化、Translator Pack 与 `qa_cli` 预检门禁 | W3 `9ccd9ea`; W6 `3920ca0`; W7 `18ad52f`, `a565b48` | `tools/project_builder/nova_build.py`（`i18n audit`/`pseudo`/`export-pack`/`import-pack`）、`locale_graph.py`；`tools/qa_cli/nova_qa.py`、`qa_core/pipeline.py`: `run_project_preflight`（`localeAudit`） | `nova_build.py i18n *`、`pipeline.py` 与 `qa_core/pipeline.py` 均已正式接通，坏占位符确定性阻断预检 | `已接通` | 离线本地化工具链与 QA 预检门禁已闭环；测试 `tools/project_builder/test_locale_graph.py`、`tools/qa_cli/test_qa_cli.py`、`test_e2e_scaffold_game.py`；责任包 **CORE-42** |
| 41 | iOS / Metal 宿主清单契约与静态插件合规（`MAC-HANDOFF-REQUIRED`） | W1 `affad42`; W6 `c26ac8c` | `shells/ios/ios_host_manifest.hpp`: `ParseIosHostManifest`；`engine/rendering/rhi/backends/metal/metal_player_contract.hpp`: `MetalHostManifestPreflight`, `MountInitialWithHostManifest` | `shells/ios/ios_host.mm` **未 `#include` 也未调用** `ios_host_manifest.hpp` 或 `metal_player_contract.hpp`；仅 Windows 宿主机单测调用，且无 macOS/Xcode 27+ 实编与物理 iOS Metal/Safari 实测 | `待运行` | 既缺 `ios_host.mm` 源码接线，又受 Mac/Xcode/真机外部条件阻塞；测试 `shells/ios/tests/ios_host_manifest_test.cpp`、`engine/rendering/rhi/backends/metal/tests/run_compute_contract_tests.py`；责任包 **CORE-18 / CORE-19** |
| 42 | C25 图集 `nineSlice` / `flipbook` 元数据校验与 `starter-2d` 脚手架 | W10 `0ed53cd`; W11 `069edf8` | `tools/project_builder/nova_builder/atlas_tiles.py`: `validate_nine_slice`, `validate_flipbook`, `normalize_atlas_entry`；`scaffold.py`；`pipeline.py:L5306` | `pipeline.py` `run_project_check` 校验通过，但 `templates/web/runtime2d_host.js.tmpl`、`runtime2d_main.cpp.tmpl`、`templates/native/native_package.cpp.tmpl` 对 `nineSlice`/`flipbook` 均**零运行时消费** | `部分接通` | 仅构建器静态校验，运行时未消费图集切片元数据；测试 `tools/project_builder/test_action_map.py`、`test_e2e_scaffold_game.py`；责任包 **CORE-01 / CORE-39** |

---

## 四、汇总统计（严格按 42 项核对条目）

| 状态 | 数量 | 占比 | 涵盖条目编号 |
| --- | --- | --- | --- |
| **`已接通`** | **10** | 23.8% | #2, #3, #12, #14, #16, #18, #22, #35, #38, #40 |
| **`部分接通`** | **18** | 42.9% | #6, #7, #8, #15, #17, #19, #20, #25, #26, #28, #29, #30, #31, #32, #33, #36, #39, #42 |
| **`仅测试`** | **11** | 26.2% | #1, #9, #10, #11, #13, #21, #23, #24, #27, #34, #37 |
| **`待运行`** | **3** | 7.1% | #4, #5, #41（均同时存在平台主路径未接线 + Android NDK / Mac Xcode 真机外部阻塞） |
| **`未找到`** | **0** | 0.0% | 无（Wave 1–12 交接与欠项文档所列能力均有对应源码文件，但大量停留在 `仅测试` 或 `部分接通`） |
| **合计** | **42** | 100.0% | 10 + 18 + 11 + 3 + 0 = 42 |

---

## 五、执行记录与文档一致性检查

| 项目 | 记录 |
| --- | --- |
| 日期与执行者 | 2026-12-24 · `core-10`（Claim owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`） |
| 源码修订与工作区 | `HEAD = bc8b5af`，审计范围 `67e1e34..ad91a17`；唯一写入路径 `reports/core/CORE-10.md` |
| 环境 | Windows PowerShell 5.1 / Python 3.11+（纯静态只读源码核验 + 文档校验） |
| 实际核查命令 | `git log --oneline 67e1e34..HEAD`、`git log --stat 0fc5557..ad91a17`、全仓跨目录（`engine/`、`shells/`、`templates/`、`tools/`、`tests/`）符号引用扫描与关键文件逐行读取、`python -B scripts/check_docs.py` |
| 诚实就绪度边界 | 本次只读审计不改变领域成熟度（25 域保持 `L3`，`product_release_gate = BLOCKED`，复杂文本 `certified = false`），Mac/Xcode、Android NDK/真机、非 Adreno GPU、物理 OS RSS 与外部独立游戏继续保持开放 |

---

## 六、分项判定与独立复核（参照 `DEFINITION_OF_DONE.md`）

| 检查号与目标 | 预期或断言引用 | 实测结果 | 判定 | 缺口、负责人与复测条件 |
| --- | --- | --- | --- | --- |
| `CORE-10` Wave 1–12 全量调用链清册 | [CORE_ACCEPTANCE.md#core-10](../../docs/engineering/CORE_ACCEPTANCE.md#core-10) | 42 项全部落地文件/符号/修订/消费者核验，产出 8 项 P0 优先反例 | 通过（只读核对） | 各缺口已精确路由至 `CORE-01/02/03/04/05/06/07/08/09/19/20/23/27/30/33/34/37/38/39/42/43/47/49`，待对应修复包交付实跑回归后由 C26-02 独立复核 |
| 文档规范校验 | `python -B scripts/check_docs.py` | 实跑 `exit 0`：`OK 211 documents, 7 PRDs, 32 ADRs, 7 specs, 45 requirements, 45 scenarios, 45 tasks, 12 experiments, 461 execution units` | 通过 | 零文档/链接错误 |
| 独立复核 | `C26-02`（[CORE_ACCEPTANCE.md#同版工程复核](../../docs/engineering/CORE_ACCEPTANCE.md#同版工程复核)） | 待集成负责人及 C26-02 逐条复查 P0-01..P0-08 并派发对应责任包 | 未测 | 由集成负责人按本报告回填台账并触发下游 `CORE-xx` 复现与修复 |
