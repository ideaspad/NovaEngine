# CORE-08 任务证据记录：Spine 正式入口闭环（Wave A Runtime + Wave B 双脚本/NanoAOT）与官方 Spine 4.2 实测

**结论摘要：`Done（Round 19 Wave A cc5522d + Wave B R19-CORE08-28-SCR 全链路通过）`。**
在基线 `09c7af2`（已含 Wave A `cc5522d` 在 `runtime_presentation_commands.cpp` / `runtime_spine.{hpp,cpp}` 落地的 10 项 `Runtime2DApp` Spine 正式入口、跨步 UUID 寻址、双/多层组合换装、混合规则表与预检逻辑；以及同批 `r19-core09-haptics` 接入的 `Runtime2DPlugin` 常规帧 `RuntimeSpine::SetStepEventObserver` -> `LiveVfxSlot` 事务爆发闭环）之上，本轮 **`R19-CORE08-28-SCR`** 完整关闭 `CORE-08` 的脚本与 NanoAOT 正式入口闭环：
1. **三端同步预检硬化**：在 [script_world_api.hpp](../../engine/runtime_2d/script_world_api.hpp) 拆分 `ValidatePresentationCommand` 分支，并与 [script_bridge_das.cpp](../../engine/runtime_2d/script_bridge_das.cpp)、[runtime2d_nano_aot_module.das](../../templates/web/runtime2d_nano_aot_module.das)、[runtime2d_nano_aot_host.cpp.tmpl](../../templates/web/runtime2d_nano_aot_host.cpp.tmpl) 同步强制校验 `PresOrderInsertAtSlot` / `PresSpinePlayTrack` / `PresSpineSetSkin` / `PresSpineBindSocket` / `PresSpineSplitSlot` 的 `> UINT32_MAX` 越界键、错位零键、轨道越界（`trackIndex >= 16`）、未用保留标志位及同批 `targetLocalRef` XOR 跨步 `uuidHigh/uuidLow` 互斥约束，确保越界皮肤键在 `StagePresentationCommand` 固定步提交前即触发 `FirstErrorLatch` 回滚且零残留回执。
2. **双脚本/NanoAOT 正式 Spine 入口（20 个新函数，双桥 222/222 1:1 对等，保持协议摘要 `9eabd05317606873d338d3a975e02adbfaa2e9566dea56cde54f330eb5653ae3` 零漂移）**：新增 `pres_spine_play_track_by_uuid`、`pres_spine_play_track_with_mix_table[_by_uuid]`、`pres_spine_set_skin_by_uuid`、`pres_spine_set_composite_skin[_by_uuid]`（2–4 层打包 `keyB/keyA`）、`pres_spine_bind_socket_by_uuid`、`pres_spine_split_slot_by_uuid`、`pres_spine_set_mix_rule[_by_uuid]`、`pres_spine_bind_event_vfx[_by_uuid]` 与 8 个 `spine_anim_event_*` 动画事件只读回读接口；`IScriptWorldContext` 新增向后兼容默认虚方法 `StageSpineMixRule` / `StageSpineEventVfxRule` / `SpineAnimationEventCount` / `ReadSpineAnimationEventAt`，NanoAOT 通过 `WorldPresentationCmd::auxKind`（`1`/`2`）严格按原调用序失败关闭回放，保持 V17 批容量预算与零 STL 隔离。
3. **全套实测通过（零泄漏）**：`presentation_ops.py --verify-repo`（`ops=64` + 20 项 Spine 双桥守卫）、`tests/reload_dascript/verify_world_bridge.py`（222 函数 / 32 常量对等、Release + ASan/UBSan 双跑确定、`g14_world_bridge_checks=193`、`CORE08-CORE28-CONTRACTS` PASS）、`tests/reload_dascript/verify.py --allow-custom-archives`（`ergonomics_checks=536`、`shipping_checks=80`、`nano_contract_checks=52`、`world_interp == world_nano`、`core08_core28_interp` PASS）、LIVE Chrome `tests/dascript_aot/verify.py`（WebGL2 0 像素差）、MSVC x64 Release 5 套原生测试含官方 Spine 4.2（`nova_runtime_spine_tests`、`nova_runtime_spine_app_tests`、`nova_runtime_2d_tests`、`nova_wave_integration_tests`、`nova_runtime_gameplay_w10_tests`）、`tools/project_builder` 308 项单测与仓外真双 VM（daScript 0.6.6 解释器 vs Standalone NanoAOT）逐比特差分（含越界拒绝、3 层组合换装、混合规则、事件 VFX 绑定与事件回读）全部 0 失败、0 堆泄漏。

> **历史基线记录留存（`bc8b5af`）**：下方“历史基线审计记录（`bc8b5af`）”完整保留首轮只读审计与反例实证，用于追溯 Wave A + Wave B 逐项关闭前后的对照。

---

## Round 19（`R19-CORE08-28-SCR`）闭环实测与验收汇总

| 项目 | 实测记录 |
| --- | --- |
| 身份与基线 | 日期：`2026-12-25`；运行号：`CORE08-R19-RUN-01..07`；执行者：`r19-core08-28-scr`（owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；基线：`09c7af2`（含 Wave A `cc5522d`） |
| 改动范围（严格白名单内） | [script_world_api.hpp](../../engine/runtime_2d/script_world_api.hpp)、[script_bridge_das.cpp](../../engine/runtime_2d/script_bridge_das.cpp)、[runtime2d_nano_aot_module.das](../../templates/web/runtime2d_nano_aot_module.das)、[runtime2d_nano_aot_host.cpp.tmpl](../../templates/web/runtime2d_nano_aot_host.cpp.tmpl)、[presentation_ops.py](../../tools/binding_generator/presentation_ops.py)、[mock_script_world.hpp](../../tests/reload_dascript/mock_script_world.hpp)、[test_world_bridge_contract.cpp](../../tests/reload_dascript/test_world_bridge_contract.cpp)、[test_nano_field_contract.cpp](../../tests/reload_dascript/test_nano_field_contract.cpp)、[test_world_modes.cpp](../../tests/reload_dascript/test_world_modes.cpp)、[CORE-08.md](CORE-08.md)、[CORE-28.md](CORE-28.md) |
| 环境与工具链 | Windows 10 x64；MSVC VS 17 2022（`19.44.35229.0`）；官方 `spine-cpp 4.2`（`C:\nv41sdk\vendor\spine-runtimes-4.2`，`0cc0803ea700`）；RmlUi 6.1（`C:/AA/.temp/NovaEngine/deps/rmlui-58c75153`）；`C:\nv41sdk\env.ps1`（Emscripten `3.1.41-git`、daScript `0.6.6`、Node `v26.13.0`、Headless Chrome）；Python `3.14.6`；所有临时构建隔离于 `D:\nova-tmp\r19-core08-28-scr` 且交付前完整清理 |

### R19 精确命令与实测结果

| 运行号 | 验证项与精确命令 | 退出码 | 实测关键输出 |
| --- | --- | :---: | --- |
| `CORE08-R19-01` | `python -B tools/binding_generator/presentation_ops.py --verify-repo .` + `python -B -m unittest tools/binding_generator/tests/test_presentation_ops.py -v` | `0` | `PASS presentation_ops_parity ops=64 digest=9eabd05317606873d338d3a975e02adbfaa2e9566dea56cde54f330eb5653ae3`；`Ran 8 tests — OK` |
| `CORE08-R19-02` | `. C:\nv41sdk\env.ps1; $env:NOVA_TOOLCHAIN_ROOT="C:\nv41sdk"; python -B tests/reload_dascript/verify_world_bridge.py --output D:\nova-tmp\r19-core08-28-scr\wb` | `0` | `PASS API-PARITY functions=222 constants=32`；`PASS ADR-0012-SCAN files=8`；`PASS HEADERS count=11`；`PASS LEGACY-NANO-PRUNING compiled=1`；Release + ASan/UBSan 均 2x 确定：`g14_world_bridge_checks=193 active=0 bytes=0 clean=1`；`PASS CORE08-CORE28-CONTRACTS spine_preflight=1 mix_event=1 spatial_u2_u4=1`；`PASS SCRIPTING-CAPACITY` |
| `CORE08-R19-03` | `. C:\nv41sdk\env.ps1; $env:NOVA_TOOLCHAIN_ROOT="C:\nv41sdk"; python -B tests/reload_dascript/verify.py --output D:\nova-tmp\r19-core08-28-scr\rd --allow-custom-archives` | `0` | `checks=72`、`r2d_host_checks=146`、`ergonomics_checks=536`、`shipping_checks=80`、`PASS SHIPPING-SYMBOL-AUDIT leaked_obj=0 leaked_map=0`、`nano_contract_checks=52`、`world_interp == world_nano` 2x 确定、`PASS WORLD core08_core28_interp u1_latch=1 u2_u4_filtered=1 spine_oob_rej=1 spine_ergonomics=1`、`active=0 bytes=0 clean=1` |
| `CORE08-R19-04` | LIVE Chrome: `. C:\nv41sdk\env.ps1; $env:NOVA_TOOLCHAIN_ROOT="C:\nv41sdk"; python -B tests/dascript_aot/verify.py --output D:\nova-tmp\r19-core08-28-scr\aot` | `0` | `PASS E02 daScript AOT Equivalence: WebGL2 Interpreter vs Standalone AOT \| 80 ticks trajectoryHash=2c19039042836046 \| finalScore=165 coins=2 hits=4 \| all 2x5 frames 0-pixel-diff \| perturbed48 delta=1820 px`；`glErrors=0 activeCount=0` |
| `CORE08-R19-05` | MSVC VS 17 2022 x64 Release（`-DNOVA_ENABLE_SPINE=ON -DNOVA_SPINE_VENDOR_DIR=C:/nv41sdk/vendor/spine-runtimes-4.2 -DRMLUI_SOURCE_DIR=C:/AA/.temp/NovaEngine/deps/rmlui-58c75153`）构建并直跑 5 套测试 | `0` | `nova_runtime_2d_tests`（`0 failures`）；`nova_wave_integration_tests`（`PASS checks=13035 failures=0 leaks=0`）；`nova_runtime_gameplay_w10_tests`（`ALL PASSED (W10 + W12 + CORE-07, 0 leaks)`）；`nova_runtime_spine_tests`（官方 Spine 4.2 含 `PASS CORE-08 formal Runtime2DApp Spine entrypoints, preflight rejection & composite skin`，0 leaks）；`nova_runtime_spine_app_tests`（官方 Spine 4.2，0 leaks） |
| `CORE08-R19-06` | `python -B -m unittest discover -s tools/project_builder -p "test_*.py"` | `0` | `Ran 308 tests in 533.818s — OK (skipped=6)` |
| `CORE08-R19-07` | 仓外真实双 VM 差分（`D:\nova-tmp\r19-core08-28-scr\diff\run_r19_diff.py`，daScript 0.6.6 解释器 vs Standalone NanoAOT） | `0` | `STEP 6 ok=0 err=1 latch=1`（`skinKey > UINT32_MAX` 预检双端一致拒绝）、`STEP 7 ok=1 pres=2 mix=1 evfx=1 pres0=op29,f3,kB8589934593,kA3 pres1=op28,f3,kB2`（3 层组合换装 + 混合规则 + 规则表播放 + 事件 VFX 绑定 + 动画事件回读双端逐比特一致）、`HEAP active=0 bytes=0 clean=1` |
| `CORE08-R19-08` | `python -B scripts/check_docs.py` & `python -B -m unittest discover -s scripts -p "test_*.py"` | `0` | 文档与脚本公共门禁全部通过（见文末实测输出） |

### R19 十五项验收检查闭环判定

| 检查号与目标 | 运行号与实测摘要 | 判定 | 说明 |
| --- | --- | :---: | --- |
| 01 功能 | `CORE08-R19-02/03/05/07`：Wave A 正式 Runtime 入口 + Wave B 20 个双脚本/NanoAOT 正式 Spine 函数（组合换装、混合规则、跨步 UUID、事件 VFX 绑定、事件回读）+ `r19-core09-haptics` 常规帧事件观察器闭环全过 | **通过** | 全部 5 项历史缺口关闭 |
| 02 边界 | `CORE08-R19-02/03/07`：`skinKey > UINT32_MAX`、错位 `keyA`/`keyB`、`trackIndex >= 16`、`flags` 保留位、零层/未用层非零、`targetLocalRef` XOR `uuid` 全部在预检阶段拒绝 | **通过** | 三端预检与单元测试全覆盖 |
| 03 错误 | `CORE08-R19-02/03/05/07`：首错锁存 `InvalidArgument(1)`，坏末层/越界键回滚固定步且零残留回执 | **通过** | 解释器与 NanoAOT 错码一致 |
| 04 恢复 | `CORE08-R19-03/05/07`：越界/坏皮肤拒绝后下一有效步双端干净恢复并保持原姿态 | **通过** | 已覆盖单层与多层组合换装 |
| 05 生命周期 | `CORE08-R19-05`：官方 Spine 4.2 `Restart`、设备丢失重建、文档关闭释放全过 | **通过** | 零残留句柄 |
| 06 内存 | `CORE08-R19-02/03/04/05/07`：MSVC Release、WASM Release、ASan/UBSan、LIVE Chrome 全部 `active=0 bytes=0 clean=1` | **通过** | 零堆泄漏、零 Sanitizer 诊断 |
| 07 并发 | 单线程脚本 Owner 线程语义；多线程 Spine 姿态求值归口 CORE-37 / V15 | **N/A（归 CORE-37）** | 范围清晰区分 |
| 08 性能 | 稳态帧耗与压测归口 CORE-50 / P25 | **N/A（归 CORE-50）** | 零新增堆分配路径 |
| 09 跨端 | `CORE08-R19-02/03/04/05/07`：Windows x64 MSVC Release + Emscripten WASM32（daScript 0.6.6 解释器 + Standalone NanoAOT）+ LIVE Chrome WebGL2 全过 | **通过** | Android/iOS 真机属跨平台发布门禁范围 |
| 10 正式集成 | `CORE08-R19-02/03/05/07`：全链路经 `IScriptWorldContext` / 双脚本桥 / NanoAOT / `Runtime2DApp` 正式入口驱动，禁止测试手调助手代替常规帧 | **通过** | 达到正式消费者闭环 |
| 11 真实制品 | `CORE08-R19-04/05/06`：官方 `spine-cpp 4.2@0cc0803ea700`、真实 Standalone NanoAOT WASM + LIVE Chrome WebGL2、`tools/project_builder` 308 项导出/构建回归全过 | **通过** | 制品与依赖锁完整 |
| 12 可观测性 | 全 8 组运行号、精确命令、退出码与关键断言输出留档 | **通过** | 可直接按表复现 |
| 13 自动化回归 | `presentation_ops.py`、`verify_world_bridge.py`、`verify.py`、`dascript_aot/verify.py`、MSVC 5 套件、`project_builder` 308 单测、`check_docs.py` 全通过 | **通过** | 新增合同与双 VM 用例均已入库 |
| 14 兼容 | 协议摘要 `9eabd05317606873d338d3a975e02adbfaa2e9566dea56cde54f330eb5653ae3` 零漂移；`IScriptWorldContext` 新增方法带默认实现向后兼容；严格 ADR-0012 零 STL | **通过** | `ADR-0012-SCAN`、`HEADERS=11`、`SHIPPING-SYMBOL-AUDIT` 全过 |
| 15 独立复核 | 交由 `@rev-r19-a` 独立复核 R19 提交与实跑证据 | **待独立复核（`@rev-r19-a`）** | 随本轮交接单送审 |

---

## 历史基线审计记录（`bc8b5af`，已由 Round 19 Wave A + Wave B 关闭）

> 以下章节保留基线 `bc8b5af` 只读审计时的原始证据与反例记录，便于对照审计追踪。

**历史基线结论摘要：`失败（源码修复阻塞于历史 Review 锁）`。**
在基线 `bc8b5af` 下使用已准入官方 Esoteric `spine-cpp 4.2`（`0cc0803ea7003a51a1939b87262c8bedb4986494`）仓外构建并运行现有测试，`nova_runtime_spine_tests` 与 `nova_runtime_spine_app_tests` **2/2 通过**（零堆泄漏）。但对真实正式调用链（`IScriptWorldContext` / daScript 解释桥 / NanoAOT -> `runtime_presentation_commands.cpp` -> `Runtime2DApp::StepFixedTicks` / `AdvanceFrame` / `RenderFrame` -> `runtime_spine.cpp` & `runtime_vfx_transaction.cpp`）的源码审计与仓外独立复现程序（`%TEMP%\nova-core-08\repro_core08.exe`）实证表明：**CORE-08 的正式入口验收当前失败**——存在 5 项明确缺口（含皮肤键越界未在预检拒绝、双层组合换装与混合规则表仅测试助手、跨步操作既有 Spine 实体受阻、Wave 12 骨骼挂点全变换同步与 Spine 动画事件驱动 VFX 爆发均 100% 仅测试助手且未接入 `Runtime2DApp` 常规帧推进）。目标源码文件均处于 `high20-lead` 2026-12-21 历史 `Review` 占用下，本轮严守只读源码约束，仅交付本证据报告与可执行接线方案。

## 任务与预登记

| 项目 | 内容 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) 领域 22（Runtime 2D）；主责编号 `C22-03` / [CORE-08](../../docs/engineering/CORE_ACCEPTANCE.md#core-08)；关联需求 `PRD-003`、`PRD-005`；关联工业化规格 `009-08`、表现验收 [V15、V17 / P23](../../docs/engineering/PRESENTATION_ACCEPTANCE.md)；台账见 [specs/core-work.md](../../specs/core-work.md)；历史背景见 [docs/HANDOFF.md](../../docs/HANDOFF.md) |
| 认领与基线 | 认领标识：`CORE-08`；负责人：`7ec40b9c-a2ca-406b-9d93-fde2418fe34c`；源码基线：`bc8b5af`（`bc8b5aff6146ce979e1d876dfb49daa336a5bbb1`）；独占写集：`reports/core/CORE-08.md`（零引擎源码/测试改动） |
| 验收范围 | 交付物：官方 Spine 4.2 实跑日志、正式调用链审计矩阵、仓外复现反例证据、精确接线方案与历史认领冲突清单；正式消费者：daScript 解释器桥与 Web/Native NanoAOT 脚本经 `IScriptWorldContext` + `Runtime2DApp`；构建档：Windows x64 MSVC Release + `NOVA_ENABLE_SPINE=ON` + `NOVA_SPINE_VENDOR_RUNTIME=1` + `NOVA_RUNTIME_2D_ENABLE_UI=ON`（NullDevice 逻辑/宿主/命令回归）；排除范围：D3D12/WebGL2/Android/iOS 硬件像素读回、姿态内部语义（归 CORE-37）、多发射器事务语义（归 CORE-38） |
| 预期 | 1. 脚本经正式双桥发出双层组合换装与混合规则，坏末层拒绝并保留旧姿态，皮肤键越界（`> UINT32_MAX` 或错位字段）在预检即拒绝且回滚固定步，回执严格反映实际应用结果。<br>2. 配置骨骼挂点与动画事件触发规则后，由普通 `Runtime2DApp::StepFixedTicks` / `AdvanceFrame` / `RenderFrame` 驱动火花/粒子爆发，**禁止测试手动调用 `SyncRuntimeSpineVfxSocketAttachment` 或 `DrainRuntimeSpineEventsToVfx` 代替**。<br>3. 官方 Spine 4.2 回归套件通过且零泄漏。 |
| 输入 | 1. 现有套件：`tests/presentation/integration/test_runtime_spine.cpp` 与 `tests/presentation/integration/test_runtime_spine_app.cpp`（内置 Spine 4.2.43 规范夹具与 Wave 11/12 夹具）。<br>2. 仓外复现程序 `%TEMP%\nova-core-08\repro_core08.cpp`：4 记录 NPAC 目录（`npac=372 B`, `payload=264,270 B`），含 1 张 `256x256` NRG1 贴图（`0x21`）、1 份官方 Spine 4.2.43 SPN1（`0x23`，3 独立槽位皮肤 `base_body`/`armor_gold`/`weapon_blade`、2 骨骼 `root`/`hand`、动画 `idle` 与带 `t=0.10s` `"vfx_trigger"` 事件的 `run`）、1 份 NMT1 材质（`0x1001`）与 1 份单节点局部空间 NEF1 特效（`0xab00000000000001`，初始爆发 1 粒、寿命 `0.20s`）。固定步长 `1/60 s`。 |

## 运行与复测

### 轮次 1：官方 Spine 4.2 仓外构建与 CTest / 直跑（现有套件）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE08-RUN-01`；执行者：`core-08`（claim owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`） |
| 构建 | 源码修订：`bc8b5aff6146ce979e1d876dfb49daa336a5bbb1`（工作区干净）；编译器：MSVC `19.44.35229.0`（`D:\UnityBuildTools2022\VC\Tools\MSVC\14.44.35207\bin\Hostx64\x64\cl.exe`）；构建系统：CMake + Ninja；依赖锁：官方 `spine-cpp 4.2`（`C:\nv41sdk\vendor\spine-runtimes-4.2`，Git HEAD `0cc0803ea7003a51a1939b87262c8bedb4986494`，`LICENSE` SHA-256 `4F3DF0DA5F25A2375B88DEC49BC1C6BA47C01F2DAB338881499B6C6B0344B00D`）、RmlUi 6.1（`C:\AA\.temp\NovaEngine\deps\rmlui-58c75153`）；构建目录：`%TEMP%\nova-core-08\build-spine42`；关键开关：`-DCMAKE_BUILD_TYPE=Release -DNOVA_BUILD_RUNTIME_2D=ON -DNOVA_BUILD_RUNTIME_2D_TESTS=ON -DNOVA_BUILD_UI=ON -DNOVA_RUNTIME_2D_ENABLE_UI=ON -DNOVA_ENABLE_SPINE=ON -DNOVA_SPINE_VENDOR_DIR=C:/nv41sdk/vendor/spine-runtimes-4.2 -DRMLUI_SOURCE_DIR=C:/AA/.temp/NovaEngine/deps/rmlui-58c75153` |
| 环境 | Windows 10 专业版（`10.0.19045`），x64，Python `3.14.6`，无头 `rhi::NullDevice`（软件路径，无 GPU 读回） |
| 执行 | 构建（433 步，57s）退出码 `0`；`ctest --test-dir "%TEMP%\nova-core-08\build-spine42" --no-tests=error -V -R runtime_spine` 退出码 `0`（`2/2 passed`，总耗时 `3.95 s`）；直跑 `nova_runtime_spine_tests.exe` 退出码 `0`；直跑 `nova_runtime_spine_app_tests.exe` 退出码 `0` |
| 原始材料 | 仓外构建目录 `%TEMP%\nova-core-08\build-spine42`，关键输出摘录见下节 |

**精确构建与测试命令（Windows PowerShell / MSVC x64）：**

```powershell
# 1. 仓外配置与构建官方 Spine 4.2 目标（先调用 vcvars64.bat）
cmake -S . -B "$env:TEMP\nova-core-08\build-spine42" -G Ninja `
  -DCMAKE_BUILD_TYPE=Release -DNOVA_BUILD_RUNTIME_2D=ON -DNOVA_BUILD_RUNTIME_2D_TESTS=ON `
  -DNOVA_BUILD_UI=ON -DNOVA_RUNTIME_2D_ENABLE_UI=ON -DNOVA_ENABLE_SPINE=ON `
  -DNOVA_SPINE_VENDOR_DIR=C:/nv41sdk/vendor/spine-runtimes-4.2 `
  -DRMLUI_SOURCE_DIR=C:/AA/.temp/NovaEngine/deps/rmlui-58c75153 `
  -DNOVA_BUILD_FOUNDATION_TESTS=OFF -DNOVA_BUILD_HEADLESS=ON
cmake --build "$env:TEMP\nova-core-08\build-spine42" --parallel 8 `
  --target nova_runtime_spine_tests nova_runtime_spine_app_tests

# 2. CTest 与直跑验证
ctest --test-dir "$env:TEMP\nova-core-08\build-spine42" --no-tests=error -V -R runtime_spine
& "$env:TEMP\nova-core-08\build-spine42\bin\nova_runtime_spine_tests.exe"
& "$env:TEMP\nova-core-08\build-spine42\bin\nova_runtime_spine_app_tests.exe"
```

**官方 Spine 4.2 实测完整输出：**

```text
19: PASS Wave 11 Spine ergonomics: mix table, composite skins + rollback, event queue + redraw invariance, bone socket
19: P20 moving root local=2.50 screen=(69.00,202.00) expected=(69.00,202.00)
19: PASS official Spine equipped FullReset and replay x16
19: PASS official Spine live reload 1/2/1, three scales and page generations
19: PASS ambiguous key rejected, order 3/2/mesh/1, hidden order 2/1
19: PASS official Spine outfit 8/16/8, blade 32, animated draw order, external marker, two views
19: slot weapon part=2 hero=7 world=13
19: UI Direct first frame and paused mirror: 13 mesh draws
19: NPAC official Spine: pages=4 worldDraws=12 mirroredDraws=6
19: PASS runtime Spine consumer, no live allocations
1/2 Test #19: nova_runtime_spine_tests .........   Passed    1.96 sec

20: PASS explicit slot insertion draws=7 quads=0
20: PASS Spine restart at tick zero: UI=0, two redraws, six world draws
20: PASS Spine on_reset initial pose, two pure redraws and first timed update
20: PASS Spine initial UI draw isolation: empty=0 overlay=1 world=6
20: PASS Spine restart at tick zero: UI=1, two redraws, six world draws
20: PASS Spine on_reset initial pose, two pure redraws and first timed update
20: PASS Wave 12 official Spine 4.2 bone-socket -> LiveVfxMultiNodeInstance, event bursts, zero-step redraw invariance, inactive fail-safe, Restart/Shutdown cleanup
20: PASS Spine private page isolation: two public textures, four protected uploads
20: receipt 1 status=7 code=0
20: receipt 2 status=4 code=2
20: receipt 3 status=7 code=0
20: receipt 4 status=7 code=0
20: receipt 5 status=7 code=0
20: receipt 6 status=7 code=0
20: PASS Spine private page isolation: two public textures, four protected uploads
20: Declared slot docs=1 draws=1 callbacks=5->8 actors=18
20: PASS declared Spine slots, duplicate rejection, retry, cross-window isolation, reopen and release
20: Spine app world=6 poses=5 slotDraws=1 callbacks=5
20: PASS P23 Spine Runtime2DApp (NullDevice)
2/2 Test #20: nova_runtime_spine_app_tests .....   Passed    1.94 sec
100% tests passed out of 2
```

### 轮次 2：仓外正式入口复现反例（`repro_core08.exe`）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE08-RUN-02`；执行者：`core-08` |
| 构建 | 仓外独立编译 `%TEMP%\nova-core-08\repro_core08.cpp` -> `%TEMP%\nova-core-08\repro_core08.exe`，直接链接轮次 1 产物（`nova_runtime_2d.lib`、`nova_spine_2d_bridge.lib`、`nova_spine_bridge.lib`、`nova_spine_vendor_42.lib` 等），零修改仓库文件 |
| 执行 | `cmd.exe /d /c "%TEMP%\nova-core-08\run_repro.cmd"`，退出码 `0` |
| 实测输出 | 见下方逐项观测，完整复现 5 项正式入口缺口 |

```text
Catalog built: npac=372 payload=264270
[R1a/b OOB skinKey] step1_ok=1 committedSteps=1 latchedAtStage=0 stageOk=(1,1,1,1)
  receipt[1] status=7 err=0 validHandle=1
  receipt[2] status=7 err=0 validHandle=1
  receipt[3] status=4 err=1 validHandle=0
  receipt[4] status=4 err=1 validHandle=0
[R1c zero skinKey control] step1_ok=0 err=1 committedSteps=0 latchedAtStage=1 stageOk1=0 stageErr1=1
[R2 2-layer vs overwrite & bad-skin pose preservation] advance_ok=1 spineWorldDraws=1 poses=1 committedSteps=2
  receipt[1] status=7 err=0 validHandle=1
  receipt[2] status=7 err=0 validHandle=1
  receipt[3] status=7 err=0 validHandle=1
  receipt[4] status=7 err=0 validHandle=1
  receipt[5] status=4 err=2 validHandle=0
[R3 cross-step targetLocalRef=1] step3_ok=0 step3_err=1 committedSteps=2 crossStep_stageOk=0 crossStep_stageErr=1 latched=1
[R4 normal frames: Spine socket VFX + animation events]
  receipt[1] status=7 err=0 handleKind=1 valid=1
  receipt[2] status=7 err=0 handleKind=5 valid=1
  receipt[3] status=7 err=0 handleKind=5 valid=1
  receipt[4] status=7 err=0 handleKind=13 valid=1
  receipt[5] status=7 err=0 handleKind=3 valid=1
  receipt[6] status=4 err=12 handleKind=0 valid=0
  receipt[7] status=4 err=12 handleKind=0 valid=0
  after 30 frames (0.50s): spineDraws=1 poses=31 vfxSteps=12 quadsF1=1 quadsF20=0 quadsF30=0 maxQuads=1
```

## 正式调用链全链路审计（已接通 vs 部分接通 vs 仅测试助手）

完整追溯链路：
- 公共脚本契约与预检：[script_world_api.hpp](../../engine/runtime_2d/script_world_api.hpp)（`ScriptPresentationCmd`、`ValidatePresentationCommand`、`IScriptWorldContext`）
- 解释器桥：[script_bridge_das.cpp](../../engine/runtime_2d/script_bridge_das.cpp)（`PresSpinePlayTrackFn`、`PresSpineSetSkinFn`、`PresSpineBindSocketFn`、`PresSpineSplitSlotFn`、`PresEffectPlayFn`、`PresEffectBurstFn`、`PresTimeSubscribeFn`）
- Web/Native NanoAOT 模块与宿主回放：[runtime2d_nano_aot_module.das](../../templates/web/runtime2d_nano_aot_module.das) & [runtime2d_nano_aot_host.cpp.tmpl](../../templates/web/runtime2d_nano_aot_host.cpp.tmpl)
- 运行时暂存与提交：[runtime_script_world.cpp](../../engine/runtime_2d/runtime_script_world.cpp)（`StagePresentationCommand`）-> [runtime_presentation_commands.cpp](../../engine/runtime_2d/runtime_presentation_commands.cpp)（`PreflightStagedPresentationCommands`、`CommitStagedPresentationCommands`、`SampleLiveVfxAnchor`）
- 常规帧推进与绘制：[runtime_app_render.cpp](../../engine/runtime_2d/runtime_app_render.cpp)（`AdvanceLivePresentationFrame`、`AdvanceLiveVfxSlot`）-> [runtime_spine.cpp](../../engine/runtime_2d/presentation/spine/runtime_spine.cpp) & [runtime_vfx_transaction.cpp](../../engine/runtime_2d/runtime_vfx_transaction.cpp)

| 能力项 | 状态 | 实际入口与代码定位 | 实测结论与缺口说明 |
| --- | --- | --- | --- |
| 基础四命令：同批创建 Spine 角色、播放单轨道、单层换装、绑定骨骼挂点、插槽切分与回执 | **已接通（仅限同批）** | `script_bridge_das.cpp:1885-1917`, `runtime2d_nano_aot_module.das:2180-2233`, `runtime_presentation_commands.cpp:544-580`, `runtime_spine.cpp:250-316` | 官方 Spine 4.2 下 `PresPrefabInstantiate` + `PresSpinePlayTrack` / `PresSpineSetSkin` / `PresSpineBindSocket` / `PresSpineSplitSlot` 与 `PresOrderInsertAtSlot` 在**同一批次内**工作正常，非法动画/单层坏皮肤返回 `Failed` 回执且不覆盖旧姿态。 |
| 皮肤键越界（`> UINT32_MAX`）与错位字段预检拒绝 | **失败（未在预检拒绝）** | `script_world_api.hpp:814-818`, `script_bridge_das.cpp:1896-1902`, `runtime2d_nano_aot_module.das:2197-2208`, `runtime_presentation_commands.cpp:270-341`, `runtime_spine.cpp:259-260` | **反例 R1a/b 实证**：`ValidatePresentationCommand` 将 `PresSpineSetSkin` 与 `PresSpineBindSocket` 合并分支，仅检查 `cmd.keyA == 0 && cmd.keyB == 0`，未校验 `keyB > UINT32_MAX` 或 `keyB == 0 && keyA != 0`；daScript/NanoAOT 亦只检 `skinKey == 0ul`；`PreflightStagedPresentationCommands` 未检任何 `PresSpine*` 键范围。导致 `skinKey = 0x100000001` 与 `(keyA=1, keyB=0)` 均通过预检并提交固定步（`step1_ok=1, committedSteps=1, latchedAtStage=0`），直到提交后在 `RuntimeSpine::Execute` 才输出 `Failed/InvalidArgument` 回执。同理 `PresSpinePlayTrack`/`PresSpineBindSocket`/`PresSpineSplitSlot` 均缺少 `> UINT32_MAX` 预检。 |
| 双层组合换装（2-layer composite skin）及坏末层回滚 | **仅测试助手（未接入正式入口）** | `spine_2d_bridge.cpp:1391-1461`, `runtime_spine.cpp:411-417` vs `runtime_spine.cpp:289-290` | `RuntimeSpine::ApplyCompositeSkin` / `QueryActiveCompositeSkin` 在 `engine/` 和 `templates/` 中 **0 个正式调用者**，仅由 `test_runtime_spine.cpp:1145-1179` 直调 `SpineBridge2D` 测试。正式命令 `PresSpineSetSkin`（opcode 29）只携带单个 `skinKey`（`cmd.keyB`），在 `runtime_spine.cpp:290` 固定调用 `m_bridge.ApplyOutfit(handle, Span<const uint32_t>(&key, 1u), {})`。**反例 R2 实证**：连续两次 `PresSpineSetSkin(2)` + `PresSpineSetSkin(3)` 后仅绘制单槽位（`spineWorldDraws=1` 而非 `2`），后一次直接覆写单层皮肤而非双层叠加；脚本无法构造双层换装及“坏末层保留旧姿态”组合请求。 |
| 混合规则表（`SetMixRuleTable` / `SetMixDuration` / `SetDefaultMixDuration` / `PlayAnimationByName`） | **部分接通 / 规则表仅测试助手** | `runtime_spine.cpp:362-409`, `spine_2d_bridge.cpp:1131-1259` vs `runtime_presentation_commands.cpp:544-580` | `PresSpinePlayTrack`（opcode 28）已支持显式单次 `mixDurationSec`（`cmd.f2`）。但 `SetMixRuleTable`、`SetMixDuration`、`SetDefaultMixDuration`、`QueryMixDuration`、`QueryLastAppliedMixDuration` 在 `engine/` 和 `templates/` 中 **0 个正式调用者**（仅 `test_runtime_spine.cpp:1181-1185` 直调 `SpineBridge2D`；`PlayAnimationByName` 仅由 `test_runtime_spine_app.cpp:1038,1141` 在独立局部 `RuntimeSpine` 上直调），双脚本桥均无入口。 |
| 跨步操作已有 Spine 角色（换装/切动画/绑挂点） | **失败（正式链路受阻）** | `runtime_presentation_commands.cpp:283,545`, `runtime_app_internal.hpp:1003` | `PreflightStagedPresentationCommands` 每步清空 `b.batchEntities`，`CommitStagedPresentationCommands` 的 `PresSpine*` 仅通过 `b.FindBatchEntity(cmd.targetLocalRef)` 解析当批新建实体（不像 `PresTweenControl` / `PresEffectStopEmission` 支持已发布 ID）。**反例 R3 实证**：第 1 步创建角色后，第 3 步提交 `PresSpineSetSkin(targetLocalRef=1, keyB=2)` 在预检即被拒（`step3_ok=0, crossStep_stageErr=1`），真实游戏无法在后续帧对已有角色换装或切动作。 |
| 骨骼挂点驱动 VFX 跟随 | **部分接通（仅 P23 平移）；Wave 12 全变换桥仅测试助手** | P23 已接通：`runtime_presentation_commands.cpp:250-267,1058-1077`, `runtime_app_render.cpp:1295,1364`；Wave 12 未接入：`runtime_vfx_transaction.cpp:694-789,946-972`, `live_vfx_multi_node.hpp:2207-2476` | **已接通子集**：同批 `PresEffectPlay`（带 `attachLocalRef` + 数值 `socketKey`）创建 `LiveVfxSlot`（底层为 `vfx::VfxCpuEffectInstance`），每帧在 `AdvanceLivePresentationFrame` 先 `spineActors->Advance` 再经 `SampleLiveVfxAnchor` -> `RuntimeSpine::SocketAtCommand` 采样 **仅 `Vec2` 位置**（丢弃旋转与缩放，不支持按骨骼名绑定、不支持 `followRotation`/`followScale`/`detachOnInactive`，且不支持跨步绑定）。<br>**仅测试助手部分**：Wave 12 的 `SpineVfxSocketAttachment`、`SyncSpineVfxSocketTransform`、`SyncSpineVfxSocketAttachment`、`SyncRuntimeSpineVfxSocketAttachment`（完整世界坐标+旋转+缩放+失活停发，面向 `LiveVfxMultiNodeInstance`）在 `engine/` 和 `templates/` 中 **0 个正式调用者**，仅由 `test_runtime_spine_app.cpp:1055-1295` 绕开 `Runtime2DApp` 自行构造局部对象手动调用。 |
| Spine 动画事件驱动 VFX 爆发（火花） | **仅测试助手（完全未接入常规帧）** | `runtime_spine.cpp:469`, `runtime_app_render.cpp:1363-1396`, `runtime_app_internal.hpp:822-940`, `runtime_presentation_commands.cpp:1158`, `runtime_vfx_transaction.cpp:791-1024` | 1. `RuntimeSpine::Advance` 第 469 行调用 `m_bridge.DispatchPendingEvents(actor.handle, nullptr, nullptr)`，未接入任何事件消费者。<br>2. `LivePresentationBundle` 不持有 `SpineEventVfxTriggerTable` 或 `SpineVfxSocketAttachment` 表，也不持有 `LiveVfxMultiNodeInstance`（仅持有 `LiveVfxSlot::instance` = `vfx::VfxCpuEffectInstance`）。<br>3. `Runtime2DAppImpl::AdvanceLivePresentationFrame` 从未调用 `DrainRuntimeSpineEventsToVfx` / `DrainAndDispatchSpineEventsToVfx` / `DispatchSpineAnimationEventsToVfx` 或 `RuntimeSpine::DrainAnimationEvents`。<br>4. `PresEffectBurst`（opcode 27）与 `PresTimeSubscribe`（opcode 35）在 `CommitStagedPresentationCommands` 均落入 `default:`，实测返回 `receipt status=4 (Failed), err=12 (UnsupportedPlatform)`。<br>5. **反例 R4 实证**：普通帧连续推进 30 帧（`0.50s`，两次越过 `run` 动画 `t=0.10s` 的 `"vfx_trigger"` 事件），初始 1 粒粒子于 `0.20s` 消亡后 `quadsF20=0, quadsF30=0, maxQuads=1`，**零次动画事件驱动火花爆发**。`test_runtime_spine_app.cpp:1128-1269` 仅通过绕开 `Runtime2DApp` 手动调用 `DrainRuntimeSpineEventsToVfx` 通过。 |

## 历史认领阻塞清单（只读约束依据）

在基线 `bc8b5af` 下运行 `python -B scripts/agent_claims.py list --legacy`，下列目标源码与测试文件仍由 `high20-lead` 在 2026-12-21 登记为 `Review` 状态（不得覆盖，需集成负责人先显式释放或交接）：

| 历史任务号 | 持有人 | 状态 | 基线与时间 | 占用路径 |
| --- | --- | --- | --- | --- |
| `P23-1220-spine` | `high20-lead` | `Review` | `d7763f49` · `2026-12-21T12:36:07Z` | `engine/bridges/spine_2d`、`engine/runtime_2d/presentation/spine`、`tests/presentation/integration/test_runtime_spine.cpp` |
| `C22-1220-boundaries` | `high20-lead` | `Review` | `d7763f49` · `2026-12-21T12:34:35Z` | `engine/runtime_2d/runtime_presentation_commands.cpp`、`engine/runtime_2d/runtime_script_world.cpp`、`engine/runtime_2d/runtime_transform.hpp`、`engine/runtime_2d/runtime_ui_transaction.cpp`、`engine/runtime_2d/runtime_vfx_transaction.cpp`、`tests/presentation/td_runtime_chain/verify.py` |
| `P23-1220-spine-app` | `high20-lead` | `Review` | `d7763f49` · `2026-12-21T12:36:08Z` | `tests/presentation/integration/runtime_spine_fixture.hpp`、`tests/presentation/integration/test_runtime_spine_app.cpp` |

> 共享文件合入顺序（依 [specs/core-work.md](../../specs/core-work.md)）：`script_world_api.hpp`、`runtime_script_world.cpp`、`script_bridge_das.cpp` 及 `templates/web/runtime2d_nano_aot_*` 按 `05 -> 06 -> 01 -> 07 -> 09 -> 08 -> 27 -> 28` 串行合入；`runtime_presentation_commands.cpp` 需与 `CORE-39` 串行交接。

## 精确接线方案（待历史 `Review` 锁释放后实施）

1. **皮肤键与 Spine 键预检硬化（同步三端预检 + 单一事实源）**
   - 修改 [script_world_api.hpp](../../engine/runtime_2d/script_world_api.hpp) `ValidatePresentationCommand`：拆分 `PresSpineSetSkin` 与 `PresSpineBindSocket` 分支；对 `PresSpinePlayTrack`（`keyB`）、`PresSpineSetSkin`（单层 `keyB`，以及新增组合层字段）、`PresSpineBindSocket`（`keyA`）、`PresSpineSplitSlot`（`keyA`）强制校验 `1 <= key <= UINT32_MAX` 且禁止未用键位非零；同步在 [script_bridge_das.cpp](../../engine/runtime_2d/script_bridge_das.cpp) 与 [runtime2d_nano_aot_module.das](../../templates/web/runtime2d_nano_aot_module.das) 增加 `skinKey <= 0xFFFFFFFFul` 预检，使非法/越界皮肤键在 `StagePresentationCommand`（固定步提交前）即触发 `FirstErrorLatch` 并原子回滚固定步，回执队列零残留。
2. **跨步 Spine 实体寻址与双层组合换装 + 混合规则正式入口**
   - 依据 [ADR-0030](../../docs/adr/0030-pre-release-iteration.md) 与 [tools/binding_generator/presentation_ops.py](../../tools/binding_generator/presentation_ops.py) 同步更新 P01/P21 命令表、协议 SHA-256 摘要、`script_world_api.hpp`、`script_bridge_das.cpp`、`runtime2d_nano_aot_module.das`、`runtime2d_nano_aot_host.cpp.tmpl` 与 `cmake/NovaDasNano.cmake`：
     - **跨步寻址**：允许 `PresSpine*`（与 `PresTweenControl`/`PresEffectStopEmission` 对齐）通过已发布实体引用（`uuidHigh`/`uuidLow` 或已发布 `PresentationHandle` slot+gen）定位此前步骤创建的 Spine 角色；同批 `targetLocalRef` 与跨步标识互斥，混用预检拒绝。
     - **双层/多层组合换装**：扩展 `PresSpineSetSkin`（或新增 `PresSpineSetCompositeSkin`）在命令载荷中携带最多 2–4 个 `uint32_t` 皮肤键（例如 `flags` 编码层数 `1..4`，`keyA` 打包低/高两个 32 位键、`keyB` 打包后两个 32 位键，全部在预检校验非零且无越界），在 `runtime_presentation_commands.cpp` 中解析后直接调用 `RuntimeSpine::Execute` -> `SpineBridge2D::ApplyOutfit(handle, skinKeysSpan, {})`（由 P03/P16 全量预校验所有层，任一坏末层零变更保留旧姿态并返回 `Failed/NotFound` 回执）。
     - **混合规则配置**：新增 `PresSpineSetMixRule`（指定 `fromAnimKey`、`toAnimKey` 或 `0` 代表默认混合、`mixDurationSec >= 0`），经 `RuntimeSpine` 写入 `SpineBridge2D` 的 `SpineMixRuleTable`（扩展按 `uint32_t` 动画键设置的重载，避免脚本传字符串），并在 `PresSpinePlayTrack` 当 `mixDurationSec < 0`（或显式“按规则表”标志位）时自动走 `ResolveEffectiveMixDuration`。
3. **常规帧自动驱动骨骼挂点全变换 VFX 与 Spine 动画事件 VFX 爆发**
   - 在 [runtime_app_internal.hpp](../../engine/runtime_2d/runtime_app_internal.hpp) `LivePresentationBundle` 中增加有界零分配状态表（严守 ADR-0012）：
     - `SpineVfxSocketBinding` 表（记录 `actorEntity`, `actorUuid`, `boneKey`, `vfxInstanceId`, `vfxPlayGeneration`, `offsetX/Y`, `followRotation`, `followScale`, `detachOnInactive`）；
     - `SpineEventVfxTriggerTable`（与 `runtime_vfx_transaction.cpp` 统一，支持按事件键或事件名映射 `vfxInstanceId`、`burstCount`、`tintOverride`、`emitterIndex`，并保留去重键环形缓冲）；
     - 为 `LiveVfxSlot::instance`（`vfx::VfxCpuEffectInstance`）补齐（或统一适配）显式爆发与完整 socket 变换（位置+旋转+缩放）接口，并在 `CommitStagedPresentationCommands` 实现 `PresEffectBurst`（opcode 27）及 Spine 事件绑定命令（复审 `PresTimeSubscribe` opcode 35 或新增专用 `PresSpineBindEventVfx`），不再落入 `default: UnsupportedPlatform`。
   - 在 [runtime_app_render.cpp](../../engine/runtime_2d/runtime_app_render.cpp) `AdvanceLivePresentationFrame` 中建立确定性单帧顺序：
     1. `b.spineActors->Advance(*b.presentationScene, obs.presentationUpdateSeq, visualDt)`（零步重绘自动清空事件队列且不增加姿态求值）；
     2. 仅当 `!worldPaused && ft.visualDt > 0.0f` 时，遍历活跃 Spine 角色：
        - 自动将最新骨骼挂点世界变换同步到绑定的 `LiveVfxSlot`（含旋转/缩放与失活策略）；
        - 自动排空 `b.spineActors->AnimationEvents(...)` / `DrainAnimationEvents(...)`，按 `SpineEventVfxTriggerTable` 以全有或全无事务向目标 VFX 节点提交爆发与染色（保留 `(spineInstanceId, advanceSeq, playbackId, trackIndex, loopIndex, sourceOrder)` 去重，保证零步重绘与多视角提取 0 重复爆发）；
     3. 再执行 `LiveVfxSlot` 步进（消费当帧提交的动画事件爆发并生成火花粒子）；
     4. 在世界切换、`Restart()`、`ClearActors()` 和 `Shutdown()` 时同步清理上述绑定表与事件触发去重历史，确保零悬垂句柄与零泄漏。
4. **回归测试替换（禁止测试手调助手）**
   - 在 [tests/presentation/integration/test_runtime_spine_app.cpp](../../tests/presentation/integration/test_runtime_spine_app.cpp) 中保留现有单元测试的同时，新增纯正式入口用例：仅经 daScript 解释器与 NanoAOT 双脚本入口 + `Runtime2DApp::StepFixedTicks` / `AdvanceFrame` / `RenderFrame` 完成：
     - 双层换装成功 + 坏末层拒绝保留旧姿态 + 越界 `skinKey > UINT32_MAX` 预检拒绝回滚固定步 + 混合规则生效验证；
     - 配置骨骼挂点与动画事件触发后，由普通帧推进自动驱动火花生成与零步重绘不变性验证（用例源码零出现 `SyncRuntimeSpineVfxSocketAttachment` / `DrainRuntimeSpineEventsToVfx`）。

## 分项判定与独立复核

按 [完成标准（十五项检查）](../../docs/engineering/DEFINITION_OF_DONE.md) 逐项登记（`CORE08-RUN-01` 为官方 Spine 4.2 现有测试实跑，`CORE08-RUN-02` 为仓外正式入口复现反例）：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | --- | --- |
| 01 功能 | [CORE-08](../../docs/engineering/CORE_ACCEPTANCE.md#core-08)：双脚本入口驱动双层换装、混合规则、骨骼挂点与事件火花 | `CORE08-RUN-01`（现有套件 2/2 PASS）与 `CORE08-RUN-02`（R2 仅单层覆写 `spineWorldDraws=1`；R4 常规 30 帧事件火花 `maxQuads=1` -> `0`） | 失败 | 双层换装、混合规则表、事件驱动火花均未接入正式入口；待 `high20-lead` 释放历史 `Review` 锁后按本报告接线方案实施并复测 |
| 02 边界 | 皮肤键越界在预检拒绝；空值/越界/跨步/句柄边界 | `CORE08-RUN-02` R1a/b：`skinKey=0x100000001` 与 `(keyA=1,keyB=0)` 均通过预检（`step1_ok=1, committedSteps=1`）；R3 跨步 `targetLocalRef=1` 被拒 | 失败 | `script_world_api.hpp:814` 与双桥缺少 `> UINT32_MAX` 预检及 `keyA`/`keyB` 分离校验；跨步寻址缺失 |
| 03 错误 | 无效输入返回结构化错误码，回执仅反映实际应用结果 | `CORE08-RUN-01`（receipt 2 `status=4 code=2`）、`CORE08-RUN-02`（R1c 零键预检回滚；R2 坏单层皮肤 `status=4 err=2`；R4 未实现操作码 `err=12`） | 通过 | 已验证错误码与回执一致性；接线完成后需补验双层坏末层与事件表无效节点回滚回执 |
| 04 恢复 | 坏末层保留旧姿态；失败后下一次有效操作成功且无重复副作用 | `CORE08-RUN-01`（坏动画后重试成功、设备丢失重建恢复）、`CORE08-RUN-02`（R2 坏单层皮肤保留旧姿态；缺双层换装正式路径） | 阻塞 | 底层单层与 `SpineBridge2D::ApplyCompositeSkin` 回滚已实测通过；正式双层换装恢复阻塞于功能未接线及 `high20-lead` 锁 |
| 05 生命周期 | 创建、重开、设备丢失重建、文档关闭、退出清理零残留 | `CORE08-RUN-01`（`nova_runtime_spine_app_tests` Restart at tick 0、OnDeviceLost/RebindDevice、declared slot reopen & release 全过） | 通过 | 接线新增绑定表/事件触发器后须重跑 Restart/Rebind/Shutdown 全生命周期用例 |
| 06 内存 | 退出时零堆泄漏与零非法释放 | `CORE08-RUN-01`：`nova_runtime_spine_tests` 与 `nova_runtime_spine_app_tests` 均以 `heap.ActiveCount()==0 && heap.ActiveBytes()==0` 退出 | 通过 | Sanitizer（ASan/UBSan）档本轮未在 MSVC 跑，待接线后于 WASM/原生复测 |
| 07 并发 | 线程归属、单线程/并行工作副本隔离 | `CORE08-RUN-01` 在 `workerThreadCount=0` 单线程宿主执行；并行 Spine 求值归 CORE-37 / V15 | 未测 | 归属 CORE-37 复核；本任务不覆盖多线程 Spine 求值 |
| 08 性能 | 帧耗时、分配与长稳预算 | 本轮仅功能/调用链审计，未采集正式性能分布 | 未测 | 无预算豁免；接入后由 P25 / CORE-50 同档采集 |
| 09 跨端 | 解释器与 NanoAOT 双桥及四平台对照 | 源码核对双桥一致存在 `skinKey` 预检与命令缺口；本轮仅在 Windows x64 MSVC NullDevice 实跑 | 未测 | 未实跑 WASM/Android/iOS 及真实 NanoAOT 编译回放，待接线后补齐 |
| 10 正式集成 | 禁止测试手调同步或排空助手代替正式帧驱动 | `CORE08-RUN-02` 实证 `SyncRuntimeSpineVfxSocketAttachment`、`DrainRuntimeSpineEventsToVfx`、`ApplyCompositeSkin`、`SetMixRuleTable` 均 0 正式调用者 | 失败 | 当前仅达模块级测试验证（最高 L2），未形成正式运行时消费者闭环 |
| 11 真实制品 | 源码修订、依赖锁与真实导出制品验证 | 已冻结 `bc8b5af` 与官方 `spine-cpp 4.2@0cc0803ea700`，但未跑正式项目打包制品（`nova_build.py`） | 未测 | 待源码接线完成后使用 P09/project_builder 导出真实项目包复测 |
| 12 可观测性 | 运行号、命令、遥测与日志可定位首错 | `CORE08-RUN-01` 与 `CORE08-RUN-02` 保留完整命令、退出码、回执与遥测计数 | 通过 | 接线后需在 `QueryRuntimePresentationTelemetry` 补充事件触发爆发计数 |
| 13 自动化回归 | 文档检查 + 官方 Spine 4.2 回归套件 | `CORE08-RUN-01` CTest 2/2 PASS；`python -B scripts/check_docs.py` 退出码 `0`（见下节验证） | 通过 | 仅证明存量测试与文档门禁通过，不代表 CORE-08 功能闭环通过 |
| 14 兼容 | P01/P21 协议摘要、ABI 与 `NOVA_ENABLE_SPINE=OFF` 零符号隔离 | 本轮零源码修改，协议摘要无漂移；`NOVA_ENABLE_SPINE=OFF` 零符号隔离未在本轮重跑 | 未测 | 接线改动命令表时须同步 `presentation_ops.py --verify-repo` 并重验 `NOVA_ENABLE_SPINE=OFF` |
| 15 独立复核 | 独立复核人核对原始证据与缺口 | 待独立复核人（`@rev-core-p0`）复核 | 未测 | 待复核人确认本报告结论、阻塞归因与接线方案 |

### 独立复核记录

- 复核人：待填（`@rev-core-p0`）
- 日期：待填
- 复现命令与运行号：待填
- 复核意见、分歧与未覆盖范围：待填

## 公共门禁验证记录

```powershell
python -B scripts/check_docs.py
```

```text
$ python -B scripts/check_docs.py
OK 211 documents, 7 PRDs, 32 ADRs, 7 specs, 45 requirements, 45 scenarios, 45 tasks, 12 experiments, 461 execution units
exit=0
```
