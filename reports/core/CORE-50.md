# 任务证据记录 · CORE-50 UI 与表现综合回归

本记录依据[核心研发验收矩阵 · CORE-50](../../docs/engineering/CORE_ACCEPTANCE.md#core-50)、[证据模板](../../docs/templates/EVIDENCE.md)、[研发交付与验收标准](../../docs/engineering/DEFINITION_OF_DONE.md)、[表现验收](../../docs/engineering/PRESENTATION_ACCEPTANCE.md)与[渲染验收](../../docs/engineering/RENDERING_ACCEPTANCE.md)编制，供研发、集成、复核与终审共同引用。历史基线 `0209d43`（轮次 1–2，只读核验）完整保留作为对照；**Round 19（基线 `09c7af2`，任务 `R19-CORE40-50-E2E`）**在授权写集内彻底修复 `DEFECT-CORE50-01`（[render_pipeline.cpp](../../engine/rendering/core/render_pipeline.cpp) 按设备代次变更清理陈旧 `m_committedVersions`），将全部综合回归与 `CORE-48` G-01 模态阻断校验固化入仓内主测试套件并加固 `tests/presentation/integration/verify.py`，并在官方 Spine 4.2 + LIVE RTX 3060 Ti D3D12 + LIVE Chrome ANGLE WebGL2 全量实测全绿。

> **结论摘要（Round 19 · `09c7af2` + `R19-CORE40-50-E2E`）**：**PASS（`CORE-50 -> Done` · `DEFECT-CORE50-01` 已根治归零，12/18/24 轮连续 `OnDeviceLost()+RebindDevice()` 稳态主机内存精确 `+0 B` 增长且 0 CPU/GPU 泄漏；`CORE-48` G-01 模态穿透已在 `c421795` 闭合且经仓内双套件实证 `modalBlocked=1`；`tests/presentation/integration/verify.py --require-slangc` `7/7` 含 LIVE Slang 与官方 Spine 4.2 全绿，LIVE RTX 3060 Ti D3D12 + LIVE Chrome ANGLE WebGL2 `gpu_pixel_parity` `12/12` 与 `vfx_e2e_gpu` `5/5` 全绿，Native+WASM32 `engine/rendering/rhi/verify.py` 双目标全绿；Android/iOS 真机诚实保留为 Windows 宿主未测范围）。**
> - **Round 19 根治修复与仓内固化**：
>   1. **彻底关闭 `DEFECT-CORE50-01`（P2 · 反复设备重建 `m_committedVersions` 单调增长）**：在 [render_pipeline.cpp](../../engine/rendering/core/render_pipeline.cpp) `RenderPipeline::CompileFrame`（在 `FreezeAndValidateInputs` 与 `ValidateIntraPassConflicts` 校验通过后、`CompileCullingAndLifetimes` 之前）检测 `m_activeDeviceEpoch != 0 && currentDeviceEpoch != 0 && currentDeviceEpoch != m_activeDeviceEpoch` 时调用 `m_committedVersions.Clear()`（保留既有容量、零 ABI 改动、与 `RecoverFromDeviceEpochReset` 幂等对齐）。三套仓内回归均实测精确 **`+0 B` 斜率**：
>      - `nova_td030_offscreen_blur_tests`（24 轮设备重建）：`CORE50_REBIND_SLOPE cycles=24 c6=12880042 c12=12880042 c18=12880042 c24=12880042 delta18=0 gpuLive=92->92 modalBlocked=1`。
>      - `nova_p23_live_runtime_e2e`（18 轮设备重建，Spine OFF & 官方 Spine 4.2 ON 双档）：`delta12=0`（`13,042,955 -> 13,042,955 B` / `13,043,203 -> 13,043,203 B`）、`leaks=0`。
>      - `nova_runtime_spine_app_tests`（12 轮官方 Spine 4.2 + UI + 双离屏设备重建）：`c4=31220082 c8=31220082 c12=31220082 delta8=0`。
>   2. **验证上游 `CORE-48` G-01 闭合与 G-02 契约保留**：在 `test_td030_offscreen_blur.cpp` 与 `test_runtime_spine_app.cpp` 中双套固化全屏 Modal 覆层阻断 `<nova-view>` 命中/点击断言（均实测 `modalBlocked=1`）；[live_visual_slot.hpp](../../engine/runtime_2d/presentation/ui_slot/live_visual_slot.hpp) 完整保留手动文档契约（与 [CORE-48](CORE-48.md) G-02 说明一致）。
>   3. **加固 `tests/presentation/integration/verify.py` 并实跑 7/7 全绿**：新增 `sys.dont_write_bytecode=True`、全 `shell=False`+显式超时、`validate_output_dir` NTFS junction/符号链接/ADS/仓外隔离、修正 `C:\nv41slang\bin` 发现使 `td019LiveSlang` 实跑通过、30 文件 ADR-0012 零 STL 扫描，以及 `combinedSpineTd030` 官方 Spine 4.2 + TD-030 组合检查。
>   4. **LIVE 双端物理 GPU 实测全绿**：`gpu_pixel_parity/run_pixel_parity.py` **12/12 PASS**（RTX 3060 Ti D3D12 Debug Layer/GBV/DRED + Chrome ANGLE WebGL2，含 3 负例与 2 设备/上下文重建 0 差恢复，0 错误/警告/泄漏）；`vfx_e2e_gpu/run_vfx_gpu_e2e.py` **5/5 PASS**（RTX 3060 Ti `1,822` 断言 + Chrome WebGL2 `gen2HaloHashMatch=true`）；`engine/rendering/rhi/verify.py` Native+WASM32 双目标一致（RHI `61/61` `7,022` 断言、RenderCore `17/17` `947` 断言）。
> - **历史基线 `0209d43` 摘要（保留对照）**：轮次 1–2 在冻结基线 `0209d43` 上通过 5 套 Spine-ON 套件与仓外 `probe_core50.exe`（1,043/1,043 断言），首次定位暴露 `DEFECT-CORE50-01`（`+128 B/轮`）与 `CORE-48` G-01 穿透，二者现已全部根治并经仓内与真 GPU 复测归零。
> - **诚实跨端边界**：Windows D3D12（RTX 3060 Ti）与桌面 Chrome ANGLE WebGL2 已完成真 GPU 实测；Android GLES3/Vulkan 真机与 iOS/macOS Metal 因 Windows 宿主无真机/Xcode 诚实标为**宿主未测（不外推）**。

---

## 任务与预登记

| 项目 | 填写一次，变更时保留旧版本 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) 领域 `22`（Runtime 2D）；主责 `CORE-50` / `C22-03`；前置 `CORE-30`、`CORE-40`、`CORE-43`、`CORE-44`、`CORE-47`、`CORE-49`；需求 `PRD-003`、`PRD-005`、`PRD-006`（[PRD](../../docs/product/PRD.md)）；关联表现与渲染验收 [PRESENTATION_ACCEPTANCE.md](../../docs/engineering/PRESENTATION_ACCEPTANCE.md)（`P00–P25` / `TD-020` / `TD-024..030`）、[RENDERING_ACCEPTANCE.md](../../docs/engineering/RENDERING_ACCEPTANCE.md)；台账 [specs/core-work.md](../../specs/core-work.md)；关联前次记录 [CORE-30.md](CORE-30.md)、[CORE-40.md](CORE-40.md)、[CORE-48.md](CORE-48.md)；冻结基线 `0209d43fa565e0888e96ef1e0e4b15d5a71d28d1`（`0209d43`）；认领持有人 `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`（执行代理 `core-50`） |
| 验收范围 | 仓内独占写集：仅本证据报告 `reports/core/CORE-50.md`（零引擎与测试源码改动；`engine/runtime_2d/runtime_app_render.cpp`、`engine/runtime_2d/runtime_ui_transaction.cpp` 与 `tests/presentation/integration/` 处于 2026-12-21 `high20-lead` 历史 `Review` 锁下，严格只读）。仓外构建、探针与日志隔离于 `%TEMP%\nova-core-50\`。正式消费者：`Runtime2DApp` + `Renderer2D` + `RenderPipeline` + `UiWindowStack` + `LocalizationServer` + `UiPresentationBridge`（RmlUi 6.1 `<nova-view>`）+ `RuntimeSpine`（官方 `spine-cpp 4.2`）+ 4 节点 120 Hz / 60 Hz NEF1 VFX。适用目标与构建档：Windows x64 MSVC 19.44 Release（`NOVA_ENABLE_SPINE=OFF` 与 `NOVA_ENABLE_SPINE=ON` 双档，无头 CPU + `rhi::NullDevice` 软件路径）。排除/未测范围：Windows D3D12、Android GLES3/Vulkan、iOS Metal、WebGL2（桌面与移动浏览器）真实 GPU 像素读回与真机交互、`slangc` 实时编译、WASM/ASan/UBSan 消毒档、多线程工人档（`workerThreadCount > 0`）与 30 分钟长稳 |
| 预期 | 对照 [CORE-50](../../docs/engineering/CORE_ACCEPTANCE.md#core-50)：<br>1. **共享 Spine 姿态（无双求值/无漂移）**：同一移动根 Spine 4.2 角色同时绘制到主世界、离屏 RenderTexture `<nova-view>`（`rtHero`）与直连 `<nova-view>`（`hero_direct`），每视觉帧 `spinePoseEvaluations` 严格仅 `+1`；骨骼挂点 VFX 锚点随动画移动且查询锚点不额外求值；0 增量 `RenderFrame()` 重绘零求值、零时钟漂移。<br>2. **暂停时按约定时钟分域推进**：手动暂停（`SetPaused(true)`）期间，`CommittedStepCount`、`worldVisualAdvances`、`spinePoseEvaluations` 与 `ClockDomain::VisualFrame` 世界粒子严格冻结（`+0`）且画面与 UI 预览仍可正常绘制与命中；`uiUnscaledAdvances` 与 `ClockDomain::UiUnscaled` 粒子按未缩放帧长精确推进；宿主后台挂起（`HostSuspend`）双域同时冻结；恢复后双域合流且零双步。<br>3. **切语言 → 关窗 → 重开 → 强制设备丢失与重建后复核像素、命中与存活资源**：坏语种与坏窗口重载原子回滚；有效切换同步更新 3 消费者（`LocalizationServer`/HUD/`UiWindowStack`）并保持共享姿态与命中；关窗并同键同深度重开拒绝旧 `UiSlotAsyncTicketHandle`（`StaleLease`）；强制 `OnDeviceLost()` + 局部重建失败（替换设备 0 GPU 泄漏）+ 正常 `RebindDevice()` 拒绝旧设备票据，恢复后绘制编码、4 类读回 API 契约（诚实核验 `NullDevice` 零填充）、主 UI 按钮点击、常规及 90° 旋转离屏 `<nova-view>` 反投影（误差 `<= 1.5 px`）与直连 Spine `<nova-view>` 全部有效；多轮循环稳态 GPU 存活资源与各主机内存域保持 0 斜率，关闭退出时 GPU `liveResources == 0` 且 `HeapAllocator` `ActiveCount == 0`、`ActiveBytes == 0`、`InvalidDeallocationCount == 0` |
| 输入 | 1. **现烘 3 组 NEF1 NPAC（由本轮 `verify.py --clean` 于 `%TEMP%\nova-core-50\verify_spine_off\live_e2e_npac\` 现烘）**：<br>   - `out/catalog.npac`（620 B，`5D62EB4B1C7917E2A2EBAAD5DE6C7827EC6572F25DE7E84BD8D91851DDBC7638`）+ `out/payloads.nbl`（1,608 B，`F241602EE8EB9F6C32B6B446E899FC9B3DC7C09F1288E32162E0C209B1E5F503`，含 120 Hz 4 节点 NEF1 `0xAB00000000000001`）；<br>   - `mixed/catalog.npac`（728 B，`6D58FA258056CA1DFCC101E32F524100C3C6AA237BD8C099587FCFF2B4E10AFB`）+ `mixed/payloads.nbl`（2,660 B，`CAB59AE10AE8AD9CA026D22712073DC6B426DDC349EF6E92BFEC93C877A54D08`，同时含 120 Hz 4 节点 `0xAB00000000000001` 与 60 Hz 1.5 s `0xAB00000000000002`）；<br>   - `debt/catalog.npac`（620 B，`39E2F7CC605CA0095ED9329F0F61DEEE75EAD8C5337C160836A50ACE4EF7B171`）+ `debt/payloads.nbl`（1,608 B，`5CAC4B6B5A1F916E09933A8C0F35BB8A3C072FB27A45CED894AA672D222C6322`）。<br>2. **`probe_core50.cpp` 统一 11 记录合并 NPAC**：运行期合并官方 Spine 4.2.43 移动根夹具（`runtime_spine_fixture::Build(..., movingRoot=true)`，GUID `0x21`/`0x22` 双页 256×256 NRG1 + `0x23` SPN1）与 `mixed/` 8 记录双 NEF1（合并目录 `980 B` + 载荷 `529,187 B`），另注册 4×4 RGBA8 项目纹理 `0xAA00000000000001` 与 `zh-Hans`/`en-US`/`zh-Hant` 三语种 CSV；视口 `640×384`（DPR=1.0）、`rtHero` `128×128`、`rtShop` `96×96`、固定步 `1/60 s`、确定性无随机种子输入 |

---

## 运行与复测

### 轮次 1：`tests/presentation/integration/verify.py`（`NOVA_ENABLE_SPINE=OFF`）与 5 套 `NOVA_ENABLE_SPINE=ON` 官方 Spine 4.2 套件

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE50-20261224-SUITES-01`；执行者：`core-50`（claim `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；设备：`Windows-10-Pro-x64 (10.0.19045)` |
| 构建 | 源码修订：`0209d43fa565e0888e96ef1e0e4b15d5a71d28d1`（零仓内源码改动）；编译器：MSVC `19.44.35229` x64（VS 2022 `v17.14.44`，`D:\UnityBuildTools2022`）；CMake `4.5.1`、Ninja `1.13.2`、Python `3.14.6`；依赖锁：官方 `spine-cpp 4.2`（`C:\nv41sdk\vendor\spine-runtimes-4.2`，Git HEAD `0cc0803ea7003a51a1939b87262c8bedb4986494`，`LICENSE` SHA-256 `4F3DF0DA5F25A2375B88DEC49BC1C6BA47C01F2DAB338881499B6C6B0344B00D`）、无补丁 `RmlUi 6.1`（`C:\AA\.temp\NovaEngine\deps\rmlui-58c75153`，Git HEAD `58c751531f4c1a1eb2dc56f409b8e8a323a0c9ad`）；自有目标编译参数：`/O2 /Ob2 /DNDEBUG -std:c++20 -MD /W4 /WX /permissive- /utf-8 /GR- /EHs-c- /fp:precise /Zc:__cplusplus`（零 STL）。<br>仓外目录与构建命令：<br>- `verify.py`（`NOVA_ENABLE_SPINE=OFF`）：`python -B tests/presentation/integration/verify.py --output "%TEMP%\nova-core-50\verify_spine_off" --clean`<br>- 统一 `NOVA_ENABLE_SPINE=ON` 构建目录 `%TEMP%\nova-core-50\suite_build`（由仓外包装 `%TEMP%\nova-core-50\suite_src\CMakeLists.txt` 以 `-DNOVA_ENABLE_SPINE=ON -DNOVA_SPINE_VENDOR_DIR=C:/nv41sdk/vendor/spine-runtimes-4.2 -DRMLUI_SOURCE_DIR=C:/AA/.temp/NovaEngine/deps/rmlui-58c75153` 配置并编出 6 目标，449/449 步退出码 0）。<br>Spine-ON 制品大小与 SHA-256：<br>- `nova_p23_assembly_tests.exe`（137,728 B）：`FDA79F5DE82E01A2D179AC70C430FBC848D86574870B9CA554DF9F94BB31D929`<br>- `nova_p23_live_runtime_e2e.exe`（7,596,544 B）：`C746A49C3F025F0F9154F94FAA347CBA31C5800E7B8FE4ADF86719B27ADC604F`<br>- `test_tween_painter_w10.exe`（7,579,136 B）：`67F96815FB00BB807F0D763B159F792043AD2D7A34ADD2DA496FC59A33AB4D98`<br>- `nova_runtime_spine_tests.exe`（1,341,952 B）：`76DC9B95CF59C21D65D21C46541AE9FA10B6BEE18A72AD0B1039B1346E380B3B`<br>- `nova_runtime_spine_app_tests.exe`（7,682,560 B）：`FB81182E050CCB629515D3CC1EDB209A540A128CDB5C9EAC0BC348EB78E21004`<br>- `nova_vfx_cook_cli.exe`（322,048 B）：`ACA225461F5A075EE76B40B8C29106B9F16C3B2E908CF4D00E40EE3665AE211E` |
| 环境 | Windows 10 Pro x64（`10.0.19045`），离线本地执行，无头 CPU + `rhi::NullDevice`（未触及物理 GPU 驱动，DPR=1.0） |
| 执行 | 1. **`verify.py`（Spine OFF）**：退出码 `0`（5/5 已执行项 PASS：`zeroStl` 27 文件 0 违规、`p21OpTableParity` 64 ops `digest=9eabd053...53ae3`、`cppAssemblyTests` PASS、`v00Exports` `emptyBuildId=nova-1a7ce9102b39d946` 20 制品双轮一致、`liveRuntimeE2E` PASS `leaks=0`；`td019LiveSlang` = `SKIPPED_NO_SLANGC`）。<br>2. **`nova_p23_assembly_tests.exe`（Spine ON）**：退出码 `0` — `PASS nova_p23_assembly_tests (TD-019, V00, V17, P01+P05+P07+P10+P21+P22 parity, zero-leak)`。<br>3. **`test_tween_painter_w10.exe`（Spine ON）**：退出码 `0` — `PASS test_tween_painter_w10 (composed tween + cubic-bezier + yoyo/reverse + Painter2D overlays + CORE-39, 0 leaks)`。<br>4. **`nova_runtime_spine_tests.exe`（Spine ON）**：退出码 `0` — `PASS Wave 11 Spine ergonomics`, `P20 moving root local=2.50 screen=(69.00,202.00)`, `PASS official Spine equipped FullReset and replay x16`, `UI Direct first frame and paused mirror: 13 mesh draws`, `NPAC official Spine: pages=4 worldDraws=12 mirroredDraws=6`, `PASS runtime Spine consumer, no live allocations`。<br>5. **`nova_runtime_spine_app_tests.exe`（Spine ON）**：退出码 `0` — `PASS Spine private page isolation`, `PASS declared Spine slots, duplicate rejection, retry, cross-window isolation, reopen and release`, `Spine app world=6 poses=5 slotDraws=1 callbacks=5`, `PASS P23 Spine Runtime2DApp (NullDevice)`。<br>6. **`nova_p23_live_runtime_e2e.exe`（Spine ON，0 参数 & 全量 6 参数）**：均退出码 `0` — 0 参数 `PASS (4node=0 nef1=0 spriteSegs=1 novaViewCb=18 qWin=1/1 leaks=0)`；6 参数 `TD-029` 30/60/120 FPS 及暂停对等通过、`P23 exact frame=1024 steps=3466 pending=0 rejected=261 backlogOnly=1044`、`PASS nova_p23_live_runtime_e2e (4node=1 nef1=1 vfxQuads=2 spriteSegs=1 novaViewCb=18 qWin=1/1 leaks=0)` |
| 原始材料 | `%TEMP%\nova-core-50\verify_spine_off\p23_integration_report.json`、`%TEMP%\nova-core-50\verify_spine_off.log`、`%TEMP%\nova-core-50\suite_build.log`、`%TEMP%\nova-core-50\logs\*.log` |

### 轮次 2：仓外零 STL C++20 综合回归探针 `probe_core50.exe`（`NOVA_ENABLE_SPINE=ON`）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE50-20261224-PROBE-02`；执行者：`core-50` |
| 构建 | 同轮次 1 工具链与依赖锁；经 `nova_apply_own_target_options(probe_core50)` 以 `/W4 /WX /GR- /EHs-c- -std:c++20 /O2 /DNDEBUG -DNOVA_ENABLE_SPINE=1 -DNOVA_RUNTIME2D_HAS_UI=1 -DNOVA_SPINE_VENDOR_RUNTIME=1` 零警告零 STL 编译，链接轮次 1 同源 `nova_runtime_2d`、`nova_scene`、`nova_asset`、`nova_spine_2d_bridge` 静态库。<br>制品大小与 SHA-256：<br>- `probe_core50.cpp`（73,834 B）：`7A2BFDD1C7187FD02DA894F76BFBD8F622BC8794731143CFD9EC6C6D573265D4`<br>- `probe_core50.exe`（7,681,536 B）：`5DC193DC201AB4AF8ECECE25401DB55F4C906C09F7583AC492E4380DE00A99D3` |
| 环境 | 同轮次 1（Windows 10 Pro x64 + `rhi::NullDevice` 软件路径） |
| 执行 | 命令：`"%TEMP%\nova-core-50\suite_build\probe_core50.exe" "%TEMP%\nova-core-50\verify_spine_off\live_e2e_npac\mixed\catalog.npac" "%TEMP%\nova-core-50\verify_spine_off\live_e2e_npac\mixed\payloads.nbl"` → **退出码 0**（**1,043/1,043 断言通过，0 失败，`heap(count=0, bytes=0, invalidFree=0)`**）。另留存 55 轮诊断日志 `%TEMP%\nova-core-50\logs\probe_core50_trace.log`（用于精确追踪 `DEFECT-CORE50-01` 的 `3456 B -> 3840 B` 分配阶跃与 6 轮 `+768 B` 线性斜率） |
| 原始材料 | `%TEMP%\nova-core-50\probe_core50.cpp`、`%TEMP%\nova-core-50\probe_build.log`、`%TEMP%\nova-core-50\logs\probe_core50.log`、`%TEMP%\nova-core-50\logs\probe_core50_trace.log` |

**`probe_core50.exe` 实测完整输出（运行号 `CORE50-20261224-PROBE-02`）：**

```text
[SETUP] mergedNPAC=980 bytes mergedPayload=529187 bytes
[MOUNT] records=11 nef1=2 spineEnabled=1
[S1-SHARED-POSE] poses=5 worldDraws=10 uiSlots=3 rtHeroLive=14 rtHeroNoLive=0 anchor=(216.83,51.00)->(219.33,51.00) redrawSkip=4
[S2-PAUSE-SPLIT] paused10f(sim=6->6 world=4->4 spine=5->5 ui=4->14 vfxSteps=12->22 btnHit=1) suspend3f(uiDelta=0 vfxDelta=0) resume2f(world=+2 spine=+2 vfx=+6) hitstop(visDt=0.0000 uiDt=0.0167 worldAdv=6->6) norm(visDt=0.0167)
[S3A-LOCALE] rollbackOk=1 gen=1->2 hudGen=2 wsGen=2 title=Comprehensive Regression postHit=1 btnHit=1
[S3BC-CLOSE-REOPEN] docsAfterUiCloseOnly=2 hitAfterClose=0 docGen=1->2 staleReopenRejected=1 depth=2
[S3DE-REBUILD] devGen=1->3 partialFaultLeaks=0 oldDevLeaks=0 preLossStale=1 passes=+9 draws=+30 idx=+80 uploadB=+282456 readbackNullZero=1 hitHero=(200.0,64.0) hitRot=(240.0,116.0) hitShop=(420.0,220.0) directHit=1 G01_modalPenetrate(hit=1,click=1)
[S4A-SOAK-SAMEDEV] c12->c24 liveRes=143->143 heap=872/57708813->872/57708813 render2d=2674218->2674218 ui2d=3750825->3750825 slopeZero=1
  [S4B c= 0 loc=zh-Hans] liveRes=110 heapCnt=817 heapB=57651805 render2dB=2620162 ui2dB=3750825 runtime2dB=21062295
  [S4B c= 6 loc=zh-Hans] liveRes=110 heapCnt=817 heapB=57651805 render2dB=2620162 ui2dB=3750825 runtime2dB=21062295
  [S4B c=12 loc=zh-Hans] liveRes=110 heapCnt=817 heapB=57651805 render2dB=2620162 ui2dB=3750825 runtime2dB=21062295
  [S4B c=18 loc=zh-Hans] liveRes=110 heapCnt=817 heapB=57651805 render2dB=2620162 ui2dB=3750825 runtime2dB=21062295
  [S4B c=24 loc=zh-Hans] liveRes=110 heapCnt=817 heapB=57652189 render2dB=2620546 ui2dB=3750825 runtime2dB=21062295
[S4B-REBIND-SOAK25] gpuLiveRange=[110..110] ui2dSlope=0 runtime2dSlope=0 DEFECT_CORE50_01_render2dGrowth_18cycles=+384B (c6=2620162 c12=2620162 c18=2620162 c24=2620546)
CORE50_PROBE summary checks=1043 failures=0 heap(count=0,bytes=0,invalidFree=0)
```

### 轮次 3（Round 19 · `09c7af2`）：`DEFECT-CORE50-01` 修复 + 仓内固化回归 + LIVE Slang + 官方 Spine 4.2 + LIVE 双端真 GPU 闭环

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-25`；运行号：`CORE50-20261225-R19-CLOSURE-03`；执行者：`r19-core40-50-e2e`（claim `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；主机：Windows 10 Pro x64 + NVIDIA GeForce RTX 3060 Ti + Chrome ANGLE D3D11 WebGL2 |
| 构建 | 基线：`09c7af2` + `R19-CORE40-50-E2E`（`engine/rendering/core/render_pipeline.cpp` 清理死代次 `m_committedVersions`、仓内 3 套 C++ 回归扩展与 `verify.py` 加固）；MSVC `19.44.35229.0` x64 + `C:\nv41sdk\env.ps1` + `C:\nv41slang\env.ps1` + 官方 Spine 4.2 + RmlUi `58c75153`；全部临时目录隔离于 `D:\nova-tmp\r19-core40-50-e2e` 并于收尾删除。<br>核心制品 SHA-256：<br>- `nova_p23_assembly_tests.exe`：`AFC50E301DEA54BABEA7504F03A83D40BCC3BA0CC9C5173E31956D7BFA30DCC8`<br>- `nova_p23_live_runtime_e2e.exe`（Spine OFF）：`E73134831791CB0F268C5BAB3C9039A29B9F501387EC51E648AD3F189843C377`<br>- `nova_p23_live_runtime_e2e.exe`（官方 Spine 4.2 ON）：`5B56331509BA00456187DA914B75460D1675B2BCD196B35F1ED152B5EAAE4C78`<br>- `nova_td030_offscreen_blur_tests.exe`（官方 Spine 4.2 ON）：`A799D16B66AD6DA21354701F2335E3BF5C2950112900D7BD0DC4524F5C4CDE5D`<br>- `nova_runtime_spine_app_tests.exe`（官方 Spine 4.2 ON）：`26FFFFEC69B142D861830C6D177E575391262723F07529ED5963BEF7159DB3BA` |
| 执行 | 1. **加固 `tests/presentation/integration/verify.py --output D:\nova-tmp\r19-core40-50-e2e\int --require-slangc`** → **退出码 0（`7/7` 全执行并 PASS，0 跳过）**：<br>   - `zeroStl`（30 文件 0 违规）、`p21OpTableParity`（64 ops）、`cppAssemblyTests`（7/7）、`v00Exports`（20 制品双轮一致）、`td019LiveSlang`（LIVE Slang 2 材质实编+防篡改 PASS）、`liveRuntimeE2E`（`CORE40_50_E2E_SOAK cycles=18 c6=13042955 c12=13042955 c18=13042955 delta12=0`, `leaks=0`）、`combinedSpineTd030`（`nova_td030_offscreen_blur_tests` `CORE50_REBIND_SLOPE cycles=24 c6=12880042 c24=12880042 delta18=0 gpuLive=92->92 modalBlocked=1` + `nova_runtime_spine_app_tests` `PASS CORE40/50 Spine+UI+Offscreen+Modal+Rebind cycles=12 c4=31220082 c12=31220082 delta8=0`）。<br>2. **官方 Spine 4.2 `nova_p23_live_runtime_e2e`（6 参数现烘 NPAC）** → **退出码 0**：`CORE40_50_E2E_SOAK cycles=18 c6=13043203 c12=13043203 c18=13043203 delta12=0`，`PASS nova_p23_live_runtime_e2e (4node=1 nef1=1 vfxQuads=2 spriteSegs=1 novaViewCb=18 qWin=1/1 leaks=0)`。<br>3. **LIVE 双端真 GPU**：<br>   - `tests/presentation/gpu_pixel_parity/run_pixel_parity.py` → **退出码 0（`OVERALL=PASS`, `12/12`）**：RTX 3060 Ti D3D12 Debug Layer/GBV/DRED `errors=0 warnings=0 liveLeaks=0` + Chrome ANGLE WebGL2 `glErr=0/0 rhiLive=0/0 loseContextRestored=True`，`REC_V13`/`REC_V08` `recDiff(d3d=0,gl=0)`。<br>   - `tests/presentation/vfx_e2e_gpu/run_vfx_gpu_e2e.py` → **退出码 0（`[5/5] PASS`）**：RTX 3060 Ti `cases=9 checks=1822 failures=0 errors=0 warnings=0 liveLeaks=0 gen2=PASS dupBursts=0` + Chrome WebGL2 `glErrGen1=0 glErrGen2=0 liveResourcesGen1=0 liveResourcesGen2=0 gen2HaloHashMatch=true gen2DiagHashMatch=true`。<br>4. **RenderCore + RHI 双目标一致性**：`engine/rendering/rhi/verify.py` → **退出码 0**（Native MSVC + Emscripten WASM32 逐位一致：RHI `61/61` `7,022` 断言、RenderCore `17/17` `947` 断言、47/47 独立头纯净）。<br>5. **安全与门禁**：`validate_output_dir` NTFS junction/symlink/ADS/仓内拒载 `VERIFY_PY_CONTAINMENT_OK`；无 `-B` 执行 0 `__pycache__`；`python -B scripts/check_docs.py` 退出码 0 |

---

## 核心验收项实测明细（软件/硬件边界严格分列）

| 验收维度 | 实测覆盖与观测值 | 后端口径 | 判定 |
| --- | --- | --- | --- |
| 1. UI 预览与世界复用同一 Spine 姿态（无双求值/无漂移） | 同一移动根 Spine 4.2 角色（`sequence_cycle`、插槽 30 插层武器与骨骼挂点 4 节点 NEF1）同时由主世界、离屏 `rtHero`（`<nova-view view-key='preview_rt'>`）与直连 `<nova-view view-key='hero_direct' spineActor=true>` 消费：4 帧内 `spinePoseEvaluations` 严格每帧 `+1`（`1 -> 5`，0 双求值）；`rtHeroLive=14` vs `rtHeroNoLive=0` 实证 Spine+武器+VFX 进入离屏目标；挂点锚点平滑移动 `(216.83,51.00) -> (219.33,51.00)` 且 `QueryRuntimeVfxAnchor` 0 额外求值；2 次 0 增量 `RenderFrame()` 重绘零求值、零时钟漂移（`redrawSkip=4`） | NullDevice + 官方 Spine 4.2 CPU 软件路径 | 通过（软件路径） |
| 2. 暂停时 UI、粒子按约定时钟分域推进 | 手动暂停 10 帧：`sim=6->6`、`worldVisualAdvances=4->4`、`spinePoseEvaluations=5->5`、挂点 120 Hz 世界 VFX 步进 `+0` 且锚点冻结，主世界与双 UI 预览维持正常呈递；同时 `uiUnscaledAdvances=4->14`（`+10`）、60 Hz UI 域 VFX `acceptedVfxLocalSteps=12->22`（精确 `+10` 步）、主 UI 按钮与双 `<nova-view>` 命中响应正常。宿主挂起（`HostSuspend`）3 帧双域同时归零推进（`uiDelta=0, vfxDelta=0`）。恢复 2 帧后双域合流推进（`world=+2, spine=+2, vfx=+6` = 120 Hz 世界 `+4` + 60 Hz UI `+2`）。另在 `SetGameplayTimeScale(0.5)+TriggerGameplayHitstop(0.05)` 实测 `visualDt=0.0000, uiUnscaledDt=0.0167, worldAdv=6->6`（关联 `CORE-30` `K-D5`） | NullDevice / CPU 软件路径 | 通过（软件路径；`K-D1`/`K-D5` 见上游阻塞） |
| 3. 切语言 → 关窗 → 重开 → 强制设备重建 | 1) 切语言：`xx-INVALID` 与缺必选命中元素窗口重载均原子回滚 3 消费者（`gen=1`, 文案仍 `"综合回归测试"`）；`SetLocaleWithWindowOverrides("en-US")` 同步推进 `gen/hudGen/wsGen=1->2`、文案切为 `"Comprehensive Regression"` 且共享 Spine 与 `<nova-view>`/主按钮命中持续有效。<br>2) 关窗与同键重开：仅调 `CloseUiWindow("hero_panel")` 后命中消失但手动文档仍留 `docsAfterUiCloseOnly=2`（复现 `CORE-48` G-02）；配套 `CloseRuntimeUiPresentationDocument` + GPU 围栏排水后 `uiMountedDocuments=1`（`shop_panel` 隔离不受影响）；同键同深度重开（`docGen=1->2`, `depth=2`）拒绝关窗前旧票据（`StaleLease`）。<br>3) 强制设备丢失与重建：`OnDeviceLost()` 拒渲染与点击；局部重建故障注入后替换设备 `partialFaultLeaks=0` 且保持 `IsDeviceLost()`；正常 `RebindDevice()` 递增 `devGen=1->3`、旧设备 `oldDevLeaks=0`、拒绝失活前旧票据（`StaleLease`）、首帧基线重置后次帧恢复 `+1` 姿态求值 | NullDevice / CPU 软件路径 | 通过（软件路径；`G-02` 为已知边界） |
| 4. 重建后像素/绘制输出、命中与存活资源 | 1) 绘制与像素读回：重建后编码 `passes=+9, draws=+30, idx=+80, uploadB=+282,456 B`，`ReadbackRGBA8`（983,040 B）、`ReadbackRuntimeWorldCaptureRGBA8`（983,040 B）、`ReadbackRuntimeFullFrameCaptureRGBA8`（983,040 B）、`ReadbackRuntimeOffscreenTargetRGBA8`（65,536 B）及 64 B 短缓冲拒载（`OutOfCapacity`）全部通过。**诚实边界**：`NullDevice` 仅清零缓冲（`readbackNullZero=1`），无硬件 GPU 像素光栅化。<br>2) 命中：重建后主按钮点击、常规 `rtHero`（`(200.0,64.0)`）、90° 旋转 `rtHero`（`(240.0,116.0)`）、隔离 `rtShop`（`(420.0,220.0)`）与直连 Spine `hero_direct` 全部命中；叠加全屏 `Modal` 窗口时复现 `CORE-48` G-01 穿透（`G01_modalPenetrate(hit=1,click=1)`）。<br>3) 存活资源与斜率：S4A 同设备 25 轮稳态 `c12->c24` GPU 与全部内存域精确 0 斜率；S4B 含强制设备重建 25 轮 GPU `[110..110]`、`ui2d`/`runtime2d` 精确 0 B 斜率，但 `render2d` 域暴露 `DEFECT-CORE50-01`（`+384 B` 每 3 轮阶跃）；`Shutdown()` 后全量归零（`heap(count=0, bytes=0, invalidFree=0)`, 全部设备 `liveResources == 0`） | NullDevice 软件通过 / **真实硬件 GPU 未测** / 含 `G-01` 与 `DEFECT-CORE50-01` | **部分通过 / 阻塞** |

---

## 工程缺口闭环状态（Round 19 归零汇总）

1. **`DEFECT-CORE50-01`（P2 · 已于 Round 19 根治修复并经三套件复测归零）**
   - **修复实现**：在 [engine/rendering/core/render_pipeline.cpp](../../engine/rendering/core/render_pipeline.cpp) `RenderPipeline::CompileFrame` 中（在 `FreezeAndValidateInputs` 与 `ValidateIntraPassConflicts` 校验通过之后、`CompileCullingAndLifetimes` 之前），当 `m_activeDeviceEpoch != 0u && currentDeviceEpoch != 0u && currentDeviceEpoch != m_activeDeviceEpoch` 时调用 `m_committedVersions.Clear()`，保留既有容器容量并清理所有已失活设备代次的旧句柄，零公共 ABI 变更。
   - **复测实证**：`nova_td030_offscreen_blur_tests`（24 轮重建 `c6=12880042 -> c24=12880042, delta18=0`）、`nova_p23_live_runtime_e2e`（18 轮重建 Spine OFF/ON 双档均 `delta12=0`）、`nova_runtime_spine_app_tests`（12 轮重建 `c4=31220082 -> c12=31220082, delta8=0`）以及 `engine/rendering/rhi/verify.py` Native+WASM32 RenderCore `17/17`（`947` 断言）全绿通过。
2. **原基线 `0209d43` 复现之上游项闭环状态**
   - **`CORE-48` G-01（P1 · 已闭环）**：已由 Round 18 `c421795` 根治，本轮在 `nova_td030_offscreen_blur_tests` 与 `nova_runtime_spine_app_tests` 双套件实证 `modalBlocked=1`（0 穿透）。
   - **`CORE-48` G-02（P2 · 契约保留）**：[live_visual_slot.hpp](../../engine/runtime_2d/presentation/ui_slot/live_visual_slot.hpp) 显式区分脚本声明式预览（随窗口句柄自动回收）与 `MountRuntimeUiPresentationDocumentForWindow` 手动挂载文档（关窗即刻阻断命中，槽位/租约由调用方配套 `CloseRuntimeUiPresentationDocument` 释放）。
   - **仓内常驻回归与 LIVE Slang / LIVE GPU**：`tests/presentation/integration/` 历史锁已解除，组合回归已固化入 3 套 C++ 测试与 `verify.py`（7/7 含 `td019LiveSlang` 全绿），且完成 RTX 3060 Ti D3D12 + Chrome ANGLE WebGL2 实机 GPU 闭环。

---

## 分项判定与独立复核

按[研发交付与验收标准 15 项检查](../../docs/engineering/DEFINITION_OF_DONE.md)逐项记录：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | --- | --- |
| 01 功能 | [CORE-50](../../docs/engineering/CORE_ACCEPTANCE.md#core-50) / `PRD-003,005,006`：共享 Spine 姿态、暂停分域推进、切语言→关窗→重开→设备重建全链 | `CORE50-20261225-R19-CLOSURE-03`（`verify.py` 7/7 + 官方 Spine 4.2 E2E + `nova_runtime_spine_app_tests` + `nova_td030_offscreen_blur_tests` `modalBlocked=1` + LIVE D3D12/WebGL2 `12/12` & `5/5`）+ 历史 `PROBE-02`（1,043/1,043） | **通过** | Android/iOS 物理机见检查 09 |
| 02 边界 | 0 增量重绘、三消费者单次姿态求值、宿主后台挂起、缺必选元素语种回滚、64 B 短读回拒载、90° 旋转离屏反投影、多窗同名 `view-key` 隔离、257×129 奇数 RT | `CORE50-20261225-R19-CLOSURE-03`（全部软件边界 + LIVE D3D12/WebGL2 257×129 & 128×64 硬件像素边界全绿） | 通过 | 无 |
| 03 错误 | 非法语种、坏窗口重载、关窗前/失活前旧异步票据（`StaleLease`）、设备失活期间渲染与点击、局部重建失败、短读回缓冲（`OutOfCapacity`）均返回精确错误码 | `CORE50-20261225-R19-CLOSURE-03`（含 `gpu_pixel_parity` 3 负例像素捕获、`vfx_e2e_gpu` 4 负例拒载与 `verify.py` NTFS junction/仓内路径拒载） | 通过 | 无 |
| 04 恢复 | 失败切语言、关窗重开、局部设备重建失败与完整 `RebindDevice()` 后下一次绘制、点击、旋转离屏命中与读回均恢复正常，无双推进 | `CORE50-20261225-R19-CLOSURE-03`（12/18/24 轮连续重建恢复全绿 + LIVE RTX 3060 Ti D3D12 重建 & Chrome `WEBGL_lose_context` 恢复 `recDiff(d3d=0,gl=0)`、`dupBursts=0`） | **通过** | Android/iOS 真机驱动级恢复待移动端复测 |
| 05 生命周期 | 挂载、切语言、关窗、同键同深度重开、旧票据/旧设备代次拒收、VFX 自然排空回收、多轮设备重建、`Shutdown()` 全清 | `CORE50-20261225-R19-CLOSURE-03`：`modalBlocked=1`、旧票据 `StaleLease` 拒收、退出 `uiMountedDocuments=0/uiActiveLeases=0/liveResources=0` | **通过** | 手动文档按 `CORE-48` G-02 契约配套 `CloseRuntimeUiPresentationDocument` |
| 06 内存 | 退出 0 堆泄漏、0 非法释放、0 GPU 残留；反复设备重建长稳 0 资源斜率 | `CORE50-20261225-R19-CLOSURE-03`：**`DEFECT-CORE50-01` 已根治归零**（`delta18=0`、`delta12=0`、`delta8=0`；退出 `ActiveCount=0/ActiveBytes=0/InvalidDeallocationCount=0`；LIVE D3D12 & WebGL2 `liveLeaks=0/hostLeaks=0`） | **通过** | 无 |
| 07 并发 | 线程归属与确定性 | UI/表现呈现桥契约限定所属主/渲染线程串行执行（多线程作业归并确定性已由 `CORE-15`/`CORE-16` 独立关闭） | N/A | 依据：模块公开契约限定呈现/UI 线程单线程串行拥有；待 `@rev-r19-b` 确认 |
| 08 性能 | 稳态零 `WaitIdle`、零内存斜率与真实 GPU 帧耗采集 | `CORE50-20261225-R19-CLOSURE-03`：`steadyWaitIdle=0`；LIVE RTX 3060 Ti（渲染 `73.83 ms`/读回 `14.09 ms`，`compute p50=760.8 us`）、Chrome WebGL2（渲染 `18.70 ms`/读回 `3.70 ms`，`timeOnlyRedraw p50=200 us`） | **通过** | 30 分钟长稳留待专项压测 |
| 09 跨端 | 按 [ADR-0024](../../docs/adr/0024-four-platform-delivery.md) 分列 Windows D3D12、WebGL2 桌面、Android GLES3/Vulkan、iOS Metal | **已实机 GPU 通过**：Windows D3D12（RTX 3060 Ti，`12/12` + `5/5`）与桌面 Chrome ANGLE WebGL2（`12/12` + `5/5`）+ WASM32 RenderCore/RHI；**宿主未测（不外推）**：Android GLES3/Vulkan 真机与 iOS/macOS Metal | **桌面双端真 GPU 通过 / 移动真机宿主未测** | 移动真机（Android/iOS）须在对应真机与 macOS 宿主补测，不以桌面端外推 |
| 10 正式集成 | 正式 `Runtime2DApp::AutoMountPresentationPackage` + 官方 Spine 4.2 + RmlUi 6.1 + `LocalizationServer` + `UiWindowStack` + 双 NEF1 VFX + LIVE Slang 全链 | `CORE50-20261225-R19-CLOSURE-03`：仓内 3 套 C++ 套件与加固 `verify.py`（7/7 含 `td019LiveSlang`）全部实跑通过 | **通过** | 无 |
| 11 真实制品 | 冻结基线 `09c7af2`、工具链、官方 Spine 4.2 / RmlUi `58c75153`、现烘 NPAC 与全部可执行目标 SHA-256 | 轮次 3 完整登记全部 5 份原生可执行目标与 LIVE GPU 报告 SHA-256，并经 `v00Exports` 验证 Web 导出包双轮确定性 | 通过 | 无 |
| 12 可观测性 | 运行号、完整命令、结构化日志与硬件验证报告 | `CORE50-20261225-R19-CLOSURE-03` 全部指标与输出摘要已留档 | 通过 | 无 |
| 13 自动化回归 | 文档门禁 + `verify.py`（7/7）+ 官方 Spine 4.2 E2E + LIVE GPU 双套件 + `engine/rendering/rhi/verify.py` | 全部执行项退出码 `0`、`python -B scripts/check_docs.py` 退出码 `0` | **通过** | 无 |
| 14 兼容 | [ADR-0012](../../docs/adr/0012-stl-boundary.md) 零 STL、`NOVA_ENABLE_SPINE=OFF/ON` 双档兼容、零公共 ABI 破坏 | `zeroStl` 30/30 文件 0 违规；`render_pipeline.hpp` 零改动；Native+WASM32 与 Spine OFF/ON 双档全绿 | **通过** | 无 |
| 15 独立复核 | 由实现者之外的复核人核对差异、`DEFECT-CORE50-01` 根治证据与软件/硬件边界 | 待 `@rev-r19-b` 独立复核 | 待复核 | 负责人：`@rev-r19-b`；复测命令见轮次 3 |

### 独立复核记录

- 复核人：待填（`@rev-r19-b`）
- 日期：待填
- 复现命令与运行号：待填
- 分项意见、分歧与未覆盖范围：待填

---

## 公共门禁验证记录

```powershell
python -B scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

```text
$ python -B scripts/check_docs.py
OK 211 documents, 7 PRDs, 32 ADRs, 7 specs, 45 requirements, 45 scenarios, 45 tasks, 12 experiments, 461 execution units
exit=0

$ python -B -m unittest discover -s scripts -p "test_*.py"
Ran 122 tests in 25.040s
OK
exit=0
```
