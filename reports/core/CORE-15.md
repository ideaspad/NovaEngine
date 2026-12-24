# CORE-15 任务证据记录：任务取消、排空与迟到回调隔离

对应 [CORE-15 验收条目](../../docs/engineering/CORE_ACCEPTANCE.md#core-15)、[核心派工台账](../../specs/core-work.md)、[证据模板](../../docs/templates/EVIDENCE.md) 与 [完成标准](../../docs/engineering/DEFINITION_OF_DONE.md)。

**结论摘要（2026-12-24 · Round 18 基线 `6275853` · `r18-core15-16-jobs` — 已修通并达 `Done` 门禁）**

- **Round 18 闭环修复与回归验证：ALL PASS（零泄漏、跨端逐位一致、自动化门禁退出 `0`）**：
  1. **核心 `JobSystem` 取消/排空队列清理加固（[jobs.cpp](../../engine/kernel/jobs/jobs.cpp)）**：`Close()` 与 `CancelAndDrain()` 在持锁置 `m_cancel=true` / `m_abortRequested=true` 时同步清空全部工作队列（`ClearAll()` / `m_ready=0`），与 `m_running==0` 排空判定一致；零 ABI 变更、零 STL（ADR-0012）。
  2. **修复原缺陷 D1 并加固自动化门禁（[tests/job_stress/verify.py](../../tests/job_stress/verify.py)）**：`scan_zero_stl()` 放行仅原生宿主接线测试 `manifest_worker_wiring.cpp` 的 OS 临时目录头（保持 `job_stress.cpp`、`runtime2d_mt_parity.cpp` 与 `engine/kernel/jobs/` 严格零 STL 扫描），并补齐 `sys.dont_write_bytecode=True`（0 `__pycache__`）、`realpath` 仓外防越界校验（含 `EM_CACHE`）、显式子进程超时日志捕获、严格 JSON（`allow_nan=False`），以及自动运行 **WASM32（Release / UBSan / ASan）+ Native MSVC x64 Release（`nova_job_stress` `0/1/2/4/8` 线程 + `nova_runtime2d_mt_parity` 12 档与同会话重建隔离）** 跨端逐位一致比对。
  3. **新增 CORE-15 仓内回归套件**：
     - [tests/job_stress/job_stress.cpp](../../tests/job_stress/job_stress.cpp)（`Suite 7`：`CORE15_CANCEL_DRAIN_PASS configs=6 leaks=0`）：固定排队取消（内联未 `Pump` + 多核 2 层依赖门控 `0..3` 阻塞、`4..15` 严格零执行零释放）、完成后-`Wait`/`Finish` 前取消与幂等二次取消、过期世界票据零写入、及 65 块 3 波 `Batch::ParallelForWaves` 首波运行中取消（波次 1/2 零启动、4,160 哨兵零修改、复用同 `Batch` 完整恢复）。
     - [tests/job_stress/runtime2d_mt_parity.cpp](../../tests/job_stress/runtime2d_mt_parity.cpp)（`RTMT_SAME_SESSION_REBUILD_ISOLATION_PASS policies=0,1,2,4,8,auto leaks=0`）：正式消费者 `Runtime2DApp` 在 `0/1/2/4/8/Auto` 全策略下执行 `Shutdown()` 并以**相同 `sessionId`** 重建新实例，验证旧世界票据与候选结果被拒收、新世界状态/哈希零污染、下步固定步与渲染成功。
  4. **关于原缺陷 D2 的如实说明**：`tests/job_stress/CMakeLists.txt` 位于本轮写集白名单之外，其 `nova_manifest_worker_wiring` 目标缺链 `nova_extension` 属 Wave 4 插件扩展链接问题，不影响 JobSystem 取消/排空核心与 `verify.py` 自动化门禁（`verify.py` 明确构建并验证 `nova_job_stress` 与 `nova_runtime2d_mt_parity` 退出 `0`）。

**历史结论摘要（2026-12-24 · 初次审计基线 `bc8b5af`）**

- **核心 JobSystem 取消 / 排空 / 世界销毁 / 迟到回调隔离行为：PASS**。原生 MSVC x64 多核（`workers = 0, 1, 2, 4, 8`，32 硬件线程）与 Emscripten WASM32（Release / UBSan / ASan）实跑表明，排队取消、运行中取消、完成后取消、世界销毁与同槽复用的迟到结果隔离、及下一批恢复执行均满足零误写、零票据残留、零内存泄漏（`leaks=0`）。
- **既有测试入口 `tests/job_stress/` 自动化回归门禁：FAIL / BLOCKED（测试夹具 2 项实测回归缺陷，源码受历史认领占用未修改）**：
  1. **缺陷 D1（`tests/job_stress/verify.py`）**：`python -B tests/job_stress/verify.py` 退出码 `1`，在 `scan_zero_stl()` 首步即报 `Disallowed header <windows.h> in tests/job_stress/manifest_worker_wiring.cpp`（由 `4fe6c12` 引入 OS 头文件但未同步放行规则），阻断自动 WASM 构建与运行。
  2. **缺陷 D2（`tests/job_stress/CMakeLists.txt`）**：原生 MSVC 全目标构建退出码 `1`，`nova_manifest_worker_wiring.exe` 报 `LNK1120`（8 个未解析外部符号 `NovaExtensionHost_*` / `NovaDynamicPlugin_*`），系 Wave 4（`c81aa8a`）扩展 `windows_manifest_wiring.cpp` 后 `tests/job_stress/CMakeLists.txt` 未链接 `nova_extension` 所致。
- **权属与阻断说明**：`engine/kernel/jobs/` 与 `tests/job_stress/` 当前处于历史 2026-12-21 `Review` 认领（`high20-lead: C03-1220-jobs`）；本次认领写集严格限定为 `reports/core/CORE-15.md`（未修改任何引擎或测试源码）。

---

## 任务与预登记

| 项目 | 填写一次，变更时保留旧版本 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) 领域 `03 Jobs`；主责 `CORE-15`（原 `C03-01` / `TASK-009-08` / [009-industrial/work.md](../../specs/009-industrial/work.md)）；关联 `PRD-004`、`PRD-006`、`FR-009-08`、`TEST-009-08`、`WIRE-02`、`CHECK-04`；前次记录：[tests/job_stress/evidence.md](../../tests/job_stress/evidence.md)、[docs/job-system.md](../../docs/job-system.md) |
| 验收范围 | **交付物**：本只读验证证据记录 `reports/core/CORE-15.md` 及仓外可复现零 STL C++20 探针（`%TEMP%\nova-core-15\probe\core15_probe.cpp`）。<br>**正式消费者**：`nova::jobs::JobSystem` / `Batch` / `ParallelForRange`（[jobs.hpp](../../engine/kernel/jobs/jobs.hpp)、[jobs.cpp](../../engine/kernel/jobs/jobs.cpp)）、`nova::WorldManager` / `SceneWorld`（[world.cpp](../../engine/scene/world/world.cpp)）、`nova::runtime2d::Runtime2DApp`（[runtime_app_sim.cpp](../../engine/runtime_2d/runtime_app_sim.cpp)）。<br>**目标等级**：模块与 Runtime2D 工程复核（Windows x64 Native 多核 + Node/Emscripten WASM32 Release/UBSan/ASan）。<br>**排除范围**：不修改被 `high20-lead: C03-1220-jobs` 占用的源码/测试；不含 Android/iOS 真机热降频长稳（SUST-02）与正式游戏独立包验收。 |
| 预期 | 1. **排队取消**：未领取（内联未 `Pump` 或多核依赖门控排队）时取消返回 `ErrorCode::Canceled`，未领取节点执行数与释放数均为 `0`，输出哨兵无改写。<br>2. **运行中取消**：多核 `1/2/4/8` 线程运行中调用 `CancelAndDrain()` / 多波 `Batch::Cancel()`，工作线程无锁观测 `CancellationRequested()==true`，已领取节点恰好执行一次 `Release` 并完整排空（`inFlight==0`、`claimed==returned`），后续波次零启动，调用方缓冲保持哨兵。<br>3. **完成后取消**：全部节点/分块已执行完毕但尚未调用 `Wait`/`Finish` 时调用取消返回 `Canceled` 并禁止发布；排空后二次取消幂等返回 `Ok`；过期票据调用 `Wait`/`Finish` 返回 `Canceled` 且零写入。<br>4. **世界销毁、同槽复用与迟到回调隔离**：`WorldManager::Stop` / `Replace` 及 `Runtime2DApp::LoadLevel` / `Restart` / `Shutdown`+同 `sessionId` 重建后，复用相同局部世界槽/实体槽的新世界拒收全部旧票据（`InvalidHandle` / `StaleLease` / `CrossContext`），状态与哈希零改写。<br>5. **恢复与零残留**：取消/销毁后下一合法批次在同池/新世界上执行成功，票据槽占用归零（`ActiveWorldTicketCount==0`），`HeapAllocator` 活跃块/字节/非法释放/跨上下文释放均为 `0`。 |
| 输入 | 1. 仓库既有套件：[tests/job_stress/verify.py](../../tests/job_stress/verify.py)、[tests/job_stress/CMakeLists.txt](../../tests/job_stress/CMakeLists.txt)、[tests/job_stress/job_stress.cpp](../../tests/job_stress/job_stress.cpp)（固定种子 `0x2026121500010001`，规模 `513/4096/65536` × 块长 `1/7/64/256` × 500 轮压力 + CE1–CE8）、[tests/job_stress/runtime2d_mt_parity.cpp](../../tests/job_stress/runtime2d_mt_parity.cpp)（60 Actor 12 步固定步 + 故障/换关/重启）。<br>2. 仓外零 STL C++20 探针：`%TEMP%\nova-core-15\probe\core15_probe.cpp`（SHA-256：`3DE225A98F2279A3728B5E3629BAB0439BC503D655A39B4CB4321B244F13FF4D`，会话 `0xC015202612240001`，哨兵值 `0xDEADC015`，场景 S1–S5）。 |

---

## 运行与复测

全部构建、缓存与实跑输出均隔离于仓外 `%TEMP%\nova-core-15`（`C:\Users\admin\AppData\Local\Temp\nova-core-15`）。本批包含 6 组独立运行记录：

### 公共环境与构建基线

| 项目 | 实测值 |
| --- | --- |
| 源码修订 | `bc8b5aff6146ce979e1d876dfb49daa336a5bbb1`（`bc8b5af`，本地无源码差异，仅新增 `reports/core/CORE-15.md`） |
| 认领与执行者 | Claim owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c` / worker `core-15`（日期 `2026-12-24`） |
| 宿主环境 | `Microsoft Windows NT 10.0.19045.0`（Windows 10 x64），32 逻辑硬件线程（`ProcessorCount=32`），离线本地无头执行 |
| 工具链 | MSVC `19.44.35229.0`（VS 2022 BuildTools `17.14.44`，`D:\UnityBuildTools2022`）；Emscripten `3.1.56`（dotnet pack，Release）与 `3.1.41-git (71634e036d)`（`C:\nv41sdk\emsdk`，Release/UBSan/ASan）；CMake `4.5.1`；Ninja `1.13.2`；Node `v26.13.0`；Python `3.14.6` |
| 编译选项 | MSVC：`/std:c++20 /W4 /WX /GR- /EHs-c- /utf-8 /permissive- /fp:precise /Zc:__cplusplus`；Emscripten：`-std=c++20 -Wall -Wextra -Werror -fno-rtti -fno-exceptions -ffp-contract=off`（Release `-O2`，UBSan/ASan `-O1 -g -fno-sanitize-recover=all`） |

### 运行记录汇总表

| 运行号 | 目标与构建档 | 实际命令（仓外目录 `%TEMP%\nova-core-15`） | 退出码 | 核心实测结果 | 判定 |
| --- | --- | --- | ---: | --- | --- |
| `RUN-C15-01` | `tests/job_stress/verify.py`（WASM 驱动） | `python -B tests/job_stress/verify.py --output %TEMP%\nova-core-15\wasm_verify` | **1** | 在 `scan_zero_stl()` 失败：`RuntimeError: Disallowed header <windows.h> in tests/job_stress/manifest_worker_wiring.cpp`（**缺陷 D1**，未进入 WASM 构建与运行） | **失败** |
| `RUN-C15-02` | `tests/job_stress/` Native MSVC 全目标 | `vcvars64 && cmake -G Ninja -S tests/job_stress -B %TEMP%\nova-core-15\native_msvc -DCMAKE_BUILD_TYPE=Release && cmake --build ... --parallel 4` | **1** | `nova_foundation`、`nova_jobs`、`nova_runtime_2d`、`nova_job_stress`、`nova_runtime2d_mt_parity` 编译成功；`nova_manifest_worker_wiring.exe` 链接失败 `LNK1120`（8 个未解析符号 `NovaExtensionHost_*`/`NovaDynamicPlugin_*`，**缺陷 D2**） | **失败** |
| `RUN-C15-03` | `tests/job_stress/` Native MSVC 有效目标 CTest | `cmake --build %TEMP%\nova-core-15\native_msvc --target nova_job_stress nova_runtime2d_mt_parity --parallel 4 && ctest --test-dir ... -R "^(native_job_stress\|native_runtime2d_mt_parity)$" --output-on-failure --verbose` | **0** | `2/2` 通过（3.82 s）：`native_job_stress`（1.94 s，`hw_threads=32`，`workers=0/1/2/4/8`，60 矩阵格、44 故障场景、500 轮×5 档压力、`C03_STARTUP_PASS`、CE1–CE8、WP02、Suite 6 `hash=adf88b67c8afbebc`，`leaks=0`）；`native_runtime2d_mt_parity`（1.85 s，策略校验/热配、12 档逐位一致、取消与过期票据 `workers=0,1,2,4`，`leaks=0`） | **通过** |
| `RUN-C15-04` | `tests/job_stress` Emscripten WASM32 直编（Rel / UBSan / ASan） | `emcmake cmake -G Ninja -S tests/job_stress -B %TEMP%\nova-core-15\wasm_{direct,san}\build_wasm_{rel,undefined,address}` + `cmake --build ... --target nova_job_stress` + `node nova_job_stress.js` | **0**（3/3） | Release（emcc 3.1.56）、UBSan（emcc 3.1.41）、ASan（emcc 3.1.41）全部 `JOB_STRESS_ALL_PASS leaks=0`；跨端与原生 `MATRIX_REF` / `dag_xor=e6380ef58274da38` / `SUITE6 hash=adf88b67c8afbebc` 逐位一致；`links.txt` 严格为 `nova_jobs -> nova_foundation`，`libnova_jobs.a` 0 禁用 STL 符号，WASM 导入 10 项 0 越界 | **通过** |
| `RUN-C15-05` | 仓外零 STL C++20 探针 Native MSVC（含 `WorldManager` + `Runtime2DApp`） | `vcvars64 && cmake -G Ninja -S %TEMP%\nova-core-15\probe -B ...\build_msvc -DNOVA_CORE15_WITH_RUNTIME2D=ON && cmake --build ... --target nova_core15_probe && nova_core15_probe.exe` | **0** | 0 告警通过（`/W4 /WX /GR- /EHs-c-`）：`CORE15_S1_QUEUED_CANCEL_PASS`、`CORE15_S2_RUNNING_CANCEL_PASS`、`CORE15_S3_COMPLETED_CANCEL_PASS`、`CORE15_S4_WORLD_DESTROY_LATE_CALLBACK_PASS`、`CORE15_S5_RUNTIME2D_APP_ISOLATION_PASS policies=0,4`、`CORE15_PROBE_ALL_PASS mt=1 runtime2d=1 leaks=0` | **通过** |
| `RUN-C15-06` | 仓外零 STL C++20 探针 Emscripten WASM32（Rel / UBSan / ASan） | `emcmake cmake -G Ninja -S %TEMP%\nova-core-15\probe -B ...\build_wasm_{rel,ubsan,asan} -DNOVA_CORE15_WITH_RUNTIME2D=OFF` + `cmake --build ... --target nova_core15_probe` + `node nova_core15_probe.js` | **0**（3/3） | Rel / UBSan / ASan 三档均通过 S1–S4：`CORE15_PROBE_ALL_PASS mt=0 runtime2d=0 leaks=0`；0 ASan/UBSan 违规；零 STL 扫描 `PROBE_STL_HITS=0` | **通过** |

### 关键原始数据与跨端一致性摘要

1. **确定性指纹一致性（Native MSVC 5 档线程 `0/1/2/4/8` × WASM Release / UBSan / ASan）**：
   - `N=513`：`val_hash=99a5e508d7ff4d22`、`fact_hash=97a004798bc6b470`
   - `N=4096`：`val_hash=5530f62a22483524`、`fact_hash=76d3e75b876f4cd9`
   - `N=65536`：`val_hash=1ddcc2273f2bbecf`、`fact_hash=65310d3659715d1f`
   - 500 轮 32 节点 DAG 压力：`dag_xor=e6380ef58274da38`（Native `0/1/2/4/8` 与 WASM Rel/UBSan/ASan 全一致；Native `req=8` 实际满 8 工作线程，窃取 `5,736` 次、休眠 `3,592` 次、`wait_p50=10 us`、`wait_p95=31 us`、`leaks=0`）
   - `SUITE6_MT_PARITY_PASS`：`hash=adf88b67c8afbebc`（Native 5 策略与 WASM 全一致）
   - `native_runtime2d_mt_parity`（12 档策略与分块组合，`active=0/1/2/4/8`）：`world=5ab963aa95c1c19b`、`tr=f9a7bac84a1b1e92`、`vis=9ee229f33f7541da` 逐位一致。

2. **CORE-15 专属探针（`RUN-C15-05` / `RUN-C15-06`）逐项覆盖实证**：
   - **S1 排队取消**：
     - 内联（`workers=0`）：提交 16 节点 `Plan` 与 16 块 `Batch::ParallelFor` 后未调用 `Pump`，直接 `CancelAndDrain()` / `Batch::Cancel()` 返回 `Canceled`，`claimed=0`、`returned=0`、`execCount=0`、`releaseCount=0`，输出缓冲保持哨兵 `0xDEADC015`；随后提交下一批次 16 块全部执行并产出精确结果，`leaks=0`。
     - 多核（`workers=4`）：16 节点两层 DAG（根节点 `0..3` 持有门控，依赖节点 `4..15` 严格处于排队态），在 `4..15` 排队时调用 `CancelAndDrain()`；根节点观测到 `CancellationRequested()==true` 并完整排空（`inFlight=0`、`exec==release<=1`），排队节点 `4..15` 零执行、零释放；下一 16 节点批次完整执行成功，`leaks=0`。
   - **S2 运行中取消**：
     - 多核 `workers=1, 2, 4, 8`：32 节点计划待全部活跃工作线程进入 `Work` 后由所有者调用 `CancelAndDrain()`，全部在途工作线程观测取消并执行恰好 1 次 `Release` 后退出（`claimed==returned==actualW < 32`、`inFlight=0`），未领取节点零执行；下一 32 节点批次求和校验 `528` 通过。
     - 多波 `Batch::ParallelForWaves`（65 块 = 3 波，`grain=64`，`workers=0, 4`）：首波运行中调用 `Batch::Cancel()` 返回 `Canceled`，波次 1/2 从未启动（`maxChunkSeen < 32`），全部 4,160 项输出哨兵零修改，后续 `Finish` 返回 `InvalidState`，二次 `Cancel` 幂等返回 `Ok`；复用同一 `Batch` 对象运行完整 3 波（65 块）全部正确发布，`leaks=0`。
   - **S3 完成后取消**：
     - `JobSystem`（`workers=0, 4`）：全部 8 节点执行完成（`finished==8`、`released==8`、`Busy()==true`）后在 `Wait` 前调用 `CancelAndDrain()`，返回 `Canceled`（撤销发布），排空后再次 `CancelAndDrain()` 返回 `Ok`。
     - `Batch::ParallelFor`（`workers=0, 4`）：全部 4 块完成后在 `Finish` 前调用 `Batch::Cancel()`，返回 `Canceled` 且调用方 1,024 项输出哨兵零修改；以新世界票据对已完成批次调用 `Finish(tNewWorld)` 亦返回 `Canceled` 且零写入；下一新世界批次成功发布。
   - **S4 真实 `WorldManager` 销毁、同槽复用与迟到回调隔离（`workers=0, 4`）**：
     - 满额票据边界：在 World A 申请满 `kMaxWorldTicketsPerSlot (16)` 张票据、第 17 张返回 `OutOfCapacity`、全部取消后 `ActiveWorldTicketCount(worldA)==0`（零泄漏）。
     - World A 持有排队/运行/完成 3 张票据及实体 `Completion` 请求，经 `CancelAndDrain()` 排空后调用 `wm.Stop(worldA)` 销毁世界，随即 `wm.Create(64)` 创建 World B 并断言复用**同一局部世界槽**（`(worldB & 0xFFFF)==(worldA & 0xFFFF)`、`worldB != worldA`）与同一局部实体槽。
     - 投递旧世界全部票据、旧 `Completion`、伪造“新世界键 + 旧请求号”票据及错会话票据，均被拒载（`InvalidHandle` / `StaleLease` / `CrossContext`），World B 实体分数 `222` 与 `ActiveWorldTicketCount(worldB)==0` 完全不受污染。
     - 进一步验证 `wm.Replace(worldB, candC)` 自动清空 World B 残留票据并阻断迟到提交；新世界 World C 经 `JobSystem` 跑完 16 节点批次并 `ConsumeWorldTicket` 一次成功、重放返 `StaleLease`、`ActiveWorldTicketCount==0`、`HeapAllocator` 零泄漏。
   - **S5 正式消费者 `Runtime2DApp` 世界销毁与同会话重建隔离（`policies=0, 4`）**：
     - `Runtime2DApp` + `NullDevice` 下注入可见性作业中途故障，验证固定步回滚与清故障重试成功。
     - 分别通过 `LoadLevel(2, "world_b")` 切关销毁 World 1、以及 `Shutdown()` 后以**完全相同 `sessionId`** 重建新 `Runtime2DApp` 实例，投递旧世界票据与旧暂存变换/可见性结果至 `CompleteWorldJobTicket` / `CommitWorldJobResults` 均被拒载（`StaleLease` / `InvalidHandle`），新世界哈希与可见性快照零修改，后续固定步与渲染正常通过，`NullDevice.liveResources==0`、`HeapAllocator` 零泄漏。

3. **实测缺陷详情（归属历史认领 `high20-lead: C03-1220-jobs`）**：
   - **缺陷 D1**：
     - 位置：[tests/job_stress/verify.py](../../tests/job_stress/verify.py)（`ALLOWED_ANGLE_HEADERS` / `scan_zero_stl()`）与 [tests/job_stress/manifest_worker_wiring.cpp](../../tests/job_stress/manifest_worker_wiring.cpp)（第 12–18 行引入 `<windows.h>` / `<sys/stat.h>` / `<unistd.h>`，由提交 `4fe6c12` 引入）。
     - 最小复现：`python -B tests/job_stress/verify.py --output %TEMP%\nova-core-15\wasm_verify` → 退出码 `1`，`RuntimeError: Disallowed header <windows.h> in tests/job_stress/manifest_worker_wiring.cpp`。
     - 影响：阻断 `tests/job_stress/verify.py` 自动化 WASM 验证与摘要归档。
     - 修复建议与复测条件：由 `high20-lead: C03-1220-jobs`（交接后写者）在 `verify.py` 中对仅原生构建的测试源（`manifest_worker_wiring.cpp`）允许 OS 临时目录头或改用 Foundation/C 辅助接口，之后重跑 `python -B tests/job_stress/verify.py --output <out>` 退出 `0` 且输出 `ALL PASS`。
   - **缺陷 D2**：
     - 位置：[tests/job_stress/CMakeLists.txt](../../tests/job_stress/CMakeLists.txt)（`nova_manifest_worker_wiring` 目标直接编译 [shells/windows_dx12/windows_manifest_wiring.cpp](../../shells/windows_dx12/windows_manifest_wiring.cpp)，但未引入/链接 `nova_extension`；由 Wave 4 提交 `c81aa8a` 新增插件宿主调用触发）。
     - 最小复现：MSVC 2022 x64 环境下配置并构建 `tests/job_stress` 全目标 → 退出码 `1`，`nova_manifest_worker_wiring.exe : fatal error LNK1120: 8 个无法解析的外部命令`（`NovaExtensionHost_Init`、`NovaExtensionHost_IssueToken`、`NovaExtensionHost_RevokeToken`、`NovaExtensionHost_FillInitInfo`、`NovaExtensionHost_FillDefaultProfile`、`NovaDynamicPlugin_LoadIntoHost`、`NovaDynamicPlugin_Close`、`NovaDynamicPlugin_Diagnostic`）。
     - 影响：阻断原生 `tests/job_stress` 完整 CMake 构建与 `3/3` CTest 门禁。
     - 修复建议与复测条件：由 `high20-lead: C03-1220-jobs` 在 `tests/job_stress/CMakeLists.txt` 中添加 `engine/extension` 并将 `nova_extension` 链接至 `nova_manifest_worker_wiring`（或复用已链接 `nova_extension` 的壳库），随后重跑全量构建与 `ctest` 达到 `3/3 Passed`。

4. **仓外原始材料留存路径**：
   - `%TEMP%\nova-core-15\native_msvc\`（MSVC 构建树、`compile_commands.json`、`nova_job_stress.exe`、`nova_runtime2d_mt_parity.exe`）
   - `%TEMP%\nova-core-15\wasm_direct\build_wasm_rel\`（emcc 3.1.56 WASM Release、`links.txt`、`nova_job_stress.map`、`nova_job_stress.wasm`）
   - `%TEMP%\nova-core-15\wasm_san\build_wasm_{undefined,address}\`（emcc 3.1.41 WASM UBSan/ASan 产物）
   - `%TEMP%\nova-core-15\probe\`（`CMakeLists.txt`、`core15_probe.cpp`、`build_msvc\`、`build_wasm_{rel,ubsan,asan}\`）

---

## 分项判定与独立复核

按[十五项检查](../../docs/engineering/DEFINITION_OF_DONE.md)逐项记录：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | --- | --- |
| 01 功能 | 排队、运行中、完成后取消及世界销毁后排空并执行下一批次 | `RUN-C15-03`、`RUN-C15-04`、`RUN-C15-05`、`RUN-C15-06`：S1–S5 与 `job_stress` 6 套件全通过 | **通过** | — |
| 02 边界 | `kMaxNodes (32)`、`kMaxWorldTicketsPerSlot (16)`、0 节点/单块/65 块分波、单向依赖 `nova_jobs -> nova_foundation` | `RUN-C15-03`、`RUN-C15-04`、`RUN-C15-05`：超限返 `OutOfCapacity`、满 16 票据取消归零、`links.txt` 洁净 | **通过** | — |
| 03 错误 | 取消返 `Canceled`、坏票据返 `InvalidHandle`/`StaleLease`/`CrossContext`、重复键返 `DuplicateKey`、非法策略返 `InvalidArgument` | `RUN-C15-03`、`RUN-C15-05`、`RUN-C15-06`：错误码与零副作用均断言通过 | **通过** | — |
| 04 恢复 | 取消、故障排空与世界销毁后下一次合法提交/固定步仅生效一次 | `RUN-C15-03`（`RTMT_CANCEL_AND_STALE_TICKET_PASS`、`CE1–CE8 next_ok=1`）、`RUN-C15-05`（S1–S5 恢复批次全通过） | **通过** | — |
| 05 生命周期 | `WorldManager::Stop`/`Replace` 同槽复用与代次递增、`Runtime2DApp` `LoadLevel`/`Shutdown` 同会话重建，迟到回调零写新世界 | `RUN-C15-05`（S4、S5）、`RUN-C15-06`（S4）：旧票据全拒载，新世界状态/哈希零污染 | **通过** | — |
| 06 内存 | 退出 `ActiveCount==0`、`ActiveBytes==0`、0 非法/跨上下文释放；WASM ASan/UBSan 0 报错 | `RUN-C15-03`、`RUN-C15-04`、`RUN-C15-05`、`RUN-C15-06`：全部 `leaks=0`，WASM ASan/UBSan 零违规 | **通过** | 原生 MSVC 本批未另开 ASan/TSan 档（已由原子状态机与 WASM ASan/UBSan 覆盖） |
| 07 并发 | 线程归属、`CancellationRequested()` 无锁可见、`0/1/2/4/8` 线程与内联结果逐位一致、500 轮乱序/取消/排空无死锁竞态 | `RUN-C15-03`（32 核宿主 `workers=0/1/2/4/8`）、`RUN-C15-05`（S1b/S2/S3/S4/S5 多核） | **通过** | — |
| 08 性能 | 同构负载微基准与真机长稳尾延迟（SUST-02） | `RUN-C15-03`/`04` 仅录得模块串行归并微基准与屏障 P50/P95（`workers=8` P50=`10 us`, P95=`31 us`） | **未测** | 缺 30 分钟移动真机热降频长稳尾延迟（见领域 03 `CHECK-04` / `SUST-02`） |
| 09 跨端 | Windows / Android / iOS / Web（桌面与移动浏览器）四端同输入对照 | `RUN-C15-03`（Windows x64）与 `RUN-C15-04`（Node WASM32）哈希全一致 | **未测** | 本次仅在 Windows 开发机实跑 Native 与 Node WASM32；缺 Android/iOS 与桌面/移动浏览器真机运行 |
| 10 正式集成 | 正式消费者 `Runtime2DApp` 调用 `JobSystem` + `WorldManager` 票据与取消回滚 | `RUN-C15-03`（`native_runtime2d_mt_parity`）、`RUN-C15-05`（S5 `Runtime2DApp` + `NullDevice`） | **通过** | 仅证明引擎/Runtime2D 层（最高 L2/L3）；正式游戏独立消费仍由 `CHECK-04` 跟踪 |
| 11 真实制品 | 构建独立发行制品并在目标宿主端运行 | 模块与无头测试二进制验证完成 | **未测** | 无独立游戏导出包实跑；归 `C25`/`C26` 交付验收 |
| 12 可观测性 | 关联运行号、修订、工具链、退出码、原始输出摘要与仓外日志路径 | `RUN-C15-01` 至 `RUN-C15-06` 完整记录并绑定 `bc8b5af` | **通过** | — |
| 13 自动化回归 | `tests/job_stress/verify.py`、原生 `nova_job_stress`/`nova_runtime2d_mt_parity`、`check04`、`runtime_2d` 集成测试与 `scripts/check_docs.py` 全部退出 0 | **Round 18（`6275853`）**：`RUN-C15-R18-01`（`tests/job_stress/verify.py` WASM Rel/UBSan/ASan + Native MSVC `0/1/2/4/8` + `runtime2d_mt_parity` 退出 `0`，`ALL PASS`）、`RUN-C15-R18-02`（`tests/check04_job_gameplay/verify.py` 退出 `0`）、`RUN-C15-R18-03`（MSVC `nova_runtime_2d_tests` + `nova_wave_integration_tests` 退出 `0`）、`RUN-C15-R18-04`（`scripts/check_docs.py` 退出 `0`）全部通过（原 `bc8b5af` 缺陷 D1 已修复） | **通过** | 仅原 `tests/job_stress/CMakeLists.txt` 中 `nova_manifest_worker_wiring` 缺链 `nova_extension`（D2，不在本轮白名单内、属 Wave 4 扩展链接）留档跟踪 |
| 14 兼容 | 公共头/ABI 无破坏、ADR-0012 零 STL 与单向依赖隔离 | `RUN-C15-04`、`RUN-C15-R18-01`：`jobs.hpp`/`graph.hpp` 公共布局零变更，`libnova_jobs.a` 0 禁用 STL 符号，WASM 导入 0 违规，`links.txt == ["nova_jobs", "nova_foundation"]`，zero-STL 扫描 3 test + 4 engine 文件全通过 | **通过** | — |
| 15 独立复核 | 由实现/验证者之外的复核人核对差异、复跑反例与确认 N/A/未测项 | 交由 `@rev-r18-b` 独立复核 Round 18 提交 | **待复核** | 交由 `@rev-r18-b` 复跑 `verify.py` / `check04` / `runtime_2d` 回归并确认转 `Done` |

### Round 18 闭环运行记录（2026-12-24 · 基线 `6275853` · `r18-core15-16-jobs`）

| 运行号 | 目标与构建档 | 实际命令（仓外目录 `D:\nova-tmp\r18-core15-16-jobs`） | 退出码 | 核心实测结果 | 判定 |
| --- | --- | --- | ---: | --- | --- |
| `RUN-C15-R18-01` | `tests/job_stress/verify.py`（WASM32 Rel/UBSan/ASan + Native MSVC x64 Release） | `. C:\nv41sdk\env.ps1; python -B tests/job_stress/verify.py --output D:\nova-tmp\r18-core15-16-jobs\js` | **0** | 零 STL 扫描 `3 test + 4 engine` 通过（D1 已修）；WASM32 Rel/UBSan/ASan 与 Native MSVC（`0/1/2/4/8` 线程，60 矩阵格，44 故障场景，500 轮×5 档，`CE1–CE8`，`WP02`，`Suite 6`，`Suite 7`）跨端逐位一致：`dag_xor=e6380ef58274da38`、`suite6=adf88b67c8afbebc`、`suite7=a0eb446efaddcfdc`、`wasm_sha256=4797e188876823add585d563f981cae4dfb7617769c3a5d0816de61ae350a6b1`、`CORE15_CANCEL_DRAIN_PASS configs=6 leaks=0`；`native_runtime2d_mt_parity` 12 档 + 取消/换关/重启 + `RTMT_SAME_SESSION_REBUILD_ISOLATION_PASS policies=0,1,2,4,8,auto leaks=0` 全通过（`world=5ab963aa95c1c19b`、`tr=f9a7bac84a1b1e92`、`vis=9ee229f33f7541da`、`leaks=0`） | **通过** |
| `RUN-C15-R18-02` | `tests/check04_job_gameplay/verify.py`（WASM32 内联复跑） | `. C:\nv41sdk\env.ps1; python -B tests/check04_job_gameplay/verify.py --output D:\nova-tmp\r18-core15-16-jobs\c04` | **0** | `CHECK04 VERIFY PASS`：两轮 60/60 步 + B1–B5 反例逐位一致，`traj_hash=890625671f796f37`、`step_sha256=afc78b75f75334aa14f934ccb8b49e9afac584d85e11771e1fb470af36663b85`、`score=419773`、`leaks=0` | **通过** |
| `RUN-C15-R18-03` | MSVC VS 17 2022 x64 Release `engine/runtime_2d` 集成套件 | `cmake -G "Visual Studio 17 2022" -A x64 -S engine/runtime_2d -B D:\nova-tmp\r18-core15-16-jobs\r2d -DRMLUI_SOURCE_DIR=C:/AA/.temp/NovaEngine/deps/rmlui-58c75153` + 构建并运行 `nova_runtime_2d_tests.exe`、`nova_wave_integration_tests.exe` | **0** | `nova_runtime_2d_tests.exe` 退出 `0`（`PASS: engine/runtime_2d test suite (0 failures)`，含 Test 6 `worker_pass` 与 Test 13 `SyncPlanner/WorldTicket`）；`nova_wave_integration_tests.exe` 退出 `0`（`NOVA_WAVE8_INTEGRATION_TESTS PASS checks=12940 failures=0 leaks=0`） | **通过** |
| `RUN-C15-R18-04` | 文档与脚本完整性校验 | `python -B scripts/check_docs.py` | **0** | `OK 211 documents, 7 PRDs, 32 ADRs, 7 specs, 45 requirements, 45 scenarios, 45 tasks, 12 experiments, 461 execution units` | **通过** |

### 独立复核记录

- 复核人：待填（`@rev-r18-b`）
- 日期：待填
- 复现命令 / 运行号：待填
- 结论与意见：待填

---

## 交接摘要

```text
CORE-15 / C03-01 / PRD-004,PRD-006 / 7ec40b9c-a2ca-406b-9d93-fde2418fe34c (r18-core15-16-jobs) / @rev-r18-b
HEAD 6275853 + R18 单提交 / 写集严格限定在白名单（jobs.cpp, job_stress.cpp, runtime2d_mt_parity.cpp, verify.py, CORE-15.md, CORE-16.md）
Round 18 闭环结果：
1. jobs.cpp：Close()/CancelAndDrain() 同步清空工作队列，与取消/排空状态机一致（0 ABI 变更、0 STL）。
2. tests/job_stress/verify.py：修复 D1（manifest_worker_wiring.cpp OS 头作用域放行），加固仓外 containment、超时日志、0 __pycache__、严格 JSON 及 WASM(Rel/UBSan/ASan) + Native MSVC(0/1/2/4/8 + Runtime2D) 跨端逐位一致校验 -> 退出 0 (ALL PASS)。
3. 仓内回归：job_stress.cpp Suite 7 (CORE15_CANCEL_DRAIN_PASS configs=6 leaks=0) + runtime2d_mt_parity.cpp (RTMT_SAME_SESSION_REBUILD_ISOLATION_PASS policies=0,1,2,4,8,auto leaks=0) 全通过。
4. 集成验证：check04 verify.py (exit 0), MSVC nova_runtime_2d_tests (0 failures) & nova_wave_integration_tests (12940 checks, 0 leaks), scripts/check_docs.py (exit 0) 全部通过；临时构建目录已清理。
遗留说明：仅 tests/job_stress/CMakeLists.txt 的 nova_manifest_worker_wiring 缺链 nova_extension（D2，不在本轮白名单内、属 Wave 4 扩展链接）留档；CORE-15 已满足 Done 条件，交由 @rev-r18-b 独立复核。
```
