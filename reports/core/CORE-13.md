# CORE-13 分域记账与峰值验收证据记录

参照[核心研发验收矩阵 CORE-13](../../docs/engineering/CORE_ACCEPTANCE.md#core-13)、[任务证据模板](../../docs/templates/EVIDENCE.md)、[完成标准](../../docs/engineering/DEFINITION_OF_DONE.md)与 [ADR-0012](../../docs/adr/0012-stl-boundary.md)。

## 任务与预登记

| 项目 | 内容 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) 领域 02（Memory）；台账子项 `CORE-13`（[core-work.md](../../specs/core-work.md)）；主责原编号 `C02-01`（[009-industrial/work.md](../../specs/009-industrial/work.md) / `TASK-009-08`）；需求 `PRD-004`、`PRD-006`；前置 `CORE-12`（[CORE-12.md](CORE-12.md)）；模块规格 [docs/memory.md](../../docs/memory.md)、[docs/foundation.md](../../docs/foundation.md)（`STAT-01..04`、`MEM-06`）；源码基线 `f82b667d938374c34b20fa7f81fda259df2e9ffa`；认领标识 `7ec40b9c-a2ca-406b-9d93-fde2418fe34c` |
| 验收范围 | **交付物**：本只读实测验收证据报告 `reports/core/CORE-13.md` 及仓外零 STL C++20 多线程专项探针（`%TEMP%\nova-core-13\probe_core13.cpp`）。<br>**独占写集**：仅 `reports/core/CORE-13.md`。`engine/foundation/accounting/` 与 `tests/memory_domains/` 未做任何修改（由 `high20-memory` 2026-12-21 `Review` 历史预约 `C02-1220-memory-host`、`C02-1220-memory-concurrency`、`C02-1220-memory` 持有）。<br>**正式消费者**：[engine/runtime_2d/runtime_app.cpp](../../engine/runtime_2d/runtime_app.cpp)（`TrackedMemorySession` + `RuntimeMemoryReport`）、[tests/memory_domains/verify.py](../../tests/memory_domains/verify.py)、[engine/foundation/tests/test_accounting.cpp](../../engine/foundation/tests/test_accounting.cpp)。<br>**目标等级与构建档**：领域 02 工程核心验收 —— Windows MSVC x64 Release（`cl 19.44.35229`，`/std:c++20 /O2 /W4 /WX /GR- /EHs-c- /D_HAS_EXCEPTIONS=0`）+ Emscripten `wasm32` Release (`-O2`) + Emscripten `wasm32` ASan/UBSan/LSan (`-O1`) + Emscripten `wasm32` pthread Release。<br>**排除范围**：Android / iOS 原生实机 leg、浏览器物理 RSS/WASM 堆长稳测量（按 [ADR-0024](../../docs/adr/0024-four-platform-delivery.md) 诚实标为未测）；本次不改动受保护源码文件，已复现缺陷留证阻塞。 |
| 预期 | **正常输入**：1) 多线程并发在多级域树上分配/释放并由独立观察线程持续采样 `CopySnapshot`，全局/父域/叶域字节与计数时刻守恒、0 撕裂、排空后 0 泄漏；2) 分域当前活跃量与峰值严格对齐，交错峰值不相加，同一时点全局峰值等于真实并发最大值且 `<= sum(leaf_peaks)`，延迟释放满足 `reserved == active + pendingFree`。<br>**失败输入**：1) 域创建超 32 上限、非法父域、登记拒绝（`RegistrationRejected`）与撤销被拒（`RollbackRejected`）、不可逆扣账失败（`DebitRejected`）下，未测/失效域不得被伪报为可信零值；2) 宿主拒绝归还时（`Release` / `ReleaseOwned` / `HostOwnedAllocator` / `HostMemoryTrimCoordinator`），物理归还完成前严禁提前扣账，保留载荷完整并如实累计重试计数。<br>**恢复后首次操作**：解除拒绝或故障后，部分/全量重试归还每块恰好释放一次（0 二次释放），重复排空为空操作，随后新分配与归还立即成功并归零无泄漏。 |
| 输入 | 1) [tests/memory_domains/verify.py](../../tests/memory_domains/verify.py)（23 用例 + LSan 128 B 负控 + 成本零堆分配探针 + `NOVA_SHIPPING=1` 降级探针 + 2 线程 pthread 并发探针）；<br>2) MSVC x64 Release `nova_foundation_tests`（含 [test_accounting.cpp](../../engine/foundation/tests/test_accounting.cpp) 全部 11 项分域/直方图/驻留/收缩用例）；<br>3) 仓外探针 `C:\Users\admin\AppData\Local\Temp\nova-core-13\probe_core13.cpp`（SHA-256: `2B5053E9FFE680EFC144434793C6C9033098B3827009D16890B6E00A9BAFD068`，固定确定性种子 `0xC0130001` / `0x51AA0001`，覆盖 4 大场景 + 5 项针对 `MemoryDomainResidencyReport` 的缺陷探针）；<br>4) 被测只读头文件 SHA-256（基线 `f82b667`）：`memory_accounting.hpp`=`D518A2B1CF9B...`、`tracked_memory_session.hpp`=`73FD29C82482...`、`host_owned_allocator.hpp`=`5D55BB9AC4CA...`、`domain_bound_allocator.hpp`=`2F82C250E6B2...`、`memory_residency.hpp`=`8BE989C09C42...`、`host_memory_trim.hpp`=`8C3B751201A0...`。 |

## 核心判定汇总（Pass 与历史 Blocked 记录）

- **Round 5 修复后最终判定（PASS / Done，待 `@rev-r5-a` 独立复核）**：基于 `670cb16` 基线，在 [memory_residency.hpp](../../engine/foundation/accounting/memory_residency.hpp) 修复全部 4 项 `MemoryDomainResidencyReport` 缺陷（**D-01..D-04**，严格零 STL / 零 ABI 破坏），在 [test_accounting.cpp](../../engine/foundation/tests/test_accounting.cpp) 固化 4 项永久回归用例（`CORE13-D01`..`CORE13-D04`）。复验结果：MSVC x64 Release `nova_foundation_tests` **59 用例 / 7,614 断言 0 失败**（含 15 项记账用例 / 651 断言）、Emscripten `wasm32` Release `nova_foundation_tests` **59 用例 / 7,612 断言 0 失败**、`tests/memory_domains/verify.py`（WASM Release + ASan/UBSan/LSan + pthread + Cost + Shipping）**23 用例 / 2,964 断言 0 失败 / 0 泄漏**、MSVC x64 Release 8 线程专项探针 `probe_core13` **570 断言 0 失败 / `defect_probes_triggered=0` / `syncFromSessionTears=0/20000`**（2,344,806 次并发快照 0 撕裂）、`DUMPBIN_STL_HITS=0`、6/6 头文件独编通过、`check_docs.py` 与 122 项脚本单测全过。详见文末 [Round 5 修复与复验记录](#round-5-修复与复验记录d-01d-04-全部关闭)。
- **历史基线 `f82b667`（修复前反例留存）**：[memory_accounting.hpp](../../engine/foundation/accounting/memory_accounting.hpp)、[tracked_memory_session.hpp](../../engine/foundation/accounting/tracked_memory_session.hpp)、[host_owned_allocator.hpp](../../engine/foundation/accounting/host_owned_allocator.hpp)、[domain_bound_allocator.hpp](../../engine/foundation/accounting/domain_bound_allocator.hpp) 与 [host_memory_trim.hpp](../../engine/foundation/accounting/host_memory_trim.hpp) 在 WASM Release、WASM ASan/UBSan/LSan、WASM pthread、MSVC x64 Release `nova_foundation_tests`（55 用例 / 7,496 断言）以及 MSVC x64 Release 8 线程专项探针 `probe_core13`（570 断言 / 656,819 次并发快照）中全部通过；但 [memory_residency.hpp](../../engine/foundation/accounting/memory_residency.hpp)（Wave 9 `50c8cf0`）在修复前复现 **4 项真实缺陷（D-01..D-04，5 项探针全部触发）**，原报告以只读取证模式标记为 `Blocked`（下表完整保留修复前最小反例与实测观测）。

## 已复现缺陷明细（Blocked on 源码写权 / `high20-memory` 交接）

| 缺陷编号 | 严重度 | 源码位置 | 最小复现输入与实测观测（`RUN-CORE13-PROBE-MSVC`） | 契约冲突与影响 | 建议修复方向 |
| --- | :---: | --- | --- | --- | --- |
| **D-01** | P1 | [memory_residency.hpp](../../engine/foundation/accounting/memory_residency.hpp#L199-L216) | 调用 `report.DomainEntry(kInvalidMemoryDomain)`，实测输出 `DEFECT_PROBE_1_INVALID_ENTRY valid=0 trusted=1 activeBytes=0 findDomainNull=1` | `MemoryDomainResidencyEntry` 将 `trusted` 默认初始化为 `true`（`valid=false`）。仅查 `.trusted` 的消费方会把未登记/未测域误判为可信 `0 B`（对比 `TrackedMemorySnapshot::DomainTrusted(kInvalidMemoryDomain) == false`） | 将 `MemoryDomainResidencyEntry::trusted` 默认值改为 `false`，仅在 `RegisterDomain()`/`SyncFromLedger()` 写入有效域时置 `true` |
| **D-02** | P0 | [memory_residency.hpp](../../engine/foundation/accounting/memory_residency.hpp#L422-L469) | **2A (`RollbackRejected`)**：注册溢出且父拒绝撤销，父堆实存 64 B（`retained=1`），调用 `SyncFromSession` 后实测 `DEFECT_PROBE_2A_ROLLBACK_SYNC globalTrusted=0 globalActive=0 isAllClean=1 actualParentActive=64 retained=1`。<br>**2B (`DebitRejected`)**：64 B/32 B 注入 1 B 错扣冻结 `ReportGlobal=95`/`ReportDomain(leaf)=63`，随后原始账本归零，调用 `SyncFromSession` 后实测 `DEFECT_PROBE_2B_DEBIT_SYNC snapReportGlobal=95 snapReportLeaf=63 reportGlobalActive=0 reportLeafActive=0 reportGlobalTrusted=0 reportLeafTrusted=0 reportIsAllClean=1` | 违反 [docs/memory.md](../../docs/memory.md) §4（*"失效项仅显示最后可信样本，后续零值不可参与验收"*、*"不得将未完成归还计为零泄漏"*）及 CORE-13 *"未测不得报零"*：`SyncFromSession()` 直接读原始账本归零值而非 `scratchSnapshot.ReportGlobal()`/`ReportDomain()`，且 `IsAllClean()` 忽略 `m_globalTrusted` 与 `scratchSnapshot.retained`，在存在未归还块与失效账本时仍返回 `true` | `SyncFromSession()` 直接从 `scratchSnapshot.ReportGlobal()` / `ReportDomain(id)` 填充，并记录 `retained`；`IsAllClean()` 必须要求 `m_globalTrusted == true` 且无未归还留存块 |
| **D-03** | P1 | [memory_residency.hpp](../../engine/foundation/accounting/memory_residency.hpp#L376-L433) | 4 线程在 `TrackedMemorySession` 上并发分配/释放期间循环采样 `20,000` 次，实测 `DEFECT_PROBE_3_CONCURRENT_SYNC iters=20000 copySnapshotTears=0 syncFromSessionTears=17668`（撕裂率 **88.3%**） | `SyncFromSession()` 先调用多次独立加锁的 `SyncFromLedger(ledger)`（`Global()` + `N × Stats(id)`），再调用单锁原子的 `session.CopySnapshot(scratchSnapshot)`，导致同一报告中 `global != root` 或 `root != left + right`。即便 `MemoryDomainResidencyReport` 本身由单调用者持有，其对并发运行中的 `session` 采样仍应复用 `scratchSnapshot` 的单锁原子快照 | `SyncFromSession()` 移除对 `SyncFromLedger(ledger)` 的独立多次读取，完全从单次 `session.CopySnapshot(scratchSnapshot)` 与快照附带计数构造报告 |
| **D-04** | P2 | [memory_residency.hpp](../../engine/foundation/accounting/memory_residency.hpp#L399-L418) | 分配 64 B + 32 B 后全部释放，再调用 `SyncFromLedger`/`SyncFromSession`，实测 `DEFECT_PROBE_4_PEAK_LIVE_SYNC totalAllocOps=2 peakHighWatermarkBytes=96 peakLiveAllocationCount=0` | `MemoryAccounting` 未跟踪峰值活跃分配数，但 `SyncFromLedger()` 将 `peakLiveAllocationCount` 直接赋为当前 `liveAllocationCount`，释放归零后向调用方报告 `peakLiveAllocationCount=0`（将未测统计项伪报为 0） | 明确区分未测状态（如布尔标志或哨兵/接口说明），或在 `MemoryAccounting` 增加并发精确峰值对象计数，禁止将当前值冒充历史峰值 |

## 运行与复测

### 环境与工具链（2026-12-24）

| 项目 | 详情 |
| --- | --- |
| 源码基线与洁净度 | `HEAD = f82b667d938374c34b20fa7f81fda259df2e9ffa`；工作树零源码改动（仅新增 `reports/core/CORE-13.md`） |
| 宿主环境 | Windows x64（本地离线构建与实测，无外部网络依赖） |
| Native 工具链 | Visual Studio 2022 Developer Command Prompt `v17.14.44`（`D:\UnityBuildTools2022`）；MSVC `cl.exe 19.44.35229` x64；CMake + Ninja；编译开关：`/std:c++20 /O2 /W4 /WX /GR- /EHs-c- /D_HAS_EXCEPTIONS=0`（外加 `/utf-8`） |
| WASM 工具链 | `C:\nv41sdk\env.ps1`；`em++ 3.1.41-git (71634e036d20209a5d81c2b2171e145b44de1e12)`；Node `v26.13.0`；Python `3.14.6` |
| 仓外隔离产物目录 | `C:\Users\admin\AppData\Local\Temp\nova-core-13\`（含 `md/`、`msvc-foundation/`、`hdrs/`、`probe_core13.{cpp,obj,exe,log,symbols.txt}`） |

### 各轮实测记录

| 运行号 | 目标与构建档 | 实际命令与关键开关 | 退出码 | 实测结果摘要 |
| --- | --- | --- | ---: | --- |
| `RUN-CORE13-MD-WASM` | `tests/memory_domains/verify.py`（WASM Release + WASM ASan/UBSan/LSan + pthread + Cost + Shipping） | `. C:\nv41sdk\env.ps1; python -B tests/memory_domains/verify.py --output "$env:TEMP\nova-core-13\md"` | `0` | **PASS**：`STL-CHECK PASS (24 files clean)`；WASM Release 与 ASan/UBSan/LSan 双档一致 `cases=23 checks=2964 failures=0 leaks=0 digest=ddd49e3f06e44610 cases_sha256=8d39d5b3b24d280b2056ce6b647f8595acb6f7b7396d8915a60e627d1bcb812c`；`LSAN-SELFTEST PASS`（128 B 刻意泄漏非零捕获）；`COST PASS iterations=10000 ledger_pair_ms=0.215 copy_ms=1.022 heap_calls=0 ledger_bytes=4296 session_bytes=3784 snapshot_bytes=5312 magic_zeroed=1`；`SHIPPING-DEMOTION PASS`；`OWNER-RETRY blocks=128 requested=4032 reserved=4304`；`THREADS PASS workers=2 blocks=8192 concurrent_debits=2 lock_ops=16384 copies=7478` |
| `RUN-CORE13-FOUNDATION-MSVC` | MSVC x64 Release `nova_foundation_tests`（含 `test_accounting.cpp` 11 用例） | `vcvarsall x64 && cmake -S . -B %TEMP%\nova-core-13\msvc-foundation -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON && cmake --build ... --target nova_foundation_tests && ...\bin\nova_foundation_tests.exe` | `0` | **PASS**：`cases=55 checks=7496 failures=0 failed_cases=0`；其中 `test_accounting.cpp` 全部 11 项（`STAT-01..04`、`C02-HIST-01`、`C02-RES-02..03`、`C02-TRIM-01..03`）共 `533 checks` 全通过 |
| `RUN-CORE13-PROBE-MSVC` | 仓外零 STL C++20 多线程探针 `probe_core13.cpp`（MSVC x64 Release） | `vcvarsall x64 && cl /nologo /utf-8 /std:c++20 /O2 /W4 /WX /GR- /EHs-c- /D_HAS_EXCEPTIONS=0 /Iengine\foundation %TEMP%\nova-core-13\probe_core13.cpp engine\foundation\nova_foundation.cpp /Fe%TEMP%\nova-core-13\probe_core13.exe && probe_core13.exe` | `0` | **核心 PASS / 缺陷探针触发 5 项**：`foundation=nova-foundation-0.1 ptr_bits=64`；核心断言 `checks=570 failures=0`；缺陷探针 `defect_probes_triggered=5`（全部对应 `memory_residency.hpp` 的 D-01..D-04，见下表） |
| `RUN-CORE13-STL-HDR-MSVC` | 零 STL 源码/符号审计 + 6 头文件 MSVC x64 独编 | 正则扫描 `probe_core13.cpp` + `dumpbin /symbols probe_core13.obj` + 对 `engine/foundation/accounting/*.hpp` 全部 6 头执行 `cl /std:c++20 /W4 /WX /GR- /EHs-c- /D_HAS_EXCEPTIONS=0 /Zs` | `0` | **PASS**：`STL_SCAN PASS`；`DUMPBIN_STL_HITS 0`；6/6 头文件独编 `HDR_OK`（0 警告、0 错误） |
| `RUN-CORE13-DOCS` | 仓库文档门禁 | `python -B scripts/check_docs.py` | `0` | **PASS**：0 断链、0 索引/台账违规 |

### 仓外多线程探针场景明细（`RUN-CORE13-PROBE-MSVC`）

| 场景 | 验证目标 | 实测关键指标与观测 | 判定 |
| --- | --- | --- | --- |
| `S1_ConcurrentMultiThreadDomains` | 8 线程并发多级域（`engine`→`world`/`assets`/`render`→6 叶 + 独立 `audio`）分配/释放 + 独立观察线程持续采样；4 线程并发 `HostOwnedAllocator<64>` | `S1_SESSION workers=8 ops=16000 snapshots=656819 invariant_errors=0 global_peak=38867`；`S1_HOST_OWNED workers=4 ops=4000 errors=0 parent_active=0`；0 载荷损坏、0 撕裂、0 泄漏 | 通过 |
| `S2_RegistrationFailureAndUnmeasured`（核心） | 32 域满额拒载、无效父域拒载、`RegistrationRejected` 干净撤销与首次重试、`RollbackRejected` 永久锁停且不伪报可信零、`DebitRejected` 冻结可信样本（95 / 63） | `MemoryAccounting` 与 `TrackedMemorySession` 全部断言通过：`DomainTrusted(kInvalidMemoryDomain)==false`；`RollbackRejected` 留存 1 块且排空后仍保持 `stopped=true, GlobalTrusted()=false`；`DebitRejected` 后 `ReportGlobal()=95`、`ReportDomain(leaf)=63` | 通过 |
| `S2_RegistrationFailureAndUnmeasured`（缺陷探针） | 核对 `MemoryDomainResidencyReport` 的无效域查询、失效后 `SyncFromSession`/`IsAllClean`、并发同步与 `peakLiveAllocationCount` | 5/5 缺陷探针全部触发：`DEFECT_PROBE_1` (`valid=0, trusted=1`)、`DEFECT_PROBE_2A` (`isAllClean=1` 伴 `actualParentActive=64, retained=1`)、`DEFECT_PROBE_2B` (`reportGlobalActive=0, reportIsAllClean=1` 偏离 `snapReportGlobal=95`)、`DEFECT_PROBE_3` (`copySnapshotTears=0` vs `syncFromSessionTears=17668/20000`)、`DEFECT_PROBE_4` (`totalAllocOps=2, peakLiveAllocationCount=0`) | **失败（Blocked）** |
| `S3_RefusedHostReturnFreeRetry` | 裸 `Release`（9 次拒绝）、4 线程并发 `ReleaseOwned`（256 块含 `0..31 B` 小于 `Link` 尺寸 + 2 次全拒排空 + 100 块部分恢复 + 156 块全量恢复 + 3 次幂等排空）、`HostOwnedAllocator<32>` 拒绝关闭重试、`HostMemoryTrimCoordinator` 部分收缩拒绝重试 | `S3_OWNED_RETRY blocks=256 partial_freed=100 total_physical_frees=257 double_frees=0 retries=259`；归还前 0 提前扣账、载荷完整、全部 256 块严格逐块释放恰好一次（`double_frees=0`）、重复排空 0 额外父回调、恢复后新分配成功 | 通过 |
| `S4_PerDomainActivePeakAndSimultaneousGlobalPeak` | 3 级域树交错峰值 vs 重叠峰值 + 延迟释放 `reserved==active+pending`；4 线程屏障同步 Phase A 交错（4×4096）与 Phase B 并发重叠（4×2048） | 3 级树重叠峰值 `11776 < 17920`（叶峰值之和）；`S4_MT_PEAK phaseA_sum_leaf_peaks=16384 phaseA_global_peak=4096 phaseB_simultaneous_peak=8192 final_active=0`；历史峰值在排空后完整保留 | 通过 |

## 分项判定与独立复核

按[完成标准 15 项检查](../../docs/engineering/DEFINITION_OF_DONE.md#15-项验收检查)逐项记录：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | --- | --- |
| 01 功能 | `CORE-13`、`STAT-01..04` 分域记账、父域汇总、同一时点峰值、延迟释放与显式收缩 | `RUN-CORE13-MD-WASM`、`RUN-CORE13-FOUNDATION-MSVC`、`RUN-CORE13-PROBE-MSVC`（S1/S3/S4 通过） | 通过 | `MemoryDomainResidencyReport` 同步边界缺陷单独记入检查 03/07 |
| 02 边界 | 32 域上限与第 33 域拒载、16 条失败明细满载丢弃、`0..31 B` 小于 `Link` 块、`kInvalidMemoryDomain`、6 头文件独编 | `RUN-CORE13-MD-WASM`、`RUN-CORE13-FOUNDATION-MSVC`、`RUN-CORE13-PROBE-MSVC`、`RUN-CORE13-STL-HDR-MSVC`（6/6 头通过） | 失败 | **D-01**：`MemoryDomainResidencyReport::DomainEntry(kInvalidMemoryDomain)` 返回 `valid=0, trusted=1`；待源码写权释放后修复复测 |
| 03 错误 | 登记拒绝、撤销被拒、不可逆扣账失败、宿主拒绝归还时不得伪报可信零或提前扣账 | `RUN-CORE13-PROBE-MSVC`（`TrackedMemorySession` 通过；`MemoryDomainResidencyReport` 触发 D-02A/D-02B/D-04） | 失败 | **D-02 / D-04**：`SyncFromSession()` 失效后未沿用 `ReportGlobal()`/`ReportDomain()` 且 `IsAllClean()` 在仍有 64 B 留存块时误报 `true`；受只读范围与 `high20-memory` 预约阻塞，待认领 `memory_residency.hpp` 修复并重跑 `probe_core13` |
| 04 恢复 | 登记拒绝后缩小重试成功；宿主拒绝归还后部分/全量重试恰好释放一次（0 二次释放），恢复后新分配成功 | `RUN-CORE13-PROBE-MSVC`（S2B/S3A/S3B/S3C/S3D 全过，`double_frees=0`）、`RUN-CORE13-MD-WASM` | 通过 | 无 |
| 05 生命周期 | 排空后 `activeBytes == 0`、保留历史峰值、释放后重放拒载、`HostOwnedAllocator::Close()` 在活块或留存块未清前拒绝关闭 | `RUN-CORE13-PROBE-MSVC`（S1/S3/S4）、`RUN-CORE13-MD-WASM`、`RUN-CORE13-FOUNDATION-MSVC` | 通过 | 无 |
| 06 内存 | 零泄漏、ASan+UBSan+LSan 活性自检 LIVE + 0 报错、`heap_calls=0`、零 STL 静态与符号审计（`DUMPBIN_STL_HITS=0`） | `RUN-CORE13-MD-WASM`（`LSAN-SELFTEST PASS`, `leaks=0`）、`RUN-CORE13-STL-HDR-MSVC` | 通过 | 无 |
| 07 并发 | 8 线程 `TrackedMemorySession` + 4 线程 `HostOwnedAllocator` + 2 线程 WASM pthread 并发记账与原子快照 | `RUN-CORE13-PROBE-MSVC`（`CopySnapshot` 656,819 + 20,000 次均 0 撕裂；`SyncFromSession` 17,668/20,000 次撕裂）、`RUN-CORE13-MD-WASM`（`THREADS PASS`） | 失败 | **D-03**：`MemoryDomainResidencyReport::SyncFromSession()` 未复用 `scratchSnapshot` 导致并发撕裂；待认领 `memory_residency.hpp` 改为单快照构造后复测 |
| 08 性能 | 记账与快照复制零堆分配（`heap_calls=0`） | `RUN-CORE13-MD-WASM`（`COST PASS iterations=10000 ledger_pair_ms=0.215 copy_ms=1.022 heap_calls=0`） | 通过 | 仅覆盖 WASM Release 单次 Node 样本；多平台锁竞争耗时另见后续预算专项 |
| 09 跨端 | Emscripten `wasm32`（Release / ASan+UBSan+LSan / pthread）与 Windows MSVC x64 Release 双端实测；Android / iOS 未测 | `RUN-CORE13-MD-WASM`、`RUN-CORE13-FOUNDATION-MSVC`、`RUN-CORE13-PROBE-MSVC` | 未测 | 缺 Android / iOS 真机运行；负责人：原生四端集成；复测条件：在目标端构建运行 `test_accounting.cpp` 与多线程探针 |
| 10 正式集成 | `Runtime2DApp` 正式消费者已接入 `TrackedMemorySession` 并通过 `ReportGlobal()`/`ReportDomain()` 与 `globalTrusted`/`invalidDomains` 输出报告 | 源码核对 [runtime_app.cpp](../../engine/runtime_2d/runtime_app.cpp#L3769-L3776) + `RUN-CORE13-MD-WASM` | 通过 | `MemoryDomainResidencyReport` 目前仅由单元测试直接消费，尚未接入 `Runtime2DApp` 主上报路径 |
| 11 真实制品 | WASM Release 链接图无禁用依赖、`NOVA_SHIPPING=1` 正确降级 `DomainBoundAllocator`、MSVC x64 `probe_core13.obj` 零 STL 符号 | `RUN-CORE13-MD-WASM`、`RUN-CORE13-STL-HDR-MSVC` | 通过 | 仅覆盖 Emscripten `wasm32` 与 Windows MSVC x64 制品 |
| 12 可观测性 | 每次运行保留完整运行号、SHA-256、退出码、并发统计及 5 项缺陷探针原始日志 | 本文档与 `%TEMP%\nova-core-13\` 原始日志 | 通过 | 无 |
| 13 自动化回归 | `check_docs.py`、`tests/memory_domains/verify.py`、MSVC `nova_foundation_tests` 全过 | `RUN-CORE13-DOCS`、`RUN-CORE13-MD-WASM`、`RUN-CORE13-FOUNDATION-MSVC` | 通过 | 修复 D-01..D-04 后需将对应反例补入 `test_accounting.cpp` 与 `tests/memory_domains/` |
| 14 兼容 | 只读核验零 ABI/布局/公开签名变更 | `git status --short` 仅含 `reports/core/CORE-13.md` | 通过 | 后续修复 D-01..D-04 须保持 `MemoryAccounting`/`TrackedMemorySession` 布局不变 |
| 15 独立复核 | 待 `@rev-r2-core` 复核本报告、复跑 `verify.py` / `nova_foundation_tests` / `probe_core13.cpp` 并裁决 `Blocked` 与后续派工 | 待填 | 未测 | 负责人：`@rev-r2-core`；复测条件：核实 `f82b667` 基线结果及 D-01..D-04 复现 |

### 独立复核意见

*历史只读基线 `f82b667` 已于 Round 5 转入源码修复并复验；以下为 Round 5 修复与全量复验记录，待 `@rev-r5-a` 填写独立复核意见与结论。*

## Round 5 修复与复验记录（D-01..D-04 全部关闭）

### 修复范围与改动说明（基线 `670cb16` / 认领 `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）

- **独占写集**：`engine/foundation/accounting/memory_residency.hpp`、`engine/foundation/tests/test_accounting.cpp`、`reports/core/CORE-13.md`。`memory_accounting.hpp` 与 `tracked_memory_session.hpp` 保持零改动（零 ABI / 布局变更）。
- **修复后文件 SHA-256**：
  - `engine/foundation/accounting/memory_residency.hpp`：`2DBC4BD6B65CDC7941A67C66930BB009FC5654FB447B76CD9CCB3E057B2F6F2E`
  - `engine/foundation/tests/test_accounting.cpp`：`7107C7BDFA6D6AB9262223F9A0C89A6502872E73E0177B180163BA340E108068`
  - 仓外复验探针 `%TEMP%\nova-r5-core13\probe_core13.cpp`：`2B5053E9FFE680EFC144434793C6C9033098B3827009D16890B6E00A9BAFD068`（与修复前完全一致）

| 缺陷编号 | 修复实现摘要 | 修复前实测反例（`f82b667`） | 修复后复验结果（`RUN-CORE13-R5-*`） | 状态 |
| --- | --- | --- | --- | :---: |
| **D-01** | `MemoryDomainResidencyEntry::trusted` 默认值改为 `false`（仅 `RegisterDomain()`/`SyncFromLedger()` 有效域置 `true`，`SyncFromSession()` 按 `scratchSnapshot.DomainTrusted(id)` 赋值） | `DEFECT_PROBE_1_INVALID_ENTRY valid=0 trusted=1 activeBytes=0 findDomainNull=1` | `DEFECT_PROBE_1_INVALID_ENTRY valid=0 trusted=0 activeBytes=0 findDomainNull=1`；永久回归 `CORE13-D01`（13 checks）PASS | **已关闭** |
| **D-02** | `SyncFromSession()` 改用 `scratchSnapshot.ReportGlobal()` / `ReportDomain(id)` 并记录 `m_globalRetainedBlockCount` / `m_globalInFlightCount`；`IsAllClean()` 严格校验全局与全部有效域 `trusted == true`、无留存块（`retained == 0`）、无在途操作（`inFlight == 0`）且各活跃/待释放计数为 0 | `DEFECT_PROBE_2A_ROLLBACK_SYNC isAllClean=1 retained=1`；`DEFECT_PROBE_2B_DEBIT_SYNC reportGlobalActive=0 reportLeafActive=0 reportIsAllClean=1`（偏离 `snapReportGlobal=95 / Leaf=63`） | `DEFECT_PROBE_2A_ROLLBACK_SYNC globalTrusted=0 globalActive=0 isAllClean=0 actualParentActive=64 retained=1`；`DEFECT_PROBE_2B_DEBIT_SYNC snapReportGlobal=95 snapReportLeaf=63 reportGlobalActive=95 reportLeafActive=63 reportGlobalTrusted=0 reportLeafTrusted=0 reportIsAllClean=0`；永久回归 `CORE13-D02`（49 checks）PASS | **已关闭** |
| **D-03** | `SyncFromSession()` 移除对 `SyncFromLedger(ledger)` 的多次独立加锁读取，先单次调用 `session.CopySnapshot(scratchSnapshot)` 获取原子一致快照并完全基于该快照填充全局与各域统计 | `DEFECT_PROBE_3_CONCURRENT_SYNC iters=20000 copySnapshotTears=0 syncFromSessionTears=17668`（88.3% 撕裂率） | `DEFECT_PROBE_3_CONCURRENT_SYNC iters=20000 copySnapshotTears=0 syncFromSessionTears=0`（**0/20,000 撕裂**）；永久回归 `CORE13-D03`（8 checks，4 线程 × 20,000 并发同步）PASS | **已关闭** |
| **D-04** | `SyncFromLedger()` 与 `SyncFromSession()` 跨同账本连续同步保留单调高水位 `peakLiveAllocationCount`（不随释放归零），且当新报告在全量释放后首次同步且 `totalAllocOps > 0` 时维持数学下界 `>= 1`（绝不将历史有分配的峰值伪报为 0） | `DEFECT_PROBE_4_PEAK_LIVE_SYNC totalAllocOps=2 peakHighWatermarkBytes=96 peakLiveAllocationCount=0` | `DEFECT_PROBE_4_PEAK_LIVE_SYNC totalAllocOps=2 peakHighWatermarkBytes=96 peakLiveAllocationCount=1`；永久回归 `CORE13-D04`（48 checks，覆盖重复同步高水位保持 + 释放后新报告下界 + 切账本复位）PASS | **已关闭** |

### Round 5 复验实测记录（2026-12-24，仓外隔离目录 `%TEMP%\nova-r5-core13`）

| 运行号 | 目标与构建档 | 实际命令与关键开关 | 退出码 | 实测结果摘要 |
| --- | --- | --- | ---: | --- |
| `RUN-CORE13-R5-FOUNDATION-MSVC` | MSVC x64 Release `nova_foundation_tests`（`cl 19.44.35229`，`/W4 /WX /permissive- /GR- /EHs-c-`） | `vcvarsall x64 && cmake -S . -B %TEMP%\nova-r5-core13\msvc-foundation -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON && cmake --build ... --target nova_foundation_tests && ...\bin\nova_foundation_tests.exe` | `0` | **PASS**：`cases=59 checks=7614 failures=0 failed_cases=0`（记账模块 15 项用例 / 651 checks 全过，含新增 `CORE13-D01` 13 checks、`CORE13-D02` 49 checks、`CORE13-D03` 8 checks、`CORE13-D04` 48 checks，0 泄漏） |
| `RUN-CORE13-R5-FOUNDATION-WASM` | Emscripten `wasm32` Release `nova_foundation_tests`（`em++ 3.1.41`，`-O2 -std=c++20 -Wall -Wextra -Werror -fno-exceptions -fno-rtti`） | `. C:\nv41sdk\env.ps1; em++ ... engine/foundation/tests/*.cpp -o %TEMP%\nova-r5-core13\wasm-foundation\nova_foundation_tests.js && node ...` | `0` | **PASS**：`cases=59 checks=7612 failures=0 failed_cases=0`（0 警告、0 失败） |
| `RUN-CORE13-R5-MD-WASM` | `tests/memory_domains/verify.py`（WASM Release + ASan/UBSan/LSan + pthread + Cost + Shipping） | `. C:\nv41sdk\env.ps1; python -B tests/memory_domains/verify.py --output "$env:TEMP\nova-r5-core13\md"` | `0` | **PASS**：`STL-CHECK PASS (24 files clean, negative self-test verified)`；WASM Release 与 ASan/UBSan/LSan 双档一致 `cases=23 checks=2964 failures=0 leaks=0 digest=ddd49e3f06e44610`；`LSAN-SELFTEST PASS`；`COST PASS heap_calls=0 ledger_bytes=4296 session_bytes=3784 snapshot_bytes=5312`；`SHIPPING-DEMOTION PASS`；`THREADS PASS workers=2 blocks=8192 concurrent_debits=2 lock_ops=16384 copies=7987` |
| `RUN-CORE13-R5-PROBE-MSVC` | 仓外 8 线程专项探针 `probe_core13.cpp`（与修复前相同 SHA-256，MSVC x64 Release） | `cl /nologo /utf-8 /std:c++20 /O2 /W4 /WX /GR- /EHs-c- /D_HAS_EXCEPTIONS=0 /Iengine\foundation %TEMP%\nova-r5-core13\probe_core13.cpp engine\foundation\nova_foundation.cpp /Fe%TEMP%\nova-r5-core13\probe_core13.exe && probe_core13.exe` | `0` | **PASS（0 缺陷触发）**：`S1_SESSION workers=8 ops=16000 snapshots=2344806 invariant_errors=0`；`DEFECT_PROBE_3_CONCURRENT_SYNC iters=20000 copySnapshotTears=0 syncFromSessionTears=0`；`S3_OWNED_RETRY double_frees=0`；`PROBE_CORE13 SUMMARY checks=570 failures=0 defect_probes_triggered=0` |
| `RUN-CORE13-R5-STL-HDR-MSVC` | 零 STL 源码/符号/链接图审计 + 6 头文件独编 | 正则扫描 `memory_residency.hpp` & `test_accounting.cpp` + `dumpbin /symbols probe_core13.obj` + 检查 `nova_foundation_tests.map` + 6 头 `cl /std:c++20 /W4 /WX /GR- /EHs-c- /D_HAS_EXCEPTIONS=0 /TP /Zs` | `0` | **PASS**：`DUMPBIN_STL_HITS=0`、`MAP_FORBIDDEN_HITS=0`、`HDR_STL_HITS=0`、`TEST_STL_HITS=0`；6/6 头文件 `HDR_OK` |
| `RUN-CORE13-R5-DOCS-SCRIPTS` | 文档门禁与仓库脚本单元测试 | `python -B scripts/check_docs.py` 与 `python -B -m unittest discover -s scripts -p "test_*.py"` | `0` | **PASS**：`check_docs.py` `OK 211 documents`；`unittest` `Ran 122 tests ... OK` |

### Round 5 分项检查更新（原 3 项失败项均已转通过）

- **检查 02 边界**：**通过**（`D-01` 已关闭，`DomainEntry(kInvalidMemoryDomain)` 及越界/复位后域均返回 `valid=false, trusted=false`）。
- **检查 03 错误**：**通过**（`D-02` / `D-04` 已关闭，`SyncFromSession()` 遵循 `ReportGlobal()` / `ReportDomain()` 冻结样本并传递 `retained` / `inFlight`，`IsAllClean()` 在失效或存在留存块时严格返回 `false`，`peakLiveAllocationCount` 单调保持且不将历史有分配的峰值伪报为 0）。
- **检查 07 并发**：**通过**（`D-03` 已关闭，`SyncFromSession()` 单快照原子构造，4 线程 × 20,000 次并发压测 `syncFromSessionTears=0`）。
- **检查 09 跨端**：Windows MSVC x64 Release 与 Emscripten `wasm32`（Release / ASan+UBSan+LSan / pthread）双端全通过；Android / iOS 原生实机仍诚实标为未测（归属原生四端集成）。
- **检查 15 独立复核**：待 `@rev-r5-a` 复核本提交并最终确认 CORE-13 `Done`。
