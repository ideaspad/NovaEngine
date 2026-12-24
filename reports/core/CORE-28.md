# CORE-28 证据记录：解释执行与 NanoAOT 逐步差分验证、U1–U4 分歧全面闭环与故意注入首步定位

依据 [任务证据模板](../../docs/templates/EVIDENCE.md)、[验收矩阵 CORE-28](../../docs/engineering/CORE_ACCEPTANCE.md#core-28)、[研发交付与验收标准](../../docs/engineering/DEFINITION_OF_DONE.md) 与 [总纲 §4.1 / §5](../../docs/architecture.md) 编制。本报告承接 [CORE-05](CORE-05.md)、[CORE-06](CORE-06.md) 与 [CORE-27](CORE-27.md)，完整保留基线 `b5680c0` 审计记录，并交付 **Round 19（`R19-CORE08-28-SCR`）全部 4 项实时双 VM 分歧（`U1`–`U4`）与 `512/513` 容量上限分歧及回执句柄校验一致性修复、仓内差分回归扩展与仓外真双 VM 故意注入/干净轨迹 100% 对等闭环证据**。

> **总体结论：`Done（Round 19 R19-CORE08-28-SCR 全量通过，U1–U4 与 513 容量/回执分歧全面关闭）`**
> 1. **全部 4 项实时双 VM 分歧（`DIV-28-01..04` / `U1`–`U4`）+ `512/513` 容量与回执有效性全部修复**：
>    - **`U1`（`DIV-28-01` / `CORE27-P01`）**：修复 [script_bridge_das.cpp](../../engine/runtime_2d/script_bridge_das.cpp) `EntityCustomFn`，当 `slot >= 4u` 时不再静默返回 `0`，与 NanoAOT 一致调用 `LatchBridgeFirstError(ctx, ContractError::InvalidArgument, ...)` 锁存首错并中止整步；
>    - **`U2`（`DIV-28-02` / `DIV-06-01`）**：在 [script_world_api.hpp](../../engine/runtime_2d/script_world_api.hpp) `ScriptEntitySnapshot` 尾部追加 `bool active = true`（已与 `@r19-core06-22-spat` `2aa5c26` 锁定完全一致字段契约），并在 [runtime2d_nano_aot_module.das](../../templates/web/runtime2d_nano_aot_module.das) / [runtime2d_nano_aot_host.cpp.tmpl](../../templates/web/runtime2d_nano_aot_host.cpp.tmpl) 快照与全部空间查询中严格过滤 `active == 0u`，同步提供 `entity_active`；
>    - **`U3`（`DIV-28-03` / `DIV-06-02`）**：追加 `uint32_t layerMask = 1u`，在双桥及 NanoAOT `entity_passes_spatial_filter` 中统一过滤 `layerMask == 0u`（以及显式层掩码过滤），同步暴露 `entity_layer_mask`、`world_query_count_in_rect_filtered`、`world_query_count_in_radius_filtered`、`world_find_nearest_entity_filtered`（双桥 222/222 函数 1:1 对等）；
>    - **`U4`（`DIV-28-04` / `DIV-06-03`）**：追加 `bool hasWorldAabb = false; double aabbMinX/Y/MaxX/Y = 0.0;`，双桥与 NanoAOT 在 `hasWorldAabb` 为真时直接采用权威非对称世界 AABB（支持偏心精灵与裸点实体），仅在缺失时退回中心+宽高对称盒；
>    - **容量与回执一致性加固**：将 `Runtime2DWorldCtx::entities` 由 `512` 提升至 `1024`（`PopulateWorldCtx` 使用 `FixedArrayLen(wctx.entities)`），打破 `512/513` 容量悬崖；`PopulateWorldCtx` 对齐 `DasScriptHost2D::PresReceiptHandleFn`，先校验 `rcpt.resultHandle.IsValid()` 再填充回执 `resultHandle`/`playGeneration`。
> 2. **仓内差分回归 + 仓外真双 VM（daScript 0.6.6 解释器 vs Standalone NanoAOT）Phase A/B/C 全部通过**：
>    - 仓内扩展 [mock_script_world.hpp](../../tests/reload_dascript/mock_script_world.hpp)、[test_world_bridge_contract.cpp](../../tests/reload_dascript/test_world_bridge_contract.cpp)、[test_nano_field_contract.cpp](../../tests/reload_dascript/test_nano_field_contract.cpp)、[test_world_modes.cpp](../../tests/reload_dascript/test_world_modes.cpp) 与 [presentation_ops.py](../../tools/binding_generator/presentation_ops.py)；
>    - 仓外真双 VM 差分（`CORE28-R19-07`）实测：**Phase A** 在单步 `U4` 注入 1 行差异即精准捕获 `STEP 4` 首分歧（`ui=10311 vs 20311`）；**Phase B/C** 去故障后 `U1`（`slot=4` 锁错）、`U2`（未激活原点）、`U3`（`layerMask=0` + 掩码）、`U4`（偏心精灵 + 裸点）、`513` 实体容量及 `CORE-08` 越界拒绝与组合换装/混合规则/事件 VFX/事件回读 **7/7 步 100% 逐比特一致**，双 VM 各自 2x 重跑确定，零堆泄漏（`HEAP active=0 bytes=0 clean=1`）。
>    - 全量门禁 `presentation_ops.py --verify-repo`、`verify_world_bridge.py`、`verify.py --allow-custom-archives`、LIVE Chrome `dascript_aot/verify.py`、MSVC Release 5 套原生测试、`tools/project_builder` 308 单测与 `check_docs.py` / `scripts` 单测全部退出码 `0`。

---

## Round 19（`R19-CORE08-28-SCR`）闭环实测与分歧清零对照

### R19 运行与复测汇总（基线 `09c7af2`，日期 `2026-12-25`）

| 运行号 | 验证项与精确命令 | 退出码 | 实测关键输出 |
| --- | --- | :---: | --- |
| `CORE28-R19-01` | `python -B tools/binding_generator/presentation_ops.py --verify-repo .` + `python -B -m unittest tools/binding_generator/tests/test_presentation_ops.py -v` | `0` | `PASS presentation_ops_parity ops=64 digest=9eabd05317606873d338d3a975e02adbfaa2e9566dea56cde54f330eb5653ae3`（新增强制守卫 `EntityCustomFn` 锁错、`ScriptEntitySnapshot`/`WorldEntitySnapshot` 空间字段、25 项双桥签名）；`Ran 8 tests — OK` |
| `CORE28-R19-02` | `. C:\nv41sdk\env.ps1; $env:NOVA_TOOLCHAIN_ROOT="C:\nv41sdk"; python -B tests/reload_dascript/verify_world_bridge.py --output D:\nova-tmp\r19-core08-28-scr\wb` | `0` | `PASS API-PARITY functions=222 constants=32`；`PASS ADR-0012-SCAN files=8`；`PASS HEADERS count=11`；`PASS LEGACY-NANO-PRUNING compiled=1`；Release + ASan/UBSan 均 2x 确定：`g14_world_bridge_checks=193 active=0 bytes=0 clean=1`、`PASS CORE08-CORE28-CONTRACTS spine_preflight=1 mix_event=1 spatial_u2_u4=1`、`PASS SCRIPTING-CAPACITY` |
| `CORE28-R19-03` | `. C:\nv41sdk\env.ps1; $env:NOVA_TOOLCHAIN_ROOT="C:\nv41sdk"; python -B tests/reload_dascript/verify.py --output D:\nova-tmp\r19-core08-28-scr\rd --allow-custom-archives` | `0` | `checks=72`、`r2d_host_checks=146`、`ergonomics_checks=536`、`shipping_checks=80`、`PASS SHIPPING-SYMBOL-AUDIT leaked_obj=0 leaked_map=0`、`nano_contract_checks=52`、`world_interp == world_nano` 2x 确定（含 `test_world_modes.cpp` 新增 U2/U3/U4 实体与 `PASS WORLD core08_core28_interp u1_latch=1 u2_u4_filtered=1 spine_oob_rej=1 spine_ergonomics=1`）、`active=0 bytes=0 clean=1` |
| `CORE28-R19-04` | LIVE Chrome: `. C:\nv41sdk\env.ps1; $env:NOVA_TOOLCHAIN_ROOT="C:\nv41sdk"; python -B tests/dascript_aot/verify.py --output D:\nova-tmp\r19-core08-28-scr\aot` | `0` | `PASS E02 daScript AOT Equivalence: WebGL2 Interpreter vs Standalone AOT \| 80 ticks trajectoryHash=2c19039042836046 \| finalScore=165 coins=2 hits=4 \| all 2x5 frames 0-pixel-diff \| perturbed48 delta=1820 px`；`glErrors=0 activeCount=0` |
| `CORE28-R19-05` | MSVC VS 17 2022 x64 Release（`-DRMLUI_SOURCE_DIR=C:/AA/.temp/NovaEngine/deps/rmlui-58c75153 -DNOVA_ENABLE_SPINE=ON -DNOVA_SPINE_VENDOR_DIR=C:/nv41sdk/vendor/spine-runtimes-4.2`） | `0` | `nova_runtime_2d_tests`（`0 failures`）、`nova_wave_integration_tests`（`PASS checks=13035 failures=0 leaks=0`）、`nova_runtime_gameplay_w10_tests`（`ALL PASSED (W10 + W12 + CORE-07, 0 leaks)`）、`nova_runtime_spine_tests` & `nova_runtime_spine_app_tests`（官方 Spine 4.2，0 leaks） |
| `CORE28-R19-06` | `python -B -m unittest discover -s tools/project_builder -p "test_*.py"` | `0` | `Ran 308 tests in 533.818s — OK (skipped=6)` |
| `CORE28-R19-07` | 仓外真双 VM（daScript 0.6.6 解释器 vs Standalone NanoAOT）Phase A/B/C 差分（`D:\nova-tmp\r19-core08-28-scr\diff\run_r19_diff.py`） | `0` | 见下方完整原始输出：`PHASE_A_FAULT_CAUGHT`（`STEP 4` `ui=10311 vs 20311`）+ `PHASE_BC_CLEAN_MATCHED=1`（`U1/U2/U3/U4/513-cap/CORE-08` 7/7 步 100% 逐比特一致，2x 确定，`HEAP active=0 bytes=0 clean=1`） |
| `CORE28-R19-08` | `python -B scripts/check_docs.py` & `python -B -m unittest discover -s scripts -p "test_*.py"` | `0` | 文档与脚本公共门禁全部通过（见第 6 节最新输出） |

#### `CORE28-R19-07` 真双 VM 差分原始实测输出

```text
PHASE_A_FAULT_CAUGHT interp='STEP 4 ok=1 err=0 latch=0 uiCnt=1 ui=10311 pres=0 mix=0 evfx=0' vs nano='STEP 4 ok=1 err=0 latch=0 uiCnt=1 ui=20311 pres=0 mix=0 evfx=0'
PHASE_BC_CLEAN_MATCHED=1 (U1, U2, U3, U4, 513-cap, CORE-08 OOB/composite/mix/eventVFX/events 100% BIT-EXACT)
STEP 1 ok=0 err=1 latch=1 uiCnt=0 ui=0 pres=0 mix=0 evfx=0
STEP 2 ok=1 err=0 latch=0 uiCnt=1 ui=10 pres=0 mix=0 evfx=0
STEP 3 ok=1 err=0 latch=0 uiCnt=1 ui=20303 pres=0 mix=0 evfx=0
STEP 4 ok=1 err=0 latch=0 uiCnt=1 ui=10311 pres=0 mix=0 evfx=0
STEP 5 ok=1 err=0 latch=0 uiCnt=1 ui=514026 pres=0 mix=0 evfx=0
STEP 6 ok=0 err=1 latch=1 uiCnt=0 ui=10311 pres=0 mix=0 evfx=0
STEP 7 ok=1 err=0 latch=0 uiCnt=1 ui=807 pres=2 mix=1 evfx=1
STEP 7 pres0=op29,f3,kB8589934593,kA3 pres1=op28,f3,kB2
HEAP active=0 bytes=0 clean=1
```

#### U1–U4 与伴随分歧清零状态表

| 编号 | 历史分歧（`b5680c0`） | Round 19 修复落点 | 实测结果（`CORE28-R19-02/03/07`） |
| --- | --- | --- | :---: |
| **DIV-28-01 (`U1`)** | `entity_custom(slot=4)` 解释器静默返 0 vs NanoAOT 锁错 | [script_bridge_das.cpp](../../engine/runtime_2d/script_bridge_das.cpp) `EntityCustomFn` 接入 `LatchBridgeFirstError(..., InvalidArgument)` | **CLOSED**（`STEP 1 ok=0 err=1 latch=1 uiCnt=0` 双端一致） |
| **DIV-28-02 (`U2`)** | 未激活原点实体 NanoAOT 假命中 | `ScriptEntitySnapshot::active` + `WorldEntitySnapshot::active` + `entity_passes_spatial_filter` + `r19-core06-22-spat` `ReadEntity` 填充 | **CLOSED**（`STEP 2 ok=1 ui=10` 双端一致排除未激活实体） |
| **DIV-28-03 (`U3`)** | `layerMask=0` 实体 NanoAOT 假命中 | `ScriptEntitySnapshot::layerMask` + `WorldEntitySnapshot::layerMask` + 过滤查询 API 1:1 对等 | **CLOSED**（`STEP 3 ok=1 ui=20303` 双端掩码与零掩码一致） |
| **DIV-28-04 (`U4`)** | 偏心精灵 `Sprite2D` 与裸点 AABB 错位 | `hasWorldAabb` + `aabbMinX/Y/MaxX/Y` 权威边界双桥对齐 + `r19-core06-22-spat` `ReadEntity` 填充 | **CLOSED**（`STEP 4 ok=1 ui=10311` 双端一致；Phase A 故障精确捕获） |
| **512/513 容量 + 回执有效性** | `513` 实体 NanoAOT 超限；裸 `WorldKey` 回执句柄跨桥差异 | `Runtime2DWorldCtx::entities[1024]` + `FixedArrayLen`；`PopulateWorldCtx` 校验 `resultHandle.IsValid()` | **CLOSED**（`STEP 5 ok=1 ui=514026` 双端一致；回执有效性对齐） |

### Round 19 十五项验收检查闭环判定

| 检查号与目标 | 运行号与实测摘要 | 判定 | 说明 |
| --- | --- | :---: | --- |
| 01 功能 | `CORE28-R19-02/03/04/07`：解释器 vs Standalone NanoAOT 逐步 7 维对等、Phase A 故意单步差异精确定位、Phase B/C 干净轨迹及 `U1`–`U4` + 513 + CORE-08 100% 逐比特一致 | **通过** | 全部历史分歧清零 |
| 02 边界 | `CORE28-R19-02/03/07`：`entity_custom(slot=4)`、未激活原点、`layerMask=0`、偏心精灵/裸点、513 实体、越界皮肤键、有效 `WorldKey` 回执边界双端完全一致 | **通过** | 已覆盖所有 U1–U4 与容量边界 |
| 03 错误 | `CORE28-R19-02/03/07`：双桥 `InvalidArgument(1)`、`InvalidState(8)` 与 `FirstErrorLatch` 100% 对等，失败关闭零副作用 | **通过** | 消除 `U1` 锁错分歧 |
| 04 恢复 | `CORE28-R19-03/07`：失败步回滚零副作用，后续有效步双端干净恢复 | **通过** | 含 Wave 11/12 与 U1/CORE-08 恢复 |
| 05 生命周期 | `CORE28-R19-03/04/05`：`on_reset`、实体创建/层级/销毁、热重载拒载续跑、暂停/切关全过 | **通过** | 双端一致 |
| 06 内存 | `CORE28-R19-02/03/04/05/07`：WASM Release、ASan/UBSan、MSVC Release、LIVE Chrome 均 `active=0 bytes=0 clean=1` | **通过** | 零泄漏、零 Sanitizer 诊断 |
| 07 并发 | 脚本步仅在 Owner 线程执行；多线程归并归口 CORE-16 / CORE-25 | **N/A（归 CORE-16/25）** | 范围清晰区分 |
| 08 性能 | 稳态帧耗分布归口 CORE-20 / CORE-50 | **N/A（归 CORE-20/50）** | 非本项门禁 |
| 09 跨端 | `CORE28-R19-02/03/04/05/07`：Emscripten WASM32 Node（解释器 vs Standalone NanoAOT）、LIVE Chrome WebGL2（0 像素差）与 Windows x64 MSVC Release 全过 | **通过** | 已覆盖浏览器 WebGL2 实机跑通 |
| 10 正式集成 | `CORE28-R19-02/03/04/07`：全部修复落地正式仓内源码、NanoAOT 模板与双模式回归套，并经 `r19-core06-22-spat` 锁定 `ReadEntity` 权威空间字段契约 | **通过** | 零仓外替代 |
| 11 真实制品 | `CORE28-R19-03/04/06/07`：真实 `libnova_das_full.a` vs `libnova_das_nano.a`（`SHIPPING-SYMBOL-AUDIT leaked_obj=0 leaked_map=0`）、LIVE Chrome WebGL2、`project_builder` 308 项回归全过 | **通过** | 发行静态档零前端符号 |
| 12 可观测性 | 全 8 组运行号、精确命令、Phase A 精确首步 diff 与 Phase B/C 原始日志留档 | **通过** | 可完整复现 |
| 13 自动化回归 | `presentation_ops.py`、`verify_world_bridge.py`、`verify.py`、`dascript_aot/verify.py`、MSVC 5 套、`project_builder` 308 单测、`check_docs.py` 与 `scripts` 单测全过 | **通过** | 全部新增用例已合入仓内 |
| 14 兼容 | 双桥 222 函数 / 32 常量 1:1 对等、协议摘要 `9eabd05317606873d338d3a975e02adbfaa2e9566dea56cde54f330eb5653ae3` 零漂移、C++20 concepts 兼容旧合成头、`ADR-0012` 零 STL | **通过** | 零 ABI 破坏 |
| 15 独立复核 | 交由 `@rev-r19-a` 独立复核 R19 提交与实跑证据 | **待独立复核（`@rev-r19-a`）** | 随本轮交接单送审 |

---

## 历史基线审计记录（`b5680c0`，已由 Round 19 `R19-CORE08-28-SCR` 关闭）

> 以下第 1–5 节完整保留基线 `b5680c0` 审计时的原始分歧证据与历史阻塞记录，便于前后对照。

> **历史基线总体结论：`部分通过 / 源码修复阻塞（BLOCKED）`**
> 1. **双现有门禁 + 仓外逐步差分验证管线 100% 通过（PASS）**：在基线 `b5680c0` 下，于两个严格隔离的仓外目录独立运行 `verify_world_bridge.py`（`%TEMP%\nova-core-28\wb`，退出码 `0`，Release + ASan/UBSan 双跑确定）与 `verify.py --allow-custom-archives`（`%TEMP%\nova-core-28\dual`，退出码 `0`，全套 535 项检查 + `world_interp == world_nano` 逐行一致，零泄漏）。在独立仓外目录 `%TEMP%\nova-core-28\diff` 构建并运行零 STL、链接真实 `SceneWorld` + 真实 `DasScriptHost2D` + 真实 `NanoAotScriptHost2D` 的 10 步 7 维（输入/实体/查询/资源/命令/回执/错误码）差分程序：
>    - **Phase A（故意单步差异注入）**：仅在仓外副本 `runtime2d_nano_aot_module_fault.das` 注入单步 1 行故障（`tick==6 && radius==30.0f` 时 `matched + 1`），差分器准确放行 Step `0..5` 并**精确捕获首个分歧步 `step=6`（`tick=6`）与 5 处字段差异**，提取最小单步输入后独立复跑 `minimal-step6` 100% 稳定复现；
>    - **Phase B（移除故意故障后的干净轨迹）**：切换回未修改仓内 `templates/web/runtime2d_nano_aot_module.das`，同 10 步轨迹与 `minimal-step6` 在 7 个维度上 **10/10 步、0 差异、逐比特一致**，解释器与 NanoAOT 各自 2 次重跑字节一致，零堆泄漏（`HEAP active=0 bytes=0 clean=1`）。
> 2. **未修改源码基线仍存在 4 项实时双 VM 分歧 + 3 项双端同源上游截断 — 源码与测试写入 `BLOCKED`**：**Phase C** 在未修改的 `b5680c0` 源码上直接探针复现 4 项实时解释器 vs NanoAOT 分歧（[CORE-27](CORE-27.md) `P01` `entity_custom(slot=4)` 锁错分歧 9 处差异；[CORE-06](CORE-06.md) `DIV-06-01/02/03` 未激活原点、`layerMask=0`、偏心精灵空间查询分歧）以及 [CORE-05](CORE-05.md) / [CORE-27](CORE-27.md) 的双端同源截断（`world_find_nearest_entity` 128→64 位、`comboId`/`bufferedActionId` 64→32 位、`fixedDt` f64→f32、`513` 实体容量上限分歧）。上述目标源码与回归入口（`engine/runtime_2d/script_bridge_das.cpp`、`templates/web/runtime2d_nano_aot_*`、`tests/reload_dascript/`）均由 2026-12-21 历史 `high20-lead` `Review` 认领持有，本轮严守独占写集（仅写入 `reports/core/CORE-28.md`），未修改任何引擎源码、模板或测试文件。

---

## 1. 任务与预登记

| 项目 | 内容 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) 领域 **20 Scripting**（兼涉领域 **06 Scene**、领域 **22 Runtime2D**）；主责子项 **[CORE-28](../../specs/core-work.md)** / 原工作包 **[C20-01](../../specs/009-industrial/work.md)**；前置子项 **[CORE-06](CORE-06.md)**、**CORE-25**、**CORE-26**、**[CORE-27](CORE-27.md)**（兼引 **[CORE-05](CORE-05.md)**）；需求 **[PRD-001 / PRD-006](../../docs/product/PRD.md)**、**FR-009-08**、**TEST-009-08**；认领号 `CORE-28`（owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`，基线 `b5680c0e1092a132e6ebf3dfdaf44946073f4f49`，独占写集仅 `reports/core/CORE-28.md`） |
| 验收范围 | **交付物**：`reports/core/CORE-28.md`（双门禁仓外基线记录、真实双 VM 10 步 7 维差分与故意故障首步定位证据、未改基线实时分歧清册、历史预约阻塞与合入路线）。**正式消费者**：`DasScriptHost2D`（[script_bridge_das.cpp](../../engine/runtime_2d/script_bridge_das.cpp)）、`NanoAotScriptHost2D`（[runtime2d_nano_aot_module.das](../../templates/web/runtime2d_nano_aot_module.das) + [runtime2d_nano_aot_host.cpp.tmpl](../../templates/web/runtime2d_nano_aot_host.cpp.tmpl)）、`SceneWorld`（[world.cpp](../../engine/scene/world/world.cpp)）。**构建档**：Emscripten `3.1.41-git` wasm32 Release + ASan/UBSan（Node `v26.13.0` 无头执行；开发解释档 `libnova_das_full.a` vs 发行静态档 `libnova_das_nano.a` 同源双跑）。**排除范围**：本轮不修改任何被占源码、模板与测试文件，不含桌面/移动浏览器图形与真机设备测试。 |
| 预期 | 1. 同一脚本、同一初始快照、同一种子与输入序列在真实 daScript 解释器与真实 Standalone NanoAOT 下逐步比对 **输入、实体、查询、资源、命令、回执、错误码** 全部 7 个维度，输出逐字段、逐比特（IEEE-754 十六进制位）一致且多次重跑确定、零堆泄漏。<br>2. 故意在单侧注入一次单步差异时，差分框架必须定位到精确的**首个分歧步**、**全部差异字段**与**最小复现输入**，并能用该最小输入单独复现同一分歧。<br>3. 移除故意故障后同轨迹 100% 通过；同时对未改基线上已存在的上游实时分歧（`CORE-05/06/27`）不做掩饰，诚实探针定位并路由至对应阻塞包。 |
| 输入 | 1. 门禁 1：[tests/reload_dascript/verify_world_bridge.py](../../tests/reload_dascript/verify_world_bridge.py)（独立仓外输出 `%TEMP%\nova-core-28\wb`）。<br>2. 门禁 2：[tests/reload_dascript/verify.py](../../tests/reload_dascript/verify.py) `--allow-custom-archives`（独立仓外输出 `%TEMP%\nova-core-28\dual`）。<br>3. 仓外逐步差分套件：`%TEMP%\nova-core-28\diff\{nova_project_rules.das,diff_world.hpp,diff_driver.cpp,run_diff.py}`（共享脚本 `nova_project_rules.das` SHA-256 `74307f459117df1ad3b7f74f92680e4fe01875ac3926de94d7926ccab770b83a`；有效打包 `WorldKey = 65537 (slot=1, gen=1)`、`Pcg32{0x123456789ABCDEF0, 1}`、`fixedDt = 1.0/60.0`；10 步主轨迹 `Step 0..9` + 最小单步 `minimal-step6` + 5 项上游探针 `U1..U5`）。 |

---

## 2. 运行与复测记录

### 2.1 运行 1：契约门禁基线（`verify_world_bridge.py`）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-24`；运行号 `CORE28-RUN-01`；执行者 `core-28`（owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；主机 Windows x64（Emscripten wasm32 + Node 无头） |
| 构建 | 源码修订 `b5680c0e1092a132e6ebf3dfdaf44946073f4f49`（工作树干净，零源码修改）；关键源码 SHA-256 前 16 位：`script_bridge_das.cpp=f535677daa2d2e44`、`script_world_api.hpp=b0af55d3662b8387`、`runtime_script_world.cpp=55ffd37271b86ce4`、`runtime2d_nano_aot_module.das=4ea658a267c706e2`、`runtime2d_nano_aot_host.cpp.tmpl=70d343906a2716d3`、`verify_world_bridge.py=03705f7d597173d6`；工具链 `C:\nv41sdk`（Emscripten `3.1.41-git 71634e036d20209a5d81c2b2171e145b44de1e12`、Node `v26.13.0`、Python `3.14.6`）；构建档 Release + ASan/UBSan |
| 环境 | Windows 宿主机；离线工具链 `NOVA_TOOLCHAIN_ROOT=C:\nv41sdk`；独立仓外输出目录 `%TEMP%\nova-core-28\wb` |
| 执行 | 命令：`. C:\nv41sdk\env.ps1; $env:NOVA_TOOLCHAIN_ROOT="C:\nv41sdk"; python -B tests/reload_dascript/verify_world_bridge.py --output "$env:TEMP\nova-core-28\wb"`；退出码 **`0`**（耗时 52 s） |
| 原始材料 | 留存路径：`%TEMP%\nova-core-28\wb\summary.json` 及编译/运行日志。核心实测输出：<br>- `PASS API-PARITY functions=190 constants=32`<br>- `PASS ADR-0012-SCAN files=8`、`PASS HEADERS count=11`、`PASS LEGACY-NANO-PRUNING compiled=1`<br>- `PASS RELEASE` 与 `PASS ASAN_UBSAN`（均 2 次重跑字节确定）：`PASS WORLD-BRIDGE-NANO entities=256 groups=5 pcg32_lockstep=1 panic_rollback=1 fault_parity=1 reload_rejected_continue=1 identity_gate=1`，`g14_world_bridge_checks=170 active=0 bytes=0 clean=1`<br>- `PASS SCRIPTING-CAPACITY`：`VM-03 VM-04 capacity=2/513` 均通过。 |

### 2.2 运行 2：双模式全量门禁基线（`verify.py --allow-custom-archives`）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-24`；运行号 `CORE28-RUN-02`；执行者 `core-28`；关联运行号 `CORE28-RUN-01` |
| 构建 | 源码修订 `b5680c0e1092a132e6ebf3dfdaf44946073f4f49`（零源码修改）；`verify.py=42fcb0d6d0bc0412`、`test_world_modes.cpp=0190b5fc3bf4d0fd`；锁定依赖 daScript `0.6.6`（`886801f9d006a878deb83de86f73f02545459338`）；库摘要：`libnova_das_full.a=ccae2db03f31ffc21cf4676184d4ae2d59bef8731dfb84a20b023d93d2f3ffe3`、`libnova_das_uriparser.a=79c8bd77b5ec105eaa5ff23e5e7b5d438412b3d7183a814ad164632003a6474e`、`libnova_das_nano.a=cd0a5857ecb44918f9b9c8763917a5487c03e529d33968b4d1a1ec0b09b6beb8`、`nova_daslang_host.exe=aa1fd31314a0afe8e1bcf45ce3299024bd2aede81b363ef5b14916379059cfa7`。<br>构建产物 SHA-256：`reload.wasm=524695615487e562555a806b8ff0da191cbc76bc37bcacb310b0c45fc2584eb0`、`r2d_script_host.wasm=d731b794d0a23fe5f88796c0003f9ff01c6b500662b23fb2e9053974d2e57d0f`、`nano_contract.wasm=8808636c6e3c4f28250fcf126b1e6aee01fac2baf5eb1b138363e9cbadda8ac5`。 |
| 环境 | Windows 宿主机；离线工具链 `NOVA_TOOLCHAIN_ROOT=C:\nv41sdk`；独立仓外输出目录 `%TEMP%\nova-core-28\dual`（与 `wb` 严格隔离） |
| 执行 | 命令：`. C:\nv41sdk\env.ps1; $env:NOVA_TOOLCHAIN_ROOT="C:\nv41sdk"; python -B tests/reload_dascript/verify.py --allow-custom-archives --output "$env:TEMP\nova-core-28\dual"`；退出码 **`0`**（耗时 4 m 19 s） |
| 原始材料 | 留存路径：`%TEMP%\nova-core-28\dual\summary.json` 及全量日志。核心实测输出：<br>- Reload `72` 项、R2D Host `146` 项、Ergonomics `251` 项、Shipping Exclusion `19` 项（`PASS SHIPPING-SYMBOL-AUDIT leaked_obj=0 leaked_map=0`）、Nano Contract `47` 项全部 `active=0 bytes=0 clean=1`<br>- `world_interp` 与 `world_nano` 6 条核心里程碑轨迹逐字节相等（含 `WORLD tick=1/2`、`w11_tick100/101`、`w12_tick200/201`、`rejected=12 recovered=1`、`rejected=13 recovered=1`），`deterministic=true`。<br>**局限说明**：`test_world_modes.cpp` 建立在 `MockScriptWorldContext` 之上，且未做单步差异注入定位测试，因此不足以替代真实 `SceneWorld` 逐步 7 维差分验证。 |

### 2.3 运行 3：仓外真实 `SceneWorld` 逐步 7 维差分、故意注入首步定位与上游分歧探针

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-24`；运行号 `CORE28-RUN-03`；执行者 `core-28`；关联运行号 `CORE28-RUN-01`、`CORE28-RUN-02` |
| 构建 | 源码修订 `b5680c0e1092a132e6ebf3dfdaf44946073f4f49`（零仓内修改）。仓外驱动 `diff_world.hpp` + `diff_driver.cpp` 以 `-std=c++20 -O2 -Wall -Wextra -Werror -fno-rtti -fno-exceptions -ffp-contract=off` 编译（零 STL，ADR-0012 合规），链接真实 `engine/foundation/nova_foundation.cpp` 与真实 `engine/scene/{world/{entity,world,world_sync},hierarchy/hierarchy}.cpp`。<br>同源编译 3 份独立 WASM 制品：<br>1. **开发解释档** `diff_interp.wasm`（链接 `script_bridge_das.cpp` + `libnova_das_full.a` + `libnova_das_uriparser.a`）：SHA-256 `b88553560ba675ae5220af566a3b79cb5a4f0ad88d0a4f92ef2a2c72681b1aa1`<br>2. **发行静态档（含仓外单步故障注入）** `diff_nano_fault.wasm`（使用仓外副本 `runtime2d_nano_aot_module_fault.das` SHA-256 `e8e66db3b42f8ae73fc75b0662d4e96124f928bb95a39bbceee373e0b124d7f8` 经 `nova_daslang_host.exe` + `standalone_cpp.py` + `runtime2d_nano_aot_host.cpp.tmpl` + `libnova_das_nano.a` 链接，链接图审计零编译器前端符号）：SHA-256 `4d7f8558d5f76c0f21e1102be1c8eb28fc539715a44ac9201b929982d8696b35`<br>3. **发行静态档（干净未修改仓内模块）** `diff_nano_clean.wasm`（使用未修改 `templates/web/runtime2d_nano_aot_module.das` SHA-256 `4ea658a267c706e236dd06d8df010108b9923f025b53a37876663a9def18bedf` 链接，链接图审计零编译器前端符号）：SHA-256 `4526e55c13e389699319a40e54cf0afa84c481009e89cfbe108ed05ae7061078` |
| 环境 | Windows 宿主机；Emscripten `3.1.41-git` + Node `v26.13.0`；仓外隔离目录 `%TEMP%\nova-core-28\diff` |
| 执行 | 命令：`. C:\nv41sdk\env.ps1; $env:NOVA_TOOLCHAIN_ROOT="C:\nv41sdk"; $env:CORE28_REPO_ROOT=(Get-Location).Path; python -B "$env:TEMP\nova-core-28\diff\run_diff.py"`；退出码 **`0`**（耗时 38 s；解释档与干净 NanoAOT 档各重复执行 2 次字节完全一致，全程 `HEAP active=0 bytes=0 clean=1`） |
| 原始材料 | 留存路径：`%TEMP%\nova-core-28\diff\summary.json`、`run_interp_traj_{1,2}.log`、`run_nano_fault_traj.log`、`run_nano_clean_traj_{1,2}.log`、`run_interp_minimal.log`、`run_nano_fault_minimal.log`、`run_nano_clean_minimal.log`、`run_interp_probes.log`、`run_nano_probes.log` 及链接图 `diff_nano_{fault,clean}.map`。 |

#### 2.3.1 10 步 7 维轨迹设计覆盖表（`Step 0..9`）

| 步序 / Tick | 阶段 | 覆盖维度与核心操作 | 实测对等状态（干净 NanoAOT vs 解释器） |
| --- | --- | --- | --- |
| Step 0 (`tick=0`) | `ResetCandidate` | **实体/资源/命令/回执隔离**：验证 3 条活跃回执在 Reset 阶段隐藏；`queue_spawn_entity` ×3、精灵资源 `0xA101..0xA103`、`pres_prefab_prewarm(0xB001)`、持久化字段 `i64/f64/bool`、`stage_ui_bind_i32(10)` | **EXACT MATCH**（`liveCount=3`, `presOpcodes=[16]`, `receipts.before=3/after=3/ack=0`） |
| Step 1 (`tick=1`) | `FixedStep` | **输入/实体/资源/命令/回执全链路**：模拟动作 `(0.75,-0.25)` + 指针 `(120.5,80.25)` + UI 事件 `start_btn/go` + 缓冲输入 `10u` 一次消费 + 组合键 `7u` + PCG32 RNG ×2；改 Hero 变换/属性/显式 UV 精灵 `0xA201`/VFX `0xE001`/相机与震动/窗口 `res://ui/hud.{rml,rcss}`/本地化文本 `NovaDiffTitle`；核验并按 `70 -> 9 -> 4294967305` 确认 3 条混合回执（含 `handle`/`playGen` 与紧凑化） | **EXACT MATCH**（`rngAfter=1490576128654826964`, `uiI32=11122`, `uiF32Bits=0x3f6ba6b5`, `ackedIds=[70,9,4294967305]`） |
| Step 2 (`tick=2`) | `FixedStep` | **查询/实体层级/P21 资源命令**：矩形/圆形/最近查询；生成子实体 `(1,400)` 并挂父 `(1,100)`；6 条 P21 统一表现命令（`17` Prefab `0xB002`、`23` SpriteBind `0xA301`、`28/29` Spine 轨道与皮肤、`26` EffectPlay `0xE002`、`38` TweenSequence） | **EXACT MATCH**（`liveCount=4`, `uiI32=33106`, `presOpcodes=[17,23,28,29,26,38]`, 子节点世界变换 `0x40fb06a7,0x3e72b550` 逐比特一致） |
| Step 3 (`tick=3`) | `FixedStep` | **手感/时间/震动/语言/字段回读**：回读并更新 `i64/f64/bool` 字段；`hitstop(0.15)`、`time_scale(0.5)`、`haptics_pulse(1,0.6,0.3,120)`、`stage_locale_switch("zh-CN")`、`stage_ui_pop_window` | **EXACT MATCH**（`f1=11147`, `f2Bits=0x3ffc000000000000`, `f3=0`, `localeSwitch="zh-CN"`） |
| Step 4 (`tick=4`) | `FixedStep` | **销毁/查询更新/中程回执/暂停生命周期**：销毁 `(1,300)`、左向近邻查询、核验并确认回执 `501`（`handle=44, gen=9`）、`request_set_paused(true)` | **EXACT MATCH**（`liveCount=3`, `ackedIds=[501]`, `pauseState=1`, `uiI32=3001`） |
| Step 5 (`tick=5`) | `FixedStep` | **错误码 #1（首操作失败关闭）**：`world_query_count_in_radius(..., -5.0f)` 触发 `InvalidArgument(1)`，后续 `camera_add_trauma` 与 `stage_ui_bind_i32(999)` 被首错锁存拦截，零副作用 | **EXACT MATCH**（`stepOk=0, stepErrCode=1, hasLatch=1, firstErrCode=1, firstErrOp=1`, 零提交副作用） |
| Step 6 (`tick=6`) | `FixedStep` | **恢复 + 故意注入靶点步**：输入 `(0.5,-0.5)`、缓冲 `20u`、组合 `11u`；执行半径 `30.0f` / 矩形 / 最近查询并驱动 `(1,100)` 变换（联动子实体 `(1,400)`）、重置震动、恢复倍速 `1.0f` | **Phase A 精确检出首分歧步 `step=6`；Phase B 去故障后 EXACT MATCH**（`uiI32=33211`, `lastTrX=0x41000000`） |
| Step 7 (`tick=7`) | `FixedStep` | **错误码 #2（批中第 2 步失败）**：第 1 步 `camera_add_trauma(0.1f)` 合法，第 2 步 `gameplay_trigger_hitstop(4.5f)` 越界，验证批中精确 `firstErrOp=2` 且事务回滚零副作用 | **EXACT MATCH**（`stepOk=0, stepErrCode=1, firstErrCode=1, firstErrOp=2`，见 §3.2 架构说明） |
| Step 8 (`tick=8`) | `FixedStep` | **错误码 #3（非 InvalidArgument 错误码）**：`pres_time_set_rate(0,0,0.5)` 篡改固定时钟域触发 `ContractError::InvalidState(8)`，后续 `request_restart` 被拦截 | **EXACT MATCH**（`stepOk=0, stepErrCode=8, firstErrCode=8, firstErrOp=1`） |
| Step 9 (`tick=9`) | `FixedStep` | **连续双错后最终恢复**：确认回执 `901`、精灵资源 `0xA999`、字段累加、`request_level_switch(2, "level_2")` | **EXACT MATCH**（`stepOk=1, uiI32=11247, ackedIds=[901], lastLevel=2, lastScene="level_2"`） |

#### 2.3.2 `CORE28-RUN-03` 实测汇总输出（节选原始日志）

```text
=== CORE-28 DIFF SUMMARY ===
PHASE_A_FAULT_DETECTED step=6 tick=6 diffs=5
  DIFF commands.uiI32: interp=33211 vs nano=43211
  DIFF entities.lastTrX: interp=41000000 vs nano=41100000
  DIFF entities.liveUuids[0]: interp=1:100@41000000,c0a00000#hp110 vs nano=1:100@41100000,c0a00000#hp110
  DIFF entities.liveUuids[2]: interp=1:400@41500000,c0a00000#hp25 vs nano=1:400@41600000,c0a00000#hp25
  DIFF queries.scriptPackedResult: interp=33211 vs nano=43211
PHASE_A_MINIMAL_STEP6_REPRO step=6 diffs=4
PHASE_B_CLEAN_TRAJECTORY matched=True steps=10 interp_2x=1 nano_2x=1 heap_clean=1
PHASE_B_MINIMAL_STEP6_CLEAN matched=True
PHASE_C_PROBE U1_CORE27_entity_custom_slot4 matched=False diffs=9 interp={'stepOk': 1, 'latchCode': 0, 'uiI32': 1001, 'uiI32Count': 1} nano={'stepOk': 0, 'latchCode': 1, 'uiI32': 0, 'uiI32Count': 0}
PHASE_C_PROBE U2_CORE06_inactive_origin matched=False diffs=2 interp={'stepOk': 1, 'latchCode': 0, 'uiI32': 0, 'uiI32Count': 1} nano={'stepOk': 1, 'latchCode': 0, 'uiI32': 11101, 'uiI32Count': 1}
PHASE_C_PROBE U3_CORE06_layerMask_zero matched=False diffs=2 interp={'stepOk': 1, 'latchCode': 0, 'uiI32': 0, 'uiI32Count': 1} nano={'stepOk': 1, 'latchCode': 0, 'uiI32': 11201, 'uiI32Count': 1}
PHASE_C_PROBE U4_CORE06_offcenter_sprite matched=False diffs=2 interp={'stepOk': 1, 'latchCode': 0, 'uiI32': 10, 'uiI32Count': 1} nano={'stepOk': 1, 'latchCode': 0, 'uiI32': 1, 'uiI32Count': 1}
PHASE_C_PROBE U5_CORE05_uuid_truncation_shared matched=True diffs=0 interp={'stepOk': 1, 'latchCode': 0, 'uiI32': 7, 'uiI32Count': 1} nano={'stepOk': 1, 'latchCode': 0, 'uiI32': 7, 'uiI32Count': 1}
PASS CORE28_DIFF_COMPLETE
```

**Phase A 最小输入独立复现记录**：
- 注入点：仅仓外副本 `runtime2d_nano_aot_module_fault.das` 内 `world_query_count_in_radius` 返回前增加 `if (world.simTick == 6ul && radius == 30.0f) { matched = matched + 1u }`（零仓内修改）。
- 差分器提取的最小复现输入（`minimal-step6`）：`worldKey=65537`, `simTick=6`, `action(1)=(0x3f000000=0.5f, 0xbf000000=-0.5f)`, `buffered=[20u]`, `combo=[11u]`, 2 实体世界 `(1,100)@(3,-1) 20×20` + `(1,200)@(20,0) 10×10`。
- 独立复跑结果：含故障 NanoAOT 在单步内精确复现 `commands.uiI32: 22211 vs 32211`、`entities.lastTrX: 0x40e00000 (7.0) vs 0x41000000 (8.0)`（4 处差异）；移除故障后同最小输入 0 差异通过（`PHASE_B_MINIMAL_STEP6_CLEAN matched=True`）。

### 2.4 运行 4：仓级公共文档与脚本门禁

| 项目 | 实测记录 |
| --- | --- |
| 身份 / 运行号 | `2026-12-24` / `CORE28-RUN-04` / `core-28` |
| 命令与结果 | `python -B scripts/check_docs.py`（退出码 `0`）；`python -B -m unittest discover -s scripts -p "test_*.py"`（退出码 `0`，全量通过，见第 6 节实测输出）。 |

---

## 3. 未修改基线（`b5680c0`）实测分歧清册与架构观测

### 3.1 Phase C 实测：4 项实时双 VM 分歧 + 3 类双端同源上游截断

| 编号 | 探针 / 实测位置 | 解释器实测（`diff_interp.wasm`） | NanoAOT 实测（`diff_nano_clean.wasm`） | 归属上游任务 | 精确根因 |
| --- | --- | --- | --- | --- | --- |
| **DIV-28-01** | `U1`: `entity_custom(world, 0u, 4u)` 后接 `stage_ui_bind_i32(..., 1001)` | `stepOk=1, latchCode=0, firstErrCode=0, uiI32=1001, uiI32Count=1`（静默返 `0`，继续执行） | `stepOk=0, latchCode=1, firstErrCode=1, firstErrOp=1, uiI32=0, uiI32Count=0`（锁错并中止整步，**9 处差异**） | **[CORE-27](CORE-27.md)**（`CORE27-P01`） / **CORE-28** | [script_bridge_das.cpp:1080](../../engine/runtime_2d/script_bridge_das.cpp#L1080) `EntityCustomFn` 对 `slot >= 4u` 静默返回 `0`；[runtime2d_nano_aot_module.das:936](../../templates/web/runtime2d_nano_aot_module.das#L936) `entity_custom` 调用 `latch_world_fault(world, 2u, ...)` 锁存 `InvalidArgument` |
| **DIV-28-02** | `U2`: 真实 `SceneWorld` 单个未激活原点实体（`meta.active=false`） | `uiI32=0`（rect=`0`, rad=`0`, near=`0`） | `uiI32=11101`（rect=`1`, rad=`1`, near=`101` 假命中） | **[CORE-06](CORE-06.md)**（`DIV-06-01`） | `ScriptEntitySnapshot` 与 `WorldEntitySnapshot` 无 `active` 字段，NanoAOT 仅判 `alive == 0` |
| **DIV-28-03** | `U3`: 真实 `SceneWorld` 零层掩码实体（`meta.layerMask=0u`） | `uiI32=0`（rect=`0`, rad=`0`, near=`0`） | `uiI32=11201`（rect=`1`, rad=`1`, near=`201` 假命中） | **[CORE-06](CORE-06.md)**（`DIV-06-02`） | `ReadEntity` 丢弃 `MetaComponent::layerMask`，NanoAOT 快照无 `layerMask` 字段 |
| **DIV-28-04** | `U4`: 真实 `SceneWorld` 偏心精灵 `Sprite2D(40×20, pivot=(0,0.5))` | `uiI32=10`（右翼 `1`, 左翼 `0`） | `uiI32=1`（右翼 `0` 假漏检, 左翼 `1` 假命中） | **[CORE-06](CORE-06.md)**（`DIV-06-03`） | `ScriptEntitySnapshot` 默认 `24×24` 且不读 `Sprite2DComponent`；NanoAOT 仅存对称 `aabbHalfX/Y` |
| **LINK-28-05** | `U5`: `(1,0)` 与 `(2,7)` 实体近邻查询 + 上游已知边界 | `uiI32=7`（`near(0,0)=0` 歧义，`near(100,0)=7` 丢高位） | `uiI32=7`（双端同源截断，`interp == nano` 但均偏离 `SceneWorld` 真值） | **[CORE-05](CORE-05.md)** / **[CORE-06](CORE-06.md)** / **[CORE-27](CORE-27.md)** | 同步关联 `world_find_nearest_entity` 128→64 位截断（CORE-05）、`513` 实体 NanoAOT `OutOfCapacity` 上限分歧（CORE-06 `DIV-06-05`）、`comboId`/`bufferedActionId` 64→32 截断与 `world_fixed_dt` `f64→f32` 缩窄（CORE-27 `W01/W02/W04`） |

### 3.2 伴随架构观测（批中失败与有效句柄契约）

1. **批中失败的预暂存与事务回滚边界（Step 7 观测）**：当脚本先执行 1 条合法写操作（`camera_add_trauma(0.1f)`）再在操作 2 失败（`gameplay_trigger_hitstop(4.5f)`）时，`DasScriptHost2D` 会在执行期间立即回调 `IScriptWorldContext::AddCameraTrauma`（依赖外层 `Runtime2DApp` 在 `StepWorld` 返回 `Err` 时丢弃未提交候选实现零副作用），而 `NanoAotScriptHost2D` 先将操作缓存在 `Runtime2DWorldCtx` 并在 `ReplayWorldOps` 入口因 `errorLatched != 0` 直接跳过整批重放。两者在正式事务边界（提交/回滚后）状态及 `FirstError(code=1, opIndex=2)` **100% 一致**，但任何直接消费 `IScriptWorldContext` 的宿主/测试必须保证在 `StepWorld` 返回 `Err` 时丢弃当步已暂存候选。
2. **回执句柄有效性与 `WorldKey` 打包契约（Step 1 实测发现）**：`DasScriptHost2D::PresReceiptHandleFn`（[script_bridge_das.cpp:1704](../../engine/runtime_2d/script_bridge_das.cpp#L1704)）调用 `rcpt.resultHandle.IsValid()`（要求 `session != 0`、`WorldKey::Slot() != 0 && Generation() != 0`、`kind != Invalid`），而 `NanoAotScriptHost2D` 直接转发 `PresentationReceiptSummary::resultHandle`。当调用方传入合法打包 `WorldKey::Pack(1,1)=65537` 且 `session=1` 时双端严格一致；若传入未打包裸 `worldKey=17`（`Generation()==0`），解释器返回 `0` 而 NanoAOT 返回原始槽号。后续整改应统一 `PresentationReceiptSummary` 导出前即校验 `resultHandle.IsValid()`，杜绝无效句柄跨桥泄漏。

---

## 4. 历史预约阻塞与解阻合入路线

经 `python -B scripts/agent_claims.py list --legacy` 在 `b5680c0` 核对，CORE-28 的全部源码与测试入口仍被 `high20-lead` 的 2026-12-21 历史 `Review` 预约占用，本轮严格禁止越权修改：

| 预约任务号 | 持有人 | 状态 | 基线 | 占用的 CORE-28 相关路径 |
| --- | --- | --- | --- | --- |
| `C20-1220-scripting-retained` | `high20-lead` | `Review`（`2026-12-21T12:34:25Z`） | `d7763f4` | `engine/runtime_2d/script_bridge_das.cpp`、`tests/reload_dascript/test_nano_field_contract.cpp`、`tests/reload_dascript/test_script_host_2d.cpp` |
| `C20-1220-nano` | `high20-lead` | `Review`（`2026-12-21T12:34:24Z`） | `d7763f4` | `templates/web/runtime2d_nano_aot_host.cpp.tmpl`、`templates/web/runtime2d_nano_aot_module.das`、`tests/reload_dascript/mock_script_world.hpp`、`tests/reload_dascript/test_world_bridge_contract.cpp`、`tests/reload_dascript/test_world_modes.cpp`、`tests/reload_dascript/verify_world_bridge.py` |
| `C20-1221-ipts` | `high20-lead` | `Review`（`2026-12-21`） | `d7763f4` | `tests/reload_dascript/verify.py` |
| `C22-1220-boundaries` / `C22-1220-internal` | `high20-lead` | `Review`（`2026-12-21T12:34:35Z`） | `d7763f4` | `engine/runtime_2d/runtime_script_world.cpp`、`engine/runtime_2d/script_world_api.hpp` |

**解除阻塞与复测条件**（严格遵守 [核心台账共享文件顺序](../../specs/core-work.md#首轮调度) `05 → 06 → 01 → 07 → 09 → 08 → 27 → 28`）：
1. 由集成负责人显式释放上述历史 `Review` 预约，依次合入 `CORE-05`（128 位 UUID + 显式命中 `bool`）、`CORE-06`（真实 `SceneWorld` 快照 `active`/`layerMask`/权威 `aabbMin/Max` 与 `512/513` 容量对齐）、`CORE-01`/`07`/`09`/`08` 及 `CORE-27`（对齐 `entity_custom(slot>=4)` 锁错、`world_fixed_dt -> double`、`SCRIPT_ERR_*` 与 `PresentationReceiptSummary` 句柄校验）。
2. 轮到 `CORE-28` 时，将本报告 `%TEMP%\nova-core-28\diff` 的真实 `SceneWorld` 逐步 7 维差分回归 + 故意单步差异注入自检（Phase A/B/C）合入 `tests/reload_dascript/` 与 `verify.py`，要求 `Phase A` 检出精确首步与最小输入、`Phase B` 全 10 步 0 差异、`Phase C` 全部 `U1..U5` 转为 `matched=True` 且对齐 `SceneWorld` 真值，并重跑 `verify_world_bridge.py`、`verify.py --allow-custom-archives`、`check_docs.py` 与 `scripts` 单测后交付终审。

---

## 5. 分项判定与独立复核（十五项检查）

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | :---: | --- |
| 01 功能 | [CORE-28](../../docs/engineering/CORE_ACCEPTANCE.md#core-28)：同轨迹逐步对照输入、实体、查询、资源、命令、回执和错误；故意差异报首步及最小输入，修正后同轨迹通过 | `CORE28-RUN-03`：Phase A 精确检出 `step=6`（5 处差异）并以最小单步输入独立复现；Phase B 去故障后 10/10 步 7 维 0 差异通过；但 Phase C 在未改基线复现 4 项实时双 VM 分歧（`U1..U4`） | **失败** | 差分管线与干净轨迹通过，但未改基线存在 `DIV-28-01..04`（归口 `CORE-06/27`）且源码被 `high20-lead` 阻塞；按 `05→06→...→27→28` 解阻修复后复测 |
| 02 边界 | 越界 `entity_custom(slot=4)`、`ResetCandidate` 隐藏回执、批中第 2 步失败 `opIndex=2`、`512/513` 实体上限、128 位 UUID 与 64 位组合键 | `CORE28-RUN-01`（`HEADERS=11`、`ADR-0012=8`、`capacity=2/513` 通过）；`CORE28-RUN-03`（Reset 回执隐藏、批中 `opIndex=2` 通过；`U1` `slot=4` 双端分歧，`U5` 与 `CORE-05/06/27` 边界截断仍存） | **失败** | `entity_custom(slot=4)` 及上游 128→64 / 64→32 / 513 实体边界待解阻后同步修正复测 |
| 03 错误 | 双桥错误码（`InvalidArgument=1`、`InvalidState=8`）与 `firstErrorOpIndex` 对等，失败关闭无副作用 | `CORE28-RUN-03`：Step 5（`code=1, op=1`）、Step 7（`code=1, op=2`）、Step 8（`code=8, op=1`）双端完全一致；但 `U1` `entity_custom(slot=4)` 解释器不锁错而 NanoAOT 锁错 `code=1` | **失败** | `DIV-28-01` 实证 `entity_custom` 错码锁存分歧；待解阻与 `CORE-27` 一并修正 |
| 04 恢复 | 失败步零提交副作用，下一次有效步在双 VM 干净恢复 | `CORE28-RUN-02`（Wave 11 `rejected=12 recovered=1`、Wave 12 `rejected=13 recovered=1`）；`CORE28-RUN-03`（Step 5 错后 Step 6 恢复、Step 7/8 连错后 Step 9 恢复，双端完全一致） | **通过** | 已在双门禁与真实 `SceneWorld` 差分实测通过；解阻合入后随回归重跑 |
| 05 生命周期 | `on_reset` 初始化、实体生成/父子挂载/销毁、回执确认紧凑化、暂停与切关生命周期请求 | `CORE28-RUN-02`（热重载拒载续跑）；`CORE28-RUN-03`（Step 0 生成 3 实体、Step 2 父子挂载、Step 4 销毁 `(1,300)` + 暂停、Step 9 切关 `level_2` 与回执排空，双端逐字一致） | **通过** | 已实测通过 |
| 06 内存 | 退出零堆泄漏 + ASan/UBSan 零错误 | `CORE28-RUN-01`（Release + ASan/UBSan 均 `active=0 bytes=0 clean=1`）；`CORE28-RUN-02`（全 5 目标 `active=0 bytes=0 clean=1`）；`CORE28-RUN-03`（3 份 WASM 全模式 `HEAP active=0 bytes=0 clean=1`） | **通过** | 已在 WASM32 + ASan/UBSan 实测通过 |
| 07 并发 | 多线程确定性归并（脚本步仅在 Owner 线程执行） | 本轮未运行多线程作业归并 | **未测** | 范围外/待复核确认是否记 N/A（归口 `CORE-16` / `CORE-25`） |
| 08 性能 | 帧耗时与稳态分配预算（CORE-28 非性能预算门禁） | 本轮未采集稳态帧耗时分布 | **未测** | 范围外/待复核确认是否记 N/A（归口 `CORE-20`） |
| 09 跨端 | 同输入在真实 daScript 解释器与真实 NanoAOT 逐步对照；桌面/移动浏览器分列 | `CORE28-RUN-03`：Emscripten `wasm32` Node 下 Phase B 10/10 步逐比特一致，但 Phase C 实测 4 项实时双 VM 分歧（`U1..U4`）；未测桌面/移动浏览器图形宿主 | **失败** | 未改基线仍存实时双 VM 分歧且未测浏览器实机；解阻修复后重跑双端 |
| 10 正式集成 | 经真实 `SceneWorld` + 真实 `DasScriptHost2D` / `NanoAotScriptHost2D` 正式脚本宿主入口验证 | `CORE28-RUN-03` 链接真实 `SceneWorld`、真实 `DasScriptHost2D` 与真实 `NanoAotScriptHost2D`；但源码与 `tests/reload_dascript/` 被 `high20-lead` 占锁，无法在仓内落修复与合入回归 | **阻塞** | 依赖释放 `C20-1220-*` / `C20-1221-ipts` / `C22-1220-*` 预约并按 `05→06→...→28` 落地 |
| 11 真实制品 | 冻结基线、工具链、库与 WASM 制品 SHA-256，开发解释档与发行 NanoAOT 档分列并验链接图 | `CORE28-RUN-02` 与 `CORE28-RUN-03` 分别构建并实跑开发解释档与发行静态档，完整记录所有 `.a`/`.wasm`/`.das` SHA-256，验证 `diff_nano_{fault,clean}.map` 含 `libnova_das_nano.a` 且零编译器前端符号 | **通过** | 已完整实跑并归档（修复后须重出修后双档制品） |
| 12 可观测性 | 运行号、每步 7 维 JSON 轨迹、精确首个分歧步、字段差异与最小输入可定位 | `CORE28-RUN-01..04` 均留存独立仓外目录日志与 `summary.json`；Phase A 精确输出 `step=6`、5 项 diff 路径与 `minimal-step6` 独立复现证据 | **通过** | 已完整归档 |
| 13 自动化回归 | 运行 `verify_world_bridge.py`、`verify.py`、`check_docs.py` 与 `scripts` 单测 | `CORE28-RUN-01`（exit 0）、`CORE28-RUN-02`（exit 0）、`CORE28-RUN-04`（`check_docs.py` exit 0、`scripts` 全通过）；仓外差分套尚未合入 `tests/reload_dascript/` | **阻塞** | `tests/reload_dascript/` 被 `C20-1220-nano` / `C20-1221-ipts` 占用；解阻后合入 |
| 14 兼容 | ADR-0012 零 STL、头文件独立编译、`API_SCHEMA_SHA256` 与双桥 190/32 签名对等 | `CORE28-RUN-01/02` 通过 `ADR-0012-SCAN`、`HEADERS=11`、`API-PARITY=190/32`、`SHIPPING-SYMBOL-AUDIT`；`CORE28-RUN-03` 零 STL 编过；但双桥语义在 `U1..U4` 仍不兼容 | **阻塞** | 待按 ADR-0030 同代重建更新 `API_SCHEMA_SHA256` 并消除 `U1..U4` 语义漂移 |
| 15 独立复核 | 由实现者以外复核人核对原始证据、分歧与 N/A 依据 | 待 `@rev-r3-sim` 独立复核 | **未测** | 交由 `@rev-r3-sim` 独立复核本报告与仓外证据 |

### 独立复核栏

- 复核人：待填（`@rev-r3-sim`）
- 日期：待填
- 复现命令 / 运行号：待填
- 复核意见、分歧与未覆盖范围：待填

---

## 6. 仓级公共门禁实测输出（`CORE28-RUN-04`）

```powershell
python -B scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

```text
$ python -B scripts/check_docs.py
OK 211 documents, 7 PRDs, 32 ADRs, 7 specs, 45 requirements, 45 scenarios, 45 tasks, 12 experiments, 461 execution units
exit=0

$ python -B -m unittest discover -s scripts -p "test_*.py"
Ran 122 tests in 32.885s — OK
exit=0
```
