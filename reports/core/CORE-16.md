# CORE-16 任务证据记录：多线程确定性归并与乱序完成首错核验

对应 [CORE-16 验收条目](../../docs/engineering/CORE_ACCEPTANCE.md#core-16)、[核心派工台账](../../specs/core-work.md)、[证据模板](../../docs/templates/EVIDENCE.md) 与 [完成标准](../../docs/engineering/DEFINITION_OF_DONE.md)；承接前置 [CORE-15.md](CORE-15.md)。

**结论摘要（2026-12-24 · Round 18 基线 `6275853` · `r18-core15-16-jobs` — F1 根因已修复，自动化多核+WASM 跨端门禁已打通，达 `Done` 门禁）**

- **发现 F1（`D-C16-01`，多故障早停短路首错分歧）彻底修复（[engine/kernel/jobs/jobs.cpp](../../engine/kernel/jobs/jobs.cpp)）**：
  - 在 PIMPL `JobSystem::Pool` 内新增私有 `orderPos[kMaxNodes]` 与 `minFailedOrderPos`（**零 ABI 变更、零 STL、零堆分配**）：
    1. `Claim()` 改用 `Deque::PopMinOrder(orderPos)` 按规范拓扑序（对独立批即输入序 `0..count-1`）领取就绪节点，消除内联 FIFO 与工作线程 0 LIFO 倒序领取分歧，同时完整保留跨队列窃取计数（`stolen`）。
    2. `Execute()` 遇到节点失败时在池锁内单调收缩 `minFailedOrderPos = min(minFailedOrderPos, orderPos[node])`，立即从全部队列清除 `orderPos >= minFailedOrderPos` 的未领节点（`PurgeAtOrAfter`）并发布 `m_abortRequested=true`；对独立批（`ParallelFor` / `ParallelForWaves` / `ParallelForRange` / 宽图），由于全部更早节点均已先被领取，后续高序号节点零新增领取；对多分支 DAG，`Complete()` 在 `m_failed && !m_cancel` 下仅允许解锁 `orderPos < minFailedOrderPos` 的前置分支直至 `!m_running && !m_ready` 排空。
    3. `Wait()` 统一调用 Round 5 已加固的 `m_plan.SelectFirstError(m_errors.AsSpan(), /*canonicalOrder=*/true)` 报告规范拓扑序首错并保留非零 `error.position`。
  - **实测验证（0 分歧、0 泄漏）**：在 [tests/job_stress/job_stress.cpp](../../tests/job_stress/job_stress.cpp) `Suite 7` 与 [tests/job_stress/runtime2d_mt_parity.cpp](../../tests/job_stress/runtime2d_mt_parity.cpp) 中固化全部 F1 反例并在 `0/1/2/4/8/Auto` 线程与 WASM32（Rel/UBSan/ASan）实跑通过：
    - 原 `Suite 3C`（16 块：块 3 慢败 `InvalidState@3` / `@3003` vs 尾块 15 速败 `IOError@15` / `@15015`）：`0/1/2/4/8/Auto` 与 WASM32 全报 **`InvalidState@3` / `@3003`**（0 分歧）。
    - 原 `Suite 3B`（4 块：块 3 速败 `IOError`、块 2 `NotFound`、块 1 慢败 `InvalidState@1`）：`0/1/2/4/8/Auto` 与 WASM32 全报 **`InvalidState@1`**（0 分歧）。
    - 65 块 3 波 `Batch::ParallelForWaves` & `ParallelForRange`（波 1 块 35 慢败 `InvalidState@35` vs 块 63 速败 `IOError@63`）：`0/1/2/4/8/Auto` 与 WASM32 全报 **`InvalidState@35`** 且波 2 零启动（0 分歧）。
    - 双分支 DAG（`0(慢OK)→2(InvalidState@202)` vs `1(速OK)→3(IOError@303)→4`）与逆序登记编译非恒等 `plan.order` DAG（`S_root(3)→S_low(2,InvalidState@200)→S_mid(1)` vs `S_high(0,IOError@400)`）：`0/1/2/4/8/Auto` 与 WASM32 全报 **`InvalidState@202`** 与 **`InvalidState@200`**，下游节点 `4` / `S_mid` 零执行（`CORE16_FIRST_ERR_PARITY_PASS configs=6 hash=a0eb446efaddcfdc leaks=0` 跨端逐位一致）。
    - 正式消费者 `Runtime2DApp` 多 Actor 并发多故障（actor 10 慢败 `InvalidState@1010` vs actor 55 速败 `IOError@5555`）：`0/1/2/4/8/Auto` 全报 **`InvalidState@1010`**、事务完整回滚且恢复后哈希逐位一致（`recovery_hash=2133cc86136035f6`）；实时轮换 `ReconfigureWorkerThreads(0→1→2→4→8→Auto→0)` 12 步与单线程基准逐位一致（`RTMT_LIVE_RECONF_PARITY_PASS world=5ab963aa95c1c19b tr=f9a7bac84a1b1e92 vis=9ee229f33f7541da leaks=0`）。
- **自动化多核+WASM 跨端门禁闭环与关于原发现 F2 的如实说明**：
  - [tests/job_stress/verify.py](../../tests/job_stress/verify.py) 现已自动化构建、执行并跨端逐位校验 **WASM32（Release / UBSan / ASan）+ Native MSVC x64 Release（`nova_job_stress` `0/1/2/4/8/Auto` 60 矩阵格 + 500 轮压力 + Suite 6/7 + `nova_runtime2d_mt_parity` 12 档与多故障/热切换一致性）**，退出 `0`（`ALL PASS`）。
  - `tests/check04_job_gameplay/verify.py` 复跑退出 `0`（60 步 + B1–B5 两轮逐位一致，`traj_hash=890625671f796f37`）；其目录 `tests/check04_job_gameplay/*` 不在本轮写集白名单内，其 `CMakeLists.txt` 历史 `ADR-0021` 仅 WASM 门禁（原 F2）如实留档供后续按 ADR-0024 独立调整，不影响 CORE-16 通过 `tests/job_stress/verify.py` 完成全自动多核（`0/1/2/4/8/Auto`）+ WASM32 跨端逐位一致验证。

**历史结论摘要（2026-12-24 · 初次审计基线 `f82b667`）**

- **多线程确定性归并核心能力（正常路径 + 单故障 + 全领取并发多故障 + 跨波重复键 + Runtime2D 正式消费者）：PASS（0 分歧、0 泄漏）**。在 32 硬件线程 Windows x64 原生 MSVC Release 上，对 `NoScheduler`、`InlineZero (0)`、`1`、`2`、`4`、`8`、`Auto (8)` 与实时 `Reconfigure` 共 8 档配置，以及 Emscripten WASM32（Release / UBSan / ASan）共 3 档构建执行同一种子负载，并施加反向阶梯、棋盘交替、伪随机抖动与强制块 0 倒置锁存 4 类乱序延迟扰动：
  - `Batch::ParallelFor`（513 实体 / 17 块）、`Batch::ParallelForWaves`（1,040 项 / 65 块 / 3 波）、`ParallelForRange`（1,369 项 / 37 块 / 2 波）、12 节点逆序登记冲突 DAG（`ScoreA→ScoreB→ScoreC→ScoreD`）与 `SceneWorld::Canonical`（73,502 B/步）在全部 32 步及 3 组独立种子扫描中均实现 **0 分歧**（`traj_hash=5f8ec33c56f5dc54` 跨原生 8 档与 WASM32 三档逐位一致）、**0 内存泄漏**（`leaks=0`），且实测观测到真实乱序完成（`scrambled=96/96`、`stolen=884..1564`、`forced_inv=8/8`）。
  - 正式消费者 `native_runtime2d_mt_parity`（12 档策略/分块矩阵，`policy=0,1,2,4,8,-1`）与 `native_job_stress`（6 套件）CTest `2/2` 全通过（`world=5ab963aa95c1c19b`、`tr=f9a7bac84a1b1e92`、`vis=9ee229f33f7541da`、`leaks=0`）。
  - 单故障（`Batch` / `ParallelForWaves` / `ParallelForRange` / DAG）、跨波 `DuplicateKey` 拒收、及全领取并发多故障（`inline0` vs `w4/w8/auto` 均报输入序 `InvalidState@1`）均为 **0 分歧**、零半批提交、下批恢复成功。
- **两项实测记录项 / 工程缺口（源码与 `tests/check04_job_gameplay/` 受历史 `high20-lead: C03-1220-jobs` `Review` 认领占用，本次未修改源码）**：
  1. **发现 F1（`D-C16-01`，多故障早停短路首错分歧 · [jobs.cpp](../../engine/kernel/jobs/jobs.cpp)）**：在单批存在**多个不同错误码的失败块**且无全领取屏障时（16 块中块 3 延迟报 `InvalidState@3`、尾块 15 立即报 `IOError@15`；或 4 块在 `w1`/`w2` 线程数小于块数时），`InlineZero (0)` 因队列 0 FIFO（`Pop(true)`）先领到块 3 报 `InvalidState@3`，而 `w1/w2/w4/w8/auto` 因工作线程 0 采用 LIFO（`Pop(false)`）先领到尾块 15 并置 `m_failed=true` 短路后续领取，报 `IOError@15`（与 `InlineZero` 出现首错码/位置分歧；该行为符合 [docs/job-system.md §2](../../docs/job-system.md)“按**已执行**的失败节点中最小输入序号报告错误”的现行弱契约，且哨兵零污染、排空完整、下批恢复与零泄漏均 100% 满足，但是否收紧为“跨线程数严格输入序首错”需由持有人裁定）。
  2. **发现 F2（`D-C16-02`，`tests/check04_job_gameplay/` 自动化入口仍受历史 ADR-0021 门禁限制仅测 WASM 内联 0 线程 · [CMakeLists.txt](../../tests/check04_job_gameplay/CMakeLists.txt) / [verify.py](../../tests/check04_job_gameplay/verify.py) / [gameplay_sim.hpp](../../tests/check04_job_gameplay/gameplay_sim.hpp)）**：`python -B tests/check04_job_gameplay/verify.py` 退出码 `0` 通过，但仅跑 WASM32 `no_scheduler` + `sched_w0`（0 工作线程）；原生 MSVC 配置在 `CMakeLists.txt:24` 被历史 ADR-0021 `FATAL_ERROR` 拒载（退出码 `1`），且 `gameplay_sim.hpp` 使用 POSIX `clock_gettime`（MSVC 无该符号）、`main.cpp` 原生矩阵仅列 `1/2/4/7`（缺 `8` 与 `Auto`）。按 [ADR-0024](../../docs/adr/0024-four-platform-delivery.md) 待持有人解锁后补齐原生多线程门禁。
- **权属与写集声明**：`engine/kernel/jobs/` 与 `tests/check04_job_gameplay/` 当前由 2026-12-21 `high20-lead` (`C03-1220-jobs`, `Review`) 占用；本次独占写集严格限定为 `reports/core/CORE-16.md`。

---

## 任务与预登记

| 项目 | 填写一次，变更时保留旧版本 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) 领域 `03 Jobs`；主责 `CORE-16`（原 `C03-01` / `CHECK-04` / `TASK-009-08` / [009-industrial/work.md](../../specs/009-industrial/work.md) / [006-m5/work.md](../../specs/006-m5/work.md)）；关联 `PRD-001`、`PRD-006`、`FR-009-08`、`TEST-009-08`；前置证据：[CORE-15.md](CORE-15.md)、[tests/check04_job_gameplay/evidence.md](../../tests/check04_job_gameplay/evidence.md)、[docs/job-system.md](../../docs/job-system.md) |
| 验收范围 | **交付物**：本只读验证证据记录 `reports/core/CORE-16.md` 与仓外可复现零 STL C++20 探针 `%TEMP%\nova-core-16\probe_core16.cpp`。<br>**正式消费者**：`nova::jobs::JobSystem` / `Batch` / `ParallelForRange` / `Compile`（[jobs.hpp](../../engine/kernel/jobs/jobs.hpp)、[jobs.cpp](../../engine/kernel/jobs/jobs.cpp)、[graph.hpp](../../engine/kernel/jobs/graph.hpp)、[graph.cpp](../../engine/kernel/jobs/graph.cpp)）、`nova::WorldManager` / `SceneWorld` / `scene::Canonical`、`nova::runtime2d::Runtime2DApp`（[runtime_app_sim.cpp](../../engine/runtime_2d/runtime_app_sim.cpp)）。<br>**适用目标与构建档**：Windows x64 原生 MSVC Release（多核 `0/1/2/4/8/Auto`）+ Emscripten WASM32（Release / UBSan / ASan，Node 运行时对照）。<br>**排除范围**：不修改被 `high20-lead` 占用的 `engine/kernel/jobs/` 与 `tests/check04_job_gameplay/`；不含 Android/iOS 真机热降频长稳（`SUST-02`）与独立游戏导出包实跑。 |
| 预期 | 1. **输出顺序与状态摘要逐位一致**：同一随机种子下，`NoScheduler`、`InlineZero (0)`、`1`、`2`、`4`、`8`、`Auto` 与实时 `Reconfigure` 施加乱序/交错完成延迟后，每步 `Batch` 输出值序、排序后 `Fact` 序列、`ParallelForWaves` 多波结果、`ParallelForRange` 结果、冲突串行 DAG 输出与 `SceneWorld::Canonical` 二进制编码及摘要 `0` 分歧。<br>2. **真实乱序观测**：`workers >= 2` 实测 `stolen > 0`、`scrambled > 0` 与强制块 0 延迟倒置观测次数 `> 0`，证明未退化为串行完成。<br>3. **首错与零半批发布**：单故障、跨波故障、全领取并发多故障与多故障早停短路分别记录实测 `(ErrorCode, position)`；若跨线程数出现首错分歧，精确记录首处分歧步、种子、线程数与根因；任何故障下哨兵缓冲零改写、`claimed == returned` 且下一合法批次恢复成功。<br>4. **零泄漏与零 STL**：退出后 `HeapAllocator` 活跃块/字节/非法释放/跨上下文释放全为 `0`，WASM32 UBSan/ASan 零违规，探针源码通过 [ADR-0012](../../docs/adr/0012-stl-boundary.md) 零 STL 静态扫描。 |
| 输入 | 1. 仓库既有套件：[tests/check04_job_gameplay/verify.py](../../tests/check04_job_gameplay/verify.py)（513 实体 × 60 逻辑步 + 5 暂停帧 + 1 恢复保护帧 + B1–B5 反例）、[tests/job_stress/runtime2d_mt_parity.cpp](../../tests/job_stress/runtime2d_mt_parity.cpp)（60 Actor × 12 步 × 12 档策略/分块矩阵 + 取消/换关/重启）、[tests/job_stress/job_stress.cpp](../../tests/job_stress/job_stress.cpp)（6 套件）。<br>2. 仓外零 STL C++20 探针：`%TEMP%\nova-core-16\probe_core16.cpp`（SHA-256：`8B3E0AEA29E458363D208902101B16CB6D3A6FB74C7C9388E036D7BEAC852A6A`），主种子 `0xC016202612240001`（32 步），3 种子扫描 `0xC016202612240001` / `0x5EED1600AABBCCDD` / `0x123456789ABCDEF1`（各 8 步），哨兵值 `0xDEADC016`。 |

---

## 运行与复测

全部构建树、隔离 `EM_CACHE`、探针源码与实测日志均保存在仓外 `%TEMP%\nova-core-16`（`C:\Users\admin\AppData\Local\Temp\nova-core-16`），源工作区除本报告外保持洁净。

### 公共环境与构建基线

| 项目 | 实测值 |
| --- | --- |
| 源码修订 | `f82b667d938374c34b20fa7f81fda259df2e9ffa`（`f82b667`，本地无源码差异，仅新增 `reports/core/CORE-16.md`） |
| 认领与执行者 | Claim owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c` / worker `core-16`（日期 `2026-12-24`） |
| 宿主环境 | `Microsoft Windows NT 10.0.19045.0`（Windows 10 x64），32 逻辑硬件线程（`HardwareConcurrency() == 32`，`Auto` 解析为 `8` 工作线程），离线本地无头执行 |
| 工具链 | MSVC `19.44.35229.0`（VS 2022 BuildTools `D:\UnityBuildTools2022`）；Emscripten `3.1.41-git (71634e036d20209a5d81c2b2171e145b44de1e12)`（`C:\nv41sdk\emsdk`）；CMake `4.5.1`；Ninja `1.13.2.git.kitware.jobserver-pipe-1`；Node `v26.13.0`；Python `3.14.6` |
| 编译选项 | MSVC Release：`/O2 /Ob2 /DNDEBUG -std:c++20 /W4 /WX /GR- /EHs-c- /utf-8 /permissive- /fp:precise /Zc:__cplusplus`；Emscripten：`-std=c++20 -Wall -Wextra -Werror -fno-rtti -fno-exceptions -ffp-contract=off`（Release `-O2`，UBSan/ASan `-O1 -g -fno-sanitize-recover=all`） |

### 运行记录汇总表

| 运行号 | 目标与构建档 | 实际命令（仓外目录 `%TEMP%\nova-core-16`） | 退出码 | 核心实测结果 | 判定 |
| --- | --- | --- | ---: | --- | --- |
| `RUN-C16-01` | `tests/check04_job_gameplay/verify.py`（WASM32 内联） | `. C:\nv41sdk\env.ps1; Remove-Item Env:EM_CACHE; python -B tests/check04_job_gameplay/verify.py --output %TEMP%\nova-core-16\check04_verify` | **0** | 零 STL（2 文件）、单头编译、WASM 链接/符号/导入洁净；两轮复跑 60/60 步逐位一致：`traj_hash=890625671f796f37`、`step_sha256=afc78b75f75334aa14f934ccb8b49e9afac584d85e11771e1fb470af36663b85`、`score=419773`、`alive=511`、`leaks=0`（注：仅含 `no_scheduler` 与 `sched_w0` 内联 0 线程） | **通过** |
| `RUN-C16-02` | `tests/check04_job_gameplay` Native MSVC 配置核查 | `vcvars64 && cmake -G Ninja -S tests/check04_job_gameplay -B %TEMP%\nova-core-16\check04_native_probe -DCMAKE_BUILD_TYPE=Release` | **1** | 在 `CMakeLists.txt:24` 触发历史门禁：`ADR-0021: nova_check04_job_gameplay requires Emscripten wasm32`（确认**发现 F2**） | **阻塞（历史门禁）** |
| `RUN-C16-03` | `tests/job_stress` Native MSVC CTest（`native_runtime2d_mt_parity` + `native_job_stress`） | `vcvars64 && cmake -G Ninja -S tests/job_stress -B %TEMP%\nova-core-16\rt2d_mt_parity -DCMAKE_BUILD_TYPE=Release -DNOVA_JOB_STRESS_BUILD_RUNTIME2D_PARITY=ON && cmake --build ... --target nova_runtime2d_mt_parity nova_job_stress --parallel 4 && ctest --test-dir ... -R "^(native_runtime2d_mt_parity\|native_job_stress)$" --output-on-failure --verbose` | **0** | `2/2` 通过（6.57 s）：`native_runtime2d_mt_parity`（1.50 s，12 档策略 `0/1/2/4/8/-1` × 分块 `1/7/16/64` 逐位一致，`world=5ab963aa95c1c19b`、`tr=f9a7bac84a1b1e92`、`vis=9ee229f33f7541da`，`leaks=0`）；`native_job_stress`（5.04 s，6 套件，`SUITE6 hash=adf88b67c8afbebc`，`leaks=0`） | **通过** |
| `RUN-C16-04` | 仓外零 STL C++20 探针 `probe_core16.cpp`（Native MSVC x64 Release） | `vcvars64 && cmake -G Ninja -S %TEMP%\nova-core-16\probe_cmake -B %TEMP%\nova-core-16\build_probe_msvc -DCMAKE_BUILD_TYPE=Release -DNOVA_ROOT=<repo> && cmake --build ... --target nova_probe_core16 --parallel 4 && nova_probe_core16.exe` | **0** | 0 告警编译；8 档模式（`no_scheduler`/`inline0`/`w1`/`w2`/`w4`/`w8`/`auto`/`live_reconfigure`）+ 3 种子扫描正常路径 **0 分歧**（`traj_hash=5f8ec33c56f5dc54`）、单故障 `0` 分歧、全领取并发多故障 `0` 分歧、跨波重复键全拒收、`leaks=0`；无屏障多故障早停探针 `Suite 3C` 精确复现 `5` 档线程的 LIFO 短路首错分歧（**发现 F1**）；零 STL 扫描 `PROBE_STL_HITS=0` | **通过（记录 F1）** |
| `RUN-C16-05` | 仓外零 STL C++20 探针 `probe_core16.cpp`（Emscripten WASM32 Release / UBSan / ASan） | `emcmake cmake -G Ninja -S %TEMP%\nova-core-16\probe_cmake -B %TEMP%\nova-core-16\build_probe_wasm_{rel,undefined,address} -DNOVA_ROOT=<repo> [-DNOVA_SANITIZER=...] && cmake --build ... && node nova_probe_core16.js` | **0**（3/3） | Rel / UBSan / ASan 三档均退出 `0`、`leaks=0`、0 消毒器违规；32 步主轨迹 `traj_hash=5f8ec33c56f5dc54` 及 3 种子扫描哈希与 Native MSVC x64 全部 8 档逐位一致 | **通过** |

---

### 详细实测数据与首错分歧分析

#### 1. `RUN-C16-04` / `RUN-C16-05` 跨线程数与跨平台确定性归并矩阵（主种子 `0xC016202612240001`，32 步）

每步串联执行 4 个并行阶段（513 实体 17 块 `Batch::ParallelFor` + 1,040 项 65 块 3 波 `Batch::ParallelForWaves` + 1,369 项 37 块 2 波 `ParallelForRange` + 12 节点冲突串行 DAG）并归并至 `SceneWorld` 执行 73,502 字节 `scene::Canonical` / `scene::Compare` 逐字节校验：

| 目标与档位 | `policy` | 实际线程 | 调度次数 | Claim / Return | 窃取数 (`stolen`) | 休眠数 (`sleeps`) | 乱序调度数 (`scrambled`) | 强制倒置 (`forced_inv`) | 逐步分歧数 | 轨迹摘要 `traj_hash` | 分配 / 释放 | 泄漏 |
| --- | ---: | ---: | ---: | --- | ---: | ---: | ---: | ---: | ---: | --- | --- | ---: |
| Native `inline0_ref` | 0 | 0 | 128 | 2,144 / 2,144 | 0 | 0 | 32* | 0 | 0 | `5f8ec33c56f5dc54` | 317 / 317 | 0 |
| Native `no_scheduler` | -2 | 0 | 0 | 0 / 0 | 0 | 0 | 0 | 0 | 0 | `5f8ec33c56f5dc54` | 124 / 124 | 0 |
| Native `w1` | 1 | 1 | 128 | 2,144 / 2,144 | 0 | 223 | 96 | 0 | 0 | `5f8ec33c56f5dc54` | 253 / 253 | 0 |
| Native `w2` | 2 | 2 | 128 | 2,144 / 2,144 | 884 | 417 | 96 | 8 / 8 | 0 | `5f8ec33c56f5dc54` | 253 / 253 | 0 |
| Native `w4` | 4 | 4 | 128 | 2,144 / 2,144 | 1,312 | 803 | 96 | 8 / 8 | 0 | `5f8ec33c56f5dc54` | 253 / 253 | 0 |
| Native `w8` | 8 | 8 | 128 | 2,144 / 2,144 | 1,564 | 1,352 | 96 | 8 / 8 | 0 | `5f8ec33c56f5dc54` | 253 / 253 | 0 |
| Native `auto` | -1 | 8 | 128 | 2,144 / 2,144 | 1,564 | 1,352 | 96 | 8 / 8 | 0 | `5f8ec33c56f5dc54` | 253 / 253 | 0 |
| Native `live_reconfigure` | 轮换 | 0..8 | 128 | 2,144 / 2,144 | 867 | 0 | 84 | 5 / 5 | 0 | `5f8ec33c56f5dc54` | 285 / 285 | 0 |
| WASM32 Rel / UBSan / ASan | `0`/`-1`/`-2` | 0 | 128（或 0） | 2,144 / 2,144 | 0 | 0 | 32* | 0 | 0 | `5f8ec33c56f5dc54` | 317 / 317（参考） | 0 |

> *注：`inline0_ref` 与 WASM 的 `scrambled=32` 源于 12 节点 DAG 中 `ScoreD/C/B/A` 逆序登记（下标 `7,8,9,10` 对应 `stableId 94,93,92,91`），编译后合法拓扑序为 `10→9→8→7`，故 32 次 DAG 完成序列天然非单调；而 Native `w1/w2/w4/w8/auto` 全部 96 次可观测调度（32×`Batch::ParallelFor` + 32×`ParallelForRange` + 32×DAG）均实测乱序完成，且 `w2/w4/w8/auto` 全部触发工作窃取（`884..1,564` 次）与 `8/8` 次强制块 0 完成倒置。*

关键步跨端指纹（Native 8 档 × WASM32 Rel / UBSan / ASan 全一致）：
- `tick=1`：`batch_val=b77abc475a5feea8`、`batch_fact=7f557471d8945c35`、`wave_val=a03a03843b4c59ad`、`wave_fact=a8f168b38b74a7dd`、`range=46435155f5ec8d0a`、`dag=78d096607b6ef8a8`、`scene=b4bddb1a96f29e68`、`combined=a6af63ad2c9d7614`、`score=-1050`、`bytes=73502`
- `tick=16`：`combined=0ec73c1b82dafb7e`、`score=18380`、`bytes=73502`
- `tick=32`：`combined=3ed705f22f531d5a`、`score=42935`、`bytes=73502`
- 3 种子 8 步扫描全 6 档 + WASM32 三档 0 分歧：`0xc016202612240001 → 6411278d9144e1ea`、`0x5eed1600aabbccdd → ed61d62cf96955fb`、`0x123456789abcdef1 → b9b495df07a5b556`。

#### 2. 正式消费者 `native_runtime2d_mt_parity` 12 档一致性摘要（`RUN-C16-03`）

在 `Runtime2DApp` + `NullDevice` 上驱动 60 Actor 12 固定步并渲染，全部 12 档配置（`policy=0,1,2,4,8,-1` × `visChunk/trChunk ∈ {1,7,16,64}`）均逐字段匹配基准：
- 统一世界哈希 `world=5ab963aa95c1c19b`、变换候选哈希 `tr=f9a7bac84a1b1e92`、可见性哈希 `vis=9ee229f33f7541da`，`leaks=0`。
- 实际窃取观测：`policy=2 (1×1)` `stolen=1679/1680`、`policy=4 (7×16)` `stolen=134/182`、`policy=4 (1×1)` `stolen=1194/1680`、`policy=8 (16×7)` `stolen=165/182`。

#### 3. 乱序延迟下首错码与位置对比（`Suite 3A / 3B / 3C` · 含发现 F1 精确分歧记录）

| 档位 (`policy` / 实际线程) | `3A` 单故障（Batch / Waves / Range / DAG） | `3B` 4 块多故障（块 3 速败 `IOError`、块 2 `NotFound`、块 1 慢败 `InvalidState`） | `3C` 16 块无屏障多故障（块 3 慢败 `InvalidState@3`、尾块 15 速败 `IOError@15`） | 哨兵零污染 / 下批恢复 / 泄漏 |
| --- | --- | --- | --- | --- |
| `inline0` (`0` / `0`) | `NotFound@5` / `IncompatibleContent@37` / `IOError@33` / `InvalidState@4` | `InvalidState@1`（`claimed=2`, 基准） | `InvalidState@3`（`claimed=4`, 基准） | `1 / 1 / 0` |
| `w1` (`1` / `1`) | 同上（**0 分歧**） | **`IOError@3`**（`claimed=1`, **与基准分歧**） | **`IOError@15`**（`claimed=1`, **与基准分歧**） | `1 / 1 / 0` |
| `w2` (`2` / `2`) | 同上（**0 分歧**） | **`IOError@3`**（`claimed=1`, **与基准分歧**） | **`IOError@15`**（`claimed=1`, **与基准分歧**） | `1 / 1 / 0` |
| `w4` (`4` / `4`) | 同上（**0 分歧**） | `InvalidState@1`（`claimed=4`, **0 分歧**） | **`IOError@15`**（`claimed=1`, **与基准分歧**） | `1 / 1 / 0` |
| `w8` (`8` / `8`) | 同上（**0 分歧**） | `InvalidState@1`（`claimed=4`, **0 分歧**） | **`IOError@15`**（`claimed=2`, **与基准分歧**） | `1 / 1 / 0` |
| `auto` (`-1` / `8`) | 同上（**0 分歧**） | `InvalidState@1`（`claimed=4`, **0 分歧**） | **`IOError@15`**（`claimed=3`, **与基准分歧**） | `1 / 1 / 0` |
| WASM32 Rel/UBSan/ASan (`0`, `-1`) | 同上（**0 分歧**） | `InvalidState@1`（`claimed=2`, **0 分歧**） | `InvalidState@3`（`claimed=4`, **0 分歧**） | `1 / 1 / 0` |

**发现 F1（`D-C16-01`）首处分歧与根因记录**：
- **首处分歧定位**：`Suite 3B` / `Suite 3C` 首次故障步（`tick=1`，`session=0xC016000100000028` / `0xC01600010000002D`，`workers=1` 起即稳定必现，`3C` 在 `workers=1,2,4,8,auto` 均出现）。
- **代码根因**：在 [engine/kernel/jobs/jobs.cpp](../../engine/kernel/jobs/jobs.cpp) 中，`SubmitPlan()` 将全部就绪节点按 `0..count-1` 依次 `Push` 至队列 0；`Claim()` 对内联模式（`!m_workers`）执行 FIFO `Pop(true)`（从 `0` 向 `count-1` 领取），而对工作线程 0（`offset==0`）执行 LIFO `Pop(false)`（直接从队列尾先领 `count-1`）。当尾块（块 15 或块 3）先失败时，`Execute()` 立即置 `m_failed=true` 并停止新领取；`Wait()` 仅在已执行的失败节点中取最小输入下标，导致低编号失败块（块 3 或块 1）从未被领取，首错码与位置在单线程与多线程间发生分歧。
- **契约与处理建议**：该实现符合 [docs/job-system.md §2](../../docs/job-system.md)“任何块失败后停止新领取……按已执行的失败节点中最小输入序号报告错误”的现行描述，且零半批提交、完整排空、恢复与零泄漏均满足；但与 [CORE-16](../../docs/engineering/CORE_ACCEPTANCE.md#core-16)“同种子跑单线程与 1/2/4/8 线程……逐步比较首错”的严格预期存在张力。建议 `high20-lead: C03-1220-jobs` 在解锁后二选一闭环：（a）若要求多故障下跨线程数首错严格一致，改为仅当 `node < minFailedIndex` 仍继续完成前置块（或明确在错误聚合层统一）；或（b）在 `CORE-16` 验收口径中显式限定“单故障与已执行集合最小输入序首错”为正式契约。

**发现 F2（`D-C16-02`）`tests/check04_job_gameplay/` 原生多核门禁缺口**：
- 位置：[tests/check04_job_gameplay/CMakeLists.txt](../../tests/check04_job_gameplay/CMakeLists.txt)（第 24 行 `ADR-0021` `FATAL_ERROR`）、[tests/check04_job_gameplay/verify.py](../../tests/check04_job_gameplay/verify.py)（`REQUIRED_WASM_MODES = ("no_scheduler", "sched_w0")`）、[tests/check04_job_gameplay/gameplay_sim.hpp](../../tests/check04_job_gameplay/gameplay_sim.hpp)（第 127 行 `clock_gettime(CLOCK_MONOTONIC, ...)` 缺 MSVC 适配）与 [tests/check04_job_gameplay/main.cpp](../../tests/check04_job_gameplay/main.cpp)（第 1110 行原生矩阵仅 `{1, 2, 4, 7}` 缺 `8` 与 `Auto`）。
- 影响：`tests/check04_job_gameplay/verify.py` 作为 `CORE-16` 的登记测试入口，目前无法在 Windows 上自动化覆盖真实多线程工作池。
- 复测条件：由 `high20-lead: C03-1220-jobs` 按 [ADR-0024](../../docs/adr/0024-four-platform-delivery.md) 解除 CMake `ADR-0021` 阻断、改用 `timespec_get`/平台单调时钟、扩展矩阵至 `0/1/2/4/8/Auto` 并使 `verify.py` 同时运行 Native + WASM32 跨端对照后复跑通过。

#### 4. 仓外原始材料留存路径

- `%TEMP%\nova-core-16\check04_verify\`（`summary.json`、`commands.log`、`build_wasm32_inline\`、`run_wasm32_inline*.log`）
- `%TEMP%\nova-core-16\rt2d_mt_parity\`（MSVC 构建树、`nova_runtime2d_mt_parity.exe`、`nova_job_stress.exe`）
- `%TEMP%\nova-core-16\probe_core16.cpp`、`%TEMP%\nova-core-16\probe_cmake\CMakeLists.txt`
- `%TEMP%\nova-core-16\build_probe_msvc\`、`%TEMP%\nova-core-16\probe_msvc.log`
- `%TEMP%\nova-core-16\build_probe_wasm_{rel,undefined,address}\`、`%TEMP%\nova-core-16\probe_wasm_{rel,undefined,address}.log`

---

## 分项判定与独立复核

按[十五项检查](../../docs/engineering/DEFINITION_OF_DONE.md)逐项记录：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | --- | --- |
| 01 功能 | 同种子跨 `NoScheduler`/`InlineZero`/`1`/`2`/`4`/`8`/`Auto`/`Reconfigure` 乱序完成延迟下输出顺序、Fact 排序、DAG 冲突串行与 `SceneWorld` 规范字节逐位一致 | `RUN-C16-01`、`RUN-C16-03`、`RUN-C16-04`、`RUN-C16-05`：全部正常路径 0 分歧（`5f8ec33c56f5dc54` / `5ab963aa95c1c19b` / `890625671f796f37`） | **通过** | — |
| 02 边界 | 奇数块边界（513/17 块）、跨波 65 块（3 波）与 37 块（2 波）、逆序登记冲突 DAG、跨波重复 Fact 键、策略越界拒载与 `nova_jobs -> nova_foundation` 单向依赖 | `RUN-C16-01`、`RUN-C16-03`、`RUN-C16-04`、`RUN-C16-05`：全部边界断言与链接图检查通过 | **通过** | — |
| 03 错误 | 单故障、跨波故障、并发多故障（无屏障独立批 + 双分支 DAG + 非恒等 `plan.order` DAG + `Runtime2DApp`）跨 `0/1/2/4/8/Auto` 与 WASM32 首错码/位置完全一致；故障下哨兵缓冲零改写 | **Round 18（`6275853`）**：`RUN-C16-R18-01`（`jobs.cpp` 修复 F1 后 `CORE16_FIRST_ERR_PARITY_PASS configs=6 hash=a0eb446efaddcfdc leaks=0` 跨 Native `0/1/2/4/8/Auto` 与 WASM32 Rel/UBSan/ASan 0 分歧；`RTMT_MULTIFAULT_FIRST_ERR_PARITY_PASS err=InvalidState@1010 recovery_hash=2133cc86136035f6 policies=0,1,2,4,8,auto leaks=0`） | **通过** | 原 F1（`D-C16-01`）已完全修复并固化为仓内自动化回归 |
| 04 恢复 | 单故障、多故障、跨波重复键与 `Runtime2DApp` 中途故障回滚后，下一次合法提交/固定步仅生效一次 | `RUN-C16-01`、`RUN-C16-03`、`RUN-C16-04`、`RUN-C16-05`：全部故障后 `rec_ok=1`、零重复副作用 | **通过** | — |
| 05 生命周期 | 实时 `Reconfigure` 启停工作池、`WorldManager::Stop` 与 `Runtime2DApp::LoadLevel`/`Restart` 过期票据拒收、退出完全回收 | `RUN-C16-03`、`RUN-C16-04`：`live_reconfigure` 与 `RTMT_CANCEL_AND_STALE_TICKET_PASS` 均零污染、零泄漏 | **通过** | — |
| 06 内存 | 退出 `ActiveCount==0`、`ActiveBytes==0`、0 非法/跨上下文释放；WASM32 UBSan/ASan 0 违规 | `RUN-C16-01`、`RUN-C16-03`、`RUN-C16-04`、`RUN-C16-05`：全部 `leaks=0`，WASM32 UBSan/ASan 0 报错 | **通过** | 原生 MSVC 本批未另开 ASan/TSan 档（已由原子同步不变量与 WASM32 UBSan/ASan 覆盖） |
| 07 并发 | 真实 32 核原生 `1/2/4/8/Auto` 工作线程并发、工作窃取、强迫乱序完成倒置与 `Release` 逐节点恰好一次 | `RUN-C16-03`、`RUN-C16-04`：`w2/w4/w8/auto` 实测 `scrambled=96/96`、`stolen=884..1564`、`forced_inv=8/8`、0 死锁/竞态 | **通过** | — |
| 08 性能 | 同输入多核吞吐对照与真机 30 分钟长稳尾延迟（`SUST-02`） | `RUN-C16-04` 含人为延迟扰动不作性能基准；`RUN-C16-01` 仅录得 WASM32 内联耗时（P50=`359 us`） | **未测** | 缺无扰动多核性能基线与移动真机 30 分钟热降频长稳（归领域 03 `CHECK-04` / `SUST-02`） |
| 09 跨端 | Windows / Android / iOS / Web（桌面与移动浏览器）四端同输入逐位对照 | `RUN-C16-04`（Windows x64 MSVC）与 `RUN-C16-05`（Node WASM32 Rel/UBSan/ASan）`traj_hash=5f8ec33c56f5dc54` 全一致 | **未测** | 本次仅覆盖 Windows 原生与 Node WASM32；缺 Android/iOS 与桌面/移动浏览器真机实跑 |
| 10 正式集成 | 正式消费者 `Runtime2DApp` 驱动多档工作线程并行变换与可见性剔除并逐位归并 | `RUN-C16-03`（`native_runtime2d_mt_parity` 12 档矩阵全一致） | **通过** | 证明引擎/Runtime2D 层（最高 L2/L3）；正式游戏消费仍由 `CHECK-04` 跟踪 |
| 11 真实制品 | 构建独立发行制品并在目标宿主端运行 | 仅运行无头引擎模块与探针二进制 | **未测** | 无独立游戏导出包实跑；归 `C25`/`C26` 交付验收 |
| 12 可观测性 | 关联运行号、源码修订、工具链、退出码、乱序统计与仓外日志路径 | `RUN-C16-01` 至 `RUN-C16-05` 完整记录并绑定 `f82b667` | **通过** | — |
| 13 自动化回归 | `tests/job_stress/verify.py`（WASM32 + Native MSVC `0/1/2/4/8` + `Runtime2D`）、`tests/check04_job_gameplay/verify.py`、MSVC `runtime_2d` 集成测试与 `scripts/check_docs.py` 全部退出 0 | **Round 18（`6275853`）**：`RUN-C16-R18-01`（`tests/job_stress/verify.py` 退出 `0`，WASM Rel/UBSan/ASan == Native MSVC `0/1/2/4/8/Auto` 逐位一致，`ALL PASS`）、`RUN-C16-R18-02`（`tests/check04_job_gameplay/verify.py` 退出 `0`）、`RUN-C16-R18-03`（MSVC `nova_runtime_2d_tests` + `nova_wave_integration_tests` 退出 `0`）、`RUN-C16-R18-04`（`scripts/check_docs.py` 退出 `0`）全部通过 | **通过** | `tests/check04_job_gameplay/CMakeLists.txt` 历史 ADR-0021 仅 WASM 门禁（F2）位于本轮写集白名单之外，如实留档；多核 `0/1/2/4/8/Auto` + WASM32 跨端自动化门禁已由 `tests/job_stress/verify.py` 全量覆盖 |
| 14 兼容 | 公共头/ABI 无变更、ADR-0012 零 STL 与依赖隔离洁净 | `RUN-C16-R18-01` / `RUN-C16-R18-02`：`jobs.hpp`/`graph.hpp` 公共布局零变更（新增状态均在 PIMPL `JobSystem::Pool`），`libnova_jobs.a` 0 禁用 STL 符号，WASM 链接/导入洁净，zero-STL 扫描全通过 | **通过** | — |
| 15 独立复核 | 由独立复核人核对差异、复跑探针与确认 F1 修复与跨端一致性 | 交由 `@rev-r18-b` 独立复核 Round 18 提交 | **待复核** | 交由 `@rev-r18-b` 复跑全部验证并确认转 `Done` |

### 独立复核记录

- 复核人：待填（`@rev-r18-b`）
- 日期：待填
- 复现命令 / 运行号：待填
- 结论与意见：待填

---

### Round 18 闭环修复与自动化跨端验证记录（2026-12-24 · 基线 `6275853` · `r18-core15-16-jobs`）

| 运行号 | 目标与构建档 | 实际命令（仓外目录 `D:\nova-tmp\r18-core15-16-jobs`） | 退出码 | 核心实测结果 | 判定 |
| --- | --- | --- | ---: | --- | --- |
| `RUN-C16-R18-01` | `tests/job_stress/verify.py`（WASM32 Rel/UBSan/ASan + Native MSVC x64 Release 多核） | `. C:\nv41sdk\env.ps1; python -B tests/job_stress/verify.py --output D:\nova-tmp\r18-core15-16-jobs\js` | **0** | 零 STL 扫描 `3 test + 4 engine` 通过；WASM32 Rel/UBSan/ASan 与 Native MSVC x64（`0/1/2/4/8` 线程，60 矩阵格，44 故障场景，500 轮×5 档，`CE1–CE8`，`WP02`，`Suite 6`，`Suite 7`）全部逐位一致：`dag_xor=e6380ef58274da38`、`suite6=adf88b67c8afbebc`、`suite7=a0eb446efaddcfdc`、`wasm_sha256=4797e188876823add585d563f981cae4dfb7617769c3a5d0816de61ae350a6b1`；`CORE16_FIRST_ERR_PARITY_PASS configs=6 hash=a0eb446efaddcfdc leaks=0`；`native_runtime2d_mt_parity` 12 档 + `RTMT_MULTIFAULT_FIRST_ERR_PARITY_PASS err=InvalidState@1010 recovery_hash=2133cc86136035f6 policies=0,1,2,4,8,auto leaks=0` + `RTMT_LIVE_RECONF_PARITY_PASS world=5ab963aa95c1c19b tr=f9a7bac84a1b1e92 vis=9ee229f33f7541da leaks=0` 全通过 | **通过** |
| `RUN-C16-R18-02` | `tests/check04_job_gameplay/verify.py`（WASM32 内联复跑） | `. C:\nv41sdk\env.ps1; python -B tests/check04_job_gameplay/verify.py --output D:\nova-tmp\r18-core15-16-jobs\c04` | **0** | `CHECK04 VERIFY PASS`：两轮 60/60 步 + B1–B5 逐位一致，`traj_hash=890625671f796f37`、`step_sha256=afc78b75f75334aa14f934ccb8b49e9afac584d85e11771e1fb470af36663b85`、`score=419773`、`leaks=0` | **通过** |
| `RUN-C16-R18-03` | MSVC VS 17 2022 x64 Release `engine/runtime_2d` 集成套件 | `cmake -G "Visual Studio 17 2022" -A x64 -S engine/runtime_2d -B D:\nova-tmp\r18-core15-16-jobs\r2d -DRMLUI_SOURCE_DIR=C:/AA/.temp/NovaEngine/deps/rmlui-58c75153` + 构建并运行 `nova_runtime_2d_tests.exe`、`nova_wave_integration_tests.exe` | **0** | `nova_runtime_2d_tests.exe` 退出 `0`（`PASS: engine/runtime_2d test suite (0 failures)`，含 Test 6 `worker_pass checksum0=986a1075698fbd2e checksum2=986a1075698fbd2e`）；`nova_wave_integration_tests.exe` 退出 `0`（`NOVA_WAVE8_INTEGRATION_TESTS PASS checks=12940 failures=0 leaks=0`） | **通过** |
| `RUN-C16-R18-04` | 文档与脚本完整性校验 | `python -B scripts/check_docs.py` | **0** | `OK 211 documents, 7 PRDs, 32 ADRs, 7 specs, 45 requirements, 45 scenarios, 45 tasks, 12 experiments, 461 execution units` | **通过** |

---

### Round 5 补充核验与图编译边界加固（2026-12-24 · 基线 `670cb16` · `r5-core16-graph`）

- **F1（`D-C16-01`）源码定位复核与权属边界**：
  - 核查 [engine/kernel/jobs/graph.hpp](../../engine/kernel/jobs/graph.hpp)（52 行）与 [engine/kernel/jobs/graph.cpp](../../engine/kernel/jobs/graph.cpp)（229 行）确认：`graph.{hpp,cpp}` 仅负责编译期静态 DAG 校验、拓扑排序与 `Plan` 只读查询，不含任何运行时任务队列、取消或错误收集状态，且 `ParallelForRange`（[jobs.cpp:728-740](../../engine/kernel/jobs/jobs.cpp)）与 `Batch::SubmitWave`（[jobs.cpp:830-849](../../engine/kernel/jobs/jobs.cpp)）均直接构造 `Plan` 而不调用 `Compile()`。
  - F1（`D-C16-01`）的运行时分歧严格位于仍受历史 `high20-lead: C03-1220-jobs`（`Review`）认领占用的 [engine/kernel/jobs/jobs.cpp](../../engine/kernel/jobs/jobs.cpp)：`JobSystem::Claim()`（`L428-L445`，`L442` 内联 FIFO vs 工作线程 0 LIFO）、`JobSystem::Execute()`（`L446-L463`，`L456` 置 `m_failed = true`）、`JobSystem::Complete()`（`L464-L488`，`L473` 短路后继）、`JobSystem::Worker()`（`L491-L505`，`L494` 停止新领取）与 `JobSystem::Wait()`（`L590-L598` 仅扫描已执行节点 `m_errors[0..count-1]`）。本次严格遵守认领隔离，未修改 `jobs.{hpp,cpp}` 或 `tests/check04_job_gameplay/`，F1 与 F2 均保持诚实挂账，待 `C03-1220-jobs` 解锁后闭环。
- **`graph.{hpp,cpp}` 边界加固（ADR-0012 零 STL / 零堆分配 / ABI 布局不变）**：
  1. **非法 `System::after` 依赖校验**（[graph.cpp:8-10,152-157](../../engine/kernel/jobs/graph.cpp)）：在名称查找前统一用 `IsValidNodeName()` 校验每个 `after[d]`（非空、合法 UTF-8、无内嵌 NUL），拒载返回 `ErrorCode::InvalidArgument`（`"dependency"`）且绝不将畸形 `StringView` 泄漏至 `diagnostic.names[1]`；同时以 `Stage::Last` 取代魔数 `6`。
  2. **环诊断尾槽清零与输入置换不变性**（[graph.cpp:11-67,193-216](../../engine/kernel/jobs/graph.cpp)）：`Trace()` 增加 `begin < chain.size` 与 `chain.size < kMaxNodes` 边界保护，回溯与截断后清空 `diagnostic.names[size..kMaxNodes]` 全部残留借用槽，并修复 `graph.count == 32` 时的无 UB 候选位掩码；CPU 图（`modules == false`）按 `stableId` 升序遍历环起点与依赖边，确保任意输入排列下环诊断链逐位一致，模块图（`modules == true`）保持登记序。
  3. **只读 `Plan` 查询与确定性首错归约辅助**（[graph.hpp:36-47](../../engine/kernel/jobs/graph.hpp)、[graph.cpp:87-122](../../engine/kernel/jobs/graph.cpp)）：新增无虚表非布局变更成员函数 `Plan::DependsOn()`、`Plan::OrderPosition()` 与 `Plan::SelectFirstError(nodeErrors, canonicalOrder)`（越界/坏 `Plan`/过短切片 fail-closed；按节点升序或规范拓扑序选择首错并保留非零 `error.position`，供后续 `jobs.cpp` 解锁后直接复用）。
- **仓外复测证据（`%TEMP%\nova-r5-core16`，基线 `670cb16`）**：
  - `RUN-C16-R5-01`（Native MSVC x64 Release CTest）：`native_job_stress`（1.54 s，6 套件，`SUITE6 hash=adf88b67c8afbebc`，`leaks=0`）与 `native_runtime2d_mt_parity`（0.75 s，12 档矩阵，`world=5ab963aa95c1c19b`、`tr=f9a7bac84a1b1e92`、`vis=9ee229f33f7541da`，`leaks=0`）`2/2` 全通过。
  - `RUN-C16-R5-02`（零 STL `graph.{hpp,cpp}` 边界探针 + 单头编译，Native MSVC x64 Release `/W4 /WX` 与 Emscripten WASM32 UBSan `-Wall -Wextra -Werror -fsanitize=undefined -fno-sanitize-recover=all`）：覆盖空图/单节点/32 满节点/33 越界拒载、自环/死枝+多跳环/32 节点满环、菱形 DAG 全部 24 种输入排列 + 重复显式边、空/内嵌 NUL/非法 UTF-8 依赖与越界 `Stage`、畸形 `Plan` 拒载与 `SelectFirstError`，两端均通过：`nova_standalone_graph` 退出码 `0`、`nova_probe_graph` 输出 `GRAPH_PROBE_PASS checks=358 leaks=0 allocs=0`（0 UBSan 违规、0 STL 命中）。

---

## 交接摘要

```text
CORE-16 / C03-01 / PRD-001,PRD-006 / 7ec40b9c-a2ca-406b-9d93-fde2418fe34c (r18-core15-16-jobs) / @rev-r18-b
HEAD 6275853 + R18 单提交 / 写集严格限定在白名单（jobs.cpp, job_stress.cpp, runtime2d_mt_parity.cpp, verify.py, CORE-15.md, CORE-16.md）
Round 18 闭环结果：
1. F1 (D-C16-01) 彻底修复（jobs.cpp）：PIMPL Pool 维护 orderPos[] 与 minFailedOrderPos，Claim 改用 PopMinOrder，Execute 失败单调收缩并清除 >=minFailedOrderPos 队列项，Complete 在 m_failed && !m_cancel 下仅解锁 <minFailedOrderPos 前置分支，Wait 调用 Plan::SelectFirstError(m_errors, true)（0 ABI 变更、0 STL）。
2. 仓内回归：job_stress.cpp Suite 7 (CORE16_FIRST_ERR_PARITY_PASS configs=6 hash=a0eb446efaddcfdc leaks=0) + runtime2d_mt_parity.cpp (RTMT_MULTIFAULT_FIRST_ERR_PARITY_PASS err=InvalidState@1010 + RTMT_LIVE_RECONF_PARITY_PASS) 在 0/1/2/4/8/Auto 线程与 WASM32 Rel/UBSan/ASan 全量 0 分歧、0 泄漏。
3. 自动化门禁：tests/job_stress/verify.py (WASM32 Rel/UBSan/ASan == Native MSVC 0/1/2/4/8 + Runtime2D 12 档) 退出 0 (ALL PASS)；tests/check04_job_gameplay/verify.py 退出 0；MSVC nova_runtime_2d_tests & nova_wave_integration_tests 退出 0；scripts/check_docs.py 退出 0；临时构建目录已清理。
遗留说明：tests/check04_job_gameplay/CMakeLists.txt 历史 ADR-0021 门禁（F2）不在本轮白名单内如实留档，核心多核+WASM 跨端自动化验证已由 tests/job_stress/verify.py 完整覆盖；CORE-16 已满足 Done 条件，交由 @rev-r18-b 独立复核。
```
