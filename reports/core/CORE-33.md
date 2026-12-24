# CORE-33 证据记录：二维排序与合批（`C10-01` / `PRD-005`、`PRD-006`）

同一任务沿用本证据记录，供研发、集成、复核与终审共同引用。参照 [CORE-33 验收判据](../../docs/engineering/CORE_ACCEPTANCE.md#core-33)、[证据模板](../../docs/templates/EVIDENCE.md) 与 [完成标准](../../docs/engineering/DEFINITION_OF_DONE.md)。

## 任务与预登记

| 项目 | 记录 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) 领域 10（Renderer2D）；主责子项 [CORE-33](../../specs/core-work.md) / [C10-01](../../specs/009-industrial/work.md)；关联 `TASK-003-03`（[DRAW-01..06 / CAN-01..04 / BATCH-01..09](../../specs/003-m2/work.md)）、`SORT-01`、`BATCH-10`、[CHECK-01](../../specs/006-m5/work.md)；[PRD-005、PRD-006](../../docs/product/PRD.md)；前次记录：[engine/rendering/renderer_2d/evidence.md](../../engine/rendering/renderer_2d/evidence.md)、[tests/check01_batcher_gpu/evidence.md](../../tests/check01_batcher_gpu/evidence.md) |
| 验收范围 | 零源码修改验收交付（`engine/rendering/renderer_2d/` 与 `tests/check01_batcher_gpu/` 处于历史 `Review` 保护，本次仅产出证据报告 `reports/core/CORE-33.md`）。正式实现：[batcher2d.hpp](../../engine/rendering/renderer_2d/batcher2d.hpp)、[batcher2d.cpp](../../engine/rendering/renderer_2d/batcher2d.cpp)、[sorting_group2d.hpp](../../engine/rendering/renderer_2d/sorting_group2d.hpp)、[sorting_group2d.cpp](../../engine/rendering/renderer_2d/sorting_group2d.cpp)、[graphics2d.hpp](../../engine/rendering/renderer_2d/graphics2d.hpp)、[graphics2d.cpp](../../engine/rendering/renderer_2d/graphics2d.cpp)、[draw_types.hpp](../../engine/rendering/renderer_2d/draw_types.hpp)；正式消费者：[engine/runtime_2d/renderer_2d.cpp](../../engine/runtime_2d/renderer_2d.cpp)（`Renderer2D::RenderFrame`、`worldSortingDomain`、`QueryLastBatchBreakStats`）与 [engine/runtime_2d/runtime_app.cpp](../../engine/runtime_2d/runtime_app.cpp) / [runtime_app_render.cpp](../../engine/runtime_2d/runtime_app_render.cpp)。目标：Windows x64 MSVC Release（`NullDevice` + 命令流审计）与桌面 Headless Chrome WebGL2（`Emscripten wasm32 Release` 硬件 GPU 回读）。排除范围：不替代 Windows D3D12、Android GLES3/Vulkan、iOS Metal、移动浏览器真机实测与 30 分钟长稳验证；不直接上调领域等级或批准产品发布。 |
| 预期 | 1) 同量化 Y（含精确相等及落入同一量化桶的不同浮点 Y）按 `SourceOrderKey2D`（`creationOrder` → `componentLocalOrder` → `partOrder`）确定性破平，正/反向 `invertY` 与多排列置换均与独立 CPU 参考画序 100% 一致；2) 相同材质相邻合批，被异质项隔开的同材质不跨项合并；3) 交错透明对象绝不按纹理重排（`K=1` 逐项断批、`K=2` 保序合并且不篡改源 `Graphics2D::Instances()`），`TransparentDepthBackToFront` 6 排列同序同哈希；4) 嵌套 `PushClipRect`/`PopClipRect`（含空交集剔除）与参考画序及实际 `SetScissor` 一致；5) 纹理、采样器、材质、参数页、裁剪、蒙版、混合模式、管线与容量（`UploadChunk` / `IndexCapacity` 恰好满与超一项）断批与 `BatchBreakStats` 及实际发射绘制调用 1:1 对应；6) 非法 / `NaN` / `±Inf` 排序键 fail-closed 拒载（`InvalidArgument`，0 批次、0 提交、0 环形缓冲占用），且对下一合法帧零污染（哈希、上传流、断批统计逐字节一致）；7) `tests/check01_batcher_gpu` 在真实 WebGL2 硬件上 `maxChannel == 0`、`pixels == 0` 且 10 项硬件反例全部拒载（`submits=0 ringUsed=0`）；8) 自有探针严格零 STL 容器符号、零内存泄漏。 |
| 输入 | 1) 仓内完整单测 [test_renderer2d.cpp](../../engine/rendering/renderer_2d/tests/test_renderer2d.cpp)（30 用例）与纯度探针；2) [tests/check01_batcher_gpu/verify.py](../../tests/check01_batcher_gpu/verify.py) 256×256 双纹理 8 批次场景 + 真实 `WEBGL_lose_context` 恢复 + 10 项硬件反例 + [test_gate.py](../../tests/check01_batcher_gpu/test_gate.py) 8 项门禁单测；3) 仓外零 STL C++20 探针 `%TEMP%\nova-core-33\probe\core33_probe.cpp`（SHA-256 `f28b394122c42eb585eafd9a051de8b387c0fcbcdac0a16a4953dd556d100b5f`），覆盖 `CORE33-01..04` 共 1,419 项断言。 |

---

## 运行与复测

### 轮次 A：Windows x64 MSVC Release（`nova_renderer_2d_tests` + `nova_renderer_2d_purity_probe` + 仓外零 STL 探针 `core33_probe`）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-24`；运行号 `core33-msvc-20261224`；执行者 `core-33`（认领 `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；目标档：Windows x64 MSVC Release（`NullDevice` + 真实 `CommandEncoder` / `AuditNullDevice` 命令流审计）；无前次失败 |
| 构建 | 基线修订 `bc8b5aff6146ce979e1d876dfb49daa336a5bbb1`（源码零修改）；编译器 MSVC `19.44.35229.0`（VS 2022 `v17.14.44`，`D:\UnityBuildTools2022`）；CMake `4.5.1`；Ninja `1.13.2`；仓外构建目录 `%TEMP%\nova-core-33\r2d` 与 `%TEMP%\nova-core-33\probe`；编译开关 `/std:c++20 /O2 /MD /DNDEBUG /W4 /WX /permissive- /utf-8 /GR- /EHs-c- /fp:precise /Zc:__cplusplus`；制品摘要：`nova_renderer_2d_tests.exe`（`815,104 B`，SHA-256 `0ff56c3951dedb621211c4d06609732b3fa03734135febe6fde811c42e989803`）、`nova_renderer_2d_purity_probe.exe`（`66,048 B`，SHA-256 `2a12f05da77edba8f506990a9438453b8938709c60dedeaa9bc0518b6e591257`）、`core33_probe.exe`（`389,632 B`，SHA-256 `16faf27e46420127b89fd5e90af7887a1f81a49d45f4308e4b18d2dd6e57dff3`） |
| 环境 | Windows x64 桌面开发机；Python `3.14.6`；离线仓外隔离构建与执行；GPU 未参与本轮（`NullDevice` 明确上报 `gpuTimeNs`/`vramBytes` 为 `Unavailable`，不外推为硬件图形结果） |
| 执行 | 1) `cmake -S . -B "%TEMP%\nova-core-33\r2d" -G Ninja -DCMAKE_BUILD_TYPE=Release -DNOVA_BUILD_RENDERER_2D_TESTS=ON && cmake --build "%TEMP%\nova-core-33\r2d" --target nova_renderer_2d_tests nova_renderer_2d_purity_probe -j 8` → exit `0`（70/70 目标）；<br>2) `nova_renderer_2d_tests.exe` → exit `0`（`cases=30 checks=501787 failures=0 failed_cases=0`，含 `DRAW-01..06`、`CAN-01..04`、`BATCH-01..10`、`C10-01` 3 项、`G09-01..06`、`SORT-01`）；<br>3) `nova_renderer_2d_purity_probe.exe` → exit `0`；<br>4) `cl.exe ... core33_probe.cpp ... /link /MAP:core33_probe.map` + `core33_probe.exe` → exit `0`（`cases=4 checks=1419 failures=0 failed_cases=0`，0 泄漏、`PROBE_MAP_STL_CONTAINER_HITS=0`、`dumpbin /IMPORTS` 仅依赖 `KERNEL32.dll`、`VCRUNTIME140.dll` 及 UCRT `api-ms-win-crt-*`） |
| 原始材料 | 仓外日志：`%TEMP%\nova-core-33\r2d\nova_renderer_2d_tests.log`、`%TEMP%\nova-core-33\r2d\nova_renderer_2d_purity_probe.log`、`%TEMP%\nova-core-33\probe\core33_probe.log`、`%TEMP%\nova-core-33\probe\core33_probe.map`。关键实测摘要见下文 §核心验证结果。 |

### 轮次 B：Emscripten wasm32 Release + Headless Chrome 159 WebGL2（`tests/check01_batcher_gpu/`）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-24`；运行号 `run-qfr6mdlh`（由 `tests/check01_batcher_gpu/verify.py` 自动生成）；执行者 `core-33`；目标档：Web（Emscripten wasm32 Release + 真实 Headless Chrome `159.0.8154.113` WebGL2 硬件回读）；关联 `CHECK-01` |
| 构建 | 基线修订 `bc8b5aff6146ce979e1d876dfb49daa336a5bbb1`；隔离工具链 `C:\nv41sdk`（Emscripten `3.1.41-git 71634e036d20209a5d81c2b2171e145b44de1e12`、Ninja `1.13.2`、Pillow `13.0.0`）+ `C:\nv41slang`（Slang `2026.24`、SPIRV-Cross `vulkan-sdk-1.4.363.0`、SPIRV-Tools `v2026.4-0-gef96ed76`）；CMake `4.5.1`；独立仓外输出与缓存 `%TEMP%\nova-core-33\c01`（`EM_CACHE=%TEMP%\nova-core-33\c01\em_cache`）；制品：`check01_batcher_gpu.wasm`（`404,380 B`，SHA-256 `e015e65a4215fa2c9e30509228302b176ae19784d223b9f7c718cfe9046f126e`，链接图 SHA-256 `d4bb627af148fb25e87c6d675e4bc5c58349e71157b4f9f40956d921fa5ce915`）；着色器 `quad2d.slang`（`b9cb546f...`）与 `mesh2d.slang`（`b7f6b2e9...`）均通过 SPIR-V 1.3 验证与 GLSL ES 300 反射 |
| 环境 | Windows x64 桌面开发机；GPU：NVIDIA GeForce RTX 3060 Ti，驱动 `560.94`；浏览器：Headless Chrome `159.0.8154.113`，WebGL 2.0（OpenGL ES 3.0 Chromium），`ANGLE (NVIDIA, NVIDIA GeForce RTX 3060 Ti (0x000024C9) Direct3D11 vs_5_0 ps_5_0, D3D11)`；独立 `--user-data-dir` 与本地 `127.0.0.1` 临时端口；离线实测 |
| 执行 | 1) `python -B -m unittest discover -s tests/check01_batcher_gpu -p "test_*.py" -v` → exit `0`（`Ran 8 tests in 0.003s OK`，门禁反例全部拒载）；<br>2) `python -B tests/check01_batcher_gpu/verify.py --output "%TEMP%\nova-core-33\c01"` → exit `0`（`CHECK-01 PASS: {"gl_initial_vs_restored": {"maxChannel": 0, "pixels": 0}}`）；<br>3) 直接提交 + RenderGraph 录制共拦截 `32` 次真实 WebGL2 绘制（`24` 次硬件 `drawElementsInstanced` 含 Uint16×16 + Uint32×8、`8` 次 `drawArraysInstanced`、`0` 次非实例化 `drawArrays`），`epoch=1 -> 2`，`orderHash=88531c77138bdcf1`，`events=["webglcontextlost","webglcontextrestored"]`，`glError=0`，`live=0 pending=0`（×2），`leaks=0 bytes=0 invalid=0`；10 项硬件绑定/旧代次反例 10/10 拒载且 `submits=0 ringUsed=0` |
| 原始材料 | 仓外归档：`%TEMP%\nova-core-33\c01\test_gate.log`、`%TEMP%\nova-core-33\c01\verify.log`、`%TEMP%\nova-core-33\c01\run-qfr6mdlh\report.json`、`browser.json`、`shaders.json`、`commands.json`、`gl-initial.png`、`gl-restored.png`。 |

### 轮次 C：文档与 ADR-0012 STL 静态门禁

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-24`；运行号 `core33-docs-20261224`；执行者 `core-33` |
| 执行 | `python -B scripts/check_docs.py` → exit `0`（`OK 211 documents, 7 PRDs, 32 ADRs, 7 specs, 45 requirements, 45 scenarios, 45 tasks, 12 experiments, 461 execution units`，零断链、零 ADR-0012 STL 违规，含新增 `reports/core/CORE-33.md`） |

---

## 核心验证结果明细

### 1. 仓外零 STL 探针（`core33_probe.exe`，4 用例 / 1,419 断言 / 0 失败）

| 探针用例 | 覆盖场景与输入 | 实测结果 | 判定 |
| --- | --- | --- | :---: |
| `CORE33-01` | 8-bit 量化 Y 桶碰撞（`100.10f` 与 `100.25f` 同落入桶 `100`，`100.60f` 落入桶 `101`）、端点钳制（`-50f -> 0`、`500f -> 255`）、`SortingLayer` 负层主导、`SourceOrderKey2D` 三级破平（`creationOrder -> componentLocalOrder -> partOrder`）、`SortingDomain2D::BuildPlan(QuantizedYSort)` + `Batcher2D::CompileOrdered` + `SubmitToDevice`，正/反向 `invertY` × 6 组输入置换 | 571/571 通过；全部 6 置换 `OrderHash()` 逐位一致，`UploadInstances()` 与独立参考画序 100% 一致，同桶 4 项 `quantizedSortKey` 相等且破平严格保序，`BreakStats`（`totalBatches=2, breaksByOther=1, mergedDrawCalls=5`）与审计绘制调用 `2` 完全一致 | 通过 |
| `CORE33-02` | ① 相同材质 12 项合并（1 批 / 1 绘制 / `mergedDrawCalls=11`）与异质材质夹心（`77/88/77` 不跨项合并，3 批 / 3 绘制 / `breaksByMaterialParams=2`）；② 交错透明对象 `T0/T1/T0/T1/T0/T1` 在 `K=1` 下 6 批 6 绘制（`breaksByTexture=5`，严禁按纹理重排）、在 `K=2` 下 1 批 1 绘制保序且源 `Graphics2D::Instances()` `texSlot` 保持 `0`；③ `TransparentDepthBackToFront` 混排 Quad + IndexedMesh 全 `3!=6` 排列同序同哈希；④ 4 层嵌套 `PushClipRect`（含 `[300,300,40,40]` 空交集剔除 1 项）逐级 `PopClipRect` 恢复 | 448/448 通过；`AuditNullDevice` 录制的 8 条绘制命令与硬件 `SetScissor` 矩形序列 `[0,0,256,256] -> [10,20,200,180] -> [50,40,100,100] -> [80,60,70,80] (mesh+quad) -> [50,40,100,100] -> [10,20,200,180] -> [0,0,256,256]` 与参考画序逐项一致，`BreakStats`（`totalBatches=8, breaksByScissorClip=5, breaksByPipeline=2, mergedDrawCalls=2`）与实绘 1:1 匹配 | 通过 |
| `CORE33-03` | 单帧组合切换：`TextureSlotsFull`（`K=2` 第 3 纹理）+ `Sampler` + `Material` + `ParamPage`（0→1→2）+ `Clip` + `StencilOrMask` + 5 次 `BlendMode2D` 切换（`Alpha->Additive->Multiply->PremultipliedAlpha->Screen->Opaque`）+ `Pipeline` + 2 次合并；随后验证稳态重编 `0` 堆分配；以及 `UploadChunk`（`4` 项恰好满 vs `5` 项超一项）与 `IndexCapacity`（`2` 网格 8 顶/12 索恰好满 vs `3` 网格超一项） | 200/200 通过；组合帧 `totalBatches=14 == drawCallsEncoded == audit.TotalDraws()`、`breaksByTexture=2`、`breaksByMaterialParams=3`、`breaksByScissorClip=2`、`breaksByBlend=5`、`breaksByPipeline=1`、`breaksByCapacity=0`、`mergedDrawCalls=2`，与 `SummarizeBatchBreakStats(Stats())` 及 14 条 `BreakRecords()` 逐项全等；稳态重编 `batcherAlloc` 分配次数差为 `0`；容量边界 `4->1批/0断`，`5->2批/1断(chunksSubmitted=2)`；网格容量 `2->1批/0断`，`3->2批/1断` | 通过 |
| `CORE33-04` | 注入 `qNaN` / `sNaN` / `+Inf` / `-Inf` 及越界参数至 `ComputeQuantizedSortKey`、`ComputeYSortKey`、`ComposeYSortKey`、`NormalizeSortAxis2D`、`ComputeAxialProjection2D`、`Graphics2D::DrawImage`、`Batcher2D::Compile`（`LocalYSort`、`TransparentDepthBackToFront`、`ExplicitDepthOpaqueFrontToBack`）与 `SortingDomain2D::BuildPlan`（叶与组节点），验证拒载后调用 `SubmitToDevice` 零提交、再在同一实例上运行下一合法帧对照基线 | 200/200 通过；全部非法键返回 `ErrorCode::InvalidArgument`，`Batches().IsEmpty()`、`UploadInstances().IsEmpty()`、`BreakStats().totalBatches==0`、`OrderHash()==0`；故障后 `SubmitToDevice` 立即返回 `ErrorCode::InvalidState`（`submitAttempts=0`、`ringUsed=0`）；下一合法帧在同 `Graphics2D` + `Batcher2D` + `SortingDomain2D` + `NullDevice` 上 `LastOrderHash()`、`UploadInstances()` 逐字节、`BreakStats()` 与 `drawCallsEncoded` 与基线帧完全一致，退出 `ActiveBlocks() == 0` | 通过 |

**实测代码边界观察（非阻断诊断细节）**：
- 在 `CORE33-04` 中实测观测到：`DIAG failed_compile_local_ysort_nan: batches=0 submittedItems=1 sortedIndices=0`。原因为 [batcher2d.cpp](../../engine/rendering/renderer_2d/batcher2d.cpp#L605-L650) 在校验 `sortY` / `zDepth` 之前已执行 `m_stats.submittedItems = itemCount`，而校验失败返回 `InvalidArgument` 时（与 `paramPages->ValidateRead` 失败路径 L622 调用 `Reset()` 不同）未额外清空 `m_stats.submittedItems`（以及冲突 `DrawGroupMode` 路径 L701 的 `m_sortedIndices`）。
- 影响核实：`m_compiled` 保持 `false`，因此 `Prepare()` 与 `SubmitToDevice()` 均严格以 `ErrorCode::InvalidState` 拒绝且零提交；下一合法帧调用 `Compile()` 时首步 `Reset()` 清零全部状态，**对下一合法帧零污染**。如需严格一致，可在后续 `engine/rendering/renderer_2d/` 写权释放后于失败返回前统一调用 `Reset()`。

### 2. 既有套件回归汇总

- `nova_renderer_2d_tests.exe`（MSVC x64 Release）：**30/30 用例、501,787 项检查、0 失败**（其中 `SORT-01` 172 项、`BATCH-10` 121 项、`BATCH-01..09`、`CAN-01..04`、`DRAW-01..06`、`G09-01..06`、`C10-01` 3 项全过）；稳态 `1K/10K/20K/50K` `batcher_allocs=0`、`encoder_allocs=0`；`BATCH-09` `1K` 稳态总帧 `82.80–85.00 us`、`10K` `918.30–1041.90 us`、`20K` `2586.60–3049.10 us`、`50K`（2 chunks）`20924.30–22602.80 us`、`20K K+1`（2,500 批、`2,499` 次 `TextureSlotsFull`）`4592.60–4750.20 us`。
- `tests/check01_batcher_gpu/verify.py`（Chrome 159 WebGL2 + RTX 3060 Ti）：**PASS**，`gl_initial_vs_restored` `maxChannel=0, pixels=0`，直接路径与 RenderGraph 路径均为 `8` 批（`6` 硬件 `DrawIndexed` + `2` 实例 `Draw`，`uploadBytes=860`、`orderHash=88531c77138bdcf1`），`10/10` 硬件绑定与旧代次反例 `rejected=1 submits=0 ringUsed=0`，`test_gate.py` `8/8 OK`。

---

## 分项判定与独立复核

按 [十五项检查](../../docs/engineering/DEFINITION_OF_DONE.md) 逐项记录（本任务为模块级 + WebGL2 硬件专项验证，未越界外推至原生多端或产品放行）：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | :---: | --- |
| 01 功能 | `CORE-33` 排序、合批、裁剪与 `CHECK-01` 硬件绘制 | `core33-msvc-20261224`（30 用例 501,787 项 + `CORE33-01..04` 1,419 项全过）；`run-qfr6mdlh`（WebGL2 8 批 0 像素差） | **通过** | 无（CORE-33 范围内闭环） |
| 02 边界 | 同量化 Y 桶碰撞、空裁剪、`UploadChunk`/`IndexCapacity` 恰好满与 +1、纯度边界 | `core33-msvc-20261224`（`CORE33-01..03`、`nova_renderer_2d_purity_probe` exit 0、`PROBE_MAP_STL_CONTAINER_HITS=0`） | **通过** | 无 |
| 03 错误 | `NaN`/`±Inf`/越界排序键、10 项 WebGL2 绑定与旧代次反例 | `core33-msvc-20261224`（`CORE33-04` 全返回 `InvalidArgument`/`InvalidState`，`submitAttempts=0`）；`run-qfr6mdlh`（10/10 反例 `submits=0 ringUsed=0`） | **通过** | 已记录非阻断诊断注记：失败 `Compile` 后 `Stats().submittedItems` 未即时清零（不影响拒载与下帧） |
| 04 恢复 | 坏键失败后下一合法帧零污染；WebGL2 真实上下文丢失重建恢复 | `core33-msvc-20261224`（`CORE33-04` 下一合法帧哈希与上传流逐字节一致）；`run-qfr6mdlh`（`webglcontextlost -> webglcontextrestored`，`maxChannel=0 pixels=0`） | **通过** | 无 |
| 05 生命周期 | 跨设备代次旧帧/旧缓冲拒载、退出 `live=0 pending=0` | `run-qfr6mdlh`（`epoch=1 -> 2`，4 项旧代次反例 `CrossContext(22)` 拒载，两次会话均 `live=0 pending=0`） | **通过** | 无 |
| 06 内存 | 退出 0 泄漏、稳态编译 0 堆分配、OOM 分配失败后重试 | `core33-msvc-20261224`（`TestAllocator::ActiveBlocks()==0`，`CORE33-03` 稳态 0 分配，`BATCH-01` merge-pair OOM 重试通过）；`run-qfr6mdlh`（`leaks=0 bytes=0 invalid=0`） | **通过** | 本轮未独立运行 WASM ASan/UBSan 档位（由 `soak_2d_lifecycle` / 领域 01 统筹） |
| 07 并发 | `Batcher2D` / `SortingDomain2D` 单线程渲染提交契约 | `core33-msvc-20261224` | **N/A** | `Batcher2D` 与 `SortingDomain2D` 属单线程渲染提交阶段，多线程确定性归并归 CORE-16；待独立复核人确认 N/A 依据 |
| 08 性能 | `BATCH-09` 四档（1K/10K/20K/50K）与 `K+1` 吞吐/稳态零分配记录 | `core33-msvc-20261224`（`nova_renderer_2d_tests.log` 录得 4 档 + `20K K+1` 完整 `TIMING` 与 `renderer_peak_bytes`） | **通过** | 本轮为单机桌面开发档参考样本，不替代 30 分钟真机性能长稳预算判定 |
| 09 跨端 | 同源源码在 Windows x64 MSVC 与 Emscripten wasm32/Chrome WebGL2 行为与顺序一致性 | `core33-msvc-20261224`（MSVC x64）；`run-qfr6mdlh`（Chrome 159 WebGL2 `orderHash=88531c77138bdcf1`） | **未测** | 本轮已覆桌面 MSVC x64 与桌面 Chrome WebGL2；Windows D3D12、Android GLES3/Vulkan、iOS Metal 与移动浏览器真机按 [ADR-0024](../../docs/adr/0024-four-platform-delivery.md) 另行留证 |
| 10 正式集成 | 正式消费者接入核对 | 源码核对 [engine/runtime_2d/renderer_2d.cpp](../../engine/runtime_2d/renderer_2d.cpp)（`worldSortingDomain`、`lastBatchBreakStats`、`RenderFrame`、`QueryLastBatchBreakStats`）及 `runtime_app_render.cpp` | **未测** | 本轮仅核对消费者源码接线并实跑模块测试与 `check01_batcher_gpu`；通过 `Runtime2DApp` 整帧驱动 `QuantizedYSort`/`BreakStats` 归 CORE-40/50 组合帧验证 |
| 11 真实制品 | 真实编译产物、着色器反射与 SHA-256 记录 | `core33-msvc-20261224`（3 份 MSVC 可执行体哈希）；`run-qfr6mdlh`（`check01_batcher_gpu.wasm` 与 2 份 Slang→SPIR-V→GLSL 哈希） | **通过** | 仅覆盖核心测试与 `check01` Web 制品；正式游戏导出包由 C25/AUD-01 独立验证 |
| 12 可观测性 | `BatchBreakStats`、`BreakRecords`、结构化日志与截图留存 | `core33-msvc-20261224`（`CORE33-03` 1:1 校验 + `DIAG` 记录）；`run-qfr6mdlh`（`report.json`、`browser.json`、`gl-{initial,restored}.png`） | **通过** | 无 |
| 13 自动化回归 | 构建与回归命令、退出码、用例数与 `check_docs.py` | `nova_renderer_2d_tests`（30/30）、`purity_probe`（exit 0）、`test_gate.py`（8/8）、`check01/verify.py`（PASS）、`core33_probe`（4/4, 1,419 checks）、`check_docs.py`（exit 0） | **通过** | 未在本次重复运行 `scripts/test_*.py`（因未改动 `scripts/` 或 `docs/` 结构；按需由集成回归统一执行） |
| 14 兼容 | 零 API/ABI 改动，保持 C++20 零 STL 边界（[ADR-0012](../../docs/adr/0012-stl-boundary.md)） | `core33-msvc-20261224`（零源码修改，`PROBE_MAP_STL_CONTAINER_HITS=0`）；`run-qfr6mdlh`（`em++ -H` 与 `llvm-nm -C` 0 违规） | **通过** | 无 |
| 15 独立复核 | 由 `@rev-core-gfx` 独立核对证据、复现命令与 N/A 依据 | 待独立复核人回填 | **未测** | 负责人：`@rev-core-gfx`；复测条件：按本报告命令复跑并核对 `core33_probe`、`nova_renderer_2d_tests` 与 `check01_batcher_gpu` |

### 独立复核栏

- 复核人：待 `@rev-core-gfx` 填写
- 日期：待填写
- 结论 / 分歧 / N/A 确认：待填写
