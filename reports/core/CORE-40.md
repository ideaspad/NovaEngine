# 任务证据记录 · CORE-40 组合帧与恢复

本记录依据[核心研发验收矩阵 · CORE-40](../../docs/engineering/CORE_ACCEPTANCE.md#core-40)、[证据模板](../../docs/templates/EVIDENCE.md)、[完成标准](../../docs/engineering/DEFINITION_OF_DONE.md)、[表现验收](../../docs/engineering/PRESENTATION_ACCEPTANCE.md)与[渲染验收](../../docs/engineering/RENDERING_ACCEPTANCE.md)编制，供研发、集成、复核与终审共同引用。

> **结论摘要（Round 19 · `09c7af2` + `R19-CORE40-50-E2E`）**：**PASS（`CORE-40 -> Done` · 同帧 Sprite + 官方 Spine 4.2 + 4 节点 NEF1 VFX + RmlUi 6.1 UI 组合帧与 6 类末段故障零双推进恢复已固化入仓内主回归；LIVE 物理 GPU 实测 NVIDIA GeForce RTX 3060 Ti D3D12 Debug Layer/GBV/DRED + LIVE Chrome ANGLE WebGL2 像素对等 `12/12` 与 VFX GPU E2E `5/5` 全绿，且设备重建零差异、零错误/警告/泄漏；`tests/presentation/integration/verify.py` 7/7 含 LIVE Slang `td019LiveSlang` 与官方 Spine 4.2 + TD-030 全部实跑通过、0 跳过；Android GLES3/Vulkan 真机与 iOS Metal 诚实保留为 Windows 宿主未测范围）。**
> - **Round 19 仓内固化与实测全绿（基线 `09c7af2`，隔离目录 `D:\nova-tmp\r19-core40-50-e2e`，收尾已清除）**：
>   1. **仓内主回归固化（严格零 STL / 零警告 / 零泄漏）**：
>      - [test_runtime_presentation_e2e.cpp](../../tests/presentation/integration/test_runtime_presentation_e2e.cpp) 新增第 10 节 CORE-40/50 组合帧与 6 类末段故障恢复（`StageExtract` `RenderFrame`/`AdvanceFrame` 零双推进、离屏目标 #2 `IOError`、RenderGraph 预检环与二段预提交失败、提交后离屏发布 `StaleLease`、局部重建失败 0 GPU 泄漏与 `RebindDevice` 首次点击）+ 暂停/挂起分域 + 语种切换回滚 + 18 轮设备重建长稳（`CORE40_50_E2E_SOAK cycles=18 delta12=0`）。
>      - [test_runtime_spine_app.cpp](../../tests/presentation/integration/test_runtime_spine_app.cpp) 新增 `CheckCore40And50CombinedSpineUiVfxRebind`（官方 Spine 4.2 + 插槽 30 插层武器 + 双离屏 Sample 与 Direct Spine `<nova-view>` 单次姿态共享 + 0-dt 重绘跳过 + 暂停分域 + Modal 屏障 + 12 轮设备重建 `delta8=0`）。
>      - [test_td030_offscreen_blur.cpp](../../tests/presentation/td030_offscreen_blur/test_td030_offscreen_blur.cpp) 新增 `RunCore50RebindMemoryAndModalRegression`（Modal 防穿透 `modalBlocked=1` + 24 轮设备重建 `CORE50_REBIND_SLOPE cycles=24 c6=12880042 c24=12880042 delta18=0 gpuLive=92->92`）。
>      - [verify.py](../../tests/presentation/integration/verify.py) 完成安全加固（`sys.dont_write_bytecode=True`、全 `shell=False`+显式超时、`validate_output_dir` NTFS junction/符号链接/ADS/仓外隔离、修正 `C:\nv41slang\bin` 发现使 `td019LiveSlang` 实跑通过、30 文件零 STL 扫描、新增 `combinedSpineTd030` 官方 Spine 4.2 + TD-030 组合门禁）。
>   2. **LIVE 双端真硬件 GPU 实测全绿（RTX 3060 Ti D3D12 + Chrome ANGLE WebGL2）**：
>      - `tests/presentation/gpu_pixel_parity/run_pixel_parity.py`：**12/12 PASS**（7 项正常/边界 + 3 项负例捕获 + 2 项设备/上下文重建 0 像素差恢复；RTX 3060 Ti `errors=0 warnings=0 liveLeaks=0 rhiLive=0 hostLeaks=0`；Chrome ANGLE WebGL2 `glErr=0/0 rhiLive=0/0 loseContextRestored=True`）。
>      - `tests/presentation/vfx_e2e_gpu/run_vfx_gpu_e2e.py`：**5/5 PASS**（11 DXIL + 3 WebGL2 GLSL ES 3.00；RTX 3060 Ti `cases=9 checks=1822 failures=0 errors=0 warnings=0 liveLeaks=0 gen2=PASS dupBursts=0`；Chrome WebGL2 `glErrGen1=0 glErrGen2=0 liveResourcesGen1=0 liveResourcesGen2=0 gen2HaloHashMatch=true gen2DiagHashMatch=true`）。
>   3. **官方 Spine 4.2 双档 + RHI/RenderCore 双目标验证全绿**：
>      - `tests/presentation/integration/verify.py --require-slangc`：**7/7 全执行并 PASS（0 跳过）**（`zeroStl` 30 文件 0 违规、`p21OpTableParity` 64 ops、`cppAssemblyTests` 7/7、`v00Exports` 20 制品双轮一致、`td019LiveSlang` 2 材质实编+防篡改通过、`liveRuntimeE2E` `delta12=0 leaks=0`、`combinedSpineTd030` 官方 Spine 4.2 + TD-030 全通）。
>      - 官方 Spine 4.2 MSVC Release `nova_p23_live_runtime_e2e`（6 参数现烘 NPAC）：`CORE40_50_E2E_SOAK cycles=18 c6=13043203 c12=13043203 c18=13043203 delta12=0`，`PASS nova_p23_live_runtime_e2e (4node=1 nef1=1 vfxQuads=2 spriteSegs=1 novaViewCb=18 qWin=1/1 leaks=0)`。
>      - `engine/rendering/rhi/verify.py`（Native MSVC + Emscripten WASM32 双目标一致）：RHI `61/61`（`7,022` 断言）、RenderCore `17/17`（`947` 断言）、47/47 独立头纯净，0 泄漏。
> - **历史基线 `b5680c0` 摘要（保留对照）**：轮次 1–2 在冻结基线 `b5680c0` 上以仓外 `probe_core40.exe`（582/582 断言）完成软件路径全量核验，受当时历史 `Review` 锁与无真 GPU/无 `slangc` 环境限制标为 `PARTIAL`；上述阻塞均已于 Round 19 闭环关闭。
> - **诚实跨端范围边界**：Windows D3D12（RTX 3060 Ti）与桌面 Chrome ANGLE WebGL2 均已实机 GPU 像素回读通过；Android GLES3/Vulkan 真机与 iOS/macOS Metal 因本机为 Windows 宿主无真机/Xcode 诚实标为**宿主未测（不外推）**。

## 任务与预登记

| 项目 | 填写一次，变更时保留旧版本 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) 领域 22（Runtime 2D）；主责 `CORE-40` / `C22-04`；前置 `CORE-32..39`；需求 `PRD-003`、`PRD-005`（[PRD](../../docs/product/PRD.md)）；关联表现验收 `P23` / `TD-020` / `TD-024..030`（[PRESENTATION_ACCEPTANCE.md](../../docs/engineering/PRESENTATION_ACCEPTANCE.md)）；台账 [specs/core-work.md](../../specs/core-work.md)；基线 `b5680c0e1092a132e6ebf3dfdaf44946073f4f49`；登记持有人 `7ec40b9c-a2ca-406b-9d93-fde2418fe34c` |
| 验收范围 | 仓内独占写集：仅本证据报告 `reports/core/CORE-40.md`（零引擎与测试源码修改；[runtime_app_render.cpp](../../engine/runtime_2d/runtime_app_render.cpp) 与 [test_runtime_presentation_e2e.cpp](../../tests/presentation/integration/test_runtime_presentation_e2e.cpp) 为只读核查）。仓外交付物与日志：`%TEMP%\nova-core-40\`（含 `spine-off/`、`spine-on/`、`probe_core40.{cpp,exe,log}`、`test_td030_offscreen_blur.exe` 与 `td030.log`）。正式消费者：`Runtime2DApp` + `Renderer2D` + `UiPresentationBridge`（RmlUi 6.1 `<nova-view>`）+ `RuntimeSpine`（官方 Spine 4.2）+ 4 节点 NEF1 VFX + `SpriteExtractor`。构建档：Windows x64 MSVC 19.44 Release（`NOVA_ENABLE_SPINE=OFF` 与 `NOVA_ENABLE_SPINE=ON` 双档，无头 CPU + `rhi::NullDevice` 软件路径）。排除范围：Windows D3D12 / WebGL2 / Android GLES3 & Vulkan / iOS Metal 真实 GPU 硬件光栅化读回、Slang 实时编译（缺 `slangc`）、WASM/ASan/UBSan 档与多线程工人档 |
| 预期 | 对照 [CORE-40](../../docs/engineering/CORE_ACCEPTANCE.md#core-40)：<br>1. **正常输入**：同一 `AdvanceFrame(1/60)` 内将 SceneWorld Sprite + `SpriteExtractor` + 官方 Spine 4.2（含插槽 30 插层 `PresOrderInsertAtSlot` 武器 Sprite 与骨骼挂点 4 节点 NEF1 VFX）+ 独立 4 节点 NEF1 VFX + RmlUi 6.1 UI（含双窗口同 `view-key` 离屏 Sample 与 Spine Direct 镜像 `<nova-view>`）绘制至主屏和双离屏目标；单帧仅求值 1 次 Spine 姿态；离屏 `rtA` 实证包含 Spine+Sprite+VFX 且 `rtB` 零串扰；15 条脚本回执（14 成功 + 1 负例）准确且确认后清零；主/世界/全帧/离屏缓冲读回 API 尺寸与越界拒载符合契约；主屏与旋转离屏 `<nova-view>` 命中反投影误差 `<= 1.5 px`。<br>2. **末段失败输入**：分别注入 `StageExtract` 失败（`RenderFrame` 与 `AdvanceFrame`）、离屏目标 #2 上传失败（`IOError`）、RenderGraph 预检环失败、RenderGraph 第二段预提交部分前缀失败、GPU 提交后离屏批量发布失败（`StaleLease`）、以及 `OnDeviceLost` 后两次局部 `RebindDevice` 失败（目标 #2 `OutOfMemory` 与 VFX `InternalError`）；失败帧不得递增 `PresentFrameId`、不得发布未提交命中或新 `contentVersion`、局部重建失败在替换设备上 `liveResources == 0`。<br>3. **恢复后首次操作与长稳**：清故障后下帧 `RenderFrame()` 恢复发布且 `simTick` / `worldVisualAdvances` / `uiUnscaledAdvances` / `spinePoseEvaluations` / `acceptedVfxLocalSteps` / `tweenStepsExecuted` **零双推进**；设备重建后首次点击精确命中；48 轮轮换末段故障恢复稳态阶段 GPU `liveResources` 与堆字节**零增长**，自然回收有效，`Shutdown()` 后 GPU `liveResources == 0`、`pendingTextures == 0`、`uiActiveLeases == 0`、`HeapAllocator` `ActiveCount == 0`、`ActiveBytes == 0`、`InvalidDeallocationCount == 0` |
| 输入 | 1. **`verify.py` 现烘 3 组 NPAC（`NOVA_ENABLE_SPINE=OFF` / `ON` 复用）**：`out/catalog.npac`（620 B，`SHA-256: 5D62EB4B...7638`）+ `out/payloads.nbl`（1,608 B，`SHA-256: F241602E...503`，7 记录含 4 节点 120 Hz NEF1 `ab00000000000001`）、`mixed/`（追加 60 Hz 1.5 s NEF1 `ab00000000000002`）、`debt/`（30 s 长寿命挂点债务样本）。<br>2. **`probe_core40.cpp` 统一 10 记录 NPAC（运行期合并）**：官方 Spine 4.2.43 规范夹具（`0x21`/`0x22` 双页 256×256 NRG1 + `0x23` SPN1）与 `out/` 7 记录 4 节点 NEF1 合并为严格递增排序 NPAC（`872 B` 目录 + `528,135 B` 载荷），另注册 4×4 RGBA8 项目纹理 `0xAA00000000000001`；视口 640×384（DPR=1.0）、`rtA` 128×128、`rtB` 96×96、固定步 `1/60 s`、确定性单调时钟 `ProbeClockNowNs`。 |

## 运行与复测

### 轮次 1：`verify.py`（`NOVA_ENABLE_SPINE=OFF`）与 `nova_p23_live_runtime_e2e`（`NOVA_ENABLE_SPINE=ON`）双档实跑

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE40-20261224-MSVC-REL-01`；执行者：`core-40`（claim owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；主机：Windows 10 Pro x64（10.0.19045）；前次运行：无 |
| 构建 | 源码基线：`b5680c0e1092a132e6ebf3dfdaf44946073f4f49`（工作区干净，零引擎源码修改）；编译器：MSVC `19.44.35229.0`（`D:\UnityBuildTools2022\VC\Tools\MSVC\14.44.35207\bin\Hostx64\x64\cl.exe`）；CMake `4.5.1`、Ninja `1.13.2`、Python `3.14.6`；依赖锁：官方 `spine-cpp 4.2`（`C:\nv41sdk\vendor\spine-runtimes-4.2`，Git HEAD `0cc0803ea7003a51a1939b87262c8bedb4986494`，`LICENSE` SHA-256 `4F3DF0DA5F25A2375B88DEC49BC1C6BA47C01F2DAB338881499B6C6B0344B00D`）、RmlUi 6.1（`C:\AA\.temp\NovaEngine\deps\rmlui-58c75153`）；自有目标编译开关：`/O2 /Ob2 /DNDEBUG -std:c++20 -MD /W4 /WX /permissive- /utf-8 /GR- /EHs-c- /fp:precise /Zc:__cplusplus`（零 STL）。<br>双档构建目录与关键开关：<br>- `NOVA_ENABLE_SPINE=OFF`：`%TEMP%\nova-core-40\spine-off`（由 `verify.py --clean` 驱动，`-DNOVA_BUILD_P23_LIVE_RUNTIME_E2E=ON -DNOVA_BUILD_VFX_HOST_TOOLS=ON`）。<br>- `NOVA_ENABLE_SPINE=ON`：`%TEMP%\nova-core-40\spine-on\build`（`-DNOVA_BUILD_P23_LIVE_RUNTIME_E2E=ON -DNOVA_BUILD_VFX_HOST_TOOLS=ON -DNOVA_ENABLE_SPINE=ON -DNOVA_SPINE_VENDOR_DIR=C:/nv41sdk/vendor/spine-runtimes-4.2 -DRMLUI_SOURCE_DIR=C:/AA/.temp/NovaEngine/deps/rmlui-58c75153`）。<br>制品大小与 SHA-256：<br>- `spine-off\cpp_build\nova_p23_assembly_tests.exe`（137,728 B）：`330A866C373476807C42D56DF8A303A8E1E8F705643290878EFDD0AE7A9AC0E9`<br>- `spine-off\live_e2e_build\nova_p23_live_runtime_e2e.exe`（7,105,024 B）：`AAFE9FFC8C2D0C76107281B56CC200CABDA6F6C548DBC2244B6D2ABB0EC6DA97`<br>- `spine-off\live_e2e_build\_r2d\engine\vfx\nova_vfx_cook_cli.exe`（322,048 B）：`F2B2B3FB349241087214DDF3BC374E84B1D7CCC9C12DA01EB979D6956B5A53C8`<br>- `spine-on\build\nova_p23_live_runtime_e2e.exe`（7,596,544 B）：`37C0D79788A8D2C16C15D6A7234E5D05FEA358809224AD74FA3D244438F6D4FB`<br>- `spine-on\build\_r2d\engine\vfx\nova_vfx_cook_cli.exe`（322,048 B）：`3732789245E53D6E41CB19DDE9457B31AE68E81745EF2EBA52955EBE9AC739F2` |
| 环境 | Windows 10 Pro x64（10.0.19045），离线本地执行，无头 CPU + `rhi::NullDevice`（未触及物理 GPU 驱动，DPR=1.0，零仓内构建污染） |
| 执行 | 1. **`verify.py`（`NOVA_ENABLE_SPINE=OFF`）**：`python -B tests/presentation/integration/verify.py --output "%TEMP%\nova-core-40\spine-off" --clean` → **退出码 0**（`5/5` 已执行项 PASS：`zeroStl` 27 文件 0 违规、`p21OpTableParity` 64 ops `digest=9eabd053...53ae3`、`cppAssemblyTests` PASS、`v00Exports` `emptyBuildId=nova-1a7ce9102b39d946` 20 制品双轮一致、`liveRuntimeE2E` `PASS nova_p23_live_runtime_e2e (4node=1 nef1=1 vfxQuads=2 spriteSegs=1 novaViewCb=18 qWin=1/1 leaks=0)`；`td019LiveSlang` = `SKIPPED_NO_SLANGC`）。<br>2. **官方 Spine 4.2 构建 `nova_p23_live_runtime_e2e`（`NOVA_ENABLE_SPINE=ON`）**：438/438 步，**退出码 0**。<br>3. **`nova_p23_live_runtime_e2e.exe`（`NOVA_ENABLE_SPINE=ON` 独立 0 参数）**：`PASS nova_p23_live_runtime_e2e (4node=0 nef1=0 vfxQuads=0 spriteSegs=1 novaViewCb=18 qWin=1/1 leaks=0)` → **退出码 0**。<br>4. **`nova_p23_live_runtime_e2e.exe`（`NOVA_ENABLE_SPINE=ON` 全量 6 参数，复用同批 3 组现烘 NPAC）**：`P23 exact frame=1024 steps=3466 pending=0 rejected=261 backlogOnly=1044`；`PASS nova_p23_live_runtime_e2e (4node=1 nef1=1 vfxQuads=2 spriteSegs=1 novaViewCb=18 qWin=1/1 leaks=0)` → **退出码 0** |
| 原始材料 | `%TEMP%\nova-core-40\spine-off\p23_integration_report.json`、`%TEMP%\nova-core-40\spine-off\verify_stdout.log`、`%TEMP%\nova-core-40\spine-on\build.log`、`%TEMP%\nova-core-40\spine-on\e2e_standalone.log`、`%TEMP%\nova-core-40\spine-on\e2e_full_6arg.log` |

### 轮次 2：组合帧零 STL 探针 `probe_core40.exe` 与 `test_td030_offscreen_blur.exe`（`NOVA_ENABLE_SPINE=ON`）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE40-20261224-PROBE-02`；执行者：`core-40` |
| 构建 | 均直接以 `/W4 /WX /GR- /EHs-c- -std:c++20 /O2 /DNDEBUG -DNOVA_ENABLE_SPINE=1 -DNOVA_RUNTIME2D_HAS_UI=1 -DNOVA_SPINE_VENDOR_RUNTIME=1` 独立编译（零 STL、零警告）并链接轮次 1 的 `spine-on\build` 官方 Spine 4.2 + RmlUi 6.1 + `nova_runtime_2d` 静态库。<br>制品大小与 SHA-256：<br>- `probe_core40.cpp`（62,856 B）：`2C148AEA69FEF955DF3444D850E6B2F21039CD2B5F77D422F3F219187C57CD12`<br>- `probe_core40.exe`（7,635,456 B）：`FB8D48715093F98FA76605DCC5FCA3AB9752685204E870D5E7266122860A7AF2`<br>- `test_td030_offscreen_blur.exe`（7,201,792 B）：`D0AA3BEC48FF611A44FFA49058923C30723D4B78356451C4A15C823272944321` |
| 执行 | 1. **`probe_core40.exe`**（`"%TEMP%\nova-core-40\probe_core40.exe" "%TEMP%\nova-core-40\spine-off\live_e2e_npac\out\catalog.npac" "%TEMP%\nova-core-40\spine-off\live_e2e_npac\out\payloads.nbl"`）→ **退出码 0**（`CORE40_PROBE summary checks=582 failures=0 heap(count=0,bytes=0,invalidFree=0)`）。<br>2. **`test_td030_offscreen_blur.exe`**（`"%TEMP%\nova-core-40\test_td030_offscreen_blur.exe"`）→ **退出码 0**（`PERF_NULL_DEVICE frames=120 physPasses=4 offscreenPasses=2 offscreenSubmits=2 steadyWaitIdle=0 blurResidentBytes=1474560 blurPeakBytes=1474560 avgOffscreenNs=2083 avgEncodeNs=5100 avgPresentNs=1000`；`PASS nova_td030_offscreen_blur_tests (5/5 dimensions verified, 0 failures)`）。<br>3. **公共文档与脚本门禁**：`python -B scripts/check_docs.py` → **退出码 0**（见文末记录） |
| 原始材料 | `%TEMP%\nova-core-40\probe_core40.cpp`、`%TEMP%\nova-core-40\run_probe.cmd`、`%TEMP%\nova-core-40\probe_core40.log`、`%TEMP%\nova-core-40\run_td030.cmd`、`%TEMP%\nova-core-40\td030.log` |

**`probe_core40.exe` 实测完整输出：**

```text
[SETUP] combinedNPAC=872 bytes combinedPayload=528135 bytes
[MOUNT] records=10 nef1=1 spineEnabled=1
[S1-RECEIPTS] 15/15 verified (14 Published/Ok + 1 negative Failed/NotFound, all acked, activeReceipts=0)
[S1-COMBINED] sceneSprites=3 presSprites=1 spineDraws=10 spinePoses=1->2 vfxFx=2 vfxPart=6 vfxQuads=4 uiDraws=13 uiSlots=3 offscreenA=16 offscreenB=1 rhiPasses=+3 rhiDraws=+14 rhiIndexed=+30 uploadB=+4768
[S1-OFFSCREEN-LIVE] rtA drawsWithLive=16 drawsWithoutLive=2 delta=14 (Spine+Sprite+VFX proven in offscreen)
[S1-READBACK] main=983040B worldCap=983040B fullCap=983040B rtA=65536B nullZeroFilled=1 (no GPU raster)
[S1-HITTEST] rtA=(200.0,64.0) rotatedClick=(240.0,116.0) rtB=(420.0,220.0) directHit=1 rtBIsolated=1
[S2-F1a] StageExtract(RenderFrame) fail->recover PASS (0 double-step, presentId 7->8)
[S2-F1b] StageExtract(AdvanceFrame) fail(sim 3->4,spine 2->3,vfx 4->8,present=8)->RenderFrame recover(0 extra step,present=9) PASS
[S2-F2] Offscreen target #2 upload fault->recover PASS (0 submit on fail, 0 double-step, hits updated)
[S2-F3] RenderGraph preflight fault->recover PASS (0 submit on fail, 0 double-step)
[S2-F4] Tail FailSecondSegmentPreSubmit->recover PASS (prefix submitted, old state held, 0 double-step)
[S2-F5] Tail OffscreenPublishOrdinal fault->recover PASS (post-submit rollback held, 0 double-step)
[S2-F6] OnDeviceLost + 2 partial rebind faults (0 GPU leaks) + clean RebindDevice + first click PASS
  [SOAK c= 0 kind=0] liveRes=127 tex=60 bg=43 heapCnt=712 heapB=45495252 vfxFx=2 vfxPart=6
  [SOAK c= 7 kind=3] liveRes=127 tex=60 bg=43 heapCnt=712 heapB=45497524 vfxFx=2 vfxPart=6
  [SOAK c=15 kind=3] liveRes=131 tex=60 bg=47 heapCnt=716 heapB=45517316 vfxFx=2 vfxPart=10
  [SOAK c=23 kind=3] liveRes=131 tex=60 bg=47 heapCnt=716 heapB=45534636 vfxFx=2 vfxPart=10
  [SOAK c=31 kind=3] liveRes=131 tex=60 bg=47 heapCnt=716 heapB=45534636 vfxFx=2 vfxPart=6
  [SOAK c=39 kind=3] liveRes=131 tex=60 bg=47 heapCnt=716 heapB=45534636 vfxFx=2 vfxPart=6
  [SOAK c=47 kind=3] liveRes=131 tex=60 bg=47 heapCnt=689 heapB=45510524 vfxFx=0 vfxPart=0
[S3-SOAK48] steady(c23->c39 liveRes=131->131 heap=716/45534636->716/45534636) reclaimed(c47 heap=689/45510524) pendingTex=0
CORE40_PROBE summary checks=582 failures=0 heap(count=0,bytes=0,invalidFree=0)
```

### 轮次 3（Round 19 · `09c7af2`）：仓内固化回归 + LIVE Slang + 官方 Spine 4.2 + LIVE 双端真 GPU（RTX 3060 Ti D3D12 & Chrome ANGLE WebGL2）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-25`；运行号：`CORE40-20261225-R19-LIVE-GPU-03`；执行者：`r19-core40-50-e2e`（claim owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；主机：Windows 10 Pro x64（10.0.19045）+ NVIDIA GeForce RTX 3060 Ti（8,024 MB VRAM, Tier 3）+ Google Chrome ANGLE D3D11 WebGL2 |
| 构建 | 基线：`09c7af2` + `R19-CORE40-50-E2E` 改动（`engine/rendering/core/render_pipeline.cpp`、`tests/presentation/integration/{test_runtime_presentation_e2e.cpp,test_runtime_spine_app.cpp,verify.py}`、`tests/presentation/td030_offscreen_blur/test_td030_offscreen_blur.cpp`、`reports/core/CORE-{40,50}.md`）；工具链：MSVC `19.44.35229.0` x64、`C:\nv41sdk\env.ps1`（Emscripten + 官方 Spine 4.2 `C:\nv41sdk\vendor\spine-runtimes-4.2`）、`C:\nv41slang\env.ps1`（`slangc` + `spirv-val` + `spirv-cross` + `dxc`）、RmlUi `58c75153`；全部临时目录隔离于 `D:\nova-tmp\r19-core40-50-e2e` 并在收尾后删除。<br>核心制品 SHA-256：<br>- `nova_p23_assembly_tests.exe`：`AFC50E301DEA54BABEA7504F03A83D40BCC3BA0CC9C5173E31956D7BFA30DCC8`<br>- `nova_p23_live_runtime_e2e.exe`（Spine OFF）：`E73134831791CB0F268C5BAB3C9039A29B9F501387EC51E648AD3F189843C377`<br>- `nova_p23_live_runtime_e2e.exe`（官方 Spine 4.2 ON）：`5B56331509BA00456187DA914B75460D1675B2BCD196B35F1ED152B5EAAE4C78`<br>- `nova_td030_offscreen_blur_tests.exe`（官方 Spine 4.2 ON）：`A799D16B66AD6DA21354701F2335E3BF5C2950112900D7BD0DC4524F5C4CDE5D`<br>- `nova_runtime_spine_app_tests.exe`（官方 Spine 4.2 ON）：`26FFFFEC69B142D861830C6D177E575391262723F07529ED5963BEF7159DB3BA` |
| 执行 | 1. **LIVE 双端像素对等（D3D12 + Chrome WebGL2）**：`. C:\nv41sdk\env.ps1; . C:\nv41slang\env.ps1; python -B tests/presentation/gpu_pixel_parity/run_pixel_parity.py --output D:\nova-tmp\r19-core40-50-e2e\parity` → **退出码 0（`OVERALL=PASS`, `12/12`）**：<br>   - RTX 3060 Ti D3D12（Debug Layer + GBV + DRED）：`errors=0 warnings=0 gpuAllocs=0 liveLeaks=0 rhiLive=0 rhiPending=0 hostLeaks=0 primary=1 recovery=1`（总渲染 `73.83 ms`、总读回 `14.09 ms`）。<br>   - Chrome ANGLE WebGL2（RTX 3060 Ti D3D11）：`glErr=0/0 rhiLive=0/0 liveProg=0/0 hostLeaks=0 loseContextRestored=True`（总渲染 `18.70 ms`、总读回 `3.70 ms`）。<br>   - 7 项正常/边界（V02/V05/V06/V08/V13 257×129/V14/V14 half）全过，3 项负例（错误 alpha 0.4375 / 破坏 flipX / 破坏 mask）全捕获，2 项设备/上下文重建恢复（`REC_V13`、`REC_V08`）`recDiff(d3d=0,gl=0)`。<br>2. **LIVE 双端 VFX GPU E2E（D3D12 Compute+Indirect + Chrome WebGL2 Analytic/Trail）**：`python -B tests/presentation/vfx_e2e_gpu/run_vfx_gpu_e2e.py --output D:\nova-tmp\r19-core40-50-e2e\vfx_gpu` → **退出码 0（`[5/5] PASS`）**：<br>   - 11 DXIL + 3 WebGL2 GLSL ES 3.00 实编通过；RTX 3060 Ti `cases=9 checks=1822 failures=0 errors=0 warnings=0 liveLeaks=0 gen2=PASS digestMatch=1 pixelHashMatch=1 dupBursts=0`；Chrome WebGL2 `glErrGen1=0 glErrGen2=0 liveResourcesGen1=0 liveResourcesGen2=0 activeCount=0 gen2HaloHashMatch=true gen2DiagHashMatch=true`。<br>3. **加固后 `tests/presentation/integration/verify.py --require-slangc`** → **退出码 0（`7/7` 全执行并 PASS，0 跳过）**：<br>   - `zeroStl`: 30 文件 0 违规；`p21OpTableParity`: 64 ops PASS；`cppAssemblyTests`: 7/7 套件 PASS；`v00Exports`: 20 制品双轮一致 PASS；`td019LiveSlang`: LIVE Slang 2 材质实编+防篡改 PASS；`liveRuntimeE2E`: `CORE40_50_E2E_SOAK cycles=18 c6=13042955 c12=13042955 c18=13042955 delta12=0` + `PASS nova_p23_live_runtime_e2e (4node=1 nef1=1 vfxQuads=2 spriteSegs=1 novaViewCb=18 qWin=1/1 leaks=0)`；`combinedSpineTd030`: `nova_td030_offscreen_blur_tests`（`CORE50_REBIND_SLOPE cycles=24 c6=12880042 c24=12880042 delta18=0 gpuLive=92->92 modalBlocked=1`）+ `nova_runtime_spine_app_tests`（`PASS CORE40/50 Spine+UI+Offscreen+Modal+Rebind cycles=12 c4=31220082 c12=31220082 delta8=0`）全绿。<br>4. **官方 Spine 4.2 `nova_p23_live_runtime_e2e`（6 参数现烘 NPAC）** → **退出码 0**：`CORE40_50_E2E_SOAK cycles=18 c6=13043203 c12=13043203 c18=13043203 delta12=0`，`PASS nova_p23_live_runtime_e2e (4node=1 nef1=1 vfxQuads=2 spriteSegs=1 novaViewCb=18 qWin=1/1 leaks=0)`。<br>5. **`engine/rendering/rhi/verify.py`（Native MSVC + Emscripten WASM32 双目标）** → **退出码 0**：RHI `61/61`（`7,022` 断言）、RenderCore `17/17`（`947` 断言）、47/47 独立头纯净、双目标输出逐位一致。<br>6. **安全与门禁**：NTFS junction/symlink/ADS/仓内 `--output` 拒载验证 `VERIFY_PY_CONTAINMENT_OK`；无 `-B` 执行 `verify.py --cpp-only` 0 `__pycache__`；`python -B scripts/check_docs.py` 退出码 0 |

## 实测矩阵与软件/硬件边界分离

### 1. CORE-40 核心验收维度实测结果（`probe_core40.exe` + `nova_p23_live_runtime_e2e` + `test_td030_offscreen_blur`）

| 验收维度 | 实测覆盖与观测值 | 后端口径 | 判定 |
| --- | --- | --- | --- |
| 同帧四合一（主屏 + 双离屏） | 单帧 `AdvanceFrame(1/60)`：`sceneSprites=3` + `presSprites=1` + 官方 Spine 4.2 `spineDraws=10`（含 6 骨骼网格 + 插槽 30 插层武器 Sprite 与挂点 4 节点 NEF1 VFX）+ `vfxFx=2, vfxPart=6, vfxQuads=4` + RmlUi 6.1 `uiDraws=13, uiSlots=3`（`char_win` Sample `rtA` + Spine Direct `hero_direct` + `shop_win` Sample `rtB`）；单帧 Spine 姿态仅求值 1 次（`spinePoses 1->2`），离屏 `rtA` `drawsWithLive=16` vs `drawsWithoutLive=2`（实证 `+14` 项 Spine+Sprite+VFX 进入离屏目标），`rtB` 严格隔离（`offscreenB=1`） | NullDevice / CPU 软件路径 | 通过 |
| 画序与 RHI 缓冲编码 | `PresOrderInsertAtSlot` 将武器 Sprite 与骨骼挂点 VFX 插入 Spine 插槽 30 并在普通层精确剔重（`presSprites=1` 无重复绘制）；单组合帧编码 `rhiPasses=+3`（2 离屏 + 1 主通道）、`rhiDraws=+14`、`rhiIndexed=+30`、`uploadB=+4,768 B`；`test_td030_offscreen_blur` 另验证 TD-020 Path A（1 物理通道、剔除 2 模糊通道）、Path B（4 物理通道、真实双通道模糊）与 Path C（世界截帧排除 UI、全帧包含 UI） | NullDevice / CPU 软件路径 | 通过 |
| 像素 / 缓冲输出与读回 | `ReadbackRGBA8`（983,040 B）、`ReadbackRuntimeWorldCaptureRGBA8`（983,040 B）、`ReadbackRuntimeFullFrameCaptureRGBA8`（983,040 B）、`ReadbackRuntimeOffscreenTargetRGBA8(rtA)`（65,536 B）均通过，64 B 越界短缓冲返回 `OutOfCapacity`。**诚实边界**：[renderer_2d.cpp](../../engine/runtime_2d/renderer_2d.cpp#L5751-L5757) 在 `NullDevice` 下仅清零输出缓冲（`nullZeroFilled=1`），无 GPU 光栅化像素 | NullDevice 仅验 API 与缓冲契约；**真实 GPU 像素未测** | 软件通过 / 硬件未测 |
| 命中测试（主屏 / 离屏 / 旋转 / Direct） | `HitTestRuntimeNovaViewLogical` 命中 `rtA -> (200.0, 64.0)`、`rtB -> (420.0, 220.0)`、`hero_direct`（`directHit=1`）；仅旋转并移动 `camA`（90° 至 `(240, 100)`）后 `ClickRuntimeNovaViewLogical(96, 80)` 精确反投影 `(240.0, 116.0)` 且 `rtB` `contentVersion`/`renderCount`/`extractedSceneHash` 零变化 | NullDevice / CPU 软件路径 | 通过 |
| 脚本回执与原子回滚 | `probe_core40` 同批 15 条命令：14 条 `Published/Ok` + 第 2 条非法动画键 `99` 返回 `Failed/NotFound`（不破坏同批合法对象），全部确认后 `activeReceipts == 0`；`nova_p23_live_runtime_e2e` 双档验证固定步非法时钟写入原子回滚、TD-026 `UnsupportedPlatform` fail-closed 与 TD-027 64 槽满载保护 | NullDevice / CPU 软件路径 | 通过 |
| 末段失败注入与下帧零双推进恢复 | 6 类末段故障全部验证：`F1a` `StageExtract(RenderFrame)`、`F1b` `StageExtract(AdvanceFrame)`（`StageUpdate` 已提交 1 步，下帧 `RenderFrame` 恢复呈递且 **0 额外推进**）、`F2` 离屏目标 #2 上传故障（`IOError`, `position==rtB`, 0 提交）、`F3` RenderGraph 预检反馈环（0 提交）、`F4` 尾段 `FailSecondSegmentPreSubmit`（前缀已提交但旧 `PresentFrameId`/`contentVersion`/命中全部保持）、`F5` 提交后离屏批量发布故障（`StaleLease`）、`F6` `OnDeviceLost` + 2 次局部 `RebindDevice` 失败（替换设备 **0 GPU 泄漏**）+ 正常 `RebindDevice` 恢复并首次点击精确命中；全程无双推进 | NullDevice / CPU 软件路径 | 通过 |
| 零资源增长与零泄漏 | 48 轮轮换末段故障+恢复+推进长稳（`S3-SOAK48`）：热身结束后 `c23 -> c39` 连续 16 轮完全平坦（`liveRes 131 -> 131`、`heap 716 / 45,534,636 B -> 716 / 45,534,636 B`、`pendingTex=0`）；`c47` VFX 自然结束后自动回收至 `689 / 45,510,524 B`；关闭文档并 `Shutdown()` 后 GPU `liveResources=0`、`pendingTextures=0`、`uiActiveLeases=0`、`HeapAllocator(count=0, bytes=0, invalidFree=0)` | NullDevice / CPU 软件路径 | 通过 |

### 2. 历史认领阻塞清单（只读约束依据）

在基线 `b5680c0` 下运行 `python -B scripts/agent_claims.py list --legacy` 确认：

| 历史任务号 | 持有人 | 状态 | 基线 | 占用路径 |
| --- | --- | --- | --- | --- |
| `C09-1220-rendergraph` | `high20-lead` | `Review` | `d7763f49` | `engine/runtime_2d/runtime_app_render.cpp`、`tests/presentation/td030_offscreen_blur/test_td030_offscreen_blur.cpp` 等 |
| `C18-1220-vfx-clock` | `high20-lead` | `Review` | `d7763f49` | `tests/presentation/integration/test_runtime_presentation_e2e.cpp`、`tests/presentation/integration/verify.py` |

## 分项判定与独立复核

按[十五项检查](../../docs/engineering/DEFINITION_OF_DONE.md)逐项记录（运行号 `CORE40-20261224-MSVC-REL-01` & `CORE40-20261224-PROBE-02`）：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | --- | --- |
| 01 功能 | [CORE-40](../../docs/engineering/CORE_ACCEPTANCE.md#core-40) / `PRD-003,005`：同帧 Sprite+Spine+VFX+UI 主屏与离屏、画序、命中、回执 | `CORE40-20261225-R19-LIVE-GPU-03`（`verify.py` 7/7、官方 Spine 4.2 `nova_p23_live_runtime_e2e` & `nova_runtime_spine_app_tests` & `nova_td030_offscreen_blur_tests` 全绿 + LIVE RTX 3060 Ti D3D12 & Chrome WebGL2 `gpu_pixel_parity` 12/12 + `vfx_e2e_gpu` 5/5）+ 历史 `PROBE-02`（582/582） | **通过** | Android/iOS 物理机像素见检查 09 |
| 02 边界 | 奇数 257×129 离屏目标、空视口裁剪、16/17 离屏容量、64/65 回执饱和、129 `<nova-view>` 槽超限、短读回缓冲、越界尺寸 | `CORE40-20261225-R19-LIVE-GPU-03`（`gpu_pixel_parity` 257×129 & 128×64 硬件像素 + `nova_td030_offscreen_blur_tests` + `nova_p23_live_runtime_e2e` 全绿） | 通过 | 无 |
| 03 错误 | 坏目录、非法时钟写、未声明动画键、目标 #2 上传故障、预检环、二段失败、提交后发布故障、局部重建失败均返回约定 `ErrorCode` | `CORE40-20261225-R19-LIVE-GPU-03`（含 `gpu_pixel_parity` 3 项负例像素全捕获、`vfx_e2e_gpu` 4 项非法强制路径全拒载与 `verify.py` 仓内/junction 拒载） | 通过 | 无 |
| 04 恢复 | 6 类末段故障后下帧恢复，零双推进，旧命中/版本在失败时保留，设备重建后首次点击精确命中 | `CORE40-20261225-R19-LIVE-GPU-03`：仓内 6 类末段故障零双推进恢复全绿 + LIVE RTX 3060 Ti D3D12 设备重建与 Chrome `WEBGL_lose_context` 恢复 `recDiff(d3d=0,gl=0)`、`dupBursts=0` | **通过** | Android/iOS 真机驱动级恢复待移动端硬件复测 |
| 05 生命周期 | 挂载、双窗同 `view-key` 开闭重开、旧票据/旧设备代次拒收、VFX 自然排空回收、世界重启、`Shutdown()` 清理 | `CORE40-20261225-R19-LIVE-GPU-03`：12/18/24 轮连续设备丢失重建及 `Shutdown()` 后 GPU `liveResources=0`、`pendingTextures=0`、`uiActiveLeases=0` | 通过 | 无 |
| 06 内存 | 退出零泄漏、零非法释放、长稳零资源增长 | `CORE40-20261225-R19-LIVE-GPU-03`：修复 `DEFECT-CORE50-01` 后 `nova_p23_live_runtime_e2e`（`delta12=0`）、`nova_td030_offscreen_blur_tests`（`delta18=0`）、`nova_runtime_spine_app_tests`（`delta8=0`）全精确 0 B 斜率，退出 `ActiveCount=0/ActiveBytes=0/InvalidDeallocationCount=0`，LIVE D3D12/WebGL2 `liveLeaks=0/hostLeaks=0` | **通过** | 无 |
| 07 并发 | 单线程与多线程确定性 | `Runtime2DApp` 渲染/UI 呈现通道契约限定主/渲染所有权线程串行执行（多线程任务确定性已由 `CORE-15`/`CORE-16` 独立关闭） | N/A | 依据：渲染与 UI 呈现桥按架构契约单线程串行拥有；待 `@rev-r19-b` 确认 |
| 08 性能 | 零 `WaitIdle` 稳态渲染与真实 GPU 帧耗采集 | `CORE40-20261225-R19-LIVE-GPU-03`：`nova_td030_offscreen_blur_tests` 120 帧 `steadyWaitIdle=0`；LIVE RTX 3060 Ti `gpu_pixel_parity`（渲染 `73.83 ms`/读回 `14.09 ms`）、`vfx_e2e_gpu`（`compute p50=760.8 us`, `indirectDraw p50=531.7 us`）；Chrome WebGL2（渲染 `18.70 ms`/读回 `3.70 ms`, `timeOnlyRedraw p50=200 us`） | **通过** | 30 分钟长稳留待专项压测 |
| 09 跨端 | 按 [ADR-0024](../../docs/adr/0024-four-platform-delivery.md) 分列 Windows D3D12、WebGL2 桌面、Android GLES3/Vulkan、iOS Metal | **已实机 GPU 通过**：Windows D3D12（RTX 3060 Ti，`12/12` + `5/5`）与桌面 Chrome ANGLE WebGL2（`12/12` + `5/5`）+ Emscripten WASM32 RenderCore/RHI；**宿主未测（不外推）**：Android GLES3/Vulkan 真机与 iOS/macOS Metal | **桌面双端真 GPU 通过 / 移动真机宿主未测** | 移动真机（Android/iOS）需在对应真机与 macOS 宿主补测，不以桌面端外推 |
| 10 正式集成 | 正式 `Runtime2DApp` + `RmlUi 6.1` + 官方 `spine-cpp 4.2` + 4 节点 NEF1 + LIVE Slang 消费闭环 | `CORE40-20261225-R19-LIVE-GPU-03`：全部组合回归已固化入 `test_runtime_presentation_e2e.cpp`、`test_runtime_spine_app.cpp`、`test_td030_offscreen_blur.cpp` 及 `verify.py`（7/7 含 `td019LiveSlang` 全绿） | **通过** | 无 |
| 11 真实制品 | 冻结基线 `09c7af2`、工具链、官方 Spine 4.2 / RmlUi `58c75153`、现烘 NPAC 与全部可执行目标 SHA-256 | 轮次 3 完整登记全部 5 份原生可执行目标与 LIVE GPU 报告制品 SHA-256，并经 `v00Exports` 验证 Web 导出包双轮确定性 | 通过 | 无 |
| 12 可观测性 | 运行号、完整命令、结构化遥测与硬件验证报告 | `CORE40-20261225-R19-LIVE-GPU-03` 全量日志、JSON 报告与硬件指标留档 | 通过 | 无 |
| 13 自动化回归 | 文档门禁 + 加固 `verify.py`（7/7）+ 官方 Spine 4.2 E2E + LIVE GPU 双套件 + `engine/rendering/rhi/verify.py` | 全部执行目标退出码 `0`、`python -B scripts/check_docs.py` 退出码 `0` | **通过** | 无 |
| 14 兼容 | [ADR-0012](../../docs/adr/0012-stl-boundary.md) 零 STL、`NOVA_ENABLE_SPINE=OFF/ON` 双档兼容、零公共 ABI 破坏 | `zeroStl` 30/30 文件 0 违规；`p21OpTableParity` 64 ops 通过；`render_pipeline.hpp` 零改动；Spine OFF/ON 与 Native/WASM 双档全绿 | **通过** | 无 |
| 15 独立复核 | 由实现者之外的复核人核对差异、原始证据并复跑 | 待 `@rev-r19-b` 独立复核 | 待复核 | 复核人：`@rev-r19-b`；复测命令见轮次 3 |

### 独立复核记录

- 复核人：待填（`@rev-r19-b`）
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
