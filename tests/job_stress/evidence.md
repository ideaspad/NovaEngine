# M1 Job System 多核并发确定性与故障排空压力验证证据

## JOB-03、JOB-07 至 JOB-09 大批次补充方案

在原有 32 节点单批契约之外，增加可选的 `Batch::ParallelForWaves`。使用者按单波块上限配置，所有输入与候选预分配成功后才会调度。回调只写独占结果，块号和起点均采用全局编号。提交后执行首波，所有者调用 `Finish` 时等待并驱动后续波，校验票据、全量事实排序与查重均通过才发布。取消、迟到、任意一波失败时调用方缓冲保持原值。全量存储开销随元素数线性增长，单线程的 `Finish` 是同步屏障。保留单批入口及容量失败测试。更新 C++ 消费者时需重编包含 `Batch` 定义的目标，C ABI 与存档不变。撤回时调用者切回单批入口并显式处理超限。

### 2026-12-15 补测

本轮修改 `engine/kernel/jobs/` 与 `tests/job_stress/`。在 GameEngine 下执行 `python -B tests/job_stress/verify.py --output C:/AA/.temp/NovaEngine/fix1215/jobs`。MinGW x64 构建、链接图与导入检查通过。新增直接调用入口的 65,536 元素用例，块长 256、每波 17 块，内联与请求 4 Worker 均通过。第 210 块（从 0 开始）失败、首尾跨波重复键、取消、版本过期均验证全量输出未改变。最后一项验证原输入改写后使用冻结数据、输出过小后重试成功。保留 8,193 项单批超限拒绝。原 60 个矩阵格、44 个故障场景、5 档各 500 轮压力复测通过，零泄漏。详见 `run_native.log` 和第二次直接执行的 `early-native.log`。这组回归覆盖任务库，帧阶段接入及端到端成本另验。

同一次验证在 `F:/emsdk` 的 `emcmake` 配置阶段 300 秒超时，停止了该轮滞留的配置进程。改用隔离工具链直接编译运行，Node 单线程大批次、12 个矩阵格、8 个故障场景、500 轮压力通过，零泄漏。对 `run_native.log` 和 `wave-inline.log` 分别调用 `verify.py` 的 `parse_and_verify_run`，两端 `matrix_refs` 一致且 `dag_xor=e6380ef58274da38`。此次未复验 WASM 链接图、ASan、UBSan，以下原始基线不覆盖新增代码。

```powershell
$sdk = "C:/AA/.temp/NovaEngine/TASK-008-03/toolchain/emsdk"
$out = "C:/AA/.temp/NovaEngine/fix1215/jobs"
$env:EM_CONFIG = "$sdk/.emscripten"
$env:EMCC_CORES = "2"
python -B "$sdk/install/emscripten/emcc.py" -std=c++20 -O1 -Wall -Wextra -Werror -ffp-contract=off -fno-rtti -fno-exceptions -DNOVA_SINGLE_THREADED=1 -Iengine/foundation -Iengine/kernel/jobs engine/foundation/nova_foundation.cpp engine/kernel/jobs/jobs.cpp engine/kernel/jobs/graph.cpp tests/job_stress/job_stress.cpp -sENVIRONMENT=node -sWASM_ASYNC_COMPILATION=0 -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1 -o "$out/wave-inline.js"
node "$out/wave-inline.js" > "$out/wave-inline.log"
```

## 原始基线

2026-12-15 · M1 Job System 压力专项 · 对应 [job-system.md](../../docs/job-system.md)、[IMPLEMENTATION.md §2](../../docs/engineering/IMPLEMENTATION.md)、[CPP_STYLE.md](../../docs/engineering/CPP_STYLE.md) 与 [ADR-0012](../../docs/adr/0012-stl-boundary.md)。工作目录 `c:/AA/tools/GameEngine`，唯一写入范围 `tests/job_stress/`（未改动 `engine/foundation/`、`engine/kernel/`）。所有构建树、链接图、日志与汇总 JSON 均位于仓外 `C:/AA/.temp/NovaEngine/job_stress/`。

## 1. 环境与复现命令

| 项目 | 实测版本 / 配置 |
| --- | --- |
| 宿主 | Windows x64，8 硬件线程（`std::thread::hardware_concurrency() == 8`） |
| MinGW x64 | `g++.EXE (GCC) 15.1.0` (`F:/w64devkit/bin/g++.exe`) |
| Emscripten wasm32 | `emcc 3.1.41 (71634e036d20209a5d81c2b2171e145b44de1e12)` (`F:/emsdk/upstream/emscripten`) |
| CMake / Ninja | `cmake version 3.27.0-rc4` / `Ninja 1.13.1` |
| Node / Python | `Node v26.8.1` / `Python 3.11.0` |
| 编译开关 | `-std=c++20 -Wall -Wextra -Werror -fno-rtti -fno-exceptions -ffp-contract=off`（Release `-O2`，Sanitizer `-O1 -g -fno-sanitize-recover=all`） |

复现命令（从 `c:/AA/tools/GameEngine` 执行）：

```powershell
python -B tests/job_stress/verify.py --output C:/AA/.temp/NovaEngine/job_stress
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

仓外归档清单（`C:/AA/.temp/NovaEngine/job_stress/`）：
- 构建目录与链接图：`build_native/`、`build_wasm/`、`build_wasm_undefined/`、`build_wasm_address/`（均含 `links.txt`、`compile_commands.json`、`nova_job_stress.map`）
- 运行与审计日志：`commands.log`、`run_native.log`、`run_wasm.log`、`run_wasm_undefined.log`、`run_wasm_address.log`、`native_pe_imports.log`、`native_nm_jobs.log`、`native_nm_stress_obj.log`、`*_wasm_imports.log`、`summary.json`

## 2. ADR-0012 零 STL 与依赖隔离核验

- **源码扫描**：`tests/job_stress/job_stress.cpp` 仅包含 Foundation/Jobs 头（`<jobs.hpp>`）、C 兼容头（`<stddef.h>`、`<stdint.h>`、`<stdio.h>`、`<string.h>`、`<time.h>`）及 ADR-0012 允许的原子/线程原语（`<atomic>`，Native 下 `<thread>`）。`verify.py` 扫描与 `scripts/check_docs.py` 均 0 违规。
- **直接依赖**：四档构建的 `links.txt` 严格为 `nova_jobs` → `nova_foundation`，未链接 `nova_kernel`、`nova_platform_core`、`nova_scene`、`nova_rhi` 或任何图形/窗口/音频/脚本/物理库。
- **二进制符号与导入**：
  - Native x64 `objdump -p` 仅导入 `KERNEL32.dll` 与 `msvcrt.dll`（PE x86-64）。
  - Native x64 `nm -C` 核查 `libnova_jobs.a` 与 `job_stress.cpp.obj`，零禁用 STL 容器/字符串/算法/函数包装符号（仅含 ADR-0012 允许的 `std::thread`/`std::condition_variable` 及其 libstdc++ 内部 `_State` 入口）。
  - Emscripten wasm32（Release / UBSan / ASan）`WebAssembly.Module.imports` 均无 `webgl`、`audio`、`window`、`canvas`、`glfw`、`SDL` 导入。

## 3. 覆盖矩阵与实测结果

> **线程数说明**：`engine/kernel/jobs/jobs.cpp:85-87` 按 `available = hardware_concurrency() > 1 ? hardware_concurrency() - 1 : 0` 限制后台 Worker 数。在 8 核宿主上，请求 `req = 0 / 1 / 2 / 4 / 8` 分别对应实际 Worker `0 / 1 / 2 / 4 / 7`（`req = 8` 时为 7 个 Worker 线程 + 1 个提交/归并主线程 = 8 线程满载）；Emscripten wasm32 以 `NOVA_SINGLE_THREADED=1` 编译，复用同一 `Plan`/`Chunk`/`Batch` 归并路径（`workers = 0`）。

### 3.1 套件一：513 / 4,096 / 65,536 元素 × 块长 1 / 7 / 64 / 256 乱序完成确定性归并

- **基线对照**：每个规模均同时对照独立顺序 Oracle（`ComputeSequentialOracle`）与 `JobSystem` 单线程内联基线（`req = 0, grain = 256`），逐元素比对 `values[i]`、`facts[i]` 及原子访问计数 `hits[i] == 1`（无遗漏、无重复访问），并对 `Fact` 做逐字段小端规范编码（不含结构体填充字节）计算 `FNV-1a64`。
- **超限预检与分波乱序调度**：
  - 单次 `Batch::ParallelFor` 在 `ceil(N / grain) > kMaxNodes (32)` 或 `resultSlots` 不足时直接预检返回 `ErrorCode::OutOfCapacity` 且回调次数为 `0`；重复 `Fact` 键返回 `ErrorCode::DuplicateKey` 且输出哨兵无写入。
  - `(513, 256)`（3 块）、`(513, 64)`（9 块）、`(4096, 256)`（16 块）单波直派，并验证提交后立即篡改调用方缓冲不影响已冻结输入快照；其余超 32 块组合按每波最多 `32` 块经 `Batch::ParallelFor` 乱序波次派发并做无 STL 归并排序。
- **显式强制乱序完成门控（Native x64，`workers = 4`）**：
  - `(513, 256)`（块长 `256, 256, 1`）强制精确完成顺序 `{2, 0, 1}` 与 `{2, 1, 0}`，校验 `m.completion` 完全匹配且逐项一致。
  - `(513, 64)`（9 块）与 `(4096, 256)`（16 块）动态按最高块号优先释放（实测 `completion[0..1] = 8, 7` 与 `15, 14`，均产生窃取），逐项一致。

| 元素规模 `N` | 块长 `1/7/64/256` 对应块数（波次） | 权威 `val_hash` (`FNV-1a64`) | 权威 `fact_hash` (`FNV-1a64`) | Native (`0/1/2/4/8` 线程) | WASM Release / UBSan / ASan |
| ---: | --- | --- | --- | --- | --- |
| 513 | `513(17) / 74(3) / 9(1) / 3(1)` | `99a5e508d7ff4d22` | `97a004798bc6b470` | 20/20 单元格逐项一致，0 泄漏 | 4/4 × 3 档逐项一致，0 泄漏 |
| 4,096 | `4096(128) / 586(19) / 64(2) / 16(1)` | `5530f62a22483524` | `76d3e75b876f4cd9` | 20/20 单元格逐项一致，0 泄漏 | 4/4 × 3 档逐项一致，0 泄漏 |
| 65,536 | `65536(2048) / 9363(293) / 1024(32) / 256(8)` | `1ddcc2273f2bbecf` | `65310d3659715d1f` | 20/20 单元格逐项一致，0 泄漏 | 4/4 × 3 档逐项一致，0 泄漏 |

### 3.2 套件二：中间块注入失败、安全排空、输入序首错与取消零半批

在 Native 全部 5 档线程配置（共 44 场景）与 WASM 三档（各 8 场景）上全部通过，覆盖：
1. **图装配负例**：读写/写写冲突串行化与读读并行、`A → B → A` 与 3 节点环拒载并输出环链、跨屏障/跨阶段拒载、缺生产者与重复 ID 拒载。
2. **中间块单点失败（`4096` 元素 / `grain = 256`，第 `7/16` 块注入 `IOError`）**：全部已领取块安全排空（`returned == claimed`、`inFlight == 0`），报告 `position == 7`，调用方输出与 `Fact` 4,096 项全部保持哨兵（零半批发布）；紧接重试干净批次立即恢复通过。
3. **多块乱序并发失败 → 按输入序报告首错（Native `req = 2 / 4 / 8`）**：所有 Worker 同时持块后先释放高序号块 `15` 返回 `IOError` 并等待其完成（`m_failed = true`），再释放更小输入序号块返回 `OutOfCapacity`。验证 `Wait` 严格按输入序返回低序号首错、已领取块全部执行且仅释放一次、未领取块零执行：

| 请求线程 `req` | 实际 `workers` | 先完成失败块（`IOError`） | 实际报告首错块（`OutOfCapacity`） | 已领取 / 已排空 | 跳过未领取块 |
| ---: | ---: | ---: | ---: | --- | ---: |
| 2 | 2 | 15 | **0** | `2 / 2` | 14 |
| 4 | 4 | 15 | **1** | `4 / 4` | 12 |
| 8 | 7 | 15 | **1** | `7 / 7` | 9 |

4. **DAG 下游抑制与重入守卫**：16 节点 4 层 DAG 中第 `5` 节点失败，下游 `8/9/12/13` 零执行，已领取节点 `exec == release <= 1`；`NoWaitScope` 及 Worker 内部调用 `Wait`/`CancelAndDrain`/`Submit`/`Stop` 均安全返回 `InvalidState` / `false`。
5. **中途 `Batch::Cancel()`、过期票据与卸载迟到返回反例**：
   - 中途取消返回 `ErrorCode::Canceled`，全部在途块排空且未领取块不执行，输出哨兵零修改，后续 `Finish` 返回 `InvalidState`。
   - `Identity` 四字段（`session`、`world`、`request`、`version`）逐一篡改均返回 `Canceled` 且零发布。
   - 卸载反例（`docs/job-system.md §3`）：中间块失败后调用 `Close()`（新 `Submit` 立即拒绝 `InvalidState`），迟到在途块于 `Close()` 之后返回，`Stop()` 排空后 `inFlight == 0`、每已领取块恰好释放一次、旧世界哨兵零改写、`HeapAllocator` 0 泄漏。

### 3.3 套件三：连续 500 轮屏障唤醒 / 空队列休眠压力（零死锁、零竞态、零双释放）

每档配置连续运行 500 轮，轮换 5 类高压模式：① 单唯一任务多核争抢领取；② 空队列休眠再唤醒；③ 32 节点 4 层 DAG `release/acquire` 依赖可见性核验（断言前置节点 `slotState == 3` 且叶子 XOR 确定性一致）；④ 32 节点满队列宽幅工作窃取 + 并发 `HeapAllocator` 块分配/释放；⑤ 交替中间块失败排空与中途 `CancelAndDrain()`。每个节点以原子 CAS 状态机（`0 → 1 → 2 → 3`）强检测重复执行、竞态与双释放。

| 构建档 | `req` / `workers` | 轮次 | 已领取 / 已排空 | 窃取次数 | 空队列休眠次数 | 屏障等待 P50 / P95 | 32 节点 DAG 校验 `dag_xor` | `HeapAllocator` 分配 / 释放 | 耗时 |
| --- | --- | ---: | --- | ---: | ---: | --- | --- | --- | ---: |
| `native` | `0 / 0` | 500 | `7,452 / 7,452` | 0 | 0 | `1 / 8 µs` | `e6380ef58274da38` | `7,453 / 7,453`（0 泄漏） | 2.5 ms |
| `native` | `1 / 1` | 500 | `7,572 / 7,572` | 0 | 464 | `6 / 25 µs` | `e6380ef58274da38` | `7,573 / 7,573`（0 泄漏） | 146.6 ms |
| `native` | `2 / 2` | 500 | `7,531 / 7,531` | 2,702 | 948 | `13 / 43 µs` | `e6380ef58274da38` | `7,532 / 7,532`（0 泄漏） | 860.8 ms |
| `native` | `4 / 4` | 500 | `7,471 / 7,471` | 4,045 | 2,018 | `21 / 142 µs` | `e6380ef58274da38` | `7,472 / 7,472`（0 泄漏） | 436.3 ms |
| `native` | `8 / 7` | 500 | `7,526 / 7,526` | 4,874 | 4,116 | `27 / 280 µs` | `e6380ef58274da38` | `7,527 / 7,527`（0 泄漏） | 778.1 ms |
| `wasm` | `0 / 0` | 500 | `7,452 / 7,452` | 0 | 0 | `1 / 10 µs` | `e6380ef58274da38` | `7,453 / 7,453`（0 泄漏） | 3.7 ms |
| `wasm_undefined` | `0 / 0` | 500 | `7,452 / 7,452` | 0 | 0 | `2 / 17 µs` | `e6380ef58274da38` | `7,453 / 7,453`（0 泄漏） | 5.0 ms |
| `wasm_address` | `0 / 0` | 500 | `7,452 / 7,452` | 0 | 0 | `1,198 / 18,596 µs` | `e6380ef58274da38` | `7,453 / 7,453`（0 泄漏） | 2,589.2 ms |

所有构建档均满足：`doubleExec == 0`、`doubleRelease == 0`、`raceViolations == 0`、`InvalidDeallocationCount == 0`、`CrossContextDeallocationCount == 0`、`ActiveCount == 0`、`ActiveBytes == 0`。

### 3.4 跨端一致性汇总

- 四档构建（`native`、`wasm`、`wasm_undefined`、`wasm_address`）在三档规模（`513`、`4,096`、`65,536`）与 500 轮 32 节点 DAG 压力上的权威摘要完全一致：
  - 合并规范 SHA-256：`1f857043117dd30c75a482967f2b348952647191380ff5e2d892622588d7e36b`
- 单次端到端耗时：`native` 7.19 s、`wasm` 1.69 s、`wasm_undefined` 4.75 s、`wasm_address` 20.53 s。

## 4. 调试记录与边界说明

- **初次构建修正**：
  1. `nova::Array<T>` 按 Foundation 契约不提供 `operator[]`，改用 `.Data()[i]` 后 Native 零警告通过。
  2. Emscripten 3.1.41 的 libc++ 未提供 `std::atomic_ref`，改为基于 `AllocatorContext` 的零 STL RAII `AtomicU32Array`（`std::atomic<uint32_t>`），在双端与 ASan/UBSan 下 0 泄漏通过。
  3. 强制 3 块乱序测试在 4 Worker 池中 `m.stolen` 合法取值为 `2` 或 `3`（取决于 Worker 0 是否在另外 3 个 Worker 窃取前唤醒），修正为 `m.stolen >= 2 && m.stolen <= 3`。
- **已知环境边界**：
  - 本机 MinGW (`w64devkit` GCC 15.1.0) 未附带 `libtsan` / `libasan` / `libubsan`，且未安装原生 Windows Clang；Native 多线程竞态/双释放由原子 CAS 状态机与 `HeapAllocator` 线程安全计数实测覆盖，内存越界与未定义行为由 Emscripten wasm32 实活 ASan 与 UBSan 全量覆盖。
  - Emscripten 端当前 `engine/kernel/CMakeLists.txt` 以 `NOVA_SINGLE_THREADED=1` 构建（无 SharedArrayBuffer/pthread 浏览器 Worker 池），验证同源内联路径与 Native 多核结果逐位一致。
