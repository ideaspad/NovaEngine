# CORE-32 证据记录：RenderGraph 部分提交与恢复验证（`C09-01` / `PRD-005`、`PRD-006`）

**结论摘要（基线 `f82b667`）**：**RenderCore 模块（MSVC x64 Release Null + 零 STL 专项探针）与真实桌面 Chrome 159 WebGL2 硬件 3-Pass RenderGraph 套件（`WIRE-03`）全量实跑 PASS**（0 失败、0 像素差、0 内存/GPU 对象泄漏、0 STL 违规）。具体确认：① 多 Pass 尾段非法读写（未初始化纹理读、附件采样反馈环、计划上传外越界缓冲读、尾段漏声明写入/采样）全部在预检/提交前拦截，实现 **0 `WriteBuffer`、0 GPU `Submit`、0 状态推进**；② 已提交前缀（Segment 0）后在后续段注入 `Submit` 部分失败或 `WriteBuffer` 失败，**仅发布真实完成的前缀令牌与版本区间**、拒绝呈帧、保守失效受污染目标并拒绝未重清 `Load`，**下一帧全量恢复通过且 0 泄漏**（WebGL2 重试帧与对照帧全图 256×256 **0 通道差 / 0 像素差**）。本轮严格遵守写集约束，仅交付 `reports/core/CORE-32.md`，未修改受遗留 `Review` 占用的源码；暂存分支 `wave13/rendergraph-diag`（`cb4b327`）未合入 `f82b667`，不计入本轮通过依据。

- 归属文档：[核心验收 CORE-32](../../docs/engineering/CORE_ACCEPTANCE.md#core-32) · [核心台账](../../specs/core-work.md) · [完成标准](../../docs/engineering/DEFINITION_OF_DONE.md) · [证据模板](../../docs/templates/EVIDENCE.md) · [恢复契约 RFC-0019](../../docs/rfc/0019-runtime-transactions.md) · [前置 CORE-31](CORE-31.md)

## 任务与预登记

| 项目 | 内容 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) 领域 09（RenderCore / RenderGraph）；主责 `CORE-32` / 原编号 `C09-01`（关联 `TASK-003-02`、`PASS-01..05`、`C09-01..04`、`G08-01..04`、`WIRE-03`）；需求 [PRD-005、PRD-006](../../docs/product/PRD.md)、[ADR-0012](../../docs/adr/0012-stl-boundary.md)、[ADR-0024](../../docs/adr/0024-four-platform-delivery.md)；前置 [CORE-31](CORE-31.md)（`e102e64`）；前次记录：[tests/wire03_rendergraph_2d/evidence.md](../../tests/wire03_rendergraph_2d/evidence.md)（2026-12-16）、[engine/rendering/rhi/evidence.md](../../engine/rendering/rhi/evidence.md)（2026-12-15）。 |
| 验收范围 | 本次交付物为只读实跑证据报告 `reports/core/CORE-32.md`（独占写集仅此 1 文件；`engine/rendering/core/` 与 `tests/wire03_rendergraph_2d/` 受 2026-12-20 遗留 `high20-renderer` / `high20-assets` `Review` 占锁保护，本轮零源码修改）。正式实现：[render_pipeline.hpp](../../engine/rendering/core/render_pipeline.hpp)、[render_pipeline.cpp](../../engine/rendering/core/render_pipeline.cpp)、[render_target.cpp](../../engine/rendering/core/render_target.cpp)、[viewport.cpp](../../engine/rendering/core/viewport.cpp)、[canvas.cpp](../../engine/rendering/core/canvas.cpp)、[pipeline_cache.cpp](../../engine/rendering/core/pipeline_cache.cpp)；正式消费者：[engine/runtime_2d/renderer_2d.cpp](../../engine/runtime_2d/renderer_2d.cpp)（`renderPipeline.ExecuteSegmentedFrame`、`AbortFrameSubmission`）与 [tests/wire03_rendergraph_2d/wire03_scene.hpp](../../tests/wire03_rendergraph_2d/wire03_scene.hpp)（3-Pass 离屏+透明裁剪+RmlUi 中文 HUD 帧图）。本次实测目标与构建档：① Windows x64 MSVC Release（`cl 19.44.35229`）下 `nova_render_core_tests`、`nova_render_core_purity_probe` 与仓外零 STL 探针 `core32_probe`（`NullDevice` + 审计代理）；② Emscripten `wasm32` Release + 真实桌面 Headless Chrome `159.0.8154.113` WebGL2 硬件 GPU（RTX 3060 Ti ANGLE D3D11）下 `tests/wire03_rendergraph_2d/verify.py`。**排除范围**：本轮未在 `f82b667` 上运行原生 Windows D3D12、Android GLES3/Vulkan、iOS Metal（Windows 主机阻塞）、移动浏览器或正式导出游戏包实测；按[完成标准](../../docs/engineering/DEFINITION_OF_DONE.md)不越界外推，不上调领域等级。 |
| 预期 | 1. **尾段非法读写预检零写入**：多 Pass 帧图（含前置有效 Pass 与计划缓冲上传）在尾段出现未初始化纹理读、附件+采样反馈环、计划上传覆盖范围外缓冲读、Store/Discard 冲突、已销毁缓存纹理或尾段漏声明读写/采样时，必须精准定位尾段失败 Pass，在任何 `WriteBuffer` 与 GPU `Submit` 发生前拒载（`writeBuffers=0, submits=0, gpuCommands=0, ringDelta=0, ContentVersion=0, commitsPreserved=1`）。<br>2. **前缀已提交后失败隔离与下一帧零泄漏恢复**：分段提交（2 段 / 3 段）在前缀段已成功 `Submit` 后，对后续段注入 `Submit` 部分执行失败或 `WriteBuffer` 失败时，必须仅发布已真实完成的段令牌与资源内容版本（`succeededSegments=1, failedSegmentIndex=1, lastValidPrefixToken.IsValid()==true, presented=false`），未执行尾段零写入零发布，失败命令缓冲标记为部分执行且禁止重提（`InvalidState`），受污染目标在设备与状态追踪器双侧失效且拒绝未重清 `Load`；下一完整帧重新清屏提交必须全段成功、清除失效标记、与对照帧 0 像素差，退出时 GPU 对象 `live=0 pending=0`、堆内存 `leaks=0 / ActiveBlocks()==0`。<br>3. **工程纯度与自动化门禁**：自有 C++ 严格遵守 [ADR-0012](../../docs/adr/0012-stl-boundary.md) 零 STL、`wire03_scene.hpp` 零后端 SDK/RmlUi/STL 泄漏、`nova_render_core_purity_probe` 仅导入系统运行库、`scripts/check_docs.py` 与 `scripts/test_*.py` 全绿。 |
| 输入 | 固定代码基线 `f82b667d938374c34b20fa7f81fda259df2e9ffa`（工作区干净，零源码修改）：<br>1. 仓内模块套件 [engine/rendering/core/tests/test_core_main.cpp](../../engine/rendering/core/tests/test_core_main.cpp)（`PASS-01..05`、`CORE-01`、`C09-01..04`、`G08-01..04`，共 14 组用例）与 [purity_probe.cpp](../../engine/rendering/core/tests/purity_probe.cpp)；<br>2. 仓外硬件套件 [tests/wire03_rendergraph_2d/verify.py](../../tests/wire03_rendergraph_2d/verify.py)（256×256 3-Pass 离屏/裁剪/RmlUi 中文 HUD 场景、`reference`/`cached_ref`/`retry` 三帧、12 组负例、2 段部分提交失败、G08 硬件检查、17 项像素探针）；<br>3. 仓外零 STL 专项探针 `%TEMP%\nova-core-32\probe\core32_probe.cpp`（SHA-256 `95cae593e4f4f7c43f4b768a267dc0e527d2ca268d52a135bdf050d987065503`），覆盖 `CORE32-01`（3 段 4 类尾段非法读写预检零写入）与 `CORE32-02`（3 段中段 `Submit` 失败与 `WriteBuffer` 失败前缀发布与恢复），共 2 用例 / 96 项断言。 |

## 运行与复测

全部构建、缓存、Chrome Profile 与日志严格隔离于仓外 `%TEMP%\nova-core-32\`，未向仓库写入任何临时文件或构建产物。

### 运行 1：`RUN-CORE32-MSVC-20261224`（MSVC x64 Release `nova_render_core_tests` + `purity_probe` + `core32_probe`）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-24`；运行号 `RUN-CORE32-MSVC-20261224`；执行者 `core-32`（Claim owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；目标档：Windows x64 MSVC Release（无头 `NullDevice` + 审计代理）；关联前置：[CORE-31](CORE-31.md)。 |
| 构建 | 基线修订 `f82b667d938374c34b20fa7f81fda259df2e9ffa`（无源码补丁）；编译器 MSVC `cl 19.44.35229.0`（VS 2022 `D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat`，`/std:c++20 /O2 /W4 /WX /permissive- /utf-8 /GR- /EHs-c- /Zc:__cplusplus`）；CMake `4.5.1`；Ninja `1.13.2`；仓外构建目录 `%TEMP%\nova-core-32\core\build` 与 `%TEMP%\nova-core-32\probe`。制品摘要：<br>- `nova_render_core_tests.exe`：`544,768 B`，SHA-256 `67b51851ad7f9291b33252a324f66548921f4a7bf48bea87a4ebb97c10b98fab`；<br>- `nova_render_core_purity_probe.exe`：`11,776 B`，SHA-256 `f4f6e08a3a87d08ce3c4e360d3ef76ff0d83f12d3ba6bcc564b6353dcf323d5d`；<br>- `core32_probe.exe`：`334,336 B`，SHA-256 `94ded7bd87408b16aac9f841ba1d75cc7e9f83a00ab39439228f137c48e02f59`。 |
| 环境 | Microsoft Windows 10 专业版 `10.0.19045`；Python `3.14.6`；离线条件：完全离线；GPU 未参与本运行（无头 CPU `NullDevice`，严禁外推为硬件驱动表现）。 |
| 执行 | 1. `cmake -G Ninja -S . -B "%TEMP%\nova-core-32\core\build" -DCMAKE_BUILD_TYPE=Release -DNOVA_BUILD_FOUNDATION_TESTS=OFF -DNOVA_BUILD_HEADLESS=OFF -DNOVA_BUILD_RENDERING=ON -DNOVA_BUILD_RHI_TESTS=OFF -DNOVA_BUILD_RENDER_CORE_TESTS=ON -DNOVA_BUILD_UI=OFF -DNOVA_BUILD_SCRIPT_CAPACITY_TESTS=OFF -DBUILD_TESTING=OFF` + `cmake --build ... --target nova_render_core_tests nova_render_core_purity_probe -j 6` → 退出码 **`0`**（38/38 目标）；<br>2. `nova_render_core_tests.exe` → 退出码 **`0`**（`cases=14 checks=707 failures=0 failed_cases=0`，`NOVA_RENDER_CORE_TESTS PASS`）；<br>3. `nova_render_core_purity_probe.exe` → 退出码 **`0`**；`dumpbin /IMPORTS` 仅导入 `KERNEL32.dll`、`VCRUNTIME140.dll` 与 UCRT `api-ms-win-crt-*`（0 图形/窗口 SDK 依赖）；<br>4. `cl ... core32_probe.cpp ... /link /MAP:core32_probe.map` + `core32_probe.exe` → 退出码 **`0`**（`cases=2 checks=96 failures=0 failed_cases=0`，`ActiveBlocks()==0`，`PROBE_MAP_STL_CONTAINER_HITS=0`）。 |
| 原始材料 | 仓外归档：`%TEMP%\nova-core-32\core\nova_render_core_tests.log`、`%TEMP%\nova-core-32\probe\core32_probe.cpp`、`%TEMP%\nova-core-32\probe\core32_probe.log`、`%TEMP%\nova-core-32\probe\core32_probe.map`。 |

### 运行 2：`run-_xnu3w94`（Emscripten wasm32 Release + Headless Chrome 159 WebGL2 真实 GPU `WIRE-03`）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-24`；运行号 `run-_xnu3w94`（由 `tests/wire03_rendergraph_2d/verify.py` 自动生成）；执行者 `core-32`；设备行：`Windows x64 桌面 Headless Chrome 159 WebGL2（RTX 3060 Ti ANGLE D3D11）`；前次参考：[tests/wire03_rendergraph_2d/evidence.md](../../tests/wire03_rendergraph_2d/evidence.md)（`run-pgg88nxa`，2026-12-16）。 |
| 构建 | 基线修订 `f82b667d938374c34b20fa7f81fda259df2e9ffa`（无源码补丁）；隔离工具链 `C:\nv41sdk`（Emscripten `3.1.41-git 71634e036d20209a5d81c2b2171e145b44de1e12`、Ninja `1.13.2`、Pillow `13.0.0`、`EM_CACHE=C:\nv41sdk\emsdk\install\emscripten\cache`）+ `C:\nv41slang`（Slang `2026.24`、SPIRV-Cross `vulkan-sdk-1.4.363.0`、SPIRV-Tools `v2026.4-0-gef96ed76`）；CMake `4.5.1`；RmlUi 6.1 锁定目录 `rmlui-58c75153`。编译选项 `-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off`。制品摘要：<br>- `wire03_rendergraph_2d.wasm`：`1,595,487 B`，SHA-256 `0a7ae9062178fa9ef9b35f5abace4a71bd661f0d536da33fe61bf1f8fdec8c9c`，链接图 `gpu.map` SHA-256 `6cc98612edc0cabdab44e961e8bc58ea9114598f195fc9b3b2c67ad47f56a88e`（确认链接 `libnova_render_core.a`、`libnova_renderer_2d.a`、`libnova_ui.a`、`librmlui.a`、`libnova_rhi_webgl2.a`）；<br>- 着色器：[quad2d.slang](../../tests/wire03_rendergraph_2d/shaders/quad2d.slang)（`e867834e...`）、[mesh2d.slang](../../tests/wire03_rendergraph_2d/shaders/mesh2d.slang)（`3121f7c6...`）离线 Slang → SPIR-V 1.3 → `spirv-val --target-env vulkan1.3` → `spirv-cross --reflect` → GLSL ES 300 全部通过；`wire03_scene.hpp` `-H -fsyntax-only` 头文件追踪 0 后端 SDK/RmlUi/STL 泄漏，`llvm-nm -C` 目标文件 0 STL 容器符号。 |
| 环境 | Microsoft Windows 10 专业版 `10.0.19045`；本机 GPU：`NVIDIA GeForce RTX 3060 Ti`（驱动 `560.94`）；浏览器：Headless Chrome `159.0.8154.113`，`WebGL 2.0 (OpenGL ES 3.0 Chromium)`，`ANGLE (NVIDIA, NVIDIA GeForce RTX 3060 Ti (0x000024C9) Direct3D11 vs_5_0 ps_5_0, D3D11)`（非软件光栅）；独立 `--user-data-dir` 与本地 `127.0.0.1` 临时端口；完全离线实测。 |
| 执行 | 命令：`python -B tests/wire03_rendergraph_2d/verify.py --output "$env:TEMP\nova-core-32\w03"`（加载 `C:\nv41sdk\env.ps1` 并指定 `C:\nv41slang` 工具路径）；退出码 **`0`**（`WIRE-03 PASS: {"gl_reference_vs_retry": {"maxChannel": 0, "pixels": 0}}`）。<br>- 3-Pass 帧图（`reference` / `cached_ref` / `retry`）：全部按 `World2DTransparent -> PostProcess -> ScreenCanvasUI` 顺序执行 3 Pass，输出 2 条显式资源依赖边（`scene_rt: ColorAttachment->ShaderReadOnly`、`final_rt: ColorAttachment->ColorAttachment`），`reference` `barriers=16 (8图/8缓冲), cacheHit=0 (InitialCompile)`、`cached_ref` `barriers=4 (4图/0缓冲), cacheHit=1 (None)`、`retry` `barriers=4 (4图/0缓冲), cacheHit=0 (PreviousCompileFailed)`；每帧均 `submits=1, gpuCommands=51, renderPasses=3, drawCalls=8, scissorSets=4, offscreenPeakBytes=524288, ringUsed=0`。<br>- 真实 WebGL2 硬件绘制拦截：`totalDraws=29`（`indexedDraws=18`、`instancedDraws=11`、`scissoredDraws=6 @ [28,32,80,80]`、`arrays=0`）；Pass 3 真实 RmlUi 6.1 中文 HUD：`draws=2, g2dSubmissions=2, verts=44, indices=66, glyphsRasterized=10, uiBatches=2`，回读金色中文字形 `1,036 px`。<br>- 12/12 负例全部在提交前拒载（`submits=0, gpuCommands=0, writeBuffers=0, ringDelta=0, commitsPreserved=1, aborted=1`）。<br>- 分段第 2 段提交失败 `wire03_segmented_fail`：`ok=1, succeededSegments=1, failedSegment=1, prefixToken=8, prefixTokenValid=1, presented=0, auditSubmits=1, sceneValid=1, finalInvalidated=1, loadAfterInvalidRejected=1, ringPendingSeg1=0`。<br>- G08 硬件检查 `wire03_g08`：`ok=1, mergePhysical=1, unmergePhysical=2, mergeDiffBytes=0, emptyClearOk=1, deadCulled=1, planned96Rejected=1, planned96Writes=0, planned96Submits=0, planned48Ok=1, diagOffEdges=0, diagOnDemandEdges=1, diagParityOk=1, cacheHitRecheckOk=1`。<br>- 会话结束校验：`glError=0, lost=False, glErrors=0 epoch=1 generation=1, live=0 pending=0, leaks=0 bytes=0 invalid=0`；`gl_reference_vs_retry` 全图 256×256 **`maxChannel=0, pixels=0`**，17 项像素探针完全一致。<br>（注：首次使用 PowerShell `$ErrorActionPreference='Stop'` 捕获 Pillow 13.0.0 `Image.getdata` 弃用警告提前中止脚本；改为标准错误流处理后以退出码 `0` 完整生成 `report.json`。） |
| 原始材料 | 仓外输出根：`%TEMP%\nova-core-32\w03\run-_xnu3w94\`，含 `report.json`、`browser.json`、`shaders.json`、`commands.json`、`chrome-command.json`、`gl-reference.png`、`gl-retry.png`、`gl0.rgba`、`gl1.rgba` 及 `web/gpu.map`。 |

### 运行 3：`RUN-CORE32-DOCS-20261224`（仓库文档、STL 门禁与脚本单测）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-24`；运行号 `RUN-CORE32-DOCS-20261224`；执行者 `core-32`。 |
| 执行 | 1. `python -B -m unittest discover -s scripts -p "test_*.py"` → 退出码 **`0`**（`Ran 122 tests in 30.840s OK`）；<br>2. `python -B scripts/check_docs.py` → 退出码 **`0`**（`OK 211 documents, 7 PRDs, 32 ADRs, 7 specs, 45 requirements, 45 scenarios, 45 tasks, 12 experiments, 461 execution units`，包含新增 `reports/core/CORE-32.md`，34/34 相对链接核验通过，0 断链、0 ADR-0012 STL 违规）。 |

## CORE-32 专项核验明细

### 1. `nova_render_core_tests` 全量 14 组用例实测（MSVC x64 Release，707/707 检查，0 失败）

| 用例编号 | 覆盖内容 | 检查数 | 失败数 | 状态 |
| --- | --- | ---: | ---: | :---: |
| `PASS-01` | `PassSlot` 稳定排序注册与重复拒载 | 60 | 0 | PASS |
| `PASS-02` | 附件读写声明、禁用首清后未初始化 `Load` 拒载与恢复、漏声明/未关闭 Pass 回滚 | 54 | 0 | PASS |
| `PASS-03` | 离屏目标、跨 Pass 采样、同 Pass 反馈环拒载、销毁纹理拒载与重建恢复 | 39 | 0 | PASS |
| `PASS-04` | `Viewport`/`Canvas` 缩放、独立目标、零面积跳过与恢复 | 62 | 0 | PASS |
| `PASS-05` | 窗口渲染目标重建与解析尺寸变化 | 34 | 0 | PASS |
| `CORE-01` | `Material`、`RenderWorld` 与 `PipelineCache` | 43 | 0 | PASS |
| `C09-01` | 冻结输入、RAW/WAR/WAW 依赖边、不相交子区间零边与 `BarrierCompiler::Merge` | 26 | 0 | PASS |
| `C09-02` | `Discard` 后读在执行前中止、双向 Store/Discard 冲突、Mip/Layer/UBO 动态偏移/Copy 反向校验 | 38 | 0 | PASS |
| `C09-03` | 计划缓存命中、稳态 0 堆分配、9 类精准失效原因、销毁缓存纹理执行前拒载与跨设备 `CrossContext` | 71 | 0 | PASS |
| `C09-04` | `deferStateCommit` 延迟提交回滚/重试 + **2 段帧第 2 段 `SimulateNextSubmitPartialFailure` 前缀发布、目标失效与下一帧恢复** | 37 | 0 | PASS |
| `G08-01` | 死分支剔除、弹窗模糊链、独占上传跳过、死 Pass 内冲突仍预检拒载 | 35 | 0 | PASS |
| `G08-02` | **4 KiB / 48B 计划上传 vs 96B 读预检 0 写入/0 提交**、`DevicePreflightHandle`、2 段中段失败精确内容版本前缀、跨段早读拒载与提交前失败前沿写态保持 | 66 | 0 | PASS |
| `G08-03` | 物理 Pass 合并、空清屏保留、禁合并对照、8 类精确切分原因、合并内逐逻辑 Pass 反向校验与 `BindGroup` 继承泄漏拦截 | 91 | 0 | PASS |
| `G08-04` | 按需诊断边开关等价性、缓存命中实绑复检、安全直绘 FBO 0 策略与围栏门控瞬态目标池 | 51 | 0 | PASS |

### 2. 专项核验 A：多 Pass 尾段非法读写必须预检零写入

在 [render_pipeline.cpp](../../engine/rendering/core/render_pipeline.cpp#L3272-L3475) 中，`ExecuteSegmentedFrame` 严格执行四阶段门禁：**Phase 1** 全帧冻结输入、校验句柄/代次/同 Pass 冲突、编译所有 Pass 屏障；**Phase 2** 录制全部段并逐 Pass 反向校验实际命令流绑定（`VerifyPassEncodedAccesses`）；**Phase 2.5** `DevicePreflightHandle::Preflight` 全帧预检上传与缓冲预算；**Phase 3** 仅在前三阶段全部通过后才调用首次 `WriteBuffer` 与 `Submit`。实测验证结果如下：

| 来源套件 | 反例场景（尾段 / 多 Pass 非法读写） | 定位失败 Pass | 错误码 | `writeBuffers` | `submits` | `p1/p2 ExecDelta` / 版本变更 | 判定 |
| --- | --- | --- | --- | ---: | ---: | --- | :---: |
| `core32_probe` (`CORE32-01`) | `tail_uninit_tex_read`（3 段 + 3 项计划上传，尾段 `Pass2_Tail` 读未初始化纹理） | `Pass2_Tail` | `InvalidState(8)` | `0`（0 B） | `0` | `0 / 0 / 0`，全资源版本 `0` | 通过 |
| `core32_probe` (`CORE32-01`) | `tail_feedback_loop`（尾段同 Pass 附件写 + 采样读 `rt2`） | `Pass2_Tail` | `InvalidState(8)` | `0`（0 B） | `0` | `0 / 0 / 0`，全资源版本 `0` | 通过 |
| `core32_probe` (`CORE32-01`) | `tail_uninit_buf_range`（尾段读 `buf2 [0,128)` 超出计划上传 `[0,64)`） | `Pass2_Tail` | `InvalidState(8)` | `0`（0 B） | `0` | `0 / 0 / 0`，全资源版本 `0` | 通过 |
| `core32_probe` (`CORE32-01`) | `tail_undeclared_write`（尾段 `Execute` 写未声明的 `rt2`，反向校验拦截） | `Pass2_Tail` | `InvalidState(8)` | `0`（0 B） | `0` | 录制阶段拦截，0 写 0 提，全资源版本 `0` | 通过 |
| `WIRE-03` WebGL2 (`run-_xnu3w94`) | `neg_omit_final_rt_rw` & `neg_omit_last_pass_ui_tex_read`（3-Pass 尾段 `UiOverlayPass` 漏声明读写/采样） | `UiOverlayPass` | `InvalidState(8)` | `0` | `0` | `gpuCommands=0, ringDelta=0, commitsPreserved=1, aborted=1` | 通过 |
| `WIRE-03` WebGL2 (`run-_xnu3w94`) | `neg_uninit_scene_rt_read` / `neg_disable_first_clear_then_load` / `neg_attachment_feedback_loop` / `neg_discard_then_read` | `CompositeScissorPass` | `InvalidState(8)` | `0` | `0` | `p1ExecDelta=0, p2ExecDelta=0, gpuCommands=0, ringDelta=0` | 通过 |
| `WIRE-03` WebGL2 (`run-_xnu3w94`) | `neg_store_discard_conflict` / `neg_destroyed_cached_texture` / `neg_wrong_buffer_byte_range` / `neg_omit_scene_rt_write` / `neg_omit_scene_rt_read` | 各自精准 Pass | `1 / 7 / 8` | `0` | `0` | `gpuCommands=0, ringDelta=0, commitsPreserved=1, aborted=1` | 通过 |
| `WIRE-03` WebGL2 (`wire03_g08`) + `G08-02` | 4 KiB 缓冲计划写 `[0,48)` 而 Pass 读 `[0,96)` | `G08Buf4kReader` / `Read4k` | `InvalidState(8)` | `0` | `0` | `planned96Rejected=1, planned96Writes=0, planned96Submits=0`；改为 `[0,48)` 后 `planned48Ok=1` | 通过 |

### 3. 专项核验 B：已提交前缀后注入失败仅发布真实完成范围，下一帧零泄漏恢复

| 来源套件 | 故障注入点与拓扑 | 失败后实测发布范围与隔离 | 下一帧恢复与泄漏核验 | 判定 |
| --- | --- | --- | --- | :---: |
| `nova_render_core_tests` (`C09-04` + `G08-02`) | 2 段帧（`Seg0: SceneOffscreen`, `Seg1: Composite+UiOverlay`），`Seg0` 提交成功后对 `Seg1` 注入 `SimulateNextSubmitPartialFailure(2, InternalError)` | `succeededSegments=1, failedSegmentIndex=1, lastValidPrefixToken.IsValid()==true, presented=false, partialExecutionSuspected=true`；`cmd1` 标记 `IsCommandBufferPartiallyExecuted==true` 且重提返回 `InvalidState`；`sceneRt`/`rt0` 维持 `contentsValid=true`（`ContentVersion=1`），`finalRt`/`rt1` 在设备与追踪器双侧失效（`!contentsValid`, `ContentVersion=0`）；单独 `Load(finalRt)` 被 `UiOverlay` 拒载 | 下一完整帧两段全部成功（`allSucceeded=true, succeededSegments=2`, 新令牌单调递增），`finalRt` 失效标记清除并恢复 `contentsValid=true`；退出 `TestAllocator::ActiveBlocks()==0` | 通过 |
| `WIRE-03` WebGL2 (`run-_xnu3w94`) | 真实 WebGL2 硬件 2 段帧（`Seg0: SceneOffscreenPass` 真提交 GPU，第 2 次 `Submit` 经 `SubmitAuditDevice` 注入 `InternalError`） | `wire03_segmented_fail`: `ok=1, succeededSegments=1, failedSegment=1, prefixToken=8 (valid=1), presented=0, auditSubmits=1, sceneValid=1, finalInvalidated=1, ringPendingSeg1=0`；紧接着 `neg_load_after_seg2_partial_fail` 验证未重清 `Load(final_rt)` 被 `UiOverlayPass` 拒载（`submits=0, writeBuffers=0, p1ExecDelta=0, p2ExecDelta=0`） | 随后同会话运行完整 3-Pass `retry` 帧（`token=13`, `invalidation=PreviousCompileFailed`）：回读 256×256 与 `reference` 帧 **`maxChannel=0, pixels=0`**，17 项像素探针（含 1,036 px 中文 HUD 字形）100% 一致；关闭会话 `glErrors=0, live=0 pending=0, leaks=0 bytes=0 invalid=0` | 通过 |
| `core32_probe` (`CORE32-02` Part A) | 3 段帧（`Seg0->Seg1->Seg2`，3 组计划上传 `buf0/buf1/buf2` + 3 目标 `rt0/rt1/rt2`），`Seg0` 提交后对 `Seg1` 注入 `SimulateNextSubmitPartialFailure` | `prefixSegs=1, failSeg=1, prefixTok=1, presented=false, partialExecutionSuspected=true`；`writeCalls=2, submitCalls=2`（`Seg2` 的 `buf2` 零写入）；已发布版本严格限定为 `rt0=1, buf0=1, buf1=1`，而 `rt1=0 (!contentsValid), rt2=0 (!contentsValid), buf2=0`；`cmd[1]` 不可重提 | 下一帧 3 段全通（`recTok=4 > 1`），`rt1` 解除失效，版本推进至 `rt0=2, rt1=1, rt2=1, buf2=1` | 通过 |
| `core32_probe` (`CORE32-02` Part B) | 同 3 段帧，`Seg0` 提交后对 `Seg1` 计划上传 `buf1` 注入 `WriteBuffer` 失败（`OutOfCapacity`） | `prefixSegs=1, failUpload=1, succeededPlannedUploads=1, prefixTok=5, submitCalls=1, writeCalls=2, partialExecutionSuspected=false, presented=false`；仅 `Seg0` 发布（`rt0: 2->3, buf0: 2->3`），`buf1` `[0,64)` 失效且版本维持 `2`，`rt1/rt2/buf2` 未变动 | 下一帧 3 段全通（`recTok=8 > 5`），`IsBufferRangeValid(buf1, 0, 64)==true` 且未写区间 `[64,256)` 保持 `false`；退出 `ActiveBlocks()==0`（0 泄漏） | 通过 |

### 4. 遗留占锁与暂存分支 `wave13/rendergraph-diag`（`cb4b327`）说明

1. **遗留 `Review` 占锁**：
   - `high20-renderer`（2026-12-20 `Review`，基线 `d7763f4`）：占用 `engine/rendering/core/render_pipeline.{hpp,cpp}`（`C10-1220-renderer-prefix`）与 `engine/rendering/core/pipeline_cache.{hpp,cpp}`（`C08-1220-renderer-pso`）；
   - `high20-assets`（2026-12-20 `Review`，基线 `d7763f4`）：占用 `tests/wire03_rendergraph_2d/wire03_scene.hpp`（`C10-1220-assets-retire-proxy`）。
   本轮严格仅写入 `reports/core/CORE-32.md`，未触碰上述路径。
2. **Wave 13 暂存分支 `wave13/rendergraph-diag`（`cb4b3276ff87db8452a90967e4e6afba9299352d`）**：
   - 提交内容（`feat(render_core): add RenderGraph execution diagnostics, safe-area viewport clamping, and device-epoch reset recovery (Wave 13)`，涉及 `render_pipeline.{hpp,cpp}`、`viewport.{hpp,cpp}`、`tests/purity_probe.cpp`、`tests/test_core_main.cpp`，共 6 文件 `+1314/-60`）在当前 `f82b667` 之上新增了零每帧堆分配的 `RenderGraphExecutionDiagnostics` / `QueryExecutionDiagnostics()`、`RecoverFromDeviceEpochReset()`、安全区视口钳制与 593 行扩展单测。
   - **该分支尚未合入 `f82b667`**，正等待上述遗留 `Review` 占锁显式交接后再行合入；本报告全部结论严格基于 `f82b667` 实跑结果，待 `cb4b327` 合入后须在合并基线上重跑 `nova_render_core_tests` 与 `tests/wire03_rendergraph_2d/verify.py` 复验。

## 分项判定与独立复核

按[完成标准 15 项检查](../../docs/engineering/DEFINITION_OF_DONE.md)逐项判定如下（仅明确实跑通过的项标通过，缺失真实多平台硬件/完整宿主集成证据的项如实标未测或阻塞）：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | :---: | --- |
| 01 功能 | [CORE-32](../../docs/engineering/CORE_ACCEPTANCE.md#core-32)、`PASS-01..05`、`C09-01..04`、`G08-01..04`、`WIRE-03` 3-Pass 帧图与依赖边 | `RUN-CORE32-MSVC-20261224`（14/14 707 项 + `core32_probe` 2/2 96 项）；`run-_xnu3w94`（WebGL2 3-Pass 2 显式边、17 项像素探针、1,036 px 中文 HUD） | 通过（Null + 桌面 WebGL2） | 原生 D3D12 / Android GLES3 & Vulkan / iOS Metal 同版硬件实跑见 09。 |
| 02 边界 | 尾段非法读写零写入、2 段/3 段切分、4 KiB 48B/96B 字节范围、Mip/Layer/UBO 偏移、9 类缓存失效、8 类 Pass 合并切分原因 | `RUN-CORE32-MSVC-20261224`（`C09-01..03`、`G08-01..04`、`CORE32-01`）；`run-_xnu3w94`（12 组负例 + `wire03_g08`） | 通过 | 无（当前 `f82b667` 范围）；`cb4b327` 合入后需补测安全区与新诊断边界。 |
| 03 错误 | 12 组 WebGL2 负例 + 4 类尾段非法读写 + 漏声明/越界/反馈环/Store-Discard 冲突/销毁纹理/跨设备 `CrossContext` | `RUN-CORE32-MSVC-20261224`（全精准报错，0 写入 0 提交）；`run-_xnu3w94`（12/12 `rejected=1, submits=0, gpuCommands=0, writeBuffers=0, ringDelta=0`） | 通过 | 无。 |
| 04 恢复 | 已提交前缀后中段 `Submit` 部分失败与 `WriteBuffer` 失败仅发布真实完成区间、未清 `Load` 拒载、下一帧全量恢复与 0 像素差 | `RUN-CORE32-MSVC-20261224`（`C09-04`、`G08-02`、`CORE32-02` Part A/B）；`run-_xnu3w94`（`wire03_segmented_fail` + `neg_load_after_seg2_partial_fail` + `retry` vs `reference` `maxChannel=0, pixels=0`） | 通过（Null + 桌面 WebGL2） | 原生 GPU 硬件驱动级部分提交恢复需各后端实跑补证。 |
| 05 生命周期 | 销毁缓存纹理执行前拒载、跨代次 `CrossContext`、围栏门控瞬态池、会话退出零存活/零挂起对象 | `RUN-CORE32-MSVC-20261224`（`PASS-03`、`C09-03`、`G08-04`）；`run-_xnu3w94`（`neg_destroyed_cached_texture` + 重建恢复、`live=0 pending=0`） | 通过 | 无（WebGL2 + Null 范围）。 |
| 06 内存 | 退出 0 泄漏、计划缓存命中稳态 0 堆分配、零无效释放 | `RUN-CORE32-MSVC-20261224`（全用例 `ActiveBlocks()==0`，`C09-03`/`G08-04` 稳态 `0` 分配）；`run-_xnu3w94`（`leaks=0 bytes=0 invalid=0`） | 通过（跟踪分配器） | 本轮未运行 WASM ASan/UBSan 档位（可在后续 `harden` 或合并 `cb4b327` 后补测）。 |
| 07 并发 | 多线程并发录制与提交 | RenderPipeline 为单渲染线程录制模型，本轮未做多线程并发压测 | N/A（单线程录制契约，待复核确认） | RenderGraph 命令录制与 `ResourceStateTracker` 属渲染线程独占；跨线程回收由 `CORE-31` 追踪。 |
| 08 性能 | 预设负载下编译耗时分布与 GPU 呈帧预算对照 | `run-_xnu3w94` 仅记录单次冷编 `compileNs=400000`、热命中 `compileNs=0`、`offscreenPeakBytes=524288` | 未测 | 未进行稳态多帧耗时分布采样与正式性能预算回归。 |
| 09 跨端 | 按 [ADR-0024](../../docs/adr/0024-four-platform-delivery.md) 分列四平台真实后端 | 本轮仅实跑 Windows x64 MSVC Null + 桌面 Chrome 159 WebGL2（RTX 3060 Ti ANGLE D3D11） | 未测 / 阻塞（桌面 WebGL2 通过；D3D12 / Android GLES3 & Vulkan 未测；iOS Metal 阻塞） | Windows D3D12、Android GLES3/Vulkan 与移动 WebGL2 未在 `f82b667` 实测；iOS Metal 在 Windows 主机阻塞，需 Mac Xcode 27+ 真机复验。 |
| 10 正式集成 | `Runtime2D` 正式消费链（`engine/runtime_2d/renderer_2d.cpp`、`runtime_app_render.cpp`）端到端回归 | `run-_xnu3w94` 覆盖 `RenderPipeline + Graphics2D + Batcher2D + UiSystem (RmlUi 6.1) + WebGL2Device`；本轮未运行 `engine/runtime_2d` 完整测试 | 未测（部分消费链已验，完整 Runtime2D 待测） | 完整 Runtime2D 组合帧与恢复由 `CORE-40` 统筹验证。 |
| 11 真实制品 | 四平台正式导出游戏制品同版运行 | 本轮仅构建仓外模块二进制与 `WIRE-03` WebGL2 探针 | 未测 | 归属平台导出与 N04 同源复核。 |
| 12 可观测性 | 精准失败 Pass/句柄/原因、依赖边按需生成、日志与 `report.json` 归档 | `%TEMP%\nova-core-32\w03\run-_xnu3w94\report.json`、`browser.json`、`%TEMP%\nova-core-32\core\nova_render_core_tests.log`、`probe\core32_probe.log` | 通过 | `wave13/rendergraph-diag`（`cb4b327`）执行诊断与设备代次重置恢复待遗留占锁交接后合入。 |
| 13 自动化回归 | `nova_render_core_tests` + `tests/wire03_rendergraph_2d/verify.py` + `scripts/check_docs.py` + `scripts/test_*.py` | 四项全部退出码 `0`（14/14 707 项、`WIRE-03 PASS`、122/122 脚本单测、0 文档断链、0 STL 违规） | 通过 | 无。 |
| 14 兼容 | 公共 API/ABI、ADR-0012 零 STL、导入与链接纯度 | `nova_render_core_purity_probe` 仅导入 `KERNEL32/VCRUNTIME140/UCRT`；`core32_probe.map` `STL_CONTAINER_HITS=0`；`wire03` `llvm-nm` 0 STL 符号、`-H` 0 泄漏 | 通过 | 只读验收零公共 API/ABI 变更。 |
| 15 独立复核 | 独立复核人核对写集、报告口径并在独立仓外目录复跑 | 待 `@rev-r2-gfxui` 独立复核 | 未测（待复核） | 复核人：`@rev-r2-gfxui`；复测条件：在独立 `%TEMP%\nova-rev-core32\` 重跑下述命令并核对 `git status`、写集与平台边界口径。 |

### 独立复核栏

- **状态**：待 `@rev-r2-gfxui` 复核签署。
- **独立复现命令**（仓库根 PowerShell 5.1）：
  ```powershell
  # 1. MSVC x64 Release nova_render_core_tests（仓外）
  cmd /c 'call "D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat" >nul && cmake -G Ninja -S . -B "%TEMP%\nova-rev-core32\core" -DCMAKE_BUILD_TYPE=Release -DNOVA_BUILD_FOUNDATION_TESTS=OFF -DNOVA_BUILD_HEADLESS=OFF -DNOVA_BUILD_RENDERING=ON -DNOVA_BUILD_RHI_TESTS=OFF -DNOVA_BUILD_RENDER_CORE_TESTS=ON -DNOVA_BUILD_UI=OFF -DNOVA_BUILD_SCRIPT_CAPACITY_TESTS=OFF -DBUILD_TESTING=OFF && cmake --build "%TEMP%\nova-rev-core32\core" --target nova_render_core_tests nova_render_core_purity_probe -j 6 && "%TEMP%\nova-rev-core32\core\bin\nova_render_core_tests.exe" && "%TEMP%\nova-rev-core32\core\bin\nova_render_core_purity_probe.exe"'

  # 2. Chrome WebGL2 WIRE-03（仓外）
  . 'C:\nv41sdk\env.ps1'
  $env:NOVA_SLANGC = 'C:\nv41slang\bin\slangc.exe'
  $env:NOVA_SPIRV_CROSS = 'C:\nv41slang\vk\Bin\spirv-cross.exe'
  $env:NOVA_SPIRV_VAL = 'C:\nv41slang\vk\Bin\spirv-val.exe'
  python -B tests/wire03_rendergraph_2d/verify.py --output "$env:TEMP\nova-rev-core32\w03"

  # 3. 文档与脚本门禁
  python -B scripts/check_docs.py
  python -B -m unittest discover -s scripts -p "test_*.py"
  ```

## Round 5 增量加固记录：`C09-05` 移动端多视口 SafeAreaInsets 与 Scissor 边界钳制（基线 `670cb16`）

**增量结论**：在严格不触碰遗留占锁 `render_pipeline.{hpp,cpp}` 的前提下，已在独占写集（[viewport.hpp](../../engine/rendering/core/viewport.hpp)、[viewport.cpp](../../engine/rendering/core/viewport.cpp)、[test_core_main.cpp](../../engine/rendering/core/tests/test_core_main.cpp)、[purity_probe.cpp](../../engine/rendering/core/tests/purity_probe.cpp)、[CORE-32.md](CORE-32.md)）落地移动端多视口安全区与 Scissor 零越界钳制能力，并通过 MSVC x64 Release 与 Emscripten wasm32 Release 双目标字节一致验证（`RESULT PASS`，0 失败、0 泄漏、0 STL、纯度与独立头全绿）。

### 运行 4：`RUN-CORE32-R5-VP-20261224`（MSVC x64 + Emscripten wasm32 双目标回归与纯度验证）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-24`；运行号 `RUN-CORE32-R5-VP-20261224`；执行者 `r5-core32-vp`（Claim owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；基线修订 `670cb16`；目标档：Windows x64 MSVC Release + Emscripten wasm32 Release（Node）；仓外输出根 `%TEMP%\nova-r5-core32\rhi`。 |
| 交付改动 | 1. **[viewport.hpp](../../engine/rendering/core/viewport.hpp) / [viewport.cpp](../../engine/rendering/core/viewport.cpp)**：新增零 STL、零 `<cmath>`（IEEE-754 32 位指数掩码 `0x7F800000u` 判有限）的 `SafeAreaInsets`、`ClampedViewportResult`、`SetSafeAreaInsets`/`SafeArea`、`ResolveClampedForTarget`、`ClampSubScissorForTarget` 与静态 `ClampViewportRect`/`ClampScissorRect`。拒载 `NaN`/`sNaN`/`+Inf`/`-Inf`、负宽/高、非法深度范围（`minDepth < 0` / `maxDepth > 1` / `minDepth > maxDepth`）、负安全区与超 `INT32_MAX` 目标尺寸，规范化 `-0.0f -> +0.0f`；使用 `double` + `i64` 区间求交与安全区内缩 `ceil`/`floor` 像素取整，确保竖屏/横屏/分屏多视口子 Scissor 严守安全区与表面边界、杜绝 OOB Scissor UB 与整数溢出，亚像素坍塌同步使 `IsEmpty()` 返回 `true`。<br>2. **[test_core_main.cpp](../../engine/rendering/core/tests/test_core_main.cpp)**：新增回归套件 `C09-05`（102 项检查），覆盖非法 IEEE-754/深度/安全区/超大目标拒载、`INT32_MIN`/`INT32_MAX`/`UINT32_MAX` 极值无溢出钳制、竖屏 `1080x2400` 上下分屏安全区隔离、横屏 `2400x1080` 左右分屏小数 `ceil`/`floor` 钳制与离屏非变异覆盖、亚像素坍塌，以及与 `RenderPipeline` 的旋转 `ViewportChanged` 与安全区坍塌 `SuspendedZeroArea` 跳过/恢复联动。<br>3. **[purity_probe.cpp](../../engine/rendering/core/tests/purity_probe.cpp)**：全覆盖链接并运行上述全部新增 `Viewport` API（0 STL、0 外部图形/窗口库）。 |
| 构建与制品 | 命令：加载 `C:\nv41sdk\env.ps1` 与 VS 2022 `vcvars64.bat` 后执行 `python -B engine/rendering/rhi/verify.py --output "%TEMP%\nova-r5-core32\rhi"` → 退出码 **`0`**（`RESULT PASS`）。制品摘要：<br>- `native/bin/nova_render_core_tests.exe`：`701,440 B`，SHA-256 `4a1daa9cca897b9f648c0306c2a2749b39ea4d7fd5e35f03d490df034ae08d06`；<br>- `native/bin/nova_render_core_purity_probe.exe`：`120,320 B`，SHA-256 `6c39afb3953cd514b581f1d1c4c7c20706bff43f6be7461e85ff6df68fa93843`；<br>- `wasm/bin/nova_render_core_tests.wasm`：`720,420 B`，SHA-256 `1691b887e4615de1ed2e1b502e05f8371bd3c041c17b9e79ed3050eefcbf333f`；<br>- `wasm/bin/nova_render_core_purity_probe.wasm`：`9,583 B`，SHA-256 `bcdaa1145c6943215474db0d057a309f2ff713bf0ff90c8d7e3cd25979fc6631`。 |
| 实测结果 | 1. **`nova_rhi_tests`（MSVC x64 / Emscripten wasm32）**：`cases=47 checks=6118 failures=0 failed_cases=0`，CRLF/LF 归一化后双目标输出**逐字节一致**；<br>2. **`nova_render_core_tests`（MSVC x64 / Emscripten wasm32）**：`cases=15 checks=809 failures=0 failed_cases=0`（含 `C09-05` `102 checks`、`TestAllocator::ActiveBlocks()==0`），CRLF/LF 归一化后双目标输出**逐字节一致**；<br>3. **纯度与头文件闭包**：`nova_rhi_purity_probe` 与 `nova_render_core_purity_probe` 原生仅导入 `KERNEL32.dll`（4 项纯归档成员 `LIBCMT.lib`/`libucrt.lib`/`libvcruntime.lib`/`nova_render_core.lib`），WASM 链接图 0 禁止库；40 个 RHI + 7 个 Core 公共头 MSVC 独立编译全绿，`em++` 合并头编译全绿，依赖闭包与私有 SDK 负例注入检测全绿；<br>4. **文档与 STL 门禁**：`python -B scripts/check_docs.py` 退出码 **`0`**（0 断链、0 ADR-0012 STL 违规）。 |
| 边界与剩余缺口 | 1. `engine/rendering/core/render_pipeline.{hpp,cpp}` 仍受遗留 `high20-renderer` `Review` 占锁保护，本轮严格未改动；因此 `RenderPipeline::ViewportSnapshot` 尚未在 `TargetExtent` 不变时单独哈希 `SafeArea()`（旋转变更 `TargetExtent` 会触发 `ViewportChanged`，安全区坍塌会经 `IsEmpty()` 触发 `SuspendedZeroArea`），纯安全区变更缓存失效待 `render_pipeline.{hpp,cpp}` 交接后补齐；<br>2. 本次验证为 CPU `NullDevice`（MSVC x64 + Node wasm32）单测与纯度门禁，不外推为 Android/iOS 真机驱动级硬件表现。 |

### Round 5 独立复核命令（`@rev-r5-b`）

```powershell
. 'C:\nv41sdk\env.ps1'
cmd /c 'call "D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat" >nul && python -B engine/rendering/rhi/verify.py --output "%TEMP%\nova-rev-r5-core32\rhi"'
python -B scripts/check_docs.py
```
