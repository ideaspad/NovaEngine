# CORE-35 证据记录：纹理上传与替换（C12-01 / PRD-002, PRD-005）

> 依据 [核心验收矩阵 CORE-35](../../docs/engineering/CORE_ACCEPTANCE.md#core-35)、[核心研发台账](../../specs/core-work.md)、[渲染验收矩阵 §2.2](../../docs/engineering/RENDERING_ACCEPTANCE.md)、[完成标准](../../docs/engineering/DEFINITION_OF_DONE.md) 与 [证据模板](../../docs/templates/EVIDENCE.md)。  
> **总评（Baseline `b5680c0`）**：**受阻（SOURCE-WRITE BLOCKED）/ NullDevice 核心事务与越界拒载通过 + 实跑复现 3 项 P1 运行时缺陷（`DEF-35-01`、`DEF-35-02`、`DEF-35-03`）+ 真实 GPU 后端未测**。  
> - **已验证通过（Windows x64 MSVC Release + `NullDevice`，0 泄漏、0 STL）**：既有套件 `nova_catalog_texture_transaction_tests`（`held=72, failed_uploads=24, reclaimed=122`）与 `nova_offscreen_retire_tests`（64 组 / 256 满队列 / 恢复）全绿；仓外零 STL 探针 `probe_core35.cpp`（`261 checks, 0 failures, 0 leaks, STL_CONTAINER_HITS=0`）实证 RHI 局部/子区域上传越界 16/16 拒载、RHI 提交失败保旧与围栏门控延迟释放、Runtime2D 项目纹理 `Begin/Commit` 热换与 Catalog 事务提交失败保旧像素/待退役字节/单次版本递增及释放后归零、以及 `Renderer2D` 已绘制外部精灵在途帧替换的围栏门控释放均通过。  
> - **已实跑复现缺陷（需释放 Legacy 预约后修复）**：① `DEF-35-01`（P1）：`Renderer2D::StageExternalSpriteUploadRGBA8` 提交失败后重试导致 `publishedVersion` 跳升两次（`1 -> 3`, `retryVersionDelta=2`），违反“重试只切一次版本”；② `DEF-35-02`（P1）：`FinishStagedSpriteUpload` 调 `TextureHydrator::Finish` 在检查 `spriteActiveReaders` 前即销毁旧 GPU 纹理，未绘制纹理在持读租约且 `pendingRetiredTextures==1` 时 GPU 对象已失效；③ `DEF-35-03`（P1）：项目纹理替换路径 `Renderer2D::UploadTextureRGBA8` 在旧帧仍在途时强制执行未计入 `waitIdleCalls` 的同步 `m_device->WaitIdle()`，而非纯围栏异步退役。  
> - **阻塞持有人（2026-12-20 / 2026-12-21 Legacy `Review` 预约，严守写集未修改任何源码或测试）**：
>   - `high20-lead`：`C22-1220-catalog`（持有 `engine/runtime_2d/runtime_project_textures.cpp`、`engine/runtime_2d/tests/test_catalog_texture_transaction.cpp`）
>   - `high20-lead`：`C10-1220-renderer`（持有 `engine/runtime_2d/renderer_2d.cpp`、`engine/runtime_2d/renderer_2d.hpp`、`engine/rendering/renderer_2d`）
>   - `high20-lead`：`C07-1220-rhi`（持有 `engine/rendering/rhi/device/device_base.cpp`、`engine/rendering/rhi/device/device_base.hpp`、`engine/rendering/rhi/tests/test_null.cpp`、`engine/rendering/rhi/backends/webgl2/webgl2_device.cpp`）
>   - `high20-lead`：`C08-1220-renderer-identity`（持有 `engine/rendering/rhi/backends/null/null_device.hpp`、`engine/rendering/rhi/device/device.hpp`、`engine/rendering/rhi/device/rhi_types.hpp`）
>   - `high20-rhi`：`C07-1220-clear`（持有 `engine/rendering/rhi/resources/descriptors.cpp`、`engine/rendering/rhi/resources/descriptors.hpp`、`engine/rendering/rhi/tests/test_resources.cpp`）

---

## 任务与预登记

| 项目 | 内容 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) **领域 12（Asset）与领域 07（RHI）交汇**；主责 [CORE-35](../../docs/engineering/CORE_ACCEPTANCE.md#core-35) / 原编号 [C12-01](../../specs/009-industrial/work.md) / [TASK-009-08](../../specs/009-industrial/tasks.md)；前置 [CORE-03](./CORE-03.md)（纹理限制与预算）、[CORE-04](./CORE-04.md)（资源公开接口与热换）、[CORE-31](./CORE-31.md)（设备与资源代次）；关联 `CORE-36`（离屏目标）、`CORE-40`（组合帧与恢复）、`CORE-49`（UI 热换）；需求 [PRD-002、PRD-005](../../docs/product/PRD.md)、`FR-003-01`、`FR-009-02`、`FR-009-08`、`TEST-009-08`；规范 [RHI 规格](../../docs/rhi.md)、[C12 资产规范](../../docs/asset.md)、[ADR-0012](../../docs/adr/0012-stl-boundary.md)、[ADR-0024](../../docs/adr/0024-four-platform-delivery.md)、[ADR-0030](../../docs/adr/0030-pre-release-iteration.md)。 |
| 验收范围 | **本次交付物**：① 仓外 MSVC x64 Release 构建并实跑既有回归 `nova_catalog_texture_transaction_tests`（[test_catalog_texture_transaction.cpp](../../engine/runtime_2d/tests/test_catalog_texture_transaction.cpp)）与 `nova_offscreen_retire_tests`（[test_offscreen_retire.cpp](../../tests/renderer_transactions/test_offscreen_retire.cpp)）；② 编写、编译并实跑仓外零 STL C++20 探针 `%TEMP%\nova-core-35\probe_core35.cpp`（5 组测试套件 `S1..S5`，261 项断言 + `dumpbin /symbols` 零 STL 核查）；③ 本只读取证与缺陷/修复方案报告 `reports/core/CORE-35.md`。<br>**独占写入范围**：仅 `reports/core/CORE-35.md`（Claim `CORE-35`，Owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`，Baseline `b5680c0e1092a132e6ebf3dfdaf44946073f4f49`）。<br>**正式消费者**：`CommandEncoder::CopyBufferToTexture` / `DeviceBase::PreflightFrame`（RHI 上传层）、`Renderer2D`（外部精灵图集分阶段上传 `StageExternalSpriteUploadRGBA8` / `FinishStagedSpriteUpload` / `ReclaimRetiredTextures` 与项目纹理批事务）、`Runtime2DApp`（`RegisterProjectTextureRGBA8`、`BeginRuntime2DProjectTextureReload` / `CommitRuntime2DProjectTextureReload`、`AutoMountPresentationPackage`）。<br>**适用目标与构建档**：Windows x64 MSVC `19.44.35229.0` Release（`NullDevice`，无头软件控制面，零 STL）。<br>**排除范围**：修改任何被 Legacy `Review` 预约占用的仓内 C++ 源码或测试；真实 GPU 后端（Windows D3D12 / WebGL2 桌面与移动 / Android GLES3 & Vulkan / iOS Metal）像素回读与硬件围栏实跑；正式游戏导出制品。 |
| 预期 | 1. **局部/子区域上传越界拒绝**：RHI `CopyBufferToTexture` 与 `PreflightFrame` 对 X/Y 越界、`u32` 溢出、Mip 缩减越界、越界 Mip/ArrayLayer、`depth != 1`、零尺寸、行距/行高不足、源缓冲越界及压缩格式（BC3）非块对齐上传均须在录制/预检阶段明确拒载（`InvalidArgument` / `InvalidAlignment`），零命令写入、零已写区域污染，后续合法邻区与 Mip 上传恢复通过。<br>2. **提交失败保留旧像素与待退役字节**：上传提交失败（`SimulateNextSubmitFailure`）须完整保留原纹理句柄、旧 CPU/NRG1 像素、`pendingStagingBytes == 0`、`retiredLeaseBytes` 不产生幽灵增量，且失败候选 GPU 对象被清理、无泄漏。<br>3. **旧帧仍在读时替换、单次版本递增与真实完成后释放**：旧帧提交尚未完成时触发替换与故障重试，重试仅切换一次版本（`v -> v + 1`），旧 GPU 纹理/视图在旧帧围栏完成前（及持有外部视图/读租约期间）绝不得提前销毁，仅在真实围栏/帧完成后释放并归零待退役计数与堆内存泄漏。 |
| 输入 | 1. 源码基线：`b5680c0e1092a132e6ebf3dfdaf44946073f4f49`（工作区干净，零源码修改）。<br>2. 仓外探针源码：`%TEMP%\nova-core-35\probe_core35.cpp`（`49,470 B`，SHA-256 `fd033db116f09f0293ccfe937e209f5e92d48ea4793f4a80ade04681debb6218`），固定确定性像素样本（`16×16 RGBA8` = `1,024 B` 像素 / `1,032 B` NRG1、`8×8 RGBA8`、`16×16 BC3` 3-mip 2-layer 纹理）。<br>3. 既有仓内用例：`engine/runtime_2d/tests/test_catalog_texture_transaction.cpp`（含 `72` 外部视图驻留 + `24` 次失败上传 + `3×64` 满容量替换 + 提前关停）与 `tests/renderer_transactions/test_offscreen_retire.cpp`（`64` 离屏组 + `256` 满延迟队列背压）。 |

---

## 一、实测结果总览与缺陷清单（Baseline `b5680c0`）

### 1.1 五组探针套件（`probe_core35.cpp`）与既有回归实测明细

| 套件 / 目标 | 验证内容 | 核心实测观测 | 结论 |
| --- | --- | --- | :---: |
| **`S1_OOB_SUBREGION_UPLOAD`** | `16×16 RGBA8`（3 mip、2 layer）与 `16×16 BC3` 纹理的 16 项越界/畸形局部上传（X/Y 溢出、`u32` 绕回、Mip1 `8×8` / Mip2 `4×4` 越界、越界 mip/layer、`depth=2`、零宽高、`bytesPerRow < tightRowBytes`、`rowsPerImage < height`、源缓冲尾部越界、BC3 非 4×4 对齐与越界、以及 `PreflightFrame` `PlannedUploadDesc` 越界）+ 邻区恢复 | 16/16 越界全部拒载（`InvalidArgument` / `InvalidAlignment`），编码器命令数 `0`、`submissionsSucceeded` 与 `copyCalls` 零变化、`IsTextureRegionWritten` 保持基准 `[2..10)×[4..12)` 未污染；随后 3 次合法子区域（`[10..16)×[4..12)`、Mip1 `[4..8)×[4..8)`、BC3 `[4..8)×[4..8)`）上传成功并精确合并覆盖区，退出 `live=0` | **通过** |
| **`S2_RHI_SUBMIT_FAIL_AND_INFLIGHT_RETIRE`** | RHI 层局部更新提交失败保旧 + Frame 1 正在采样 `texV1` 且未完成时替换为 `texV2`（含候选上传首败重试）与逐步推进围栏 | 局部更新提交失败后 `submissionsSucceeded` 不变、`submissionsFailed + 1`、`texV1` 已写区域保留；Frame 1 在途期间 `RetireTexture(texV1, viewV1)` + `DestroyBindGroup(bgV1)` 进入延迟队列（`deferred_before_fence=3`），在 `Poll()`、`CompleteSubmissionsUpTo(frame1Tok - 1)` 及 `CompleteSubmissionsUpTo(frame1Tok)` 阶段旧对象均**零提前销毁**；仅在 `CompleteSubmissionsUpTo(v2Tok)` 后 3 个旧对象（`bgV1`/`viewV1`/`texV1`）精确释放，`PendingDeferredCount()==0`，退出 `live=0` | **通过** |
| **`S3_PROJECT_TEXTURE_RELOAD_TX`** | `Runtime2DApp` `Begin/CommitRuntime2DProjectTextureReload`（`16×16` = `1,032 B` NRG1）与 `RegisterProjectTextureRGBA8` 在提交失败下的旧像素/待退役字节/单次版本递增 + 在途帧替换 + 外部视图驻留 | ① `CommitReload` 注入提交失败：`ResolveProjectTexture` 保持 `texV1`、旧租约与新取租约均精确读回 `pxV1` 与 `ver1=1`、`pendingStagingBytes=0`、`retiredLeaseBytes=0`、候选纹理释放无泄漏；重试提交仅递增一次版本（`ver1=1 -> ver2=2`），`oldLeaseV1` 仍读 `pxV1` 且 `retiredLeaseBytes=1,032 B`，释放 `oldLeaseV1` 后 `retiredLeaseBytes=0`。② `RegisterProjectTextureRGBA8` 在 Frame N 在途时提交失败保留 `texV2`/`pxV2`/`retiredLeaseBytes=0` 且 `frameInFlightAfterFail=1`；重试仅递增一次版本（`ver2=2 -> ver3=3`），外部视图驻留使 `texV2` 保持 `pendingTextures=1` 直至视图销毁 `Poll()` 回收。③ **实测缺陷 `DEF-35-03`**：重试成功路径 `uploadForcedWaitIdle=1` 且 `waitIdleCounterDelta=0`（见 §1.2） | **事务通过 / 复现 `DEF-35-03`** |
| **`S4_SPRITE_STAGED_INFLIGHT_AND_SUBMIT_FAIL`** | `Renderer2D` 非 `WaitIdle` 分阶段精灵图集替换（`StageExternalSpriteUploadRGBA8` / `FinishStagedSpriteUpload` / `ReclaimRetiredTextures` / `AcquireSpriteReaderLease`） | ① **S4b（真在途帧读旧图替换）通过**：`Stage(texB)` 提交 `uploadTokB` → `RenderFrame(texA)` 提交 `frameNTok > uploadTokB` → 仅完成 `uploadTokB` → `FinishStagedSpriteUpload` 切至 `texB` 且版本单增（`3 -> 4`）；在 `frameNTok` 完成前 `pendingRetiredTextures=1` 且 `GetTextureDesc(texA)` 存活；仅在 `CompleteSubmissionsUpTo(frameNTok)` + `ReclaimRetiredTextures()` 后 `texA` 释放、`pendingRetiredTextures=0`。② **S4c-1（已绘制纹理 + 读租约）通过**：持 `AcquireSpriteReaderLease()` 保持已绘制 `texB` 在 GPU 存活直至 `ReleaseSpriteReaderLease()`。③ **实测缺陷 `DEF-35-01`（S4a）**：提交失败后重试版本双增（`ver0=1 -> verA=3, retryVersionDelta=2`）。④ **实测缺陷 `DEF-35-02`（S4c-2）**：未绘制 `texC` 持读租约替换时 `pendingRetired=1` 但 `texCAliveOnGpuWhileReaderLeaseHeld=0` | **在途绘制帧通过 / 复现 `DEF-35-01` & `DEF-35-02`** |
| **`S5_CATALOG_PARTIAL_SUBMIT_FAILURE`** | 2 纹理 Presentation Catalog 第 2 张上传注入提交失败 + 重试 | 第 2 张上传失败后双旧纹理句柄、`catalogMountEpoch=1` 与 `contentVersion=10` 完好、候选纹理无泄漏；重试同目录后 `catalogMountEpoch` 仅递增一次（`1 -> 2`），双纹理更新为 `version=11, width=8`，退出 `live=0` | **通过** |
| **`nova_catalog_texture_transaction_tests`** | 仓内既有事务套件（启动顺序、不可绘制尺寸拒载、提交失败、重试、设备重绑、`3×64` 满表替换、`72` 外部视图 + `24` 失败上传 + 提前关停） | `PROJECT_RETIRE held=72 failed_uploads=24 shutdown_early=1 pending=0 reclaimed=122 views=122`，`exit 0`，堆分配 0 泄漏 | **通过** |
| **`nova_offscreen_retire_tests`** | 仓内既有离屏与项目纹理退役背压套件（`64` 离屏组、`256` 满延迟队列、`3` 次驱逐拒绝、`3` 次重试拒绝、恢复与关停） | `PASS offscreen 64 groups, 256 full, 3 eviction refusals, 3 retry refusals, recovery, shutdown, zero leaks`，`exit 0`，堆分配 0 泄漏 | **通过** |

### 1.2 本轮实跑复现的 3 项 P1 缺陷（源码写入受 Legacy `Review` 预约阻塞）

| 编号 | 严重度 | 缺陷摘要 | 源码定位 | 最小实测反例 |
| --- | :---: | --- | --- | --- |
| **DEF-35-01** | **P1** | **`Renderer2D::StageExternalSpriteUploadRGBA8` 提交失败后重试导致 `publishedVersion` 递增两次（违反“重试只切一次版本”）** | [renderer_2d.cpp](../../engine/runtime_2d/renderer_2d.cpp#L2791-L2818)（`BeginSpriteUpload`） | `BeginSpriteUpload` 在调用 `impl.spriteHydration->Upload()` **之前**先执行 `++impl.lastCpuAssetVersion`，并将候选字节 `Complete()` + `Publish()` 到 `impl.assetManager`。`S4a` 实测基线 `ver0=1`，注入 `SimulateNextSubmitFailure()` 使 `StageExternalSpriteUploadRGBA8` 返回 `InternalError`；撤除故障后重试同一上传并完成 `FinishStagedSpriteUpload`，实测 `verA_after_fail_retry=3`（`retryVersionDelta=2` 而非 `1`），版本 `2` 被永久跳过且失败分支已提前推进了 CPU 资产版本与旧租约退役态。 |
| **DEF-35-02** | **P1** | **`FinishStagedSpriteUpload` 提前调 `TextureHydrator::Finish` 销毁旧 GPU 纹理，绕过 `spriteActiveReaders` 与 `retiredSprites.fenceToken` 保护** | [renderer_2d.cpp](../../engine/runtime_2d/renderer_2d.cpp#L4016-L4044)；[texture_hydrator.hpp](../../engine/asset/texture_hydrator.hpp#L451-L462)、[L780-L796](../../engine/asset/texture_hydrator.hpp#L780-L796) | `FinishStagedSpriteUpload` 先调 `FinishSpriteUpload` → `TextureHydrator::Finish` → `RetirePair(oldVisual)` → 立即调用 `device.DestroyTextureView`/`DestroyTexture`，**随后**才把 `m_spriteAtlasTex` 压入 `m_impl->retiredSprites` 并记录 `ret.fenceToken = m_impl->lastSubmittedFrameToken`。在 `S4c-2` 中，`texC` 尚未进入 `batchFrames` 绑定组缓存，调用方显式持有 `AcquireSpriteReaderLease()`（`activeReaderCount==1`）后替换 `texC -> texD`：`AssetTextureState().pendingRetiredTextures` 报告 `1`，但 `gpu.GetTextureDesc(texC).IsOk()` 已变为 **`0`（GPU 对象已被立刻销毁）**。即使在已绘制的 `S4b`/`S4c-1` 路径中，旧 GPU 纹理之所以侥幸存活，也仅是被动依赖 `batchFrames` 活绑定组令 `DestroyTextureView` 报错 `InvalidState`（触发 `TextureHydrator::m_destroyErrors++`）而兜底落入 `m_retiredPairs`，并非设计上的显式围栏/读者门控。 |
| **DEF-35-03** | **P1** | **项目纹理替换 `Renderer2D::UploadTextureRGBA8` 在旧帧在途时强制同步 `m_device->WaitIdle()`，且未计入 `WaitIdleCallCount()`** | [renderer_2d.cpp](../../engine/runtime_2d/renderer_2d.cpp#L1353-L1406)（特别是 [L1392-L1396](../../engine/runtime_2d/renderer_2d.cpp#L1392-L1396)） | `S3b` 在提交 Frame N（`inFlightFrameTok` 未完成）后重试 `RegisterProjectTextureRGBA8` 替换纹理 `5501`：`UploadTextureRGBA8` 在 `Submit` 成功后直接调用 `m_device->WaitIdle()`，导致 `inFlightFrameTok` 在 `CommitProjectTextureBatch()` 退役旧纹理之前即被同步抽干（`uploadForcedWaitIdle=1`），且 `Renderer2D::WaitIdleCallCount()` 增量为 **`0`**（`waitIdleCounterDelta=0`，隐藏了真实 GPU 管线停顿）。这与 [渲染验收 §2.2](../../docs/engineering/RENDERING_ACCEPTANCE.md)“不存在正常帧隐式等待空闲”及异步围栏延迟退役语义冲突。 |

### 1.3 上游关联缺口（引用已核实报告，不掩盖）

- **预算与单件上传上限（[CORE-03](./CORE-03.md)）**：`2048×2048 RGBA8` 经 `NRG1` 封装（`16,777,224 B`）超出默认 `16,777,216 B` 单件/在途限额 `+8 B`（`DEF-01`）；默认 `4 MiB` 上传环在到达 `AssetManager` 前拦截 `> 4 MiB` 纹理（`DEF-03`）；`RegisterProjectTextureRGBA8` 拒载后未重置 `nrg1PackScratch`（`DEF-04`）。
- **公开头缺失（[CORE-04](./CORE-04.md)）**：`BeginRuntime2DProjectTextureReload` / `CommitRuntime2DProjectTextureReload` / `RollbackRuntime2DProjectTextureReload` / `AcquireRuntime2DProjectTextureLease` / `QueryRuntime2DAssetResidencyBreakdown` 尚未进入公开头（`GAP-01`/`GAP-02`），本探针 `probe_core35.cpp` 仍须与 `test_wave_integration.cpp` 一样前向声明上述符号。

---

## 二、NullDevice 软件控制面验证 vs 真实 GPU 后端口径分列（严格禁止外推）

> **原则**：遵循 [项目原则](../../docs/CONSTITUTION.md)、[四平台交付 ADR-0024](../../docs/adr/0024-four-platform-delivery.md) 与 [CORE-31](./CORE-31.md) 口径，下表严格隔离本轮 `b5680c0` 上的 `NullDevice` CPU 软件控制面实测结果与五大真实 GPU 后端状态；**`NullDevice` 无真实纹理显存上传拷贝、无光栅化像素采样回读、无硬件围栏（`ID3D12Fence` / `VkFence` / `glFenceSync` / `MTLCommandBuffer`），其通过结论严禁外推至任何真实 GPU 后端。**

| 后端 / 平台目标 | `b5680c0` 本轮状态 | 后端实现位置与验证入口 | 覆盖边界与缺口说明 |
| --- | :---: | --- | --- |
| **Null（CPU 软件控制面 / 故障注入）** | **已实跑（核心事务与 OOB 通过；复现 3 项 P1 缺陷）** | [null_device.cpp](../../engine/rendering/rhi/backends/null/null_device.cpp)、`nova_catalog_texture_transaction_tests`、`nova_offscreen_retire_tests`、`%TEMP%\nova-core-35\probe_core35.cpp` | 本轮完成 MSVC x64 Release 实跑（`261` 探针断言 + 2 套仓内回归，0 泄漏、0 STL）。已完整验证命令校验、预检、提交失败回滚、资产租约像素与待退役字节、围栏令牌延迟释放控制面；**不包含真实显存像素回读与驱动竞争检测**。 |
| **Windows Direct3D 12** | **未测（Unverified on `b5680c0`）** | [d3d12_commands.inc](../../engine/rendering/rhi/backends/d3d12/d3d12_commands.inc#L126) / [L362](../../engine/rendering/rhi/backends/d3d12/d3d12_commands.inc#L362)；`tests/rhi_d3d12/run_d3d12_hardening.py`、`NOVA_BUILD_LIVE_PROPERTY_D3D12` | 本轮未运行真实 D3D12 GPU 纹理上传（`CopyTextureRegion`）、Debug Layer / GBV 校验、在途帧换图回读及 `ID3D12Fence` 硬件释放验证。需在真实 D3D12 后端补测局部子区域上传像素回读与大纹理上传环分块路径。 |
| **WebGL2（Web 桌面 & 移动浏览器）** | **未测（Unverified on `b5680c0`）** | [webgl2_commands.cpp](../../engine/rendering/rhi/backends/webgl2/webgl2_commands.cpp#L828) / [L1707](../../engine/rendering/rhi/backends/webgl2/webgl2_commands.cpp#L1707)；`engine/rendering/rhi/backends/webgl2/verify.py`、`tests/rhi/verify.py` | 本轮未在 Chrome 桌面或移动浏览器执行 `texSubImage2D` / PBO 解包缓冲偏移局部上传、奇数行宽/非连续行距、零同步回读与 `glFenceSync` 在途帧换图实测。 |
| **Android GLES3** | **未测（Unverified on `b5680c0`）** | `tests/rhi_gles3/verify.py` 及真机打包实跑 | 本轮未运行 Android NDK 交叉构建与真机 GLES3 `glTexSubImage2D` / `EGL` 上下文恢复及换图像素回读。 |
| **Android Vulkan（1.1 Classic & 1.3 Enhanced）** | **未测（Unverified on `b5680c0`）** | [vulkan_device.cpp](../../engine/rendering/rhi/backends/vulkan/vulkan_device.cpp#L1531)；`tests/vulkan_android/verify.py` 及真机实跑 | 本轮未运行真机 Vulkan `vkCmdCopyBufferToImage` 验证层（0 错 0 警）、`VkFence` 在途帧换图与 Vulkan 1.3 增强路径实测。 |
| **iOS Metal** | **阻塞（Blocked on Windows host）** | [metal_device.mm](../../engine/rendering/rhi/backends/metal/metal_device.mm#L1137)；`engine/rendering/rhi/backends/metal/tests/` 及 Mac Xcode 27+ 真机实跑 | Windows 宿主机无 macOS / Xcode 27+ / Apple3+ 真机，无法编译或执行 Metal `MTLBlitCommandEncoder::copyFromBuffer:toTexture:` 与完成回调释放实测（见 [ADR-0031](../../docs/adr/0031-ios-metal-baseline.md)）。 |

---

## 三、修复方案与解阻清单（待 Legacy `Review` 预约释放后按 `CORE-03 -> CORE-04 -> CORE-35` 落地）

1. **修复 `DEF-35-01`（`BeginSpriteUpload` 提交失败不得提前消耗/发布版本）**：
   - 改由 `AssetManager::BeginAssetReload`（而非先 `++lastCpuAssetVersion` 再 `Complete/Publish`）暂存候选 `NRG1` 载荷，待 `spriteHydration->Upload()` 成功提交后再推进/保留事务；若 `Upload()` 失败，立即 `RollbackAssetReload` 归零暂存字节且不递增 `lastCpuAssetVersion` / 不发布新版本，保证重试时 `publishedVersion` 严格只切一次（`v -> v + 1`）。
2. **修复 `DEF-35-02`（统一 `FinishStagedSpriteUpload` 与 `TextureHydrator` 的围栏与读者门控）**：
   - 将 `TextureHydrator::Finish` 中的立即 `RetirePair(oldVisual)` 拆分为“移交旧 `(Texture, TextureView)` 给调用方或挂入按外部 `fenceToken` + `activeReaderCount` 门控的退休队列”；在 `Renderer2D::FinishStagedSpriteUpload` 中先绑定 `ret.fenceToken = m_impl->lastSubmittedFrameToken`，仅当 `spriteActiveReaders == 0` 且 `m_device->IsComplete(ret.fenceToken)` 时，在 `ReclaimRetiredTextures()` 中按先 `batchFrames.InvalidateView` 后 `RetireTexture`/`DestroyPair` 顺序释放，消除 `DestroyTextureView` 报错兜底与未绘制纹理被提前销毁的竞态。
3. **修复 `DEF-35-03`（消除 `UploadTextureRGBA8` 隐式 `WaitIdle()` 或转为分阶段异步上传）**：
   - `UploadTextureRGBA8` 在 `Submit` 成功后改为把暂存缓冲 `staging` 交由 `DestroyBuffer`（已在 `DeviceBase::BeginDestroyCommon` 绑定 `m_lastSubmittedToken` 延迟销毁），不再于正常替换路径调用 `m_device->WaitIdle()`（或在必须同步初始化的静态路径显式递增 `m_waitIdleCalls` 并与运行期异步替换解耦），确保项目纹理替换在旧帧仍在读时通过 `RetireTexture` + 真实围栏完成异步回收。
4. **补齐仓内自动化回归**：
   - 释放 `high20-lead`（`C22-1220-catalog`、`C10-1220-renderer`、`C07-1220-rhi`、`C08-1220-renderer-identity`）与 `high20-rhi`（`C07-1220-clear`）Legacy `Review` 预约后，将 `%TEMP%\nova-core-35\probe_core35.cpp` 的 5 组用例（含 `DEF-35-01/02/03` 修正断言：`retryVersionDelta == 1`、`texCAliveOnGpuWhileReaderLeaseHeld == 1`、`uploadForcedWaitIdle == 0`）并入仓内正式测试目标，并补跑 D3D12 / WebGL2 真实 GPU 子区域上传与在途替换像素回读。

---

## 运行与复测

### 公共环境与工具链

| 项目 | 值 |
| --- | --- |
| 日期 / 宿主 | `2026-12-24` / Microsoft Windows 10 专业版 `10.0.19045`（x64，PowerShell 5.1），完全离线执行 |
| 源码修订与写集 | Baseline `b5680c0e1092a132e6ebf3dfdaf44946073f4f49`；仓内零源码修改，仅新增 `reports/core/CORE-35.md` |
| 工具链 | MSVC `cl.exe 19.44.35229.0`（Visual Studio Build Tools 2022 `D:\UnityBuildTools2022` x64，`/std:c++20 /O2 /Ob2 /DNDEBUG /MD /W4 /WX /permissive- /utf-8 /GR- /EHs-c- /fp:precise /Zc:__cplusplus`）、CMake `4.5.1`、Ninja `1.13.2`、Python `3.14.6` |
| 仓外隔离输出根 | `%TEMP%\nova-core-35\`（`C:\Users\admin\AppData\Local\Temp\nova-core-35\`） |
| 宿主机硬件与实际后端 | 宿主机配备 `NVIDIA GeForce RTX 3060 Ti`（驱动 `32.0.15.6094`），但本轮**全部运行于无头 `nova::rhi::NullDevice`（CPU 软件控制面），未调用任何真实 GPU 驱动** |

### 各轮运行记录

| 运行号 | 目标与配置 | 实际命令 | 退出码 | 核心实测结果与原始材料（含 SHA-256） |
| --- | --- | --- | :---: | --- |
| `RUN-CORE35-CATALOG-TX` | `nova_catalog_texture_transaction_tests`（MSVC x64 Release，`-DNOVA_RUNTIME_2D_ENABLE_UI=OFF -DNOVA_RUNTIME_2D_ENABLE_AI_PROBE=OFF`） | `cmake -S engine/runtime_2d -B "%TEMP%\nova-core-35\build_msvc" -G Ninja -DCMAKE_BUILD_TYPE=Release -DNOVA_BUILD_RUNTIME_2D_TESTS=ON -DNOVA_RUNTIME_2D_ENABLE_UI=OFF -DNOVA_RUNTIME_2D_ENABLE_AI_PROBE=OFF; cmake --build ... --target nova_catalog_texture_transaction_tests; bin\nova_catalog_texture_transaction_tests.exe` | `0` | **PASS**：`STARTUP catalog pre-reset sprite, callback failure, cancellation, retry and restart passed`；`PROJECT_RETIRE held=72 failed_uploads=24 shutdown_early=1 pending=0 reclaimed=122 views=122`；`PASS catalog upload rollback, retry, profile, live references, device rebind, 3 x 64 replacements, explicit overrides, empty catalogs and zero leaks`。日志：`%TEMP%\nova-core-35\catalog_tx.log`（`672 B`，SHA-256 `5aec7d959511253dca9e5556cddcbefed7a6495cf3054cfa69e9c0f1d869a333`）。 |
| `RUN-CORE35-OFFSCREEN-RETIRE` | `nova_offscreen_retire_tests`（MSVC x64 Release，同构建树） | `cmake --build "%TEMP%\nova-core-35\build_msvc" --target nova_offscreen_retire_tests; bin\nova_offscreen_retire_tests.exe` | `0` | **PASS**：`PASS offscreen 64 groups, 256 full, 3 eviction refusals, 3 retry refusals, recovery, shutdown, zero leaks`。日志：`%TEMP%\nova-core-35\offscreen_retire.log`（`216 B`，SHA-256 `80adb2f1dbe9c7322d4b46b102f5fdaaebf9d7dfad03f539fd0a523d5253cdce`）。 |
| `RUN-CORE35-PROBE` | 仓外零 STL C++20 探针 `probe_core35.cpp`（MSVC x64 Release，`/W4 /WX /GR- /EHs-c-` + `dumpbin /symbols` STL 检查） | `cl /nologo /O2 /std:c++20 /MD /W4 /WX /GR- /EHs-c- ... /c "%TEMP%\nova-core-35\probe_core35.cpp"; link ...; dumpbin /symbols probe_core35.obj; probe_core35.exe` | `0` | **取证完成（261 checks, 0 leaks, 0 STL；实证核心通过 + 复现 `DEF-35-01/02/03`）**：`S1` 16/16 越界拒载 + 3 次恢复通过；`S2` `deferred_before_fence=3` 仅在围栏完成后释放（总销毁 14，含收尾 11 项，退出 `live=0`）；`S3` `ver1=1 ver2=2 ver3=3 frameInFlightAfterFail=1 uploadForcedWaitIdle=1 waitIdleCounterDelta=0`；`S4a` `ver0=1 verA_after_fail_retry=3 retryVersionDelta=2`；`S4b/c1` 围栏与已绘制读租约通过；`S4c2` `pendingRetired=1 texCAliveOnGpuWhileReaderLeaseHeld=0`；`S5` `epoch_after_fail=1 epoch_after_retry=2`；`PROBE_CORE35_SUMMARY checks=261 failures=0 heapActiveCount=0 heapActiveBytes=0`；`STL_CONTAINER_HITS=0`。源码 SHA-256 `fd033db116f09f0293ccfe937e209f5e92d48ea4793f4a80ade04681debb6218`；日志：`%TEMP%\nova-core-35\probe_core35.log`（`1,824 B`，SHA-256 `ebe8e5448620aefacbd366a45fbd98f10c24387cca28c7e525e8dc419b0bc294`）。 |
| `RUN-CORE35-DOCS` | 仓内公共门禁（文档校验与 `scripts` 单测） | `python -B scripts/check_docs.py` 与 `python -B -m unittest discover -s scripts -p "test_*.py"` | `0` / `0` | **PASS**：`check_docs.py` 退出 `0`（`OK 211 documents, 7 PRDs, 32 ADRs, 7 specs, 45 requirements, 45 scenarios, 45 tasks, 12 experiments, 461 execution units`，0 断链、0 STL 违规）；`scripts` 单测 `122/122 OK`（`91.587s`）。 |

---

## 分项判定与独立复核

按 [十五项验收检查](../../docs/engineering/DEFINITION_OF_DONE.md#15-项验收检查) 逐项判定（Baseline `b5680c0`，NullDevice 软件路径与真实 GPU 后端严格分列）：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | :---: | --- |
| **01 功能** | 局部上传、提交失败回滚、旧帧在读替换、单次版本切换与真实完成后释放（`CORE-35`） | `RUN-CORE35-CATALOG-TX`、`RUN-CORE35-OFFSCREEN-RETIRE`、`RUN-CORE35-PROBE`（S1–S5） | **失败（复现 P1 缺陷）/ 源码阻塞** | RHI 子区域上传/退役与 Runtime2D 项目纹理/Catalog 事务在 Null 下通过；但 `Renderer2D` 外部精灵路径复现 `DEF-35-01`（重试版本跳增 `1->3`）与 `DEF-35-02`（持读租约提前销毁未绘制 GPU 纹理），项目纹理上传存在 `DEF-35-03`（隐式 `WaitIdle()`）。释放 Legacy 预约修复后复测。 |
| **02 边界** | X/Y/`u32` 溢出、Mip 缩减、ArrayLayer、`depth!=1`、零尺寸、行距/行高、源缓冲尾界、BC3 对齐及 64 项满表/256 满延迟队列 | `RUN-CORE35-PROBE`（S1 16/16 越界拒载）+ `RUN-CORE35-CATALOG-TX`（`3×64` + `65` 拒载）+ `RUN-CORE35-OFFSCREEN-RETIRE`（`256` 满延迟队列） | **通过（Null 控制面）** | `2048×2048` `+8 B` 封装与 `4 MiB` 上传环边界缺口归 [CORE-03](./CORE-03.md) 联修；真机 GPU 纹理上限与行对齐（D3D12 256B `D3D12_TEXTURE_DATA_PITCH_ALIGNMENT` / WebGL2 `UNPACK_ROW_LENGTH`）待真实后端补测。 |
| **03 错误** | 越界上传与提交失败返回精确错误码，零静默截断，不污染旧像素、已写区域和待退役字节 | `RUN-CORE35-PROBE`（S1/S2/S3/S4a/S5）+ `RUN-CORE35-CATALOG-TX`（24 次失败上传） | **部分通过 / 复现 `DEF-35-01`** | RHI 越界与提交失败、项目纹理热换与 Catalog 提交失败均精准报错且零旧状态污染；`StageExternalSpriteUploadRGBA8` 提交失败后已污染 `lastCpuAssetVersion` 与 `AssetManager` 发布状态（`DEF-35-01`）。 |
| **04 恢复** | 提交失败后原纹理与像素可读、待退役字节不变，同条件重试仅切换一次版本并成功 | `RUN-CORE35-PROBE`（S1d/S2/S3a/S3b/S4a/S5）+ `RUN-CORE35-CATALOG-TX` | **失败（复现 `DEF-35-01`）** | RHI、项目纹理 `Begin/Commit`、`RegisterProjectTextureRGBA8` 与 Catalog 重试均精确单次切版；但 `StageExternalSpriteUploadRGBA8` 提交失败后重试版本跳增 2（`DEF-35-01`），且 `RegisterProjectTextureRGBA8` 失败残留暂存（[CORE-03](./CORE-03.md) `DEF-04`）。 |
| **05 生命周期** | 在途帧读旧纹理期间替换不得提前释放，仅在真实围栏完成及读租约/外部视图归还后释放；重启/关停零残留 | `RUN-CORE35-PROBE`（S2/S3b/S4b/S4c1/S4c2）+ `RUN-CORE35-CATALOG-TX`（72 外部视图 + 提前关停）+ `RUN-CORE35-OFFSCREEN-RETIRE` | **失败（复现 `DEF-35-02`/`DEF-35-03`）** | RHI 围栏门控（S2）、已绘制精灵在途帧（S4b）与外部视图驻留（S3b/Catalog）均通过且退出零资源；但 `S4c-2` 实证未绘制精灵在持读租约时被提前销毁（`DEF-35-02`），`S3b` 项目纹理替换靠同步 `WaitIdle()` 抽干旧帧而非异步围栏退役（`DEF-35-03`）。 |
| **06 内存** | 退役字节按最后旧租约精确归零、堆 0 泄漏、零 STL 符号 | `RUN-CORE35-PROBE`（`retiredLeaseBytes: 0 -> 1032 -> 0`, `heapActiveCount=0`, `heapActiveBytes=0`, `STL_CONTAINER_HITS=0`）+ 两套仓内测试 0 泄漏 | **通过（本轮探针与退出零泄漏）/ 联动 CORE-03** | 本轮 3 项可执行程序退出全部 0 泄漏、`probe_core35.obj` 0 STL 容器；`RegisterProjectTextureRGBA8` 失败后 `nrg1PackScratch` 暂存残留见 [CORE-03](./CORE-03.md) `DEF-04`；未跑原机 ASan/UBSan。 |
| **07 并发** | 线程归属与跨线程纹理上传/提交竞争 | 单线程 `NullDevice` + `workerThreadCount=0` | **未测** | 本轮未运行多线程并发纹理上传与帧提交压测（跨线程资产取消归 `CORE-29`）。 |
| **08 性能** | 换图上传耗时、帧槽无隐式 `WaitIdle` 停顿预算 | `RUN-CORE35-PROBE`（S3b `uploadForcedWaitIdle=1`） | **未测（实测发现隐式停顿）** | 未采集真机 GPU 纹理上传延迟；但 `S3b` 已实证 `UploadTextureRGBA8` 触发未计数的同步 `WaitIdle()`（`DEF-35-03`）。 |
| **09 跨端** | Windows D3D12 / WebGL2（桌面+移动）/ Android GLES3 & Vulkan / iOS Metal 真实后端对照 | 仅 Windows x64 MSVC Release + `NullDevice` | **未测 / 阻塞（真实 GPU 全未测，iOS 阻塞）** | 见第二节对照表；严禁以 `NullDevice` 结论外推至任一真实图形后端。 |
| **10 正式集成** | 正式入口与公开头消费者调用纹理热换与替换 | `RUN-CORE35-CATALOG-TX`、`RUN-CORE35-PROBE`（仍需手抄 Wave 10 自由函数前向声明） | **阻塞（联动 CORE-04）** | `AutoMountPresentationPackage` 与 `RegisterProjectTextureRGBA8` 属 `Runtime2DApp` 公开方法，但 `Begin/CommitRuntime2DProjectTextureReload` 与 `AcquireRuntime2DProjectTextureLease` 仍缺公开头（[CORE-04](./CORE-04.md) `GAP-01/02`）。 |
| **11 真实制品** | 正式导出包端到端换图与像素回读 | 本轮仅跑仓外无头模块测试与探针 | **未测** | 需在修复缺陷与合入后以完整 Web / 原生导出包在真实 GPU 宿主上验证。 |
| **12 可观测性** | 运行号、原始日志、SHA-256、`waitIdleCalls` / `retiredLeaseBytes` / `pendingRetiredTextures` 指标一致性 | `%TEMP%\nova-core-35\` 全部源码与日志带 SHA-256 留存；实测 `DEF-35-02`/`DEF-35-03` 指标失真 | **部分通过（取证完备）/ 指标缺陷** | 证据可追溯；同时暴露 `UploadTextureRGBA8` 未递增 `m_waitIdleCalls`（`DEF-35-03`）及 `pendingRetiredTextures==1` 与已销毁 GPU 句柄不一致（`DEF-35-02`）。 |
| **13 自动化回归** | `nova_catalog_texture_transaction_tests`、`nova_offscreen_retire_tests`、`probe_core35.cpp`、`check_docs.py`、`scripts` 单测 | `RUN-CORE35-CATALOG-TX`（exit 0）、`RUN-CORE35-OFFSCREEN-RETIRE`（exit 0）、`RUN-CORE35-PROBE`（exit 0, 261 checks）、`RUN-CORE35-DOCS` | **通过（既有套件）/ 缺仓内新回归** | 新用例暂存于仓外 `%TEMP%\nova-core-35\probe_core35.cpp`，待释放 Legacy `Review` 预约修复 `DEF-35-01/02/03` 后并入仓内回归套件。 |
| **14 兼容** | 公共 API/ABI、与 `CORE-03`/`CORE-04`/`CORE-31` 契约对齐 | 只读取证未改公共 API/ABI；已给第三节解阻修复方案 | **阻塞** | 需待 Legacy `Review` 预约释放后按 `CORE-03 -> CORE-04 -> CORE-35` 顺序同步修复并重建消费者。 |
| **15 独立复核** | 独立复核人核实写集、证据、复跑既有套件与 `probe_core35.cpp` | 待 `@rev-r3-render` 复核 | **未测（待复核）** | 交 `@rev-r3-render` 复核本报告、重跑 `nova_catalog_texture_transaction_tests`、`nova_offscreen_retire_tests` 与 `%TEMP%\nova-core-35\probe_core35.cpp`（核验 261 checks、0 leaks、0 STL 及 3 项 P1 缺陷复现数据与 Legacy 阻塞依据）。 |

### 独立复核记录

- **复核人**：待 `@rev-r3-render` 填写
- **日期**：待填写
- **复现命令 / 运行号**：待填写
- **分项意见、分歧与未覆盖范围**：待填写
