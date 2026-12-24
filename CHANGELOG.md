# NovaEngine 变更记录

## 2026-12-24 · Wave 11 跨层闭环、人体工学、诊断检查器与核心控制器扩展（`acc05b0..0fc5557`）

- **daScript + NanoAOT 1:1 玩法 API 对等（C20 / C22，`0b8f6c3`）**：在 [script_bridge_das.cpp](engine/runtime_2d/script_bridge_das.cpp)、[runtime2d_nano_aot_module.das](templates/web/runtime2d_nano_aot_module.das) 与 [runtime2d_nano_aot_host.cpp.tmpl](templates/web/runtime2d_nano_aot_host.cpp.tmpl) 向解释档与 NanoAOT 对称暴露 Wave 10 空间查询与 Camera2D 手感 API（`world_query_count_in_rect`/`world_query_count_in_radius`/`world_find_nearest_entity`/`camera_add_trauma`/`camera_set_world_bounds`/`camera_set_pixel_snap`/`camera_reset_shake`），通过 **`API-PARITY functions=185 constants=32`** 且 Shipping 档 **`leaked_obj=0 leaked_map=0`**（[verify_world_bridge.py](tests/reload_dascript/verify_world_bridge.py)、[test_world_modes.cpp](tests/reload_dascript/test_world_modes.cpp)）。
- **Runtime2D `QuantizedYSort`、`QueryLastBatchBreakStats` 与 `LocalProbe::InspectSceneJson` 实时内存驻留遥测（C10 / C22 / C23 / C24，`5ab7c59`）**：在 [renderer_2d.hpp](engine/runtime_2d/renderer_2d.hpp) / [renderer_2d.cpp](engine/runtime_2d/renderer_2d.cpp)、[runtime_app_render.cpp](engine/runtime_2d/runtime_app_render.cpp) 与 [runtime_app.cpp](engine/runtime_2d/runtime_app.cpp) 接通可选世界 `QuantizedYSort`（`SetWorldYSortRange`/`SetRuntimeWorldYSortRange`）、实时 `QueryLastBatchBreakStats`/`QueryRuntimeLastBatchBreakStats` 及 8 桶 `MemoryResidencyTelemetry` 实时采集暴露至 `LocalProbe::InspectSceneJson()`（Shipping **0 泄漏符号**），`nova_wave_integration_tests`（[test_wave_integration.cpp](engine/runtime_2d/tests/test_wave_integration.cpp)）扩展至 **12,921** 项检查 0 泄漏。
- **Spine 2D 人体工学扩展（P16 / Spine，`f18201c`）**：在 [spine_2d_ergonomics.hpp](engine/bridges/spine_2d/spine_2d_ergonomics.hpp)、[spine_2d_bridge.hpp](engine/bridges/spine_2d/spine_2d_bridge.hpp) / `spine_2d_bridge.cpp` 与 [runtime_spine.hpp](engine/runtime_2d/presentation/spine/runtime_spine.hpp) / `runtime_spine.cpp` 新增零 STL 零热路径分配的 `SpineMixRuleTable`、`SpineCompositeSkinSpec`、`SpineAnimationEventQueue` 与 `QueryBoneSocketTransform`（`SpineBoneSocketTransform`），扩展 [test_runtime_spine.cpp](tests/presentation/integration/test_runtime_spine.cpp)（P16 + 官方 Spine 4.2 PASS）。
- **C08 NVSH v1/v2 包检查器与 `PipelineCacheTelemetry` 卡顿指标（C08，`c11865f`）**：在 [shader_inspector.hpp](engine/rendering/shader/shader_inspector.hpp) / [shader_inspector.cpp](engine/rendering/shader/shader_inspector.cpp) 与 [pipeline_cache.hpp](engine/rendering/core/pipeline_cache.hpp) / [pipeline_cache.cpp](engine/rendering/core/pipeline_cache.cpp) 新增零分配失败关闭的 NVSH v1/v2 检查器（`InspectShaderPackageSummary`、`ShaderPackageSummary`）及 `PipelineCacheTelemetry`（`Prewarm`/`coldRuntimeCompiles`/`HasRuntimeHitch`/`HitRate`），新增 [test_shader_diagnostics.cpp](tests/project_shader_recovery/test_shader_diagnostics.cpp)。
- **C05 PAL `PalHapticsController` 与 `DisplayMetricsTransaction`（C05，`b0cb641`）**：在 [haptics.hpp](engine/platform/core/haptics.hpp) / `haptics.cpp`、[display_metrics.hpp](engine/platform/core/display_metrics.hpp) / `display_metrics.cpp` 与 [host.hpp](engine/platform/core/host.hpp) 新增零分配 4 槽手柄生命周期静音震动控制（`SyncHapticsWithLifecycle`）与多屏 DPI / 移动安全区原子事务队列，扩展 [pal_harden_runner.cpp](tests/harden_pal/pal_harden_runner.cpp)（**8,185** 项检查 MSVC / WASM / ASan / UBSan 逐位一致）。
- **C04 Kernel `KernelTimeScaleController` 与 `FrameTimingRing` 120 帧分位数环（C04，`8b31a6f`）**：在 [kernel.hpp](engine/kernel/core/kernel.hpp) / [kernel.cpp](engine/kernel/core/kernel.cpp) 新增 `kTicksPerSecond` 整数域确定性顿帧/时间缩放控制与 120 帧零分配栈排序分位数统计（`p50Us`/`p95Us`/`p99Us`/`maxUs`/`meanUs`），扩展 [harden_kernel.cpp](tests/harden_kernel/harden_kernel.cpp)（**11,806** 项检查 MSVC / WASM 逐位一致）。
- **C25 `starter-2d` 模板与 `check` 集成 Wave 9/10 输入配置档/连招与九宫格/序列帧图集（C25，`069edf8`）**：在 [scaffold.py](tools/project_builder/nova_builder/scaffold.py) 与 [pipeline.py](tools/project_builder/nova_builder/pipeline.py) 为 `starter-2d` 默认生成 `input/actions.json`（多配置档/`analogCalibration`/`combos`）与含 `flipbook`/`nineSlice` 的 `assets/atlas.json`，并在 `run_project_check` 接入行号定位校验，扩展 [test_e2e_scaffold_game.py](tools/project_builder/test_e2e_scaffold_game.py)（`project_builder` **266/266** PASS）。
- **正式就绪度边界**：25 领域维持 **`L3`（25/25，`0 L4/L5`）**，**`product_release_gate = BLOCKED`**，复杂文本保持 **`certified = false`**；物理 OS RSS / 跨端长稳验证、macOS/Xcode 27+、Android NDK 与物理真机复测、物理 iOS 真机、非 Adreno GPU 与正式签名/盲测仍为外部阻塞。详见 [docs/HANDOFF.md](docs/HANDOFF.md) 与 [docs/engineering/TECH_DEBT.md](docs/engineering/TECH_DEBT.md)。

## 2026-12-24 · Wave 10 运行时全栈接线、遥测、量化 Y-Sort 与构建器元数据扩展（`31e530b..acc05b0`）

- **Runtime2D `InputSystem2D` Wave 9 输入闭环接线（C14 / C22，`6bb3fd1`）**：在 [input_system_2d.hpp](engine/runtime_2d/input_system_2d.hpp) / [input_system_2d.cpp](engine/runtime_2d/input_system_2d.cpp) 与 [runtime_app_input.cpp](engine/runtime_2d/runtime_app_input.cpp) 接通事务性改键（`BeginRebind`/`StageRebind`/`CommitRebind`/`RollbackRebind`）、命名配置档（`RegisterProfile`/`UnregisterProfile`/`SwitchProfile`/`ActiveProfile`）、摇杆整形（`SetAnalogStickConfig`/`ShapeAnalogStick`/`FeedGamepadStick`）、`ActionInputBuffer`（`ConfigureInputBuffer`/`ConsumeWithCoyoteWindow`）与 `InputSequenceMatcher`（`RegisterComboPattern`/`LastComboMatches`），扩展 [test_input_transaction.cpp](engine/runtime_2d/tests/test_input_transaction.cpp)。
- **Runtime2D `ScriptWorldContext` 场景空间查询与 Camera2D 手感 API（C06 / C11 / C22，`49a5875`）**：在 [script_world_api.hpp](engine/runtime_2d/script_world_api.hpp)、[runtime_script_world.cpp](engine/runtime_2d/runtime_script_world.cpp) 与 [runtime_app_sim.cpp](engine/runtime_2d/runtime_app_sim.cpp) 以非虚 `GameplayProvider` 暴露（保持冻结虚表 ABI、零 STL），新增 `QueryEntitiesInRect`/`QueryEntitiesInRadius`/`FindNearestEntity` 与 `AddCameraTrauma`/`ConfigureCameraShake`/`ConfigureCameraFollowDeadzone`/`SetCameraWorldBounds`/`SetCameraPixelSnap`/`ResetCameraShake`/`QueryCameraSnapshot`/`QueryScriptCameraSnapshot`，新增 [test_runtime_gameplay_w10.cpp](engine/runtime_2d/tests/test_runtime_gameplay_w10.cpp)。
- **Runtime2D 组合补间与 `Painter2D` 程序化叠加接线（C10 / C22，`f4604f8`）**：在 [runtime_presentation_commands.cpp](engine/runtime_2d/runtime_presentation_commands.cpp) 与 [runtime_app_render.cpp](engine/runtime_2d/runtime_app_render.cpp) 接通组合补间序列/并行组及三次贝塞尔/`Yoyo` 控制（`SubmitRuntimeTweenSequence`/`SubmitRuntimeTweenGroup`/`SetRuntimeTweenPlaybackRate`/`ReverseRuntimeTween`/`SeekRuntimeTween`）与世界/屏幕 `Painter2D` 程序化叠加（`EnqueueRuntimeRoundedRectAA`/`StrokeRoundedRectAA`/`AnnularSector`/`RadialCooldown`/`CubicBezier`/`DashedPolyline`/`NineSlice`、`kMaxProceduralOverlays = 128`），新增 [test_tween_painter_w10.cpp](tests/presentation/integration/test_tween_painter_w10.cpp)。
- **Runtime2D 资产驻留、热重载、宿主收缩与 12,832 项全栈集成测试（C02 / C12 / C22，`1f58327`）**：在 [runtime_app.cpp](engine/runtime_2d/runtime_app.cpp) 与 [runtime_project_textures.cpp](engine/runtime_2d/runtime_project_textures.cpp) 接通 C12 三档驻留优先级、项目纹理事务热重载（`BeginRuntime2DProjectTextureReload`/`CommitRuntime2DProjectTextureReload`/`RollbackRuntime2DProjectTextureReload`）与 C02 `MemoryDomainResidencyReport` / `HostMemoryTrimCoordinator`（`TrimRuntime2DHostMemory`/`QueryRuntime2DMemoryResidencyReport`/`QueryRuntime2DAssetResidencyBreakdown`）；扩展 `nova_wave_integration_tests`（[test_wave_integration.cpp](engine/runtime_2d/tests/test_wave_integration.cpp)）至 **12,832** 项全栈检查 0 泄漏。
- **C23 诊断与 C24 AI Probe 内存驻留直方图与宿主收缩遥测（C02 / C23 / C24，`7b9bf47`）**：在 [telemetry.hpp](engine/diagnostics/telemetry.hpp)、[telemetry.cpp](engine/diagnostics/telemetry.cpp) 与 [memory_pressure.cpp](engine/diagnostics/memory_pressure.cpp) 新增 `MemoryResidencyTelemetry`（8 档 `sizeHistogram[8]`）、`TelemetryCollector::UpdateMemoryResidency` 与 `MemoryPressureTrimBridge`（保持 `engine/diagnostics/` 精确 **7 个公共头**、Shipping **0 泄漏符号**），并在 [ai_probe.cpp](engine/ai_probe/ai_probe.cpp) `InspectSceneJson()` 暴露 `"memoryResidency"`，扩展 [test_diagnostics.cpp](tests/diagnostics/test_diagnostics.cpp)、[tests/diagnostics/verify.py](tests/diagnostics/verify.py)、[test_ai_probe_telemetry.cpp](tests/ai_probe/test_ai_probe_telemetry.cpp) 与 [tests/ai_probe/verify.py](tests/ai_probe/verify.py)。
- **C10 Renderer2D 确定性量化 Y-Sort 键与 `BatchBreakStats` 遥测（C10，`fb3227b`）**：在 [sorting_group2d.hpp](engine/rendering/renderer_2d/sorting_group2d.hpp) 与 [batcher2d.hpp](engine/rendering/renderer_2d/batcher2d.hpp) 新增 `SortingMode2D::QuantizedYSort`、`YSortRange2D`、`ComputeQuantizedSortKey`/`ComputeYSortKey`/`ComposedSortKey2D`/`ComposeYSortKey` 及零分配 `BatchBreakStats`（`SummarizeBatchBreakStats`/`Batcher2D::BreakStats()`），扩展 [test_renderer2d.cpp](engine/rendering/renderer_2d/tests/test_renderer2d.cpp)。
- **C25 Project Builder 输入配置档/摇杆/连招与图集九宫格/序列帧校验（C10 / C14 / C25，`0ed53cd`）**：在 [action_map.py](tools/project_builder/nova_builder/action_map.py) 与 [atlas_tiles.py](tools/project_builder/nova_builder/atlas_tiles.py) 新增 `validate_analog_calibration`、命名 `profiles`、`combos` 及图集切片 `nineSlice`（`validate_nine_slice`）/`flipbook`（`validate_flipbook`、`normalize_atlas_entry`）失败关闭校验，扩展 [test_action_map.py](tools/project_builder/test_action_map.py)。
- **正式就绪度边界**：25 领域维持 **`L3`（25/25，`0 L4/L5`）**，**`product_release_gate = BLOCKED`**，复杂文本保持 **`certified = false`**；物理 OS RSS / 跨端长稳验证、macOS/Xcode 27+、Android NDK 与物理真机复测、物理 iOS 真机、非 Adreno GPU 与正式签名/盲测仍为外部阻塞。详见 [docs/HANDOFF.md](docs/HANDOFF.md) 与 [docs/engineering/TECH_DEBT.md](docs/engineering/TECH_DEBT.md)。

## 2026-12-24 · Wave 9 核心玩法、表现与资源/内存底座能力扩展（`68db489..31e530b`）

- **C06 场景空间查询与批量预制体生成（`d416033`）**：在 [spatial_query.hpp](engine/scene/world/spatial_query.hpp) 与 [world.hpp](engine/scene/world/world.hpp) 落地零分配确定性 2D 空间查询（`QueryEntitiesInRect`、`QueryEntitiesInRadius`、`FindNearestEntity`，按 `EntityUUID` 规范排序）；在 [prefab.hpp](engine/scene/prefab/prefab.hpp) 新增事务性 `SpawnPrefabBatch`（`PrefabBatchSpawnItem`，全量预检与失败原子回滚零泄漏），扩展 [scene_tests.cpp](engine/scene/tests/scene_tests.cpp)。
- **C11 相机 2D 导演控制与像素对齐（`33a745f`）**：在 [camera2d_controller.hpp](engine/camera/2d/camera2d_controller.hpp) 与 [camera2d_system.hpp](engine/camera/2d/camera2d_system.hpp) 新增 `TraumaCurve`（`Quadratic`/`Cubic`）、死区矩形（`SetDeadzoneRect`/`DeadzoneRect`）与前瞻、缩放+震动安全边界钳位（`ClampCameraPositionToBounds`）及视觉专用 `pixelsPerUnit` 像素对齐（`SnapPositionToPixelGrid`/`SetPixelSnap`），扩展 [test_camera2d.cpp](engine/camera/2d/tests/test_camera2d.cpp)。
- **表现层补间贝塞尔缓动与组合序列/并行组（`1b608f3`）**：在 [tween_easing.hpp](engine/presentation/tween/tween_easing.hpp)、[tween_types.hpp](engine/presentation/tween/tween_types.hpp)、[tween_engine.hpp](engine/presentation/tween/tween_engine.hpp) 与 [tween_sequence.hpp](engine/presentation/tween/tween_sequence.hpp) 新增 `CubicBezierEaseParams`/`EvaluateCubicBezierEase`、有界/无限/往返 `RepeatConfig`、`SetPlaybackRate`/`Reverse`/`Seek` 及零热循环分配 `TweenSequencePlan`/`TweenGroup`（`SubmitSequence`/`SubmitGroup`），新增 [test_tween_sequences.cpp](engine/presentation/tween/tests/test_tween_sequences.cpp)。
- **C14 输入事务改键、配置档、摇杆整形、土狼缓冲与连招匹配（`ad15939`）**：在 [action_map.hpp](engine/input/action_map.hpp) 与 [input_router.hpp](engine/input/input_router.hpp) 新增事务性改键（`BeginRebind`/`StageRebind`/`CommitRebind`/`RollbackRebind`、`RebindConflictPolicy`）、命名配置档（`RegisterProfile`/`SwitchProfile`）、径向/逐轴摇杆整形（`AnalogStickConfig`/`ShapeAnalogStick2D`）、零分配 `ActionInputBuffer`（`ConsumeWithCoyoteWindow`）与 `InputSequenceMatcher`（`ComboKind::Chord`/`Sequence`），扩展 [test_input.cpp](engine/input/tests/test_input.cpp)。
- **C10 Painter2D 程序化图形与九宫格网格（`22aeb9c`）**：在 [painter_2d.hpp](engine/rendering/renderer_2d/geometry/painter_2d.hpp) 与 [dynamic_mesh.hpp](engine/rendering/renderer_2d/geometry/dynamic_mesh.hpp) 新增抗锯齿圆角矩形（`FillRoundedRectAA`/`StrokeRoundedRectAA`）、径向冷却/环形扇区（`FillAnnularSector`/`FillRadialCooldown`）、二次/三次贝塞尔描边（`StrokeQuadraticBezier`/`StrokeCubicBezier`）、虚线折线（`DashPattern2D`/`StrokeDashedPolyline`）与 16 顶点 / 54 索引九宫格构建器（`BuildNineSliceMesh`/`DrawNineSlice`），新增 [test_painter2d_shapes.cpp](engine/rendering/renderer_2d/geometry/tests/test_painter2d_shapes.cpp)。
- **C12 资产驻留分级、事务热重载与分类驻留账本（`44e2f9d`）**：在 [asset_manager.hpp](engine/asset/asset_manager.hpp) 新增 `AssetResidencyTier`（`Evictable`/`HighPriority`/`Pinned`）、事务性热重载（`BeginAssetReload`/`CommitAssetReload`/`RollbackAssetReload`）与零分配 `QueryResidencyBreakdown`（`ResidencyBreakdown`/`CategoryResidencyStats`），保持 0 B 瞬时超调，扩展 [test_asset.cpp](engine/asset/tests/test_asset.cpp)。
- **C02 内存尺寸直方图、分域驻留报告与宿主收缩协调器（`50c8cf0`）**：在 [memory_residency.hpp](engine/foundation/accounting/memory_residency.hpp)、[host_memory_trim.hpp](engine/foundation/accounting/host_memory_trim.hpp) 与 [tracked_memory_session.hpp](engine/foundation/accounting/tracked_memory_session.hpp) 新增零分配 `AllocationSizeHistogram`、`MemoryDomainResidencyReport`、`HostMemoryTrimCoordinator`（跳过固定/在途池并诚实上报 `RefusedHostReturn` 重试）及 `RefusedFreeRetryCount()`，扩展 [test_accounting.cpp](engine/foundation/tests/test_accounting.cpp)。
- **正式就绪度边界**：25 领域维持 **`L3`（25/25，`0 L4/L5`）**，**`product_release_gate = BLOCKED`**，复杂文本保持 **`certified = false`**；物理 OS RSS / 跨端长稳验证、macOS/Xcode 27+、Android NDK 与物理真机复测、物理 iOS 真机、非 Adreno GPU 与正式签名/盲测仍为外部阻塞。详见 [docs/HANDOFF.md](docs/HANDOFF.md) 与 [docs/engineering/TECH_DEBT.md](docs/engineering/TECH_DEBT.md)。

## 2026-12-24 · Wave 8 全栈外部游戏 E2E 流水线与统一零 STL C++20 集成测试（`a565b48..68db489`）

- **Waves 1–7 外部游戏全链路 E2E 回归（C13 / C25，`789a0be`）**：在 [scaffold.py](tools/project_builder/nova_builder/scaffold.py) 补齐 `starter-2d` `en.csv` / `zh-CN.csv` 占位符与 ICU 复数对等条目（`hud.toast.locale_switched`、`hud.toast.burst_summary`），并在 [test_e2e_scaffold_game.py](tools/project_builder/test_e2e_scaffold_game.py) 新增仓外 Waves 1–7 完整外部游戏流水线回归（`project_builder` 套件 **258/258** 通过，遵守 [ADR-0022](docs/adr/0022-showcase-regression.md)）。
- **统一零 STL C++20 全栈集成测试 `nova_wave_integration_tests`（C03 / C13 / C15 / C18 / C19 / C22 / C23 / C24，`68db489`）**：在 [engine/runtime_2d/CMakeLists.txt](engine/runtime_2d/CMakeLists.txt) 与 [test_wave_integration.cpp](engine/runtime_2d/tests/test_wave_integration.cpp) 新增零 STL（遵守 [ADR-0012](docs/adr/0012-stl-boundary.md)）统一集成测试，**278/278** 项检查在单一活跃 `Runtime2DApp` 会话内联合覆盖 Waves 1–7（多线程工作池、主题事务与回滚、`"__nova_ui"` 全套组件含安全富文本/聊天防注入、C13 复杂文本 `certified = false` 与 `UiSystem` 字素簇编辑、多节点 VFX Flipbook/拉伸/染色覆盖、C19 Schema 演进迁移、C23/C24 遥测与 `InspectSceneJson()` 及 `Restart()`/`Shutdown()` **0 泄漏**）。
- **正式就绪度边界**：25 领域维持 **`L3`（25/25，`0 L4/L5`）**，**`product_release_gate = BLOCKED`**，复杂文本保持 **`certified = false`**；macOS/Xcode 27+、Android NDK 与物理真机复测、物理 iOS 真机、非 Adreno GPU 与正式签名/盲测仍为外部阻塞。详见 [docs/HANDOFF.md](docs/HANDOFF.md) 与 [docs/engineering/TECH_DEBT.md](docs/engineering/TECH_DEBT.md)。

## 2026-12-24 · Wave 7 CLI i18n 子命令、Web 安全富文本/聊天桥与 QA `localeAudit` 预检门禁（`262aeae..a565b48`）

- **`nova_build.py i18n` 本地化 CLI 子命令（C13 / C25，`18ad52f`）**：在 [nova_build.py](tools/project_builder/nova_build.py) 新增 `i18n audit`、`i18n pseudo`、`i18n export-pack`、`i18n import-pack` 四项子命令，收口 [locale_graph.py](tools/project_builder/nova_builder/locale_graph.py) 覆盖率/占位符审计、伪本地化生成与 SHA-256 冲突保护的 Translator Pack 工作流，扩展 [test_locale_graph.py](tools/project_builder/test_locale_graph.py)。
- **Web 宿主安全富文本与虚拟化聊天日志桥（C15 / C22，`77691a8`）**：在 [runtime2d_main.cpp.tmpl](templates/web/runtime2d_main.cpp.tmpl) 与 [runtime2d_host.js.tmpl](templates/web/runtime2d_host.js.tmpl) 暴露 `nova_r2d_ui_rich_text_set` / `setRichText`、`nova_r2d_chat_create` / `createChatLog`、`nova_r2d_chat_push` / `pushChatMessage` 与 `nova_r2d_chat_stats_json` / `chatStats`，保持零 STL 与安全 RML 转义防注入，扩展 [check.cjs](tests/web_host/check.cjs) 与 [ime.cjs](tests/web_host/ime.cjs)。
- **QA CLI `localeAudit` 占位符对等门禁（C13 / QA，`a565b48`）**：在 [qa_core/pipeline.py](tools/qa_cli/qa_core/pipeline.py) `run_project_preflight()` 接入结构化 `localeAudit` 摘要，对 `{placeholder}` 失配或语法损坏确定性阻断预检并输出缺键告警（[test_qa_cli.py](tools/qa_cli/test_qa_cli.py)）。
- **正式就绪度边界**：25 领域维持 **`L3`（25/25，`0 L4/L5`）**，**`product_release_gate = BLOCKED`**，复杂文本保持 **`certified = false`**；Android NDK/真机复测、macOS/Xcode 27+、物理 iOS 真机、非 Adreno GPU 与正式签名/盲测仍为外部阻塞。详见 [docs/HANDOFF.md](docs/HANDOFF.md)。

## 2026-12-24 · Wave 6 iOS/Metal 清单对等、本地化审计/伪本地化/翻译包与增量监视（`230b557..262aeae`）

- **iOS / Metal 宿主清单对等与静态插件合规（C03 / C15 / C21 / N03，`c26ac8c`，`HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED`）**：在 [ios_host_manifest.hpp](shells/ios/ios_host_manifest.hpp) 与 [metal_player_contract.hpp](engine/rendering/rhi/backends/metal/metal_player_contract.hpp) 落地零 STL、零 ObjC++ 清单解析与预检（`runtime.workerThreads`、`ui.defaultTheme` / `ui/themes.json`、严格静态插件合规并在发现动态插件路径/链接时失败关闭返回 `UnsupportedPlatform` / `HostManifestDynamicPluginUnsupported`），新增宿主机契约测试 [ios_host_manifest_test.cpp](shells/ios/tests/ios_host_manifest_test.cpp) 与 [test_metal_compute_and_enhancements.cpp](engine/rendering/rhi/backends/metal/tests/test_metal_compute_and_enhancements.cpp)（仅通过 Windows 宿主机契约校验，macOS / Xcode 27+ 编译、归档与物理 iOS 真机仍为外部阻塞）。
- **本地化作者审计、伪本地化生成器、Translator Pack 与 QA CLI `localeAudit` 预检门禁（C13 / C25 / QA，`3920ca0` 及 Wave 7）**：在 [locale_graph.py](tools/project_builder/nova_builder/locale_graph.py) 与 [pipeline.py](tools/project_builder/nova_builder/pipeline.py) 落地 `audit_locale_tables`、`parse_message_placeholders`、`.rml`/`.das` 键引用扫描、确定性伪本地化生成（`generate_pseudo_locale_text` / `generate_pseudo_locale_csv`）与带 SHA-256 冲突检测的 Translator Pack 导出/回导（`export_translator_pack_json` / `import_translator_pack_json`），覆盖 [test_locale_graph.py](tools/project_builder/test_locale_graph.py)；Wave 7 在 [qa_core/pipeline.py](tools/qa_cli/qa_core/pipeline.py) `run_project_preflight()` 直接输出结构化 `localeAudit`（逐语种覆盖率、占位符硬错与缺键告警），在 `{placeholder}` 失配或语法损坏时确定性阻断预检与发布（[test_qa_cli.py](tools/qa_cli/test_qa_cli.py)）。
- **增量 `dev` 监视器 `ui/themes.json` 与定向 `vfx/*.effect.json` 预检诊断（C25，`262aeae`）**：在 [dev_watch.py](tools/project_builder/nova_builder/dev_watch.py) 落地 `ui/themes.json` 校验、受影响 `vfx/*.effect.json` 定向预检与每轮 `elapsedMs` / `changedDomains` / `vfxPreflight` 结构化输出（[test_dx_workflow.py](tools/project_builder/test_dx_workflow.py)）。
- **正式就绪度边界**：25 领域维持 **`L3`（25/25，`0 L4/L5`）**，**`product_release_gate = BLOCKED`**，复杂文本保持 **`certified = false`**；Android NDK/真机复测、macOS/Xcode 27+、物理 iOS 真机、非 Adreno GPU 与正式签名/盲测仍为外部阻塞。详见 [docs/HANDOFF.md](docs/HANDOFF.md)。

## 2026-12-24 · Wave 5 Runtime2D 富文本/聊天桥、Android 清单对等、VFX 三路径统一与 E2E/Watch 增强（`d65c9df..230b557`）

- **Runtime2D 安全富文本、虚拟化聊天日志与 `"__nova_ui"` 脚本命令桥（C15 / C16 / C22）**：在 [runtime_app_ui_assets.cpp](engine/runtime_2d/runtime_app_ui_assets.cpp) 与 [runtime_ui_transaction.cpp](engine/runtime_2d/runtime_ui_transaction.cpp) 落地安全富文本门面（`SetRuntimeUiRichText`）、托管虚拟化聊天日志槽位（`CreateRuntimeUiChatLog` / `PushRuntimeUiChatMessage` / `SetRuntimeUiChatChannelFilter` / `ScrollRuntimeUiChatLog` / `PinRuntimeUiChatLogBottom` / `PushRuntimeUiChatHistory` / `RecallRuntimeUiChatHistoryPrev`/`Next` / `QueryRuntimeUiChatLogStats`/`Range`/`Message`）及 `"__nova_ui"` 脚本命令（`richtext.set`、`chat.create`/`push`/`filter`/`scroll`/`history_push`/`clear`/`destroy`，失败原子回滚）（`db0171e`，[test_runtime_ui_components.cpp](engine/runtime_2d/tests/test_runtime_ui_components.cpp)）。
- **Android Native 宿主清单对等与 `.so` 插件加载契约（C03 / C15 / C21 / N01）**：在 [startup_diagnostics.hpp](shells/android/game/startup_diagnostics.hpp) / [startup_diagnostics.cpp](shells/android/game/startup_diagnostics.cpp)、[game_bridge.cpp](shells/android/game/game_bridge.cpp) 与 [game_device.hpp](shells/android/game/game_device.hpp) / [game_device.cpp](shells/android/game/game_device.cpp) 新增零 STL 清单解析与启动诊断（`runtime.workerThreads`、`ui.defaultTheme` / `themesJson`、相对路径 `.so` 插件 SHA-256 预检与 `nova_extension_loader.h` 对接），新增主机回归 [test_android_host_manifest.cpp](tests/android/test_android_host_manifest.cpp) 与 [test_android_host_manifest.py](tests/android/test_android_host_manifest.py)（`4ea8649`；仅覆盖 Windows 宿主机测试，Android NDK 实编与物理 Android 真机实测仍为外部阻塞）。
- **VFX Flipbook、速度拉伸与动态覆盖 CPU / Analytic / Compute 三路径对等（C18 / C22）**：在 [vfx_canvas_output.hpp](engine/runtime_2d/vfx_canvas_output.hpp) / [vfx_canvas_output.cpp](engine/runtime_2d/vfx_canvas_output.cpp) 与 [live_vfx_multi_node.hpp](engine/runtime_2d/presentation/vfx/live_vfx_multi_node.hpp) 统一 Flipbook UV 求值、速度拉伸公告板参数映射与事务性统一覆盖/统一缓冲快照（`VfxFlipbookParams`、`EvaluateVfxFlipbook`、`LiveVfxUnifiedOverrideConfig`、`LiveVfxNodeUniformSnapshot`、`ApplyUnifiedOverrides`，坏输入全量回滚）（`ff9006f`，[test_runtime_vfx_bridge.cpp](tests/presentation/runtime_vfx/test_runtime_vfx_bridge.cpp)）。
- **E2E `plugin-init` + `vfx-init` 旅程与增量 `dev` 监视器增强（C25）**：扩展 [test_e2e_scaffold_game.py](tools/project_builder/test_e2e_scaffold_game.py) 覆盖仓外 `plugin-init` 与 `vfx-init` 全链路验证（`230b557`）；并在 [dev_watch.py](tools/project_builder/nova_builder/dev_watch.py) 增强 `ui/themes.json` 校验、受影响 `vfx/*.effect.json` 定向 `vfx-preflight` 与每轮 `elapsedMs` / `changedDomains` / `vfxPreflight` 结构化输出（[test_dx_workflow.py](tools/project_builder/test_dx_workflow.py)）。
- **正式就绪度边界**：25 领域维持 **`L3`（25/25，`0 L4/L5`）**，**`product_release_gate = BLOCKED`**，复杂文本保持 **`certified = false`**；Android NDK/真机复测、macOS/Xcode 27+、物理 iOS 真机、非 Adreno GPU 与正式签名/盲测仍为外部阻塞。详见 [docs/HANDOFF.md](docs/HANDOFF.md)。

## 2026-12-24 · Wave 4 运行时遥测接线、Compute 动态覆盖、安全富文本/聊天、Windows 清单插件与 DX 脚手架（`9ccd9ea..d65c9df`）

- **Runtime2D 实时遥测接入 C23/C24 与 `ComputeParticleRuntime` 动态覆盖（C18 / C22 / C23 / C24）**：在 [runtime_app.hpp](engine/runtime_2d/runtime_app.hpp) / [runtime_app.cpp](engine/runtime_2d/runtime_app.cpp) / [runtime_app_render.cpp](engine/runtime_2d/runtime_app_render.cpp) 接入实时 `JobPoolTelemetry`、`UiSubsystemTelemetry`、`VfxSubsystemTelemetry`、`ScriptHotReloadTelemetry` 采集并转发至 C23 `TelemetryCollector` 与 C24 AI Probe（`37bf4e5`，Shipping 档严格零符号，[test_runtime_telemetry.cpp](engine/runtime_2d/tests/test_runtime_telemetry.cpp)）；在 [compute_runtime.hpp](engine/vfx/compute/compute_runtime.hpp) / [compute_runtime.cpp](engine/vfx/compute/compute_runtime.cpp) 落地 128 B/96 B 统一缓冲快照、事务性每实例动态覆盖/速度拉伸/Flipbook 配置及有界两级死亡级联调度边界（`8838fc6`，[test_vfx_compute_overrides.cpp](tests/presentation/runtime_vfx/test_vfx_compute_overrides.cpp)）。
- **零 STL 安全富文本/虚拟化聊天与 Windows DX12 主题/原生 DLL 插件接线（C15 / C16 / C21 / N02）**：在 [ui_dom.hpp](engine/ui/ui_dom.hpp)、[rmlui_data_model.cpp](engine/ui/rmlui_data_model.cpp) 与 [ui_window_stack.hpp](engine/ui/window_stack/ui_window_stack.hpp) / `ui_window_stack.cpp` 新增零 STL 安全富文本净化器（`ParseSafeRichText` / `RenderRichTextToSafeRml`）、虚拟化聊天日志与带草稿保留的输入历史环（`UiChatLogController`）（`94cc66d`，`WSTACK-21`，[c15_components_suites.hpp](tests/ui_window_stack/c15_components_suites.hpp)）；在 [windows_manifest_wiring.hpp](shells/windows_dx12/windows_manifest_wiring.hpp) / [windows_manifest_wiring.cpp](shells/windows_dx12/windows_manifest_wiring.cpp) 与 [windows_plugin_wiring.hpp](shells/windows_dx12/windows_plugin_wiring.hpp) 落地 Windows DX12 冷启动 UI 主题自动挂载与原生 `.dll` 插件清单预检/加载/LIFO 逆序卸载（`c81aa8a`，[test_win32_plugin.c](shells/windows_dx12/tests/test_win32_plugin.c)、[test_windows_manifest_wiring_wave4.cpp](shells/windows_dx12/tests/test_windows_manifest_wiring_wave4.cpp)）。
- **`plugin-init` / `vfx-init` CLI 与 Wave 5 E2E 旅程扩展（C25）**：在 [nova_build.py](tools/project_builder/nova_build.py) 与 [plugin_scaffold.py](tools/project_builder/nova_builder/plugin_scaffold.py) 新增仓外纯 C99 原生插件脚手架 `plugin-init` 与 4 项 Schema-2 VFX 预设生成 `vfx-init`（遵守 ADR-0022 仓内拒载）（`038dac3`，[test_dx_workflow.py](tools/project_builder/test_dx_workflow.py)），并在 [test_e2e_scaffold_game.py](tools/project_builder/test_e2e_scaffold_game.py) 扩展全链路 `vfx-init` → `vfx-preflight` → `check` → `export --target web` 与 `plugin-init` E2E 回归。
- **正式就绪度边界**：25 领域维持 **`L3`（25/25，`0 L4/L5`）**，**`product_release_gate = BLOCKED`**，复杂文本保持 **`certified = false`**；Android NDK/真机复测、macOS/Xcode 27+、物理 iOS 真机、非 Adreno GPU 与正式签名/盲测仍为外部阻塞。详见 [docs/HANDOFF.md](docs/HANDOFF.md)。

## 2026-12-24 · Wave 3 跨子系统运行时闭环、动态插件加载与工具链加固（`2cb0713..9ccd9ea`）

- **Web 文本选区/IME 防护、UI 主题桥与 Runtime2D 脚本 UI 闭环（C13 / C15 / C22）**：在 [runtime2d_host.js.tmpl](templates/web/runtime2d_host.js.tmpl) 与 [runtime2d_main.cpp.tmpl](templates/web/runtime2d_main.cpp.tmpl) 接入字素簇安全选区/编辑导出（`nova_r2d_text_select_all` / `move_caret` / `delete` / `delete_selection` / `replace_selection` / `selection_json`）、IME `compositionend` 双提交防护及运行时主题桥（`nova_r2d_switch_ui_theme` / `nova_r2d_active_ui_theme`）（`fdb9a34`，[check.cjs](tests/web_host/check.cjs)、[ime.cjs](tests/web_host/ime.cjs)）；在 [runtime_ui_transaction.cpp](engine/runtime_2d/runtime_ui_transaction.cpp)、[runtime_script_world.cpp](engine/runtime_2d/runtime_script_world.cpp) 与 [script_world_api.hpp](engine/runtime_2d/script_world_api.hpp) 接入脚本驱动 `confirm.*` / `vlist.*` 事务命令与非虚只读状态反馈（`ScriptUiStateFeedback` / `QueryUiStateFeedback` / `QueryUiVirtualListRange`）（`21d8faa`，[test_runtime_ui_components.cpp](engine/runtime_2d/tests/test_runtime_ui_components.cpp)）。
- **VFX Compute 着色器对等、Schema-2 预设与 NEF1 检查器（C18）**：在 [compute_kernels.hpp](engine/vfx/compute/compute_kernels.hpp) / `compute_kernels.cpp` 与 [particle_compute_kernels.slang](engine/vfx/compute/shaders/particle_compute_kernels.slang) / [particle_compute_draw.slang](engine/vfx/compute/shaders/particle_compute_draw.slang) 落地 128 B/96 B 统一缓冲、每实例动态覆盖、速度拉伸公告板、Flipbook UV 与有界两级死亡级联调度（`3ea3bbe`，[test_vfx_compute_plan.cpp](engine/vfx/tests/test_vfx_compute_plan.cpp)）；在 [nef1_compiler.cpp](engine/vfx/data/nef1_compiler.cpp)、[nef1_cook_cli.cpp](engine/vfx/data/nef1_cook_cli.cpp) 与 [vfx_data_loader.cpp](engine/vfx/data/vfx_data_loader.cpp) 新增 `init-preset`（4 项 Schema-2 预设）、`inspect` CLI 及 `flipbook`/`stretch` 校验（`400ea0d`，[test_vfx_data_loader.cpp](engine/vfx/tests/test_vfx_data_loader.cpp)）。
- **跨平台 C99 动态插件加载器、C23/C24 遥测快照与 E2E/QA 预检（C21 / C23 / C24 / C25）**：新增纯 C99 零 STL 动态插件加载器 [nova_extension_loader.h](engine/extension/nova_extension_loader.h) / [nova_extension_loader.c](engine/extension/nova_extension_loader.c)（Win32 `LoadLibraryW`、POSIX `dlopen`、WASM/iOS 失败关闭）及真实 Windows DLL 热升级回归（`551cd75`，[test_dynamic_plugin_loader.cpp](engine/extension/tests/test_dynamic_plugin_loader.cpp)）；新增 C23 `TelemetryCollector` 四子系统 POD 快照（保持 `engine/diagnostics/` 7 公共头不变、Shipping 严格剔除）并经 C24 `InspectSceneJson` 暴露（`3130eaf`，[telemetry.hpp](engine/diagnostics/telemetry.hpp)、[ai_probe.hpp](engine/ai_probe/ai_probe.hpp)、[tests/ai_probe/verify.py](tests/ai_probe/verify.py)）；丰富 `starter-2d` 脚手架并新增完整 E2E 开发者旅程测试（`fb3dd7b`，[scaffold.py](tools/project_builder/nova_builder/scaffold.py)、[test_e2e_scaffold_game.py](tools/project_builder/test_e2e_scaffold_game.py)），同步在 [nova_qa.py](tools/qa_cli/nova_qa.py) 合入 `preflight` / `--preflight` 预检门禁（`9ccd9ea`，[test_qa_cli.py](tools/qa_cli/test_qa_cli.py)）。
- **正式就绪度边界**：25 领域维持 **`L3`（25/25，`0 L4/L5`）**，**`product_release_gate = BLOCKED`**，复杂文本保持 **`certified = false`**；Android NDK/真机复测、macOS/Xcode 27+、物理 iOS 真机、非 Adreno GPU 与正式签名/盲测仍为外部阻塞。详见 [docs/HANDOFF.md](docs/HANDOFF.md)。

## 2026-12-24 · Wave 2 运行时接线、DX 统一（`affad42..2cb0713`）与 QA 预检接入

- **UI 与跨端文本接线（C13 / C15）**：将 DirectWrite 段落/光标/命中/选区查询与 RGBA8 彩色 Emoji 图集页接入 RmlUi / UiSystem 桥（`e4a8e35`，[rmlui_bridge.cpp](engine/ui/rmlui_bridge.cpp)、[rmlui_font_bridge.cpp](engine/ui/rmlui_font_bridge.cpp)、[ui_host.cpp](tests/font_runs/ui_host.cpp)）；新增 Android `StaticLayout` 字素簇/BiDi/光标 JNI 桥接与主机 Mock JNI 测试（`2d318e9`，[GameActivity.java.tmpl](templates/android/GameActivity.java.tmpl)、[android_font.hpp](shells/android/game/android_font.hpp)、[test_android_text_bridge.py](tests/android/test_android_text_bridge.py)，NDK 实编与物理 Android 真机待验）；在 Runtime2D 接通主题事务、虚拟列表、Toast/Tab/模态确认弹窗生命周期（`07dcd47`，[runtime_app_ui_assets.cpp](engine/runtime_2d/runtime_app_ui_assets.cpp)、[runtime_ui_transaction.cpp](engine/runtime_2d/runtime_ui_transaction.cpp)、[test_runtime_ui_components.cpp](engine/runtime_2d/tests/test_runtime_ui_components.cpp)）。
- **VFX、作业池宿主接线与 daScript C19 演进（C03 / C18 / C19 / C20）**：在 [vfx_system.cpp](engine/vfx/vfx_system.cpp)、[vfx_cpu_runtime.cpp](engine/vfx/vfx_cpu_runtime.cpp) 与 [runtime_vfx_transaction.cpp](engine/runtime_2d/runtime_vfx_transaction.cpp) 接通每实例动态覆盖、执行遥测与 Runtime2D NEF1 计划事务（`febca69`，[test_runtime_vfx_bridge.cpp](tests/presentation/runtime_vfx/test_runtime_vfx_bridge.cpp)）；将清单 `runtime.workerThreads` 接通至 Windows/Native 与 Web 宿主启动路径并记录诊断（`4fe6c12`，[windows_worker_config.hpp](shells/windows_dx12/windows_worker_config.hpp)、[native_package.cpp.tmpl](templates/native/native_package.cpp.tmpl)、[runtime2d_main.cpp.tmpl](templates/web/runtime2d_main.cpp.tmpl)、[manifest_worker_wiring.cpp](tests/job_stress/manifest_worker_wiring.cpp)）；将 C19 反射 Schema 演进与别名迁移接入 daScript 热重载与脚本桥（`69ce1b9`，[dascript_reload.hpp](engine/modules/dascript/reload/dascript_reload.hpp)、[script_bridge_das.cpp](engine/runtime_2d/script_bridge_das.cpp)、[test_dascript_ergonomics.cpp](tests/reload_dascript/test_dascript_ergonomics.cpp)）。
- **统一 DX CLI 与 QA 预检门禁（C25 / QA）**：[nova_build.py](tools/project_builder/nova_build.py) 统一收口 `sdk`（`pack`/`verify`/`upgrade-check`）、`dev` 轮询监听（[dev_watch.py](tools/project_builder/nova_builder/dev_watch.py)）与 `vfx-preflight`（`e64e338`，[test_dx_workflow.py](tools/project_builder/test_dx_workflow.py)）；[nova_qa.py](tools/qa_cli/nova_qa.py) 与 [pipeline.py](tools/qa_cli/qa_core/pipeline.py) 接入可选 `preflight` / `--preflight` 阶段，在运行期 QA 前调用 `nova_build check` + `vfx-preflight` 输出结构化预检报告（[test_qa_cli.py](tools/qa_cli/test_qa_cli.py)）。
- **正式就绪度边界**：25 领域维持 **`L3`（25/25，`0 L4/L5`）**，**`product_release_gate = BLOCKED`**，复杂文本保持 **`certified = false`**；Android NDK/真机复测、macOS/Xcode 27+、物理 iOS 真机、非 Adreno GPU 与正式签名/盲测仍为外部阻塞。详见 [docs/HANDOFF.md](docs/HANDOFF.md)。

## 2026-12-24 · 基线推送（`67e1e34`）与 Wave 1 十五项核心能力合入（`67e1e34..affad42`）

- **基线同步（`67e1e34`）**：合入主干基线与 [iOS N04 复核记录](reports/ios-N04-d7763f4.md) 及 Metal shader/prewarm 修正。
- **文本、字体与 UI 能力扩展（C13 / C15）**：新增 [C13 复杂文本布局契约与 Unicode 辅助](engine/localization/complex_text.hpp)（`certified = false`）；升级 [DirectWrite 正式复杂排版与 RGBA8 彩色 Emoji 字形图集桥](engine/ui/glyph_atlas.hpp)（[win32_glyph.hpp](engine/ui/internal/win32_glyph.hpp)、[dwrite_bridge_tests.cpp](tests/font_runs/dwrite_bridge_tests.cpp)）；新增 [C15 字素簇编辑、段落布局查询与 Web Canvas 回退](engine/ui/ui_system.hpp)；新增事务性主题令牌、`UiVirtualizedListController`、Toast 队列、标签页与模态确认守卫（[ui_dom.hpp](engine/ui/ui_dom.hpp)、[ui_window_stack.hpp](engine/ui/window_stack/ui_window_stack.hpp)、[c15_components_suites.hpp](tests/ui_window_stack/c15_components_suites.hpp)）。
- **特效系统工业化扩展（C18）**：新增多组混合 GPU Compute 计划、跨后端对照矩阵与陈旧槽复用防护（[compute_plan.hpp](engine/vfx/compute/compute_plan.hpp)、[compute_backend_matrix.hpp](engine/vfx/compute/compute_backend_matrix.hpp)、[compute_drain.hpp](engine/vfx/compute/compute_drain.hpp)）；扩展解析 GPU 多发射器批处理切片、拉伸/序列帧对齐及严格状态模块拒载（[analytic_runtime.hpp](engine/vfx/analytic/analytic_runtime.hpp)）；新增 Schema-2 诊断、NEF1 烘焙加固与 `preflight` 预算预检（[nef1_compiler.hpp](engine/vfx/data/nef1_compiler.hpp)、[vfx_data_loader.hpp](engine/vfx/data/vfx_data_loader.hpp)）；新增 Runtime2D 多节点播放、事务性参数覆盖、挂点空间与遥测（[live_vfx_multi_node.hpp](engine/runtime_2d/presentation/vfx/live_vfx_multi_node.hpp)）。
- **作业调度、反射、扩展与脚本工具链（C03 / C19 / C20 / C21 / C22）**：新增 [JobSystem](engine/kernel/jobs/jobs.hpp) 显式 `WorkerPolicy`、`Reconfigure`、`TotalMetrics` 与 Runtime2D 两阶段并行变换/可见性消费及原生 MT 一致性测试（[runtime2d_mt_parity.cpp](tests/job_stress/runtime2d_mt_parity.cpp)）；新增 [C19 跨版本 Schema 演进、差异比对、迁移与 JSON 往返](engine/reflection/registry/schema_evolution.hpp)；新增 [C21 插件 ABI 区间协商、依赖排序与事务性热升级](engine/extension/nova_extension_reload.h)；新增 [daScript 结构化诊断、保状态热重载加固与 Shipping 排除开发自省钩子](engine/modules/dascript/dascript_diagnostics.hpp)。
- **开发者工作流、SDK 打包与 iOS/Metal 主机契约（C25 / N03）**：在 [nova_build.py](tools/project_builder/nova_build.py) 新增 `init` / `doctor` / `check` 及运行时/UI 配置 Schema 校验；新增 [sdk_pack.py](tools/project_builder/nova_builder/sdk_pack.py)（`pack` / `verify` / `upgrade-check`）与 [release_checklist.hpp](engine/packaging/release_checklist.hpp) SDK 兼容策略；新增 [iOS CoreText 复杂排版](shells/ios/core_text_layout.hpp)与 [Metal Compute/Player 主机对等契约](engine/rendering/rhi/backends/metal/metal_player_contract.hpp)。
- **正式就绪度边界**：25 领域维持 **`L3`（25/25，`0 L4`）**，**`product_release_gate = BLOCKED`**，复杂文本保持 **`certified = false`**；macOS/Xcode 27+、物理 iOS 真机、ARM Mali/Immortalis 非 Adreno 真机及正式生产签名/盲测仍为外部阻塞。详见 [docs/HANDOFF.md](docs/HANDOFF.md)。

## 2026-12-21 · 图集、角色换版和文字编辑

- 使用图集子区域及各自的采样规则。Spine 绑定拒绝缺失和歧义挂点，角色换版后保留各实例原有的比例与页表。iOS 归档复核官方扩展来源和开关。
- 修复 Web 软键盘只发编辑事件时退格和删除无效、实体键盘与浏览器重复交付的风险。多行控件接收换行时保留单行提交与组合输入语义。[重新编译和导出说明](docs/rfc/0019-runtime-transactions.md#web-输入框删除与换行)

## 2026-12-21 · 工程脚本检查和运行时恢复

- 新增 [check-script](docs/packaging.md)，让开发者直接检查项目入口脚本并查看编译位置。脚本异常回滚保留原诊断。正式回归核对实际脚本桥和 UI 配置。
- Nano 支持工程允许的 64 个动作。生成头与宿主必须一并更新。修复 RML 首次绑定的类型冲突、过长名称截断、异步读取预留不回收和无效布局重试提示。详见[变更影响](docs/rfc/0019-runtime-transactions.md)。

## 2026-12-21 · 重建、恢复与交付核对

- 场景重建和会话号复用时拒绝旧检查点、旧加载结果和旧 GPU 读回。防止向已转交的纹理写入。
- 多语言切换遇到仍在绘制的字形页时保留模拟步再重画。Android 与 Windows 增加前台持续等待的恢复条件。
- Web 脚本项目可选异步切关。原世界当步的表现命令照常提交，加载失败可继续游戏。导出与交付复用构建标识计算。
- 校正输入法验收和 WebAssembly 链接图的列识别。Windows 属性动画测试支持逐帧留档。详见[验证方式](docs/engineering/TESTING.md#会话重建纹理转交与表现帧复测)。

## 2026-12-20 · 运行时事务、正式表现与分端验证

- 运行时分离固定步、脚本世界、项目目录、材质、窗口与特效的准备和提交。失败后保留原实体代次、输入候选、场景摘要、帧资源和可重试状态。修复满槽时目录成功但材质缺项、设备恢复丢失纹理变体和隐式示例粒子遮住项目画面等问题。
- 脚本补间写入真实层级变换和颜色。按设备能力连接 CPU 与 GPU 特效、定时拖尾、官方 Spine 角色和 UI 预览。跨批播放的身份与批内引用分开。项目资源、模板字段与多语言表在首次使用前完成准备。
- 增加多触点输入、窗口键盘与输入法恢复，补齐首帧绑定、浏览器热换、动态离屏发布、真实诊断指标、原生打包与工具链一致性核查。运行时开发验证覆盖十一个独立的 WASM 子程序，拒绝漏跑、混批和报告不符。
- 修正主帧号抢先发布、窗口首布局漏计和世界网格混入 UI 计数。双视口在同批验证后交换，界面槽失败在抽取阶段报告。重开前完成新字段同步并清除已恢复世界的旧错误。
- 主视口复用精灵提取暂存区。多视口重新检查同号素材变化。离屏附件可在队列满载时移交设备延迟收回，交换链成组检查后再替换。多个运行时共享特效后端时分别持有资源编号。
- 本地化长行采用整行排版与分段图集写入。失败重试按新排版修正命中框。导出失败时恢复原目录、生成文件和日志，复核模板与复制结果后再发布。
- 同步作业在取票前检查当前线程能否等待。宿主在挂起时遇到触点释放容量不足，会保留阻塞和待处理输入。离屏池在创建首张图和切换设备前检查容量。
- 项目动作表接入宿主，校验按键、触屏、滚轮与模态输入组。修复弹窗和切换世界时输入穿透，保留 Android 抬键、Windows 鼠标和 iOS 触摸的归属。禁止等待区间中的启动和重新初始化会在分配前拒绝。
- 修正大量字形量宽时挤占图集、重绘重试丢失状态、离屏首清失败后资源漏收、诊断帧误复用及 Spine 事件名被参数覆盖。特效按原始折线处理积压步数并允许设备重建，增加三套真实资产的长期对照。
- 统一检查原生与 Web 工具的输入、依赖和回执。可选的脚本分组执行保留每个用例和原始时限，默认仍使用串行入口。
- 修正页面已留边时的重复扣减、真实 HUD 未避让和表面失败误清捕获。布局、命中、旧位置松开、失败重试及整场景缩放分别核对。增加 VFX 绑定表分配和末管线失败后同请求重试，拒绝 iOS 日志里的重复、冲突和前缀误匹配。
- 本批基线 `d7763f4`，同版重建。见[迁移要求](docs/rfc/0019-runtime-transactions.md)和[实际验证范围](reports/maturity-audit.md)。保留历史交付结果及原发布阻塞条件。

## 2026-12-19 · `HEAD b0e0fe6` Wave 2 正式运行链、多端实机验证与 46/46 终审收口

- **代码与修复（`70e1620 -> 7b0d803 -> 892476e -> b0e0fe6`，共 33 个提交）**：合入 N03-M01..M08 Windows 主机契约（`bc605bb`..`c302808`，不代 Mac 实机）、RFC-0017 Android Vulkan 三档选路与换链退役（`2ff4964`/`639b9dd`/`e36217d`）、N02 D3D12 恢复/原生 MSVC ASan/Compute PSO 缓存（`e169b30`/`91ee057`/`a85201f`/`2f5dfd5`，RTX 3060 Ti P18/P19 提速 `21.8×–540.2×`）、Wave 2 正式宿主表现目录/项目材质/离屏模糊与 GPU Compute->Draw 装配（`34dfe7d`..`6d9389c`）、Tier A 按需 LTO 钩子（`83396a1`）、Clang 19 `offsetof` 移植修复（`e5fdef3`）以及 5 项实机/终审修复（`0ed9492` Vulkan `WriteBuffer` 追踪、`607d453` `AndroidFont` 空白字形指标清零、`f1f2635` `tests/android/verify.py` `ANDROID_SERIAL` 过滤、`892476e` `MarkExternalTextureRegionWritten` 阶段/访问前沿同步、`b0e0fe6` `tests/diagnostics/verify.py` 7 头文件断言）。
- **多端同源实机与 46/46 终审**：`batch-892476e` 同源 `Starfall Survivor` 过 `n04_evidence.py --packages-only`（4/4 Ed25519 一致、`Metal` 标 `notSupplied`）；同包 `android-vulkan` APK 在 `4be26c9c`（Adreno 640 / Vulkan 1.1 `classic`，30.52m 长稳 0 错）与 `4875af18`（Xiaomi 15 Pro / Adreno 830 / Android 17 / Vulkan 1.3.284 **`policy=enhanced`**，20/20 冷启 + 与 GLES3 同 RGB + 11.0m 120 FPS 局部长稳因 USB 断开中断）双机实测通过；`4be26c9c` GLES3 30.53m 长稳彻底消除 R32 Java 堆漂移；完成桌面 RTX 3060 Ti V12 真足时 `3×(>=30s+>=120s)` D3D12 & WebGL2、Desktop Chrome 159 `30.50m` 长稳、`4875af18` Chrome 158 `30.50m` 长稳、Windows D3D12 `30.14m` 长稳（含 `19m21s` 连续前景/`~10.3m` 失焦暂停披露）与 Domain 03 原生 `0/1/2/4/8` 真多线程验证；`review-b0e0fe6` 完成 **46/46 PASS** + `--verify-archive` exit `0`（`249` 文件）+ **`14/14` 性能门禁 PASS**（Tier A `356,916 B <= 357,852 B`，`ci/perf_baseline.json` 未改）。
- **诚实发布门禁**：25 领域保持 **`L3 25/25`（`0 L4`）**，**`product_release_gate = BLOCKED`**（exit `2`，18 项发布阻塞），剩余 Mac/Xcode 27/iOS Metal & Safari、Mali/Immortalis、正式签名与人工盲测阻塞详见 [docs/HANDOFF.md](docs/HANDOFF.md) 与 [reports/handoff-mac-device-signing.md](reports/handoff-mac-device-signing.md)。

## 2026-12-17 · RFC-0012 / RFC-0013 接力批次 B-1217-R2：Gate A 14/14 与 Wave 1–3 / G15 全量通过，G16 暂停待续

- **官方单快照 Gate A 100% PASS（`#712`，`ci/perf_baseline.json` 0 改动）**：修复 Chrome WebGL2 连续第 4 帧 3-slot 阻塞、关停 `1 live resource` 泄漏与跨模块 Tier A Shipping 减重（`-105.5 KB` raw / `-32.0 KB` br）；同快照 `0903bd85...`（`1,432` 文件，跑后零漂移）通过 `CTest 30/30`、Python 单测 `222/222`、Chrome `wasm_budget_2d`（Tier A `wasm_br=357,284 B <= 357,852 B` / 首包 `372,710 B <= 385,869 B`、Tier B `874,322 B` / `934,882 B`）、`check02_asset_evict`（`679,495` 项 0 超调/0 泄漏）与 `perf_regression_gate 14/14 PASS`。
- **Wave 1–3 + G15 与合规审计全绿**：`WP-01..WP-13`、`G02..G15`、`E01..E08` 及全 8/8 套件分片（55 套件）均获独立 `VERIFIED PASS`，含 G15 Web 宿主直出默认 WebGL2 FBO 0、去 JS FBO 补丁、Blink `webglcontextlost` 宏任务恢复与零翻转 PBO 纹理方向统一；Pass-4 合规通过 `612` 文件 `0` STL 违规、Gate A 双档 `.map`/24 制品 `0` Shipping 泄漏、28/28 模块 `168/168` 公共头 `-Werror`、`0` 个 `>4,096 B` 生产栈帧及 MSVC 19.44 `/W4 /WX` 零告警。
- **G16 暂停交接与诚实边界**：仓外 `%TEMP%\nova-g16-acceptance-game`（守 ADR-0022，仓内 0 游戏文件）完成 3/3 签名导出（`#726`）并修复 `gameId` 点号校验（`#729`–`#731`），按用户 Option A 暂停于重导出 + C01–C11 Chrome E2E + `final-review` 之前，全部 `B-1217-R2` 写锁已在[派工台账](specs/rendering-work.md)释放，续跑命令与工具链限制（诊断 SJLJ 缓存、Web 移动真机及 N00–N04 缺口）见[当前交接](docs/HANDOFF.md)。历史 45/461 分母、`evidence.md` 与 `product_release_gate = BLOCKED` 保持不变。

## 2026-12-17 · RFC-0012 接续开发 B-1217-R

- 继续修复 Foundation、内核、场景、输入、资产及二维渲染跨模块问题。覆盖失败重试、分段预检、压缩包读取、设备恢复、绑定计数和画序。详情见[接续交接](docs/HANDOFF.md)。
- 修复 Web 复绘放行、语言候选和脚本桥。资产批量注册先检查依赖及路径，失败时撤回本批创建且未被改写的侧车。Baker 缓存版本升为 `nova-baker-2`，已有缓存需重新烘焙。
- Windows 无符号链接创建权限时，发布恢复测试使用真实目录联接检查同一路径别名。隔离构建为构建器单测与目标构建分配独立缓存。产品发布仍为 `BLOCKED`。

## 2026-12-17 确立 Windows Native 采用 Direct3D 12（DX12 / DXIL）图形后端（ADR-0026 Accepted，仅文档）

依据项目负责人决定，正式采纳 [ADR-0026](docs/adr/0026-native-graphics.md)（`Accepted`），将 Windows Native x64 正式图形后端由 Vulkan 切换为 **Direct3D 12（DX12 / DXIL）**：冻结 `windows/D3D12`、`release-2d-windows-static`、`BackendType::D3D12 = 4`、`ShaderPayloadFormat::Dxil = 3`（NVSH v1）、DXGI Flip Model 与 D3D12 Debug Layer/GBV/DRED 校验边界；规划 N02 独占 `engine/rendering/rhi/backends/d3d12/`、`shells/windows_dx12/`、`templates/windows/`、`engine/ui/win32_glyph.cpp`、`tests/rhi_d3d12/` 与 `tests/asan_native/`（Windows 构建不依赖 Vulkan SDK/VMA，`engine/rendering/rhi/backends/vulkan/` 专供 Android Vulkan；Android 保留 GLES3 + Vulkan，iOS 保留 Metal / NVSH v2，Web 保留 WebGL2）。同步完成全仓 ADR、RFC-0014、子系统规格、验收/兼容/就绪表、分包台账与索引文档落地；保留历史 `evidence.md`、45/461 分母与 `product_release_gate = BLOCKED`。

## 2026-12-17 撤销鸿蒙支持（ADR-0027 Superseded）并删除 `ohos` 模板与代码，回归四平台正式交付目标（ADR-0024）

依据项目负责人决定，撤销 [ADR-0027](docs/adr/0027-five-platform-delivery.md)（标记 `Superseded` 并永久保留编号），恢复 [ADR-0024](docs/adr/0024-four-platform-delivery.md) 为现行 `Accepted` 基线：**Windows、Android、iOS、Web（WASM + WebGL2）**四平台为正式游戏交付与开发验证目标，当前不纳入鸿蒙（HarmonyOS NEXT / `ohos`）支持。同步更新全仓 63 份活跃文档，并彻底删除 `templates/ohos/` 及 `tools/project_builder/`、`engine/packaging/`、`tests/export/`、`tests/harden_export/`、`tests/final-review/` 中的 `ohos` 活跃路径（保留枚举值与位掩码占位防 ABI 冲突并显式拒载）；保留并发渲染架构方案与历史 `evidence.md`，`product_release_gate` 维持 `BLOCKED`。

## 2026-12-17 确立 Windows、Android、iOS、鸿蒙、Web 五平台正式交付与开发验证目标（ADR-0027）

依据项目负责人明确指令，新增 [ADR-0027](docs/adr/0027-five-platform-delivery.md)（`Accepted`）取代 [ADR-0024](docs/adr/0024-four-platform-delivery.md)（`Superseded`）并延续取代 [ADR-0021](docs/adr/0021-drop-native-windows.md)：正式将**Windows、Android、iOS、鸿蒙（HarmonyOS NEXT / `ohos`）、Web（WASM + WebGL2）**统一确立为正式游戏交付与开发验证目标（保留 25 个核心领域、移出小游戏与自研动画、保持纯核心仓库定位与架构一致性原则）。同步完成全仓 63 份活跃文档（含 `ADR-0025/0026`、`RFC-0013/0014`、`RENDERING_ACCEPTANCE.md`、`specs/rendering-plan.md` 增补 `N05` 鸿蒙补齐项、`specs/rendering-work.md`、`docs/TASKS.md` 与 `docs/third-party.md`）整改；本次仅调整文档，保留历史 `evidence.md` 与 `product_release_gate = BLOCKED`。

## 2026-12-17 渲染方案可执行性复核

补充 [WP/G/N 人工派工台账](specs/rendering-work.md)、[Shader 包格式](docs/architecture/SHADER_PACKAGE.md)、原生目标档、全帧预检、批次和恢复边界。对齐同版切换、共享文件移交、容量反例和验收命令。仅修订文档，未实施渲染改造或新增设备验证结果。

## 2026-12-17 二维渲染架构整改与分包

[ADR-0025 架构一致性](docs/adr/0025-architecture-consistency.md) 已采纳。[渲染架构](docs/rfc/0013-rendering-architecture.md)、[原生后端](docs/rfc/0014-native-graphics.md)、[分包及 G01 六项契约](specs/rendering-plan.md)、[兼容表](docs/engineering/COMPATIBILITY.md)和[验收矩阵](docs/engineering/RENDERING_ACCEPTANCE.md)已同步定稿。更新项目原则、第三方边界、总纲、RHI、Renderer2D、Runtime2D、平台和导出规格。保留 RFC-0012 父包与 ADR-0024 四平台范围。仅交付文档，未变更运行时、依赖、构建或历史验收。

## 2026-12-17 确立 Windows、Android、iOS、Web 四平台正式交付与开发验证目标（ADR-0024）

依据项目负责人明确指令，新增 [ADR-0024](docs/adr/0024-four-platform-delivery.md)（`Accepted`）取代 [ADR-0021](docs/adr/0021-drop-native-windows.md)（`Superseded`）并修订 [ADR-0020](docs/adr/0020-core-scope.md) 的平台范围：确立 **Windows、Android、iOS、Web（WASM + WebGL2）** 均为正式游戏交付与开发验证目标（保留 25 个核心领域，继续移出小游戏与自研动画，保持纯核心仓库定位）。同步完成全仓活跃架构、产品、子系统、工程验收、规范与 CI 文档整改；本次仅调整文档，保留全部历史 `evidence.md` 实测档案，未更改源码或产品放行结论（`product_release_gate` 仍保持 `BLOCKED`），各原生平台重建与导出缺口单列于 ADR-0024。

## 2026-12-17 明确本地工程验证范围和终审归档要求

按 [ADR-0023](docs/adr/0023-drop-remote-ci-repro.md) 调整[任务索引](docs/TASKS.md)与[本地验证](ci/README.md)。[终审](tests/final-review/verify.py)支持 `--verify-archive <dir>` 独立回读，历史 M0/M1 样本逐项留痕。本批证据完整性、14 项性能门禁、本地发布中断恢复和产品独立审批继续执行。

## 2026-12-16 确定核心实施基线

在原模块文档中确定 25 个领域的结构、算法、所有权、失败边界与迁移顺序。按 [RFC-0008](docs/rfc/0008-production.md) 明确工程决定，在 [SPEC-009](specs/009-industrial/plan.md) 加入四个工作包、25 个分工范围和 30 个实施子项，原状态保留。仅交付文档。

## 2026-12-16 ADR-0021 Wave 1–5 实施收口、核心缺陷修复与全仓门禁全绿

- **ADR-0021 / RFC-0010 全面实施并验证（`Implemented & Verified`）**：完成 Wave 1–5 全部清理与收敛，彻底移出全部 Native Windows 运行与验证目标，确立“纯核心引擎仓库（[ADR-0022](docs/adr/0022-showcase-regression.md)）+ Web（WASM + WebGL2）唯一交付主线 + Android Native 唯一原生开发验证目标”定位：
  - **W1（`#741` 独立复核 PASS）**：删除 `shells/windows_vulkan/`、`engine/ui/win32_glyph.cpp`、`tests/ui/test_win32_glyph.cpp`、`engine/rendering/rhi/backends/vulkan/verify.{cpp,py}`、`engine/runtime_2d/tests/test_runtime_2d_vulkan.cpp` 与全部 Win32 Vulkan Surface / GDI 路径；无 `w64devkit` 下 `engine/runtime_2d/verify.py`（6/6）、`tests/ui/verify.py`（18/18）及 Android NDK `arm64-v8a` `libnova_rhi_vulkan.a`（`[21/21]` 0 告警）全绿。
  - **W2（`#744` 独立复核 PASS）**：根 CMake、Presets、`cmake/check_foundation_links.py`、`ci/` 与 `tests/final-review/verify.py` 退役 Native Windows / MinGW（调用 `--native` / MinGW 均 fail-closed），收敛为纯 Emscripten WASM `30/30` CTest（`unit=19, purity=11`）、14 项核心 WASM 性能基线与 41 注册套件 + 47 批次外分类（`uncategorized=0`、`--gate-mode release` exit `2`）。
  - **W3（`#749` 完成）与 W4（`#733` 独立复核 PASS）**：删除 `tests/asan_native/` 及 10 份核心测试 Native/Win32 Vulkan 入口，将磁盘全部 59 个核心测试目录与 `tools/{asset_baker,qa_cli}/` 收敛至纯 Emscripten WASM + Chrome WebGL2；`tests/sust01_container_san` 在无 MinGW 下通过 Emscripten WASM Release/ASan/UBSan/LSan 7 项 LIVE 负例探针与 `788/788` 零泄漏（`blockers=[]`）。
- **核心引擎缺陷修复汇总（均经独立复核 PASS）**：汇总 `#704` Kernel 固定步 3 项时间边界修复、`#708` Web 宿主 `clearBufferfv`/REC-13 输入隔离/恢复首帧 VFX 3 项修复，以及 `#723` Vulkan `uploadedRows` 分块上传修复与 `CommandEncoder`/`Batcher2D` 稳态每帧堆分配 `8/654 -> 0/0` 归零修复。
- **文档与看板收口**：更新 [ADR-0021](docs/adr/0021-drop-native-windows.md)、[RFC-0010](docs/rfc/0010-drop-native-windows.md)、[retired-0021](specs/retired-0021.md)、[ADR-0022](docs/adr/0022-showcase-regression.md)、[SUST-01](specs/009-industrial/work.md)（`Done`，IA–IE、IG 按现行范围计 `22/31`）、[25 领域交付总表](docs/engineering/PRODUCTION_READINESS.md)（`01 Foundation` 由 `阻塞` 转为 `待验`，保持 `L2 12 / L3 13`、0 个 L4/L5、`product_release_gate=BLOCKED`）、[TESTING.md](docs/engineering/TESTING.md)、[TECH_DEBT.md](docs/engineering/TECH_DEBT.md) 与 [HANDOFF.md](docs/HANDOFF.md)；全仓文档 0 断链，无 `w64devkit` 下仓外 [verify_clean_build.py](ci/verify_clean_build.py) 全项通过。

## 2026-12-16 纯核心引擎方案与任务

在[总体架构及模块规格](docs/architecture.md)中补充纯核心引擎的技术取舍，在[驱动边界](docs/architecture/GAME_BOUNDARY.md)和[恢复契约](docs/architecture/FAILURE_RECOVERY.md)中明确兼容与提交条件。[实施安排](specs/implementation.md)和[原任务表](specs/009-industrial/work.md)分别维护优先顺序与 25 个领域的交付要求。未增加任务、功能或发布承诺。

## 2026-12-16 移除内置项目、示例与相关专项

- Web 只装配项目提供的 Runtime2D 内容。Android 开发壳使用独立程序化星点探针。原开发包的真机成绩不适用于新探针。
- 删除随附游戏、功能示例及关联的性能、图形与交付专项。同步清理 CI 与终审入口，保留其他引擎和工具测试。见[退役范围](docs/adr/0022-showcase-regression.md)。以下为各批次的历史记录。

## 2026-12-16 ADR-0021 文档与迁移计划落地、WIRE-04 / T09 / BUD-01 r2 独立复核

- **ADR-0021 彻底移出 Native Windows 运行与验证目标（仅文档与迁移清单，代码待下一批实施）**：新增 [ADR-0021](docs/adr/0021-drop-native-windows.md)（Accepted）、[RFC-0010](docs/rfc/0010-drop-native-windows.md) 与 [specs/retired-0021.md](specs/retired-0021.md)，并在仓外输出逐文件零冲突清理清单 `C:/AA/.temp/NovaEngine/adr0021_baseline/migration_map.json`；运行目标彻底收敛为唯一正式游戏交付主线 **Web（WASM + WebGL2）** + 唯一原生开发验证目标 **Android Native**（Redmi K20 Pro `4be26c9c`），Windows 宿主机仅作离线编译与工具机；同步更新 [platform.md](docs/platform.md)、[packaging.md](docs/packaging.md)（同时修复残留的旧参数 `release-2d-minigame-*` → `release-2d-web-*`）、[architecture.md](docs/architecture.md)、[EXTENSIONS.md](docs/architecture/EXTENSIONS.md)、[TESTING.md](docs/engineering/TESTING.md)、[PRODUCTION_READINESS.md](docs/engineering/PRODUCTION_READINESS.md) 与 [HANDOFF.md](docs/HANDOFF.md)。
- **关键缺陷修复与独立复核同步**：登记 `WIRE-04` 为 `Done`（Web 首帧黑屏、设备丢失期输入隔离与恢复首帧 VFX 3 项修复独立复核 PASS，33 帧 `canvas==target` 0 差）；同步 `BUD-01` r2（40/40 桌面 Chrome 首帧可见与 0.49 MB Brotli PASS，诚实保留 3 次 `>= 1,500 ms` 尾样本与待测移动真机，维持 `Planned`）、`T09` Kernel 3 项时间边界缺陷修复独立复核 PASS（0 字节差 + `harden_kernel` 8,712 checks + 30/30 CTest）与 `SUST-01` 按 ADR-0021 移出 Win x64 ASan 转向 Emscripten WASM ASan/UBSan + Android NDK 复核；保持 **0 个 L4/L5** 与 `product_release_gate=BLOCKED`。

## 2026-12-16 ADR-0020 Wave A/B 实施收口、Android 真机复核与专项回归矩阵

- **ADR-0020 Wave A/B 实施收口**：彻底移除小游戏、Windows 玩家发行包与自研动画源码/模板/测试（[ADR-0020](docs/adr/0020-core-scope.md)、[RFC-0009](docs/rfc/0009-core-scope.md)）；更新 [CI 与 30/30 CTest 契约](ci/README.md)（Native x64 `30/30` + WASM `30/30`，`unit=19, purity=11`）并通过仓外干净重建；[终审聚合器](tests/final-review/verify.py) 收敛为 **53** 项注册套件（该批次历史数量），全仓 **`uncategorized == 0`**，`--gate-mode release` 保持 fail-closed（exit `2`）；清零全部 30 处 ADR-0020 文档断链（`scripts/check_docs.py` **0 断链**）。
- **Android Native 物理真机与 2D 专项/示例独立复核**：[Android Native 开发壳](tests/android/evidence.md)在物理真机 Redmi K20 Pro（`4be26c9c`，Adreno 640）完成双 ABI APK、触控、前后台、旋转与零泄漏退出独立复核。
- **诚实登记 7 项实测暴露的引擎待修缺陷**：在[当前交接](docs/HANDOFF.md)与[25 领域交付总表](docs/engineering/PRODUCTION_READINESS.md)登记 Web 宿主 `clearBufferfv` vs `clear` 黑屏（阻塞 `WIRE-04`/`BUD-01`）、设备丢失期点击未隔离、恢复首帧 VFX 丢失、T02 `1024×1024` Vulkan 图集环与 Win32 GDI 字体别名大小写、T09 Kernel 固定步 3 项边界缺陷及 BUD-03 B 组每帧 `+646` 次堆分配；保持 0 个 L4/L5 与 `product_release_gate=BLOCKED`。

## 2026-12-16 Android Native 开发验证

- [平台方案](docs/platform.md)补充 Android 真机原生开发验证及同机 Web 对照方法。原生测试壳、Vulkan 专项和正式 Web 包分别留证。仅调整文档，未扩大发行范围。

## 2026-12-16 研发与质量验收统一交付

- [25 领域交付总表](docs/engineering/PRODUCTION_READINESS.md)按领域关联实现任务、质量要求、复核证据和下一步。M0–M5 各里程碑直接纳入适用的 IA–IE、IG 要求。
- 统一[任务登记](docs/engineering/WORK.md)、[证据](docs/templates/EVIDENCE.md)和[交接](docs/templates/HANDOFF.md)。保留原编号、历史数据及逐制品发布审批。未变更看板程序。

## 2026-12-16 核心范围与交付方案调整

- [ADR-0020](docs/adr/0020-core-scope.md) 明确 25 个核心领域和 Web 验收主线，移出小游戏、Windows 游戏包和自研动画。保留本机开发能力、通用时钟与 VFX。
- [任务映射](specs/retired-0020.md)与[迁移计划](docs/rfc/0009-core-scope.md)记录后续源码、模板、依赖、样例和测试的处理。本次仅更新文档。现有工具、构建能力和实际制品未按新范围发布。

## 2026-12-16 SPEC-009 工业化证据同步与终审 53 套件注册

- **终审注册与双门禁**：[tests/final-review/verify.py](tests/final-review/verify.py) 新增注册 12 项 SPEC-009 独立复核套件（原批次），注册总数升至 **53** 套件，全仓 109 个验证脚本保持 **`uncategorized == 0`**，`--gate-mode release` 持续 fail-closed（exit `2`）。
- **看板证据诚实同步（ADR-0019）**：
  - [M4 执行表](specs/005-m4/work.md) 登记 `PROBE-08`、`PKG-05`、`EXPORT-09/10`、`BENCH-03/04` 为 `Done`（真机 `FINAL-01..03`、外部 `EXPORT-04/06/07`、`BLIND-03`、`REL-04` 保持原状）；[M5 执行表](specs/006-m5/work.md) 登记 `GAME-01/02`、`CHECK-01..04` 为 `Done`（`REG-01/02`、`AUD-01` 保持原状），M0–M5 研发交付更新至 **`377/400`**。
  - [SPEC-009 执行表](specs/009-industrial/work.md) 登记 `FIX-01..06`、`WIRE-01/02/03/05/06/07`、`DATA-01..06`、`SUST-03/04` 为 `Done`（IA–IE、IG 按现行范围计 **`20/31`**）；如实记录 `BUD-02`（[双硬件峰值归因实测](tests/bud02_memory_attribution/evidence.md)已过，受 `TASK-009-02/WIRE-04` 前置约束暂保 `Planned`）、`SUST-01`（[容器 7 修与原生 x64 UBSan Trap LIVE 已过，原生 x64 ASan 缺库实质阻塞](tests/sust01_container_san/evidence.md)）、`BUD-01`（历史双包 `415 KB` 与 `431 KB` Web `nano-aot` Brotli 已复核，仍缺 20 次冷启与微信真机）及 `WIRE-04`/`BUD-03..04`/`SUST-02`/`PILOT-01..04` 剩余缺口。
- **26 领域保守评估**：[生产就绪表](docs/engineering/PRODUCTION_READINESS.md) 保守更新为 **`L2 6 / L3 20`**（0 个 L4/L5），全 26 领域生产验收维持 **`待验 22 / 阻塞 4`**；同步更新[当前交接](docs/HANDOFF.md)，未批准任何产品放行（见[二维验收审计](reports/m5/audit.md)）。

## 2026-12-16 工业化验收与工作分解

- 新增 [Runtime2D 规格](docs/runtime-2d.md)、[生产就绪标准与 26 个领域](docs/engineering/PRODUCTION_READINESS.md)、跨模块契约、预算、兼容与生产验证规程。保留[首轮故障样本](docs/engineering/AUDIT_20261216.md)，[RFC-0008](docs/rfc/0008-production.md) 和三项 ADR 待评审。
- [SPEC-009](specs/009-industrial/spec.md) 追加的质量任务按现行范围保留 IA–IE、IG 六个工作包和 31 个可追踪子项。[离线看板](docs/engineering/WORK.md) 分开显示原任务和新增任务，支持从成熟度、正式集成与生产验收清单定位主项。没有改变历史任务完成状态。

## 未发布 · 2026-12-15

- 正式确立 **26 个保留模块与工程领域**（纳入 **Testing & CI**）与 **9 个明确排除的系统**（音频、二维物理、Tilemap 地图、编辑器、二维导航、网络、游戏 AI、3D 相关系统、Save System 存档系统）及 **Diagnostics / AI Probe / Testing & CI / Packaging** 四方职责边界，落地至[范围与扩展边界](docs/architecture/EXTENSIONS.md)、[总体架构](docs/architecture.md)、[部署规程](docs/operations/DEPLOYMENT.md)与[当前交接](docs/HANDOFF.md)；在[验证指南与 Testing & CI 体系](docs/engineering/TESTING.md)补齐 15 项工业级能力规范、CI 三层执行策略、仓库真实套件映射与当前缺口台账。

- 依据项目用户指令与 [RFC-0007](docs/rfc/0007-drop-save.md) / [ADR-0016](docs/adr/0016-drop-save.md) 移出玩家存档与持久化系统（`engine/save/`、`docs/save-system.md`、`TASK-005-06`、`SAVE-01..05`、`DUR-01..04`、`GAME-03` 及专属存档测试与模板桥接），保留历史编号空位且移出项不折算为完成；同步更新 CTest 清单（Native/WASM 各 32 项）、M4/M5 规格计划与[二维产品验收](reports/m5/audit.md)。

- 根据两轮检查补充[正式导出计划](specs/005-m4/plan.md)与[验收对照](specs/006-m5/data-model.md)。新增 3 项构建和入口任务、4 项跨模块复验。修订软件帧、浏览器适配层与真实设备的证据范围，更新[技术债](docs/engineering/TECH_DEBT.md)。本次文档整理未新增运行通过结论。

- [二维审计修复](reports/2d-repair.md)保护未来版存档和已确认的删除记录，修正分配器延迟回收峰值，扩大实体、脚本槽、动画及运行时资产容量。涉及对象布局调整，C++ 目标需要同步重编。
- 启用按配置核对 CTest 清单与执行结果。导出命令区分模板、静态游戏及目标宿主证据，未实现的原生编译请求提前失败。微信真机和真实截帧分别进入交付验收。

- 依据 [ADR-0015](docs/adr/0015-offline-2d.md) 将当前交付限定为离线二维。重建阶段目录、看板与回归清单，未来模块只保留[接入边界](docs/architecture/EXTENSIONS.md)。
- 解决公共头组合冲突，增加实体桥、分波任务、分域计量、固定步阶段和诊断防重复消费。反射侧 C++ 类型与部分对象布局发生变化，依赖方须重新编译。
- 扩展 v1 资产清单容量和读取索引，修复 WebGL2 索引缓冲及窗口尺寸变化，补充真实 Win32 字形配置；无整形后端的复杂文本明确拒绝。
- 易失后端不再报告持久化。增加真实文件和浏览器存储验证，命令行导出支持运行当时的静态游戏 并校验输入，CTest 和二维终审重新划分验证范围。
- 完成度口径与当前未通过项见[交接](docs/HANDOFF.md)及[二维产品验收](reports/m5/audit.md)。旧版成果随范围调整前快照留存，未作为新版本的复验成绩。

## 2026-12-14

建立跨端核心、基础库迁移与实验基线。长期有效的选型和编码规则保留在[决策登记册](docs/adr/README.md)。
