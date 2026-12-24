# CORE-31 证据记录：RHI 设备与资源代次及 Null 故障注入验证

**结论摘要（基线 `bc8b5af`）**：**Null 故障注入与无头 RHI/RenderCore 契约回归 PASS**（双端一致、ASan/UBSan 活性 LIVE、0 失败、0 泄漏、0 STL 违规）；**真实 GPU 后端（D3D12 / WebGL2 / Android GLES3 / Android Vulkan / iOS Metal）及强制设备丢失重建后的下一有效帧像素回读在 `bc8b5af` 上本轮未运行（Unverified / iOS Blocked）**，严禁以 Null 结论外推 GPU 硬件行为。

- 归属文档：[核心验收 CORE-31](../../docs/engineering/CORE_ACCEPTANCE.md#core-31) · [核心台账](../../specs/core-work.md) · [渲染验收矩阵](../../docs/engineering/RENDERING_ACCEPTANCE.md) · [完成标准](../../docs/engineering/DEFINITION_OF_DONE.md) · [证据模板](../../docs/templates/EVIDENCE.md)

## 任务与预登记

| 项目 | 内容 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) 领域 07（RHI）；主责 `CORE-31` / 原编号 `C07-01`（关联 `TASK-003-01`、`TASK-003-02`、`TASK-009-08`、`WIRE-04`、`G02`、`G03`、`G04`）；需求 [PRD-005、PRD-006](../../docs/product/PRD.md)、`FR-003-01`、`FR-003-02`、`FR-009-08`、`TEST-003-01`、`TEST-003-02`、`TEST-009-08`、实验 `E03`。前次记录：[RHI Wave 1 证据](../../engine/rendering/rhi/evidence.md)、[Null 加固证据](../../tests/harden_rhi_null/evidence.md)、[R32 领域复核](../r32-domains.md)、[R32 交接](../r32-status.md)。 |
| 验收范围 | 本次交付物为只读实跑证据报告 `reports/core/CORE-31.md`（独占写集仅此 1 文件；`engine/rendering/rhi/` 与 `tests/harden_rhi_null/` 处于 2026-12-21 遗留 `Review` 占用，本轮零改动）。正式消费者：`engine/rendering/core/`、`engine/rendering/renderer_2d/`、`engine/runtime_2d/`。本次实测目标与构建档：Windows x64 MSVC (`cl 19.44.35229`, Release) 与 Emscripten `wasm32` (`3.1.41` / Node `v26.13.0`, Release / UBSan / ASan) 下的无头 `NullDevice` RHI 与 RenderCore 模块回归。**排除范围**：本轮未在 `bc8b5af` 上执行任何真实 GPU 后端（D3D12 / WebGL2 / GLES3 / Vulkan / Metal）绘制或像素回读，也不覆盖正式导出游戏制品或真机验证；按[完成标准](../../docs/engineering/DEFINITION_OF_DONE.md)本报告仅证模块级无头契约，不上调领域等级。 |
| 预期 | 1. **提交后延迟完成再销毁与跨代隔离**：在途提交未完成前调用 `Destroy*`/`Retire*` 须使逻辑句柄立即失效（`InvalidHandle`）并延后销毁后端对象；同槽立即复用产生新代次（`gen+1`）后，旧提交完成回调只能 FIFO 回收旧代资源，不得误删或破坏新代资源；错 `epoch` 完成令牌与跨代设备回调（`DeferredDeletionQueue::CollectCompleted`、`UploadRing::CollectCompleted`、`IsComplete`、`ResetResourceTablesForNewEpoch` 后的旧代 `Rollback`）必须零回收、零副作用；16 位代次耗尽（`65,535`）后槽位永久隔离不回绕。<br>2. **强制设备丢失与重建**：`SimulateDeviceLost` 须全量锁死创建/写入/销毁/提交/等待并返回 `DeviceLost`，将挂起退役转为已放弃；首次重建遇 OOM 失败时须无泄漏且可重试；重建后新设备获得新 `epoch`，对旧设备句柄及命令缓冲返回 `CrossContext`，并能完成重建后的首个有效提交与 `WaitIdle`。<br>3. **下一有效帧像素回读边界**：`NullDevice` 不含光栅化与帧缓冲像素回读（参见[渲染验收 §5](../../docs/engineering/RENDERING_ACCEPTANCE.md)），仅能验证控制面重建后首帧提交；真实像素回读须由对应 GPU 后端实跑举证并单列。<br>4. **工程纯度与零泄漏**：ADR-0012 零 STL、公共头独立编译、依赖闭包及私桥 `#include` 负例拒载、`NOVA_SHIPPING=1` 零 `NullDevice/ForTest` 符号、双端归一化输出及三档指纹哈希一致、0 内存泄漏、Emscripten WASM UBSan/ASan 活性自检 `LIVE`、`scripts/check_docs.py` 退出 `0`。 |
| 输入 | 固定代码基线 `bc8b5aff6146ce979e1d876dfb49daa336a5bbb1`（工作区干净，零源码修改）；套件 1：[engine/rendering/rhi/verify.py](../../engine/rendering/rhi/verify.py) 驱动 `nova_rhi_tests`（47 组用例）与 `nova_render_core_tests`（14 组用例）；套件 2：[tests/harden_rhi_null/verify.py](../../tests/harden_rhi_null/verify.py) 驱动 [harden_rhi_null.cpp](../../tests/harden_rhi_null/harden_rhi_null.cpp)（11 组用例，含固定种子 `XorShift64 = 0x20261215A11CE501` 的 120 步区间预言机与 65,535 轮代次耗尽测试）。 |

## 运行与复测

两次执行均在干净工作区基线 `bc8b5af` 下使用 `D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat` + `C:\nv41sdk\env.ps1` 环境，全部编译产物与日志严格隔离于仓外 `%TEMP%\nova-core-31\`，未向仓库写入任何构建或临时文件。

### 运行 1：`RUN-CORE31-RHI-20261224`（RHI + RenderCore 双端契约、纯度与头文件闭包）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-24`；运行号 `RUN-CORE31-RHI-20261224`；执行者 `core-31`（Claim owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；设备行 `Windows x64 无头开发主机（Null RHI）`；前次参考 `engine/rendering/rhi/evidence.md`（2026-12-15）。 |
| 构建 | 源码修订 `bc8b5aff6146ce979e1d876dfb49daa336a5bbb1`（无源码补丁）；工具链 MSVC `cl 19.44.35229` (x64, `/std:c++20 /W4 /WX /GR- /EHs-c- /permissive- /O2`, `MultiThreaded`)、Emscripten `emcc/em++ 3.1.41-git (71634e036d20209a5d81c2b2171e145b44de1e12)` (`-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti`)、CMake `4.5.1`、Ninja `1.13.2`、Node `v26.13.0`、Python `3.14.6`；`EM_CACHE=C:\nv41sdk\emsdk\install\emscripten\cache`；目标架构 Windows x64 + wasm32。 |
| 环境 | Microsoft Windows 10 专业版 `10.0.19045`；本机 GPU `NVIDIA GeForce RTX 3060 Ti`（驱动 `32.0.15.6094`，本运行为无头 `NullDevice`，**未调用 GPU**）；离线条件：完全离线；测量范围：RHI 核与 RenderCore 无头正确性、双端一致、头文件闭包与链接纯度。 |
| 执行 | 命令：`python -B engine/rendering/rhi/verify.py --output "$env:TEMP\nova-core-31\rhi"`；退出码 **`0`**（`RESULT PASS`）。<br>- `nova_rhi_tests`：Native MSVC x64 与 Emscripten wasm32 均通过 **`47` 用例、`6,118` 检查、`0` 失败**，含 `NULL-09`（1,126）、`NULL-10`（588）、`NULL-11`（335）、`NULL-12`（2,323），归一化 stdout 逐行一致。<br>- `nova_render_core_tests`：双端均通过 **`14` 用例、`707` 检查、`0` 失败**，归一化 stdout 逐行一致。<br>- 头文件与闭包：`40` 个 RHI 公共头 + `7` 个 core 公共头全部通过 `cl /Zs /WX` 独编；`em++` 联合头检查通过；`rhi_dependency_closure` 与 `core_dependency_closure` 通过；负例（向 `rhi_types.hpp` 副本注入 `#include "vulkan/vulkan.h"`）按预期以退出码 **`2`** 拒载并输出 `vulkan` 诊断。<br>- 链接与导入纯度：Native `nova_rhi_purity_probe.exe` 与 `nova_render_core_purity_probe.exe` 仅导入 `['KERNEL32.dll']`，链接映射仅引用 4 个库（`LIBCMT.lib`, `libucrt.lib`, `libvcruntime.lib`, `nova_rhi.lib` / `nova_render_core.lib`）；WASM map/JS 0 禁用库命中；源码 include 扫描 0 违规。<br>- 文档与 STL 门禁：`scripts/check_docs.py` 退出码 **`0`**（`OK 211 documents, 7 PRDs, 32 ADRs, 7 specs, 45 requirements, 45 scenarios, 45 tasks, 12 experiments, 461 execution units`）。 |
| 原始材料 | 仓外输出根：`%TEMP%\nova-core-31\rhi\`，含 `verification_summary.json`、`native_rhi_tests.txt`、`wasm_rhi_tests.txt`、`native_render_core_tests.txt`、`wasm_render_core_tests.txt` 及 `logs/*.log`。 |

### 运行 2：`RUN-CORE31-HARDEN-20261224`（NullDevice 故障注入、代次与消毒三档回归）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-24`；运行号 `RUN-CORE31-HARDEN-20261224`；执行者 `core-31`；设备行 `Emscripten wasm32 / Node v26.13.0（无头 Null RHI）`；前次参考 `tests/harden_rhi_null/evidence.md`。 |
| 构建 | 源码修订 `bc8b5aff6146ce979e1d876dfb49daa336a5bbb1`；构建模式 `cmake_ninja`（`emcmake cmake -G Ninja`）；三档配置：`wasm`（Release `-O2 -sSTACK_OVERFLOW_CHECK=2`）、`wasm_undefined`（RelWithDebInfo `-fsanitize=undefined -fno-sanitize-recover=all`）、`wasm_address`（RelWithDebInfo `-fsanitize=address -fno-sanitize-recover=all`）；另行编译 `NOVA_SHIPPING=1` 纯度探针。 |
| 环境 | 同运行 1 主机；Emscripten `3.1.41-git` + Node `v26.13.0`；无头 CPU 执行（**未使用 GPU**）；测量范围：未初始化读拒载、格式矩阵、11 类资源销毁与反 ABA、延迟回收队列与设备丢失重建、ASan/UBSan 内存安全与 Shipping 剥离。 |
| 执行 | 命令：`python -B tests/harden_rhi_null/verify.py --output "$env:TEMP\nova-core-31\harden_rhi_null"`；退出码 **`0`**（`RESULT PASS`）。<br>- 源码 ADR-0012 零 STL 检查通过；`llvm-nm` 检查 `harden_rhi_null.cpp.o` 报告 `stl_symbol_hits = 0`。<br>- `NOVA_SHIPPING=1` 探针通过（`shipping_forbidden_hits = 0`，0 `NullDevice` / `ForTest` 符号）。<br>- 消毒器活性自检（`sanitizer_probe.cpp`）：`emscripten_wasm32 undefined` **`LIVE`**（`defect_exit=1`, `clean_exit=0`, 命中 `runtime error: signed integer overflow`）；`emscripten_wasm32 address` **`LIVE`**（`defect_exit=1`, `clean_exit=0`, 命中 `ERROR: AddressSanitizer: heap-buffer-overflow`）。<br>- 三档执行结果完全一致（`cross_target_parity = IDENTICAL`）：<br>  - `wasm`（0.242s）：`11` 用例、`2,166` 检查、`0` 失败、`780/780` 分配/释放、`0` 泄漏，WASM 导入仅 `['__handle_stack_overflow', 'emscripten_memcpy_big', 'emscripten_resize_heap', 'fd_write']`，`.map` 0 禁用引用。<br>  - `wasm_undefined`（0.091s）：`11` 用例、`2,166` 检查、`0` 失败、`780/780` 分配/释放、`0` 泄漏，`.map` 0 禁用引用。<br>  - `wasm_address`（0.258s）：`11` 用例、`2,166` 检查、`0` 失败、`780/780` 分配/释放、`0` 泄漏，`.map` 0 禁用引用。<br>- 三档一致摘要哈希：`uninit_hash=aa267151f1588d19`、`format_hash=579d148f412e2f94`、`handle_hash=5f264460de02bfbf`、`defer_hash=c7b6b820629ace66`、`overall_hash=660e885c8178991f`。 |
| 原始材料 | 仓外输出根：`%TEMP%\nova-core-31\harden_rhi_null\`，含 `verification_summary.json`、`sanitizer_selfcheck.json`、`commands.log`、`shipping_probe/shipping_probe.map` 及三档 `build_*/harden_rhi_null.map`。 |

### `tests/harden_rhi_null` 分项用例明细（三档全通过，合计 11 用例 / 2,166 检查）

| 领域 | 用例名 | 检查数 | 失败数 | 状态 |
| --- | --- | ---: | ---: | --- |
| UNINIT | `UNINIT_01_buffer_intervals_and_oracle` | 487 | 0 | PASS |
| UNINIT | `UNINIT_02_texture_subresources_discard_and_rollback` | 87 | 0 | PASS |
| FORMAT | `FORMAT_01_pass_and_pipeline_mismatch_matrix` | 138 | 0 | PASS |
| FORMAT | `FORMAT_02_descriptor_creation_and_boundary_guards` | 82 | 0 | PASS |
| HANDLE | `HANDLE_01_all_eleven_kinds_and_dependency_guards` | 60 | 0 | PASS |
| HANDLE | `HANDLE_02_anti_aba_cross_device_and_mid_flight_destroy` | 455 | 0 | PASS |
| DEFER | `DEFER_01_multi_submission_fifo_and_slot_reuse` | 43 | 0 | PASS |
| DEFER | `DEFER_02_queue_bounds_compaction_saturation_and_upload_ring` | 315 | 0 | PASS |
| DEFER | `DEFER_03_cross_thread_release_owner_and_teardown_leak` | 27 | 0 | PASS |
| DEFER | `DEFER_04_c07_lifecycle_partial_fail_gen_exhaust_and_retry` | 207 | 0 | PASS |
| DEFER | `DEFER_05_g02_budgeted_tables_backend_isolation_sampler_and_pipeline` | 265 | 0 | PASS |

## CORE-31 专项核验明细

### 1. 提交后延迟完成再销毁与旧设备/旧代次回调隔离

| 核验点 | 实现机制定位 | 本轮实跑用例与检查数 | 实际观测结果 |
| --- | --- | --- | --- |
| 64 位代次句柄与防回绕 | [handles.hpp](../../engine/rendering/rhi/device/handles.hpp)（24b epoch + 16b gen + 24b index）与 [resource_table.hpp](../../engine/rendering/rhi/device/resource_table.hpp)（`kHandleGenerationMask=65535` 永久隔离 `quarantined`） | `DEV-05`（28）、`HANDLE_02`（455）、`DEFER_04` §5（207 中） | 同槽 64 轮销毁重建后 gen 1..64 全拒（`InvalidHandle`）且 gen 65 完好；循环至 gen 65,535 后槽 0 永久隔离，下次分配落槽 1 gen 1，旧句柄不可复活。 |
| 在途销毁与同槽复用期间延迟完成 | [deferred_deletion.cpp](../../engine/rendering/rhi/resources/deferred_deletion.cpp) + [device_base.hpp](../../engine/rendering/rhi/device/device_base.hpp) + `BackendObjectTable` | `GPU-08`（45）、`DEFER_01`（43）、`DEFER_05` §2（265 中）、`DEV-07`（60） | T1/T2/T3 在途期间销毁 `r1a` 后立即在槽 0 创建 gen 2 `reused`（`DetachToRetired` 0 分配将旧原生对象按 `backendId` 移入退休桶）；T1 完成后仅按 FIFO 回收 `r1a`/`r1b` 各一次，gen 2 `reused`（及 `BackendObjectTable` 中的 `bufB`）完整存活、销毁计数为 0；重复 `Poll()`/`CollectGarbage()`/`Take()` 零二次释放。 |
| 旧设备 / 错 `epoch` 回调隔离 | `DeferredDeletionQueue::CollectCompleted` 校验 `retireAfter.epoch == completed.epoch`；`UploadRing::CollectCompleted` 校验 `epoch`；`DeviceBase::IsComplete` 与 `ResetResourceTablesForNewEpoch` | `GPU-06`（42）、`GPU-07`（27）、`GPU-08`（45）、`DEFER_02`（315）、`NULL-12` `ExerciseReferenceCounts`（2,323 中） | 传入错误 `epoch` 完成令牌 `{99, 2}` / `{999, 2}` 对延迟删除队列与上传环均返回 `0` 回收；`ReferenceTestDevice::LoseEpoch()` 切到新代后重投旧代 `Rollback(old)` 回调，新代 `fresh` 绑定引用计数维持 `2` 不被错误扣减或释放。 |
| 延迟队列满载事务性与跨线程释放 | `NullDevice` 256 槽有界延迟队列、`Retire*` 转移语义与 `DeviceReleaseOwner` | `DEFER_02`（315）、`DEFER_03`（27）、`DEV-06`（27）、`NULL-09`（1,126）、`NULL-10`（588）、`NULL-11`（335）、`NULL-12`（2,323） | 256 槽满时第 257 次 `Destroy*` 返回 `OutOfCapacity` 且原对象保持存活可查；`RetireTexture`/`RetireOffscreenTexture`/`RetireBuffer` 满载下拒绝滞后录制/上传并在排空后按令牌序回收；工作线程末次释放转入宿主队列，非宿主线程 `FlushOwnerThread` 拒载返回 `0`；带在途提交与挂起退役析构设备泄漏 0 字节。 |

### 2. 强制设备丢失、重建失败重试与下一有效帧

| 核验点 | 本轮实跑用例与检查数 | 实际观测结果 | 边界说明 |
| --- | --- | --- | --- |
| 强制设备丢失全操作锁死 | `SURFACE-01`（47）、`HANDLE_02` §4（455 中）、`NULL-09`/`NULL-12`（`lose=true` 分支） | `SimulateDeviceLost(ErrorCode::DeviceLost)` 后 `IsLost()==true`；`CreateBuffer`、`WriteBuffer`、`DestroyBuffer`、`WaitIdle`、`Submit`、`RetireBuffer` 全部返回 `DeviceLost`；已完成令牌 `IsComplete` 转为 `false`；挂起纹理/视图退役转为 `abandonedTextures=1, abandonedViews=1, reclaimedTextures=0, reclaimedViews=0`。 | 属 Null 控制面注入验证。 |
| 重建首败（OOM）再重试 + 新代隔离 + 首帧提交 | `DEFER_04` §7（207 中）、`SURFACE-01`（47）、`BIND-05`（30）、`CORE-01`（43） | 丢失后注入 OOM 使首次重建返回 `OutOfMemory` 且 0 泄漏；撤除故障后重试重建获得 `newEpoch != lostEpoch`，旧设备句柄查询/提交/管线缓存均返回 `CrossContext`；新设备完成重建后首个有效提交（`token.value == 1`, `token.epoch == rebuilt->GetEpoch()`）并 `WaitIdle()` 成功、0 泄漏。 | **控制面已验；Null 无光栅化与帧缓冲像素内存，无法执行像素回读**。真实下一有效帧像素回读须由下方各 GPU 后端实跑补证。 |

### 3. Null 故障注入 vs 真实图形后端覆盖分列（严格禁止外推）

> **原则**：按[项目原则](../../docs/CONSTITUTION.md)、[四平台交付 ADR-0024](../../docs/adr/0024-four-platform-delivery.md) 及[渲染验收 §3、§5](../../docs/engineering/RENDERING_ACCEPTANCE.md)，下表严格区分本轮 `bc8b5af` 的 Null 实跑结果与五大真实图形后端状态；历史旧修订记录仅供参考定位，**不计入 `bc8b5af` 的通过证据**，且 **Null 通过绝不代表 GPU 硬件已验证**。

| 后端 / 目标 | `bc8b5af` 本轮状态 | 仓内验证入口 | 本轮实测 / 历史基线边界与缺口 |
| --- | --- | --- | --- |
| **Null（CPU 故障注入 / 无头控制面）** | **已验证（PASS）** | [engine/rendering/rhi/verify.py](../../engine/rendering/rhi/verify.py)、[tests/harden_rhi_null/verify.py](../../tests/harden_rhi_null/verify.py) | 本轮 `RUN-CORE31-RHI-20261224` + `RUN-CORE31-HARDEN-20261224` 全绿（MSVC x64 + Emscripten wasm32 Release/UBSan/ASan，0 失败、0 泄漏）。**不含像素回读与真实驱动同步**，严禁外推至任何 GPU 后端。 |
| **WebGL2（Web 桌面 / 移动浏览器）** | **未测（Unverified on `bc8b5af`）** | [tests/rhi/verify.py](../../tests/rhi/verify.py)（`CONF-01..05` 含真 `WEBGL_lose_context` 与 `recovery_pre`/`recovery_post` SHA-256 回读）、[engine/rendering/rhi/backends/webgl2/verify.py](../../engine/rendering/rhi/backends/webgl2/verify.py) | 本轮未启动 Chrome 执行真实 WebGL2 绘制/丢失回读。历史证据见 [tests/rhi/evidence.md](../../tests/rhi/evidence.md)（2026-12-15）、[webgl2/evidence.md](../../engine/rendering/rhi/backends/webgl2/evidence.md) 与 [R32 交接](../r32-status.md)（`7a737b2`），均早于 `bc8b5af`，需在 `bc8b5af` 或合入后同版复跑。 |
| **Windows Direct3D 12** | **未测（Unverified on `bc8b5af`）** | [tests/rhi_d3d12/run_d3d12_hardening.py](../../tests/rhi_d3d12/run_d3d12_hardening.py)（含 `DXGI_ERROR_DEVICE_REMOVED` / `DEVICE_RESET`、Debug Layer / GBV / DRED 与重建首帧回读） | 本轮未运行真实 D3D12 GPU 用例。历史 [R32 领域复核](../r32-domains.md)（`7a737b2`）曾记录逻辑设备移除重绘通过，但指出 GBV 曾受调试层阻塞且缺硬件故障 DRED；另有 `high20-rhi` 2026-12-20 遗留 `Review` 记录（基线 `d7763f4`），均未在 `bc8b5af` 复验。 |
| **Android GLES3** | **未测（Unverified on `bc8b5af`）** | [tests/rhi_gles3/verify.py](../../tests/rhi_gles3/verify.py)（宿主契约 + NDK 双 ABI `.so` 探针）及真机打包实跑 | 本轮未执行 NDK 交叉编译探针与真机 `EGL_CONTEXT_LOST` / 表面恢复验证。历史记录见 [tests/rhi_gles3/evidence.md](../../tests/rhi_gles3/evidence.md)（2026-12-15）与 [R32 交接](../r32-status.md)（红米 K20 Pro 5 次 HOME 恢复，非 `bc8b5af`）。 |
| **Android Vulkan（1.1 Classic & 1.3 Enhanced）** | **未测（Unverified on `bc8b5af`）** | [tests/vulkan_android/verify.py](../../tests/vulkan_android/verify.py)、`engine/rendering/rhi/backends/vulkan/test_vulkan_requirements.cpp` 与真机实跑 | 本轮未运行离线选路单测、NDK 探针及真机验证层回读。历史记录见 [tests/vulkan_android/evidence.md](../../tests/vulkan_android/evidence.md) 与 [R32 交接](../r32-status.md)（红米 Vulkan 1.1 验证层 0 错 0 警与 5 次恢复）；按 [ADR-0028](../../docs/adr/0028-android-vulkan11.md)，**Vulkan 1.3 增强路径仍缺具备相应能力的真机实证**。 |
| **iOS Metal** | **阻塞（Blocked on Windows host）** | [metal_epoch.hpp](../../engine/rendering/rhi/backends/metal/metal_epoch.hpp)（`EpochRestore`）、`engine/rendering/rhi/backends/metal/tests/` 及 Mac Xcode 27+ 真机实跑 | Windows 宿主机无 macOS / Xcode 27+ / Apple3+ 物理设备，无法编译或运行原生 Metal 与真机回读（遵循 [ADR-0031](../../docs/adr/0031-ios-metal-baseline.md)）。历史仅见 Mac 提交 `0a2a66f` 的 [iPhone 12 记录](../ios-N03-device.md)，与 `bc8b5af` 不同源。 |

### 4. 遗留占锁与 Wave 13 待交接增量说明

1. **遗留 `Review` 占锁**：`engine/rendering/rhi/` 与 `tests/harden_rhi_null/` 目前由 2026-12-21 遗留登记持有（含 `high20-rhi: C07-1220-clear`、`high20-lead: C07-1220-rhi, C26-1221-link-columns` 等），本轮严格遵守写集约束，未修改上述路径下任何文件。
2. **Wave 13 暂存分支 `wave13/rhi-leak-attrib`（`6f4ff7ea9625c415ad446f45ff1d756579529bbc`）**：该提交（`feat(rhi): add zero-STL C07 resource leak ledger and deferred backpressure diagnostics`，涉及 `device_base.{hpp,cpp}`、`deferred_deletion.{hpp,cpp}`、`test_resources.cpp`，共 5 文件 `+1103/-15`）新增了零 STL 的分类型资源泄漏账本（`RhiResourceCategory`、`QueryResourceLedger()`、`FormatLeakSummary()`）及延迟删除队列背压诊断与强制排空接口（`IsDeferredQueueBackpressured()`、`ForceDrainDeferredDeletions()`、`ForceDrainOldestDeferredDeletions()`）。**该分支尚未合入当前基线 `bc8b5af`**，正等待上述遗留 `Review` 占锁显式交接后再合入；合入后须在合并修订上重跑 `engine/rendering/rhi/verify.py` 与 `tests/harden_rhi_null/verify.py` 补证。

## 分项判定与独立复核

按[完成标准 15 项检查](../../docs/engineering/DEFINITION_OF_DONE.md)逐项判定如下（仅明确实跑通过的项标通过，缺失真实 GPU / 集成 / 真机证据项如实记未测或阻塞）：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | --- | --- |
| 01 功能 | [CORE-31](../../docs/engineering/CORE_ACCEPTANCE.md#core-31)、`DEV-01..07`、`GPU-01..08`、`BIND-01..05`、`CMD-01..06`、`SYNC-01..06`、`NULL-01..12` | `RUN-CORE31-RHI-20261224`（RHI 47/47 6,118 检查 + Core 14/14 707 检查）；`RUN-CORE31-HARDEN-20261224`（11/11 2,166 检查） | 通过（Null 范围） | 真实 GPU 后端功能与像素回读见 09/10/11；需各端负责人在 `bc8b5af` 后补测。 |
| 02 边界 | 64 轮反 ABA、gen 65,535 隔离、256 槽满载+第 257 项、65/130 活跃 `BindGroup`、公共头独编与私桥负例 | `RUN-CORE31-RHI-20261224`（40+7 头独编、负例 `#include "vulkan/vulkan.h"` exit 2）；`RUN-CORE31-HARDEN-20261224`（`HANDLE_02`、`DEFER_02`、`DEFER_04`、`DEFER_05`） | 通过 | 无（Null 范围）；Wave 13 `6f4ff7e` 合入后需复测背压阈值边界。 |
| 03 错误 | 无效句柄、跨代 `CrossContext`、设备/表面丢失、未初始化读、格式不匹配、预检零写零提交 | `RUN-CORE31-RHI-20261224`（`NULL-04`、`NULL-05`、`NULL-09..12`）；`RUN-CORE31-HARDEN-20261224`（`UNINIT_01..02`、`FORMAT_01..02`、`HANDLE_01..02`） | 通过 | 无（Null 范围）；真实后端驱动错误码映射待各后端实跑复核。 |
| 04 恢复 | 提交失败/部分失败回滚、强制设备丢失后重建首败（OOM）再重试、恢复后下一有效帧回读 | `RUN-CORE31-RHI-20261224`（`NULL-02`、`NULL-07`、`NULL-08`、`SURFACE-01`）；`RUN-CORE31-HARDEN-20261224`（`DEFER_04` §3/§7） | 未测（真实 GPU 回读缺证；Null 控制面通过） | Null 已证控制面恢复与重建后首个有效提交，但无像素回读；需在 `bc8b5af` 重跑 WebGL2 (`tests/rhi/verify.py`)、D3D12 (`run_d3d12_hardening.py`)、Android/iOS 真机补齐重建后像素回读。 |
| 05 生命周期 | 提交后延迟完成再销毁、同槽复用隔离、旧代/错 epoch 回调零误杀、跨线程归还、退出零残留 | `RUN-CORE31-RHI-20261224`（`DEV-05..07`、`GPU-08`、`NULL-09..12`）；`RUN-CORE31-HARDEN-20261224`（`DEFER_01..05`） | 通过（Null 范围） | 真实 GPU 围栏（`glFenceSync`/D3D12 Fence/VkFence/Metal completion handler）实测待各后端复跑。 |
| 06 内存 | 0 泄漏、OOM 逐次注入全量回收、`FinishInto`/`DetachToRetired` 稳态 0 分配、WASM ASan/UBSan 活性 LIVE | `RUN-CORE31-RHI-20261224`（全用例 `ActiveBlocks()==0`）；`RUN-CORE31-HARDEN-20261224`（`780/780` 分配归还、0 泄漏、WASM ASan/UBSan LIVE） | 通过（WASM 消毒 + 跟踪分配器） | 原生 MSVC ASan 未纳入当前 `verify.py`；GPU 显存驻留需真实后端另测。 |
| 07 并发 | `DeviceReleaseOwner` 跨线程移交与非宿主线程拒载；多线程真实提交 | `RUN-CORE31-RHI-20261224`（`DEV-06`）；`RUN-CORE31-HARDEN-20261224`（`DEFER_03`） | 未测（仅单线程逻辑模拟） | 当前两套测试均为单线程模拟线程 ID 交接，未执行真实 OS 多线程并发提交/销毁压测。 |
| 08 性能 | 预设负载下 GPU/提交耗时分布与预算对照 | 仅记录 `harden_rhi_null` 执行耗时（0.242s/0.091s/0.258s）与 `FinishInto`/`DetachToRetired` 0 分配断言 | 未测 | 本轮未采集真实 GPU 提交/呈帧耗时基准；需各后端专属性能测试补测。 |
| 09 跨端 | 同源双端一致与四平台真实后端分列对照 | `RUN-CORE31-RHI-20261224`（MSVC x64 vs Emscripten wasm32 输出逐行一致）；`RUN-CORE31-HARDEN-20261224`（三档哈希 `660e885c8178991f` 一致） | 未测 / 阻塞（无头双端通过；真后端未测、iOS 阻塞） | WebGL2、D3D12、Android GLES3/Vulkan 1.1 & 1.3 在 `bc8b5af` 未测；iOS Metal 在 Windows 主机阻塞，需 Mac Xcode 27+ 真机复验。 |
| 10 正式集成 | 正式消费链（RenderCore / Renderer2D / Runtime2D / 导出宿主）验证 | `RUN-CORE31-RHI-20261224` 含 `nova_render_core_tests`（14/14, 707 检查） | 未测（仅模块与直接消费者 RenderCore，未跑 Runtime2D/宿主） | 本报告仅证明模块级 RHI + RenderCore 契约；完整消费链需结合 CORE-32、CORE-35、CORE-40 及 `engine/runtime_2d/verify.py` 实跑。 |
| 11 真实制品 | Windows / Android / iOS / Web 正式导出制品同版运行 | 本轮仅构建仓外模块测试二进制与纯度探针 | 未测 | 由各平台导出与 N04 同源复核补证。 |
| 12 可观测性 | 运行号、首错定位、日志与摘要归档、缺测诚实标明 | `%TEMP%\nova-core-31\{rhi,harden_rhi_null}\verification_summary.json`、`commands.log`、`sanitizer_selfcheck.json` | 通过 | Wave 13 `6f4ff7e` 资源泄漏账本与背压诊断待遗留占锁交接后合入。 |
| 13 自动化回归 | 两套模块验证器 + `scripts/check_docs.py` + `scripts/test_*.py` | `engine/rendering/rhi/verify.py` exit `0`；`tests/harden_rhi_null/verify.py` exit `0`；`scripts/check_docs.py` exit `0`（211 文档 0 STL 违规）；`python -B -m unittest discover -s scripts -p "test_*.py"` exit `0`（122/122 通过）；44/44 报告相对链接核验通过 | 通过 | 无（Null 范围 + 仓内文档与脚本门禁）。 |
| 14 兼容 | ABI 布局、版本化 `PipelineProgramDesc` v1、`GraphicsProfile` 拒载、`NOVA_SHIPPING=1` 隔离 | `RUN-CORE31-RHI-20261224`（`RHI_ABI handle_bytes=8 variant_reference_size=16`、`N00-G02`）；`RUN-CORE31-HARDEN-20261224`（`DEFER_05` §6、`shipping_forbidden_hits=0`） | 通过 | 只读验收未修改公共 API/ABI。 |
| 15 独立复核 | 独立复核人核对写集、报告口径并在独立仓外目录复跑 | 待 `@rev-core-gfx` 独立复核 | 未测（待复核） | 复核人：`@rev-core-gfx`；复测条件：在独立 `%TEMP%\nova-rev-gfx-*` 重跑两套验证脚本并核对 `git status`、写集及 Null vs 真实后端口径。 |

### 独立复核栏

- **状态**：待 `@rev-core-gfx` 复核签署。
- **独立复现命令**（在仓库根以 PowerShell 5.1 加载 `vcvars64.bat` + `C:\nv41sdk\env.ps1` 后执行）：
  ```powershell
  python -B engine/rendering/rhi/verify.py --output "$env:TEMP\nova-rev-gfx-core31\rhi"
  python -B tests/harden_rhi_null/verify.py --output "$env:TEMP\nova-rev-gfx-core31\harden_rhi_null"
  python -B scripts/check_docs.py
  ```

## Round 5 增量记录：`RUN-CORE31-R5-DEFERRED-LEDGER-20261224`

- **基线与写集**：基线 `670cb16`；执行者 `r5-core31-rhi`（Claim owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；独占修改 4 个文件：[deferred_deletion.hpp](../../engine/rendering/rhi/resources/deferred_deletion.hpp)、[deferred_deletion.cpp](../../engine/rendering/rhi/resources/deferred_deletion.cpp)、[test_commands.cpp](../../engine/rendering/rhi/tests/test_commands.cpp)、`reports/core/CORE-31.md`。未改动仍处于遗留占锁状态的 `device_base.{hpp,cpp}` 与 `test_resources.cpp`（该侧 `DeviceBase::QueryResourceLedger()` 接线仍待遗留占锁交接）。
- **落地内容**：
  1. 在 `deferred_deletion.{hpp,cpp}` 落地零 STL、零堆分配的资源分类账本类型与 Shipping 安全有界摘要：`RhiResourceCategory`（9 正式分类 + `Count`）、`kRhiResourceCategoryCount`、`RhiResourceCategoryName`、`TryResourceKindToCategory`、`RhiResourceCategoryStats`、`RhiResourceLedgerSnapshot`（`At()`、`HasLeaks()`）、`FormatResourceLeakSummary(snapshot, outBuf, cap)`。
  2. 为 `DeletionRecord` 与 `DeferredDeletionQueue::Enqueue` 增加向后兼容的默认参数 `byteSize = 0`，并在 `DeferredDeletionQueue` 落地 O(1) 分类待回收统计与背压诊断/强制排空接口：`ForceDrain`、`ForceDrainOldest`、`PendingBytes`、`PendingCountForCategory`、`PendingBytesForCategory`、`PeakDepth`、`ForcedDrainCount`、`EnqueueRejectCount`、`UtilizationPercent`、`IsBackpressured`。
  3. 在 `test_commands.cpp` 新增零 STL 回归用例 `DEF-01`（61 检查：分类映射、待回收计数/字节、未映射类型隔离、满载拒载计数、错 epoch 隔离、部分/全量 FIFO 强制排空、0 分配压实、峰值持久化与 `Reset`）与 `DEF-02`（37 检查：`At()`/`HasLeaks()`、空/0/1 字节及多档小容量带 `0x3F` 哨兵截断安全、`UINT64_MAX` 格式化、0 分配、0 泄漏）。
- **仓外实测结果**（`vcvars64.bat` + `C:\nv41sdk\env.ps1`，输出隔离于 `%TEMP%\nova-r5-core31\`）：
  1. `python -B engine/rendering/rhi/verify.py --output "$env:TEMP\nova-r5-core31\rhi"`：退出码 **`0`**（`RESULT PASS`）。
     - `nova_rhi_tests`：Native MSVC x64 与 Emscripten wasm32 均为 **`49` 用例、`6,216` 检查、`0` 失败**（相对 `bc8b5af` 新增 `DEF-01` 61 检查 + `DEF-02` 37 检查，共 `+2` 用例 / `+98` 检查），归一化 stdout 逐字节一致，全用例 `ActiveBlocks()==0`。
     - `nova_render_core_tests`：双端均为 **`14` 用例、`707` 检查、`0` 失败**，归一化 stdout 一致。
     - 头文件与纯度：`40` RHI + `7` core 公共头 `cl /Zs /WX` 独编全部通过；`em++` 联合头检查通过；依赖闭包与私桥 `#include` 负例（exit 2）通过；Native 导入仅 `['KERNEL32.dll']`、链接映射 4 库、WASM 0 禁用匹配、源码 include 扫描 0 违规。
  2. `python -B tests/harden_rhi_null/verify.py --output "$env:TEMP\nova-r5-core31\harden_rhi_null"`：退出码 **`0`**。`NOVA_SHIPPING=1` 探针通过（0 `NullDevice/ForTest` 符号）；UBSan/ASan 活性均为 `LIVE`；三档（`wasm` / `wasm_undefined` / `wasm_address`）均为 **`11` 用例、`2,166` 检查、`0` 泄漏、`780/780` 分配归还**，三档指纹 `overall_hash=660e885c8178991f` 一致。
  3. `python -B scripts/check_docs.py`：退出码 **`0`**（0 STL 违规、0 断链）。
- **边界声明**：本增量仅证 RHI 延迟删除队列/账本模块级双端无头契约，不改变真实 GPU 后端未测 / iOS 阻塞口径。待 `@rev-r5-b` 独立复核。
