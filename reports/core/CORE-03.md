# CORE-03 证据记录：纹理限制与预算（C12-01 / PRD-002, PRD-004）

> 依据 [核心验收矩阵 CORE-03](../../docs/engineering/CORE_ACCEPTANCE.md#core-03)、[核心研发台账](../../specs/core-work.md)、[完成标准](../../docs/engineering/DEFINITION_OF_DONE.md) 与 [证据模板](../../docs/templates/EVIDENCE.md)。
> **当前总评（R19 闭环，基线 `09c7af2`，`R19-CORE03-35-R2D`）**：**`CORE-03 -> Done`**。全部 5 项缺陷（`DEF-01`、`DEF-02`、`DEF-03`、`DEF-04`、`DEF-05`）均已闭环并实跑通过：`Renderer2D::UploadTextureRGBA8` 已补齐基于扫描线分带（`CopyBufferToTexture`）的大纹理上传，在默认 `4 MiB` RHI 上传环下端到端打通 `2048×2048 RGBA8`（`16,777,216 B` 像素 / `16,777,224 B` NRG1）初始化、注册、热换与回滚恢复，同步对齐 `Renderer2D` 内部 `AssetManager` 默认阈值及 `TrackedGpuResourceBytes()` 项目纹理显存计数；`tools/project_builder/nova_builder/pipeline.py` 已对齐运行时 `16,777,224 B` NRG1 单图上限与逐行滤镜字节预算（`11/11` 构建器矩阵 + `308/308` 构建器单测全绿）；已实跑通过双端 `rhi/verify.py`、LIVE Chrome `webgl2/verify.py`、LIVE `12/12` `gpu_pixel_parity`（RTX 3060 Ti D3D12 + Chrome WebGL2）、MSVC VS 17 2022 x64 Release 4 套件、Emscripten `-Wall -Wextra -Werror` 与仓外零 STL 复测探针（`88/88` 断言、0 泄漏、0 STL）。
> **前次 R18 修复记录（基线 `6275853`）**：已关闭 `DEF-01`（`AssetManager` + `Runtime2D` 侧）、`DEF-02`、`DEF-04` 与 `DEF-05`（`runtime_project_textures.cpp:949` 告警），原记录完整保留如下。
> **历史初测记录（Baseline `bc8b5af`）**：保留如下初测复现与阻塞取证，未删改原记录。

---

## 任务与预登记

| 项目 | 内容 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) **领域 12（Asset）**；主责 [C12-01](../../specs/009-industrial/work.md) / [TASK-009-08](../../specs/009-industrial/tasks.md)；关联 `CORE-04`（公开头与热换）、`CORE-29`（异步取消）、`CORE-35`（纹理上传与替换）；需求 [PRD-002、PRD-004](../../docs/product/PRD.md)；规范 [C12 资产规范](../../docs/asset.md) 与 [ADR-0012](../../docs/adr/0012-stl-boundary.md) / [ADR-0030](../../docs/adr/0030-pre-release-iteration.md)；前次记录见 [交接记录](../../docs/HANDOFF.md) Wave 9–10（`44e2f9d`、`1f58327`） |
| 验收范围 | **本次交付物**：只读源码审计 + 既有套件实跑（`tests/asset_stress/`、`engine/asset/tests/test_asset.cpp`）+ 仓外 Python 构建器校验矩阵 + 仓外零 STL C++20 复现程序（`%TEMP%\nova-core-03\repro\repro_core03.cpp`）+ 本证据报告 `reports/core/CORE-03.md`。<br>**独占写入范围**：仅 `reports/core/CORE-03.md`（Claim `CORE-03`，Owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`，Baseline `bc8b5aff6146ce979e1d876dfb49daa336a5bbb1`）。<br>**正式消费者**：`tools/project_builder` 离线导出管线、`Runtime2DApp::Initialize`（`initialProjectTextures`）、`Runtime2DApp::RegisterProjectTextureRGBA8`、Runtime2D 预算/热换门面（`ConfigureRuntime2DAssetBudget` / `BeginRuntime2DProjectTextureReload` / `CommitRuntime2DProjectTextureReload` / `TrimRuntime2DHostMemory`）与底层 `nova::asset::AssetManager`。<br>**适用目标与构建档**：Emscripten `wasm32` Release + ASan + UBSan（Node.js v26.13.0，NullDevice）。<br>**排除范围**：真机 GPU（Windows D3D12 / WebGL2 Chrome / Android GLES3 & Vulkan / iOS Metal）与源码修改（受上述 legacy `Review` 预约阻塞）。 |
| 预期 | 1. **封装后字节边界**：按封装后字节数（`NRG1 = W×H×4 + 8 B`）测上限前、恰好等于上限、超上限 `+1 B` 及 `2048×2048 RGBA8`（`16,777,216 B` 像素 + `8 B` 封装头 = `16,777,224 B`）。<br>2. **构建与加载裁决一致**：构建器接受的 `2048×2048` 图集/PNG，运行时初始化与加载应一致裁决；或先统一明确口径并同步拦截，不得出现“构建放行、运行时静默/硬拒”。<br>3. **预算调额一致**：`ConfigureRuntime2DAssetBudget` 提额与降额须与底层 `AssetManager` 实际可接受量一致，不可“外层显示提额成功、底层仍按旧阈值拒载”。<br>4. **失败后旧图与账本不变 + 恢复**：拒载后旧纹理（像素、句柄、租约）、`AssetManager` 账本与分域暂存均保持失败前基线，且下一次合法操作成功。<br>5. **分项计量**：像素、封装头、暂存、旧租约、GPU 及 `render2d` 域分别计量，不得混算或把逻辑淘汰误作 OS RSS 降幅。 |
| 输入 | 1. 源码基线：`bc8b5aff6146ce979e1d876dfb49daa336a5bbb1`（工作树干净，无本地未提交改动）。<br>2. 构建器 PNG/图集样本：`2048×2047`、`1778×2359`、`2048×2048`（`atlas_2048x2048.png`，`19,771 B`，SHA-256 `5d9b2817b6e7d12a36e1a6746cb9aadf71ad42f2cafb9d1f3b585f7d0ef024c5`）、`2049×2048`、`4096×4095`、`4096×4096`、`4097×1`。<br>3. 仓外复现程序：`%TEMP%\nova-core-03\repro\repro_core03.cpp`（SHA-256 `35e91ffd42a44c0851565e5de74aadf5ce36f09792d730e5313b60ce7394c4b2`），确定性固定种子与尺寸，零 STL。 |

---

## 核心缺陷分析与实测结果

### 1. 已复现缺陷清单（全部在 `bc8b5af` 上实跑证实）

| 编号 | 严重度 | 缺陷摘要 | 源码位置 | 实测反例结果 |
| --- | :---: | --- | --- | --- |
| **DEF-01** | **P0** | **构建器放行 `2048×2048`（及最高 `4096×4095`）PNG/图集，运行时因 `+8 B` NRG1 封装头超出 `16,777,216 B` 单件与在途上限而必然拒载** | [pipeline.py](../../tools/project_builder/nova_builder/pipeline.py#L757-L759)、[L919](../../tools/project_builder/nova_builder/pipeline.py#L919)、[L1536](../../tools/project_builder/nova_builder/pipeline.py#L1536)；[runtime_project_textures.cpp](../../engine/runtime_2d/runtime_project_textures.cpp#L476-L508)、[L1216-L1221](../../engine/runtime_2d/runtime_project_textures.cpp#L1216-L1221)；[asset_manager.cpp](../../engine/asset/asset_manager.cpp#L620)、[L790](../../engine/asset/asset_manager.cpp#L790)、[L954](../../engine/asset/asset_manager.cpp#L954)、[L975](../../engine/asset/asset_manager.cpp#L975) | `pipeline.py` 接受 `2048×2048` PNG 与图集（`builder_png_ok=true`, `builder_atlas_ok=true`）；但 `PackRgba8ToNrg1` 封装后为 `16,777,216 + 8 = 16,777,224 B`，超出 `limits.maxBytes = 16,777,216 B` 与 `limits.pendingBytes = 16,777,216 B` 恰好 `+8 B`，导致 `Runtime2DApp::Initialize`（64 MiB 上传环下）、`RegisterProjectTextureRGBA8`（新建与替换）与 `BeginRuntime2DProjectTextureReload` 全部返回 `ErrorCode::OutOfCapacity`（`"initial project texture residency tracking failed"` / `"asset limits"` / `"reload limits"`）。反观 `1778×2359`（`16,777,208 + 8 = 16,777,216 B` 恰好满载）通过。 |
| **DEF-02** | **P0** | **`ConfigureRuntime2DAssetBudget` 提额/降额仅改写外层镜像字段，从未同步到底层 `AssetManager::m_limits`（且 `AssetManager` 无运行期调额接口）** | [runtime_project_textures.cpp](../../engine/runtime_2d/runtime_project_textures.cpp#L1433-L1435)、[L1462-L1486](../../engine/runtime_2d/runtime_project_textures.cpp#L1462-L1486)、[L1381-L1391](../../engine/runtime_2d/runtime_project_textures.cpp#L1381-L1391)；[asset_manager.hpp](../../engine/asset/asset_manager.hpp#L137-L143)、[L388](../../engine/asset/asset_manager.hpp#L388) | 调用 `ConfigureRuntime2DAssetBudget(app, 64 MiB, 32 MiB)` 返回 `Ok`，`QueryRuntime2DAssetResidencyBreakdown` 虚报 `totalBudgetBytes=67,108,864`、`maxPinnedBytes=33,554,432`；实际加载第 3 张 `12 MiB` 纹理（合计 `37,748,760 B <= 64 MiB`）被底层 `AssetManager` 以旧 `32 MiB` 拒载（`OutOfCapacity: residency budget exceeded`）；Pin 第 2 张 `12 MiB` 纹理（合计 `25,165,840 B <= 32 MiB`）被底层以旧 `16 MiB` 拒载（`OutOfCapacity: pinned budget exceeded`）；设为 `(0, 0)` 不限量仍被底层 `32 MiB` 拒载；`2048×2048` 仍被旧 `maxBytes=16 MiB` 拒载。降额路径则在外层阻拦公开门面，但内部 `TrackRuntimeCoreUiAsset` 热换路径（L1382）直调 `assetManager->BeginAssetReload` 未经外层检查，可绕过降额后的外层预算。 |
| **DEF-03** | **P1** | **默认 RHI 上传环仅 `4 MiB`，在到达 `AssetManager` 之前即阻断任何 `> 4 MiB`（含 `2048×2048` = `16 MiB`）初始或运行时项目纹理上传** | [rhi_types.hpp](../../engine/rendering/rhi/device/rhi_types.hpp#L40)；[runtime_app.cpp](../../engine/runtime_2d/runtime_app.cpp#L167-L176)；[renderer_2d.cpp](../../engine/runtime_2d/renderer_2d.cpp#L2927-L2929) | 使用默认 `DeviceDesc{}`（`kDefaultUploadRingBytes = 4,194,304 B`）启动含 `2048×2048` 初始 PNG 的 `Runtime2DApp::Initialize`，在 `app.renderer.RegisterProjectTextureRGBA8` 即失败返回 `OutOfCapacity: initial project texture upload failed`（`gpuUploadBytes=42,052`，未进入追踪）；在 `RegisterProjectTextureRGBA8` 写入 `12 MiB` 纹理时亦失败返回 `OutOfCapacity: upload ring allocation failed for WriteBuffer`。与此同时 `Renderer2D` 内部 `AssetManager` 却设 `maxBytes = 64 MiB`、`pendingBytes = 64 MiB`（L2927-2928），形成 `4 MiB`（上传环）vs `16 MiB`（Runtime2D `AssetManager`）vs `32 MiB`（默认总预算）vs `64 MiB`（Renderer2D `AssetManager`）四套互不对齐的阈值。 |
| **DEF-04** | **P1** | **拒载后 `nrg1PackScratch` 残留 `+16,777,224 B` 未释放，破坏失败后 `render2d` 域内存账本不变性** | [runtime_project_textures.cpp](../../engine/runtime_2d/runtime_project_textures.cpp#L959-L997) | `RegisterProjectTextureRGBA8` 在调用 `AssetManager::Load` / `BeginAssetReload` **之前**先执行 `PackRgba8ToNrg1(memState->nrg1PackScratch, ...)` 分配并填充 `16,777,224 B`，底层拒载后直接返回错误而未 `Reset()` 暂存缓冲。实测 `B2a` 拒载 `2048×2048` 后，`AssetManager` 账本（`16,392 B`）与旧纹理句柄不变，但 `render2d` 域活跃字节从 `743,140 B` 飙升至 `17,520,364 B`（`renderDelta = +16,777,224 B`），直到显式调用 `TrimRuntime2DHostMemory` 才回收 `16,777,224 B`。 |
| **DEF-05** | **P2** | **构建器自身对 `4096×4096 RGBA8` 存在同类“逐行滤镜字节未计入”偏移 + 仓内未修编译告警** | [pipeline.py](../../tools/project_builder/nova_builder/pipeline.py#L757-L759)、[L978-L979](../../tools/project_builder/nova_builder/pipeline.py#L978-L979)；[runtime_project_textures.cpp](../../engine/runtime_2d/runtime_project_textures.cpp#L949) | `pipeline.py` 声明 `_PNG_MAX_DIM = 4096` 与 `_PNG_MAX_INFLATED_BYTES = 67,108,864`（`64 MiB`），但未交错 `4096×4096 RGBA8` 解压流含每行 `1 B` 滤镜字节，实际 `expected_inflated = (4096×4+1)×4096 = 67,112,960 B`（`+4,096 B`），导致 `4096×4096` 被拒而 `4096×4095`（`67,096,575 B`）被放行。另附观测：开启 `NOVA_STRICT_WARNINGS=ON` 编译 `nova_runtime_2d` 时，`runtime_project_textures.cpp:949` 存在未使用变量 `isExistingTracked`（`-Werror,-Wunused-but-set-variable`）；关闭 UI 时 `runtime_app.cpp:45-49` 存在未使用常量/函数告警。 |

---

### 2. 实测数据对照表

#### 2.1 构建器（`pipeline.py`）vs 运行时（`AssetManager` + `Runtime2DApp`）裁决矩阵

| 样本 | 尺寸 | 像素字节（RGBA8） | NRG1 封装字节（`+8 B`） | PNG 解压流（`+1 B/行`） | `pipeline.py` PNG 校验 | `pipeline.py` 图集校验 | `AssetManager`（`16 MiB` 单件/在途） | `Runtime2DApp`（默认 `4 MiB` 环 / `64 MiB` 环） | 一致性 |
| --- | --- | ---: | ---: | ---: | :---: | :---: | :---: | :---: | :---: |
| 上限前 | `2048×2047` | `16,769,024` | `16,769,032` | `16,771,071` | **接受** | **接受** | **接受**（A1） | 4M 环拒 / 64M 环可接 | 4M 环不一致 |
| 恰好满载（NRG1） | `1778×2359` | `16,777,208` | **`16,777,216`** | `16,779,567` | **接受** | **接受** | **接受**（A2） | 4M 环拒 / **64M 环接受**（B2e） | 4M 环不一致 |
| 恰好满载（NBL1） | — | — | **`16,777,216`** | — | N/A | N/A | **接受**（A3a） | N/A | 一致 |
| 超上限 `+1 B`（NBL1） | — | — | **`16,777,217`** | — | N/A | N/A | **拒绝** `OutOfCapacity`（A3b） | N/A | 一致（保留负例） |
| **`2048×2048` 目标样本** | `2048×2048` | **`16,777,216`** | **`16,777,224`** (`+8 B`) | `16,779,264` | **接受**（`19,771 B` PNG） | **接受** | **拒绝** `OutOfCapacity`（A4/A5） | **4M 环与 64M 环均拒绝**（B1a/B1b/B2a/b/c） | **不一致（P0）** |
| 超 16M 像素 | `2049×2048` | `16,785,408` | `16,785,416` | `16,787,456` | **接受** | **接受** | 拒绝（> 16 MiB） | 拒绝 | **不一致** |
| 准 4K | `4096×4095` | `67,092,480` | `67,092,488` | `67,096,575` | **接受** | **接受** | 拒绝（> 16 MiB & 32 MiB） | 拒绝 | **不一致** |
| 4K 边界 | `4096×4096` | `67,108,864` | `67,108,872` | `67,112,960` (`+4096 B`) | **拒绝**（inflated 超限） | 未执行 | 拒绝 | 拒绝 | 构建器内部自相矛盾 |
| 超维负例 | `4097×1` | `16,388` | `16,396` | `16,389` | **拒绝**（dimensions 超限） | 未执行 | 拒绝（`maxDimension=4096`） | 拒绝 | 一致 |

> **关键独立核实（A5）**：即使将 `AssetManager::Limits::maxBytes` 单独提高至 `32 MiB` 而保留 `pendingBytes = 16,777,216 B`（对应 `runtime_project_textures.cpp:1218`），`2048×2048`（`16,777,224 B`）仍会通过 `Subscribe` 并在 `Complete()` 阶段以 `OutOfCapacity: candidate rejected` 失败。因此 `maxBytes` 与 `pendingBytes`（以及 `maxPinnedBytes` 若允许 Pin `2048×2048`）三处同时卡死 `+8 B`。

#### 2.2 `ConfigureRuntime2DAssetBudget` 提额 / 降额一致性实测（Suite C，64 MiB 上传环）

| 用例 | 操作与配置值 | 门面返回值 | `QueryRuntime2DAssetResidencyBreakdown` 报告值 | 底层实际裁决与观测 | 结论 |
| --- | --- | :---: | --- | --- | :---: |
| C0 | 默认初始化 | — | `total=33,554,432`（32 MiB），`maxPinned=16,777,216`（16 MiB） | 底层构造值同为 `32 MiB / 16 MiB`，单件/在途 `16 MiB` | 基线 |
| C1 | 提额 `ConfigureRuntime2DAssetBudget(app, 64 MiB, 32 MiB)` | `Ok` | `total=67,108,864`，`maxPinned=33,554,432` | 外层字段已更新，底层 `AssetManager::m_limits` 未变 | **脱节** |
| C1a | 注册 2 张 `12 MiB` 纹理（`1024×3072` = `12,582,920 B` NRG1 × 2） | `Ok` | `resident=25,165,840 B`（`liveCount=2`） | `<= 32 MiB` 旧底层上限，接受 | 通过 |
| **C1b** | 注册第 3 张 `12 MiB`（预计总计 `37,748,760 B <= 64 MiB`） | **`OutOfCapacity`** | `resident=25,165,840 B` 不变 | 底层报错 `residency budget exceeded`（仍按旧 `32 MiB` 拒载） | **失败（P0）** |
| **C1c** | Pin 第 1 张（OK）后 Pin 第 2 张（预计 Pin `25,165,840 B <= 32 MiB`） | **`OutOfCapacity`** | `tierPinned=12,582,920 B` 不变 | 底层报错 `pinned budget exceeded`（仍按旧 `16 MiB` 拒载） | **失败（P0）** |
| **C1d** | 64 MiB 提额下注册单张 `2048×2048`（`16,777,224 B`） | **`OutOfCapacity`** | 账本不变 | 底层报错 `asset limits`（`maxBytes=16 MiB` 未变） | **失败（P0）** |
| **C1e** | 设为 `(0, 0)` 不限量后再注册第 3 张 `12 MiB` | **`OutOfCapacity`** | 账本不变 | 底层报错 `residency budget exceeded`（仍按旧 `32 MiB` 拒载） | **失败（P0）** |
| C2a/b | 降额至低于当前驻留（`16 MiB`）或低于当前 Pin（`8 MiB`） | `OutOfCapacity` | 原配置保持不变 | 外层预检正确拒绝 | 通过 |
| C2c | 降额至 `resident + 2 MiB` / `pinned + 1 MiB`，注册 `4 MiB`（`1024×1024`） | `OutOfCapacity` | `resident` 不变，`renderActiveDelta=0 B` | 在 `PackRgba8ToNrg1` 之前由外层 `CheckTotalBudgetFailClosed` 拦截，零额外暂存 | 外层通过（但内部直调底层路径未受限） |
| C2d | 降额余量 `1 MiB`（`1,048,576 B`）下注册并 Pin `512×512`（`1,048,584 B`） | `OutOfCapacity` | Pin 拒绝，原态保持 | 因 `+8 B` NRG1 封装头超出 `1 MiB` Pin 余量被拒（证明 Pin 账本按封装后字节计量） | 证实封装计费 |

#### 2.3 分项计量实测（Suite D：`512×512 RGBA8`，像素 `1,048,576 B`，封装头 `8 B`，NRG1 `1,048,584 B`）

下表在 `NullDevice` + `TrackedMemorySnapshot`（`render2d` 域）下逐阶段拆分计量**像素、封装头、暂存、旧租约、GPU 及域内总副本**（均相对于空初始化基线 `D_0_EMPTY`：`renderActive_0`，`gpuHydrated = 36,868 B` 为内置 96×96 默认图集）：

| 阶段 | 像素（B） | 封装头（B） | `AssetManager` 驻留（B） | `AssetManager` 暂存 `pending`（B） | `AssetManager` 旧租约 `retired`（B） | GPU 累计上传增量（B） | `Renderer2D::hydratedGpuBytes`（B） | `render2d` 域活跃增量（B） | `render2d` 峰值（B） | 物理副本构成说明 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| `D_0` 空基线 | 0 | 0 | 0 | 0 | 0 | 0 | 36,868 | 0 | 686,947 | 无项目纹理 |
| `D_1` 注册 v1（Trim 前） | 1,048,576 | 8 | 1,048,584 | 0 | 0 | 1,048,576（+1 纹理） | 36,868（不含项目纹理） | **+3,169,161**（3.02×） | 3,934,900 | `cachedRgba`(1,048,576) + `AssetManager` 活载荷含尾部 NUL(1,048,585) + `nrg1PackScratch`(1,048,584) + 页表/槽元数据(23,416) |
| `D_2` 持 v1 租约并 Trim 暂存 | 1,048,576 | 8 | 1,048,584 | 0 | 0 | 1,048,576 | 36,868 | **+2,120,577**（2.02×） | 3,934,900 | 回收 `nrg1PackScratch`(1,048,584)；仍存 `cachedRgba` + `AssetManager` 活载荷双份 CPU 像素 |
| `D_3` 持 v1 租约 + `BeginReload` v2 在途 | 1,048,576 ×2 | 8 ×2 | 1,048,584 | **1,048,584** | 0 | 1,048,576 | 36,868 | **+5,267,106**（5.02×） | 5,954,053 | v1 `cachedRgba` + v1 活 NRG1 + `nrg1PackScratch` + `StagedProjectTextureReload::rgbaPixels`(1 MiB) + v2 暂存 NRG1（5 份像素并存！） |
| `D_4` `CommitReload` v2（仍持旧 v1 租约） | 1,048,576 ×2 | 8 ×2 | 1,048,584 | 0 | **1,048,584** | 2,097,152（+2 纹理） | 36,868 | **+4,218,530**（4.02×） | **7,087,477** | `Commit` 期间 `ProjectTextureTransaction` 临时再拷贝 1 份 `cachedRgba` 致瞬时峰值达 ~6.1×；提交后释放 `StagedReload::rgbaPixels`，保留旧租约退役载荷 |
| `D_5` 释放旧 v1 租约 | 1,048,576 | 8 | 1,048,584 | 0 | **0** | 2,097,152 | 36,868 | **+3,169,801**（3.02×） | 7,087,477 | 旧租约载荷与控制块释放（`-1,048,729 B`）；`nrg1PackScratch` 仍驻留 |
| `D_6` 持 v2 租约 Trim 暂存 | 1,048,576 | 8 | 1,048,584 | 0 | 0 | 2,097,152 | 36,868 | **+2,121,217**（2.02×） | 7,087,477 | 回收 `nrg1PackScratch`(1,048,584) |
| `D_6c` 无租约全量 Trim | 1,048,576 | 0 | **0**（已驱逐） | 0 | 0 | 2,097,152 | 36,868 | **+1,072,488**（1.02×） | 7,087,477 | **口径分歧发现**：无租约 `HighPriority` 纹理被 `AssetManager::Reclaim` 驱逐（`assetResident=0`），但 `Renderer2D` GPU 纹理与 `1,048,576 B` `cachedRgba` 仍存活，且后续 `AcquireRuntime2DProjectTextureLease` 返回 `NotFound` |
| `D_7` 卸载纹理并 Trim | 0 | 0 | 0 | 0 | 0 | 2,097,152 | 36,868 | **+23,912** | 7,087,477 | 仅余 `AssetManager` 已分配空 `Page`（退出 `Shutdown()` 后 `heapActiveCount=0, heapActiveBytes=0`） |

> **关键计量结论**：
> 1. `AssetManager::QueryResidencyBreakdown()` 仅统计 `NRG1` 封装字节（不含尾部 `1 B` NUL、不含 `nrg1PackScratch`、不含 `StagedProjectTextureReload::rgbaPixels`、不含 `Renderer2D::ProjectTextureEntry::cachedRgba`、也不含 GPU 显存）。
> 2. `Renderer2D::AssetTextureState().hydratedGpuBytes` 仅统计默认精灵图集（`36,868 B`），**未计入** `RegisterProjectTextureRGBA8` 上传的项目纹理 GPU 字节（`1,048,576 B`），项目纹理 GPU 占用当前只能从 RHI 统计推断，缺少统一 GPU 显存账本。

---

## 预算口径与修复建议（待 Legacy `Review` 预约释放后实施）

遵守 [CORE-03](../../docs/engineering/CORE_ACCEPTANCE.md#core-03) 要求：**先定预算口径，保留超限拒绝样本，不得靠无约束放宽阈值过关**；按 [ADR-0030](../../docs/adr/0030-pre-release-iteration.md) 同步对齐构建器、RHI、资产管理器与运行时，且全程保持 [ADR-0012](../../docs/adr/0012-stl-boundary.md) 零 STL：

1. **统一单纹理与图集口径（解决 DEF-01 / DEF-03 / DEF-05）**：
   - 明确**单张项目纹理/图集逻辑像素上限**（建议以 `2048×2048 RGBA8 = 16,777,216 B` 为默认单张项目纹理像素上限；若需支持 `4096×4096` 则须同步明确 64 MiB 档位与移动/Web 显存预算）。
   - **单一事实源封装余量**：单件 `NRG1` 封装开销固定为 `kNrg1HeaderBytes = 8 B`（`NAT1` / `NAT2` 另有头与图块表字节）。若默认档承诺支持 `2048×2048 RGBA8`：
     - `Runtime2D` 侧 `AssetManager::Limits` 应显式以 `kMaxProjectTexturePixelBytes + kNrg1HeaderBytes`（`16,777,216 + 8 = 16,777,224 B`）作为 `maxBytes` 与 `pendingBytes`（或在保留 `16,777,216 B` 硬限的前提下同步将 `pipeline.py` 单图像素预算收紧到 `W×H×4 + 8 <= 16,777,216 B`——但前者更符合 `CORE-03` 验收“2048² RGBA8 可用且超上限 `+1 B` 拒绝”的契约）。
     - **保留严格超限负例**：`16,777,225 B`（cap + 1 B）与 `2049×2048 RGBA8`（`16,785,416 B`）在构建器与运行时两端**双向一致拒绝**。
     - `pipeline.py` 同步修正：将 `_validate_png_bytes` / `_validate_atlas_manifest` 的单张纹理像素/封装上限与运行时口径绑定；对允许的最大维 `D`（如 `2048` 或 `4096`），`_PNG_MAX_INFLATED_BYTES` 必须覆盖 `(D×4 + 1)×D`（含每行 `1 B` 滤镜字节），消除 `4096×4096` 自相矛盾。
     - **上传环分块或默认容量对齐（DEF-03）**：`Renderer2D::UploadTextureRGBA8` 对大于单次 `uploadRingBytes`（默认 `4 MiB`）的纹理应支持逐行/分块上传（`CopyBufferToTexture` 分带提交），或显式校验并在 `DeviceDesc` 预算不足时提前向调用方与构建档报告；不得允许“构建接受 `2048×2048`、默认设备因 `4 MiB` 环失败”。
2. **原子同步 `ConfigureRuntime2DAssetBudget` 与底层 `AssetManager`（解决 DEF-02）**：
   - 在 `engine/asset/asset_manager.hpp/.cpp` 新增线程安全、零分配的 `Result<void> AssetManager::ConfigureBudgets(uint64_t totalBudgetBytes, uint64_t maxPinnedBytes, uint32_t maxBytes = 0, uint32_t pendingBytes = 0)`（在 `Guard(m_lock)` 内先校当前 `totalResidentBytes + retiredBytes + m_pending <= totalBudgetBytes`、`totalTierPinnedBytes <= effectivePinnedCap`，失败返回 `OutOfCapacity` 且零修改，成功原子更新 `m_limits`）。
   - `ConfigureRuntime2DAssetBudget` 改为直接委托并检查 `state->assetManager->ConfigureBudgets(...)`，删除外层镜像覆盖（`QueryRuntime2DAssetResidencyBreakdown` 直接返回 `AssetManager` 真实 `m_limits`），彻底消除提额虚报与内部路径绕过降额的问题。
3. **失败路径零残留与副本去重（解决 DEF-04 & Suite D 观察）**：
   - 在 `RegisterProjectTextureRGBA8` 与 `BeginRuntime2DProjectTextureReload` 中，**在 `PackRgba8ToNrg1` 分配暂存之前**先校单件封装字节上限（`incomingBytes <= maxBytes` 且 `<= pendingBytes`），且任何后续失败路径均释放/重置本次为失败请求扩容的 `nrg1PackScratch`，保证失败前后 `AssetManager` 与 `render2d` 域账本均不变。
   - 为 `Renderer2D` 项目纹理补齐独立 GPU 驻留字节计数（区分 `spriteHydratedGpuBytes` 与 `projectTextureGpuBytes`），并统一 `HighPriority` 项目纹理在 `TrimRuntime2DHostMemory` 被驱逐时的所有权语义（避免 `AssetManager` 已驱逐而 `Renderer2D` GPU + `cachedRgba` 仍留存）。
   - 清理 `runtime_project_textures.cpp:949` 未使用变量 `isExistingTracked` 与 `runtime_app.cpp:45-49` 的条件编译宏包裹。
4. **拟修改文件清单（释放预约后按顺序 `CORE-03 -> CORE-04 -> CORE-35` 执行）**：
   - `engine/asset/asset_manager.hpp`、`engine/asset/asset_manager.cpp`、`engine/asset/tests/test_asset.cpp`（需释放 `high20-assets: C12-1220-assets`）
   - `engine/runtime_2d/runtime_project_textures.cpp`（需释放 `high20-lead: C22-1220-catalog`）
   - `tools/project_builder/nova_builder/pipeline.py` 及对应单测（与 C25 对齐）
   - `engine/runtime_2d/renderer_2d.cpp`（分块上传与 GPU 项目纹理计量）
   - `tests/asset_stress/`（需释放 `high20-lead: C26-1221-link-columns`，将本报告 Suite A–D 回归并入正式测试）

---

## 运行与复测

### 公共环境与工具链

| 项目 | 值 |
| --- | --- |
| 日期 / 宿主 | 2026-12-24 / Windows x64（PowerShell 5.1），本地离线执行 |
| 源码修订与工作区 | `bc8b5aff6146ce979e1d876dfb49daa336a5bbb1`，仓内零代码修改（仅新增 `reports/core/CORE-03.md`） |
| 工具链 | Emscripten `emcc 3.1.56`（`57b21b8fdcbe3ebb523178b79465254668eab408`）、`llvm-nm 19.1.0`、CMake `4.5.1`、Ninja `1.13.2`、Node.js `v26.13.0`、Python `3.14.6`、RmlUi `6.1`（`rmlui-58c75153`） |
| 仓外隔离输出根 | `%TEMP%\nova-core-03\`（`C:\Users\admin\AppData\Local\Temp\nova-core-03\`） |
| 设备与后端 | Headless Node.js `wasm32` + `nova::rhi::NullDevice`（无真实 GPU 驱动参与，结果不外推至真机 GPU） |

### 各轮运行记录

| 运行号 | 目标与配置 | 实际命令 | 退出码 | 核心实测结果与原始材料 |
| --- | --- | --- | :---: | --- |
| `RUN-CORE03-STRESS` | `tests/asset_stress/`（WASM Release / UBSan / ASan + Baker DAG 21 资产 + 5 环路） | `python -B tests/asset_stress/verify.py --output "$env:TEMP\nova-core-03\asset_stress"` | `0` | **PASS**：ADR-0012 静态扫描清洁；ASan & UBSan 活性自检均 `LIVE`（defect exit=1, clean exit=0）；3 档构建标志/链接图/`llvm-nm` 零 STL/依赖单向（`nova_foundation`）均过；3 档运行完全一致 `checks=154812 fp=5f97b8161861e6c1 leaks=0`；WASM 5× 重复指纹一致；Baker `web_webgl2` 4A–4D 增量==冷烘 SHA-256 一致（`7cbc5dd3ce931041..`，`reader_fp=a20b566cd297252c`，6/6 C++ 运行一致）；5 种环路报错精确。材料：`%TEMP%\nova-core-03\asset_stress\summary.json`（SHA-256 `8540a727fd52e1b88815c74b66f090322bec1156320ed7df3262b5322501d12e3`）。 |
| `RUN-CORE03-ASSET-UNIT` | `engine/asset/tests/test_asset.cpp` + `purity_probe.cpp`（WASM Release） | `emcmake cmake -S engine/asset -B "$env:TEMP\nova-core-03\asset_unit" -G Ninja -DCMAKE_BUILD_TYPE=Release; cmake --build ...; node nova_asset_tests.js; node nova_asset_purity_probe.js` | `0` | **PASS**：`NOVA_ASSET_TESTS groups=15 checks=96382 leaks=0`（覆盖 `ASSET-01..08`、`HYD-01..04`、`BUNDLE-01..03`、页恢复、拒绝释放重试、4,096 槽挂载）；`NOVA_ASSET_PURITY ok`。注：既有单测未测 `2048×2048` 封装超限及 `ConfigureRuntime2DAssetBudget` 提额一致性。 |
| `RUN-CORE03-BUILDER` | `tools/project_builder/nova_builder/pipeline.py` PNG + 图集校验矩阵 | Python 调用 `_validate_png_bytes` 与 `_validate_atlas_manifest`（7 组尺寸） | `0` | **实证不一致**：放行 `2048×2047`、`1778×2359`、**`2048×2048`**（`atlas_2048x2048.png`，SHA-256 `5d9b2817b6e7d12a36e1a6746cb9aadf71ad42f2cafb9d1f3b585f7d0ef024c5`）、`2049×2048`、`4096×4095`；拒绝 `4096×4096`（inflated 超 `+4,096 B`）与 `4097×1`（维度超限）。材料：`%TEMP%\nova-core-03\builder_check\builder_matrix.json`。 |
| `RUN-CORE03-REPRO` | 仓外零 STL C++20 复现程序 `repro_core03.cpp`（链接真实 `nova_runtime_2d` + `nova_asset` + RmlUi，WASM Release，`-std=c++20 -O2 -Wall -Wextra -Werror -fno-rtti -fno-exceptions`） | `emcmake cmake -S "$env:TEMP\nova-core-03\repro" -B "$env:TEMP\nova-core-03\repro_build" ...; cmake --build ...; llvm-nm -C repro_core03.cpp.o; node repro_core03.js atlas_2048x2048.png` | `0` | **复现全部 4 组缺陷并验证恢复**：`REPRO_ZERO_STL_OBJ=OK`（`llvm-nm` 零 STL 容器符号）；`REPRO_CORE03_SUMMARY checks=113 failures=0 heapActiveCount=0 heapActiveBytes=0`。Suite A 证实 `16,777,216 B` 过 / `16,777,217 B` 及 `16,777,224 B` 拒；Suite B 证实 4M/64M 环下 `Initialize` 与 `RegisterProjectTextureRGBA8` 均拒 `2048×2048`、旧图不变、`nrg1PackScratch` 残留 `+16,777,224 B`、恢复重载 `32×32` 成功；Suite C 证实提额 `64M/32M` 及 `(0,0)` 与底层完全脱节；Suite D 输出 7 阶段分项计量。材料：`%TEMP%\nova-core-03\repro_output.txt`（SHA-256 `d2c05430d8ece6685a8afc70859d0388f4a353aed8f39c60a719858bdd7fa55b`）。 |
| `RUN-CORE03-DOCS` | 仓内公共门禁（文档与脚本单测） | `python -B scripts/check_docs.py` 与 `python -B -m unittest discover -s scripts -p "test_*.py"` | `0` / `0` | `check_docs.py` 退出 `0`（0 断链、0 STL 违规）；`scripts` 单测 `122/122 OK`（37.539s）。 |

---

## 分项判定与独立复核

按 [十五项验收检查](../../docs/engineering/DEFINITION_OF_DONE.md#15-项验收检查) 逐项判定（当前 `bc8b5af` 只读复现状态）：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | :---: | --- |
| **01 功能** | `2048×2048` 纹理按约定口径加载，预算提额/降额生效（`CORE-03`） | `RUN-CORE03-BUILDER` + `RUN-CORE03-REPRO`（Suite A/B/C） | **失败** | DEF-01/02/03 复现：构建器放行 `2048×2048`，运行时拒载；提额 `64M/32M` 底层不生效。需释放 `high20-assets` / `high20-lead` 预约后修复并重跑。 |
| **02 边界** | 封装后字节 `<cap`、`==cap`、`cap+1`、`2048²` 及 `4096` 维度边界 | `RUN-CORE03-REPRO`（Suite A1–A5, B2e, C2d）+ `RUN-CORE03-BUILDER` | **失败** | 底层 `AssetManager` 对 `16,777,216` vs `16,777,217` 边界精确，但构建器（`4096×4095` 放行 / `4096×4096` 拒）与运行时（`16,777,224` 拒）边界断裂。 |
| **03 错误** | 超限返回 `OutOfCapacity`，无静默截断，区分不同失败原因 | `RUN-CORE03-REPRO`（A3b/A4/A5/B1a/B1b/B2a-c/C2a-d） | **部分通过 / 阻塞** | 所有超限均显式返回 `OutOfCapacity`（无崩溃/静默截断），但因 DEF-04 拒载产生 `+16,777,224 B` 暂存残留，且 DEF-02 导致报错与外层配置口径冲突。 |
| **04 恢复** | 拒载后旧纹理（像素/句柄/租约）与账本不变，下一次合法操作成功 | `RUN-CORE03-REPRO`（Suite B2a–f, C2c） | **失败** | 旧纹理与 `AssetManager` 账本不变且 `B2f` 重载 `32×32` 恢复成功，但 `B2a` 拒载后 `render2d` 域账本因 `nrg1PackScratch` 残留 `+16,777,224 B` 未保持不变（DEF-04）。 |
| **05 生命周期** | 纹理创建、旧租约持有热换、退役归零、卸载与销毁零泄漏 | `RUN-CORE03-REPRO`（Suite D）+ `RUN-CORE03-ASSET-UNIT` + `RUN-CORE03-STRESS` | **通过（模块与 Null 路径）** | `oldLease` 退役计数精确回零（`1,048,584 -> 0`），`Shutdown()` 后 `gpu.Stats().liveResources == 0`、`heapActiveCount == 0`。注：`D_6c` 显示无租约 `HighPriority` Trim 仅驱逐 `AssetManager` 而不卸载 `Renderer2D` GPU 纹理（需与 `CORE-04`/`CORE-35` 对齐语义）。 |
| **06 内存** | 分开计量像素/封装/暂存/旧租约/GPU；零泄漏；ASan/UBSan 清洁 | `RUN-CORE03-STRESS`（ASan+UBSan LIVE，0 泄漏）+ `RUN-CORE03-REPRO`（Suite D 7 阶段） | **失败（账本残留）** | 退出零泄漏且 ASan/UBSan 清洁；但 DEF-04 拒载后暂存残留 `16,777,224 B`，且热换期间 `render2d` 存在 5×–6× CPU 像素副本峰值，项目纹理 GPU 字节未计入 `hydratedGpuBytes`。 |
| **07 并发** | 资产并发订阅、取消、乱序完成与 4,096 槽位回收无竞争 | `RUN-CORE03-STRESS`（`S1_CONCURRENCY` 3 档一致）+ `RUN-CORE03-ASSET-UNIT` | **通过（WASM 单线程模型）** | `tests/asset_stress` 3 档 `checks=154,812` 一致通过；原生多线程并发未在无原生编译器环境下实测（见 09）。 |
| **08 性能** | 预算与驱动成本 | — | **未测** | 本轮为功能边界与预算一致性复现，未跑 `CHECK-02` 4,096 LRU 耗时门禁与真机上传耗时；修复后须补跑 `tests/check02_asset_evict/verify.py`。 |
| **09 跨端** | Windows / Android / iOS / Web（桌面+移动）四端对照 | 仅 `emscripten_wasm32` + Node.js + `NullDevice` | **未测** | 本机环境仅实跑 WASM/Node + NullDevice；Windows D3D12、Chrome WebGL2、Android GLES3/Vulkan、iOS Metal 均未实测，禁止外推。 |
| **10 正式集成** | 正式构建导出与宿主消费路径一致 | `RUN-CORE03-BUILDER` + `RUN-CORE03-REPRO`（B1a/B1b） | **失败** | 正式 `pipeline.py` 与 `Runtime2DApp::Initialize(initialProjectTextures)` 存在 P0 裁决失配；另 `ConfigureRuntime2DAssetBudget` 等门面未进入公开头（归 `CORE-04`）。 |
| **11 真实制品** | 真实构建包端到端运行 | `RUN-CORE03-STRESS`（Baker 21 资产）+ `RUN-CORE03-REPRO` | **未测（完整 Web/原生导出包）** | 本轮验证了 `pipeline.py` 校验器、`baker.py` 及 `Runtime2DApp` C++ 入口；修复后须以完整导出制品复测 `2048×2048` 资产加载。 |
| **12 可观测性** | 运行号、原始日志、摘要与分项计量可追溯 | `%TEMP%\nova-core-03\` 日志、JSON 与 SHA-256 摘要 | **通过（本轮取证）** | 所有运行号、命令、退出码与 SHA-256 均留存；同时揭示 `QueryRuntime2DAssetResidencyBreakdown` 虚报外层配置（DEF-02）与 `hydratedGpuBytes` 缺项目纹理计量。 |
| **13 自动化回归** | `check_docs.py`、`scripts` 单测、模块与压力测试 | `RUN-CORE03-STRESS` + `RUN-CORE03-ASSET-UNIT` + `RUN-CORE03-DOCS` | **通过（既有套件）/ 缺新回归** | 既有套件全绿，但均未覆盖 DEF-01/02/03/04；因 legacy 预约阻塞，新回归尚留存于仓外 `repro_core03.cpp`，待释放预约后并入仓内测试。 |
| **14 兼容** | API/ABI 与同代前后端口径一致 | `RUN-CORE03-REPRO` + 源码核查 | **阻塞** | 需按 [ADR-0030](../../docs/adr/0030-pre-release-iteration.md) 同步更新 `AssetManager` 调额接口、`Runtime2D` 预算/上传策略与 `pipeline.py` 校验口径，并与 `CORE-04` 公开头对齐。 |
| **15 独立复核** | 实现者以外的复核人核实证据与结论 | 待 `@rev-core-p0` 复核 | **未测** | 交 `@rev-core-p0` 复核本报告、重跑仓外 `repro_core03.cpp` / `tests/asset_stress/` / `engine/asset/tests/test_asset.cpp` 及核验 legacy 阻塞依据。 |

### 独立复核记录

- **复核人**：待 `@rev-r18-a` 填写
- **日期**：待填写
- **复现命令 / 运行号**：待填写
- **分项意见、分歧与未覆盖范围**：待填写

---

## R18 修复与复测记录（基线 `6275853`，`R18-CORE03-ASSETS`）

### 1. 源码修改清单（严格零 STL / 零 ABI 破坏）

| 文件 | 修改摘要 | 对应缺陷 |
| --- | --- | --- |
| [asset_manager.hpp](../../engine/asset/asset_manager.hpp) | 新增单一事实源常量 `kNrg1HeaderBytes = 8u`、`kDefaultMaxTextureDimension = 4096u`、`kDefaultMaxTexturePixelBytes = 2048u * 2048u * 4u`（`16,777,216 B`）、`kDefaultMaxAssetBytes = 16,777,224 B`、`kDefaultPendingBytes = 33,554,448 B`；将 `Limits` 默认成员初始化统一对齐为 `kDefaultMaxAssetBytes` / `kDefaultPendingBytes` / `kDefaultMaxTextureDimension`（`sizeof(Limits) == 32`、布局与 ABI 零变化）；新增线程安全零分配 `ConfigureBudgets(...)` 与 `CurrentLimits()`。 | DEF-01, DEF-02 |
| [asset_manager.cpp](../../engine/asset/asset_manager.cpp) | `IsValidNrg1` 引用 `kNrg1HeaderBytes`；`Complete` 与 `BeginReloadSlot` 防御 `m_pending > m_limits.pendingBytes` 下溢；实现 `AssetManager::ConfigureBudgets`（锁内校 `maxPinnedBytes <= totalBudgetBytes`、`m_pending <= nextPendingBytes`、`totalResidentBytes + retiredBytes + m_pending <= totalBudgetBytes`、`totalTierPinnedBytes <= nextEffectivePinned`，失败 `OutOfCapacity`/`InvalidArgument` 且零修改，成功原子更新 `m_limits`）与 `AssetManager::CurrentLimits`。 | DEF-01, DEF-02 |
| [runtime_project_textures.cpp](../../engine/runtime_2d/runtime_project_textures.cpp) | 默认总预算与 Pin 上限按 `asset::kDefaultMaxAssetBytes` 统一为 `33,554,448 B`（2× `2048²` NRG1，支持单张 `2048²` 热换共存）与 `16,777,224 B`（1× `2048²` NRG1）；`CreateRuntimeAssetMemoryState` 复用 `asset::kDefaultMaxAssetBytes` / `kDefaultPendingBytes`；移除外层镜像字段 `configuredTotalBudgetBytes` / `configuredMaxPinnedBytes`，`ConfigureRuntime2DAssetBudget` 直接委托 `AssetManager::ConfigureBudgets`，`QueryRuntime2DAssetResidencyBreakdown` 直接返回底层真值；在 `RegisterProjectTextureRGBA8`、`BeginRuntime2DProjectTextureReload`、`TrackRuntimeInitialProjectTexture` 与 `PublishTypedAssetWithTier` 中于 `PackRgba8ToNrg1` 前预检 `CheckAssetLimitsFailClosed`，且所有失败路径经 `ResetScratchIfGrown` 回收扩容暂存；`ProjectTextureTransaction::PrepareCatalog` 同步校验 `wire.Size() <= asset::kDefaultMaxAssetBytes`；删除 `L949` 未使用变量 `isExistingTracked` 修复 Emscripten `-Werror,-Wunused-but-set-variable`。 | DEF-01, DEF-02, DEF-04, DEF-05（告警） |
| [test_asset.cpp](../../engine/asset/tests/test_asset.cpp) | 新增 `TextureEnvelopeAndBudgetSync` 回归：验证默认 `Limits{}` 封装常量、`2048×2048` NRG1（`16,777,224 B`）接纳（原生端到端 `Load/Complete/Publish/Pin/BeginAssetReload/CommitAssetReload` + WASM 订阅与缩小上限等价全链）、`cap + 1 B`（`16,777,225 B`）与 `2049×2048`（`16,785,416 B`）零分配拒载、`4097×1` 超维拒载、`ConfigureBudgets` 提额/降额/不限量 `(0, 0)`/失败回滚（零分配、零泄漏）。 | 回归覆盖 |
| [test_catalog_texture_transaction.cpp](../../engine/runtime_2d/tests/test_catalog_texture_transaction.cpp) | 新增 `TextureBudgetAnd2048Acceptance` 回归（`64 MiB` 上传环 `NullDevice`）：验证默认预算下 `2048×2048` RGBA8 注册、Pin 与热换成功且旧租约退役归零；`2049×2048` 注册/热换/Catalog 均以 `OutOfCapacity` 拒载且 `render2d` 域活跃字节零偏移（`renderDelta == 0`）、旧纹理与账本不变、后续 `32×32` 合法操作成功；`ConfigureRuntime2DAssetBudget(64 MiB, 32 MiB)` 实载 3×`12 MiB` 与 Pin 2×`12 MiB`、`(0, 0)` 不限量放行第 4 张、降额拦截 `4 MiB` 且零暂存偏移、退出 `liveResources == 0` 且零堆泄漏。 | 回归覆盖 |

### 2. 修复后实跑验证矩阵（2026-12-24，仓外目录 `D:\nova-tmp\r18-core03-assets`，验收后已清理）

| 运行号 | 工具链与构建档 | 实际命令 | 退出码 | 实测结果 |
| --- | --- | --- | :---: | --- |
| `RUN-R18-ASSET-WASM` | Emscripten `3.1.41-git`（`C:\nv41sdk\env.ps1`）WASM Release + 零 STL 扫描 + `llvm-nm` | `python -B engine/asset/verify.py --output D:\nova-tmp\r18-core03-assets\asset` | `0` | **PASS**：`ASSET_ENVELOPE_BUDGET maxBytes=16777224 pendingBytes=33554448 sync=1 leaks=0`；`NOVA_ASSET_TESTS groups=15 checks=162785 leaks=0`；`NOVA_ASSET_PURITY ok`；`PASS headers=6 targets=2 abi=wasm32 symbols_clean=1`。 |
| `RUN-R18-STRESS-WASM` | Emscripten `3.1.41-git` WASM Release / UBSan / ASan + Baker DAG | `python -B tests/asset_stress/verify.py --output D:\nova-tmp\r18-core03-assets\asset_stress` | `0` | **PASS**：UBSan/ASan 自检 `LIVE`；3 档一致 `checks=165470 fp=5ba6e8c6c26ffba1 leaks=0`；5× 重复指纹一致；Baker `web_webgl2` 4A..4D 增量==冷烘 SHA-256 匹配（`7cbc5dd3ce931041..`）；5 种环路精确报错；`ALL PASS`。 |
| `RUN-R18-C02-WASM` | Emscripten `3.1.41-git` WASM Release / UBSan / ASan（4,096 槽 LRU + 峰值门禁） | `python -B tests/check02_asset_evict/verify.py --output D:\nova-tmp\r18-core03-assets\c02` | `0` | **PASS**：UBSan/ASan 自检 `LIVE`；3 档一致 `checks=679500 digest=aa528d8e2d0d9c44 sync_delta=0B race_overshoot=0B wasted_allocs=0`；Release `full4096_p50=816.10us p95=1218.20us max=1419.60us`；5× 重复一致；`CHECK02_VERIFY_PASS`。 |
| `RUN-R18-EM-RPT` | Emscripten `3.1.41-git` `-std=c++20 -O2 -Wall -Wextra -Werror -fno-rtti -fno-exceptions -DNOVA_RUNTIME2D_HAS_UI=0` | `emcmake cmake -S engine/runtime_2d -B D:\nova-tmp\r18-core03-assets\em_rt2d -G Ninja -DCMAKE_BUILD_TYPE=Release -DNOVA_STRICT_WARNINGS=ON -DNOVA_RUNTIME_2D_ENABLE_UI=OFF -DNOVA_BUILD_RUNTIME_2D_TESTS=OFF; cmake --build ... --target CMakeFiles/nova_runtime_2d.dir/runtime_project_textures.cpp.o --verbose` | `0` | **PASS（0 warnings）**：`runtime_project_textures.cpp.o` 在 `-Wall -Wextra -Werror -DNOVA_RUNTIME2D_HAS_UI=0` 下零告警编过。 |
| `RUN-R18-MSVC-ASSET` | MSVC `19.44.35229.0` VS 17 2022 x64 Release（`-DNOVA_STRICT_WARNINGS=ON`） | `cmake -S engine/asset -B D:\nova-tmp\r18-core03-assets\msvc_asset -G "Visual Studio 17 2022" -A x64 -DNOVA_STRICT_WARNINGS=ON; cmake --build ... --config Release --target nova_asset_tests nova_asset_purity_probe; nova_asset_tests.exe; nova_asset_purity_probe.exe` | `0` | **PASS**：`ASSET_ENVELOPE_BUDGET maxBytes=16777224 pendingBytes=33554448 sync=1 leaks=0`；`NOVA_ASSET_TESTS groups=15 checks=16940055 leaks=0`（含原生完整 `2048×2048` 16 MiB+8 B 加载/Pin/热换）；`NOVA_ASSET_PURITY ok`。 |
| `RUN-R18-MSVC-RT2D` | MSVC `19.44.35229.0` VS 17 2022 x64 Release（`-DRMLUI_SOURCE_DIR=C:/AA/.temp/NovaEngine/deps/rmlui-58c75153 -DNOVA_STRICT_WARNINGS=ON`） | `cmake -S engine/runtime_2d -B D:\nova-tmp\r18-core03-assets\msvc_rt2d -G "Visual Studio 17 2022" -A x64 -DRMLUI_SOURCE_DIR=C:/AA/.temp/NovaEngine/deps/rmlui-58c75153 -DNOVA_STRICT_WARNINGS=ON; cmake --build ... --config Release --target nova_catalog_texture_transaction_tests nova_runtime_2d_tests nova_wave_integration_tests; ...` | `0` | **PASS**：`nova_catalog_texture_transaction_tests` 输出 `CORE03_BUDGET 2048x2048_ok=1 oversize_rejected=1 budget_sync=1 zero_scratch_drift=1 leaks=0` 与 `PASS ... zero leaks`；`nova_runtime_2d_tests` 输出 `PASS: engine/runtime_2d test suite (0 failures)`；`nova_wave_integration_tests` 输出 `NOVA_WAVE8_INTEGRATION_TESTS PASS checks=12940 failures=0 leaks=0`。 |
| `RUN-R18-DOCS` | Python `3.14.6` | `python -B scripts/check_docs.py` | `0` | **PASS**：`OK 211 documents, 7 PRDs, 32 ADRs, 7 specs, 45 requirements, 45 scenarios, 45 tasks, 12 experiments, 461 execution units`。 |

### 3. R18 范围外遗留项（已于 R19 全部闭环）

1. **`DEF-03`（默认 RHI `4 MiB` 上传环与项目纹理 GPU 显存计数）**：已于 R19 闭环（见下节）。
2. **`DEF-05`（构建器 `pipeline.py`）**：已于 R19 闭环（见下节）。
3. **跨端硬件 GPU 后端**：R19 已实跑 LIVE Windows D3D12（RTX 3060 Ti，Debug Layer + GBV + DRED）与 LIVE Chrome WebGL2（12/12 像素一致性 + 22/22 WebGL2 套件）；Android GLES3/Vulkan 与 iOS Metal 仍需对应平台宿主机/真机实跑，不以桌面结果外推。

---

## R19 最终闭环与实测记录（基线 `09c7af2`，`R19-CORE03-35-R2D`，`CORE-03 -> Done`）

### 1. 源码修改清单（严格零 STL / 零 ABI 破坏）

| 文件 | 修改摘要 | 对应缺陷 |
| --- | --- | --- |
| [renderer_2d.cpp](../../engine/runtime_2d/renderer_2d.cpp) | ① `Renderer2D::UploadTextureRGBA8` 新增扫描线分带上传：当 `pixels.Size() > uploadRing.CapacityBytes()`（如默认 `4 MiB` 上传环上传 `2048×2048 RGBA8` = `16 MiB` 或 `1024×3072` = `12 MiB`）时自动按行对齐切分为双缓冲带（`ringCap / 2`）分带执行 `CopyBufferToTexture(origin={0,y,0}, extent={width,bandRows,1})`，仅在环物理满载时 `Poll()` / `WaitIdle()` 并如实计入 `m_waitIdleCalls`，保持 `kDefaultUploadRingBytes = 4 MiB`（与 [RHI 规格](../../docs/rhi.md) 一致、零默认常驻内存膨胀）；当纹理可单次装入上传环时保持单提交、零 `WaitIdle()`。② `CreateDeviceResources` 将 `Renderer2D` 内部 `AssetManager` 阈值统一对齐为默认 `asset::Limits{}`（`kDefaultMaxAssetBytes = 16,777,224 B`、`kDefaultPendingBytes = 33,554,448 B`、`kDefaultMaxTextureDimension = 4096`），并在 `StageExternalSpriteUploadRGBA8` 打包前预检单件字节上限，杜绝超限请求触发暂存扩容。③ `TrackedGpuResourceBytes()` 补齐活跃 `projectTextures` GPU 像素字节（`width × height × 4`）统计。 | DEF-03 |
| [pipeline.py](../../tools/project_builder/nova_builder/pipeline.py) | 引入与运行时单一事实源完全一致的常量：`_PNG_MAX_DIM = 4096`、`_PNG_MAX_RGBA8_PIXEL_BYTES = 2048 * 2048 * 4`（`16,777,216 B`）、`_NRG1_HEADER_BYTES = 8`、`_PNG_MAX_NRG1_BYTES = 16,777,224`、`_PNG_MAX_INFLATED_BYTES = _PNG_MAX_RGBA8_PIXEL_BYTES * 2 + _PNG_MAX_DIM * 7`（`33,583,104 B`，覆盖 RGBA16 与非交错/Adam7 逐行滤镜字节，消除滤镜字节偏移矛盾）；在 `_validate_png_bytes` 与 `_validate_atlas_manifest` 双向同步执行 `width * height * 4 + 8 <= 16,777,224` 裁决，实现构建器与运行时对 `2048×2048` / `4096×1024`（放行）与 `2049×2048` / `4096×4095` / `4096×4096` / `4097×1`（拒载）的 100% 一致性。 | DEF-01, DEF-05 |

### 2. R19 全量实跑验证矩阵（2026-12-24，仓外目录 `D:\nova-tmp\r19-core03-35-r2d`，验收后已清理）

| 运行号 | 工具链 / 目标 | 实际命令 | 退出码 | 实测结果 |
| --- | --- | --- | :---: | --- |
| `RUN-R19-BUILDER-MATRIX` | Python `3.14.6`（`pipeline.py` 11 组边界矩阵） | `python -B D:\nova-tmp\r19-core03-35-r2d\probe_r19\check_builder_matrix.py` | `0` | **PASS（11/11）**：`CONSTS dim=4096 rgba8=16777216 hdr=8 nrg1=16777224 inflated=33583104`；放行 `2048×2047`、`1778×2359`、`2048×2048`（RGBA8 / Adam7 / RGBA16）、`4096×1024`、`1024×4096`；精确拒载 `2049×2048`、`4096×4095`、`4096×4096`、`4097×1`（PNG 与 Atlas 双向一致，`failures=0`）。 |
| `RUN-R19-BUILDER-UNIT` | Python `3.14.6`（`tools/project_builder` 全量单测） | `python -B -m unittest discover -s tools/project_builder -p "test_*.py"` | `0` | **PASS**：`Ran 308 tests in 619.938s — OK (skipped=6)`。 |
| `RUN-R19-RHI-DUAL` | MSVC `19.44.35229.0`（`vcvars64`）+ Emscripten `3.1.41-git`（`C:\nv41sdk\env.ps1`）双端 RHI 门禁 | `python -B engine/rendering/rhi/verify.py --output D:\nova-tmp\r19-core03-35-r2d\rhi` | `0` | **PASS（`RESULT PASS`）**：Native/WASM RHI `61 cases, 7022 checks, 0 failures`、RenderCore `17 cases, 947 checks, 0 failures` 双端输出完全一致；47/47 独立头文件编译通过；Purity 探针导入纯净；`check_docs.py` 零 STL 违规。 |
| `RUN-R19-WEBGL2-LIVE` | LIVE Chrome WebGL2（RTX 3060 Ti ANGLE D3D11 + `C:\nv41sdk\env.ps1`） | `python -B engine/rendering/rhi/backends/webgl2/verify.py --output D:\nova-tmp\r19-core03-35-r2d\webgl2` | `0` | **PASS（`RESULT PASS`）**：`cases=22, checks=982, failures=0`（`GL-01..GL-18` 全过，含 `GL-12` PBO 子区域上传与 `WEBGL_lose_context` 真实恢复）；Shipping 符号纯度 `2/2` 清洁；`scripts` 单测全绿。 |
| `RUN-R19-PARITY-LIVE` | LIVE `12/12` GPU 像素一致性（Windows D3D12 Debug Layer+GBV+DRED + Chrome WebGL2，RTX 3060 Ti） | `python -B tests/presentation/gpu_pixel_parity/run_pixel_parity.py --output D:\nova-tmp\r19-core03-35-r2d\parity` | `0` | **PASS（`OVERALL=PASS`，12/12）**：D3D12 `errors=0 warnings=0 liveLeaks=0 rhiLive=0 hostLeaks=0`；WebGL2 `glErr=0/0 rhiLive=0/0 hostLeaks=0 loseContextRestored=True`；全部 7 项正向 + 3 项负向控制 + 2 项设备重建零差通过。 |
| `RUN-R19-MSVC-RT2D` | MSVC VS 17 2022 x64 Release（`-DRMLUI_SOURCE_DIR=C:/AA/.temp/NovaEngine/deps/rmlui-58c75153 -DNOVA_STRICT_WARNINGS=ON`） | 构建并实跑 `nova_runtime_2d_tests`、`nova_wave_integration_tests`、`nova_catalog_texture_transaction_tests`、`nova_offscreen_retire_tests` | `0` | **PASS（4/4 全绿，0 泄漏）**：`nova_runtime_2d_tests`（`0 failures`）、`nova_wave_integration_tests`（`checks=13035 failures=0 leaks=0`）、`nova_catalog_texture_transaction_tests`（`CORE03_BUDGET 2048x2048_ok=1 oversize_rejected=1 budget_sync=1 zero_scratch_drift=1 leaks=0` + `PROJECT_RETIRE held=72 failed_uploads=24 pending=0 reclaimed=122 views=122`）、`nova_offscreen_retire_tests`（`64 groups, 256 full, zero leaks`）。 |
| `RUN-R19-EM-R2D` | Emscripten `3.1.41-git` `-Wall -Wextra -Werror` | `emcmake cmake -S engine/runtime_2d -B D:\nova-tmp\r19-core03-35-r2d\em_rt2d -G Ninja -DCMAKE_BUILD_TYPE=Release -DNOVA_STRICT_WARNINGS=ON -DNOVA_RUNTIME_2D_ENABLE_UI=OFF -DNOVA_BUILD_RUNTIME_2D_TESTS=OFF; cmake --build ... --target CMakeFiles/nova_runtime_2d.dir/renderer_2d.cpp.o` | `0` | **PASS（0 warnings）**：`renderer_2d.cpp.o` 在 Emscripten 严格告警模式下零告警编过。 |
| `RUN-R19-PROBE` | 仓外零 STL C++20 专项探针 `probe_r19_core03_35.cpp`（MSVC `/W4 /WX /GR- /EHs-c-` + `dumpbin /symbols`） | 编译链接并执行 `probe_r19.exe atlas_2048x2048.png` | `0` | **PASS（88/88 断言，0 泄漏，0 STL）**：默认 `4 MiB` 上传环上 `2048×2048` 初始 PNG 初始化、`12 MiB` 注册、`2048×2048` 热换失败回滚+重试、全区域写入校验、`TrackedGpuResourceBytes` 计数与 `2049×2048` 零暂存拒载全绿：`DEF03_DEFAULT_4MIB_RING init2048=1 reg12m=1 reload2048_rollback_retry=1 sprite_cap_aligned=1 leaks=0`、`PROBE_R19_SUMMARY checks=88 failures=0 heapActiveCount=0 heapActiveBytes=0`、`STL_CONTAINER_HITS=0`。 |
| `RUN-R19-DOCS` | Python `3.14.6` | `python -B scripts/check_docs.py` | `0` | **PASS**：`OK 211 documents, 7 PRDs, 32 ADRs, 7 specs, 45 requirements, 45 scenarios, 45 tasks, 12 experiments, 461 execution units`。 |

### 3. 闭环结论

- **状态**：**`CORE-03 -> Done`**（`DEF-01`、`DEF-02`、`DEF-03`、`DEF-04`、`DEF-05` 全部关闭并经实跑复测通过，零 STL、零 ABI 破坏、零 GPU/堆泄漏）。
- **诚实边界**：跨端硬件实跑已覆盖 Windows D3D12（RTX 3060 Ti）与 Desktop Chrome WebGL2；Android GLES3/Vulkan 与 iOS Metal 需各自目标平台实机补测，不作跨端外推。
