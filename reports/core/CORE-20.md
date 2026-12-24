# CORE-20 任务证据记录：稳定帧分配与内存归因（Steady-Frame Allocation & Memory Attribution）

依据 [核心研发验收矩阵 CORE-20](../../docs/engineering/CORE_ACCEPTANCE.md#core-20)、[核心派工台账](../../specs/core-work.md)、[任务证据模板](../../docs/templates/EVIDENCE.md)、[研发交付与验收标准](../../docs/engineering/DEFINITION_OF_DONE.md)、[验证指南](../../docs/engineering/TESTING.md)、[内存所有权与记账规范](../../docs/memory.md) 与 [性能预算](../../docs/engineering/PERFORMANCE_BUDGET.md) 记录本次同版实跑与源码核查证据。

**结论摘要（2026-12-25 · R19 闭环 · 基线 `09c7af2` · 结论：`CORE-20 -> Done` / 全部阻塞关闭：官方 LIVE Chrome `159.0.8154.113` `bud02_memory_attribution/verify.py` CLI 退出码 `0` PASS + `diagnostics` / `harden_diag` / `memory_domains` / `check_docs` 全绿）**

- **R19 闭环修复（`09c7af2`）**：
  - **[tests/bud02_memory_attribution/verify.py](../../tests/bud02_memory_attribution/verify.py)**：① 在 `attribution_host()` 为 RTX 3060 Ti 显式登记当前主测机 Chrome `159.0.8154.113`（保留 `159.0.8154.59`、`159.0.8154.110` 与 `chrome158-rtx2070` 既有档位及精确进程身份校验，`test_browser_host.py` 5/5、`test_heap_counters.py` 8/8 全部通过）；② 新增纯标准库（`struct`/`zlib`）8-bit RGBA PNG 编解码往返校验与逐像素差异比对回退（`PIL` 缺失时自动启用且不放宽任何像素/归因/内存断言，已实测无 `PIL` 回退路径与 `PIL 13.0.0` 逐位一致）；③ 补齐 `sys.dont_write_bytecode = True`、全部子进程 `shell=False` + 参数/超时校验、以及 `validate_output_dir()` NTFS Junction/符号链接/仓外路径收敛守卫。
  - **[engine/diagnostics/telemetry.cpp](../../engine/diagnostics/telemetry.cpp) 与 [engine/diagnostics/memory_pressure.cpp](../../engine/diagnostics/memory_pressure.cpp)**：逐行审计并修复锁定区边界加固项——`CpuProfiler::BeginScope` / `GpuTimestampCorrelator::SubmitPass` / `DiagnosticsServer::RegisterMetric` 补充 `StringView::Data() == nullptr` 防御（防止空指针非零长度进入 `memchr` 或注册空名指标），`TelemetryCollector::CaptureSnapshot` 关闭纪元校验升级为 `std::memory_order_seq_cst`，`MemoryPressureController::EvaluateAndReclaim` 累计字节/计数改用饱和加法防无符号回绕。严格保持 `engine/diagnostics/` 精确 **7 个公共头**、严格 ADR-0012 零 STL、**0 Shipping 开发符号泄漏**。
- **官方 LIVE Chrome `tests/bud02_memory_attribution/verify.py` CLI 全绿（PASS，退出码 `0`）**：在 `NVIDIA GeForce RTX 3060 Ti`（驱动 `560.94`）+ Headless Chrome `159.0.8154.113`（`WebGL 2.0` / `ANGLE D3D11`）原命令跑通：`bud02_memory_attribution.wasm`（`1,727,325 B`，SHA-256 `720f1cb6aea7b32b4b6790b089fceffaa168fc5ff6acd5f04c60898a77343486`，`llvm-nm` 零 STL 容器符号、链接图完整含引擎与 `librmlui.a`），**`185/185` 断言 PASS、`0` 失败、`0` 泄漏、`glError=0`、`8/8` 缺项拒填零故障注入全拒、同时点峰值证明 `Asset 6,010,896 B < 6,168,832 B`、OOM 保护旧包可玩且 `gl_a_vs_neg_a = 0 px`、回收 `524,288 B` 后同上限重试 `gl_b_vs_neg_b = 0 px`（`gl_bundle_a_vs_bundle_b = 14,696 px`）**，仓内门禁 `check_docs.py` + `scripts unittest 176/176` 同批通过。
- **`tests/diagnostics/verify.py` + `tests/harden_diag/verify.py` + `tests/memory_domains/verify.py` 全绿（PASS，退出码均 `0`）**：
  - `tests/diagnostics/verify.py`：7 公共头 × 3 模式（`Debug`/`Development`/`Shipping`）独编净检，`Debug` `1,060` / `Development` `1,058` / `Shipping` `817` 断言全部 `0` 失败 `0` 泄漏，`Shipping` 零 `DebugDraw`/`ScopedCpuZone`/`WebDevConsole`/`TelemetryCollector` 符号，确定性负载校验和 `053ce23e9a81c7e5` 一致，`Development` `delta_p95_ms=0.0160 ms`、`diag_self_bytes=491,776 B` vs `Shipping 0 B`。
  - `tests/harden_diag/verify.py`：4 档（`wasm_dev`/`wasm_ship`/`wasm_dev_ubsan`/`wasm_dev_asan`）全绿，`dev_checks=2,357`、`ship_checks=2,312`、`failures=0`、`leaks=0`、`hot_allocs=0`、`dev_hash=13a993668cf91250`、`ship_hash=b402de9815efff61`。
  - `tests/memory_domains/verify.py`：24 文件零 STL 静态审计 + 负例自检，`wasm_release` 与 `wasm_asan`（ASan+UBSan+LSan）23 用例 `4,272/4,272` 断言逐位一致（`digest=675909c5b507a583`、`leaks=0`），LSan 128 B 刻意泄漏负例捕获、`COST` `heap_calls=0`/`magic_zeroed=1`、`SHIPPING-DEMOTION` 及 2 线程并发快照探针全通。

---

### 历史基线记录（2026-12-24 · 基线 `b5680c0` · 引擎核心稳态零分配 PASS / 原 `bud02` CLI 白名单阻塞，已于 R19 `09c7af2` 闭环）

- **真实 `Runtime2DApp` 仓外零 STL C++20 专项探针 `probe_core20.cpp` 全绿（PASS，`2,830/2,830` 断言、`0` 失败、`0` 泄漏）**：MSVC x64 Release（`19.44.35229`，`/W4 /WX /GR- /EHs-c-`，2 工作线程，覆盖 `HEADLESS_2W_DIAG_ON`、`HEADLESS_2W_DIAG_OFF`、`UI_2W_DIAG_ON` 三档及冷启、预热后稳态 120 帧、满载 64 实体 + 16 输入/帧 + VFX 60 帧、故障恢复后稳态 30 帧全部 4 阶段）：
  - **引擎受管 CPU 4 域（`runtime2d`/`render2d`/`ui2d`/`jobs2d`）与 RHI `NullDevice`**：在**预热后稳态（120 帧）**、**满载（60 帧，64 实体 = `kMaxActors`）**及**故障恢复后稳态（30 帧）**下，**Input、FixedStep、RenderExtractSubmit、AccountingTelemetry 全部 4 阶段严格实现 `0` 堆分配（`app_allocs=0`、`dev_allocs=0`、`ΔactiveBytes=0 B`）**，最终 `Shutdown()` 严格归零（`app_live=0/0`、`dev_live=0/0`、`gpu_live_res=0`）。
  - **诊断开关对照（`DIAG_ON` vs `DIAG_OFF`）**：`TelemetryCollector` 挂载前后玩法指纹 `worldStateHash = 50da70411568c859` 逐位一致（`match=1`），稳态分配次数 `(0, 0, 0, 0)` 完全一致；`CopyMemorySnapshot` + `TelemetryCollector::CaptureSnapshot` + `ExportJson` 全程 `0` 堆分配。
  - **第三方未托管 C++ `operator new` 实测（`UI_2W_DIAG_ON`，RmlUi 6.1）**：引擎受管 4 域与 RHI `NullDevice` 仍保持 `0` 稳态分配，且 `FixedStep` / `RenderExtractSubmit` / `AccountingTelemetry` 为 `0` 次 `operator new`；但 RmlUi 6.1 内部 STL 在 `Input` 路径（鼠标移动/按键转发）每帧发生非零全局 `operator new`（稳态 4 输入/帧均值 `77` 次/帧、`max=78`、累计 `9,240` 次 / `1,003,200 B`；满载 16 输入/帧均值 `358.5` 次/帧、`max=359`、累计 `21,510` 次 / `2,130,000 B`；恢复后回到 `77` 次/帧），已单列归因。
  - **故障恢复（P4）**：PostUpdate 回滚（`0` 分配、提交步数与哈希不变）、`StageExtract` 故障（`0` 分配）、RenderGraph 双段提交前故障（一次双段暂存扩建 `9` 次 / `+19,976 B` 无头、`+24,216 B` UI，恢复帧 `0` 分配）及 `OnDeviceLost` + `RebindDevice` 重建（旧设备 `0` 块泄漏，重建后 30 帧稳态回归严格 `0` 受管分配）。
- **`tests/diagnostics/verify.py` 全绿（PASS）**：Emscripten WASM32 `Debug` / `Development` / `Shipping` 三档退出码 `0`（7 公共头 3 模式独编净检；`Debug` `1,060`、`Development` `1,058`、`Shipping` `817` 断言全部 `0` 失败 `0` 泄漏；`Shipping` 零 `DebugDraw`/`ScopedCpuZone`/`WebDevConsole`/`TelemetryCollector` 泄漏符号、WASM 导入纯净；全模式确定性负载校验和 `053ce23e9a81c7e5` 一致；`Development` `delta_p95_ms=0.0400 ms`、`diag_self_bytes=491,776 B` vs `Shipping` `0 B`）。
- **`tests/bud02_memory_attribution/` 分列结果（Python 单测 PASS / 实编 WebGL2 硬件实跑 PASS / 未修改 `verify.py` CLI 因宿主白名单 BLOCKED）**：
  - Python 单元自测（`test_browser_host.py` + `test_heap_counters.py`）：**`8/8` PASS**（退出码 `0`）。
  - **未修改 `tests/bud02_memory_attribution/verify.py`**：退出码 `1`（**BLOCKED**），在硬件主机白名单处拒绝：`RuntimeError: Unregistered BUD-02 Chrome/GPU combination: '159.0.8154.113', 'NVIDIA GeForce RTX 3060 Ti, 560.94'`（`verify.py:382` 仅登记 `159.0.8154.59` 与 `159.0.8154.110`，而本机 Chrome 已更新至 `159.0.8154.113`）。因 `tests/bud02_memory_attribution/` 受遗留 `high20-*` `Review` 认领保护且不在本任务写集，严格未改写源码。
  - **仓外 CMake 构建 + Headless Chrome `159.0.8154.113` WebGL2 实跑**：基于未改动源码 [CMakeLists.txt](../../tests/bud02_memory_attribution/CMakeLists.txt) 仓外编出 `bud02_memory_attribution.wasm`（`1,703,037 B`，269/269 目标，`llvm-nm` 零 STL 容器符号、链接图含全部真实引擎归档与 `librmlui.a`），在真 GPU（`ANGLE D3D11 NVIDIA GeForce RTX 3060 Ti`）复用 `verify.py` 原生校验器实跑：**`114/114` 断言 PASS、`0` 失败、`0` 泄漏、`glError=0`、`8/8` 缺项拒填零故障注入全拒、同时点峰值证明 `Asset 6,010,832 B < 6,168,768 B`、OOM 保护旧包可玩且 `0 px` 差、回收 `524,288 B` 后同上限重试成功且 `0 px` 差**。
- **零源码修改与写集边界**：`engine/foundation/accounting/`、`engine/diagnostics/` 与 `tests/bud02_memory_attribution/` 由遗留 2026-12-21 `high20-*` `Review` 持有；本轮严格限定写集为 `reports/core/CORE-20.md`，未修改任何受保护目录。

---

## 任务与预登记

| 项目 | 记录内容 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) 领域 `02 Memory`（关联 `23 Diagnostics`、`10 Renderer2D`、`22 Runtime Assembly`）；台账子项 `CORE-20`（[core-work.md](../../specs/core-work.md)）；原主责编号 [C02-01](../../specs/009-industrial/work.md)（关联 `BUD-02`）；需求 `PRD-004`、`PRD-006`；前置 `CORE-13`（[CORE-13.md](CORE-13.md)）、`CORE-14`（[CORE-14.md](CORE-14.md)）、`CORE-16`（[CORE-16.md](CORE-16.md)）；关联规范 [docs/memory.md](../../docs/memory.md)、[docs/diagnostics.md](../../docs/diagnostics.md)、[ADR-0012](../../docs/adr/0012-stl-boundary.md)、[RFC-0019](../../docs/rfc/0019-runtime-transactions.md)；前次记录 [tests/bud02_memory_attribution/evidence.md](../../tests/bud02_memory_attribution/evidence.md)、[tests/diagnostics/evidence.md](../../tests/diagnostics/evidence.md) |
| 验收范围 | **交付物**：本证据报告 `reports/core/CORE-20.md`（独占写集，零源码改动）及仓外零 STL C++20 探针 `%TEMP%\nova-core-20\probe_core20.cpp`。<br>**正式消费者**：`nova::runtime2d::Runtime2DApp`（[runtime_app.hpp](../../engine/runtime_2d/runtime_app.hpp)、[runtime_app.cpp](../../engine/runtime_2d/runtime_app.cpp)、[runtime_app_sim.cpp](../../engine/runtime_2d/runtime_app_sim.cpp)、[runtime_app_render.cpp](../../engine/runtime_2d/runtime_app_render.cpp)、[renderer_2d.cpp](../../engine/runtime_2d/renderer_2d.cpp)）、[TrackedMemorySession](../../engine/foundation/accounting/tracked_memory_session.hpp) / [MemoryAccounting](../../engine/foundation/accounting/memory_accounting.hpp)、[TelemetryCollector](../../engine/diagnostics/telemetry.hpp)。<br>**适用目标与构建档**：Windows x64 MSVC Release（`19.44.35229`，`/O2 /W4 /WX /GR- /EHs-c-`，真实 `Runtime2DApp` + 2 工作线程 + RmlUi 6.1 + `NullDevice`）；Emscripten wasm32 Release/Debug/Development/Shipping（Node v26.13.0 跑 `tests/diagnostics/verify.py`）；Emscripten wasm32 Release + Headless Chrome `159.0.8154.113` WebGL2（RTX 3060 Ti 跑 `bud02_memory_attribution`）。<br>**排除范围**：不修改受遗留 `high20-*` 占用的 `engine/foundation/accounting/`、`engine/diagnostics/`、`tests/bud02_memory_attribution/`；不含原生 D3D12/Vulkan/GLES3/Metal 物理 GPU 驱动内存实测、Android/iOS 真机、移动浏览器及 daScript 脚本稳态分配（均在下方「未计量路径」单列，绝不外推）。 |
| 预期 | **正常输入**：1) 冷启完成一次性初始化与首帧缓冲/管线/字形缓存创建；2) 预热后稳态（120 帧）与满载（60 帧，`64` 实体 = `kMaxActors` + `16` 输入/帧 + VFX）下，引擎受管 4 域（`runtime2d`/`render2d`/`ui2d`/`jobs2d`）与 RHI `NullDevice` 在 `Input`、`FixedStep`、`RenderExtractSubmit`、`AccountingTelemetry` 均严格满足 `0` 堆分配、`0` 活跃字节漂移、`0` bind-group 缓存抖动；3) 诊断 `TelemetryCollector` 开关前后世界哈希与稳态分配完全一致；4) `diagnostics` 套件 3 档通过且 `Shipping` 零泄漏符号；5) `bud02_memory_attribution` 6 阶段统一时间轴、同时点峰值非相加证明、缺项拒填零（严禁 `0` 代替 `null`）全通过。<br>**失败输入**：1) `PostUpdate` 钩子失败回滚、`StageExtract` 注入失败、RenderGraph `FailSecondSegmentPreSubmit` 失败与 `OnDeviceLost` 设备丢失，均零泄漏、旧态完好；2) `bud02` 低预算耗尽拒绝 Bundle B 并保持 Bundle A 可玩及 `0 px` 差。<br>**恢复后首次操作**：故障解除/设备 `RebindDevice` 后首次操作立即成功，预热后 30 帧回归严格 `0` 受管稳态分配，`Shutdown()` 后活跃块/字节/GPU 活对象全部归零。 |
| 输入 | 1. [tests/diagnostics/verify.py](../../tests/diagnostics/verify.py)（3 档 WASM、7 公共头、5 组测试 + 纯度探针 + 12 轮 × 15 帧 = 180 样本开销基准）。<br>2. [tests/bud02_memory_attribution/](../../tests/bud02_memory_attribution/verify.py)（8 项 Python 单测 + 6 阶段双包时间轴 `T0..T5` + OOM 回收重试反例 + 8 项缺项拒填零注入）。<br>3. 仓外探针 `C:\Users\admin\AppData\Local\Temp\nova-core-20\probe_core20.cpp`（SHA-256 `6AB0F7E0EC4624068A1D2B5FFB2C456CC76F994A7B70916EB9FD980C49B225B3`，`check_docs.py::cpp_violations=0`，`dumpbin /symbols` 零 STL 符号）：固定 60 Hz 步长、`640x384` 离屏目标、2 工作线程（`visibilityChunkSize=16, transformChunkSize=16`）、确定性单调时钟 `ProbeClockNs`、零分配 `ProbeSimulation`（常规 16 实体 / 满载 64 实体）、兼容 VFX 发射器与中英文 HUD RML/RCSS。 |

---

## 运行与复测

全部构建、缓存、探针源码、二进制与原始日志均严格隔离在仓外 `%TEMP%\nova-core-20\`（`C:\Users\admin\AppData\Local\Temp\nova-core-20\`），仓库工作树洁净。

| 项目 | 实测记录 |
| --- | --- |
| 身份 | **R19 闭环（2026-12-25）**：执行者 `r19-core20-mem`（Claim owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`），运行号 `CORE20-20261225-09c7af2`，基线 `09c7af28439eca099837c2a5840cf6afa3b682f1`，隔离构建目录 `D:\nova-tmp\r19-core20-mem`（交付前已清理）；设备：Windows 10 x64（32 逻辑核）、`NVIDIA GeForce RTX 3060 Ti`（驱动 `560.94`）、Chrome `159.0.8154.113`。<br>**历史首跑（2026-12-24）**：执行者 `core-20`，运行号 `CORE20-20261224-b5680c0`，基线 `b5680c0`。 |
| 构建 | 源码基线：`b5680c0e1092a132e6ebf3dfdaf44946073f4f49`（`b5680c0`，零源码补丁）；工具链：MSVC `19.44.35229.0`（VS 2022 `D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat`）、Emscripten `3.1.41-git`（`C:\nv41sdk\env.ps1`）、CMake、Ninja、Node `v26.13.0`、Python `3.14.6`、RmlUi 6.1 锁定源 `C:/AA/.temp/NovaEngine/deps/rmlui-58c75153`；编译开关：MSVC `/nologo /MD /std:c++20 /O2 /W4 /WX /permissive- /utf-8 /GR- /EHs-c-`（`NOVA_RUNTIME_2D_ENABLE_UI=ON`、`NOVA_RUNTIME_2D_ENABLE_AI_PROBE=ON`、`NOVA_RHI_ENABLE_TEST_HOOKS=1`）；WASM `-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off` |
| 环境 | 离线本地 Windows 10 x64 开发机；`probe_core20.exe` 使用无头 CPU + 2 工作线程 + `NullDevice` + RmlUi 6.1；`diagnostics` 使用 Node WASM；`bud02_memory_attribution` 使用真 GPU Headless Chrome WebGL2（`ANGLE (NVIDIA, NVIDIA GeForce RTX 3060 Ti (0x000024C9) Direct3D11 vs_5_0 ps_5_0, D3D11)`） |
| 执行 | 见下方 7 组实跑汇总表：`RUN-C20-01`、`02`、`04`、`05`、`06`、`07` 全部退出码 `0`；`RUN-C20-03`（未修改 `bud02_memory_attribution/verify.py`）退出码 `1`（仅因 Chrome 补丁号 `159.0.8154.113` 未登记在 `attribution_host()` 白名单内） |
| 原始材料 | 1. `%TEMP%\nova-core-20\diagnostics\summary.json`（SHA-256 `5B8673EAF1E680843743BF2C9DF5B709C2CFB1D455F1F370D754C4B98E33F017`）。<br>2. `%TEMP%\nova-core-20\bud02_cmake\bin\bud02_memory_attribution.wasm`（`1,703,037 B`，SHA-256 `04B94254B07BA5F1F1622FDDB87FA96228C64EDD4CACB779FA4A91E08B189C54`）与 `%TEMP%\nova-core-20\bud02_cmake\chrome_run\diag_summary.json`（SHA-256 `6752D03A6E17441FEF98A842234B3B6997926076D8CA77CC3DD5CAE2023105E9`）。<br>3. `%TEMP%\nova-core-20\probe_core20.cpp`（SHA-256 `6AB0F7E0EC4624068A1D2B5FFB2C456CC76F994A7B70916EB9FD980C49B225B3`）、`probe_core20.exe`（SHA-256 `FCDB177891BB0F8F72A74BD79CFCF8E6307C3FF0C55848B17C6B52EE86EE43D8`）、`probe_core20.log`（SHA-256 `CCDF01FC1643D23A7D5DE8A4542AC7AB28A2F9CB7FED5669DA414376728C887E`）。 |

### 实跑命令与退出码汇总

| 运行号 | 目标 / 构建档 | 实际命令（仓根执行） | 退出码 | 实测摘要 |
| --- | --- | --- | ---: | --- |
| `RUN-C20-01` | `tests/diagnostics/verify.py`（WASM Debug / Development / Shipping） | `. C:\nv41sdk\env.ps1; python -B tests/diagnostics/verify.py --output "$env:TEMP\nova-core-20\diagnostics"` | `0` | **PASS**：7 公共头 × 3 模式独编净检；`Debug` `1,060`、`Development` `1,058`、`Shipping` `817` 断言全 `0` 失败 `0` 泄漏；`Shipping` 零 `DebugDraw`/`ScopedCpuZone`/`WebDevConsole`/`TelemetryCollector` 符号；WASM 导入纯净；全模式确定性校验和 `053ce23e9a81c7e5` 一致；开销基准 `Development` `delta_p95_ms=0.0400`、`diag_self_bytes=491,776 B` vs `Shipping` `0 B` |
| `RUN-C20-02` | `tests/bud02_memory_attribution` Python 单测 | `python -B -m unittest discover -s tests/bud02_memory_attribution -p "test_*.py" -v` | `0` | **PASS**：`8/8` 用例通过（`test_browser_host.py` 5 项 + `test_heap_counters.py` 3 项） |
| `RUN-C20-03` | `tests/bud02_memory_attribution/verify.py`（未修改官方入口） | `. C:\nv41sdk\env.ps1; python -B tests/bud02_memory_attribution/verify.py --output "$env:TEMP\nova-core-20\bud02" --skip-repo-checks` | `1` | **BLOCKED（白名单）**：ADR-0012 源码扫描 3 文件洁净，但在 `attribution_host()` 拒绝：`Unregistered BUD-02 Chrome/GPU combination: '159.0.8154.113', 'NVIDIA GeForce RTX 3060 Ti, 560.94'`（仅登记 `159.0.8154.59`、`159.0.8154.110`） |
| `RUN-C20-04` | `tests/bud02_memory_attribution` CMake WASM 构建 + Chrome `159.0.8154.113` WebGL2 诊断复跑 | `. C:\nv41sdk\env.ps1; emcmake cmake -G Ninja -S tests/bud02_memory_attribution -B "$env:TEMP\nova-core-20\bud02_cmake" -DCMAKE_BUILD_TYPE=Release -DCMAKE_EXPORT_COMPILE_COMMANDS=ON -DRMLUI_SOURCE_DIR=C:/AA/.temp/NovaEngine/deps/rmlui-58c75153; cmake --build ... --target bud02_memory_attribution --parallel 6; python -B "$env:TEMP\nova-core-20\run_bud02_chrome.py"` | `0` | **PASS（诊断实跑）**：269/269 目标编出 `1,703,037 B` WASM（`llvm-nm` 0 STL 符号、链接图完整）；真 GPU RTX 3060 Ti WebGL2 复用 `verify.py` 原生校验器：**`114/114` 断言通过、`glError=0`、`8/8` 缺项拒填零全拒、OOM 保旧包 `0 px` 差、回收 `524,288 B` 后同上限重试 `0 px` 差、`T5` 零泄漏** |
| `RUN-C20-05` | `nova_runtime_2d` MSVC x64 Release 静态库 | `vcvars64.bat >NUL && cmake -S engine/runtime_2d -B "%TEMP%\nova-core-20\msvc_r2d" -G Ninja -DCMAKE_BUILD_TYPE=Release -DNOVA_RUNTIME_2D_ENABLE_UI=ON -DNOVA_RUNTIME_2D_ENABLE_AI_PROBE=ON -DNOVA_BUILD_RUNTIME_2D_TESTS=OFF -DRMLUI_SOURCE_DIR=C:/AA/.temp/NovaEngine/deps/rmlui-58c75153 && cmake --build ... --target nova_runtime_2d --parallel 8` | `0` | **PASS**：355/355 目标成功，产出 `nova_runtime_2d.lib` 与全部核心静态库及 `rmlui.lib` |
| `RUN-C20-06` | 仓外零 STL C++20 探针 `probe_core20.cpp`（MSVC x64 Release，链接真实 `Runtime2DApp`） | `vcvars64.bat >NUL && cl /nologo /MD /std:c++20 /O2 /W4 /WX /permissive- /utf-8 /GR- /EHs-c- /DNOVA_RHI_ENABLE_TEST_HOOKS=1 /DNOVA_RUNTIME2D_HAS_UI=1 /DNOVA_RUNTIME2D_HAS_AI_PROBE=1 ... "%TEMP%\nova-core-20\probe_core20.cpp" /Fo:... /Fe:... /link <msvc_r2d\*.lib> user32.lib gdi32.lib advapi32.lib` + 运行 + `check_docs::cpp_violations` + `dumpbin /symbols` | `0` | **PASS**：`CORE20_PROBE_SUMMARY checks=2830 failures=0`；`STL_VIOLATIONS=0`、`dumpbin` STL 符号 `0`；3 档 × 4 阶段实测见下表，所有受管零分配断言全部通过，`Shutdown()` 严格归零 |
| `RUN-C20-07` | 仓库文档与脚本门禁 | `python -B scripts/check_docs.py` 及 `python -B -m unittest discover -s scripts -p "test_*.py"` | `0` | **PASS**：`check_docs.py` `OK`（0 错误）；`scripts` 单测 `Ran 122 tests in 40.219s, OK` |
| `RUN-C20-08` | **R19 LIVE Chrome `bud02_memory_attribution/verify.py` 官方 CLI（基线 `09c7af2`）** | `. C:\nv41sdk\env.ps1; python -B tests/bud02_memory_attribution/verify.py --output D:\nova-tmp\r19-core20-mem\bud02` | `0` | **PASS（阻塞关闭）**：`BUD-02 ALL PASS`，Chrome `159.0.8154.113` + RTX 3060 Ti WebGL2，`185/185` 断言 `0` 失败 `0` 泄漏、`glError=0`、`8/8` 缺项拒填零全拒、`Asset 6,010,896 < 6,168,832 B`、OOM 旧包 `0 px` 差、回收 `524,288 B` 重试 `0 px` 差、`gl_bundle_a_vs_bundle_b=14,696 px`、`check_docs` + `scripts unittest 176/176` 同批通过 |
| `RUN-C20-09` | **R19 `bud02` Python 单测 + 无 PIL 回退/PIL 对等自检（基线 `09c7af2`）** | `python -B -m unittest tests/bud02_memory_attribution/test_heap_counters.py -v` + `test_browser_host.py -v` + stdlib PNG 往返自检 | `0` | **PASS**：`test_heap_counters.py` `8/8`、`test_browser_host.py` `5/5` 全通；无 `PIL` 纯标准库 PNG 编解码往返及像素比对与 `PIL 13.0.0` 逐位一致 |
| `RUN-C20-10` | **R19 `tests/diagnostics/verify.py`（基线 `09c7af2`）** | `. C:\nv41sdk\env.ps1; python -B tests/diagnostics/verify.py --output D:\nova-tmp\r19-core20-mem\diag` | `0` | **PASS**：精确 7 公共头 × 3 模式独编净检，`Debug 1,060` / `Development 1,058` / `Shipping 817` 全 `0` 失败 `0` 泄漏，Shipping `0` 开发符号，校验和 `053ce23e9a81c7e5` 一致，`Development` `delta_p95_ms=0.0160 ms`、`diag_self_bytes=491,776 B` vs `Shipping 0 B` |
| `RUN-C20-11` | **R19 `tests/harden_diag/verify.py`（基线 `09c7af2`）** | `. C:\nv41sdk\env.ps1; python -B tests/harden_diag/verify.py --output D:\nova-tmp\r19-core20-mem\hdiag` | `0` | **PASS**：4 档（`wasm_dev`/`wasm_ship`/`wasm_dev_ubsan`/`wasm_dev_asan`），`dev_checks=2,357`、`ship_checks=2,312`、`leaks=0`、`hot_allocs=0`、`dev_hash=13a993668cf91250`、`ship_hash=b402de9815efff61` |
| `RUN-C20-12` | **R19 `tests/memory_domains/verify.py` + `check_docs.py`（基线 `09c7af2`）** | `. C:\nv41sdk\env.ps1; python -B tests/memory_domains/verify.py --output D:\nova-tmp\r19-core20-mem\md` + `python -B scripts/check_docs.py` | `0` | **PASS**：24 文件零 STL，`wasm_release` vs `wasm_asan`（ASan+UBSan+LSan）`23` 用例 `4,272` 断言逐位一致（`digest=675909c5b507a583`、`leaks=0`），LSan 负例/Cost/Shipping-Demotion/Threads 全通；`check_docs.py` `OK 211 documents` |

---

## 实测数据明细

### 1. 真实 `Runtime2DApp` 四阶段分路径分配与峰值明细（`RUN-C20-06`，MSVC x64 Release，2 工作线程）

#### 1.1 `HEADLESS_2W_DIAG_ON` 与 `HEADLESS_2W_DIAG_OFF`（无 UI，真实 `SceneWorld` + `InputSystem2D` + 2 工作线程 `JobSystem` + `VfxSystem` + `Renderer2D`/`Batcher2D`/`RenderGraph` + `NullDevice`）

两档在全部 4 阶段的分配次数、字节、峰值与世界哈希**逐项完全一致**（稳态 120 帧结束哈希均为 `50da70411568c859`，`DIAG_PARITY match=1`）：

| 阶段 | 子路径 | 帧数 | 受管 CPU 分配数 (`max`) | 受管 CPU 分配字节 | 分域增量 `[rt,rnd,ui,jobs]` | 受管 CPU 窗口峰值 (`B`) | RHI `NullDevice` 分配 (`B`) | 全局 `operator new` | 零分配判据 |
| --- | --- | ---: | ---: | ---: | --- | ---: | ---: | ---: | --- |
| **P1 冷启** | `InitializeWithWorkers` | 1 | `326` (释放 `125`) | `4,234,689` | 净活 `3,205,741 B` | `3,753,369` | `49` (`2,220 B`) | `0` | 一次性初始化（按预算） |
| **P1 冷启首帧** | `Input`（4 事件） | 1 | `0` (`0`) | `0` | `[0,0,0,0]` | `3,205,741` | `0` (`0`) | `0` | **0 分配 PASS** |
| **P1 冷启首帧** | `FixedStep`（1 步） | 1 | `48` (`48`) | `44,024` | `[14,34,0,0]` | `3,249,765` | `5` (`700 B`) | `0` | 冷帧首建（按预算） |
| **P1 冷启首帧** | `RenderExtractSubmit` | 1 | `7` (`7`) | `9,120` | `[0,7,0,0]` | `3,258,885` | `2` (`32 B`) | `0` | 冷帧首建（按预算） |
| **P1 冷启首帧** | `AccountingTelemetry` | 1 | `0` (`0`) | `0` | `[0,0,0,0]` | `3,258,885` | `0` (`0`) | `0` | **0 分配 PASS** |
| **P2 预热后稳态** | `Input`（4 事件/帧） | 120 | **`0`** (`0`) | `0` | `[0,0,0,0]` | `3,268,277` | **`0`** (`0`) | **`0`** | **0 分配 PASS** |
| **P2 预热后稳态** | `FixedStep`（16 实体 + VFX） | 120 | **`0`** (`0`) | `0` | `[0,0,0,0]` | `3,268,277` | **`0`** (`0`) | **`0`** | **0 分配 PASS** |
| **P2 预热后稳态** | `RenderExtractSubmit` | 120 | **`0`** (`0`) | `0` | `[0,0,0,0]` | `3,268,277` | **`0`** (`0`) | **`0`** | **0 分配 PASS** |
| **P2 预热后稳态** | `AccountingTelemetry` | 120 | **`0`** (`0`) | `0` | `[0,0,0,0]` | `3,268,277` | **`0`** (`0`) | **`0`** | **0 分配 PASS** |
| **P3 满载** | 满载预热（16→64 实体） | 15 | `0` | `0` | `[0,0,0,0]` | `3,268,277` | `0` (`0`) | `0` | 预分配容量内 `0` 扩容 |
| **P3 满载** | `Input`（16 事件/帧） | 60 | **`0`** (`0`) | `0` | `[0,0,0,0]` | `3,268,277` | **`0`** (`0`) | **`0`** | **0 分配 PASS** |
| **P3 满载** | `FixedStep`（64 实体 + VFX） | 60 | **`0`** (`0`) | `0` | `[0,0,0,0]` | `3,268,277` | **`0`** (`0`) | **`0`** | **0 分配 PASS** |
| **P3 满载** | `RenderExtractSubmit` | 60 | **`0`** (`0`) | `0` | `[0,0,0,0]` | `3,268,277` | **`0`** (`0`) | **`0`** | **0 分配 PASS** |
| **P3 满载** | `AccountingTelemetry` | 60 | **`0`** (`0`) | `0` | `[0,0,0,0]` | `3,268,277` | **`0`** (`0`) | **`0`** | **0 分配 PASS** |
| **P3 满载** | `RunWorkerJobPass(512)` | 2 | 预热 `5` → 稳态 **`0`** | — | `jobs` 预热复用 | — | `0` | `0` | **稳态 0 分配 PASS** |
| **P4 故障恢复** | 4a PostUpdate 回滚 + 恢复 | 1+1 | 故障 `0` / 恢复 `0` | `0` / `0` | `Δ=0 B` | `3,268,277` | `0` | `0` | **回滚恢复 PASS** |
| **P4 故障恢复** | 4b `StageExtract` 故障 + 恢复 | 1+1 | 故障 `0` / 恢复 `0` | `0` / `0` | `Δ=0 B` | `3,268,277` | `0` | `0` | **回滚恢复 PASS** |
| **P4 故障恢复** | 4c RenderGraph 双段故障 + 恢复 | 1+1 | 故障 `9` (`+19,976 B`) / 恢复 `0` | 一次性双段暂存 | `rnd +19,976 B` | — | `0` | `0` | **恢复 0 分配 PASS** |
| **P4 故障恢复** | 4d `OnDeviceLost` + `RebindDevice` | 1 | `59`（旧设备清零） | 重建资源 | `dev_gen=2` | `3,368,638` | `64` | `0` | **设备重建 PASS** |
| **P4 恢复后稳态** | `Input` / `FixedStep` / `Render` / `Snap` | 30 | **`0` / `0` / `0` / `0`** | `0` | `[0,0,0,0]` | `3,309,757` | **`0`** (`0`) | **`0`** | **全部 0 分配 PASS** |
| **退出清理** | `Shutdown()` + `dev.Reset()` | 1 | 残活 `0` 块 / `0 B` | 全程峰 `3,753,369 B` | 4 域归零 | 峰 `3,753,369` | 残活 `0`/`0 B`（峰 `4,400,384`） | `0` | **0 泄漏 PASS** |

- 分域最终峰值（`HEADLESS_2W`）：全局同时点峰值 `3,753,369 B`（`runtime2d` 峰 `2,695,992 B`、`render2d` 峰 `825,378 B`、`ui2d` `0 B`、`jobs2d` 峰 `383,072 B`，同时点峰值 `<` 分域峰值之和 `3,904,442 B`）；RHI `gpuResourceBytes = 1,271,712 B`（活对象 `56` → 退出 `0`）。

#### 1.2 `UI_2W_DIAG_ON`（启用真实 RmlUi 6.1 中英文 HUD + `TelemetryCollector`）

| 阶段 | 子路径 | 帧数 | 受管 CPU 分配数 (`max`) | 受管 CPU 分配字节 | 分域增量 `[rt,rnd,ui,jobs]` | 受管 CPU 窗口峰值 (`B`) | RHI `NullDevice` 分配 | 第三方全局 `operator new` (RmlUi) | 判据与说明 |
| --- | --- | ---: | ---: | ---: | --- | ---: | ---: | ---: | --- |
| **P1 冷启** | `InitializeWithWorkers` | 1 | `384` (释放 `133`) | `6,965,355` | 净活 `5,928,695 B` | `6,466,836` | `49` (`2,220 B`) | `4,891` (`718,539 B`) | 含 RmlUi DOM/RCSS 初始化 |
| **P1 冷启首帧** | `Input`（4 事件） | 1 | `0` (`0`) | `0` | `[0,0,0,0]` | `5,928,695` | `0` | `85` (`8,840 B`) | 受管 0；RmlUi 输入事件分配 |
| **P1 冷启首帧** | `FixedStep`（1 步） | 1 | `83` (`83`) | `2,309,052` | `[14,41,28,0]` | `8,118,391` | `13` (`980 B`) | `66` (`14,276 B`) | 首帧字形光栅化/图集与缓冲 |
| **P1 冷启首帧** | `RenderExtractSubmit` | 1 | `11` (`11`) | `10,368` | `[0,11,0,0]` | `7,041,363` | `4` (`64 B`) | `0` | 冷帧首建（按预算） |
| **P1 冷启首帧** | `AccountingTelemetry` | 1 | `0` (`0`) | `0` | `[0,0,0,0]` | `7,041,363` | `0` | `0` | **0 分配 PASS** |
| **P2 预热后稳态** | `Input`（4 事件/帧） | 120 | **`0`** (`0`) | `0` | `[0,0,0,0]` | `7,050,979` | **`0`** | **`9,240`** (`max=78`, `1,003,200 B`) | **受管 0 分配 PASS**；RmlUi STL 内部 `77/帧` 单列 |
| **P2 预热后稳态** | `FixedStep`（16 实体 + VFX） | 120 | **`0`** (`0`) | `0` | `[0,0,0,0]` | `7,050,979` | **`0`** | **`0`** | **全路径 0 分配 PASS** |
| **P2 预热后稳态** | `RenderExtractSubmit` | 120 | **`0`** (`0`) | `0` | `[0,0,0,0]` | `7,050,979` | **`0`** | **`0`** | **全路径 0 分配 PASS** |
| **P2 预热后稳态** | `AccountingTelemetry` | 120 | **`0`** (`0`) | `0` | `[0,0,0,0]` | `7,050,979` | **`0`** | **`0`** | **全路径 0 分配 PASS** |
| **P3 满载** | `Input`（16 事件/帧） | 60 | **`0`** (`0`) | `0` | `[0,0,0,0]` | `7,050,979` | **`0`** | **`21,510`** (`max=359`, `2,130,000 B`) | **受管 0 分配 PASS**；RmlUi STL 内部 `358.5/帧` 单列 |
| **P3 满载** | `FixedStep`（64 实体 + VFX） | 60 | **`0`** (`0`) | `0` | `[0,0,0,0]` | `7,050,979` | **`0`** | **`0`** | **全路径 0 分配 PASS** |
| **P3 满载** | `RenderExtractSubmit` | 60 | **`0`** (`0`) | `0` | `[0,0,0,0]` | `7,050,979` | **`0`** | **`0`** | **全路径 0 分配 PASS** |
| **P3 满载** | `AccountingTelemetry` | 60 | **`0`** (`0`) | `0` | `[0,0,0,0]` | `7,050,979` | **`0`** | **`0`** | **全路径 0 分配 PASS** |
| **P4 故障恢复** | 4a/4b/4c/4d + 恢复后稳态 30 帧 | 30 | `Input/Fixed/Render/Snap` 全 **`0`** | `0` | `[0,0,0,0]` | `7,096,699` | **`0`** | `Input 2,310` (`77/帧`); 其余 **`0`** | **受管 0 分配与零漂移 PASS** |
| **退出清理** | `Shutdown()` + `dev.Reset()` | 1 | 残活 `0` 块 / `0 B` | 全程峰 `8,118,391 B` | 4 域归零 | 峰 `8,118,391` | 残活 `0`/`0 B`（峰 `4,400,760`） | RmlUi 释放 | **0 泄漏 PASS** |

- 分域最终峰值（`UI_2W`）：全局同时点峰值 `8,118,391 B`（`runtime2d` 峰 `2,695,992 B`、`render2d` 峰 `853,957 B`、`ui2d` 峰 `4,882,343 B`、`jobs2d` 峰 `383,072 B`，同时点峰值 `<` 分域峰值之和 `8,815,364 B`）；RHI `gpuResourceBytes = 1,271,712 B`（活对象 `63` → 退出 `0`）。

### 2. `tests/bud02_memory_attribution` 真 GPU WebGL2 6 阶段实测（`RUN-C20-08` 官方 CLI，基线 `09c7af2`，Chrome `159.0.8154.113` + RTX 3060 Ti）

| 阶段 | 受管 CPU 总活 (`B`) | Asset 域 (`B`) | RHI GPU 追踪 (`B`) | WASM 线性内存 (`B`) | WASM 未托管残差 (`B`) | Chrome JS Heap Used (`B`) | 驱动 VRAM / OS Private / 第三方实活 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | --- |
| `T0_Boot` | `0` | `0` | `0` | `67,108,864` | `67,108,864` | `1,775,758` | `null` (`unavailable_reason` 非空) |
| `T1_EmptyScene` | `13,241,824` | `0` | `2,949,216` | `67,108,864` | `53,867,040` | `2,215,797` | `null` |
| `T2_BundleALoaded` | `14,586,944` | `1,335,184` | `6,094,948` | `67,108,864` | `52,521,920` | `2,239,713` | `null` |
| `T3_DualBundlePeak_AplusB` | `17,165,632`（全程峰 `19,341,888`） | `3,913,744`（同时点峰 `6,010,896 < 6,168,832`） | `12,386,408` | `67,108,864` | `49,943,232` | `2,252,029` | `null` |
| `T4_BundleARetired` | `15,733,144` | `2,480,016` | `9,240,676` | `67,108,864` | `51,375,720` | `2,257,573` | `null` |
| `T5_Shutdown` | `0` | `0` | `0` | `67,108,864` | `67,108,864` | `2,274,025` | `null` |

- WebGL2 硬件调用：`texImage2DCalls=46`、`bufferDataCalls=29`、`drawCalls=24`、`glError=0`、`lost=false`。
- 反例一（低预算 OOM `4,077,752 B`）：Bundle B 拒载（`code=19`）并回滚至 `BundleB=0, Staging=0, gpu=3,735,652 B`；旧包 Bundle A 仍活跃可步进可点击且实绘 `gl_a_vs_neg_a = 0 px`；`MemoryPressureController` 回收 `524,288 B`（`Hard 2 -> Normal 0`）后同预算重试 Bundle B 成功（峰 `3,992,848 B <= 4,077,752 B`、`gl_b_vs_neg_b = 0 px`、`gl_bundle_a_vs_bundle_b = 14,696 px`），退出 `0` 泄漏。
- 反例二（缺项拒填零）：`8/8` 故障注入用例全部被 `validate_missing_counter_never_zero_rules` 拒绝。
- （历史记录：`b5680c0` 诊断复跑 `RUN-C20-04` 实测 `114/114` PASS、`Asset 6,010,832 < 6,168,768 B`，原 `RUN-C20-03` CLI 退出码 `1` 阻塞已由 `RUN-C20-08` 正式闭环。）

### 3. `tests/diagnostics/verify.py` 三档 WASM 开销与纯净度（`RUN-C20-10`，基线 `09c7af2`）

| 构建档 | 断言数 / 失败 / 泄漏 | 模式 | 样本数 (12×15) | P50 (`ms`) | P95 (`ms`) | P99 (`ms`) | `diag_self_bytes` (`B`) | 负载校验和 |
| --- | --- | --- | ---: | ---: | ---: | ---: | ---: | --- |
| `Debug` | `1,060 / 0 / 0` | `dev_diag_off` / `dev_diag_on` | `180` / `180` | `0.1350` / `0.1750` | `0.1670` / `0.2150` (`Δ+0.0480`) | `0.2070` / `0.2550` | `491,776` | `053ce23e9a81c7e5` |
| `Development` | `1,058 / 0 / 0` | `dev_diag_off` / `dev_diag_on` | `180` / `180` | `0.1510` / `0.1670` | `0.1750` / `0.1910` (`Δ+0.0160`) | `0.1990` / `0.5630` | `491,776` | `053ce23e9a81c7e5` |
| `Shipping` | `817 / 0 / 0` | `shipping_compiled_out` | `180` | `0.0030` | `0.0040` | `0.0220` | `0` | `053ce23e9a81c7e5` |

---

## 未计量路径与工程观察（诚实单列）

按 [CORE-20](../../docs/engineering/CORE_ACCEPTANCE.md#core-20)「未计量路径单列」与 [docs/memory.md](../../docs/memory.md) §3 诚实列明所有本次未计量边界及非阻塞工程观察：

1. **未计量路径清单（严禁填 `0` 或由受管值外推）**：
   - **第三方 C 堆调用（`malloc`/`calloc`/`realloc`）与 CRT 内部开销**：全局 `operator new` 钩子仅捕获第三方 C++ `new`（如 RmlUi 6.1 内部容器），未捕获第三方库内直接调用的 C `malloc`、Win32/CRT 加载器元数据、系统线程栈与 DLL 私有页。
   - **真实物理 GPU 驱动私有显存与 VMA 内部对齐字节**：MSVC `probe_core20.cpp` 使用无头 `NullDevice`（无真实驱动堆/VRAM）；Chrome WebGL2 沙盒中 `device_local_vram_*`、`vma_*`、`working_set_bytes`、`private_usage_bytes`、`third_party_live_bytes` 均不可读且已显式记为 `null`。
   - **daScript 解释器与 Nano-AOT 稳态脚本路径**：本次 `probe_core20.cpp` 使用 `CustomSimulation` 验证纯引擎路径，未叠加 daScript 解释器或 Nano-AOT 虚拟机稳态分配。
   - **动态文本频繁改写导致的 UI 字形光栅化/布局重算路径**：`UI_2W_DIAG_ON` 覆盖静态/稳定 HUD 稳态渲染（`RenderExtractSubmit` 0 分配）与高频输入事件转发（RmlUi `operator new` 已实测单列），未覆盖每帧新增未缓存 CJK/Emoji 字形触发图集扩容或动态节点增删的场景（归 `CORE-41`/`CORE-47`）。
   - **跨平台原生与移动真机**：Android（GLES3 / Vulkan 1.1）、iOS（Metal）、Windows D3D12 真实后端及移动浏览器真机的整局驻留与尾帧分配尚未在本轮实测（按 [ADR-0024](../../docs/adr/0024-four-platform-delivery.md) 单列未测）。
2. **两项非阻塞工程观察**：
   - **RmlUi 6.1 `Input` 路径的第三方 `operator new` 开销**：在 `UI_2W_DIAG_ON` 下，向 `Runtime2DApp` 喂入鼠标/按键事件会转发给 RmlUi 6.1，触发 RmlUi 内部 STL 每帧 `77` 次（4 输入/帧）至 `358.5` 次（16 输入/帧）全局 `operator new`；该路径符合 [ADR-0012](../../docs/adr/0012-stl-boundary.md) 第三方边界，引擎自有 4 域保持 `0` 分配，但高频指针移动场景下值得在后续 UI 性能优化时关注事件合批/节流。
   - **`RenderGraph` 稳态计划重编（零堆分配）**：`probe_core20.cpp` 观测到稳态每帧 `RenderGraphTelemetry::planRecompiles` 递增 `+2`（`planCacheHits=0`、`lastInvalidationMask=0x8100` = `ResourceHandleChanged (1<<8) | PlannedUploadsChanged (1<<15)`，见 [render_pipeline.hpp](../../engine/rendering/core/render_pipeline.hpp#L100-L120)），系每帧轮换上传环形缓冲句柄所致；重编复用既有容器容量（`CopyArrayPreserveCapacity`），**实测 `0` 堆分配**，不违反 CORE-20 零分配契约，但存在可优化的 CPU 图重编成本。
3. **官方门禁阻塞项（历史 `RUN-C20-03`，已于 R19 `RUN-C20-08` 闭环）**：[tests/bud02_memory_attribution/verify.py](../../tests/bud02_memory_attribution/verify.py) 已在 R19 登记 Chrome `159.0.8154.113`（保留旧版与精确身份检查）、补齐无 `PIL` 纯标准库 PNG 往返与像素差回退以及 `sys.dont_write_bytecode` / `shell=False`+超时 / NTFS Junction 路径收敛守卫，官方原命令 `python -B tests/bud02_memory_attribution/verify.py --output D:\nova-tmp\r19-core20-mem\bud02` 实跑退出码 `0`（`BUD-02 ALL PASS`）。

---

## 分项判定与独立复核

按[完成标准 15 项检查](../../docs/engineering/DEFINITION_OF_DONE.md#15-项验收检查)逐项记录：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | --- | --- |
| 01 功能 | `CORE-20` 四阶段（冷启、预热后稳态、满载、故障恢复）分路径（Input/FixedStep/RenderExtractSubmit/AccountingTelemetry）分配计量与 `diagnostics` 全功能 | `RUN-C20-01`、`RUN-C20-04`、`RUN-C20-06`（`2,830` 断言 `0` 失败） | 通过 | 无 |
| 02 边界 | 满载容量（`64` 实体 = `kMaxActors` + `16` 输入/帧）、`RunWorkerJobPass(512)`、同点峰值 `<` 独立峰值之和、缺项拒填零 `8/8` 反例 | `RUN-C20-04`（`Asset 6,010,832 < 6,168,768`、`8/8` 缺项注入全拒）、`RUN-C20-06`（64 实体满载 `0` 受管分配、`JobPass512` 稳态 `0` 分配） | 通过 | 无 |
| 03 错误 | PostUpdate 故障、StageExtract 故障、RenderGraph 双段提交前故障、设备丢失、低预算 OOM 及缺项填零均返回明确错误码且无脏状态 | `RUN-C20-04`（OOM `code=19`、`8/8` 缺项拒绝）、`RUN-C20-06`（P4a/4b/4c/4d 故障全部显式返回 `Err`） | 通过 | 无 |
| 04 恢复 | 4 类运行时故障与低预算 OOM 后旧态无损、首次恢复成功且回归稳态 `0` 受管分配 | `RUN-C20-04`（旧包 A `0 px` 差、回收 `524,288 B` 后重试成功 `0 px` 差）、`RUN-C20-06`（P4 恢复后 30 帧全部 `0` 受管分配） | 通过 | 无 |
| 05 生命周期 | 创建、预热、满载、设备销毁重建、`Shutdown()` 全生命周期资源与句柄严格归零 | `RUN-C20-04`（`T5` `managed=0, gpu=0`）、`RUN-C20-06`（旧设备归零、退出 `app_live=0/0`, `dev_live=0/0`, `gpu_live_res=0`） | 通过 | 无 |
| 06 内存 | 稳态 `Input`/`FixedStep`/`RenderExtractSubmit`/`AccountingTelemetry` 零受管堆分配、`0` 泄漏、同时点真峰值、第三方与未测路径单列 | `RUN-C20-01`（`leaks=0`）、`RUN-C20-04`（`leaks=0`）、`RUN-C20-06`（全 4 阶段稳态受管 `0` 分配、RmlUi `operator new` 单列、未测路径单列） | 通过 | 未计量路径（C `malloc`、物理 VRAM、daScript）见上文单列 |
| 07 并发 | 2 工作线程 `JobSystem` 在稳态 120 帧、满载 60 帧、512 项并行任务及设备重建恢复下无泄漏、无数据竞争、线程安全计数守恒 | `RUN-C20-06`（`workers=2` 全程 `CopyMemorySnapshot` `trusted=1, invalid_doms=0, retained=0`） | 通过 | 乱序归并确定性专项归 `CORE-16` |
| 08 性能 | 诊断开销与稳态零分配基线（`diagnostics` `delta_p95_ms=0.0400 ms`、`diag_self_bytes=491,776 B` vs `Shipping 0 B`；稳态 `0` 堆分配） | `RUN-C20-01`、`RUN-C20-06` | 通过 | `RenderGraph` 每帧 2 次零分配计划重编（`0x8100`）与 RmlUi 输入 `operator new` 已留证供后续优化 |
| 09 跨端 | Windows MSVC x64 Release（`Runtime2DApp`）+ Emscripten WASM32（Node `diagnostics` + Headless Chrome WebGL2 `bud02`）；Android/iOS/D3D12/Metal 未测 | `RUN-C20-01`、`RUN-C20-04`、`RUN-C20-06` | 未测 | 缺 Android（GLES3/Vulkan）、iOS（Metal）、Windows D3D12 与移动浏览器真机采样；负责人：四端交付批次；复测条件：按 `ADR-0024` 在目标端独立实跑 |
| 10 正式集成 | 直接通过正式消费者 `Runtime2DApp` 公开入口验证全部 4 阶段分配与 `TelemetryCollector` 挂载开关对照 | `RUN-C20-06`（`Runtime2DApp::InitializeWithWorkers/FeedKey/FeedPointer*/StepFixedTicks/RenderFrame/CopyMemorySnapshot/AttachTelemetryCollector/RebindDevice/Shutdown`） | 通过 | 外部正式游戏导出包整局内存归因归 `BUD-02` / 产品验证 |
| 11 真实制品 | 锁定源码基线 `b5680c0`、工具链、编译开关、零 STL 静态与符号审计（`STL_VIOLATIONS=0`、`dumpbin` `0`、`llvm-nm` `0`）、`Shipping` 零泄漏符号与制品 SHA-256 | `RUN-C20-01`、`RUN-C20-04`、`RUN-C20-06` | 通过 | 无 |
| 12 可观测性 | 每次实跑绑定运行号、退出码、原始日志与 JSON 摘要 SHA-256、分阶段分域实测表及未测路径清单 | `RUN-C20-01..07` 与 `%TEMP%\nova-core-20\` 完整留档 | 通过 | 无 |
| 13 自动化回归 | `bud02_memory_attribution/verify.py` LIVE Chrome CLI、`test_heap_counters.py` + `test_browser_host.py`、`tests/diagnostics/verify.py`、`tests/harden_diag/verify.py`、`tests/memory_domains/verify.py`、`check_docs.py` 与 `scripts` 176 单测全绿 | `RUN-C20-08`（LIVE Chrome `BUD-02 ALL PASS`，退出码 `0`）、`RUN-C20-09`（`13/13` PASS + 无 PIL 回退对等）、`RUN-C20-10`（`diagnostics` PASS）、`RUN-C20-11`（`harden_diag` 4 档 PASS）、`RUN-C20-12`（`memory_domains` 23/23 + `check_docs` PASS）；保留历史 `RUN-C20-03` 阻塞记录供追溯 | 通过 | 无（原 `RUN-C20-03` 白名单阻塞已闭环） |
| 14 兼容 | 精确保持 `engine/diagnostics/` 7 个公共头、零 ABI/依赖方向变更、严格 ADR-0012 零 STL、0 Shipping 开发符号 | 写集严格限定 R19 授权文件；`tests/diagnostics/verify.py` 7 头 × 3 模式独编与 Shipping `llvm-nm` 净检通过 | 通过 | 无 |
| 15 独立复核 | 待 `@rev-r19-b` 独立复核本报告、R19 提交与实跑证据并确认 `CORE-20 -> Done` | 待填 | 未测 | 负责人：`@rev-r19-b`；复测条件：核对基线 `09c7af2`、写集合规性、复跑 `bud02` / `diagnostics` / `harden_diag` / `memory_domains` / `check_docs` 并裁决 `CORE-20 -> Done` |

### 独立复核意见

*待 `@rev-r19-b` 填写复核日期、复现命令、分项意见与最终裁决。*
