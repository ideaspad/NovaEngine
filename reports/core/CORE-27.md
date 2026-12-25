# CORE-27 任务证据记录：生成绑定覆盖、类型宽度、布局、可选值与错误码核验

参照 [核心研发验收矩阵 · CORE-27](../../docs/engineering/CORE_ACCEPTANCE.md#core-27)、[任务与派工台账](../../specs/core-work.md)、[证据模板](../../docs/templates/EVIDENCE.md)、[完成标准](../../docs/engineering/DEFINITION_OF_DONE.md) 与 [ADR-0012](../../docs/adr/0012-stl-boundary.md)。

> **总体结论：`CORE-27 -> Done`（Round 20–21 最终闭环，`P0=0, P1=0, LAYOUT_MISMATCH=0, MISSING_API=0, BRIDGE_PARITY_DRIFT=0`）**
> - **Round 20–21 最终闭环（基线 `306b65d`，详见 §11）**：随着 `0f861e0`（`PresEffectBurst`/`PresTimeSubscribe` 事务提交）、`006bbb4`（282/282 双桥函数、61/61 常量含全部 29 项 `SCRIPT_ERR_*`、无损 64 位 `ActionId`/`ComboId`、无损 `double` `world_fixed_dt`、M01–M04 全量双桥绑定及 `pres_receipt_exists`/`pres_receipt_handle_kind`/`pres_receipt_handle_generation`）与 `5f925c7`（`generate.py` 输出 `NovaErrorCode`/`NovaEntityUuid`/`Optional<T>`）合入 `main`，[audit_script_bindings.py](../../tests/wire07_generated_bindings/audit_script_bindings.py) 已全面切换为面向实仓双桥符号表的动态检查（零削弱），实测 **`IScriptWorldContext=90`（`ok=81, defect=0, missing=0, cppHandle=6, plumbing=3`）、`interp=282 / nano=282`、`consts=61/61`、`errorEnumsAligned=True (29)`、`P0=0, P1=0, P2=4`（仅保留 4 项诚实遗留兼容 P2 备注）**；WIRE-07 端到端实跑 **`checks=376, failures=0, leaks=0, overall_hash=2f122ad286c378af`**（ASan + UBSan 全绿），[test_binding_audit.py](../../tests/wire07_generated_bindings/test_binding_audit.py) **`12/12 OK`**，**`CORE-27` 正式闭环（50/50 `Done`）**。
> - **历史基线记录保留**：下文 §1–§8 完整保留初审基线 `f82b667`（原 `23` 项实证缺陷，`P0=8, P1=11, P2=4`，受历史 `Review` 锁阻塞）及 WIRE-07 错布局门禁加固证据；§9 保留 Round 5 基线 `670cb16`（降至 `21` 项，闭合 `L01`/`G02`）；§10 保留 Round 19 基线 `09c7af2`（`LAYOUT_MISMATCH=0`，降至 `20` 项）。

---

## 1. 任务与预登记

| 项目 | 内容 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) 领域 `19 Reflection`（兼涉 `20 Scripting`、`22 Runtime2D`）；主责 `CORE-27` / `C19-01`；需求 `PRD-001`、`PRD-004`；前置关联 `CORE-01`（[报告](CORE-01.md)）、`CORE-05`（[报告](CORE-05.md)）、`CORE-08`（[报告](CORE-08.md)）、`CORE-09`、`CORE-10`（[报告](CORE-10.md)）；台账 [specs/core-work.md](../../specs/core-work.md) |
| 认领与基线 | 认领标识：`CORE-27`；负责人：`7ec40b9c-a2ca-406b-9d93-fde2418fe34c`；源码基线：`f82b667d938374c34b20fa7f81fda259df2e9ffa`（`f82b667`）；独占写集：`reports/core/CORE-27.md`、`tests/wire07_generated_bindings/`（对 `engine/reflection/`、`engine/runtime_2d/`、`templates/web/`、`tools/binding_generator/` 严格只读） |
| 验收范围 | **交付物**：(1) 本全量覆盖/类型宽度/布局/可选值/错误码证据报告；(2) `tests/wire07_generated_bindings/` 加固改动（C++ 运行期与 `binding_gate.py` 错布局拒绝 + `audit_script_bindings.py` 全量契约审计与自测 + `test_binding_audit.py` 单元测试）。**正式消费者**：`DasScriptHost2D` 解释桥、`NanoAotScriptHost2D` 静态桥、`tools/binding_generator` C99/C++20 消费者及 `UiSystem` DataModel。**构建档**：Emscripten `3.1.41-git` wasm32 Release + ASan + UBSan（Node `v26.13.0` 无头执行，真实 daScript `0.6.6` + RmlUi `6.1`）。**排除范围**：上游引擎/模板/生成器源码修复（受遗留 `Review` 锁阻塞）与真机 GPU 像素回读。 |
| 预期 | 1. 完整枚举 `script_world_api.hpp` 正式可脚本化接口，并与生成绑定、`script_bridge_das.cpp`、`runtime2d_nano_aot_module.das`、`runtime2d_nano_aot_host.cpp.tmpl` 逐项核对参数/返回值位宽、布局、可选值语义与错误码。<br>2. 错布局、宽度截断、可选值折叠、错误码缺口与漏项均可在 `tests/wire07_generated_bindings/` 内被精确、自动化定位；负例构建/运行态拒绝且不破坏旧生成绑定；补齐后的正例自测 0 缺陷通过。 |
| 输入 | 1. 仓库基线 `f82b667` 只读源码：`script_world_api.hpp`、`script_bridge_das.cpp`、`runtime2d_nano_aot_module.das`、`runtime2d_nano_aot_host.cpp.tmpl`、`runtime_script_world.cpp`、`runtime_presentation_commands.cpp`、`engine/foundation/sequence/error.hpp`、`engine/runtime_2d/presentation/contract/tickets.hpp`、`engine/input/input_router.hpp`、`tools/project_builder/nova_builder/action_map.py`、`tools/binding_generator/{generate,export_schema,presentation_ops}.py`。<br>2. WIRE-07 单一真相源夹具：`wire07_schema_def.hpp`、`scripts/hud_logic.das`、`scripts/hud_dropped_hp.das`（含新增 `--emit-wrong-layout-schema` 错布局负例）。<br>3. `audit_script_bindings.py --self-test` 仓外临时目录合成对照仓（1 正例 + 7 负例）。 |

---

## 2. 运行与复测记录

### 2.1 运行总览

| 运行号 | 目的 | 实际命令 | 退出码 | 关键实测结论 |
| --- | --- | --- | :---: | --- |
| `CORE27-R1` | 基线 `f82b667` 未改动 WIRE-07 全量实跑（wasm32 + ASan + UBSan） | `. C:\nv41sdk\env.ps1; if (-not (Test-Path "$env:RMLUI_SOURCE_DIR\CMakeLists.txt")) { $env:RMLUI_SOURCE_DIR = "C:\AA\.temp\NovaEngine\deps\rmlui-58c75153" }; python -B tests/wire07_generated_bindings/verify.py --output "$env:TEMP\nova-core-27\wire07_baseline"` | `0` | `checks=306 failures=0 leaks=0 overall_hash=90c3a12502dcf83b schema_sha256=71482505058517ab`；ASan/UBSan 双目标全 PASS；`binding_generator` 14/14 OK（耗时 6m33s） |
| `CORE27-R2` | 存量 `presentation_ops.py` 仓库对等检查 | `python -B tools/binding_generator/presentation_ops.py --verify-repo .` | `0` | `PASS presentation_ops_parity ops=64 digest=9eabd05317606873d338d3a975e02adbfaa2e9566dea56cde54f330eb5653ae3`（证实存量检查**未检出**宽度截断、布局漂移或漏绑 API） |
| `CORE27-R3` | 新增 CORE-27 审计器自测 + 单元测试 + 实仓全量审计 | `python -B tests/wire07_generated_bindings/audit_script_bindings.py --self-test; python -B -m unittest tests/wire07_generated_bindings/test_binding_audit.py -v; python -B tests/wire07_generated_bindings/audit_script_bindings.py --repo . --json-out "$env:TEMP\nova-core-27\audit_report.json"` | `0` | `--self-test` PASS（1 正例 + 7 负例全中）；`test_binding_audit.py` 3/3 OK；实仓检出 `86` 方法、`190/190` 桥导出、`32/32` 常量、`29` 错误码对齐、`23` 项缺陷（`P0=8, P1=11, P2=4`） |
| `CORE27-R4` | 加固后 WIRE-07 全量实跑（含错布局门禁 + C++ 布局探针 + 审计自测 + ASan/UBSan） | `. C:\nv41sdk\env.ps1; if (-not (Test-Path "$env:RMLUI_SOURCE_DIR\CMakeLists.txt")) { $env:RMLUI_SOURCE_DIR = "C:\AA\.temp\NovaEngine\deps\rmlui-58c75153" }; python -B tests/wire07_generated_bindings/verify.py --output "$env:TEMP\nova-core-27\wire07_hardened"` | `0` | `checks=306 failures=0 leaks=0 overall_hash=90c3a12502dcf83b`；新增 `binding_gate_reject_wrong_layout`（exit 2，旧产物零变更）、`layout_rej=1` 与 `core27_binding_audit_selftest` PASS；ASan/UBSan 双目标全 PASS（耗时 5m49s） |
| `CORE27-R5` | 仓级公共门禁（文档 + 脚本单测） | `python -B scripts/check_docs.py` 与 `python -B -m unittest discover -s scripts -p "test_*.py"` | `0` | 见第 8 节实测输出 |

### 2.2 构建、工具链与产物清单（`CORE27-R1` & `CORE27-R4`）

| 项目 | 详情 |
| --- | --- |
| 身份与环境 | 日期 `2026-12-24`；执行者 `core-27`（owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；Windows 10 x64，Python `3.14.6`（`-B`），离线 SDK `C:\nv41sdk`；全部构建与日志隔离于 `%TEMP%\nova-core-27\` |
| 工具链与依赖锁 | Emscripten `emcc 3.1.41-git (71634e036d20209a5d81c2b2171e145b44de1e12)`；Node `v26.13.0`；daScript `0.6.6`（`886801f9d006a878deb83de86f73f02545459338`，`libnova_das_full.a` SHA-256 `ccae2db03f31ffc21cf4676184d4ae2d59bef8731dfb84a20b023d93d2f3ffe3`，`libnova_das_uriparser.a` SHA-256 `79c8bd77b5ec105eaa5ff23e5e7b5d438412b3d7183a814ad164632003a6474e`）；RmlUi `6.1`（`58c751531f4c1a1eb2dc56f409b8e8a323a0c9ad`，零补丁） |
| 生成产物摘要（基线与加固后逐字节一致） | `api_schema.json`: `71482505058517ab9d696207f9199e110151517106ca47558f3dd513397424a0`<br>`engine_c_api.h`: `3ec1ab5ef1752946bf6ad0ec0c64e04d218919fef1ed11900b0d8dbe98d3203c`<br>`das_bindings.hpp`: `fe456fc49a1db972e7d6a84219208a7665500fec65252ae1c20ee198fb159cf1`<br>`DAS_GAME_API.md`: `d7b6b1dd9398709e6945b4924d4fe84d66e997502763b20e05eaca5f34d00805` |
| 运行产物与原始材料 | 基线 WASM（`%TEMP%\nova-core-27\wire07_baseline\wasm\build\nova_wire07_generated_bindings.wasm`）：`28,643,437 B`，SHA-256 `93b56a5fd6a591dc8c7655f456a471fa1425d24f0a9a5de80e400acb9f5021ac`。<br>加固后 WASM（`%TEMP%\nova-core-27\wire07_hardened\wasm\build\nova_wire07_generated_bindings.wasm`）：`28,642,843 B`，SHA-256 `53f41f60c2942d55b1b331aa23bb21d96ea96f27ccdccaf74881021c5ecd53ce`。<br>原始审计 JSON：`%TEMP%\nova-core-27\audit_report.json`；加固运行摘要：`%TEMP%\nova-core-27\wire07_hardened\summary.json`。 |

### 2.3 加固后 `CORE27-R4` 关键实测日志

```text
--- binding_gate_reject_wrong_layout.log (exit=2, oldBindingsUnchangedAfterRejection=true) ---
BINDING_GATE_FIRST_INCOMPATIBLE: type 'PlayerHudState' layout changed: size=64 align=8 reloc=True -> size=72 align=16 reloc=True
BINDING_GATE_REJECTED: type 'PlayerHudState' layout changed: size=64 align=8 reloc=True -> size=72 align=16 reloc=True

--- [wasm] output (2x repeat byte-identical) ---
PASS WIRE07-01 schema_hash=9353652546223382 props=6 methods=2 prologue_bytes=499 draws=9 layout_ver=1
PASS WIRE07-02 normal_score=15 boost_score=113 penalty_score=103 rating_ptr=70 rating_def=55 layout_ver=4
PASS WIRE07-03 compat_drop_hp_rej=1 compat_drop_score_rej=1 compat_save_rej=1 compat_retype_rej=1 compat_i32_u32_rej=1 compat_tomb_reuse_rej=1 compat_method_sig_rej=1 stale_hdr_rej=1 layout_rej=1 dup_reg_rej=1 script_drop_rej=1 old_binding_score=125 old_binding_rating=272
PASS WIRE07-04 rounds=6 final_score=338 final_combo=10
PASS WIRE07-LEAK active=0 bytes=0
NOVA_WIRE07_GENERATED_BINDINGS checks=306 failures=0 leaks=0 clean=1 overall_hash=90c3a12502dcf83b
PASS tests/wire07_generated_bindings | wasm deterministic=1 checks=306 leaks=0 overall_hash=90c3a12502dcf83b schema_sha256=71482505058517ab
```

Emscripten Sanitizer（`CORE27-R4`）：
- **ASan (`address`)**：`nova_wire07_schema_tool --self-test` PASS、compat gate exit `2`、`nova_wire07_ui_san_probe` PASS（`WIRE07_UI_SAN_PROBE checks=28 failures=0 leaks=0`）。
- **UBSan (`undefined`)**：`nova_wire07_schema_tool --self-test` PASS、compat gate exit `2`、`nova_wire07_ui_san_probe` PASS（`WIRE07_UI_SAN_PROBE checks=28 failures=0 leaks=0`）。

---

## 3. 正式可脚本化接口全量覆盖矩阵（`script_world_api.hpp` vs 双桥 vs 生成绑定）

### 3.1 总体统计（经 `audit_script_bindings.py --repo .` 实测）

| 维度 | 实测计数 | 说明 |
| --- | ---: | --- |
| `IScriptWorldContext` 公开方法总数（[script_world_api.hpp](../../engine/runtime_2d/script_world_api.hpp)） | **86** | 含 62 个虚方法 + 24 个非虚扩展方法（含 2 个 `FindNearestEntity` 重载）；另加 3 个 C++ 宿主只读自由函数（`QueryScriptUiStateFeedback`、`QueryScriptUiVirtualListRange`、`QueryScriptCameraSnapshot`） |
| ├ `BOUND_OK`（双桥正常覆盖且无已知类型/语义缺陷） | **45** | 全部 1:1 签名对齐 |
| ├ `BOUND_DEFECT`（已绑定但存在截断/可选折叠/缺过滤/空转/回滚缺陷） | **16** | 详见 §4 逐项路由表 |
| ├ `MISSING`（无任何脚本绑定） | **16** | 4 个 UI 反馈 + 3 个 Camera2D 配置/快照 + 6 个输入/组合枚举 + `ActivePresentationReceiptCount` + `ValidateTicketGeneration` + 无界 `FindNearestEntity(origin, filter)`；另遗漏 `ScriptEntitySnapshot::world.scaleX/scaleY` |
| ├ `CPP_HANDLE_COUNTERPART`（C++ 句柄重载，脚本按设计用 UUID/索引版） | **6** | `ReadEntity`、`QueueDestroyEntity`、`QueueSetParent`、`QueueSetLocalTransform`、`QueueSetEntityProps`、`StageSpriteVisual` |
| └ `HOST_PLUMBING`（宿主内部事务/同步原语，不需脚本直接调用） | **3** | `CurrentRngIncrement`、`LatchScriptFault`、`LatchFirstError` |
| `script_bridge_das.cpp` `das::addExtern` 导出总数 | **190** | 15 个遗留 `Runtime2DStepCtx` + 175 个 `Runtime2DWorldCtx`（全部**手工维护**，非 `binding_generator` 生成） |
| `runtime2d_nano_aot_module.das` `def public` 导出总数 | **190** | 与解释桥 **190/190 函数名与参数/返回类型 1:1 对齐**（但存在 2 处行为/语义分歧：`entity_custom` 与空间查询过滤） |
| 导出命名常量（`SCRIPT_*`） | **32 / 32** | 仅覆盖 shape/blend/sampler/ui_layer/ui_win/clock/tween/receipt；**`SCRIPT_ERR_*` 为 `0`** |
| `tools/binding_generator/generate.py` 覆盖现状 | **0 / 86** | 当前仅面向 `ClassDB` 反射类型（WIRE-07 `PlayerHudState`），尚未接管 `script_world_api.hpp` 190 项脚本桥生成 |

### 3.2 按分组的精确接口覆盖表

| 分组 | `IScriptWorldContext` 方法数 | `BOUND_OK` | `BOUND_DEFECT` | `MISSING` | `CPP句柄` / `宿主` | 缺陷与漏项摘要（路由包） |
| --- | ---: | ---: | ---: | ---: | :---: | --- |
| Group 1: Step / Input / Pointer / UI Event / RNG | 13 | 9 | 1 | 2 | 0 / 1 | `StepInfo`: `world_fixed_dt` `f64→f32`（`CORE-27/28`）；缺 `DeclaredActionCount`、`ReadActionAt`（`CORE-01/27`） |
| Group 2: Scene & Entities | 14 | 8 | 1 | 0 | 5 / 0 | `ReadEntityAt`: 漏 `world.scaleX/scaleY`、`entity_custom(slot>=4)` 双桥锁错分歧（`CORE-06/28`） |
| Group 3: Presentation & Legacy Feedback | 4 | 3 | 0 | 0 | 1 / 0 | `StageSpriteVisualByUuid`/`StageCameraRequest`/`StageVfxEvent` 1:1 覆盖 |
| Group 4: Persistent Fields, UI Bind/Window & Locale | 15 | 15 | 0 | 0 | 0 / 0 | 15/15 完整覆盖（注：`StageUiWindowCommand` 硬编码 `isInlineRml=false`/`isInlineStyle=false`） |
| Group 5: Level / Lifecycle & Error Latch | 6 | 5 | 0 | 0 | 0 / 1 | 5/5 完整覆盖 |
| Group 6: Unified Presentation Ops & Receipts (P21) | 10 | 4 | 3 | 2 | 0 / 1 | `StagePresentationCommand`: Spine 键缺 `>UINT32_MAX` 预检、`PresEffectBurst`/`PresTimeSubscribe` 返回 `UnsupportedPlatform(12)`（`CORE-08`）；`QueryPresentationReceipt`: `NotFound` 折为 `0`、`pres_receipt_handle` 仅返 32 位 `slot`（`CORE-27`）；`FirstErrorRecord`: 仅暴露 `code`/`opIndex`，无 `SCRIPT_ERR_*` 常量（`CORE-27`）；缺 `ActivePresentationReceiptCount`、`ValidateTicketGeneration`（`CORE-27`） |
| Group 7: UI Component Read-Only Feedback | 4 | 0 | 0 | 4 | 0 / 0 | **全部 4 项未绑**：`QueryUiStateFeedback`、`ActiveUiToastCount`、`LastUiConfirmResult`、`QueryUiVirtualListRange`（`CORE-27/47`） |
| Group 8: Wave 10 Spatial Queries & Camera2D Feel | 11 | 1 | 6 | 4 | 0 / 0 | `QueryEntitiesInRect`/`Radius`: 仅计数且硬编码空过滤、NanoAOT 缺 `active`/`layerMask`（`CORE-06`）；`FindNearestEntity`: 无界重载未绑、有界版 **128→64 截断 + `Optional` 折叠**（`CORE-05`）；`AddCameraTrauma`/`ResetCameraShake`/`SetCameraWorldBounds` 省去 `seed`/`enabled=false`（`CORE-27`）；**3 项未绑**：`ConfigureCameraShake`、`ConfigureCameraFollowDeadzone`、`QueryCameraSnapshot`（`CORE-27/36`） |
| Group 9: Wave 12 Hitstop / TimeScale / Haptics / Input Buffer & Combo | 9 | 0 | 5 | 4 | 0 / 0 | `ConsumeBufferedAction`/`HasComboMatch`: **64→32 截断与丢弃**（`CORE-01`）；`TriggerHitstop`/`SetTimeScale`: PostUpdate 回滚泄漏（`CORE-07`）；`TriggerHapticsPulse`: 提交未调 `TriggerGamepadHaptics`（`CORE-09`）；**4 项枚举未绑**：`BufferedActionCount`/`BufferedActionIdAt`/`ActiveComboMatchCount`/`ActiveComboMatchIdAt`（`CORE-01/27`） |

---

## 4. 类型宽度、布局、可选值、错误码与漏项缺陷清册（全部 23 项及路由）

### 4.1 精确类型宽度截断与缩窄（7 项）

| 编号 | 严重度 | 路由包 | 符号与精确位置 | 权威契约类型/宽度 | 实际绑定类型/行为 | 影响 |
| --- | :---: | --- | --- | --- | --- | --- |
| `CORE27-W01` | **P0** | **CORE-01** | `HasComboMatch` / `ActiveComboMatchIdAt` / `input_has_combo_match`<br>[input_router.hpp:17](../../engine/input/input_router.hpp#L17), [script_world_api.hpp:1668](../../engine/runtime_2d/script_world_api.hpp#L1668), [runtime_script_world.cpp:746](../../engine/runtime_2d/runtime_script_world.cpp#L746), [script_bridge_das.cpp:2445](../../engine/runtime_2d/script_bridge_das.cpp#L2445), [runtime2d_nano_aot_module.das:543](../../templates/web/runtime2d_nano_aot_module.das#L543), [:3180](../../templates/web/runtime2d_nano_aot_module.das#L3180) | `uint64_t`（`nova::input::ComboId`；`action_map.py` SHA-256 64 位 ID） | `uint32_t` / daScript `uint`；`runtime_script_world.cpp` 硬过滤 `m.comboId <= UINT32_MAX` | `starter-2d` 的 `dash_strike`（`9337575035492887576 = 0x8195bb05ae1bec18`）在双桥静默丢弃（计数为 0，截断查询永假） |
| `CORE27-W02` | **P0** | **CORE-01** | `ConsumeBufferedAction` / `BufferedActionIdAt` / `input_consume_buffered`<br>[script_world_api.hpp:1661](../../engine/runtime_2d/script_world_api.hpp#L1661), [runtime_script_world.cpp:695](../../engine/runtime_2d/runtime_script_world.cpp#L695), [script_bridge_das.cpp:2437](../../engine/runtime_2d/script_bridge_das.cpp#L2437), [runtime2d_nano_aot_module.das:539](../../templates/web/runtime2d_nano_aot_module.das#L539), [:3162](../../templates/web/runtime2d_nano_aot_module.das#L3162) | `uint64_t`（与 `ReadAction(uint64_t)` 和 `nova::input::ActionId` 一致） | `uint32_t` / daScript `uint`；`runtime_script_world.cpp` 跳过 `snap.action > UINT32_MAX` | 任何大于 `UINT32_MAX` 的 64 位 `ActionId` 缓冲输入被静默隐藏 |
| `CORE27-W03` | **P0** | **CORE-05** | `world_find_nearest_entity`<br>[script_world_api.hpp:1522](../../engine/runtime_2d/script_world_api.hpp#L1522), [script_bridge_das.cpp:2295](../../engine/runtime_2d/script_bridge_das.cpp#L2295), [runtime2d_nano_aot_module.das:2874](../../templates/web/runtime2d_nano_aot_module.das#L2874) | 128 位 `ScriptEntityUuid{uint64_t high, low}` + `worldKey` + 显式命中标志 | 单 `uint64`（仅返回 `uuid.low`，丢弃高 64 位 `uuid.high`） | `(1, 7)` 与 `(2, 7)` 在双桥均返回 `7ul`，导致误改错误实体（已在 `CORE-05` 双 VM 实测复现） |
| `CORE27-W04` | **P1** | **CORE-27 / CORE-28** | `world_fixed_dt`<br>[script_world_api.hpp:109](../../engine/runtime_2d/script_world_api.hpp#L109), [script_bridge_das.cpp:819](../../engine/runtime_2d/script_bridge_das.cpp#L819), [runtime2d_nano_aot_module.das:691](../../templates/web/runtime2d_nano_aot_module.das#L691) | `double`（64 位 IEEE-754；`ScriptStepInfo::fixedDt` 与 `Runtime2DWorldCtx::fixedDt` 均为 `double`） | `float`（32 位 IEEE-754；双桥均强转 `float`） | 丢失 `f64→f32` 步长精度（`1/60s`: `0.016666666666666666` → `0.01666666753590107f`） |
| `CORE27-W05` | **P0** | **CORE-08** | `PresSpineSetSkin` / `PresSpinePlayTrack` / `PresSpineBindSocket` / `PresSpineSplitSlot`<br>[script_world_api.hpp:815](../../engine/runtime_2d/script_world_api.hpp#L815), [script_bridge_das.cpp:1896](../../engine/runtime_2d/script_bridge_das.cpp#L1896), [runtime2d_nano_aot_module.das:2197](../../templates/web/runtime2d_nano_aot_module.das#L2197) | 预检拒绝 `> UINT32_MAX` 且分离校验 `keyA` / `keyB`（下游 `RuntimeSpine` 为 32 位键） | `ValidatePresentationCommand` 合并 `SetSkin`/`BindSocket` 仅判 `keyA==0 && keyB==0`，双桥未校验 `<= UINT32_MAX` | 越界 64 位皮肤键（`0x100000001`）绕过预检提交固定步（已在 `CORE-08` R1a/b 实测复现） |
| `CORE27-W06` | **P2** | **CORE-27** | `pres_receipt_handle`<br>[script_bridge_das.cpp:1704](../../engine/runtime_2d/script_bridge_das.cpp#L1704), [runtime2d_nano_aot_module.das:1904](../../templates/web/runtime2d_nano_aot_module.das#L1904) | 32 字节 `PresentationHandle`（`worldKey`/`kind`/`slot`/`generation`/`playGeneration`）或显式 `uint32` slot | 宽化为 `uint64` 返回，实际仅含 32 位 `slot`（`generation` 与 `kind` 丢失） | 与返回 `uint64` 签名容易误导调用方；`PresTweenControl`/`PresEffect*` 同时拒绝 `keyA >= UINT32_MAX` |
| `CORE27-W07` | **P2** | **CORE-27** | 遗留 `Runtime2DStepCtx`：`sim_tick` / `level_id` / `get_field` / `set_field`<br>[script_bridge_das.cpp:735](../../engine/runtime_2d/script_bridge_das.cpp#L735), [runtime2d_nano_aot_module.das:145](../../templates/web/runtime2d_nano_aot_module.das#L145) | `uint64` `simTick`、`uint32` `levelId`、`uint64` `fieldId` | 有符号 `int64` / `int32` | 仅限过渡期遗留接口；正式 `Runtime2DWorldCtx` 已采用无符号 `uint64`/`uint` |

### 4.2 可选值语义、双桥行为漂移与错误码核对（8 项）

| 编号 | 严重度 | 路由包 | 类别 | 符号与位置 | 精确观测 |
| --- | :---: | --- | --- | --- | --- |
| `CORE27-O01` | **P0** | **CORE-05** | `OPTIONAL_AMBIGUITY` | `world_find_nearest_entity`（[script_world_api.hpp:1522](../../engine/runtime_2d/script_world_api.hpp#L1522), [script_bridge_das.cpp:2295](../../engine/runtime_2d/script_bridge_das.cpp#L2295), [runtime2d_nano_aot_module.das:2874](../../templates/web/runtime2d_nano_aot_module.das#L2874)） | `Result<Optional<ScriptNearestEntityMatch>>` 被折叠为单 `uint64`：`0ul` 同时代表合法实体 `(1, 0)` 命中、正常未命中与参数错误锁存 |
| `CORE27-O02` | **P2** | **CORE-27** | `OPTIONAL_AMBIGUITY` | `pres_receipt_status` / `error` / `handle` / `play_gen`（[script_bridge_das.cpp:1684](../../engine/runtime_2d/script_bridge_das.cpp#L1684), [runtime2d_nano_aot_module.das:1878](../../templates/web/runtime2d_nano_aot_module.das#L1878)） | 查询不存在的 `requestId`（`NotFound`）统一返回 `0`，与 `SCRIPT_RECEIPT_NONE(0)` / `ErrorCode::Ok(0)` 无法单靠 `pres_receipt_error` 区分 |
| `CORE27-P01` | **P1** | **CORE-28** | `BRIDGE_PARITY_DRIFT` | `entity_custom(world, index, slot >= 4)`（[script_bridge_das.cpp:1080](../../engine/runtime_2d/script_bridge_das.cpp#L1080) vs [runtime2d_nano_aot_module.das:936](../../templates/web/runtime2d_nano_aot_module.das#L936)） | **双桥错误锁存分歧**：`slot >= 4` 时解释桥静默返回 `0`（不锁错），NanoAOT 调用 `latch_world_fault(world, 2u, ...)` 锁错并中止整步 |
| `CORE27-P02` | **P0** | **CORE-06** | `BRIDGE_PARITY_DRIFT` | `world_query_count_in_rect` / `radius` / `find_nearest`（[runtime2d_nano_aot_module.das:2802](../../templates/web/runtime2d_nano_aot_module.das#L2802), [runtime2d_nano_aot_host.cpp.tmpl:703](../../templates/web/runtime2d_nano_aot_host.cpp.tmpl#L703)） | NanoAOT 快照仅带 `alive` 未带 `active` / `layerMask`，与真实 `SceneWorld` 过滤结果分歧 |
| `CORE27-E01` | **P1** | **CORE-27** | `ERROR_CODE_GAP` | `SCRIPT_ERR_*` 常量（[script_bridge_das.cpp](../../engine/runtime_2d/script_bridge_das.cpp), [runtime2d_nano_aot_module.das](../../templates/web/runtime2d_nano_aot_module.das)） | 底层 `ErrorCode`（29 项 `0..28`）== `ContractError`（29 项 `0..28`）== `presentation_ops.ERROR_MAPPING`（29 项 `0..28`）**数值 100% 对齐**；但双桥导出 **0 个 `SCRIPT_ERR_*` 命名常量**，脚本只能硬编码裸整数 |
| `CORE27-E02` | **P2** | **CORE-28** | `ERROR_CODE_GAP` | `Runtime2DWorldCtx::faultCode` / `contract_err_to_legacy_fault`（[runtime2d_nano_aot_module.das:567](../../templates/web/runtime2d_nano_aot_module.das#L567), [runtime2d_nano_aot_host.cpp.tmpl:902](../../templates/web/runtime2d_nano_aot_host.cpp.tmpl#L902)） | 遗留 `faultCode` 将 29 个 `ContractError` 有损压成 7 桶（`0..6`，未列项统一归入 `4=InvalidState`） |
| `CORE27-E03` | **P0** | **CORE-08** | `ERROR_CODE_GAP` | `PresEffectBurst`, `PresTimeSubscribe`（[runtime_presentation_commands.cpp](../../engine/runtime_2d/runtime_presentation_commands.cpp), [script_world_api.hpp](../../engine/runtime_2d/script_world_api.hpp)） | 双桥均导出且 `ValidatePresentationCommand` 放行，但提交分支未实现，落入 `default:` 返回 `UnsupportedPlatform(12)` |
| `CORE27-E04` | **P0** | **CORE-09** | `ERROR_CODE_GAP` | `TriggerHapticsPulse` / `haptics_pulse`（[runtime_script_world.cpp:650](../../engine/runtime_2d/runtime_script_world.cpp#L650), [script_bridge_das.cpp:2419](../../engine/runtime_2d/script_bridge_das.cpp#L2419)） | 脚本提交仅递增无人读取的 `committedHapticsCount`，从未转发 `Runtime2DApp::TriggerGamepadHaptics` / `PalHapticsController` |

### 4.3 布局、生成器门禁与缺失 API 缺口（8 项）

| 编号 | 严重度 | 路由包 | 类别 | 符号与位置 | 精确观测 |
| --- | :---: | --- | --- | --- | --- |
| `CORE27-L01` | **P1** | **CORE-27** | `LAYOUT_MISMATCH` | `nova::generated::das_bindings::StringView` / `NovaStringView`（[generate.py:430](../../tools/binding_generator/generate.py#L430)） | `generate.py` 对其余 11 个值类型均生成 `static_assert(sizeof(...))`，独缺 `StringView`（含 `const char*` 指针，wasm32 下 12 B、x64 下 16 B，存在跨位宽 ABI 布局差异） |
| `CORE27-L02` | **P1** | **CORE-27** | `LAYOUT_MISMATCH` | `export_schema.check_schema_compatibility`（[export_schema.py:518](../../tools/binding_generator/export_schema.py#L518)）与 `ClassDB::CheckCompatibilityDetailed`（[class_db.hpp:17](../../engine/reflection/registry/class_db.hpp#L17)） | 两者均不检查 `size`、`alignment`、`triviallyRelocatable` 布局漂移；**本任务已在 `tests/wire07_generated_bindings/` 侧（`binding_gate.py` + `wire07_binding_host.cpp`）率先补齐错布局定位与拒载验证**，上游 `export_schema.py` / `class_db.hpp` 待解阻后同步合入 |
| `CORE27-G01` | **P1** | **CORE-27** | `GENERATOR_GAP` | `tools/binding_generator/generate.py`（[generate.py:34](../../tools/binding_generator/generate.py#L34)） | `TYPE_MAP` 仅映射 14 个 `Variant` 类型，缺 128 位 `EntityUUID`、`Optional<T>`、独立 32/64 标量 C 参数类型与 `NOVA_ERR_*` 状态码枚举（C99 生成函数仅返回裸 `int32_t`，测试宿主手写 `-1/-2/-3` 与 `-ErrorCode` 混用）；且 190 项脚本桥目前完全手工维护 |
| `CORE27-G02` | **P1** | **CORE-27** | `GENERATOR_GAP` | `presentation_ops.py::verify_repo_parity`（[presentation_ops.py:1151](../../tools/binding_generator/presentation_ops.py#L1151)） | 仅核对协议摘要子串、190 函数名集合与 32 常量，**不校验参数/返回类型宽度、`IScriptWorldContext` 覆盖或错误码对齐**（`CORE27-R2` 实测返回 `PASS` 却漏报全部 23 项缺陷） |
| `CORE27-M01` | **P1** | **CORE-27 / CORE-47** | `MISSING_API` | `QueryUiStateFeedback`, `ActiveUiToastCount`, `LastUiConfirmResult`, `QueryUiVirtualListRange`（[script_world_api.hpp:1466](../../engine/runtime_2d/script_world_api.hpp#L1466)） | 0/4 绑定至双桥；脚本可下发 `"__nova_ui"` 命令但无法读回主题、Toast 数、确认框结果或虚拟列表范围 |
| `CORE27-M02` | **P1** | **CORE-27 / CORE-36** | `MISSING_API` | `ConfigureCameraShake`, `ConfigureCameraFollowDeadzone`, `QueryCameraSnapshot`（[script_world_api.hpp:1549](../../engine/runtime_2d/script_world_api.hpp#L1549)） | 0/3 绑定至双桥；脚本无法配置震动曲线/防晕动、死区/前瞻或读取相机发布快照 |
| `CORE27-M03` | **P1** | **CORE-01 / CORE-27** | `MISSING_API` | `DeclaredActionCount`, `ReadActionAt`, `BufferedActionCount`, `BufferedActionIdAt`, `ActiveComboMatchCount`, `ActiveComboMatchIdAt`（[script_world_api.hpp:1675](../../engine/runtime_2d/script_world_api.hpp#L1675)） | 仅被 NanoAOT `PopulateWorldCtx` 内部调用，未作为脚本函数暴露（且后 4 项存在 64→32 截断） |
| `CORE27-M04` | **P1** | **CORE-27 / CORE-06** | `MISSING_API` | `ActivePresentationReceiptCount`, `ValidateTicketGeneration`, `FindNearestEntity(origin, filter)`, `ScriptEntitySnapshot::world.scaleX/scaleY` | 未在双桥暴露；另 `QueryEntitiesInRect`/`Radius` 无法传入 `ScriptSpatialQueryFilter` 或取回实体列表，`SetCameraWorldBounds` 无法关闭边界 |

---

## 5. `tests/wire07_generated_bindings/` 新增定位能力与加固交付

在独占写集 `tests/wire07_generated_bindings/` 内落地两层实测验证（零修改上游源码、零 STL 违规）：

1. **WIRE-07 编译/运行期错布局拒绝加固**（[wire07_schema_def.hpp](../../tests/wire07_generated_bindings/wire07_schema_def.hpp)、[wire07_schema_tool.cpp](../../tests/wire07_generated_bindings/wire07_schema_tool.cpp)、[wire07_binding_host.hpp](../../tests/wire07_generated_bindings/wire07_binding_host.hpp)、[wire07_binding_host.cpp](../../tests/wire07_generated_bindings/wire07_binding_host.cpp)、[test_wire07_generated_bindings.cpp](../../tests/wire07_generated_bindings/test_wire07_generated_bindings.cpp)、[binding_gate.py](../../tests/wire07_generated_bindings/binding_gate.py)、[verify.py](../../tests/wire07_generated_bindings/verify.py)）：
   - `binding_gate.py` 增补基线→候选 `size` / `alignment` / `triviallyRelocatable` 校验，遇到 `PlayerHudState` `size=64, align=8 -> size=72, align=16` 立即非零退出（`exit=2`）并保留旧生成文件 SHA-256 零篡改。
   - `AuditGeneratedTableAgainstClassDb` 增补布局校验，运行期探针 `4f`（`layout_rej=1`）在 WASM 真实 daScript + RmlUi 宿主中拒绝错布局并继续运行旧绑定（`306/306` checks、`0` leaks、ASan/UBSan 全 PASS）。
2. **CORE-27 全量脚本契约审计器与回归单测**（[audit_script_bindings.py](../../tests/wire07_generated_bindings/audit_script_bindings.py)、[test_binding_audit.py](../../tests/wire07_generated_bindings/test_binding_audit.py)）：
   - 直接解析实仓 `script_world_api.hpp`、`script_bridge_das.cpp`、`runtime2d_nano_aot_module.das`、`runtime2d_nano_aot_host.cpp.tmpl`、`error.hpp`、`tickets.hpp`、`input_router.hpp`、`runtime_script_world.cpp`、`runtime_presentation_commands.cpp` 与 `tools/binding_generator/*.py`，自动定位全部 23 项宽度/布局/可选/错误码/缺口缺陷并支持 `--strict` CI 门禁。
   - `--self-test` 在仓外临时目录以 1 个补齐后的正例仓（`0 findings`）和 7 项独立负例注入（错布局、64→32 `comboId`、128→64 `EntityUUID` + `Optional` 折叠、`f64→f32` `fixedDt`、缺失 `QueryUiStateFeedback`、错误码枚举漂移、缺失 `SCRIPT_ERR_*`）验证定位精度，并已接入 `verify.py` Stage 2 自动运行。

---

## 6. 遗留认领阻塞与上游解阻合入路线

经 `python -B scripts/agent_claims.py list --legacy` 在 `f82b667` 实测核对，下列上游文件仍由历史 `Review` 认领持有，禁止越权覆盖：

| 遗留认领任务号 | 持有人 | 状态 | 基线与时间 | 占用的 CORE-27 相关路径 |
| --- | --- | --- | --- | --- |
| `C19-1220-memory` | `high20-memory` | `Review` | `d7763f49` · `2026-12-20T02:19:30Z` | `engine/reflection/registry/class_db.hpp`、`engine/reflection/registry/schema_export.cpp`、`engine/reflection/tests/test_schema.cpp` |
| `C19-1220-memory-tool` | `high20-memory` | `Review` | `d7763f49` · `2026-12-20T02:19:35Z` | `tools/binding_generator/export_schema.py`、`tools/binding_generator/tests/test_generator.py` |
| `C14-1220-config` | `high20-lead` | `Review` | `d7763f49` · `2026-12-21T12:33:53Z` | `engine/reflection/verify.py` |
| `C20-1220-nano` | `high20-lead` | `Review` | `d7763f49` · `2026-12-21T12:34:24Z` | `templates/web/runtime2d_nano_aot_host.cpp.tmpl`、`templates/web/runtime2d_nano_aot_module.das` |
| `C20-1220-scripting-retained` | `high20-lead` | `Review` | `d7763f49` · `2026-12-21T12:34:25Z` | `engine/runtime_2d/script_bridge_das.cpp` |
| `C22-1220-boundaries` | `high20-lead` | `Review` | `d7763f49` · `2026-12-21T12:34:35Z` | `engine/runtime_2d/runtime_script_world.cpp` |
| `C22-1220-internal` | `high20-lead` | `Review` | `d7763f49` · `2026-12-21T12:34:40Z` | `engine/runtime_2d/script_world_api.hpp` |

**合入顺序与解阻复测条件**（依 [specs/core-work.md](../../specs/core-work.md) 共享文件顺序 `05 → 06 → 01 → 07 → 09 → 08 → 27 → 28`）：
1. 由集成负责人释放/交接上述历史 `Review` 锁后，按 `CORE-05`（128 位 UUID + 显式命中 `bool`）→ `CORE-06`（空间过滤字段与 `world.scaleX/Y`）→ `CORE-01`（64 位 `ComboId`/`ActionId`）→ `CORE-07`/`09`/`08`（回滚、震动转发、Spine `>UINT32_MAX` 预检及 `PresEffectBurst`/`PresTimeSubscribe`）顺序合入。
2. 轮到 `CORE-27` 时：在 `script_bridge_das.cpp` / `runtime2d_nano_aot_module.das` 补齐 `world_fixed_dt -> double`、`entity_custom` 锁错对齐、`SCRIPT_ERR_*` 29 项命名常量、缺失的 UI 反馈/Camera2D/回执计数/票据校验绑定；在 `engine/reflection/registry/{class_db.hpp,schema_export.cpp}` 与 `tools/binding_generator/{export_schema.py,generate.py,presentation_ops.py}` 补齐布局兼容性检查、`NOVA_ERR_*` 枚举、`StringView` 跨位宽布局断言与双桥签名宽度检查；最后运行 `python -B tests/wire07_generated_bindings/audit_script_bindings.py --repo . --strict`（须 0 缺陷退出 `0`）+ `verify.py` + `tests/reload_dascript/verify_world_bridge.py` + `verify.py` 完成真实调用闭环。

---

## 7. 分项判定与独立复核（十五项检查）

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | :---: | --- |
| 01 功能 | [CORE-27](../../docs/engineering/CORE_ACCEPTANCE.md#core-27)：枚举正式可脚本化接口，核对生成绑定、双桥宽度、可选值、错误码；错布局/截断/漏项可定位，补项后真实调用成功 | `CORE27-R3` 完整枚举 86 方法 + 190 双桥导出并定位 23 项缺陷（P0=8）；`CORE27-R4` WIRE-07 306/306 PASS（含 `layout_rej=1` 与 `audit --self-test` 正/负例全过）；但正式运行时 `script_world_api.hpp` 补项受上游锁阻塞 | **阻塞** | 定位门禁与 WIRE-07 已通过；正式运行时补项与真调用闭环阻塞于 `high20-memory`/`high20-lead` 遗留锁及前置 `CORE-01/05/06/08/09` |
| 02 边界 | 64 位 `ComboId`/`ActionId`、`> UINT32_MAX` 键、128 位 `EntityUUID`、`f64` `fixedDt`、结构体 `size`/`alignment` 边界 | `CORE27-R3` 检出 `W01`–`W07`、`L01`–`L02`；`CORE27-R4` 实测 WIRE-07 `bonus=4294967303 (>2^32)`、i32→u32 `exactTypeGuid`、墓碑重用、错布局 `size=64->72, align=8->16` 全部拒绝 | **失败** | WIRE-07 边界全过，但正式双桥仍存在 64→32 / 128→64 / f64→f32 截断边界缺陷（已路由 `CORE-01/05/08/27`） |
| 03 错误 | 29 项 `ErrorCode`/`ContractError` 对齐、脚本侧可读命名错误码、`Optional` 缺失与错误可区分 | `CORE27-R3` 确认 29 项 C++ 枚举 100% 对齐，但检出 `O01`（`0ul` 三义折叠）、`E01`（0 个 `SCRIPT_ERR_*`）、`E03`（`UnsupportedPlatform=12`）、`P01`（`entity_custom` 锁错分歧） | **失败** | 路由至 `CORE-05/08/27/28`，解阻后同步补齐并复测 |
| 04 恢复 | 构建门禁拒绝错布局/删字段后旧绑定零破坏且可继续执行 | `CORE27-R4`：`binding_gate_reject_wrong_layout` 与 5 项旧负例均非零拒载，`oldBindingsUnchangedAfterRejection=true`；运行态拒绝后旧绑定继续完成 `score: 103->125->338` | **通过** | 已在 WIRE-07 WASM 实测通过；上游解阻补项后复跑 |
| 05 生命周期 | 绑定宿主创建、热重编译拒绝、UI 文档关闭、延后回收与退出清理 | `CORE27-R4`：`WIRE07-04` 6 轮循环 + `CloseDocument` + `CollectDeferredDeletions` + `DestroyContext` + `Shutdown` 零崩溃零残留 | **通过** | 已实测通过 |
| 06 内存 | 退出零堆泄漏 + Emscripten ASan/UBSan 零错误 | `CORE27-R4`：`WIRE07-LEAK active=0 bytes=0`；Emscripten ASan 与 UBSan 在 `schema_tool` 及 `ui_san_probe`（28 checks, 0 leaks）均 PASS | **通过** | 已在 WASM32 + ASan + UBSan 实测通过 |
| 07 并发 | 反射冻结只读与脚本主线程借用（CORE-27 属静态绑定/类型契约，非多线程归并项） | 本轮未运行多线程作业归并 | **未测** | 范围外/待复核确认（归口 `CORE-16` / `CORE-25`） |
| 08 性能 | 绑定调用稳态开销（CORE-27 非性能预算门禁） | 本轮未采集稳态帧性能分布 | **未测** | 范围外/待复核确认（归口 `CORE-20`） |
| 09 跨端 | 解释器 vs NanoAOT 签名/行为对等 + wasm32/x64 布局一致 | `CORE27-R3` 证实 190/190 签名一致，但检出 `P01`（`entity_custom`）、`P02`（空间过滤）、`L01`（`StringView` 12B vs 16B）；`CORE27-R4` 仅实跑 Emscripten wasm32 | **失败** | 双桥行为分歧与 `StringView` 跨位宽布局缺口已定位，待上游解阻后在 Native + WASM 双端复测 |
| 10 正式集成 | `binding_generator` 与 `Runtime2D` 正式脚本宿主接线 | `CORE27-R3` 证实 `generate.py` 仅服务 WIRE-07 反射样例，`script_bridge_das.cpp` / `runtime2d_nano_aot_module.das` 190 接口手工维护且存在 16 项漏绑 | **阻塞** | 受历史 `Review` 锁阻塞，待按 `05→06→01→07→09→08→27→28` 顺序合入 |
| 11 真实制品 | 冻结基线、工具链、生成摘要与 WASM 制品哈希并实跑 | `CORE27-R1`/`R4` 完整记录 `f82b667`、Emscripten `3.1.41-git`、daScript `0.6.6`、RmlUi `6.1`、4 份生成产物与 2 份 WASM 二进制 SHA-256 及链接图审计（0 FreeType/LunaSVG/rlottie/STL） | **通过** | 已在仓外真实编译并实跑 |
| 12 可观测性 | 每次失败/漂移可精确定位文件、行号、期望 vs 实际及责任包 | `CORE27-R3` 生成结构化 JSON `%TEMP%\nova-core-27\audit_report.json`；`CORE27-R4` `BINDING_GATE_FIRST_INCOMPATIBLE` 与 `layout_rej=1` 精确定位首错 | **通过** | 已完整归档 |
| 13 自动化回归 | `verify.py`、`test_binding_audit.py`、`check_docs.py`、`scripts/test_*.py` | `CORE27-R1` PASS、`CORE27-R3` 3/3 + self-test PASS、`CORE27-R4` PASS（含 14/14 `binding_generator` 单测）、`CORE27-R5` `check_docs.py` 与 `scripts` 单测全 PASS | **通过** | 新增 `audit_script_bindings.py --self-test` 已并入 `verify.py` Stage 2；待上游修复后启用 `--strict` |
| 14 兼容 | ABI/Schema 兼容、ADR-0012 零 STL 扫描、头文件独立编译 | `CORE27-R4` 通过全部 C++/Python 静态 ADR-0012 扫描、`header_standalone -H`、`llvm-nm -C` 零 `das::`/`Rml::`/STL 符号、6 类不兼容 Schema 全部拒载 | **通过** | 上游改动 `script_world_api.hpp` 与双桥时须按 ADR-0030 同代重建并更新协议摘要 |
| 15 独立复核 | 由实现者以外复核人回读证据并复跑门禁 | 待 `@rev-r2-scene` 独立复核 | **未测** | 交由 `@rev-r2-scene` 复核本报告与 `tests/wire07_generated_bindings/` 变更 |

### 独立复核栏

- 复核人：待填（`@rev-r2-scene`）
- 日期：待填
- 复现命令 / 运行号：待填
- 复核意见、分歧与未覆盖范围：待填

---

## 8. 仓级公共门禁实测输出（`CORE27-R5`）

```powershell
python -B scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
python -B -m unittest tests/wire07_generated_bindings/test_binding_audit.py -v
```

```text
$ python -B scripts/check_docs.py
OK 211 documents, 7 PRDs, 32 ADRs, 7 specs, 45 requirements, 45 scenarios, 45 tasks, 12 experiments, 461 execution units
exit=0

$ python -B -m unittest tests/wire07_generated_bindings/test_binding_audit.py -v
Ran 3 tests in 6.756s — OK
PASS audit_script_bindings --self-test (positive=1 negative_layout=1 negative_trunc=3 negative_missing=1 negative_err=2)
exit=0

$ python -B -m unittest discover -s scripts -p "test_*.py"
Ran 122 tests in 25.226s — OK
exit=0
```

---

## 9. Round 5 增量加固交付（生成器/布局门禁与 `schema_evolution` 边界闭合，基线 `670cb16`）

> **Round 5 结论：`生成器与 Schema Evolution 门禁全绿（PASS）；遗留脚本桥与 `export_schema.py` 仍诚实保留阻塞标注`**
> 在基线 `670cb16` 下，严守独占 8 文件写集（`tools/binding_generator/{generate.py,presentation_ops.py,verify_generated.py,tests/test_presentation_ops.py}`、`engine/reflection/registry/schema_evolution.{hpp,cpp}`、`engine/reflection/tests/test_schema_evolution.cpp`、`reports/core/CORE-27.md`，零触碰任何遗留认领文件），完成以下两项实质修复与仓外实测验证，全仓 `audit_script_bindings.py --repo .` 缺陷计数由 `23`（`P0=8, P1=11, P2=4`）降至 **`21`（`P0=8, P1=9, P2=4`）**（闭合原 `CORE27-L01` `StringView` 跨位宽布局断言缺口与 `CORE27-G02` `presentation_ops.py` 签名/操作码对等缺口；其余 21 项均位于遗留 `Review` 认领路径，保持诚实记录）。

### 9.1 落地改动摘要（严格 ADR-0012 零 STL）

1. **`tools/binding_generator/` 布局与门禁闭合**：
   - [generate.py](../../tools/binding_generator/generate.py)：为 `NovaStringView`（C99 静态数组断言）与 `nova::generated::das_bindings::StringView`（C++20 `static_assert(sizeof/alignof/offsetof)`）补齐跨位宽 ABI 布局断言（`12 B / align 4` wasm32 vs `16 B / align 8` x64，关闭原 `CORE27-L01`）；新增 `validate_type_layouts`（拦截非对齐倍数 `size % alignment != 0`）、`check_schema_layout_and_compatibility`（包装 `export_schema.check_schema_compatibility` 并强制拦截 `size`/`alignment`/`triviallyRelocatable` 漂移）与 CLI `--baseline` fail-closed 拒载。
   - [verify_generated.py](../../tools/binding_generator/verify_generated.py)：新增 `verify_string_view_layout_assertions` 静态检查与缺失断言负例自检，并在 C99/C++20/联合编译探针中实测 `NovaStringView` 与 `StringView` 的 `sizeof`/`alignof`/`offsetof` 跨端一致（`clang`/`clang++` x64 验证 16B/8B，`emcc`/`em++` wasm32 验证 12B/4B）。
   - [presentation_ops.py](../../tools/binding_generator/presentation_ops.py)：保持冻结协议摘要 `9eabd05317606873d338d3a975e02adbfaa2e9566dea56cde54f330eb5653ae3` 不变；新增 fail-closed `validate_protocol_table`（拦截缺口/重复/非连续操作码、重复 `cppEnum`/`dasFn`/字段名、未知类型/家族/域、非法容量与错误码表）；加固 `verify_repo_parity` 逐项核对 `ScriptUnifiedOpCode`（1..64）、`ErrorCode`/`ContractError`（0..28）、重复符号/常量及解释桥 vs NanoAOT 190 项参数与返回类型签名对等（关闭原 `CORE27-G02`）；新增 `audit_bridge_width_truncations` 与 CLI `--strict-widths` 捕获 C++/双桥标量宽度截断。
   - [test_presentation_ops.py](../../tools/binding_generator/tests/test_presentation_ops.py)：新增 4 组完整单测（`presentation_ops` 单元由 4 扩至 8，`tools/binding_generator/tests` 总计 **18/18 OK**），覆盖协议表负例、合成仓操作码/签名/错误码/重复符号漂移、`audit_bridge_width_truncations` 正负例、`StringView` 12B/16B 断言与 `generate.py --baseline` 错布局拒载。
2. **`engine/reflection/registry/schema_evolution.{hpp,cpp}` 与 `test_schema_evolution.cpp` 边界加固（零 STL、零泄漏）**：
   - [schema_evolution.hpp](../../engine/reflection/registry/schema_evolution.hpp) / [schema_evolution.cpp](../../engine/reflection/registry/schema_evolution.cpp)：新增 `kMaxSchemaFieldNameLength`（128）、`kMaxSchemaJsonBytes`（4 MiB）、`kExactTypeGuidInt8..Float64`、`IsNarrowingExactTypeChange` / `IsNarrowingPropertyTypeChange`（识别 `u64->u32`、`i64->i32`、`f64->f32`、`u64->i64`、`i32->u32`、`f64->i64` 等同 `VariantType` 宽度缩窄为 `PropertyTypeNarrowed`）、`SchemaChangeKind::PropertyAliasCycle`/`PropertyInvalidName`、`ValidateSchemaEvolutionName`、`ValidateTypeAliasesAndNames`、跨版本别名/重命名环（2 环/3 环/跨字段别名劫持，所有策略下均判 `Breaking` + `ErrorCode::CyclicDependency`）、`PropertyBag` 空/超长/控制字符名防线、`MigrateRecord` 版本降级/零版本拒载，以及 `ImportSchemaForEvolution`（零分配 O(N) 预扫描 NUL/未转义控制字符/截断不配平括号与引号 + 暂存 `ClassDB` 导入 + 名称/别名校验，任何失败均保持目标 `ClassDB` 零修改、零泄漏）。
   - [test_schema_evolution.cpp](../../engine/reflection/tests/test_schema_evolution.cpp)：新增 4 组零 STL 回归用例（`C19-EVOL-06` 15 checks 重复别名环与自别名、`C19-EVOL-07` 18 checks 空/超长/NUL 名称、`C19-EVOL-08` 28 checks 版本降级与 `u64->u32`/`f64->f32` 缩窄、`C19-EVOL-09` 107 checks 全前缀截断与损坏 JSON 导入），全量 `TestAllocator::ActiveBlocks() == 0`。

### 9.2 Round 5 仓外复测记录（`%TEMP%\nova-r5-core27`）

| 运行号 | 目的 | 实际命令 | 退出码 | 实测结果 |
| --- | --- | --- | :---: | --- |
| `CORE27-R5-1` | `engine/reflection` 双端（MSVC x64 Release + Emscripten wasm32）全量回归 + `verify_generated`（`clang,emcc` / `clang++,em++`）+ `binding_generator` 单测 + `check_docs.py` | `. C:\nv41sdk\env.ps1; cmd /c "\"D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat\" >nul && python -B engine/reflection/verify.py --output \"%TEMP%\nova-r5-core27\reflection\""` | `0` | **`RESULT PASS`**：`nova_reflection_tests` MSVC x64 与 wasm32 逐字节一致 **`cases=24 checks=1008 failures=0`**（`C19-EVOL-01..09` 共 324 checks，0 泄漏）；`nova_extension_tests` 双端一致 `cases=12 checks=768 failures=0`；`verify_generated` 4 编译器（`clang`/`emcc`/`clang++`/`em++`）全 PASS；`binding_generator/tests` **`18/18 OK`**；`check_docs.py` exit 0（0 STL 违规） |
| `CORE27-R5-2` | WIRE-07 端到端实跑（wasm32 + daScript `0.6.6` + RmlUi `6.1` + ASan + UBSan + 18 项生成器单测） | `. C:\nv41sdk\env.ps1; if (-not (Test-Path "$env:RMLUI_SOURCE_DIR\CMakeLists.txt")) { $env:RMLUI_SOURCE_DIR = "C:\AA\.temp\NovaEngine\deps\rmlui-58c75153" }; python -B tests/wire07_generated_bindings/verify.py --output "$env:TEMP\nova-r5-core27\w07"` | `0` | **`PASS`** `checks=306 failures=0 leaks=0 overall_hash=90c3a12502dcf83b schema_sha256=71482505058517ab`；ASan/UBSan 双探针全 PASS（28 checks, 0 leaks）；`binding_generator` 18/18 OK；新生成 `engine_c_api.h` SHA-256 `76f07bb8ca080a2e6cd6e04b36357fed4043fb6b52d0458526266ebef1b8534a`、`das_bindings.hpp` SHA-256 `7ca2d22d3949e155a4d2813ee578fe4a7301bffd76687abd73e8c391627fa80b`；WASM 制品 `28,658,755 B` SHA-256 `a4f08657cf357618d761108b3b6145dc8cef3d3808ddaa54f62e116ae1e697d8` |
| `CORE27-R5-3` | 审计器单测 + 实仓全量复审 + 文档与脚本门禁 | `python -B -m unittest tests/wire07_generated_bindings/test_binding_audit.py -v; python -B tests/wire07_generated_bindings/audit_script_bindings.py --repo . --json-out "$env:TEMP\nova-r5-core27\audit_r5.json"; python -B scripts/check_docs.py; python -B -m unittest discover -s scripts -p "test_*.py"` | `0` | `test_binding_audit.py` **3/3 OK**；实仓审计 `findings=21 (P0=8, P1=9, P2=4)`（原 `L01`/`G02` 已关闭，其余 21 项均属遗留认领脚本桥/`export_schema.py` 阻塞）；`check_docs.py` 与 `scripts` 单测全 PASS |

### 9.3 仍保留的遗留阻塞项（诚实标注，未越权修改）

- `engine/runtime_2d/{script_world_api.hpp,script_bridge_das.cpp,runtime_script_world.cpp}`、`templates/web/{runtime2d_nano_aot_module.das,runtime2d_nano_aot_host.cpp.tmpl}`（`high20-lead` 遗留 `Review` 锁）：16 项缺失 `IScriptWorldContext` 绑定、0 个 `SCRIPT_ERR_*` 常量、双桥标量宽度截断（`comboId`/`ActionId` 64→32、`EntityUUID` 128→64、`fixedDt` f64→f32）及 `entity_custom` / 空间过滤双桥行为分歧仍待解阻按 `05→06→01→07→09→08→27→28` 顺序合入。
- `tools/binding_generator/export_schema.py`、`engine/reflection/registry/{class_db.hpp,schema_export.cpp}`（`high20-memory` 遗留 `Review` 锁）：`export_schema.py::check_schema_compatibility` 本体布局检查待解阻同步合入（已先由 `generate.py::check_schema_layout_and_compatibility` / `--baseline` 与 `tests/wire07_generated_bindings/binding_gate.py` 闭合）。

---

## 10. Round 19 增量闭合交付（`R19-CORE27-BIND`：Reflection / Schema / `export_schema.py` / Audit 全量闭合，基线 `09c7af2`）

> **Round 19 结论：`Reflection / Schema / Export / WIRE-07 / Audit 范围全部闭合（PASS，LAYOUT_MISMATCH=0）；跨任务 Runtime2D/脚本桥剩余项已按 R19 归属精确拆分标注`**
> 在基线 `09c7af2`（Wave A 合并后，含 `CORE-05` `42fc2c3` 与 `CORE-07` `7be5d56`/`be0f9b9`）下，严守批准的 11 文件独占写集（`engine/reflection/registry/{class_db.hpp,schema_export.cpp,schema_evolution.hpp,schema_evolution.cpp}`、`engine/reflection/tests/{test_schema.cpp,test_schema_evolution.cpp}`、`tools/binding_generator/export_schema.py`、`tests/wire07_generated_bindings/{audit_script_bindings.py,test_binding_audit.py}`、`reports/core/CORE-27.md`），彻底闭合原 `CORE27-L02`（Reflection C++ + `export_schema.py` 布局门禁）、启用 `CompatibilityIssue::Kind::PropertyTypeNarrowed` 窄化诊断、修复 `ImportApiSchemaJson` `\u0000`/孤立代理项漏洞，并在不削弱任何实测检查的前提下将 `audit_script_bindings.py` / `test_binding_audit.py` 与 Wave A 基线（197/197 双桥函数、CORE-05 128 位 UUID、CORE-07 回滚）精确对齐。实仓 `LAYOUT_MISMATCH` 归 **`0`**，总缺陷数由原 `23`（`P0=8, P1=11, P2=4`）降至 **`20`（`P0=6, P1=8, P2=6`）**，且全部剩余 20 项均位于其它 R19 任务或跨领域脚本桥/生成器扩展范围，无一遗漏。

### 10.1 落地改动摘要（严格 ADR-0012 零 STL、零 ABI 破坏）

1. **Reflection C++ 布局与类型窄化门禁闭合**（[class_db.hpp](../../engine/reflection/registry/class_db.hpp)、[schema_export.cpp](../../engine/reflection/registry/schema_export.cpp)、[schema_evolution.hpp](../../engine/reflection/registry/schema_evolution.hpp)、[schema_evolution.cpp](../../engine/reflection/registry/schema_evolution.cpp)）：
   - `CompatibilityIssue::Kind` 末尾追加 `TypeLayoutIncompatible`（`uint8_t` 枚举值追加，零 ABI 破坏）；`ClassDB` 新增非虚成员 `CheckLayoutCompatibilityWith(const ClassDB& baseline, CompatibilityIssue& outFirstIssue)`（零数据成员变更，严格拦截任何 `size`/`alignment`/`isTriviallyRelocatable` 漂移与 `size % alignment != 0`）。
   - `ClassDB::CheckCompatibilityDetailed` 补齐具体布局检查（同版本 `size`/`alignment`/`isTriviallyRelocatable` 变更、跨版本 `alignment` 变更/`size` 缩减/`isTriviallyRelocatable` 退化及 `size % alignment != 0` 全部 fail-closed 拒载，同时兼容带版本号递增的合法增补扩容），并接入 `IsNarrowingPropertyTypeChange` 真实发出 `CompatibilityIssue::Kind::PropertyTypeNarrowed`（区分 `u64->u32`、`f64->f32`、`Int64->Bool` 等宽度窄化与普通类型变更）。
   - `ClassDB::ImportApiSchemaJson` 的 `JsonCursor::ParseString` 加固 Unicode 转义解析：拒绝 `\u0000` 嵌入 NUL 及未配对高/低 UTF-16 代理项（`0xD800..0xDFFF`），并正确解码合法代理对（如 `\uD83D\uDE80` -> `U+1F680`）。
   - `SchemaChangeKind` 末尾追加 `TypeLayoutChanged`，`CompareSingleType` 同步检出 `size % alignment != 0`（`InvalidAlignment` / 始终 `Breaking`）与具体布局漂移（同版本变更始终 `Breaking`；跨大版本变更在 `StrictBackward`/`StrictAliasRequired` 下 `Breaking`，在 `AllowMajorBreaking` + 主版本递增下判 `CompatibleWithMigration`）。
2. **`export_schema.py` 本体布局门禁闭合**（[export_schema.py](../../tools/binding_generator/export_schema.py)）：
   - 设置 `sys.dont_write_bytecode = True`（0 `__pycache__`）。
   - `check_schema_compatibility` 补齐 `size % alignment != 0` 与基线→候选 `size` / `alignment` / `triviallyRelocatable` 布局一致性检查，彻底关闭原 `CORE27-L01`/`CORE27-L02` 缺陷（零残留 `LAYOUT_MISMATCH`）。
3. **测试扩展与审计器对齐**（[test_schema.cpp](../../engine/reflection/tests/test_schema.cpp)、[test_schema_evolution.cpp](../../engine/reflection/tests/test_schema_evolution.cpp)、[audit_script_bindings.py](../../tests/wire07_generated_bindings/audit_script_bindings.py)、[test_binding_audit.py](../../tests/wire07_generated_bindings/test_binding_audit.py)）：
   - `test_schema.cpp` 新增 `GEN-03`：覆盖 `size % alignment != 0`、同版本/跨版本四轴布局漂移、合法增补扩容与严格 `CheckLayoutCompatibilityWith` 分流、`PropertyTypeNarrowed` 标量/变体窄化诊断、`\u0000`/孤立代理项拒载与合法代理对往返解码，0 堆泄漏。
   - `test_schema_evolution.cpp` 新增 `C19-EVOL-10`：覆盖 `TypeLayoutChanged` 在三种 `CompatibilityPolicy` 下的分类、`size % alignment != 0` 拒载、`FormatSchemaDiffJson` 确定性及 `BuildMigrationDescriptor` 拦截，0 堆泄漏。
   - `audit_script_bindings.py` 新增对 C++ `schema_export.cpp`（`CheckCompatibilityDetailed` + `CheckLayoutCompatibilityWith`）与 `schema_evolution.cpp`（`CompareSingleType`）布局门禁的静态审计（`--self-test` 扩至 4 组布局负例），并按实仓代码精确对齐 Wave A `CORE-05`（197/197 函数、128 位 `world_find_nearest_entity_uuid` + 6 个访问器闭合 P0，遗留 `world_find_nearest_entity` 包装器诚实保留为 P2）与 `CORE-07`（`kernel.cpp` `prevTimeScale` 回滚）；`test_binding_audit.py` 扩至 **11/11 OK**。

### 10.2 Round 19 仓外实测记录（`D:\nova-tmp\r19-core27-bind`，验收后已清理）

| 运行号 | 目标 | 实际命令 | 退出码 | 实测结果 |
| --- | --- | --- | :---: | --- |
| `CORE27-R19-1` | Reflection 双端（MSVC x64 Release + Emscripten wasm32）+ C99 扩展 + `verify_generated` + `binding_generator` 单测 + `check_docs` | `. C:\nv41sdk\env.ps1; cmd /c '"D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat" >nul && python -B engine/reflection/verify.py --output D:\nova-tmp\r19-core27-bind\refl'` | `0` | **`RESULT PASS`**：`nova_reflection_tests` MSVC x64 与 wasm32 逐字节一致 **`cases=30 checks=1715 failures=0`**（含新增 `GEN-03` 与 `C19-EVOL-10`，0 泄漏）；`nova_extension_tests` 双端一致 `cases=12 checks=1005 failures=0`；`verify_generated` 4 编译器（`clang`/`emcc`/`clang++`/`em++`）全 PASS；`binding_generator/tests` **`18/18 OK`**；`check_docs.py` exit `0` |
| `CORE27-R19-2` | WIRE-07 端到端实跑（wasm32 + daScript `0.6.6` + RmlUi `6.1` + ASan + UBSan + 错布局门禁 + 审计自测） | `. C:\nv41sdk\env.ps1; if (-not (Test-Path "$env:RMLUI_SOURCE_DIR\CMakeLists.txt")) { $env:RMLUI_SOURCE_DIR = "C:\AA\.temp\NovaEngine\deps\rmlui-58c75153" }; cmd /c '"D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat" >nul && python -B tests/wire07_generated_bindings/verify.py --output D:\nova-tmp\r19-core27-bind\w07'` | `0` | **`PASS`** `wasm deterministic=1 checks=376 failures=0 leaks=0 overall_hash=2f122ad286c378af schema_sha256=71482505058517ab`；`binding_gate_reject_wrong_layout` 与 `core27_binding_audit_selftest` PASS；ASan/UBSan 双目标全 PASS；`binding_generator` 18/18 OK |
| `CORE27-R19-3` | Reflection 属性与压力回归（WASM Release + UBSan + ASan，64 次随机置乱） | `. C:\nv41sdk\env.ps1; cmd /c '"D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat" >nul && python -B tests/harden_reflection/verify.py --output D:\nova-tmp\r19-core27-bind\hr'` | `0` | **`PASS`** `targets=3 checks=9831 shuffles=64 overall_hash=8fcea4ce79348f7f schema_sha256=d9a35a904f5e4050ecf0784df7aa6a19631663928d5483b236240da233d21aa7 leaks=0 identical across all targets`（ASan/UBSan 探针均为 LIVE） |
| `CORE27-R19-4` | CORE-27 审计单测 + 仓级文档检查 | `python -B -m unittest tests/wire07_generated_bindings/test_binding_audit.py -v` 与 `python -B scripts/check_docs.py` | `0` | `test_binding_audit.py` **`11/11 OK`**；`audit_script_bindings.py --self-test` PASS（`positive=1 negative_layout=4 negative_trunc=3 negative_missing=1 negative_err=2 negative_strict_json=6 negative_path=2`）；`check_docs.py` `OK 211 documents ...` |

### 10.3 `09c7af2` 实仓 20 项剩余发现精确责任拆分（零遗漏、零美化）

经 `audit_script_bindings.py --repo .` 复测：`IScriptWorldContext=86`、`interp=197 / nano=197`、`consts=32/32`、`errorEnumsAligned=True (29)`、`coverage(ok=47, defect=14, missing=16, cppHandle=6, plumbing=3)`、`LAYOUT_MISMATCH=0`、`findings=20 (P0=6, P1=8, P2=6)`。全部 20 项均位于其它 R19 任务或跨领域脚本桥/生成器写集内：

| 归属任务 / 路径 | 对应发现编号与严重度 | 摘要 |
| --- | --- | --- |
| `r19-core01-e2e` / `CORE-01` (`script_world_api.hpp`, `runtime_script_world.cpp`, 双桥) | `W01` (P0), `W02` (P0), `M01` (P1) | `ConsumeBufferedAction` / `HasComboMatch` 64→32 位 `ActionId`/`ComboId` 截断及 6 项输入/组合枚举缺失 |
| `r19-core06-22-spat` + `r19-core08-28-scr` / `CORE-06` (`runtime2d_nano_aot_*`) | `P01` (P0) | NanoAOT `WorldEntitySnapshot` 缺 `active` / `layerMask` 过滤 |
| `r19-core08-28-scr` / `CORE-08` & `CORE-28` (`script_world_api.hpp`, `script_bridge_das.cpp`, `runtime2d_nano_aot_*`, `runtime_presentation_commands.cpp`) | `E01` (P0), `W03` (P0), `P02` (P1), `W04` (P1), `E04` (P2) | `PresEffectBurst`/`PresTimeSubscribe` 提交返回 `UnsupportedPlatform(12)`、`PresSpine*` 阶段预检缺 `>UINT32_MAX`、`entity_custom(slot>=4)` 锁错分歧、`world_fixed_dt` `f64→f32`、`faultCode` 7 桶压缩 |
| `r19-core09-haptics` / `CORE-09` (`runtime_script_world.cpp`, `runtime_app.cpp`) | `E02` (P0) | `TriggerHapticsPulse` 提交计数未转发 `TriggerGamepadHaptics` |
| 跨领域待排期脚本桥与 `generate.py` 扩展（非本任务写集） | `E03` (P1), `G01` (P1), `M02`–`M04` (P1), `O01`/`O02`/`W05`/`W06`/`W07` (P2) | 双桥缺 29 项 `SCRIPT_ERR_*` 命名常量、`generate.py` 缺 `NOVA_ERR_*`/`EntityUUID`/`Optional<T>`、UI 反馈/Camera2D/回执计数/票据校验等 10 项 `IScriptWorldContext` 绑定缺失，以及 5 项 P2 遗留兼容包装器（含 `CORE-05` 遗留 `world_find_nearest_entity`、遗留 `Runtime2DStepCtx`、回执 `NotFound`/`slot`） |

---

## 11. Round 20–21 最终闭合交付（`R21-CORE27-AUDIT-SYNC`：`CORE-27 -> Done`，基线 `306b65d`）

> **Round 20–21 最终结论：`CORE-27 -> Done`（PASS，`50/50` 全量闭环；实仓 `P0=0, P1=0, LAYOUT_MISMATCH=0, MISSING_API=0, BRIDGE_PARITY_DRIFT=0, GENERATOR_GAP=0`）**
> 在基线 `306b65d` 下，所有跨领域前置与上游修复已合入 `main`：
> - `0f861e0`：`runtime_presentation_commands.cpp` 事务化接入 `PresEffectBurst` 与 `PresTimeSubscribe` 提交处理（关闭原 `CORE27-E01`/`E03` P0）。
> - `006bbb4`：双桥同步扩至 **`282/282` 导出函数**与 **`61/61` 命名常量**（含全部 29 项 `SCRIPT_ERR_*` 覆盖 `ContractError 0..28`）；闭合 64 位 `ActionId`/`ComboId` 缓冲与连招、`double` 精度 `world_fixed_dt`、`entity_custom` 双桥锁错一致、NanoAOT 空间过滤 `active`/`layerMask`、全量 `M01`–`M04`（输入/连招枚举、UI 反馈、Camera2D 配置/快照、活跃回执计数、异步票据代次校验、过滤与无界 128 位最近实体、Spine mix/eventVFX/events、`entity_world_scale_x/y`），并新增 `pres_receipt_exists`（闭合 `O01`）及 `pres_receipt_handle_kind` + `pres_receipt_handle_generation`（闭合 `W05`）。
> - `5f925c7`：`tools/binding_generator/generate.py` 输出 `NovaErrorCode`（`NOVA_ERR_*`）、128 位 `NovaEntityUuid` 与 `Optional<T>` ABI 类型（关闭原 `CORE27-G01` P1）。

### 11.1 `R21-CORE27-AUDIT-SYNC` 审计同步改动（严格 3 文件独占写集，零削弱检查）

1. [tests/wire07_generated_bindings/audit_script_bindings.py](../../tests/wire07_generated_bindings/audit_script_bindings.py)：
   - 移除 `_METHOD_META` 中全部过时硬编码 `MISSING` 标记，为全部 `90` 个 `IScriptWorldContext` 公开方法（含 `M01`–`M04`、无界 `FindNearestEntity(origin, filter)`、4 项 Spine 方法与 `entity_world_scale_x/y`）建立完整双桥期望符号映射，并按实仓解析的 `interp_fns` 与 `nano_fns` 集合**动态校验**：任一符号在 `script_bridge_das.cpp` 或 `runtime2d_nano_aot_module.das` 任一侧缺失均立即发出 `P1 MISSING_API`。
   - 对 `O01`（`pres_receipt_exists -> bool`）与 `W05`（`pres_receipt_handle_kind -> uint` + `pres_receipt_handle_generation -> uint`）改为双桥动态检验：任一桥缺失即发出 `OPTIONAL_AMBIGUITY` / `WIDTH_TRUNCATION`；同时加固 `SCRIPT_ERR_*` 计数校验（要求双桥覆盖全部 `29` 项错误码）及 `generate.py` `Optional<T>` 检查。
   - 全量覆盖矩阵 `coverageBoundOk` / `coverageBoundDefect` 全部改为动态判定；保留全部 4 项诚实遗留兼容 `P2` 备注（`Runtime2DStepCtx` 有符号遗留接口、`faultCode` 遗留 7 桶、`world_find_nearest_entity` 遗留 64 位/0ul 包装器）；`--self-test` 扩充至 `positive=2, negative_layout=4, negative_trunc=4, negative_missing=2, negative_err=2, negative_strict_json=6, negative_path=2`（覆盖 M01/M03/O01/W05 合成负例与正例）。
2. [tests/wire07_generated_bindings/test_binding_audit.py](../../tests/wire07_generated_bindings/test_binding_audit.py)：
   - 新增 `test_dynamic_m01_m04_and_receipt_o01_w05_regression_detection`，验证在单桥缺失 `M01`–`M04`（含 `entity_world_scale_x/y`、Spine 事件与无界最近实体）或单桥缺失 `pres_receipt_exists`/`pres_receipt_handle_kind`/`pres_receipt_handle_generation` 时精准触发对应缺陷。
   - 更新实仓断言为基线 `306b65d` 最终闭环指标：`iscriptWorldPublicMethods == 90`、`interpAddExternCount == 282`、`nanoDefPublicCount == 282`、`interpConstantCount == 61`、`nanoConstantCount == 61`、`errorEnumsAligned == True`、`errorCodeEnumCount == 29`、`coverageBoundOk == 81`、`coverageBoundDefect == 0`、`coverageMissing == 0`、`P0 == 0`、`P1 == 0`、`P2 == 4`、`LAYOUT_MISMATCH == 0`、`MISSING_API == 0`、`BRIDGE_PARITY_DRIFT == 0`、`GENERATOR_GAP == 0`。

### 11.2 Round 21 实测回归记录（仓外临时目录 `D:\nova-tmp\r21-core27-audit-sync` 已验证后删除）

| 运行号 | 目标 | 实际命令 | 退出码 | 实测结果 |
| --- | --- | --- | :---: | --- |
| `CORE27-R21-1` | 实仓全量契约审计 + 自测 | `python -B tests/wire07_generated_bindings/audit_script_bindings.py --repo .` 与 `--self-test` | `0` | `IScriptWorldContext=90 methods \| interp=282 nano=282 \| consts=61/61 \| errorEnumsAligned=True (29) \| coverage(ok=81, defect=0, missing=0, cppHandle=6, plumbing=3) \| findings=4 (P0=0, P1=0, P2=4)`；`--self-test` PASS（`positive=2 negative_layout=4 negative_trunc=4 negative_missing=2 negative_err=2 negative_strict_json=6 negative_path=2`） |
| `CORE27-R21-2` | CORE-27 审计器单元测试 | `python -B -m unittest tests/wire07_generated_bindings/test_binding_audit.py -v` | `0` | **`Ran 12 tests — OK`**（含单桥 M01–M04/O01/W05 回归测试与零 `__pycache__` 检查） |
| `CORE27-R21-3` | WIRE-07 端到端全量回归（wasm32 + daScript `0.6.6` + RmlUi `6.1` + ASan + UBSan + 错布局门禁 + 审计自测） | `. C:\nv41sdk\env.ps1; $env:RMLUI_SOURCE_DIR="C:/AA/.temp/NovaEngine/deps/rmlui-58c75153"; cmd /c '"D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat" >nul && python -B tests/wire07_generated_bindings/verify.py --output D:\nova-tmp\r21-core27-audit-sync\w07'` | `0` | **`PASS`** `wasm deterministic=1 checks=376 failures=0 leaks=0 overall_hash=2f122ad286c378af schema_sha256=71482505058517ab`；ASan/UBSan 双目标、`binding_gate_reject_wrong_layout`、`core27_binding_audit_selftest` 与 `binding_generator_unittests` 全 PASS（耗时 `5m23s`） |
| `CORE27-R21-4` | 仓级文档与脚本门禁 | `python -B scripts/check_docs.py` 与 `python -B -m unittest discover -s scripts -p "test_*.py"` | `0` | `check_docs.py` **`OK 211 documents, 7 PRDs, 32 ADRs, 7 specs, 45 requirements, 45 scenarios, 45 tasks, 12 experiments, 461 execution units`**；`scripts` 单测 **`Ran 176 tests — OK`**；0 `__pycache__`，0 `git diff --check` 告警 |

### 11.3 `306b65d` 保留的 4 项诚实遗留兼容 `P2` 备注（无 `P0`/`P1` 残留）

| 编号 | 严重度 | 类别 | 符号 | 说明（均已有正式无损替代 API，保留以维持旧脚本二进制/源码向后兼容） |
| --- | :---: | --- | --- | --- |
| `CORE27-E01` | `P2` | `ERROR_CODE_GAP` | `Runtime2DWorldCtx::faultCode` / `contract_err_to_legacy_fault` | 遗留 7 桶故障码兼容镜像；正式路径通过 `first_error_code()` 与 29 项 `SCRIPT_ERR_*` 无损传递完整 `ContractError 0..28`。 |
| `CORE27-O01` | `P2` | `OPTIONAL_AMBIGUITY` | `world_find_nearest_entity`（遗留包装器） | 遗留 0ul 哨兵包装器；正式路径通过 `world_find_nearest_entity_uuid` / `world_find_nearest_entity_filtered_uuid` + `world_nearest_entity_hit` 显式区分命中/未命中/锁错。 |
| `CORE27-W01` | `P2` | `WIDTH_TRUNCATION` | 遗留 `Runtime2DStepCtx`：`sim_tick` / `level_id` / `get_field` / `set_field` | 过渡期有符号旧接口；正式 `Runtime2DWorldCtx` 已全面采用无符号 `uint64`/`uint`。 |
| `CORE27-W02` | `P2` | `WIDTH_TRUNCATION` | `world_find_nearest_entity`（遗留包装器） | 遗留仅返回 `uuid.low`；正式路径通过 `world_find_nearest_entity_uuid` + `world_nearest_entity_uuid_hi/lo/world_key` 返回完整 128 位 `EntityUUID`。 |
