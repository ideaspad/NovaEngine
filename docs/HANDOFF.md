# 当前交接

## 2026-12-24 · Wave 8 全栈 E2E 外部游戏流水线与统一零 STL C++20 集成测试（`a565b48..68db489`）

- **Wave 8 核心落地（`a565b48..68db489`，2 个提交，严格遵守 [ADR-0012](adr/0012-stl-boundary.md) 与 [ADR-0022](adr/0022-showcase-regression.md)，详见 [工程欠项](engineering/TECH_DEBT.md)）**：
  1. **Waves 1–7 外部游戏全链路 E2E 流水线与 `starter-2d` 本地化占位符对等（`789a0be`）**：在 [scaffold.py](../tools/project_builder/nova_builder/scaffold.py) 为 `starter-2d` 的 `en.csv` / `zh-CN.csv` 增补含 `{placeholder}` 与复数占位符的 `hud.toast.locale_switched` 及 `hud.toast.burst_summary`；在 [test_e2e_scaffold_game.py](../tools/project_builder/test_e2e_scaffold_game.py) 新增 `test_waves_1_to_7_full_external_game_pipeline`，在仓外独立外部游戏目录串联验证 Waves 1–7 完整开发者流水线（`project_builder` 套件 **258/258** 通过）。
  2. **统一零 STL C++20 全栈集成测试 `nova_wave_integration_tests`（`68db489`）**：在 [engine/runtime_2d/CMakeLists.txt](../engine/runtime_2d/CMakeLists.txt) 与 [test_wave_integration.cpp](../engine/runtime_2d/tests/test_wave_integration.cpp) 落地统一零 STL C++20 集成测试（**278/278** 项检查通过，零 GPU `liveResources` 与零 `HeapAllocator` 泄漏），在单个活跃 `Runtime2DApp` 会话中联合验证 Waves 1–7 全部核心子系统：显式多线程 `InitializeWithWorkers` + 固定步变换/可见性 + C23 `TelemetryCollector` / C24 `LocalProbe` 挂载、启动 JSON 主题挂载/事务切换/坏主题回滚、`"__nova_ui"` 脚本命令（`toast`/`tab`/`confirm`/`vlist`/`chat` 防 `<script>`/`<button>` RML 注入与 `richtext.set`）、C13 `LayoutParagraph` 混合 LTR/RTL + 组合音标 + ZWJ 彩色 Emoji 与 `UiSystem` 字素簇光标编辑（诚实断言 `certified == false`）、多节点 VFX Flipbook/速度拉伸/染色统一覆盖与回滚、C19 反射 `CompareSchemas`/`MigrateRecord`、C24 `InspectSceneJson()`（`jobs`/`uiTheme`/`vfx`/`scripting`）及干净 `Restart()` + `Shutdown()` 零泄漏校验。
- **诚实就绪度与外部阻塞（严禁外推）**：
  - 25 个保留领域成熟度维持 **`L3`（25/25，`0 L4/L5`）**，**`product_release_gate = BLOCKED`**；
  - 复杂文本与 RTL 仍为 **未认证（`certified = false`）**；
  - **macOS / Xcode 27+ 编译与归档（含 Wave 6 iOS/Metal 宿主清单真机实测）、Android NDK 实编与物理 Android 真机复测（含 `StaticLayout` JNI 桥与 Wave 5 清单/`.so` 插件加载）、物理 iOS 真机 Metal/Safari、非 Adreno Android 物理多 GPU（ARM Mali / Immortalis）、正式生产签名与已批工具链锁、第 2 款独立外部游戏及人工 `BLIND-03` / `PILOT-01..04`** 仍为外部阻塞项。

## 2026-12-24 · Wave 7 CLI i18n 工具链、Web 安全富文本/聊天桥与 QA `localeAudit` 门禁（`262aeae..a565b48`）

- **Wave 7 核心落地（`262aeae..a565b48`，3 个提交，严格遵守 [ADR-0012](adr/0012-stl-boundary.md) 与 [ADR-0022](adr/0022-showcase-regression.md)）**：
  1. **`nova_build.py i18n` 统一本地化 CLI 子命令（`18ad52f`）**：在 [nova_build.py](../tools/project_builder/nova_build.py) 暴露 `i18n audit`、`i18n pseudo`、`i18n export-pack`、`i18n import-pack` 四项子命令，直接收口 Wave 6 [locale_graph.py](../tools/project_builder/nova_builder/locale_graph.py) 的覆盖率/`{placeholder}` 审计、伪本地化 CSV 生成与带 SHA-256 冲突检测的 Translator Pack 导入/导出（支持 `--json`），扩展 [test_locale_graph.py](../tools/project_builder/test_locale_graph.py)。
  2. **Web 宿主安全富文本与虚拟化聊天日志桥（`77691a8`）**：在 [runtime2d_main.cpp.tmpl](../templates/web/runtime2d_main.cpp.tmpl) 与 [runtime2d_host.js.tmpl](../templates/web/runtime2d_host.js.tmpl) 暴露安全富文本与聊天日志 WASM/JS 桥（`nova_r2d_ui_rich_text_set` / `setRichText`、`nova_r2d_chat_create` / `createChatLog`、`nova_r2d_chat_push` / `pushChatMessage`、`nova_r2d_chat_stats_json` / `chatStats`），严格按零 STL RML 转义防注入，扩展 [check.cjs](../tests/web_host/check.cjs) 与 [ime.cjs](../tests/web_host/ime.cjs)。
  3. **QA CLI `localeAudit` 占位符对等预检门禁（`a565b48`）**：在 [qa_core/pipeline.py](../tools/qa_cli/qa_core/pipeline.py) `run_project_preflight()` 直接接入结构化 `localeAudit` 报告，在 `{placeholder}` 失配或格式语法损坏时确定性阻断预检并输出逐语种覆盖率与缺键告警（[test_qa_cli.py](../tools/qa_cli/test_qa_cli.py)）。
- **诚实就绪度与外部阻塞（严禁外推）**：
  - 25 个保留领域成熟度维持 **`L3`（25/25，`0 L4/L5`）**，**`product_release_gate = BLOCKED`**；
  - 复杂文本与 RTL 仍为 **未认证（`certified = false`）**；
  - **Android NDK 实编、物理 Android 真机复测（含 `StaticLayout` JNI 桥与 Wave 5 清单/`.so` 插件加载）、macOS / Xcode 27+ 编译与归档（含 Wave 6 iOS/Metal 宿主清单真机实测）、物理 iOS 真机 Metal/Safari、非 Adreno Android 物理多 GPU（ARM Mali / Immortalis）、正式生产签名与已批工具链锁、第 2 款独立外部游戏及人工 `BLIND-03` / `PILOT-01..04`** 仍为外部阻塞项。

## 2026-12-24 · Wave 6 iOS/Metal 清单对等、本地化审计/伪本地化/翻译包与增量监视（`230b557..262aeae`）

- **Wave 6 核心落地（`230b557..262aeae`，3 个提交，严格遵守 [ADR-0012](adr/0012-stl-boundary.md) 与 [ADR-0022](adr/0022-showcase-regression.md)）**：
  1. **iOS / Metal 宿主清单对等与 App Store 静态插件合规（`c26ac8c`，`HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED`）**：在 [ios_host_manifest.hpp](../shells/ios/ios_host_manifest.hpp) 与 [metal_player_contract.hpp](../engine/rendering/rhi/backends/metal/metal_player_contract.hpp) 新增零 STL、零 ObjC++ 宿主清单解析、校验与诊断格式化（`ParseIosHostManifest`、`ParseIosHostManifestWithThemes`、`ResolveIosWorkerPolicy`、`ValidateIosUiThemeId`、`ValidateIosThemesJsonDocument`、`FormatIosHostManifestDiagnosticLine` 及解耦的 `MetalHostManifestPreflight` / `ValidateMetalHostManifestPreflight` / `MountInitialWithHostManifest`），对齐 `runtime.workerThreads`（`0..8` / `"auto"` 按平台确定性钳位）与 `ui.defaultTheme` / `ui/themes.json`，并严格执行 iOS 静态插件策略（对 `.dylib`/`.so`/`.dll`/`.framework` 等动态插件路径或动态链接失败关闭返回 `ErrorCode::UnsupportedPlatform` / `HostManifestDynamicPluginUnsupported`，仅放行声明的静态内置插件元数据），覆盖宿主机单测 [ios_host_manifest_test.cpp](../shells/ios/tests/ios_host_manifest_test.cpp) 与 [test_metal_compute_and_enhancements.cpp](../engine/rendering/rhi/backends/metal/tests/test_metal_compute_and_enhancements.cpp)（[run_compute_contract_tests.py](../engine/rendering/rhi/backends/metal/tests/run_compute_contract_tests.py)）；**明确边界：仅限 Windows 宿主机契约测试（`HOST CONTRACT ONLY`），macOS / Xcode 27+ 实编、Archive、签名与物理 iOS Metal/Safari 真机仍需 Mac 交接验证（`MAC-HANDOFF-REQUIRED`）**。
  2. **本地化作者审计、`{placeholder}` 对等校验、伪本地化生成器与 Translator Pack 导出/回导（`3920ca0`）**：在 [locale_graph.py](../tools/project_builder/nova_builder/locale_graph.py) 与 [pipeline.py](../tools/project_builder/nova_builder/pipeline.py) 落地 `parse_locale_csv` / `serialize_locale_csv`、`parse_message_placeholders`、`scan_project_locale_references`（`.rml` `data-loc`/`tr()` 与 `.das` `tr()`）、`audit_locale_tables`（逐语种覆盖率、未翻译率、占位符对等/语法硬错与缺键告警）、确定性伪本地化生成（`generate_pseudo_locale_text` / `generate_pseudo_locale_csv`，默认 35% 扩长、可选伪 RTL BiDi 隔离、保 `{placeholder}`）及带 SHA-256 冲突检测的 JSON 翻译包工具（`export_translator_pack_json` / `import_translator_pack_json`），覆盖 [test_locale_graph.py](../tools/project_builder/test_locale_graph.py)；Wave 7 在 [qa_core/pipeline.py](../tools/qa_cli/qa_core/pipeline.py) 的 `run_project_preflight()` 直接接入结构化 `localeAudit` 摘要，对 `{placeholder}` 失配/畸形语法确定性阻断预检并清晰输出缺键覆盖率告警（[test_qa_cli.py](../tools/qa_cli/test_qa_cli.py)）。
  3. **增量 `dev` 监视器 `ui/themes.json` 与定向 `vfx/*.effect.json` 预检诊断（`262aeae`）**：在 [dev_watch.py](../tools/project_builder/nova_builder/dev_watch.py) 增强 `ui/themes.json` 校验、受影响 `vfx/*.effect.json` 定向 `vfx-preflight` 与每轮 `elapsedMs` / `changedDomains` / `vfxPreflight` 结构化输出（人类可读与 NDJSON `--json` 双模式），扩展 [test_dx_workflow.py](../tools/project_builder/test_dx_workflow.py)。
- **诚实就绪度与外部阻塞（严禁外推）**：
  - 25 个保留领域成熟度维持 **`L3`（25/25，`0 L4/L5`）**，**`product_release_gate = BLOCKED`**；
  - 复杂文本与 RTL 仍为 **未认证（`certified = false`）**；
  - **Android NDK 实编、物理 Android 真机复测（含 `StaticLayout` JNI 桥与 Wave 5 清单/`.so` 插件加载）、macOS / Xcode 27+ 编译与归档（含 Wave 6 iOS/Metal 宿主清单真机实测）、物理 iOS 真机 Metal/Safari、非 Adreno Android 物理多 GPU（ARM Mali / Immortalis）、正式生产签名与已批工具链锁、第 2 款独立外部游戏及人工 `BLIND-03` / `PILOT-01..04`** 仍为外部阻塞项。

## 2026-12-24 · Wave 5 Runtime2D 富文本/聊天桥、Android 清单对等、VFX 三路径统一与 E2E 扩展（`d65c9df..230b557`）

- **Wave 5 核心落地（`d65c9df..230b557`，4 个提交，严格遵守 [ADR-0012](adr/0012-stl-boundary.md) 与 [ADR-0022](adr/0022-showcase-regression.md)）**：
  1. **Runtime2D 安全富文本与虚拟化聊天日志及 `"__nova_ui"` 脚本命令桥**（`db0171e`）：在 [runtime_app_ui_assets.cpp](../engine/runtime_2d/runtime_app_ui_assets.cpp) 与 [runtime_ui_transaction.cpp](../engine/runtime_2d/runtime_ui_transaction.cpp) 接通 Runtime2D 安全富文本门面（`SetRuntimeUiRichText`）与托管虚拟化聊天槽位（`CreateRuntimeUiChatLog`、`DestroyRuntimeUiChatLog`、`PushRuntimeUiChatMessage`、`ClearRuntimeUiChatLog`、`SetRuntimeUiChatChannelFilter`、`ScrollRuntimeUiChatLog`、`PinRuntimeUiChatLogBottom`、`PushRuntimeUiChatHistory`、`RecallRuntimeUiChatHistoryPrev`/`Next`、`QueryRuntimeUiChatLogStats`/`Range`/`Message`），并在 `"__nova_ui"` 脚本事务桥暴露 `richtext.set`、`chat.create`、`chat.push`、`chat.filter`、`chat.scroll`、`chat.history_push`、`chat.clear`、`chat.destroy`（沿用事务失败回滚与零 STL 契约），扩展 [test_runtime_ui_components.cpp](../engine/runtime_2d/tests/test_runtime_ui_components.cpp)。
  2. **Android Native 宿主清单对等（`workerThreads`、`ui.defaultTheme` 与 `.so` 插件契约）**（`4ea8649`）：在 [startup_diagnostics.hpp](../shells/android/game/startup_diagnostics.hpp) / [startup_diagnostics.cpp](../shells/android/game/startup_diagnostics.cpp)、[game_bridge.cpp](../shells/android/game/game_bridge.cpp) 与 [game_device.hpp](../shells/android/game/game_device.hpp) / [game_device.cpp](../shells/android/game/game_device.cpp) 落地零 STL 清单解析与诊断（`ParseAndroidHostManifest`、`ResolveAndroidWorkerPolicy`、`ValidateAndroidUiThemeId`、`ValidateAndroidPluginRelativeSoPath`、`ComputeAndroidSha256`、`ExtractAndroidManifestUiObjectSlice`、`FormatHostManifestDiagnosticLine` 及 `AndroidPluginSession` 对接 Wave 3 `nova_extension_loader.h`），覆盖主机侧测试 [test_android_host_manifest.cpp](../tests/android/test_android_host_manifest.cpp) 与 [test_android_host_manifest.py](../tests/android/test_android_host_manifest.py)；**明确边界：仅通过 Windows 宿主机单测与契约验证，Android NDK 实编与物理 Android 真机 `.so` 加载/运行尚未验证**。
  3. **VFX Flipbook、速度拉伸公告板与动态覆盖三路径统一（CPU / Analytic / Compute）**（`ff9006f`）：在 [vfx_canvas_output.hpp](../engine/runtime_2d/vfx_canvas_output.hpp) / [vfx_canvas_output.cpp](../engine/runtime_2d/vfx_canvas_output.cpp) 与 [live_vfx_multi_node.hpp](../engine/runtime_2d/presentation/vfx/live_vfx_multi_node.hpp) 落地按位一致的 Flipbook UV 求值与配置映射（`VfxFlipbookParams`、`EvaluateVfxFlipbook`、`ApplyVfxFlipbookUv`、`ToAnalyticConfig`、`ToComputeConfig`）、速度拉伸映射（`VfxStretchedBillboardParams::ToAnalyticConfig`/`ToComputeConfig`）、`VfxRuntimeOverrideTable::StageFlipbook`/`StageStretch` 及多节点事务性统一覆盖与三路径统一缓冲快照（`LiveVfxUnifiedOverrideConfig`、`LiveVfxNodeUniformSnapshot`、`ApplyUnifiedOverrides`、`BuildNodeUniformSnapshot`，坏输入全量回滚），扩展 [test_runtime_vfx_bridge.cpp](../tests/presentation/runtime_vfx/test_runtime_vfx_bridge.cpp)。
  4. **E2E `plugin-init` + `vfx-init` 全链路旅程与 Wave 6 增量监视增强**（`230b557` 及本轮）：扩展 [test_e2e_scaffold_game.py](../tools/project_builder/test_e2e_scaffold_game.py) 覆盖仓外 `plugin-init` + `vfx-init` → `vfx-preflight` → `check` → `export --target web` → `validate` 完整开发者旅程；并在 [dev_watch.py](../tools/project_builder/nova_builder/dev_watch.py) 增强 `ui/themes.json` 校验、受影响 `vfx/*.effect.json` 定向预检与每轮 `elapsedMs` / `changedDomains` / `vfxPreflight` 结构化输出（[test_dx_workflow.py](../tools/project_builder/test_dx_workflow.py)）。
- **诚实就绪度与外部阻塞（严禁外推）**：
  - 25 个保留领域成熟度维持 **`L3`（25/25，`0 L4/L5`）**，**`product_release_gate = BLOCKED`**；
  - 复杂文本与 RTL 仍为 **未认证（`certified = false`）**；
  - **Android NDK 实编、物理 Android 真机复测（含 `StaticLayout` JNI 桥与 Wave 5 清单/`.so` 插件加载）、macOS / Xcode 27+ 编译与归档、物理 iOS 真机 Metal/Safari、非 Adreno Android 物理多 GPU（ARM Mali / Immortalis）、正式生产签名与已批工具链锁、第 2 款独立外部游戏及人工 `BLIND-03` / `PILOT-01..04`** 仍为外部阻塞项。

## 2026-12-24 · Wave 4 运行时遥测接线、Compute 动态覆盖、安全富文本/聊天、Windows 清单插件与 DX 脚手架（`9ccd9ea..d65c9df`）

- **Wave 4 核心落地（`9ccd9ea..d65c9df`，5 个功能提交 + Wave 3 文档同步，严格遵守 [ADR-0012](adr/0012-stl-boundary.md) 与 [ADR-0022](adr/0022-showcase-regression.md)）**：
  1. **Runtime2D 实时子系统遥测接入 C23 `TelemetryCollector` 与 C24 AI Probe**（`37bf4e5`）：在 [runtime_app.hpp](../engine/runtime_2d/runtime_app.hpp)、[runtime_app.cpp](../engine/runtime_2d/runtime_app.cpp) 与 [runtime_app_render.cpp](../engine/runtime_2d/runtime_app_render.cpp) 新增 `AttachTelemetryCollector` / `QueryTelemetryCollector` / `PublishSubsystemTelemetry`，在固定步与渲染帧完成时将实时 `JobPoolTelemetry`、`UiSubsystemTelemetry`、`VfxSubsystemTelemetry`、`ScriptHotReloadTelemetry` 推入 C23 `TelemetryCollector` 并暴露至 C24 `InspectSceneJson()`（Shipping 档 `NOVA_SHIPPING` / `NOVA_DIAG_SHIPPING` 严格编译剔除，零发射符号），新增回归 [test_runtime_telemetry.cpp](../engine/runtime_2d/tests/test_runtime_telemetry.cpp)。
  2. **`ComputeParticleRuntime` 接入 128 B/96 B 统一缓冲、事务性动态覆盖与两级级联边界**（`8838fc6`）：在 [compute_runtime.hpp](../engine/vfx/compute/compute_runtime.hpp) / [compute_runtime.cpp](../engine/vfx/compute/compute_runtime.cpp) 落地每发射器与每组 128 B `ComputeSimUniformsGpu` / 96 B `ComputeDrawUniformsGpu` 快照（`EmitterUniformSnapshots`、`GroupUniformSnapshots`、`PackGroupDrawUniformsForViewport`）、事务性每实例动态覆盖/速度拉伸/Flipbook 配置（`SetInstanceDynamicOverrides`、`SetInstanceStretchBillboard`、`SetInstanceFlipbook`、`CommitInstanceConfig`、`RollbackInstanceConfig`）与有界两级死亡级联调度上限（`SetCascadeDispatchLimits`、`LastRoundCascadeDispatchPlan`），新增回归 [test_vfx_compute_overrides.cpp](../tests/presentation/runtime_vfx/test_vfx_compute_overrides.cpp)。
  3. **零 STL 安全富文本净化器、虚拟化聊天日志与输入历史环（`WSTACK-21`）**（`94cc66d`）：在 [ui_dom.hpp](../engine/ui/ui_dom.hpp)、[rmlui_data_model.cpp](../engine/ui/rmlui_data_model.cpp) 与 [ui_window_stack.hpp](../engine/ui/window_stack/ui_window_stack.hpp) / [ui_window_stack.cpp](../engine/ui/window_stack/ui_window_stack.cpp) 落地零 STL 安全内联富文本解析与严格 XML 转义 RML 净化（`ParseSafeRichText`、`RenderRichTextToSafeRml`、`UiRichTextDocument`）及有界环形缓冲虚拟化聊天日志与带草稿保留的输入历史控制器（`UiChatLogController`），扩展 [c15_components_suites.hpp](../tests/ui_window_stack/c15_components_suites.hpp) / [test_ui_window_stack.cpp](../tests/ui_window_stack/test_ui_window_stack.cpp) / [tests/ui_window_stack/verify.py](../tests/ui_window_stack/verify.py)。
  4. **Windows DX12 冷启动 UI 主题自动挂载与原生 `.dll` 插件清单加载器**（`c81aa8a`）：在 [windows_manifest_wiring.hpp](../shells/windows_dx12/windows_manifest_wiring.hpp) / [windows_manifest_wiring.cpp](../shells/windows_dx12/windows_manifest_wiring.cpp)、[windows_plugin_wiring.hpp](../shells/windows_dx12/windows_plugin_wiring.hpp)、[windows_startup.hpp](../shells/windows_dx12/windows_startup.hpp) 与 [windows_host.cpp](../shells/windows_dx12/windows_host.cpp) 接入冷启动清单 `ui.defaultTheme` / `ui.themesJson` 自动解析挂载（`ParseWindowsManifestUiThemeConfig`、`IsValidWindowsUiThemeId`）以及原生 `.dll` 插件清单加载与逆序卸载（`LoadWindowsPluginSession`、`UnloadWindowsManifestPlugins`，加载前 SHA-256 预检与失败全量回滚零句柄泄漏），新增回归 [test_win32_plugin.c](../shells/windows_dx12/tests/test_win32_plugin.c) 与 [test_windows_manifest_wiring_wave4.cpp](../shells/windows_dx12/tests/test_windows_manifest_wiring_wave4.cpp)。
  5. **`nova_build.py plugin-init` 与 `vfx-init` CLI 及 Wave 5 E2E 旅程扩展**（`038dac3` 及 Wave 5）：在 [nova_build.py](../tools/project_builder/nova_build.py) 与 [plugin_scaffold.py](../tools/project_builder/nova_builder/plugin_scaffold.py) 新增仓外纯 C99 原生插件脚手架 `plugin-init` 与 4 项 Schema-2 特效预设生成 `vfx-init`（严格执行 ADR-0022 仓内拒载），覆盖 [test_dx_workflow.py](../tools/project_builder/test_dx_workflow.py) 并扩展 [test_e2e_scaffold_game.py](../tools/project_builder/test_e2e_scaffold_game.py) 串联 `vfx-init` → `vfx-preflight` → `check` → `export --target web` 与 `plugin-init` 全链路验证。
- **诚实就绪度与外部阻塞（严禁外推）**：
  - 25 个保留领域成熟度维持 **`L3`（25/25，`0 L4/L5`）**，**`product_release_gate = BLOCKED`**；
  - 复杂文本与 RTL 仍为 **未认证（`certified = false`）**；
  - **Android NDK 实编与新 `StaticLayout` JNI 桥物理 Android 真机复测、macOS / Xcode 27+ 编译与归档、物理 iOS 真机 Metal/Safari、非 Adreno Android 物理多 GPU（ARM Mali / Immortalis）、正式生产签名与已批工具链锁、第 2 款独立外部游戏及人工 `BLIND-03` / `PILOT-01..04`** 仍为外部阻塞项。

## 2026-12-24 · Wave 3 跨子系统运行时闭环、动态插件加载与工具链加固（`2cb0713..9ccd9ea`）

- **Wave 3 核心落地（`2cb0713..9ccd9ea`，8 个提交，严格遵守 [ADR-0012](adr/0012-stl-boundary.md) 与 [ADR-0022](adr/0022-showcase-regression.md)）**：
  1. **Web 宿主字素簇安全选区、IME 组合双提交防护与运行时 UI 主题桥**（`fdb9a34`）：在 [runtime2d_host.js.tmpl](../templates/web/runtime2d_host.js.tmpl) 与 [runtime2d_main.cpp.tmpl](../templates/web/runtime2d_main.cpp.tmpl) 暴露字素簇安全编辑/选区导出（`nova_r2d_text_select_all`、`nova_r2d_text_move_caret`、`nova_r2d_text_delete`、`nova_r2d_text_delete_selection`、`nova_r2d_text_replace_selection`、`nova_r2d_text_selection_json`）、`compositionend` 后置非组合 `input` 双提交防护，以及运行时 UI 主题切换桥（`nova_r2d_switch_ui_theme`、`nova_r2d_active_ui_theme`），扩展 [check.cjs](../tests/web_host/check.cjs) 与 [ime.cjs](../tests/web_host/ime.cjs) 回归；复杂文本仍为未认证（`certified = false`）。
  2. **Runtime2D 脚本驱动 `confirm.*` / `vlist.*` UI 命令桥与只读状态反馈**（`21d8faa`）：在 [runtime_ui_transaction.cpp](../engine/runtime_2d/runtime_ui_transaction.cpp)、[runtime_script_world.cpp](../engine/runtime_2d/runtime_script_world.cpp) 与 [script_world_api.hpp](../engine/runtime_2d/script_world_api.hpp) 接入脚本暂存/事务提交 `confirm.push` / `confirm.dismiss` 与 `vlist.create` / `vlist.set_count` / `vlist.scroll` / `vlist.scroll_to` / `vlist.select` / `vlist.destroy`（沿用 `theme.switch` / `toast.*` / `tab.select` 失败回滚语义），新增非虚只读状态反馈（`ScriptUiStateFeedback`、`ScriptUiConfirmResultFeedback`、`ScriptUiVirtualListRangeFeedback`、`QueryUiStateFeedback` / `LastUiConfirmResult` / `QueryUiVirtualListRange`，保持零 STL、零 RmlUi 暴露与冻结 ABI），扩展 [test_runtime_ui_components.cpp](../engine/runtime_2d/tests/test_runtime_ui_components.cpp)。
  3. **VFX Compute GPU 着色器动态覆盖、速度拉伸、Flipbook UV 与两级级联对齐**（`3ea3bbe`）：在 [compute_kernels.hpp](../engine/vfx/compute/compute_kernels.hpp) / [compute_kernels.cpp](../engine/vfx/compute/compute_kernels.cpp) 与 [particle_compute_kernels.slang](../engine/vfx/compute/shaders/particle_compute_kernels.slang) / [particle_compute_draw.slang](../engine/vfx/compute/shaders/particle_compute_draw.slang) 落地 128 B `ComputeSimUniformsGpu` 与 96 B `ComputeDrawUniformsGpu`（前段位兼容历史布局），支持每实例动态覆盖（`ComputeDynamicOverrides`）、速度拉伸公告板（`ComputeStretchBillboardConfig` / `EvaluateComputeStretchBillboard`）、Flipbook UV（`ComputeFlipbookConfig` / `EvaluateComputeFlipbook`）及有界两级死亡级联调度计划（`BuildTwoLevelCascadeDispatchPlan`），扩展 [test_vfx_compute_plan.cpp](../engine/vfx/tests/test_vfx_compute_plan.cpp)。
  4. **VFX Schema-2 预设模板、NEF1 检查器 CLI 与 Flipbook/Stretch 校验**（`400ea0d`）：在 [nef1_compiler.cpp](../engine/vfx/data/nef1_compiler.cpp)、[nef1_cook_cli.cpp](../engine/vfx/data/nef1_cook_cli.cpp) 与 [vfx_data_loader.cpp](../engine/vfx/data/vfx_data_loader.cpp) 新增 `nova_vfx_cook_cli init-preset <burst_sparks|smoke_plume|hit_flash|weapon_trail>`（4 项 Schema-2 作者预设）、`nova_vfx_cook_cli inspect <file.nef1> [--json]` 烘焙包检查器以及 `flipbook` / `stretch` 严格解析校验，扩展 [test_vfx_data_loader.cpp](../engine/vfx/tests/test_vfx_data_loader.cpp)。
  5. **跨平台纯 C99 动态插件加载器与 Windows DLL 热升级实测**（`551cd75`）：在 [nova_extension_loader.h](../engine/extension/nova_extension_loader.h) / [nova_extension_loader.c](../engine/extension/nova_extension_loader.c)（[CMakeLists.txt](../engine/extension/CMakeLists.txt)）实现零 STL 跨平台动态库加载器（Win32 `LoadLibraryW` / POSIX `dlopen(RTLD_NOW | RTLD_LOCAL)` / Emscripten WASM 与 iOS 静态构建失败关闭返回 `NOVA_EXT_ERR_UNSUPPORTED`；提供加载前校验回调 `NovaDynamicPluginValidateFn` 与 `NovaDynamicPlugin_LoadIntoHost` / `LoadIntoSlot` / `UpgradeInHost` 零 OS 句柄泄漏保障），新增真实 Windows DLL 热升级测试 [test_dynamic_plugin_loader.cpp](../engine/extension/tests/test_dynamic_plugin_loader.cpp)（[test_plugin_v1.c](../engine/extension/tests/test_plugin_v1.c)、[test_plugin_v2.c](../engine/extension/tests/test_plugin_v2.c)）。
  6. **C23 `TelemetryCollector` 四子系统快照与 C24 AI Probe `InspectSceneJson` 暴露**（`3130eaf`）：在 [telemetry.hpp](../engine/diagnostics/telemetry.hpp) / [telemetry.cpp](../engine/diagnostics/telemetry.cpp) 新增定长零分配 `TelemetryCollector` 与四类子系统 POD 快照（`JobPoolTelemetry`、`UiSubsystemTelemetry`、`VfxSubsystemTelemetry`、`ScriptHotReloadTelemetry`、`SubsystemTelemetrySnapshot`，保持 `engine/diagnostics/` 精确 7 公共头不变，Shipping 下严格编译剔除）；在 [ai_probe.hpp](../engine/ai_probe/ai_probe.hpp) / [ai_probe.cpp](../engine/ai_probe/ai_probe.cpp) 经 `DiagnosticsSources::telemetryCollector` 与 `LocalProbe::SetTelemetryCollector` 将 `jobs`、`uiTheme`、`vfx`、`scripting` 暴露至 `InspectSceneJson()`，新增 [test_ai_probe_telemetry.cpp](../tests/ai_probe/test_ai_probe_telemetry.cpp)、[test_ai_probe_shipping.cpp](../tests/ai_probe/test_ai_probe_shipping.cpp) 与 [tests/ai_probe/verify.py](../tests/ai_probe/verify.py) 并扩展 [test_diagnostics.cpp](../tests/diagnostics/test_diagnostics.cpp) / [purity_probe.cpp](../tests/diagnostics/purity_probe.cpp) / [tests/diagnostics/verify.py](../tests/diagnostics/verify.py)。
  7. **`starter-2d` 丰富化模板 E2E 开发者旅程与 QA CLI 预检门禁**（`fb3dd7b`、`9ccd9ea`）：在 [scaffold.py](../tools/project_builder/nova_builder/scaffold.py) 与 [pipeline.py](../tools/project_builder/nova_builder/pipeline.py) 丰富仓外 `starter-2d` 脚手架（多主题令牌 `theme_tokens.rcss` / `themes.json`、别名字段元数据、VFX 与 i18n）并新增完整端到端开发者旅程回归 [test_e2e_scaffold_game.py](../tools/project_builder/test_e2e_scaffold_game.py)；在 [nova_qa.py](../tools/qa_cli/nova_qa.py) 与 [qa_core/pipeline.py](../tools/qa_cli/qa_core/pipeline.py) 接入 `preflight` 子命令及 `build`/`run`/`replay`/`session-qa02` 可选 `--preflight` 预检门禁（[test_qa_cli.py](../tools/qa_cli/test_qa_cli.py)）。
- **诚实就绪度与外部阻塞（严禁外推）**：
  - 25 个保留领域成熟度维持 **`L3`（25/25，`0 L4/L5`）**，**`product_release_gate = BLOCKED`**；
  - 复杂文本与 RTL 仍为 **未认证（`certified = false`）**；
  - **Android NDK 实编与新 `StaticLayout` JNI 桥物理 Android 真机复测、macOS / Xcode 27+ 编译与归档、物理 iOS 真机 Metal/Safari、非 Adreno Android 物理多 GPU（ARM Mali / Immortalis）、正式生产签名与已批工具链锁、第 2 款独立外部游戏及人工 `BLIND-03` / `PILOT-01..04`** 仍为外部阻塞项。

## 2026-12-24 · Wave 2 跨子系统运行时接线与 DX 统一（`affad42..2cb0713`）及 QA 预检接入

- **Wave 2 核心接线（`affad42..2cb0713`，7 个功能提交 + Wave 1 文档同步 `2cb0713`，保持 [ADR-0012](adr/0012-stl-boundary.md) 与 [ADR-0022](adr/0022-showcase-regression.md)）**：
  1. **DirectWrite 布局查询与 RGBA8 彩色 Emoji 图集接入 RmlUi / UiSystem**（`e4a8e35`）：在 [rmlui_bridge.cpp](../engine/ui/rmlui_bridge.cpp)、[rmlui_bridge_private.h](../engine/ui/rmlui_bridge_private.h) 与 [rmlui_font_bridge.cpp](../engine/ui/rmlui_font_bridge.cpp) 接通 DirectWrite 段落/光标/命中/选区查询（`TryBuildDirectWriteParagraphLayout` / `TryQueryDirectWriteCaret` / `TryHitTestDirectWritePoint` / `TryQueryDirectWriteSelectionRects`）及 `RGBA8` 彩色 Emoji 图集页上传与提交追踪（`EnsureColorPageTexture` / `UploadColorPageTextureToRml` / `NotifyColorPagesSubmitted`），补充 [ui_host.cpp](../tests/font_runs/ui_host.cpp) 回归；复杂文本仍为未认证（`certified = false`）。
  2. **Android `StaticLayout` 复杂文本簇/BiDi/光标 JNI 桥接**（`2d318e9`）：在 [GameActivity.java.tmpl](../templates/android/GameActivity.java.tmpl) 与 [android_font.hpp](../shells/android/game/android_font.hpp) / [android_font.cpp](../shells/android/game/android_font.cpp) 补齐 `StaticLayout` 字素簇、BiDi 运行段、光标与选区 JNI 桥接，新增主机 Mock JNI 与布局测试（[test_android_text_bridge.py](../tests/android/test_android_text_bridge.py)、[test_android_text_bridge_jni.cpp](../tests/android/test_android_text_bridge_jni.cpp)、[test_android_text_layout.cpp](../tests/android/test_android_text_layout.cpp)）；**Android NDK 实编与物理 Android 真机复测仍未验证**。
  3. **Runtime2D UI 主题、虚拟列表与 Toast/Tab/Confirm 生命周期接线**（`07dcd47`）：在 [runtime_app_ui_assets.cpp](../engine/runtime_2d/runtime_app_ui_assets.cpp) 与 [runtime_ui_transaction.cpp](../engine/runtime_2d/runtime_ui_transaction.cpp) 接入事务性主题配置/切换（`MountRuntimeUiThemeConfigJson` / `SwitchRuntimeUiTheme`）、虚拟列表、Toast 队列、标签页组及模态确认弹窗事务与回滚，新增 [test_runtime_ui_components.cpp](../engine/runtime_2d/tests/test_runtime_ui_components.cpp)。
  4. **VFX 混合动态参数覆盖、执行遥测与 Runtime2D NEF1 计划事务**（`febca69`）：在 [vfx_system.hpp](../engine/vfx/vfx_system.hpp) / [vfx_system.cpp](../engine/vfx/vfx_system.cpp)、[vfx_cpu_runtime.hpp](../engine/vfx/vfx_cpu_runtime.hpp) / [vfx_cpu_runtime.cpp](../engine/vfx/vfx_cpu_runtime.cpp) 与 [runtime_vfx_transaction.cpp](../engine/runtime_2d/runtime_vfx_transaction.cpp) 接通每实例动态覆盖（`VfxInstanceOverrides` / `SetEffectOverrides` / `StageEffectOverrides` / `TriggerEffectBurst`）、执行遥测与 Runtime2D NEF1 计划事务，扩展 [test_runtime_vfx_bridge.cpp](../tests/presentation/runtime_vfx/test_runtime_vfx_bridge.cpp)。
  5. **`runtime.workerThreads` 清单配置接入 Native 与 Web 宿主**（`4fe6c12`）：在 [runtime_app.cpp](../engine/runtime_2d/runtime_app.cpp)、[windows_worker_config.hpp](../shells/windows_dx12/windows_worker_config.hpp)、[windows_manifest_wiring.hpp](../shells/windows_dx12/windows_manifest_wiring.hpp) / `windows_manifest_wiring.cpp`、[windows_startup.hpp](../shells/windows_dx12/windows_startup.hpp)、[windows_host.cpp](../shells/windows_dx12/windows_host.cpp)、[native_package.cpp.tmpl](../templates/native/native_package.cpp.tmpl) 与 [runtime2d_main.cpp.tmpl](../templates/web/runtime2d_main.cpp.tmpl) 接通启动前解析 `runtime.workerThreads`（非法值失败关闭，Emscripten/WASM 统一钳位 0 线程内联，记录启动诊断），新增 [manifest_worker_wiring.cpp](../tests/job_stress/manifest_worker_wiring.cpp)。
  6. **C19 反射 Schema 演进与别名迁移接入 daScript 热重载**（`69ce1b9`）：在 [dascript_reload.hpp](../engine/modules/dascript/reload/dascript_reload.hpp) / [dascript_reload.cpp](../engine/modules/dascript/reload/dascript_reload.cpp) 与 [script_bridge_das.cpp](../engine/runtime_2d/script_bridge_das.cpp) 接入 `DaScriptEvolutionSummary`、`CompatibilityPolicy`、`ResolveActiveFieldByNameOrAlias`、`CompareActiveProgramSchema` 与 `ExportInstanceToPropertyBag`（保持零 STL 及 Shipping 排除边界），扩展 [test_dascript_ergonomics.cpp](../tests/reload_dascript/test_dascript_ergonomics.cpp) 与 [test_shipping_exclusion.cpp](../tests/reload_dascript/test_shipping_exclusion.cpp)。
  7. **`nova_build.py` 统一 `sdk` / `dev` / `vfx-preflight` CLI 与 `nova_qa.py` 预检接入**（`e64e338` 及 Wave 3）：[nova_build.py](../tools/project_builder/nova_build.py) 统一收口 `sdk`（`pack`/`verify`/`upgrade-check`）、`dev` 增量轮询监视（[dev_watch.py](../tools/project_builder/nova_builder/dev_watch.py)）与 `vfx-preflight`（Schema-1/Schema-2 验证与预算预检），补充 [test_dx_workflow.py](../tools/project_builder/test_dx_workflow.py)；[nova_qa.py](../tools/qa_cli/nova_qa.py) 与 [pipeline.py](../tools/qa_cli/qa_core/pipeline.py) 新增 `preflight` 子命令及 `build`/`run`/`replay`/`session-qa02` 可选 `--preflight` 预检门禁，在运行期 QA 前统一校清单、脚本、语言表与 Schema-2 VFX（[test_qa_cli.py](../tools/qa_cli/test_qa_cli.py)）。
- **诚实就绪度与外部阻塞（严禁外推）**：
  - 25 个保留领域成熟度维持 **`L3`（25/25，`0 L4/L5`）**，**`product_release_gate = BLOCKED`**；
  - 复杂文本与 RTL 仍为 **未认证（`certified = false`）**；
  - **Android NDK 实编与新 `StaticLayout` JNI 桥物理 Android 真机复测、macOS / Xcode 27+ 编译与归档、物理 iOS 真机 Metal/Safari、非 Adreno Android 物理多 GPU（ARM Mali / Immortalis）、正式生产签名与已批工具链锁、第 2 款独立外部游戏及人工 `BLIND-03` / `PILOT-01..04`** 仍为外部阻塞项。

## 2026-12-24 · 基线推送（`67e1e34`）与 Wave 1 十五项核心能力落地（`67e1e34..affad42`）

- **基线与本波范围**：完成基线合并推送 **`67e1e34`**（含 [iOS N04 记录](../reports/ios-N04-d7763f4.md) 与 Metal shader/prewarm 修正），随后在 `67e1e34..affad42` 合入 **Wave 1 十五项工程能力**（17 个提交，137 个文件，保持 [ADR-0012](adr/0012-stl-boundary.md) 与 [ADR-0022](adr/0022-showcase-regression.md) 边界）：
  1. **C13 复杂文本布局契约与 Unicode 辅助**（`58374eb`、`cc8e451`）：新增 [complex_text.hpp](../engine/localization/complex_text.hpp) / `complex_text.cpp`（字素簇遍历、视觉运行段、段落换行、光标与选区契约），补齐 [complex_text_cases.hpp](../engine/localization/tests/complex_text_cases.hpp) 与 [loc_bidi](../tests/loc_bidi/test_loc_bidi_main.cpp) 回归；`ComplexTextCapabilities::certified` 与 `ParagraphLayoutResult::certified` 仍严格保持 **`false`**。
  2. **DirectWrite 正式复杂排版与 RGBA8 彩色 Emoji 图集桥**（`2ea85d2`）：在 [win32_glyph.hpp](../engine/ui/internal/win32_glyph.hpp)、[win32_glyph.cpp](../engine/ui/win32_glyph.cpp) 与 [glyph_atlas.hpp](../engine/ui/glyph_atlas.hpp) 升级 DirectWrite 段落/簇/命中查询与彩色 RGBA8 字形图集页，新增 [dwrite_bridge_tests.cpp](../tests/font_runs/dwrite_bridge_tests.cpp)。
  3. **C15 字素簇编辑、段落布局查询与 Web Canvas 回退**（`e2fc964`）：在 [ui_system.hpp](../engine/ui/ui_system.hpp)、[rmlui_bridge.cpp](../engine/ui/rmlui_bridge.cpp)、[rmlui_font_bridge.cpp](../engine/ui/rmlui_font_bridge.cpp) 与 [web_canvas_glyph.cpp](../engine/ui/web_canvas_glyph.cpp) 落地字素簇感知编辑、段落几何查询与 Web Canvas 回退。
  4. **UI 事务性主题令牌、虚拟化列表与游戏 UI 组件**（`645c399`）：在 [ui_dom.hpp](../engine/ui/ui_dom.hpp)、[rmlui_data_model.cpp](../engine/ui/rmlui_data_model.cpp) 与 [ui_window_stack.hpp](../engine/ui/window_stack/ui_window_stack.hpp) 新增事务性主题切换、`UiVirtualizedListController`、Toast 队列、标签页与模态确认守卫，新增 [c15_components_suites.hpp](../tests/ui_window_stack/c15_components_suites.hpp)。
  5. **C18 特效体系扩展**（`89ed1e7`、`dfd0907`、`29b1b0c`、`d2d51a0`、`64b8b98`）：落地多组混合 GPU Compute 计划/跨后端对照矩阵/陈旧槽复用防护（[compute_plan.hpp](../engine/vfx/compute/compute_plan.hpp)、[compute_backend_matrix.hpp](../engine/vfx/compute/compute_backend_matrix.hpp)、[compute_drain.hpp](../engine/vfx/compute/compute_drain.hpp)、[test_vfx_compute_plan.cpp](../engine/vfx/tests/test_vfx_compute_plan.cpp)）；扩展解析 GPU 多发射器批处理切片、拉伸/序列帧对齐及严格状态模块拒载（[analytic_runtime.hpp](../engine/vfx/analytic/analytic_runtime.hpp)、[test_vfx_analytic_expanded.cpp](../engine/vfx/analytic/tests/test_vfx_analytic_expanded.cpp)）；新增 Schema-2 作者诊断、NEF1 烘焙加固与 `nova_vfx_cook_cli preflight` 预算预检（[nef1_compiler.hpp](../engine/vfx/data/nef1_compiler.hpp)、[vfx_data_loader.hpp](../engine/vfx/data/vfx_data_loader.hpp)）；新增 Runtime2D 多节点播放、事务性参数覆盖、挂点空间与遥测（[live_vfx_multi_node.hpp](../engine/runtime_2d/presentation/vfx/live_vfx_multi_node.hpp)、[test_runtime_vfx_bridge.cpp](../tests/presentation/runtime_vfx/test_runtime_vfx_bridge.cpp)）。
  6. **C03/C22 显式工作线程策略与两阶段并行消费**（`c4d0721`）：在 [jobs.hpp](../engine/kernel/jobs/jobs.hpp) 与 [runtime_app.hpp](../engine/runtime_2d/runtime_app.hpp) 新增 `WorkerPolicy` / `JobSystem::Reconfigure` / `TotalMetrics` 及 `ActorTransformCandidate` + 可见性两阶段 `ParallelForRange` 消费，新增原生多线程一致性回归 [runtime2d_mt_parity.cpp](../tests/job_stress/runtime2d_mt_parity.cpp)。
  7. **C19 反射跨版本 Schema 演进与迁移**（`87e5b7f`）：新增 [schema_evolution.hpp](../engine/reflection/registry/schema_evolution.hpp) / `schema_evolution.cpp`、`schema_export.cpp` 演进差异、迁移管线与 JSON 往返，新增 [test_schema_evolution.cpp](../engine/reflection/tests/test_schema_evolution.cpp)。
  8. **C21 插件 ABI 区间协商、依赖排序与事务性热升级**（`8b27204`）：在 [nova_extension_api.h](../engine/extension/nova_extension_api.h) / [nova_extension_reload.h](../engine/extension/nova_extension_reload.h) / `nova_extension.c` 落地范围协商、拓扑依赖加载与导出/导入状态热升级，新增 [test_c21_negotiation_upgrade.hpp](../engine/extension/tests/test_c21_negotiation_upgrade.hpp)。
  9. **C20/C21 daScript 结构化诊断、热重载加固与 Shipping 排除开发钩子**（`650ee4e`）：新增 [dascript_diagnostics.hpp](../engine/modules/dascript/dascript_diagnostics.hpp)、强化保状态热重载与 `script_bridge_das.cpp` 自省钩子，补齐 [test_dascript_ergonomics.cpp](../tests/reload_dascript/test_dascript_ergonomics.cpp) 与 [test_shipping_exclusion.cpp](../tests/reload_dascript/test_shipping_exclusion.cpp)。
  10. **C25 开发者 DX 工作流与正式 SDK 打包/兼容策略**（`b70c059`、`bbf657b`）：在 [nova_build.py](../tools/project_builder/nova_build.py) 新增 `init`、`doctor`、`check` 与运行时/UI 配置 Schema 校验（[scaffold.py](../tools/project_builder/nova_builder/scaffold.py)、[doctor.py](../tools/project_builder/nova_builder/doctor.py)、[test_dx_workflow.py](../tools/project_builder/test_dx_workflow.py)）；新增 [sdk_pack.py](../tools/project_builder/nova_builder/sdk_pack.py)（`pack` / `verify` / `upgrade-check`）、[release_checklist.hpp](../engine/packaging/release_checklist.hpp) 兼容策略契约及 [test_sdk_pack.py](../tools/project_builder/test_sdk_pack.py)。
  11. **iOS CoreText 复杂排版与 Metal Compute/Player 主机契约**（`affad42`）：新增 [core_text_layout.hpp](../shells/ios/core_text_layout.hpp)、[core_text.mm](../shells/ios/core_text.mm)、[metal_compute_contract.hpp](../engine/rendering/rhi/backends/metal/metal_compute_contract.hpp)、[metal_player_contract.hpp](../engine/rendering/rhi/backends/metal/metal_player_contract.hpp) 及主机单测 [core_text_layout_test.cpp](../shells/ios/tests/core_text_layout_test.cpp)、[test_metal_compute_and_enhancements.cpp](../engine/rendering/rhi/backends/metal/tests/test_metal_compute_and_enhancements.cpp)（主机契约测试，不替代 Mac/iOS 真机验收）。
- **诚实就绪度与外部阻塞（严禁外推）**：
  - 25 个保留领域成熟度维持 **`L3`（25/25，`0 L4/L5`）**，**`product_release_gate = BLOCKED`**；
  - 复杂文本与 RTL 仍为 **未认证（`certified = false`）**；
  - **macOS / Xcode 27+ 编译与归档、物理 iOS 真机 Metal/Safari、非 Adreno Android 物理多 GPU（ARM Mali / Immortalis）、正式生产签名与已批工具链锁、第 2 款独立外部游戏及人工 `BLIND-03` / `PILOT-01..04`** 仍为外部阻塞项。

## 2026-12-21 · 开发整改收尾

按项目负责人要求停止后续全量与长稳排期。K 版为 `8bf4d1efa51d`，保留各批原始结果。最后的 [Web 编辑操作](rfc/0019-runtime-transactions.md#web-输入框删除与换行)和 iOS 工具链单测隔离修正晚于 K。原 K 包不含编辑修正。复用工程时重新编译 UI 桥，Web 重新导出完整目录。

[本轮复核](../reports/maturity-audit.md)分列已修功能、部分验证和待外部处理的事项。未完成的工程批次、真机长稳与人工验收不计通过。

## 2026-12-21 · 开发验证补充

优先使用[项目脚本检查](packaging.md)定位真实入口错误。QA 夹具另测。动作表由 32 扩至 64 后须重新生成并编译所有静态宿主。真实输入、异步取消与读取拒绝、界面布局和回滚按[本轮复核](../reports/maturity-audit.md)重跑。不得用旧版失败后的增量重试代替干净整批。

## 2026-12-21 · 同版复验范围

沿用 H20-1220 的交接和设备安排。[复核记录](../reports/maturity-audit.md)保留首轮失败与后验候选。重建会话、重用场景地址、队满时转交纹理、同帧复用计时号和切关时发射特效，均须在重新构建后复测。脚本关卡表通过项目配置开启。原生宿主、开发诊断、Web 静态和解释档使用同版输入重新导出，迁移见 [RFC-0019](rfc/0019-runtime-transactions.md)。

相同项目的 buildId 可能在引擎重编后保持不变。须另存清单和二进制摘要。量测按变体、API、冷启、短窗与完整长窗分别记录。旧版结果保留原日期及版本。外部材料按[产品规程](engineering/PRODUCTION_VALIDATION.md)核实。

## 2026-12-20 · H20-1220 运行链整合与验证

本批从 `d7763f495ea87434845003927f070480297e0ec8` 开始。项目负责人授权必要的破坏性重构，并接管本次重叠路径和设备，原成果保留。见[分工与接续范围](../specs/maturity-work.md)、[二十五领域与八个反例](../reports/maturity-audit.md)、[兼容变更](rfc/0019-runtime-transactions.md)和[生产就绪度](engineering/PRODUCTION_READINESS.md)。

1. 先按本版重建。RHI、宿主、运行时、脚本桥、着色器、资源清单及静态脚本涉及同版契约。禁止将旧版验收记录写成当前制品结果。目录与材质提交、设备恢复和窗口交互应验证下一次操作。跨世界时继续保留显式长寿命窗口，项目在重开前退役自己的局内界面。
2. 原 246 实体版本和后续脚本、角色、粒子变体同源。历史记录中的 `star_dodger` 和 `potion_workshop` 尚未找到可复用的同版输入。本轮独立玩法的覆盖按 [GAME-02](engineering/PRODUCTION_VALIDATION.md)核对，参与实现者创作的验证工程不能代替 GAME-01、独立作者或盲测。
3. 现有专项已覆盖 Windows D3D12、Android Adreno 两后端和桌面浏览器。每一项的版本、命令和未测条件见[本批记录](../reports/maturity-audit.md)。Apple 端、其他 GPU、批准锁和签名、独立试用仍需收集对应材料。P23/P24 保持 Active，P25 保持 Blocked，`product_release_gate = BLOCKED`。下方 2026-12-19 及更早数据按原版本保留。
4. 同步挂载并完成角色零秒求姿后再显示初始帧。自定义项目须区分 NEF1 资产和已加载的单个世界发射器。已给出世界坐标时，不再把同一实体作为挂点传入。重开、切关与旧世界的临时发射分开提交。旧 UI 诊断把世界网格计入了界面，跨版时按[诊断与迁移](rfc/0019-runtime-transactions.md)分列。
5. 终审的 Runtime2D 验证输出实跑入口名和总量。旧版固定下限不能用来声称现行全部测试已执行。按[测试指南](engineering/TESTING.md)保留原件、命令和摘要，逐项复核主程序、十一个独立程序及浏览器运行。
6. 共享 GPU 后端按资源编号回收。切换设备或重绑不复用原编号。原先解码脚本槽的自定义后端须迁移。一个手势期间更换文档会取消旧捕获，首次显示标题后不要在下一步无条件重建同一个窗口。
7. 需要同步等待的调用先检查 `JobSystem::CanWait()`。异步提交的票据要在允许等待的区域收回。暂停、遮挡和失焦分别保持，宿主可用 `CanDeferInputRelease` 判定释放容量不足，恢复失败必须继续阻塞。离屏目标同时计入当前图、候选及未收回的旧图。
8. 第四轮同时重建项目动作表、脚本包装、宿主和引擎。模态窗口要截住底层按键与手柄输入。切换世界后先释放原按键，再按下才能形成新边沿。作业池启动和宿主重新初始化必须移出作业回调与禁止等待区间。受阻时保留旧会话。
9. 粒子跟随每个播放实例的路径。没有空间接收新路径时只消化旧欠步，重绘不前进。P23 长期场景用三组目录与载荷逐帧核对位置和计数。全量检查、两次干净构建、专项和实机日志各自保留快照摘要，见[复核方法](../reports/maturity-audit.md)。
10. Web 先提交候选，再改画布尺寸。RmlUi 使用安全矩形排版，点击和触控仍传宿主像素。已有待重试固定步时，先完成该步再改表面。重新导出并验证首帧、按住期间拒绝、原坐标松开和新位置首击。iOS 每次启动应在首个可见帧前产生唯一的像素检查汇总。参见[同版迁移](rfc/0019-runtime-transactions.md)。

## 2026-12-19 · `HEAD b0e0fe6` 多端交付批次、双档 Android 实机与 46/46 终审交接

- **统一基线与修复链**：统一主线 **`HEAD b0e0fe6e81f70320c05b07ffc0b3d0df8f015628`**（`70e1620 -> 7b0d803 -> 892476e -> b0e0fe6`，共 33 个提交；引擎/壳/工具代码与 `892476e` 完全一致，`b0e0fe6` 仅修正 `tests/diagnostics/verify.py` 7 头文件断言），完整交接清单与回执模板见 [Mac / 真机 / 签名交接规范](../reports/handoff-mac-device-signing.md) 及仓外归档包 `F:/NovaChecks/swarm-7b0d803/mac-handoff/`。
- **自 `7b0d803` 实机与终审捕获并闭环的 5 项提交**：
  1. `0ed9492`：`VulkanDevice::WriteBuffer` 补齐 `ValidateAndTrackDirectBufferWrite`（仅在 `vkFlushMappedMemoryRanges` 成功后标记），解决 Android Vulkan Frame 1 `[8] at 2`；
  2. `607d453`：`AndroidFont::Query` 调用前清零复用 `metricsArray[0..5]` 并在 `status == 2` 时归零空白字形尺寸，根治空白字形乱码；
  3. `f1f2635`：`tests/android/verify.py` `deploy()` 支持 `ANDROID_SERIAL` 多设备过滤（29/29 单测通过）；
  4. `892476e`：`ResourceStateTracker::MarkExternalTextureRegionWritten` 传播三轴阶段/访问前沿并同步 `RenderOffscreenTarget` `ColorAttachment`，根治场景切换 `RHI.Vulkan [8] invalid image transition at 0`；
  5. `b0e0fe6`：`tests/diagnostics/verify.py` 更新为精确断言 7 个公共头（含 `presentation_telemetry.hpp`），闭环首跑 `review-892476e`（`45/46`）捕获的陈旧计数。
- **独立审计通过的多端同源实机证据（`F:/NovaChecks/swarm-7b0d803/` 与 `C:/AA/.temp/NovaEngine/review-b0e0fe6`）**：
  - **四端同源封装（`batch-892476e`）**：冻结引擎 `clean_src/`（`1952` 文件，`combined_sha256=ccd7e05a...`）+ 外部游戏 `Starfall Survivor`（`131` 文件，`1df0f6e2...`），`n04_evidence.py --packages-only` **exit `0`**（`WebGL2`/`GLES3`/`Vulkan`/`D3D12` 4/4 Ed25519 验签通过、`contentSha256=1112f9fd0c89d94b...`、`Metal` 诚实标 `notSupplied`、`n04Accepted=false`、`releaseAccepted=false`）。
  - **双 Android 真机跨档同包实证（同一 `892476e` `android-vulkan` `game.apk` `741b0efe...` / `universal.apk` `49c7d015...`）**：
    - **`4875af18`**（Xiaomi 15 Pro / Adreno 830 / Android 17 / Vulkan `1.3.284`）：首次实机跑通 **`RFC-0017 policy=enhanced`**（`0` 回退、`0` 错误）、`tests/android/verify.py` 实机通过、Vulkan `enhanced` 20/20 冷启 + 252 实体战斗/64px 中文/5× HOME/旋转 PASS、GLES3 21/21 与 Vulkan 1.3 逐像素一致（`ef5ef0cc...`）、P18/P19/TD-021（58.6×–60.7× 提速，0 损坏）/GLES3 探针 PASS、Mobile Chrome 158 WebGL2 `TD-018` + 20/20 冷启 + **30.5 分钟长稳 PASS**（`110,003` 帧 `16.6ms`，预热后堆 `+4 B`，`0` GL 错）。诚实记录：`4875af18` Vulkan 1.3 `enhanced` 长稳运行 `11.0` 分钟（`23` 样本，锁定 120 FPS `8.326ms`，`Gfx=45,336 KB` 持平，`0` 错误）后于 `t=690s` 因物理 USB 断开中断，**不计为完整 30 分钟长稳**。
    - **`4be26c9c`**（Redmi K20 Pro / Adreno 640 / Android 11 / Vulkan `1.1.128`）：跑通 **`RFC-0017 policy=classic`**（`0` 回退、精确 `totalSwapchainRebuilds=8`、`0` 错误）、20/20 逐字节同 RGB 冷启 + **30.52 分钟连续 Vulkan 1.1 长稳 PASS**（`graphicsKB delta=0 KiB`）、`f1f2635` GLES3 20/20 逐字节同 RGB 冷启 + **30.53 分钟连续 GLES3 长稳 PASS**（R32 Java 堆漂移已彻底消除：`javaKB OLS -1.524 KiB/min`）、Mobile Chrome 151 WebGL2 `TD-018` + 20/20 冷启 PASS（`readyPerfMs P50=1010.74ms`）。
  - **桌面 RTX 3060 Ti 与 Windows 原生**：V12 真足时 `3×(>=30s+>=120s)` 配对 D3D12（`1.44M` 样本）与 Chrome 159 WebGL2（`971k` 样本）PASS（缺 GPU 计时标 `Unavailable`）；G16 双档（诚实保留 Dec-17 旧 `%TEMP%` 夹具 C03/C07/C08/C09 4 项偏差说明）+ 80/80 独立冷启 + **30.50 分钟桌面 Chrome 159 长稳 PASS**（`engineGlobalActiveBytes 0.0 B/min`、`0` GL 错）；Domain 03 原生 MSVC `0/1/2/4/8` 真多线程验证 PASS（`5.061×`/`4.581×` 提速、跨线程逐位一致、`0` 泄漏）；正式 `892476e` Windows D3D12 游戏 DirectWrite CJK + 40/40 冷启 + `DEVICE_REMOVED` GBV/DRED `0` 错/漏 + `30.14` 分钟长稳（DXGI Local VRAM `39.10 MiB` 零增，诚实披露 `1186.84s` 连续前景呈现 + `~10.3m` 桌面失焦暂停）。
  - **完整 46/46 终审归档（`C:/AA/.temp/NovaEngine/review-b0e0fe6`）**：**`46/46` PASS**（`batch_id=9f6b5395a09e4850aac7e010ec460b5f`，`revision=980892d3...`，`30/30` WASM CTest，实机 `4be26c9c` `android` PASS，`address/undefined/leak=LIVE`，`uncategorized=0`，`post_run_clean=True`）、`--verify-archive` **exit `0`**（`46` 项 / `249` 文件）、独立 **`14/14` 性能回归门禁 PASS**（Tier A WASM **`356,916 B <= 357,852 B`**，`936 B` 余量；`evict4096_p50_us=278.80 us`，`ci/perf_baseline.json` 未修改）；保留首跑 `review-892476e`（`45/46`）历史失败记录。
- **产品放行严格保持 `BLOCKED`（`L3 25/25`，`0 L4`）与剩余外部阻塞**：
  1. **macOS 26.6+ / Xcode 27+ / iOS 15.0+ Metal & iOS Safari**（`N03` / `G17` / `N04` 第 5 目标 `ios/Metal`，Windows 侧仅完成主机契约 [metal-plan.md](../specs/metal-plan.md)）；
  2. **非 Adreno Android 物理多 GPU**（ARM Mali Valhall + ARM Immortalis G715/G720+）、Vulkan 1.2 / 1.3-partial 配对实测，以及 `4875af18` 重连后补完完整 30.5 分钟 Vulkan 1.3 `enhanced` 长稳；
  3. **正式生产发布签名与已批工具链锁**（正式 Ed25519、Google Play / Android Release Keystore、Apple Distribution、Windows Authenticode 与 Windows `minimumOS` 决策）；
  4. **第 2 款独立外部游戏、独立 Web 发布复核及人工 `BLIND-03` / `PILOT-01..04`**（`budget_audit.json` 保留 18 项 `release_blockers`，`--gate-mode release` 失败关闭 exit `2`）。

## 2026-12-17 · B-1217-R2 停写交接：Gate A 14/14 与 Wave 1–3 / G15 全量通过，G16 暂停待续

**按项目负责人 Option A（`#732`）于 2026-12-17 19:50 +08 干净停写交接。** 本轮承接 `B-1217-R`（`18da8cf` 基线工作树，未提交，保留全部历史 `B-1217-R` 记录与 45/461 分母），全部 `B-1217-R2` 源码写锁已在[派工台账](../specs/rendering-work.md)释放（`Done`/`Released`），未改动外部 `codex/lead` 预约或历史 `evidence.md`，`product_release_gate` 仍为 **`BLOCKED`**，N00–N04 维持 `Planned`。

- **Windows DX12 文档落地（`ADR-0026 Accepted`）**：完成 29 份活跃文档同步（`#210`/`#303`/`#387`），明确 `windows/D3D12`、`BackendType::D3D12 = 4`、`ShaderPayloadFormat::Dxil = 3`（NVSH v1）、DXGI Flip Model 与 D3D12 Debug Layer/GBV/DRED 契约（源码实施待 G16/WP-14 归档后由 N00–N02 启动）。
- **官方单快照 Gate A 100% PASS（`#711`/`#712`）**：根目录 `C:\Users\admin\AppData\Local\Temp\nova-r2-gate-a-abba6179`，单快照 `0903bd85eb3231d11f1a9f62820b18c7a62e2fe707f8f825e5cc6d256538c65f`（`1,432` 文件，`post_run_clean=True`、`post_run_drift=[]`）；`ci/verify_clean_build.py` PASS（`check_docs`、`scripts 83/83`、`project_builder 50/50`、`final-review 55/55` `uncategorized=0`、`ci 34/34`、`perf_regression_gate --self-test 14/14`、**`wasm-2d` CTest `30/30`**）；同快照 live Chrome RTX 3060 Ti WebGL2 `wasm_budget_2d` PASS（`totalHits=0`、`shutdownAllClean=True`、Tier A **`wasm_br=357,284 B <= 357,852 B`** / **`first_br=372,710 B <= 385,869 B`**、Tier B `wasm_br=874,322 B` / `first_br=934,882 B`）；同快照 `check02_asset_evict` 3 档 + 5x PASS（`679,495` 项、`0 B` 超调/泄漏）；**`ci/perf_regression_gate.py --require-all-suites` `14/14 PASS`**，**`ci/perf_baseline.json` 0 改动**。
- **Wave 1–3 + G15 与全仓合规 100% `VERIFIED PASS`**：`WP-01..WP-13`、`G02..G15`、`E01..E08` 及全 8/8 套件分片（55 套件）全部独立复核通过；根因闭环 Chrome 连续第 4 帧 3-slot 阻塞、关停 `1 live resource` 泄漏、零翻转 WebGL2 PBO 纹理方向一致、Tier A 跨模块安全减重（`-105.5 KB` raw / `-32.0 KB` br）及 G15 Web 宿主直出默认 WebGL2 FBO 0（`AcquireDefaultFramebuffer`）、去 JS FBO 猴子补丁、Blink `webglcontextlost` 宏任务恢复与内联 RML/RCSS 自动绑定。Pass-4 合规门禁全绿：`#724` ADR-0012/Shipping 扫描（`612` C++ 文件 `stl_viols=0`，Gate A 双档 `.map` 与 `24` 份 `.a`/`.o` `shipping_leaks=0`、`non_bridge_own_stl=0`）；`#725` 28/28 模块（`168/168` 公共头）Dev+Shipping `-Werror` 闭合、0 环/0 依赖倒挂；`#685` `0` 个 `>4,096 B` 生产栈帧；`#577` MSVC 19.44 C++20 `/W4 /WX` `107/107` Dev + `102/102` Ship 零告警及 DXIL mod4 奇偶对齐；`#723`/`#733` `RENDERING_ACCEPTANCE.md` `G02..G15` 签收矩阵完备。
- **G16 暂停点（`Paused / Ready for 1-cmd resume`）**：严格遵守 ADR-0022，仓外游戏与脚手架位于 `%TEMP%\nova-g16-acceptance-game`（仓内 0 游戏文件）；前置 `soak_2d_lifecycle` 三档 `434,349` 项（S2 100 轮 0 增 + S4 70,000 帧代次 65,535 0 泄漏，`#703`）与 `final-review` 55/55（`#705`）已过；`r2-ops-5` 已完成 3/3 正式签名导出（`#726`：`web-nano-aot` `wasm_br=573,300 B` / 首包 `697,848 B`、`web-interpreter`、`web-nano-aot-v2`，均过 Ed25519 验签、`shipping_cleanliness` 与 49-export Node ABI）；实机 Chrome 启动捕获 `nova.project.json` 点号 `gameId` 被 `IsSafeGameId` 拒载（`#729`/`#730`），已在仓外修复为 `"nova_g16_starfall_survivor"`（`#731`），随即按 Option A 暂停于重导出与 C01–C11 Chrome 实跑之前。
- **下轮一键续跑命令（Windows PowerShell 5.1，先加载工具链环境）**：
  1. 重导出 3 份签名包：`powershell -NoProfile -Command ". F:/NovaChecks/relay1217/env3.ps1; $env:PYTHONDONTWRITEBYTECODE='1'; python -B \"$env:TEMP\nova-g16-acceptance-game\harness\exports_r2_ops_5\export_and_verify_g16.py\" --project \"$env:TEMP\nova-g16-acceptance-game\" --out-root \"$env:TEMP\nova-g16-acceptance-game\harness\out\g16_off\" --include-nano-aot-v2"`
  2. 运行 G16 双档 11 条 Chrome WebGL2 验收（先核 `device:gpu-01`）：`powershell -NoProfile -Command ". F:/NovaChecks/relay1217/env3.ps1; $env:PYTHONDONTWRITEBYTECODE='1'; $G16=\"$env:TEMP\nova-g16-acceptance-game\"; python -B \"$G16\harness\run_g16_acceptance.py\" --mode verify-packages --project \"$G16\" --package-interpreter \"$G16\harness\out\g16_off\web-interpreter\" --package-nano-aot \"$G16\harness\out\g16_off\web-nano-aot\" --package-nano-aot-v2 \"$G16\harness\out\g16_off\web-nano-aot-v2\" --chrome \"$env:NOVA_CHROME\" --gpu-mode hardware --chrome-soak-frames 180 --restart-rounds 100 --raf-frames 120 --perf-json \"$env:TEMP\nova-r2-gate-a-abba6179\perf_gate_14_of_14.json\" --perf-exit-code 0 --require-perf-json --soak-cpp-report \"$env:TEMP\nova-r2-suite8-ee2d25ee\soak_2d_lifecycle_rerun\summary.json\" --output \"$G16\harness\out\g16_e2e_evidence\""`
  3. 终审归档与回读：`powershell -NoProfile -Command ". F:/NovaChecks/relay1217/env3.ps1; $env:PYTHONDONTWRITEBYTECODE='1'; $OUT=\"$env:TEMP\nova-g16-final-review\"; python -B tests/final-review/verify.py --tier release --gate-mode engineering --output \"$OUT\"; python -B tests/final-review/verify.py --verify-archive \"$OUT\""`
- **诚实限制与未验缺口（严禁外推）**：① 本机 `.NET Emscripten 3.1.56` `compiler-rt` setjmp 符号不匹配仍沿用仓外诊断 SJLJ 缓存（`F:/NovaChecks/relay1217/env3.ps1` / `--allow-custom-archives`，详见下节 `F:/NovaChecks/relay1217/script/README.md`）；② G15 `web_host` 在 `#714` 曾出现 1 次启动瞬时 `invalid WebGL2 frame`（`#717` 复跑 PASS，下轮 G16 需关注首帧竞态）；③ Web 移动真机（Android Chrome / iOS Safari）、`N00`（缺 Android NDK 清洁构建）、`N01` Android Native（缺 NDK/签名 APK+AAB/真机）、`N02` Windows Native（`d3d12` 后端/`shells/windows_dx12/` 待实现且宿主机缺 `d3d12sdklayers.dll` 与 MSVC ASan 运行时）、`N03` iOS Native（缺 macOS/Xcode/Metal/真机）与 `N04` 同版四端复核均未验证；`product_release_gate` 保持 **`BLOCKED`**。

## 2026-12-17 · B-1217-R 接续 RFC-0012

**先看[派工记录](../specs/rendering-work.md)末尾的 B-1217-R。** 工作树在基线 `18da8cf` 上已有 468 项差异。后续工作接续了这些实现，旧日期下的“仅文档”“待启动”是当时的记录。当前不应重做原始拆分，也不能将整个工作树算作本次新增。未更新产品放行状态，未启动依赖 G16 的 N00–N04。

- **功能路径**　修复基础容器的只复制类型迁移、Jobs 失败后领取与关闭、Scene 同步重入和输入取消。G02–G04 先校验全帧再执行分段提交，保留执行阶段的已发布前缀。G05–G12 联调资产回收、真实离线 Shader、管线缓存、图执行、批处理、VFX、字形和构建器。G13–G15 接续 Runtime2D 拆分、脚本桥和 Web 重绘放行。旧业务夹具由测试提供。
- **复验入口**　Windows 仓外 `F:/NovaChecks/relay1217` 保存接手快照、各组命令和首次失败。运行 `. F:/NovaChecks/relay1217/env3.ps1` 后，按 [CI 指南](../ci/README.md)指定新输出路径。Shader 工具另设 `VULKAN_SDK=F:/NovaChecks/relay1217/shader_tool/vulkan-sdk-1.4.363.1`、`NOVA_SLANGC=F:/NovaChecks/relay1217/shader_tool/slang-2026.24/bin/slangc.exe`。实际编译主机、依赖和五件制品摘要在 `C:/nr1217/vendor/README.md`、`artifacts.json`。这些路径仅表示本次实测环境。
- **复现限制**　本机 .NET 所带 Emscripten 3.1.56 的 LLVM 与 compiler-rt 的 setjmp 符号不匹配。脚本联调在仓外私有缓存使用 3.1.64 的对应实现，原始失败、重建脚本与摘要见 `F:/NovaChecks/relay1217/script/README.md`。新建隔离目录时以显式种子分别复制缓存。混合版本结果只供工程诊断，正式验收仍需使用匹配的完整 SDK。生产预算与阈值保持原值。

**16:36 交回状态**　代码冻结，未提交。隔离构建 E 通过，源码摘要 `b3cc6f37dc542263d07e1d9876a2803a9c749c1681e43240b752f34ff25e3a89`，详见 `C:/nr1217/e/clean_build_report.json`。之后的 Runtime2D 改动用 `C:/nr1217/rt-tests/run11.log` 与 `gl11.log` 复验。G14 模板修复另用仅实现 on_step 的实际生成脚本验证，原样本编译失败，修复后重新链接成功，实际 bootstrap 与 Node WASM 的 ABI 核对通过，5 项 Nano 单测通过。尚未从头重做导出、签名和整套 E2E。最新文件与 E 的差异在 `F:/NovaChecks/relay1217/post-e.csv`。

**Gate A 未通过**　E 副本实测 `C:/nr1217/measure-e`，CHECK02 三档各 679495 项，超调、浪费均 0。Tier A WASM 与首包 Brotli 分别 389247、415874 B，超过现有相对基线 10% 上限。Tier B 分别 900142、972402 B。两档均低于 1200000 B 硬上限。Chrome 同一轮连续渲染第四帧触发三槽均在途，两档各自复现。仓外 `raf.mjs` 在浏览器帧回调中执行相同绘制，关停时两档均报告 1 个活资源。该诊断未改变仓内验证要求。下次先核对帧回收、完成令牌与关停次序，再从同一快照重跑两项实测和性能比较器。缺完整报告，不能记 14/14，亦不推进 G16 和产品放行。

## 2026-12-17 ADR-0026 正式采纳：确立 Windows Native 采用 Direct3D 12（DX12 / DXIL）图形后端（仅文档落地）

- **架构决策与全仓文档同步**：依据 2026-12-17 项目负责人明确决定（Windows 原生支持必须以 **Direct3D 12（DX12）** 为图形后端，而非 Vulkan），将 [ADR-0026](adr/0026-native-graphics.md) 正式采纳为 `Accepted`，并完成三路互斥文档同步（`native-prep` `#210`、`n02-windows-design` `#303`、`integrator`）：同步更新 `ADR-0024`、`ADR-0026`、`docs/adr/README.md`、`RFC-0014`、`docs/design-review.md`、`docs/third-party.md`、`docs/rhi.md`、`docs/platform.md`、`docs/packaging.md`、`docs/architecture/SHADER_PACKAGE.md`、`docs/architecture/RUNTIME_INTEGRATION.md`、`docs/engineering/RENDERING_ACCEPTANCE.md`、`docs/engineering/COMPATIBILITY.md`、`docs/engineering/PRODUCTION_READINESS.md`、`docs/roadmap.md`、`docs/product/PRD.md`、`docs/architecture.md`、`specs/rendering-plan.md`、`specs/rendering-work.md`、`specs/coverage.md`、`docs/INDEX.md`、`docs/TASKS.md`、`README.md`、`CHANGELOG.md` 与本交接记录。
- **冻结的 Windows DX12 契约要点**：四平台正式后端矩阵收敛为 **Web（WASM + WebGL2）**、**Windows Native x64（Win32 / MSVC C++20 / Direct3D 12 / DXIL）**、**Android Native（GLES3 + Android Vulkan）**、**iOS Native（Metal，NVSH v2）**。Windows 采用 `windows/D3D12`、`release-2d-windows-static`（仅链接 `rhi_d3d12`，不依赖 Vulkan SDK/VMA）、`BackendType::D3D12 = 4`、`ShaderPayloadFormat::Dxil = 3`（NVSH v1，Slang/DXC + `dxil.dll`）、DXGI Flip Model（`IDXGISwapChain4`）、开发期 `ID3D12Debug` + GBV + `ID3D12InfoQueue` + DRED 校验锁；N02 独占 `engine/rendering/rhi/backends/d3d12/`、`shells/windows_dx12/`、`templates/windows/`、`engine/ui/win32_glyph.cpp`、`tests/rhi_d3d12/` 与 `tests/asan_native/`，`engine/rendering/rhi/backends/vulkan/` 收敛为 Android Vulkan 专用。
- **诚实边界与实施次序**：本次仅落地文档体系，未改动 C++ 源码、历史 `evidence.md`、历史 45/461 分母或发布结论（`product_release_gate` 仍保持 `BLOCKED`）。N00–N04 原生源码实施继续等待当前 RFC-0012 / G16 归档并释放共享写集后按 [rendering-work.md](../specs/rendering-work.md) 串行启动。

## 2026-12-17 撤销 ADR-0027 并彻底删除鸿蒙（ohos）模板与代码支持，回归 ADR-0024 四平台目标

- **决策与全仓文档回正**：依据 2026-12-17 项目负责人明确决定（“鸿蒙（HarmonyOS NEXT / ohos）还是删掉支持吧，后续支持也挺容易的，没有必要当前就支持”），将 [ADR-0027](adr/0027-five-platform-delivery.md) 标记为 `Superseded`（原编号永久保留不回收），恢复 [ADR-0024](adr/0024-four-platform-delivery.md) 为现行 `Accepted` 决定：**Windows、Android、iOS、Web（WASM + WebGL2）四平台均为正式游戏交付与开发验证目标**，当前阶段不支持鸿蒙（HarmonyOS NEXT / `ohos`）与小游戏。同步完成全仓 63 份活跃文档清理与回正（移除全部鸿蒙目标行与 `N05` 渲染补齐项，保留 `ADR-0025`/`ADR-0026`/`RFC-0013`/`RFC-0014`/`N00–N04` 并发渲染整改技术方案）。
- **代码、模板与测试清理**：按项目负责人确认彻底删除 `templates/ohos/` 目录；在 `tools/project_builder/nova_builder/{profiles,pipeline}.py` 移除 `ohos` 目标与模板分支并纳入显式拒载（`RETIRED_TARGETS` 保护旧输出目录）；在 `engine/packaging/{update_policy,platform_extension}.hpp` 保留 `PlatformTarget::OHOS = 5` 与 bit 6 占位不回收但显式返回不支持；同步更新 `tools/project_builder/test_*.py`、`tests/export/{verify.py,test_delivery_modes.py,test_packaging_runtime.cpp}`、`tests/harden_export/harden_export_runner.cpp` 与 `tests/final-review/{verify.py,test_final_review.py}`（`exportedTargets` 收敛为 5 项、`targetCount=6`）。历史 `evidence.md` 保持原样，`product_release_gate` 维持 `BLOCKED`。

## 2026-12-17 ADR-0027 落地：确立 Windows、Android、iOS、鸿蒙、Web 五平台正式游戏交付与开发验证目标（仅文档整改）

- **决策与文档全量整改**：依据 2026-12-17 项目负责人明确指令（“Windows、Android、iOS、鸿蒙、Web (WASM + WebGL2) 都是正式游戏交付和开发验证目标”），新增 [ADR-0027](adr/0027-five-platform-delivery.md)（`Accepted`），将 [ADR-0024](adr/0024-four-platform-delivery.md) 置为 `Superseded` 并延续取代 [ADR-0021](adr/0021-drop-native-windows.md)（25 个保留领域、移出小游戏与领域 17 自研动画、[ADR-0022](adr/0022-showcase-regression.md) 纯核心仓库、[ADR-0023](adr/0023-drop-remote-ci-repro.md) 本地门禁与 [ADR-0025](adr/0025-architecture-consistency.md) 架构一致性原则继续有效）。同步完成全仓 63 份活跃文档与索引整改（新增 1 份 ADR + 修订 62 份文档），包含最新并发交付的 [ADR-0025](adr/0025-architecture-consistency.md)、[ADR-0026](adr/0026-native-graphics.md)、[RFC-0013](rfc/0013-rendering-architecture.md)、[RFC-0014](rfc/0014-native-graphics.md)、[RENDERING_ACCEPTANCE.md](engineering/RENDERING_ACCEPTANCE.md)、[specs/rendering-plan.md](../specs/rendering-plan.md)（增补鸿蒙补齐子项 `N05` 并汇入 `N04`）、[specs/rendering-work.md](../specs/rendering-work.md)、[docs/TASKS.md](TASKS.md) 与 [docs/third-party.md](third-party.md)。
- **诚实范围与代码缺口声明**：本轮**仅整改 Markdown 文档**，未修改 C++/Python 源码、CMake/CI 配置、历史 `evidence.md` 实测档案、历史任务分母或产品发布结论（`product_release_gate` 仍保持 `BLOCKED`）。五平台当前代码缺口如实登记于 [ADR-0027](adr/0027-five-platform-delivery.md)，其中**鸿蒙（HarmonyOS NEXT / `ohos`）**当前仅存 `templates/ohos/nova_ohos_napi.cpp.tmpl` 模板骨架与 ELF 头样本，尚待在 [ADR-0026](adr/0026-native-graphics.md) / [RFC-0014](rfc/0014-native-graphics.md) 补充图形后端（GLES3/Vulkan）与 DevEco/NDK 工具链锁评审，并新建 `shells/ohos/`、鸿蒙字体桥、`RawFile` 异步 VFS、正式签名 HAP/APP 导出及物理真机验收。

## 2026-12-17 渲染整改交接复核

**开发任务入口**　WP、G、N 工作项先查[派工台账](../specs/rendering-work.md)，按[分包范围](../specs/rendering-plan.md)定位唯一写者，依[逐项验收矩阵](engineering/RENDERING_ACCEPTANCE.md)复核。旧 C 组已归档，自动看板不管理新工作项。当前只有设计文档交付，没有发放源码写权。

- **对接文件**　[Shader 包格式](architecture/SHADER_PACKAGE.md)约束离线工具与运行时，[原生规格 §2、§6](rfc/0014-native-graphics.md)规定目标档与 Metal 载荷。[RHI](rhi.md)、[编批与通道](renderer-2d.md)、[集成交接](architecture/RUNTIME_INTEGRATION.md)分别定义全帧预检、逻辑与物理通道边界、呈现和恢复。
- **验收命令**　按 [RFC-0012 §5.2](rfc/0012-p0-lean-playable-web-core.md)准备批次、工具和外部工作目录。接口交接可先于组合验收，所有实测和发布状态仍按真实证据判定。以下各节为当时基线，遇新旧冲突按关联决策及现行规格核对。
- **复核边界**　从接单入口独立走查 G12，补齐项目输入到运行时的阶段配对、两档能力筛选与失败分界。复核了 20 个实施项与矩阵的逐项映射、台账依赖和两个映射摘要。此次仅静态核对文档与脚本入口，未执行 Gate A、G16、Shader 编译和真机测试。

## 2026-12-17 二维渲染整改方案与实施分包

- **本次交付**　[渲染架构](rfc/0013-rendering-architecture.md)、[原生后端](rfc/0014-native-graphics.md)、[实施分包](../specs/rendering-plan.md)、[兼容矩阵](engineering/COMPATIBILITY.md)和[验收矩阵](engineering/RENDERING_ACCEPTANCE.md)同版定稿。G00 文档及 G01 六项接口契约均已完成。架构一致性按 [ADR-0025](adr/0025-architecture-consistency.md) 执行，具体选型的正式批准状态见 [A07](adr/0007-render-graph.md)、[A08](adr/0008-rhi.md) 和 [原生图形后端](adr/0026-native-graphics.md)。
- **实施边界**　G02–G16、N00–N04 用于今后的代码分工与独立验收。父包和波次只描述代码依赖。Web、Android、Windows 沿用 NVSH v1，iOS Metal 使用 NVSH v2。目标预热清单均为 v2，当前实现仍为 v1。接口、迁移、错误与撤回规则见[打包规格 §5](packaging.md)及[集成契约](architecture/RUNTIME_INTEGRATION.md)。
- **文档复核**　Windows、Python 3.11.0。使用 `python scripts/check_docs.py` 和 `python -B -m unittest discover -s scripts -p "test_*.py"` 检查文档和仓库脚本。
- **范围**　仅更新项目原则、第三方边界、技术规格和交付文档。当前工作区无法识别 Git 根。没有实施、引擎构建、图形实验或设备验证。历史任务、领域等级及 `product_release_gate = BLOCKED` 保持原状。

## 2026-12-17 ADR-0024 落地：确立 Windows、Android、iOS、Web 四平台正式游戏交付与开发验证目标（仅文档整改）

- **决策与文档全量整改**：依据 2026-12-17 项目负责人明确指令（“Windows、Android、iOS、Web (WASM + WebGL2) 都是正式游戏交付和开发验证目标”），新增 [ADR-0024](adr/0024-four-platform-delivery.md)（`Accepted`），将 [ADR-0021](adr/0021-drop-native-windows.md) 置为 `Superseded` 并修订 [ADR-0020](adr/0020-core-scope.md) 平台交付边界（25 个保留领域、移出小游戏及领域 17 自研动画继续有效；[ADR-0022](adr/0022-showcase-regression.md) 纯核心仓库定位与 [ADR-0023](adr/0023-drop-remote-ci-repro.md) 本地门禁保持不变）。同步完成全仓 53 份活跃文档与索引整改（新增 1 份 ADR + 修订 52 份文档，涵盖 `README.md`、`CHANGELOG.md`、`docs/INDEX.md`、`docs/adr/`、`docs/rfc/`、`docs/product/PRD.md`、`docs/architecture.md`、`docs/architecture/*`、`docs/platform.md`、`docs/packaging.md`、`docs/roadmap.md`、`docs/design-review.md`、14 份子系统规格、`docs/engineering/*`、`docs/operations/DEPLOYMENT.md`、`specs/*` 与 `ci/README.md`）。
- **诚实范围与代码缺口声明**：本轮**仅整改 Markdown 文档**，未修改 C++/Python 源码、CMake/CI 配置、历史 `evidence.md` 实测档案、历史任务分母或产品发布结论（`product_release_gate` 仍保持 `BLOCKED`）。四平台当前代码缺口如实登记于 [ADR-0024](adr/0024-four-platform-delivery.md)：① **Web（WASM + WebGL2）** 具备现有编译导出与 `30/30` CTest，仍缺 Chrome Android/iOS Safari 真机与 30 分钟长稳；② **Android Native** 具备 `shells/android/` 与 GLES3/Vulkan 基础，需打通 `nova_build.py` 正式 APK/AAB 编译签名导出与完整游戏真机回归；③ **Windows Native** 因历史 ADR-0021 Wave 1–4 清理，需另开计划重建 `shells/windows_vulkan/`、Win32 Vulkan Surface、平台字形桥、原生 CTest/Sanitizer 与 `templates/windows/` 正式导出；④ **iOS Native** 仅存模板骨架，需另开 RFC 冻结图形后端（Metal vs MoltenVK）并落地 `shells/ios/`、CoreText 字体桥与 macOS/Xcode 正式 IPA 导出及真机验证。

## 2026-12-17 Wave 0（WP-00）：P0 架构精简加固与并行分包方案落地（RFC-0012 经复审修订定稿）

- **方案定稿与文档落地**：综合五路核心源码对标审计、UI/Input/Web 宿主/构建器可用性审查及针对 `RFC-0012` 初稿的独立架构复审意见，修订并正式落地 [RFC-0012 离线 2D Web 核心精简加固与端到端闭环实施方案](rfc/0012-p0-lean-playable-web-core.md)（原 `RFC-0011` 已由已撤销提案占用，故启用 `RFC-0012`）。同步更新 [RFC 索引](rfc/README.md)、[功能覆盖与写入分工](../specs/coverage.md)、[任务索引](TASKS.md) 及 10 份模块契约文档（[FAILURE_RECOVERY.md](architecture/FAILURE_RECOVERY.md)、[foundation.md](foundation.md)、[memory.md](memory.md)、[asset.md](asset.md)、[kernel.md](kernel.md)、[job-system.md](job-system.md)、[rhi.md](rhi.md)、[renderer-2d.md](renderer-2d.md)、[scene.md](scene.md)、[runtime-2d.md](runtime-2d.md)）。本轮仅修改 Markdown 文档，未改动 C++/Python 源码、构建配置、历史任务分母或产品发布结论（`product_release_gate` 仍保持 `BLOCKED`）。
- **经复审校准的 9 项核心架构与工程纪律**：
  1. **保留 ADR-0018 固定步对外原子发布**：去掉 6 份 `WorldSnapshotData` 全拷贝、不建 `SceneCommandJournal`，通过结构预检 + 容量预留 + 暂存事件 + 真正不可失败的 `onCommit` 保持对外原子性（不可恢复错误进 fail-stop 严禁发布半成品）。
  2. **不删减已有有效失败回归**：保留 `AssetManager::slot.expected` 高水位（保障 `test_asset.cpp:406-480` 拒收被取代的迟到 v3）、保留 `ArrayRelocator` 与 `test_hash.cpp:743-760` 混合搬迁失败回归（先修 UB 并以链接图实测评估裁剪）、保留 Test 21 单 Pass 64 纹理拒载边界。
  3. **生命周期与依赖闭合**：RHI O(1) 后端索引必须与 `BeginDestroy` 延迟退役隔离防槽复用 UAF；`ReleaseExternalTextureViews()` 改为跨帧缓存并补齐 UI 关窗/换字体/切语言显式失效与 70,000 帧压测（撤回“18 分钟必崩”推断）；`Hydration` 收口为单主所有权共享多纹理 `TextureHydrator` 消除 `Drop()` 吞错；解除 `nova_asset -> nova_scene/nova_rhi` 与 `nova_scene -> nova_kernel` 依赖倒挂。
  4. **UI 字形、冒烟与验收范围**：RmlUi 保留预乘 RGBA8 着色器与稳定页纹理，聚焦 `rmlui_bridge.cpp:2337-2394` 做脏矩形局部更新（`512×512` 整页 `1 MiB` → 单字形约 `2–64 KiB`），先消除 WebGL2 `BufferTextureCopy` GPU 回读再按需扩 `IDevice`；`WP-10` 与 `WP-13` 同步迁移 `web_runtime.py:334` Node 冒烟测试后才剥离 `nova_r2d_probe_wasm_ready`；纯脚本 2D 生存验收游戏严格放**仓外**（守 [ADR-0022](adr/0022-showcase-regression.md)）；NanoAOT 验收明确为拒载源码热更+整包替换；禁止以 `--inventory-only` 替代真实套件工程回归。
  5. **实施阶段性能门禁政策**：严守 [CONSTITUTION.md](CONSTITUTION.md) §6 不改 `ci/perf_baseline.json` 阈值、不删用例；实现阶段 Gate A 与后续波次照常实测留档，`+10%` 超限记录不阻断功能实现波次，待性能优化阶段统一收口。
- **下一步**：确认后立即按 [RFC-0012 §4](rfc/0012-p0-lean-playable-web-core.md) 启动 **Phase A · Wave 1（`WP-01` 至 `WP-06` 互斥写集并行实施 + 跨包接口按序交接 + 独立只读复核）**，经 **Gate A** 后再进入 **Phase B（`WP-07` 至 `WP-14`）**。

## 2026-12-17 独立双游戏真机验证、25 领域 L3 复评、容器回滚修复与本地工程门禁

- **ADR-0023 本地门禁与 P1-02 终审归档**：按 [ADR-0023](adr/0023-drop-remote-ci-repro.md) 移除远端 GitLab CI Runner 与仓外空机 Git 离线重建流程，以本地源码快照、制品摘要和批次核对同版证据。[本地验证](../ci/README.md)保留隔离构建、30 项 CTest、28 套 Runtime2D 测试、三档窗口栈、14 项性能指标及 [C25-01 原子恢复](../scripts/test_publish_recovery.py)。现行工作表为 45 个工作包、461 个子项；工程终审为 41 套件、1 个构建档和 4 项门禁，保留输出目录并支持 `python -B tests/final-review/verify.py --verify-archive <dir>` 独立回读（2026-12-15 仓外 M0/M1 样本按 `historical_only` 保留实际状态，本批缺件仍失败）。
- **独立双游戏与物理真机验证（仓外零修改引擎源码）**：在仓外构建两款玩法完全不同的独立二维游戏（`star_dodger` 与 `potion_workshop`，均未在仓内新增示例或修改核心引擎），并在桌面 Chrome 158 WebGL2 与物理真机 `Redmi K20 Pro Premium Edition`（`4be26c9c`，Android 11 / Adreno 640）完成实测。实测中暴露并修复两项真实硬件缺陷：① Adreno 640 移动 WebGL2 三槽在途瞬时背压触发 `all frame slots in flight` 导致宿主致命锁死——在保持 `allowStallReclaim=false`、`normalWaitIdle=0` 与 `Test 21` 契约不变的前提下，将瞬时 `OutOfCapacity` 识别为延迟呈现（返回码 `2`）并保留 `rAF` 恢复；② 视口缩放后快照 `drawingBufferWidth/Height` 滞留初值。修复后同版复测：物理真机 Android Native GLES3 开发壳 PASS（`737 KB` APK / `65.5 MB` PSS / `743` swaps / `0` GL 错误与泄漏）；物理真机 MIUI 浏览器 Adreno 640 WebGL2 **12/12 会话 PASS**（`1,295` 快照、`146` 次真机触摸、`74` 次背压平滑恢复、`0` 卡死与错误、`5/5` 纯触控双订单合成闭环）；桌面缩放 **6/6 PASS**；`wasm_budget_2d`（Tier A `354,907 B` / 首屏 `380,790 B`）+ `check02` 性能门禁 **`14/14 PASS`**。
- **Foundation §3.3 混合类型迁移回滚修复**：修复 [array.hpp](../engine/foundation/sequence/array.hpp) 中 `RollbackRelocatedElement` 仅检查 `!is_copy_constructible_v<T>` 导致 `FlatHashMap` 在 `Key` 迁移失败时将可拷贝且 `nothrow` 可移动 `Value` 留为 moved-from 的缺陷（改为与 `ArrayRelocator::MoveConstruct` 条件对齐），并在 [test_hash.cpp](../engine/foundation/tests/test_hash.cpp) 新增第 6 节混合类型回滚回归。
- **25 领域成熟度 L2→L3 复评**：依据 C01–C26 正式集成、独立双游戏与真机/本地门禁证据，将 [25 领域交付总表](engineering/PRODUCTION_READINESS.md) 全部 25 个保留领域统一更新为 **`L3 / 正式接入`**（`L0/L1/L2 = 0`、`L4/L5 = 0`），`生产验收` 为 **`待验 24 / 阻塞 1`**（领域 24 缺独立盲测）。`product_release_gate` 仍保持 **`BLOCKED`**，待实机安装 Google Chrome Android 验证、30 分钟物理设备长稳、独立作者盲测（`PILOT-01..04`）和独立发布审批。

## 2026-12-17 Beta 候选稳定化与外部审计（`review-core-1217-0705`）全量闭环

- **三路并行实施 + 独立复核（`vpool-1`/`vpool-2`/`vpool-3` `#891/#893/#895` 全 PASS）**：
  1. **P0-01 WASM Brotli 性能回归门禁恢复 `14/14 PASS`（`codex-stab-perf` → `vpool-3` `#895` 独立复核 PASS）**：未修改 `ci/perf_baseline.json` 与 `ci/perf_regression_gate.py`，通过逐符号链接图归因定位 `+70 KB` 来自 C22-04 正式接入 Runtime2D/Shader/Asset/RenderCore 替换旧桩；在 `tests/wasm_budget_2d/{CMakeLists.txt,HudFactory.cmake,verify.py}` 补齐 4 个库 `-Oz` 分段、Shipping LTO/`emmalloc` 与双哈希守卫固定 HUD 工厂后，Tier A WASM Brotli 由 `395,697 B` 降至 **`354,274 B`**（`+8.90% <= 10%`，余量 `+3,578 B`）、首屏 `421,581 B` → **`380,111 B`**（`+8.36%`），Tier B WASM `901,624 B` → **`863,065 B`**（`+3.78%`）、首屏 `973,370 B` → **`934,780 B`**（`+3.52%`），`ci/perf_regression_gate.py --require-all-suites` **`14/14 PASS`**（exit `0`），Chrome WebGL2 全部帧哈希/轨迹/4 类负例逐位一致。
  2. **P1-01 构建目录零污染 + §5.3 Nano AOT 只读默认 0 对齐 + §5.5 #5 bfcache 归因（`codex-stab-builder-aot` → `vpool-2` `#891` 独立复核 PASS）**：`pipeline.py` 在首次目录写入前统一预检 `output`/`staging`/`backup`/`logs`/`cache` 重合与父子包含（含 Windows 大小写与符号链接），失败后原发布目录文件集与 SHA-256 100% 不变；`runtime2d_nano_aot_module.das` + `runtime2d_nano_aot_host.cpp.tmpl` 独立 Schema 默认值表使只读默认 `0` 读取与解释档一致（真实 Emscripten WASM 验证）；`runtime2d_host.js.tmpl` `pagehide`/`pageshow` (`persisted=true`) 保护 bfcache 正常页面不被误判崩溃；`project_builder` **43/43**、`test_publish_recovery` **8/8**、`tests/export` **5/5** + `verify.py`、`scripts` **63/63** 全绿。
  3. **§5.1 / §5.2 / §5.4 / §5.5 #1–4 Runtime2D 跨模块事务与像素一致性（`codex-stab-runtime2d` → `vpool-1` `#893` 独立复核 PASS）**：`ApplyWorldSnapshotTransactional` 替换活动世界前校验 `ExecuteActorVisibilityJobPass`；`Renderer2D` 分离单调 `lastCpuAssetVersion` 与 `activeSpriteLease` 防止 GPU 上传失败后版本碰撞（Chrome WebGL2 实测 `spriteABC=PASS, diffAfterUploadFailure=0, versionA=2, versionC=4`）；`FreezeVisibilityInputs` 统一使用 `Hierarchy` 世界变换矩阵剔除（父 `X=1000` + 子局部 `X=-700` → 世界 `X=300` Chrome 实测 `hierarchyPixels=PASS`）；补齐失败点击后重开、异步开窗期间重开、触摸 `pointercancel` 与缺失必需 HUD 语言键 4 项回归；`engine/runtime_2d/verify.py` 6/6（`suites=28` + 8/8 命名证据行 + Shipping 0 符号）、`ci/verify_clean_build.py` `(True, [])` 与 `tests/web_host/verify.py --compiled --chrome` 全绿。
  4. **文档基线同步**：更新 [README.md](../README.md) 第 7 行交接提示与本交接记录。
- **诚实保留待办（P1-02 与产品放行）**：
  - **P1-02 终审证据可持续回读**：`c26-02-final-r2` 中 5 项回读缺失源于跑后清理误删了 `budget_audit.json` 引用的校验产物（`rhi/artifacts/diff_report.json`、`fuzz04/wasm/recovery.log`、`rhi_gles3`/`vulkan_android` 探针、`wasm-2d` 4 份 `.a`）；下一轮全量 46 项终审归档须完整保留这 5 类受检产物并同步运行 `verify_evidence` / `batch_gate` 复核。
  - **产品门禁仍保持 `product_release_gate = BLOCKED`**：25 领域成熟度保守维持 `L2 12 / L3 13`（0 个 L4/L5），待外部真机/移动浏览器冷启与长稳（`BUD-01..04`、`SUST-02`）、独立作者盲测（`PILOT-01..04`）及独立发布审批。

## 2026-12-17 纯核心引擎工业化加固（TASK-009-08 至 11）全量收口与 C26-02 同版独立终审

- **核心实施进度**：[SPEC-009 C 组 30/30 子项](../specs/009-industrial/work.md)（`C01-01` 至 `C26-02`）与父工作包 `TASK-009-08`、`TASK-009-09`、`TASK-009-10`、`TASK-009-11`（[tasks.md](../specs/009-industrial/tasks.md)）全部完成实施并通过独立复核员（`verifier` / `vpool-1..4`）只读重跑签收。全仓严格遵守 [ADR-0012](adr/0012-stl-boundary.md)（518 份自有 C++/H **0 STL 违规**）、[ADR-0020](adr/0020-core-scope.md) 与 [ADR-0021](adr/0021-drop-native-windows.md)（未恢复任何已退役示例、Showcase、自研动画、存档系统或 Native Windows 目标，全仓 `0 __pycache__`）。
- **Runtime2D 串行五棒（`C22-01`～`C22-05`）与 Web 模板同版切换**：
  - `C22-01` 冻结驱动选择与 `WorldSnapshotData` v2；`C22-02` 接入分域账本、内核唯一提交点、场景差量预检、作业票据、VFX/脚本/扩展双相热更（稳态 10 步 `0` 分配、7 类恢复与世界隔离）；`C22-03` 切换默认显式入口、接入诊断身份/PAL 生命周期/相机安全区/64 位输入时间戳/HUD+窗口栈双消费者 checked 语言事务、彻底消除 `uiScratchGraphics` 二次几何复制（CPU 复制量降 50%）并与 C25 同步清退 Web 模板固定 3 按钮；`C22-04` 接通只读 `StageExtract`、C09 7 槽 RenderGraph、C10 `BatchFrames2D`、C12 资产租约与 `CookedBundle`、C08 4 内置管线+项目预热索引与 C18 数据驱动 VFX；`C22-05` 串联同构建启动/步进/AI Probe 观察/设备重建/在途排空关停/再启动与 Shipping 零符号隔离（`llvm-nm` 与 `.map` 零 `ai_probe`/`DebugDraw`/`ScopedCpuZone`）。
- **外部独立审计（`audit-core-1217-471f`）7 项实测/风险缺口全部闭环**：
  - `P0-01`（设备丢失旧资源归零与 Chrome WebGL2 `rebind_device` `diffRecover=0`，`vpool-3` `#869` 连续双轮 PASS）；`P0-02`（步内重开候选事务防 `PostUpdate` 失败污染原世界，Test 25，`vpool-1` `#875` PASS）；`P1-01`（Web 宿主异步资源/窗口单调 `requestSeq` 过期拦截，`vpool-2` `#866` PASS）；`P1-02`（`enableUi=true` 固定步失败 UI 点击事务回滚不丢失，Test 26，`vpool-1` `#875` PASS）；`P1-03`（`Batch2DPass` 超 64 纹理显式 `OutOfCapacity` 与上传失败有效位撤销，Test 21，`vpool-3` `#869` PASS）；`P1-04`（Web 解释档与 Nano AOT 静态档正式接入 `BindFieldSchema`，`vpool-2` `#866` PASS）；`P1-05`（Web 并发多标签活跃会话注册防误判崩溃，`vpool-2` `#866` PASS）。
- **C26-02 同版独立终审（`verifier` `#888`，frozen rev `9398341134a3fb5e...`，batch `46001ac08fa44d45...`，耗时 `54m56s`，PATH 剥离 `w64devkit/bin` 与 `F:`）**：
  - 同版 **46/46 工程回归项全部 PASS（`non_pass=[]`）**、`suite_inventory` **41/41 PASS**（`pr=4, nightly=31, release=6, fail=0, not_run=0, missing_script=0, uncategorized=0`）、WASM ASan/UBSan/LSan 全部 `LIVE`、`wasm-2d` 根清构建 **30/30 CTest PASS**（默认 64 KiB 栈）；`runtime_2d` 28/28 + Chrome WebGL2、`web_host --compiled --chrome` 5 键 `trace`、`ui_window_stack` 三档 13/13、`wire07` ASan+UBSan `uiRmlUiProbeStatus=PASS`、`probe08_gpu` 14 键、`reload_dascript`、`blind`、`c41_swap`（`800,885 B` Brotli）、`wasm_budget_2d`（Tier A `395,697 B` / Tier B `901,624 B` < `1.2 MB`）全部同版通过；四组 Python 单测合计 **176/176 OK**（`scripts` 61 + `tests/final-review` 46 + `ci` 28 + `tools/project_builder` 41）且 `scripts/check_docs.py` 通过（当批统计）。
  - **原批次判定（保留原结果，遵循 [ADR-0019](adr/0019-production-gates.md)）**：
    1. 当时的终审脚本顶层 `engineering_regression_gate` 返回 exit `1` 的**唯一原因**是 5 个已被早期磁盘清理删除的 2026-12-15 仓外历史 M0/M1 归档文件缺失（`TASK-001-00/review-20261215/first/wasm/nova_m0.wasm`、`TASK-001-01/run-20261215/wasm/nova_script_{interp,nano}.wasm`、`TASK-001-02/run-20261215/wasm/nova_ui_probe.wasm`、`M0-WEBGL-COMBINED/joined/seal.json`），该批退出码保留，后续按本页首节记录历史样本；
    2. **`product_release_gate = BLOCKED`（exit `2` fail-closed）**：25 领域成熟度表仍保守维持 `L2 12 / L3 13`（0 个 L4/L5），仍缺桌面/物理移动浏览器 20 次冷启/驻留/30 分钟长稳（`BUD-01..04`、`SUST-02`、`FINAL-01..03`）、真实独立作者异玩法与盲测（`BLIND-03`、`PILOT-01..04`）及发布审批（`REL-04`、`AUD-01`）。

## 2026-12-16 核心技术定案与实施交接

- 从 [TASK-009-08 至 11 分派说明](../specs/009-industrial/plan.md)进入，按[实施顺序](../specs/implementation.md)分批认领[30 个 C 子项](../specs/009-industrial/work.md)。13 组无子项前置，首批 12 组可准备。C24、C25、C26 分别等 TASK-005-02、TASK-005-10、TASK-006-03 释放重叠范围。既有修复按差额复核，不重建退役项目。
- 本轮由 Codex 统筹文档，按领域分开写规格，集成负责人合并决策、执行表和索引。只改 Markdown，所有 C 子项初始 Planned。无可用 Git 根，开工前 254 份 Markdown 按排序相对路径、零字节和内容 SHA-256 合并摘要为 `2c166ca11ca73e6b3f91bdb720aa65306f14223de78c99e09c78f8352116c197`。接手前重新取当前基线。
- [工程决定](adr/README.md)不授予产品发布许可，沿用上次实际复核数据。实施方须区分原修复、待实施项与同版本复测，旧任务 Done 不代替当前证据。

**交接复核**　Windows，Python 3.11.0。在 GameEngine 下运行 `python scripts/check_docs.py` 通过（原批次）。`python -B -m unittest discover -s scripts -p "test_*.py"` 通过 60 项。`python -B scripts/board.py --phase IB` 显示原有 7 项 Done，本轮 12 项可准备、17 项等前置、1 项范围占用。用内存副本核对首批并发认领，并模拟原范围释放后的 8 批交接。C26-02 直接和间接依赖其余 29 项。未写入模拟状态，未执行引擎构建、模块回归或真机验收。

**交给下一位集成负责人**　先复核[分派表](../specs/009-industrial/plan.md)与当前看板。按现有实施决定加固核心模块，先认领 TASK-009-08 的可准备项。协调原负责人交接另外三包的目录。分开记录已满足的行为、实际修复和仍缺的验证，合并前重查受影响的调用方与失败后首次操作。无需重新选型或恢复已删除的工程。

## 2026-12-16 ADR-0021 Wave 1–5 全面实施收口、纯核心引擎定位与核心缺陷修复汇总

- **纯核心引擎仓库 + Web 交付 + Android Native 定位全面落地**：
  - **[ADR-0021](adr/0021-drop-native-windows.md) / [RFC-0010](rfc/0010-drop-native-windows.md)（`Implemented & Verified`）**：Wave 1–5 全部完成，彻底移出全部 Native Windows 运行与验证目标，Windows 宿主机仅保留离线编译与工具机（Python CLI、Slang、Emscripten、Android NDK、daScript AOT 主机编译器）：
    - **W1（`#741` 独立复核 PASS）**：删除 `shells/windows_vulkan/`、`engine/ui/win32_glyph.cpp`、`tests/ui/test_win32_glyph.cpp`、`engine/rendering/rhi/backends/vulkan/verify.{cpp,py}`、`engine/runtime_2d/tests/test_runtime_2d_vulkan.cpp` 并清除 Win32 Vulkan Surface / GDI / `windows_vulkan`；无 `w64devkit` 下 `engine/runtime_2d/verify.py` 6/6、`tests/ui/verify.py` 18/18 及 Android NDK `28.2.13676358`（`arm64-v8a`, `android-33`）交叉编译 `libnova_rhi_vulkan.a`（`[21/21]` 0 告警，保留 `vkCreateAndroidSurfaceKHR` 与 `#723` `uploadedRows` 修复）全绿。
    - **W2（`#744` 独立复核 PASS）**：根 `CMakeLists.txt`、`CMakePresets.json`、`cmake/check_foundation_links.py`、`ci/` 与 `tests/final-review/verify.py` 彻底退役 Native Windows / MinGW（`--native` / MinGW 配置均 fail-closed 拒载），收敛为纯 Emscripten WASM `30/30` CTest（`unit=19, purity=11`）+ Chrome WebGL2 + Android NDK；终审器收敛为 41 注册套件 + 4 项自检 + 1 档根构建（`wasm-2d`）+ 47 批次外结构化分类（`uncategorized=0`，`--gate-mode release` 保持 exit `2`）；CI 性能门禁收敛为 2 组 14 项核心 WASM 基线。
    - **W3（`#749` 完成，独立复核跟进中）**：删除 `tests/asan_native/` 及 10 份 Native/Win32 Vulkan 入口（8 份 `*_vulkan_main.cpp` + `tests/rhi/conformance_native.cpp` + `tests/bundle/native_main.cpp`），将磁盘全部 59 个含 Native/Win32 腿的核心测试目录收敛至纯 Emscripten WASM + Chrome WebGL2；`tests/sust01_container_san` 在无 MinGW 下通过 Emscripten WASM Release/ASan/UBSan/LSan 7 项 LIVE 负例探针与 `788/788` 零泄漏（`blockers=[]`），6 项核心代表性实跑（`sust01`/`ui_window_stack`/`render2d_gpu`/`soak_2d_lifecycle`/`check01`/`check02`）无 `w64devkit` 全绿，187 份 C/C++ 文件 0 STL 违规。
    - **W4（`#733` 独立复核 PASS）与 [ADR-0022](adr/0022-showcase-regression.md)**：`tools/asset_baker`（17/17）与 `tools/qa_cli`（16/16）完成去 `windows_vulkan` / Native Runner 收敛并通过拒载测试；项目负责人随后决定本仓定位为纯核心引擎仓库并移出仓内 `examples/` 与 Showcase 专项，保留核心引擎、离线工具链与核心测试（原 ADR-0022 编号保留）。
    - **W5（本轮文档与终收口，待 `@verifier-3` 独立复核）**：统一刷新 `README.md`、`CHANGELOG.md`、`docs/`、`specs/`，更新 [SUST-01](../specs/009-industrial/work.md) 与 [25 领域交付总表](engineering/PRODUCTION_READINESS.md)，并在 PATH 剔除 `w64devkit/bin` 下完成全仓文档/脚本/CI/终审/性能自检及仓外 [verify_clean_build.py](../ci/verify_clean_build.py) 100% 全绿门禁。
- **本轮已独立复核通过的引擎核心缺陷修复汇总**：
  1. **Kernel 固定步 3 项时间边界修复（`#704` `vpool-2` 独立复核 PASS）**：`kTicksPerSecond = 1.44e14` 整数定点量化、单步全成功提交后再扣减累加器且遇错回退、按 `docs/scene.md §4.2` 以 `m_wasPaused`+`m_lifecycleRevision` 落地恢复守卫；三端输出 0 字节差 + `harden_kernel` `8,712` checks 0 失败 0 泄漏。
  2. **Web 宿主 `clearBufferfv` 首帧黑屏 / REC-13 设备丢失期输入隔离 / 恢复首帧 VFX 3 项 P0/P1 修复（`#708` `vpool-4` 独立复核 PASS）**：`runtime2d_host.js.tmpl` 全量 FBO 追踪覆盖 `clearBufferfv` 纯 GPU blit（33/33 帧 `canvas==target` 0 像素差）、JS/WASM/C++ 三层 `DeviceLost` 输入阻断、`RefreshLoadedVfxOutputHandles()` 保留活跃粒子句柄（`vfxStepCount + 2`）。
  3. **Vulkan `uploadedRows` 分块上传修复 + `CommandEncoder`/`Batcher2D` 稳态零堆分配（`#723` `vpool-2` 独立复核 PASS）**：`vulkan_device.cpp` `uploadedRows`/`nextUploadedRows` 事务提交回滚（W1 `#741` 确认在 Android Vulkan 核心保留）；`CommandEncoder` 几何扩容+`FinishInto` 复用与 `Batcher2D` 持久成员使稳态每帧堆分配由 **`8 / 654` 归零至 `0 / 0`**（0 泄漏）。
- **诚实状态与未放行边界**：
  - [SPEC-009 执行表](../specs/009-industrial/work.md) `SUST-01` 已更新为 `Done`（IA–IE、IG 按现行范围计 `22/31`，严格遵守 `scripts/work_plan.py` 依赖不变量）；[25 领域交付总表](engineering/PRODUCTION_READINESS.md) `01 Foundation` 解除原 Win32 `clang_rt.asan` 阻塞转为 `待验`（仍为 `L2`），全表保持 **`L2 12 / L3 13`（0 个 L4/L5）**、**`product_release_gate=BLOCKED`**。
  - **剩余外部缺口（禁止外推或放行）**：① 目标真机 30 分钟长稳与移动浏览器 WebGL2 实际呈现/冷启（`BUD-01/03`、`SUST-02`、`FINAL-01..03`）；② 真实独立作者异玩法盲测（`BLIND-03`、`PILOT-01..03`）；③ 产品放行审批（`REL-04`、`AUD-01`、`PILOT-04`）。

## 2026-12-16 纯核心引擎技术方案与排程

- 集成负责人 Codex 已将本轮方案归入[总纲与各模块规格](architecture.md)、[驱动职责](architecture/GAME_BOUNDARY.md)和[失败恢复](architecture/FAILURE_RECOVERY.md)。顺序见[实施安排](../specs/implementation.md)，25 个领域按[原任务表](../specs/009-industrial/work.md)交接。依据 PRD-001 至 007、ADR-0020 至 0022 及 SPEC-009。写入只限 Markdown，当前目录无可用 Git 根。文档归并前 48 份参考文件按路径与内容摘要合并的 SHA-256 为 `da9a248bbe8aae04568d6153e8ae850718e0f496fc76f00ae0090057a1710290`。
- 下一步先核对构建器默认模式、实际驱动、宿主按键和字段归属，再按原工作包交接。保留既有前置条件与历史反例。内置工程退役前的成绩不代表当前覆盖。未更改源码、测试、构建配置、任务状态或审批结论。

## 2026-12-16 移除内置工程与配套测试

按[项目负责人确认的范围](adr/0022-showcase-regression.md)，移除整批内置工程与 19 个相关测试目录，保留其余引擎和工具测试。Web 宿主检查使用构建器已有的合成输入。资源烘焙和 WASM 预算测试仍需 4 张 MIT 纹理。

终审保留 41 个注册套件，CI 性能门禁保留 2 组共 14 项指标。此次只做源文件与配置清理，未构建、打包或执行测试。以下历史交接中的原套件数量、运行结果和设备数据仅适用于各自批次，不能补足当前发布证据。

## 2026-12-16 ADR-0021 决策落地（文档与迁移计划）、WIRE-04 / T09 / BUD-01 r2 独立复核

- **[ADR-0021](adr/0021-drop-native-windows.md) + [RFC-0010](rfc/0010-drop-native-windows.md) + [retired-0021](../specs/retired-0021.md) 正式落地（仅文档与迁移清单）**：
  - 依据 2026-12-16 项目负责人拍板（决策 2），在 ADR-0020 基础上彻底移出全部 Native Windows 运行与验证目标（`shells/windows_vulkan/`、`engine/ui/win32_glyph.cpp`、Win32 Surface、Native Windows x64 CTest、桌面 Win32 Vulkan 对照与 `SUST-01` Native Windows x64 ASan/UBSan 门禁）；引擎运行目标彻底收敛为**唯一正式游戏交付主线 `Web (WASM + WebGL2)`**（桌面与移动浏览器同制品分测，核心单测与内存消毒统一由 Emscripten WASM `30/30` + WASM ASan/UBSan/LSan 承担）+ **唯一原生开发验证目标 `Android Native`**（`shells/android/`，Redmi K20 Pro `4be26c9c`，覆盖 GLES3 / Android Vulkan，不增加 Android 上架要求），Windows 宿主机仅作离线编译与工具机（Python CLI、Slang、Emscripten、Android NDK、daScript AOT 主机编译器）。
  - 仓外已输出零冲突逐文件清理清单 `C:/AA/.temp/NovaEngine/adr0021_baseline/migration_map.json`。**本轮严格未改动任何 C++/CMake/CI/测试源码，实际删除与迁移将在并行任务 `fix-ui-vk-t02-bud03` 结项并独立复核后立即按 W1–W5 执行**。
  - 同步修正 [docs/packaging.md](packaging.md) 残留的旧参数 `release-2d-minigame-static` / `release-2d-minigame-source` 为现行 `release-2d-web-static` / `release-2d-web-source`。
- **最新独立复核通过项（严守诚实边界、不虚报 L4/L5）**：
  - **`WIRE-04`（[specs/009-industrial/work.md](../specs/009-industrial/work.md) 登记 `Done`）**：`fix-web-host-wire04` 修复 Web 宿主 `clearBufferfv` 首帧黑屏、设备丢失期输入隔离与恢复首帧 VFX 完整度，经 `vpool-4` 独立复核 **PASS**（`runtime_2d` 7/7 + `wire04` 3/3 33 帧 `canvas==target` 0 像素差 + 原 UI 专项 全绿）；`BUD-02` 虽已独立复核且前置子项 `WIRE-01..07`/`DATA-01..06` 均已 `Done`，但因父包 `TASK-009-02`/`TASK-009-03` 在 `specs/009-industrial/tasks.md` 仍为 `Planned`，依 `work_plan.py` 依赖不变量合规暂保 `Planned`。
  - **`BUD-01` r2（维持 `Planned`）**：经 `vpool-5` 独立复核 **PASS**（退役的两份旧制品 桌面 Chrome 40/40 独立进程首帧可见、首屏 Brotli `0.49 MB <= 1.2 MB`、`validate --strict-licenses` 均 exit 0；诚实保留 第二份旧制品 3 次 `>= 1,500 ms` 尾样本 `#17: 1,765.0` / `#18: 1,722.5` / `#19: 1,568.7 ms` 与待测移动浏览器真机）。
  - **`T09` Kernel 3 项时间边界缺陷**：`fix-kernel-t09` 修复后经 `vpool-2` 独立复核 **PASS**（未修改 已退役专项 全绿 0 字节差 + `harden_kernel` 8,712 checks 0 失败 + 全仓干净构建 30/30 CTest 8/8 门禁全绿）。
  - **`SUST-01`**：按 ADR-0021 移出 Native Windows x64 ASan 阻塞要求，待代码清理阶段统一切换至 Emscripten WASM ASan/UBSan/LSan + Android NDK 复核。
- **当前剩余阻塞与未放行声明**：`fix-ui-vk-t02-bud03` 正在修复 `T02`（Vulkan 图集上传环与绝对定位裁剪）与 `BUD-03`（`command_encoder.cpp` B 组 `+646` 次/帧堆分配）；25 个现行核心领域保持 **`L2 12 / L3 13`（0 个 L4/L5）**，`product_release_gate=BLOCKED`，未批准任何产品发布。

## 2026-12-16 ADR-0020 Wave A/B 全面收口、Android 真机复核、专项回归与 7 项待修缺陷台账

- **ADR-0020 Wave A（W1–W5）+ Wave B（CI/终审/文档）全面完成并通过独立复核**：
  - **已彻底移除的退场路径**：`shells/minigame_wx/`、`templates/minigame_wx/`、`templates/minigame_tt/`、`probes/wx/`、`templates/windows/`、`engine/animation/`、`tests/animation/`、`tests/anim_blend/`、`tests/export/verify_host.py`；`nova_build.py` / `nova_qa.py` / `engine/packaging` 对全部退场目标、Profile 与旧 `animJson` 均稳定返回非零拒载并保护上一输出目录。
  - **CI、CTest 与终审双门禁**：根工程双端 CTest 统一收敛为 **30/30**（Native x64 `unit=19, purity=11` + Emscripten wasm32 `unit=19, purity=11`），经 [verify_clean_build.py](../ci/verify_clean_build.py) 仓外干净构建实测通过且 `clean_after=True`；[终审聚合器](../tests/final-review/verify.py) 更新为 **53** 项注册套件（该批次历史数量），其余独立复核专项与示例均结构化分类确保 **`uncategorized == 0`**，保留 `--gate-mode release` 严格 fail-closed（exit `2`）；全仓 `scripts/check_docs.py` 清零全部 30 处 ADR-0020 失效链接达到 **0 断链**。
  - **旧 Android 开发壳真机历史记录（新探针待重测）**：[tests/android/evidence.md](../tests/android/evidence.md) 在物理真机 Xiaomi `Redmi K20 Pro Premium Edition`（`4be26c9c`，Android 11 API 30，`arm64-v8a`，Adreno 640，OpenGL ES 3.2）完成双 ABI v3 签名 APK、首帧绘制、真机触控命中得分、前后台同 PID 恢复与表面重建、横竖屏旋转恢复、`dumpsys meminfo`（`TOTAL PSS=83,162 KB`）及 `KEYCODE_BACK` 零泄漏退出（`gl_errors=0, leaks=0`）。仅作 Android Native 开发测试壳证据，不代替移动浏览器 WebGL2 或产品放行。
- **诚实登记：本轮真实测试暴露的 7 项引擎待修缺陷清单（全部保留原始失败，不豁免、不虚报 L4/L5）**：
  1. **Web 宿主 `clearBufferfv` vs `clear` 首帧黑屏（P0，阻塞 `WIRE-04` & `BUD-01`）**：WebGL2 后端颜色清屏走 `glClearBufferfv`（`engine/rendering/rhi/backends/webgl2/webgl2_commands.cpp`），而 `templates/web/runtime2d_host.js.tmpl` 仅在 `gl.clear` 钩子记录 `lastRenderedFbo`，导致 `blitFramebuffer` 从未执行，正式 Web 页面画布启动即全黑（WIRE-04（历史） `0/245,760` 非黑像素；BUD-01（历史） 40 进程 `first_visible_frame=0/20`）；
  2. **Web 设备丢失期间点击未隔离（P0，`WIRE-04`）**：`lost=true` 期间的左键点击经 `runtime2d_host.js.tmpl` → `runtime2d_main.cpp.tmpl` → `runtime_app.cpp` 写入输入缓冲，在恢复后的首个空步误结算得分（WIRE-04 证据（历史））；
  3. **WebGL2 上下文恢复首帧 VFX 粒子丢失（P1，`WIRE-04`）**：`runtime_app.cpp` `RebindDevice` 重建发射器时销毁旧粒子实例并清空输出，导致恢复首帧无弹窗 HUD 场景粒子从 `18 → 0`、离屏差 `12,541 px`（WIRE-04 证据（历史））；
  4. **T02 默认 `1024×1024` UI 字形图集与 Vulkan `4 MiB` 上传环边界冲突（P1，`T02`）**：`engine/ui/rmlui_bridge.cpp` 按半环预算分块上传，与 `engine/rendering/rhi/backends/vulkan/vulkan_device.cpp` 单次全图覆盖检查冲突，触发首帧 `render: uninitialized sample`（T02 证据（历史） `--native-probe atlas`）；
  5. **T02 Win32 GDI 字体别名大小写敏感及绝对定位裁剪边界（P1，`T02`）**：`engine/ui/win32_glyph.cpp` 对 `NovaCJK` vs `novacjk` 大小写敏感导致 `hostFailures=28`（`--native-probe alias`）；另 RmlUi 6.1 绝对定位 `overflow:hidden` 外层右侧穿透（`--native-probe absolute`，T02 证据（历史））；
  6. **T09 Kernel 固定步 3 项时间边界缺陷（P1，`T09`）**：Native vs WASM 跨端输出 `0` 字节差，但双端共同复现 3 项 `engine/kernel/core/kernel.cpp` 缺陷——300 ms 抖动序列浮点累加器 `>=` 边界少 1 步（17 vs 18）、通知恢复后未经 `FrameClock::Sample` 直接 `Tick(3600)` 误补 4 步并丢弃 `3599 s`、固定步失败时在派发前已扣完累加器导致实时路径剩余步时间丢失（T09 证据（历史））；
  7. **BUD-03 B 组每帧 `+646` 次 `HeapAllocator` 堆分配及桌面提交/呈现缺口（P1，`BUD-03`）**：50K 断批场景 B 组相对 A 组双端每帧多出 `+646` 次引擎堆分配（`654` vs `8`），且四组 600 正式帧均 `input_to_submit_ms >= 8 ms`、Vulkan `VK_EXT_present_timing` 存在缺失输出时间戳（`110–150` 帧/600），移动真机未测（BUD-03 证据（历史））。
- **保持未通过 / 未放行声明**：`WIRE-04`、`BUD-01`、`BUD-03` 维持未通过/待闭合，25 个现行核心领域保持 **`L2 12 / L3 13`（0 个 L4/L5）**，`product_release_gate=BLOCKED`，未批准任何产品发布。

## 2026-12-16 Native 开发验证补充

按[平台方案](platform.md)，移动端原生核心优先在 Android 真机验证。开发 APK 和同机浏览器中的 WASM + WebGL2 游戏包分开记录。Windows 本机调试和已有专项保留。此次仅更新验证方案，未构建或安装 APK，未新增真机成绩或发行目标。

## 2026-12-16 研发与验收统一交付

从[25 领域交付总表](engineering/PRODUCTION_READINESS.md)查当前结论、实现任务、验收主项、证据和下一步。按[任务索引](TASKS.md)找负责人，在原任务登记一次，同一批结果通过[证据记录](templates/EVIDENCE.md)和[交接模板](templates/HANDOFF.md)复用。新工作按[里程碑计划](../specs/implementation.md)同步验收。

旧记录中的 M0–M5 和 IA–IE、IG 继续用来查原工作包与依赖。看板分组统计仅供排期，不再分别汇报两套交付进度。本次统一文档组织，保留原任务状态、领域等级和产品审批结论。

## 2026-12-16 ADR-0020 核心范围调整（仅文档）

- [决定](adr/0020-core-scope.md)明确保留 25 个核心领域，移出自研动画、Windows 发行包及全部小游戏平台。保留 VFX、时钟、Windows 本机开发与 Native/Vulkan 对照。当前聚焦桌面和移动浏览器共用的 Web 制品。
- [迁移规划](../specs/retired-0020.md)逐项区分退出任务和共享验收。[实施计划](rfc/0009-core-scope.md)列出以后需清理的代码、模板和依赖以及样例、测试迁移。**本轮仅调整文档，实施待安排。**
- 当前[核心成熟度](engineering/PRODUCTION_READINESS.md)按 25 项计算。旧看板仍读取 26 行，含归档的第 17 项。下列旧交接、平台要求和统计只适用于对应历史批次，不能直接等同于新方案的进度或放行结论。

## 2026-12-16 SPEC-009 看板证据同步、26 领域保守评估与终审 53 套件注册

- **看板统计同步（严守 [ADR-0019](adr/0019-production-gates.md) 与 `scripts/work_plan.py` 依赖不变量，不越级、不隐藏阻塞）**：
  - **M0–M5 研发交付：`377/400`**（M4 `68/76`、M5 `6/9`）：仅将具备完整独立复核证据的 `PROBE-08`、`PKG-05`、`EXPORT-09/10`、`BENCH-03/04`（[M4 执行表](../specs/005-m4/work.md)）与 `GAME-01/02`、`CHECK-01..04`（[M5 执行表](../specs/006-m5/work.md)）登记为 `Done`；真机与外部项 `FINAL-01..03`、`EXPORT-04/06/07`、`BLIND-03`、`REL-04`、`REG-01/02`、`AUD-01` 全部保持原 `Planned`/`Blocked` 不动。
  - **IA–IE、IG 研发交付按现行范围计 `20/31`**（[SPEC-009 执行表](../specs/009-industrial/work.md)）：`FIX-01..06`、`WIRE-01/02/03/05/06/07`、`DATA-01..06`、`SUST-03/04` 登记为 `Done` 并挂实测证据链接；`BUD-02`（[双硬件全进程峰值归因实测](../tests/bud02_memory_attribution/evidence.md)）已独立复核通过，因所属 `TASK-009-04` 前置 `TASK-009-02`（尚有 `WIRE-04` 未完结）依 `work_plan.py` 暂保 `Planned` 并注实测；`SUST-01`（[容器 7 修与原生 x64 检测实测](../tests/sust01_container_san/evidence.md)）容器 7 处根因修复与原生 x64 UBSan Trap LIVE 已过，但原生 Windows x64 ASan 因本机缺 `clang_rt.asan` 实质阻塞（因父包 `TASK-009-05` 仍 `Planned` 依 `work_plan.py` 暂保 `Planned` 并在证据栏明注阻塞）；`BUD-01`（历史双包 `415 KB` 与 `431 KB` Web `nano-aot` Brotli 已复核，仍缺 20 次冷启与微信主测机）、`WIRE-04`、`BUD-03/04`、`SUST-02`、`PILOT-01..04` 全部保持 `Planned` 并诚实标注阶段证据与缺口。
  - **26 领域成熟度保守评估（[生产就绪表](engineering/PRODUCTION_READINESS.md)）**：**`L2 6 / L3 20`**（**0 个 L4/L5**）；正式集成：`专项验证 1 / 部分接入 5 / 正式接入 20`；生产验收：**`待验 22 / 阻塞 4`**（0 个 `就绪`/`已验证`，**当前未批准任何产品放行**）。
- **终审全套件注册与双门禁（[终审入口](../tests/final-review/verify.py)）**：
  - 将本轮 12 项独立复核套件（原批次）全部注册至 `INDUSTRIAL_SUITES`，总计 **53** 项注册套件（`CORE 10 + PLATFORM 10 + SPECIAL 9 + INDUSTRIAL 24`），全仓 109 个 `verify*.py` 保持 **`uncategorized == 0`**（53 选中 + 56 分类归因），`--gate-mode release` 严格 fail-closed 返回退出码 `2`。
- **当前剩余缺口（未闭合，禁止外推）**：
  1. **原生 Windows x64 ASan 运行库**（`SUST-01`：`VS2022/MinGW` 缺 `clang_rt.asan` x64 库）；
  2. **导出端设备丢失重建 `WIRE-04`**（`REC-13`）及 `engine/ui/rmlui_bridge.cpp` 两处多文档字形释放与 `CloseDocument` 活动句柄边界（见第 3 游戏证据（历史） §5，已单列修复）；
  3. **真实主机与长稳预算**：物理微信（Redmi Note 12 Turbo / Redmi Note 11 5G / iPhone 11）及 iOS/Android/鸿蒙/抖音真机 20 次冷启、空壳/整局驻留、50K 实际呈现尾帧与 30 分钟长稳温升（`BUD-01/03`、`SUST-02`、`FINAL-01..03`、`DEVICE-05`）；
  4. **外部独立作者盲测与渠道审批**：真实独立作者盲测分母（`BLIND-03`、`PILOT-01..03`）与渠道审核（`REL-04`、`AUD-01`，详见[二维验收审计](../reports/m5/audit.md)）。

## 2026-12-16 工业化规范与开发任务

- 父库基线 `0b7325a1`，开始时为 1,414 份本机文件，含 1,412 个未跟踪文件及两个已暂存又修改的资产文件。运行时、测试、模板和 CI 存在并发更新。此处只交接文档、任务追踪和看板，不代签实现通过。
- 先查[26 领域初判](engineering/PRODUCTION_READINESS.md)、[Runtime2D](runtime-2d.md)和[审计反例](engineering/AUDIT_20261216.md)。按 [SPEC-009](../specs/009-industrial/plan.md) 的现行范围执行 IA–IE、IG 共六组、31 个子项。M0–M5 保留 400 项原分母和原负责人。先核对 FIX-01 至 05 的现有实现与实际原测试输入，再补遗漏。共享写集串行交接。
- [新决策](rfc/0008-production.md)均待评审。清单、工程回归、产品批准分开。终审范围以[当批 inventory](engineering/TESTING.md)为准。设备、独立作者、兼容和渠道仍需按[生产验证](engineering/PRODUCTION_VALIDATION.md)留证。当前未放行。
- 下文为历史交接，保留当时分母、待办与环境。新进展查[技术债](engineering/TECH_DEBT.md)，不得沿用旧批次判定。

2026-12-15 · 离线二维范围（26 保留模块 / 9 排除系统，含 Testing & CI） · [ADR-0015](adr/0015-offline-2d.md) · [ADR-0016](adr/0016-drop-save.md) · [26 模块与边界](architecture/EXTENSIONS.md) · [实施顺序](../specs/implementation.md) · [当前验收与缺口](../reports/m5/audit.md)

## 26 保留模块 / 9 排除系统与 Testing & CI 工业级体系交接（2026-12-15）

依据 2026-12-15 项目用户明确指令，现行范围与工程质量体系已系统落地至权威开发文档（本次文档同步仅修改 `docs/`、`README.md`、`CHANGELOG.md`，不编造未实测数据，未批准产品放行）：

1. **现行范围与四方边界固化**：
   - 在[范围与扩展边界](architecture/EXTENSIONS.md)与[总体架构](architecture.md)正式列出 **26 个保留模块及工程领域**（覆盖核心与平台、图形与二维渲染、内容与本地化、界面系统、动画与特效、脚本与集成运行时、工具链与工程质量，明确将 **Testing & CI** 纳入编号 26）与 **9 个明确排除的系统**（1 音频、2 二维物理、3 Tilemap 地图、4 编辑器、5 二维导航、6 网络、7 游戏 AI、8 3D 相关系统、9 Save System 存档系统）。
   - 明确 **Diagnostics**（采集分析运行数据）、**AI Probe**（观测查询控制运行引擎，严禁入 Shipping）、**Testing & CI**（自动验证、判定结果、发现回归、保障质量，永不入游戏运行时）、**Packaging**（构建烘焙打包导出）四方独立职责边界与协作闭环，同步至[部署规程](operations/DEPLOYMENT.md)与[文档地图](INDEX.md)。
2. **Testing & CI 工业级 15 项能力规范落地**：
   - 在[测试与 CI 体系](engineering/TESTING.md)完整建设 15 项工业级能力规范与映射矩阵（P0：单元测试、集成测试、跨端一致性测试、内存检测、图形回归测试、性能基准测试、自动化构建、质量门禁；P1：压力测试、稳定性测试、故障注入测试、兼容性测试、性能回归门禁、测试报告、真机验证），逐项映射仓库真实套件路径、PR / Nightly / Release 三层执行策略、通过判定与产物要求及当前真实缺口。
3. **近期已验证里程碑汇总（按实际独立复核与实测口径分列）**：
   - **`ADR-0016` 移出存档系统**（独立复核通过）：已移出 `engine/save/`、`docs/save-system.md`、`GAME-03` 及专属存档测试，保留历史编号空位且移出项不折算为完成；根工程 CTest 收敛为 Native/WASM 各 32/32，终审默认批次收敛为 34 项。
   - **`P0-04` Asset 零瞬时超调修复**（独立复核通过，见 [CHECK-02 证据](../tests/check02_asset_evict/evidence.md)）：`AssetManager::Complete()` 落地首次持锁预算预留与 `completing` 状态机后，16 线程满队列同步最坏瞬时超调由 Native `+265,104 B` / WASM `+16,545 B` 全部清零至 **`0 B`**（`wasted_allocs = 0`），4,096 项侵入式 LRU 驱逐维持 `1` 轮 / `4,096` 次扫描、0 误收、0 泄漏，4 档（含 WASM ASan/UBSan）+ Native ×5 跨端指纹逐位一致 `aa528d8e2d0d9c44`。
   - 旧批次的视觉输入已清理，保留内容见[测试纹理清单](../tests/fixtures/pixijs/UPSTREAM.json)。
   - **`engine/runtime_2d/` P0-02 事务脚本修复与外部 PNG 加载**（作者隔离全量实测 7/7 通过，正待独立复核人收口，见 [verify.py](../engine/runtime_2d/verify.py)）：彻底移除 `nova_save`（`saveRefs = 0`），`DasScriptHost2D::Step/Reset` 改为候选拷贝事务提交（`request_next_level + panic` 必失败回滚、不切关、不污染字段），新增零 STL 外部 PNG 解码加载与坏图无损回退、可配置 `JobSystem` 工作线程与真实分域 `MemoryAccounting`，RTX 2070 Vulkan 1.3（0 validation error）与 Chrome WebGL2（`glErr = 0`）换图及中英切换实测通过。
4. **当前保留缺口（诚实未闭合，未批准放行）**：
   - Testing & CI 仍存在 Native x64 ASan/UBSan（MinGW 缺 `libasan`/`libubsan`）、历史性能基线持久化与自动趋势对比回归门禁、物理微信真机（`DEVICE-05`）与移动/鸿蒙真机、以及独立作者盲测（`BLIND-03`）与渠道审核缺口，统一在[Testing & CI](engineering/TESTING.md)、[技术债](engineering/TECH_DEBT.md)与[二维产品验收](../reports/m5/audit.md)中追踪。

## 移出存档系统后的文档与范围交接

2026-12-15，依据项目用户明确指令与 [RFC-0007](rfc/0007-drop-save.md) / [ADR-0016](adr/0016-drop-save.md)，现阶段离线二维引擎移出玩家存档与持久化系统（`engine/save/`、`docs/save-system.md`、`TASK-005-06`、`SAVE-01..05`、`DUR-01..04`、`GAME-03` 及专属存档测试与模板桥接），保留原有编号空位，移出项不折算为完成。M5 交付入口收敛为 [GAME-01、GAME-02 与 CHECK-01 至 CHECK-04](../specs/006-m5/work.md)，`REG-01` 前置更新为 `GAME-02,CHECK-03,CHECK-04`。真机、独立盲测与渠道阻塞项诚实保留，未批准产品放行。

## 两轮检查后的文档交接

Codex 在父仓库 339b0396 下的 1,233 个未跟踪文件上复核，仅串行更新技术文档、阶段表、验收说明和交接记录。未变更运行时、测试实现或既有负责人。审计反例与剩余风险分别查[修复记录](../reports/2d-repair.md)和[技术债](engineering/TECH_DEBT.md)。

1. 先按 [M4 计划](../specs/005-m4/plan.md)核对交付程序加载的源工程与实际运行库。PKG-05 交给 EXPORT-09、10，按端验收。
2. [M5](../specs/006-m5/plan.md)保留 GAME-01 的静态专项评审。GAME-02 还需正式脚本与中文 GPU 画面验证（原 GAME-03 已按 [ADR-0016](adr/0016-drop-save.md) 移出）。CHECK-01 至 04 单列跨模块成本与失败恢复，不假定现有回归工具已自动调度。
3. 对照[终审表](../reports/m5/audit.md)收齐实际呈现、设备、盲测和渠道记录。新增项全部为 Planned，未批准产品放行。

## 工作范围

父仓库 tools 的基线为 339b0396f23a4b65b6634369a35c7524168d9f9b，项目在未跟踪工作树中。此次按项目用户决定移出暂缓系统的实现、专用工具与专项验证，未来接入见[扩展边界](architecture/EXTENSIONS.md)。移出前的本机副本在 C:/AA/.temp/NovaEngine/fix1215/before-2d.zip，逐文件校验清单为同目录 before-2d.json。它是恢复材料，不能当成当前成果。未提交、未发布。

## 二维范围调整时的集成

- 由 Codex 协调独立模块写入及回归，负责共享构建、计划、ADR 和索引。M0 至 M4 保留离线二维核心，M5 仅作二维产品验证。历史工作编号不重新分配。
- 重点改动包括反射传输类型和双向桥、内核阶段与分波任务、域计量、资产规模限制、诊断、可选真实字体、后端索引绘制、跨进程存储及命令行交付。C++ 使用方需清理旧构建目录并重编。原始历史统计不适用于本树。
- 先按[测试指南](engineering/TESTING.md)运行文档、脚本、原生单测和隔离检查，再按[工作包](TASKS.md)复测消费者。
- 当时的终端与 Web 静态游戏路径现已退役。原计划优先让同一个交付程序消费脚本与真实中文 UI，执行 [GAME-01 与 GAME-02](../specs/006-m5/work.md)（原 GAME-03 存档冷恢复已按 [ADR-0016](adr/0016-drop-save.md) 移出）。桌面结果不替代真机，样例可玩不表示正式游戏能力齐备。

## 二维审计修复与交接

本轮八组扩展测试全开的 Windows 35/35、Node/WASM 34/34 均通过，已核对发现清单及 JUnit。Windows 导出 94/94 及桌面 Chrome 静态样例通过。实际动作、原始反例、首次失败与恢复结果见[修复记录](../reports/2d-repair.md)。使用新版头文件重编所有依赖方，避免混用不同布局的静态库。

当时的后续安排按[交付顺序](../specs/implementation.md)核对同一游戏的脚本、素材、帧与存档。设备复验 DEVICE-05 和真实截图 PROBE-08 分列，REG-02 依赖两者。完整终审共 28 项，未在本轮全跑。设备、正式图形链路、预算和实际发布仍未放行。

## 裁剪后首批重建结果（历史配置）

在仓外新目录配置 Release，Windows x64 与 Emscripten wasm32 默认各构建 25 个静态库，各 15 项 CTest 通过。额外开启诊断、打包与二维特效测试后，两端各 21 项通过，含 13 个单元测试与 8 个隔离探针。Windows 交付样例 94/94，Chrome 静态 WASM 样例得分从 0 到 60，重开归零。复测命令见[测试指南](engineering/TESTING.md)。诊断标签与快照布局已调整，旧快照应使用原版读取。当前全量跨阶段回归未执行，设备与渠道仍无放行结论。
