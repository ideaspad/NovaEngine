# 任务证据记录 · CORE-40 组合帧与恢复

本记录依据[核心研发验收矩阵 · CORE-40](../../docs/engineering/CORE_ACCEPTANCE.md#core-40)、[证据模板](../../docs/templates/EVIDENCE.md)、[完成标准](../../docs/engineering/DEFINITION_OF_DONE.md)、[表现验收](../../docs/engineering/PRESENTATION_ACCEPTANCE.md)与[渲染验收](../../docs/engineering/RENDERING_ACCEPTANCE.md)编制，供研发、集成、复核与终审共同引用。

> **结论摘要**：**PARTIAL（NullDevice + CPU 软件路径 + 官方 Spine 4.2 + RmlUi 6.1 全量实测通过、零双推进、稳态零资源增长且退出零泄漏；四端真实硬件 GPU 像素读回未测，且将组合帧探针合入仓内主回归阻塞于 `high20-lead` 历史 `Review` 锁）。**
> - **已实测全部通过（Windows x64 MSVC 19.44 Release，仓外 `%TEMP%\nova-core-40`，全程 `0` 失败、`0` 堆泄漏、`0` GPU 句柄残留）**：
>   1. `tests/presentation/integration/verify.py`（`NOVA_ENABLE_SPINE=OFF`）：5/6 项执行并全过（`zeroStl` 27 文件 0 违规、`p21OpTableParity` 64 操作码摘要一致、`nova_p23_assembly_tests` PASS 0 泄漏、`v00Exports` 双轮确定性空目录+4 节点+断依赖恢复+ADR-0020 拒载全过、`nova_p23_live_runtime_e2e` 6 参数全过且 `leaks=0`）；`td019LiveSlang` 因本机无 `slangc` 诚实标记 `SKIPPED_NO_SLANGC`。
>   2. `nova_p23_live_runtime_e2e`（`NOVA_ENABLE_SPINE=ON` + 官方 Esoteric `spine-cpp 4.2@0cc0803ea700`）：独立 0 参数与 3 组现烘 NPAC 6 参数运行均 **PASS**（`4node=1 nef1=1 vfxQuads=2 spriteSegs=1 novaViewCb=18 qWin=1/1 leaks=0`）。
>   3. `test_td030_offscreen_blur`（`NOVA_ENABLE_SPINE=ON` 链接同一静态库）：**5/5 维度全部 PASS**（双窗口同 `view-key` 相机隔离、TD-020 Path A/B/C 模态模糊与世界/全帧截帧、257×129 奇数目标与 16 目标容量、上传/发布/设备丢失重建失败回滚恢复、120 帧稳态 `steadyWaitIdle=0`，`0` 失败、`0` 泄漏）。
>   4. **仓外零 STL 组合帧实测探针 `probe_core40.exe`**（`NOVA_ENABLE_SPINE=ON`，合并官方 Spine 4.2 + 现烘 4 节点 NEF1 的 10 记录统一 NPAC，直接驱动真实 `Runtime2DApp` + `NullDevice` + 官方 `spine-cpp 4.2` + `RmlUi 6.1` `<nova-view>`）：**582/582 断言通过、0 失败、`heap(count=0, bytes=0, invalidFree=0)`**。实证同帧绘制 Sprite + 官方 Spine 4.2 + 4 节点 NEF1 VFX + UI 至主屏与双离屏目标，覆盖画序插层（`PresOrderInsertAtSlot`）、单次姿态共享、15 条脚本回执与负例、双窗/旋转/Direct 命中、6 类末段失败注入与下帧零双推进恢复，以及 48 轮轮换故障恢复稳态零增长（`c23 -> c39`: `liveRes 131 -> 131`，`heap 716 / 45,534,636 B -> 716 / 45,534,636 B`，自然回收后降至 `689 / 45,510,524 B`，退出全部归零）。
> - **诚实区分未覆盖范围与阻塞项（严禁以 Null/CPU 结果外推真实 GPU）**：
>   1. **真实硬件 GPU 像素未测**：源码核查 [renderer_2d.cpp](../../engine/runtime_2d/renderer_2d.cpp#L5751-L5757) 确认 `NullDevice` 下 `ReadbackTextureRGBA8` 仅校验维度/同步并 `memset(..., 0)` 清零输出缓冲，**不执行 GPU 光栅化**（探针已显式实测 `nullZeroFilled=1`）。Windows D3D12、WebGL2（桌面与移动）、Android GLES3/Vulkan、iOS Metal 的真实同帧像素读回均属**未测**。
>   2. **历史 `Review` 锁限制仓内写入**：[runtime_app_render.cpp](../../engine/runtime_2d/runtime_app_render.cpp)（`C09-1220-rendergraph`）与 [test_runtime_presentation_e2e.cpp](../../tests/presentation/integration/test_runtime_presentation_e2e.cpp)（`C18-1220-vfx-clock`）仍处于 `high20-lead` 2026-12-21 历史 `Review` 占用下，本轮严守独占写集（仅交付 `reports/core/CORE-40.md`）。原仓内 `test_runtime_presentation_e2e.cpp` 默认未挂载 Spine（`enableSpine=false`），同帧 Spine+Sprite+VFX+UI 组合验证暂留存于仓外 `%TEMP%\nova-core-40\probe_core40.cpp`，待锁释放后并入仓内主回归。
>   3. **其他未测项与上游关联缺口**：本轮未测 `slangc`（`td019LiveSlang` 跳过）、WASM/ASan/UBSan 消毒档及多线程（`workerThreadCount > 0`）；上游模块各自独立缺陷仍跟踪于 [CORE-08](CORE-08.md)、[CORE-37](CORE-37.md)、[CORE-38](CORE-38.md) 与 [CORE-39](CORE-39.md)。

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
| 01 功能 | [CORE-40](../../docs/engineering/CORE_ACCEPTANCE.md#core-40) / `PRD-003,005`：同帧 Sprite+Spine+VFX+UI 主屏与离屏、画序、命中、回执 | `CORE40-20261224-MSVC-REL-01`（`nova_p23_live_runtime_e2e` Spine OFF/ON 双档 PASS）；`CORE40-20261224-PROBE-02`（`probe_core40` 582/582 PASS、`test_td030_offscreen_blur` 5/5 PASS） | 通过（软件路径） | 硬件 GPU 像素光栅化对照见检查 09；上游 Spine/VFX/Painter 专项缺口见 [CORE-08](CORE-08.md)、[CORE-37](CORE-37.md)、[CORE-38](CORE-38.md)、[CORE-39](CORE-39.md) |
| 02 边界 | 奇数 257×129 离屏目标、空视口裁剪、16/17 离屏容量、64/65 回执饱和、129 `<nova-view>` 槽超限、短读回缓冲、越界尺寸 | `CORE40-20261224-MSVC-REL-01`（TD-027/030 全部边界 PASS）；`CORE40-20261224-PROBE-02`（`test_td030_offscreen_blur` 边界全过、`probe_core40` 64 B 短读回拒载 `OutOfCapacity`） | 通过 | 无 |
| 03 错误 | 坏目录、非法时钟写、未声明动画键、目标 #2 上传故障、预检环、二段失败、提交后发布故障、局部重建失败均返回约定 `ErrorCode` | `CORE40-20261224-MSVC-REL-01` & `PROBE-02`：全部返回精确结构化错误码与错误定位，零静默吞错 | 通过 | 无 |
| 04 恢复 | 6 类末段故障后下帧恢复，零双推进，旧命中/版本在失败时保留，设备重建后首次点击精确命中 | `CORE40-20261224-PROBE-02`：`F1a/F1b/F2/F3/F4/F5/F6` 全部通过（含 `F1b` `AdvanceFrame` 末段失败后 `RenderFrame` 零额外步进恢复与 `F6` 两次局部重建失败 0 泄漏后恢复） | 通过（软件路径） | 物理 GPU 驱动级 `DXGI_ERROR_DEVICE_REMOVED` / `webglcontextlost` 真机恢复待硬件后端复测 |
| 05 生命周期 | 挂载、双窗同 `view-key` 开闭重开、旧票据/旧设备代次拒收、VFX 自然排空回收、世界重启、`Shutdown()` 清理 | `CORE40-20261224-MSVC-REL-01` & `PROBE-02`：关闭文档完成围栏后 `uiActiveLeases=0`，48 轮长稳后 VFX 自动回收，`Shutdown()` 后 GPU `liveResources=0` | 通过 | 无 |
| 06 内存 | 退出零泄漏、零非法释放、48 轮轮换末段故障恢复零资源增长 | `CORE40-20261224-MSVC-REL-01`（双档 `leaks=0`）；`CORE40-20261224-PROBE-02`（`S3-SOAK48` `c23->c39` 0 B 增长，退出 `heap(count=0,bytes=0,invalidFree=0)`，`liveResources=0`） | 通过 | 本轮未运行 ASan/UBSan 消毒档，待 Nightly/Release WASM 或原生消毒档复测 |
| 07 并发 | 单线程与多线程确定性 | 本轮以 `workerThreadCount=0` 单线程运行 | 未测 | 多线程工人档（`workerThreadCount > 0`）下的组合帧与恢复留待后续 `CORE-16` / `CORE-50` 复测 |
| 08 性能 | 零 `WaitIdle` 稳态渲染与成本记录 | `CORE40-20261224-PROBE-02`：`test_td030_offscreen_blur` 120 帧 `steadyWaitIdle=0, blurResidentBytes=1474560, avgOffscreenNs=2083, avgEncodeNs=5100, avgPresentNs=1000`；`NullDevice` 无 GPU 时间戳（诚实报 `GpuUnavailable`） | 部分采集（仅 Null CPU） | 真实 GPU 帧耗时 P50/P95/P99 与 30 分钟长稳待硬件档按 [TESTING.md](../../docs/engineering/TESTING.md) 采集 |
| 09 跨端 | 按 [ADR-0024](../../docs/adr/0024-four-platform-delivery.md) 分列 Windows D3D12、Android GLES3/Vulkan、iOS Metal、WebGL2 桌面与移动实机像素回读 | 本轮仅运行 Windows x64 MSVC Release `NullDevice` + CPU 软件路径；四端真实 GPU 像素均未实跑 | **未测** | 严禁以 Null/CPU 替代四端硬件 GPU 像素验收；需在真实 D3D12 / WebGL2（桌面+移动）/ Android GLES3 & Vulkan / iOS Metal 分别采集回读图与差异报告 |
| 10 正式集成 | 正式 `Runtime2DApp` + `RmlUi 6.1` + 官方 `spine-cpp 4.2` + 4 节点 NEF1 消费闭环 | `CORE40-20261224-PROBE-02` 已经正式 `Runtime2DApp::InitializeWithPackage` / `StepFixedTicks` / `AdvanceFrame` / `RenderFrame` 驱动全部四子系统；但仓内 `test_runtime_presentation_e2e.cpp` 尚未含 Spine 组合场景且被 `high20-lead` 锁定，另 `td019LiveSlang` 缺 `slangc` 跳过 | 阻塞（仓内固化与真宿主待补） | 待 `high20-lead` 释放 `C09-1220-rendergraph` / `C18-1220-vfx-clock` 后将 `probe_core40` 并入仓内回归，并在真实平台宿主（Windows DX12 / WebGL2 等）与 `slangc` 环境下复测 |
| 11 真实制品 | 冻结基线、工具链、官方依赖锁、现烘 NPAC 与全部可执行目标 SHA-256 | 已完整冻结 `b5680c0`、`spine-cpp 4.2@0cc0803ea700` 与 10 份仓外制品 SHA-256，并经 `v00Exports` 验证 Web 导出包确定性 | 通过（开发测试档） | 正式四端交付游戏导出包像素/恢复复测另归 `P25` / `CORE-50` |
| 12 可观测性 | 运行号、完整命令、遥测（`RuntimePresentationTelemetry` / `FramePathTelemetry` / `NullStats` / `OffscreenRecoveryReport`）、诚实标明 `GpuUnavailable` | `CORE40-20261224-MSVC-REL-01` & `PROBE-02` 均保留仓外完整日志，`qualityGpuUnavailableWindows == qualityEvaluatedWindows` | 通过 | 无 |
| 13 自动化回归 | 文档门禁 + `verify.py`（Spine OFF）+ `nova_p23_live_runtime_e2e`（Spine ON）+ `test_td030_offscreen_blur` + `probe_core40` | 全部执行目标退出码 `0`、`python -B scripts/check_docs.py` 退出码 `0` | 通过 | 待历史 `Review` 锁释放后将 `probe_core40` 固化至仓内 CMake/CTest 回归 |
| 14 兼容 | [ADR-0012](../../docs/adr/0012-stl-boundary.md) 零 STL 边界、`NOVA_ENABLE_SPINE=OFF/ON` 双档兼容、P21 操作码表一致性 | `zeroStl` 27/27 文件 0 违规；`p21OpTableParity` 64 ops 通过；`probe_core40.cpp` 严格零 STL 经 `/W4 /WX /GR- /EHs-c-` 零警告编过；双档（Spine OFF/ON）均正常构建并全绿通过；零引擎 API/ABI 改动 | 通过 | 无 |
| 15 独立复核 | 由实现者以外的复核人核对原始证据、软件/硬件边界划分并复跑 | 待 `@rev-r3-render` 独立复核 | 未测 | 复核人：`@rev-r3-render`；复测命令见上文轮次 1 & 轮次 2 |

### 独立复核记录

- 复核人：待填（`@rev-r3-render`）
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
