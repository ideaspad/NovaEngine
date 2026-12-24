# CORE-12 分配失败注入验收证据记录

参照[核心研发验收矩阵 CORE-12](../../docs/engineering/CORE_ACCEPTANCE.md#core-12)、[任务证据模板](../../docs/templates/EVIDENCE.md)、[完成标准](../../docs/engineering/DEFINITION_OF_DONE.md)与 [ADR-0012](../../docs/adr/0012-stl-boundary.md)。

## 任务与预登记

| 项目 | 内容 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) 领域 02（Memory）；台账子项 `CORE-12`（[core-work.md](../../specs/core-work.md)）；主责原编号 `C02-01`（[009-industrial/work.md](../../specs/009-industrial/work.md) / `TASK-009-08`）；需求 `PRD-004`、`PRD-006`；模块规格 [docs/memory.md](../../docs/memory.md)、[docs/foundation.md](../../docs/foundation.md)（`MEM-01..07`、`ARR-02..06`、`HASH-01..04`、`TEXT-02..04`）；前次基线 `bc8b5af`；认领标识 `7ec40b9c-a2ca-406b-9d93-fde2418fe34c` |
| 验收范围 | **交付物**：1) 修复 [engine/foundation/memory/lease.hpp](../../engine/foundation/memory/lease.hpp) 中 `LeaseSpace` 双区部分构造泄漏与无效对象仍可操作缺陷；2) 仓外零 STL C++20 系统性第 N 次分配失败注入探针（`%TEMP%\nova-core-12\probe_core12.cpp`）及本证据报告 `reports/core/CORE-12.md`。<br>**独占写集**：`engine/foundation/memory/`、`reports/core/CORE-12.md`（`tests/stress_wasm_oom/` 保持只读未改动）。<br>**正式消费者**：`engine/foundation` 容器与分配器、[tests/stress_wasm_oom/verify.py](../../tests/stress_wasm_oom/verify.py)（Asset + Scene + VFX）、[tests/harden_handles/verify.py](../../tests/harden_handles/verify.py)、[tests/memory_domains/verify.py](../../tests/memory_domains/verify.py)、[engine/foundation/tests/test_memory.cpp](../../engine/foundation/tests/test_memory.cpp)。<br>**目标等级与构建档**：领域 02 工程核心验收（Emscripten `wasm32` Release `-O2` + `wasm32` ASan+UBSan+LSan `-O1`，`-fno-exceptions -fno-rtti`）。<br>**排除范围**：Windows/Android/iOS 原生主机工具链（当前环境仅部署 Emscripten 3.1.56 + Node v26.13.0，原生 leg 按 [ADR-0024](../../docs/adr/0024-four-platform-delivery.md) 诚实标为未测）。 |
| 预期 | **正常输入**：干净运行统计全部 12 组目标的确切分配点数 `K`（共 `K = 64`），`ActiveCount == 0`、`ActiveBytes == 0`、`ctor == dtor`、`doubleDtor == 0`。<br>**失败输入**：对每组执行 `N = 1..K` 逐次注入第 `N` 次分配失败（另对 `Array`/`SmallVector`/`FlatHashMap`/`SnapshotPublisher` 执行元素第 `k = 1..M` 次搬迁/复制失败，对 `PagedPool` 执行归还拒绝回滚）。每次失败断言：1) 部分构造只销毁已构造项（精确 `ctor == dtor`、无双析构、无保留半成品内存）；2) 原有已持有数据、句柄、容量与代次完全可读且未损；3) 失效对象拒绝后续修改操作；4) 零泄漏字节；5) 记录首个未覆盖分配点 `first_uncovered`（预期 `NONE:0`）。<br>**恢复后首次操作**：解除注入后立即重试同一操作与后续操作必须成功并产生一致结果，析构后零泄漏。 |
| 输入 | 1) 仓外探针 `C:\Users\admin\AppData\Local\Temp\nova-core-12\probe_core12.cpp`（SHA-256: `425BBA74207B82516A3412EFC444157F39DFB931D63D7066DDDF2BA2C82C08BD`），覆盖 12 组固定确定性负载（`total_K = 64`，含 0 B/对齐/溢出/多页扩容/双分配 rehash/拒绝归还）；<br>2) 只读运行 `tests/stress_wasm_oom/verify.py`（4 场景 + WASM 固定内存上限探针，种子内置于 `scenario_endurance.cpp` `0x20261215E2E00010`）；<br>3) `nova_foundation_tests`（55 用例）、`tests/harden_handles/verify.py`（100,000 轮）、`tests/memory_domains/verify.py`（23 用例 + pthread 并发）。 |

## 发现与修复的真实缺陷（`LeaseSpace` 部分构造回滚缺陷）

### 根因与最小反例

在基线 `bc8b5af` 的 [engine/foundation/memory/lease.hpp](../../engine/foundation/memory/lease.hpp) 中，`LeaseSpace::LeaseSpace(AllocatorContext, size_t frameCapacityBytes, size_t crossFrameCapacityBytes)` 需要 **K = 2** 次底层分配（#1 `m_frameArena`、#2 `m_crossArena`）：

1. **当第 N = 1 次分配失败（单次注入使 `m_frameArena` 失败）**：
   - 成员初始化列表仍继续调用 `m_crossArena(allocator, crossFrameCapacityBytes, ...)` 并成功分配 512 B；
   - 结果：`space.IsValid() == false`，但在对象存活期间 `ActiveCount == 1`、`ActiveBytes == 512`、`CrossFrameCapacityBytes() == 512`，且 `space.AllocateCrossFrame(32, 16, cl)` 在**无效 `LeaseSpace` 上返回 `true`**。
2. **当第 N = 2 次分配失败（`m_frameArena` 成功 512 B 后 `m_crossArena` 失败）**：
   - 构造函数未释放已分配的 `m_frameArena`；
   - 结果：`space.IsValid() == false`，但在对象存活期间 `ActiveCount == 1`、`ActiveBytes == 512`、`FrameCapacityBytes() == 512`，且 `space.BeginFrame()` 返回 `true`、`space.AllocateFrame(32, 16, fl)` 在**无效 `LeaseSpace` 上返回 `true`**。
3. **既有测试漏测原因**：`tests/harden_handles/harden_handles_runner.cpp`（第 1171–1180 行）仅断言 `!bad1.IsValid()` 和 `!bad2.IsValid()`，未在 `bad1`/`bad2` 析构前检查 `ActiveBytes() == 0` 或验证无效对象拒绝 `BeginFrame()` / `AllocateFrame()` / `AllocateCrossFrame()`。

### 修复方案（严格 ADR-0012 零 STL，无 ABI/布局变更）

在 [engine/foundation/memory/lease.hpp](../../engine/foundation/memory/lease.hpp)（修复后 SHA-256: `32370BE11F2D7761CC65CA1866FDF4160876917864EFA8B4E47767E94354A3D1`）：

- 构造时若 `crossFrameCapacityBytes == 0` 则不尝试分配 `m_frameArena`；若 `m_frameArena` 无效则向 `m_crossArena` 传入无效 `AllocatorContext{}`，避免 N = 1 失败后继续分配；
- 构造体检查 `if (!m_crossArena.IsValid()) { m_frameArena = LinearArena{}; }`，在 N = 2 失败时立即释放已构造的 `m_frameArena`（部分构造精确回滚至 0 活跃块 / 0 活跃字节）；
- `BeginFrame()`、`AllocateFrame()`、`AllocateCrossFrame()` 与 `ResetCrossFrameIfIdle()` 统一以 `!IsValid()` 防护，确保无效 `LeaseSpace` 拒绝一切状态变更与租约发放。

## 运行与复测

### 环境与工具链（所有运行共用）

| 项目 | 详情 |
| --- | --- |
| 源码基线 | `bc8b5af`（补丁仅修改 `engine/foundation/memory/lease.hpp`，`+16 / -5` 行） |
| 宿主与工具链 | Windows (x64)；Emscripten `emcc 3.1.56 (57b21b8fdcbe3ebb523178b79465254668eab408)`；Node `v26.13.0`；Python `3.14.6`；CMake `4.5.1`；Ninja `1.13.2`；独立仓外缓存 `%TEMP%\nova-core-12\em-cache` |
| 编译选项 | Release: `-std=c++20 -O2 -Wall -Wextra -Werror -fno-rtti -fno-exceptions -ffp-contract=off -sALLOW_MEMORY_GROWTH=0 -sABORTING_MALLOC=0`；Sanitizer: `-std=c++20 -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -g -fno-omit-frame-pointer` + `__lsan_do_leak_check()` |

### 各轮实测记录

| 运行号 | 阶段 / 目标 | 实际命令与关键开关 | 退出码 | 实测结果摘要 |
| --- | --- | --- | ---: | --- |
| `RUN-CORE12-STRESS-BEFORE` | 修复前 `tests/stress_wasm_oom/verify.py`（只读） | `python -B tests/stress_wasm_oom/verify.py --output %TEMP%\nova-core-12\stress_wasm_oom` | `0` | PASS：ASan/UBSan/LSan 3 项负例自检均 `LIVE`；`wasm_capped_release` 与 `wasm_asan_ubsan_lsan` 双档 `4 scenarios`, `checks=1180`, `injected=113`, `recoveries=6`, `leaks=0`, `digest=865638f1017750ba`, `sha256=2e46cb10ec703b9cb4f68c02f0432aee43d91cdce8edd0a755ad23bf94f25271` |
| `RUN-CORE12-FOUNDATION-BEFORE` | 修复前 `nova_foundation_tests` | `emcmake cmake -G Ninja -S . -B %TEMP%\nova-core-12\foundation-build ... && cmake --build ... --target nova_foundation_tests && node .../bin/nova_foundation_tests.js` | `0` | PASS：`cases=55 checks=7496 failures=0 failed_cases=0` |
| `RUN-CORE12-PROBE-BEFORE` | 修复前 `probe_core12.cpp`（Release + ASan/UBSan/LSan） | `em++ ... probe_core12.cpp engine/foundation/nova_foundation.cpp -o probe_core12_before_{rel,san}.js && node ...` | `1` / `1` | **复现失败**：双档均报 `suites=12 total_K=64 total_tested=64 total_hit=64 first_uncovered=NONE:0 checks=22627 failures=7`；全部 7 处失败集中在 `T03_LeaseSpace`（N=1 残留 512 B 且 `AllocateCrossFrame` 误成功；N=2 残留 512 B 且 `BeginFrame`/`AllocateFrame` 误成功） |
| `RUN-CORE12-PROBE-AFTER` | 修复后 `probe_core12.cpp`（Release + ASan/UBSan/LSan + `llvm-nm` + 单头独编） | 同上编译并执行 `probe_core12_after_{rel,san}.js`；`llvm-nm -C probe_core12_after.o`；对 `engine/foundation/memory/*.hpp` 全部 7 个头文件逐一 `-fsyntax-only` 独编 | `0` / `0` | **PASS**：Release 与 ASan/UBSan/LSan 双档均为 `suites=12 total_K=64 total_tested=64 total_hit=64 first_uncovered=NONE:0 checks=22627 failures=0`；`PROBE_LSAN status=CLEAN`；`LLVM_NM_STL_HITS=0`；7/7 头文件独编 `exit=0` |
| `RUN-CORE12-FOUNDATION-AFTER` | 修复后 `nova_foundation_tests` | `cmake --build %TEMP%\nova-core-12\foundation-build --target nova_foundation_tests && node .../bin/nova_foundation_tests.js` | `0` | PASS：`cases=55 checks=7496 failures=0 failed_cases=0` |
| `RUN-CORE12-STRESS-AFTER` | 修复后 `tests/stress_wasm_oom/verify.py`（只读） | `python -B tests/stress_wasm_oom/verify.py --output %TEMP%\nova-core-12\stress_wasm_oom_after` | `0` | PASS：双档 `checks=1180 injected=113 recoveries=6 leaks=0 digest=865638f1017750ba`，与修复前摘要逐位一致 |
| `RUN-CORE12-HANDLES-AFTER` | 修复后下游消费者 `tests/harden_handles/verify.py` | `python -B tests/harden_handles/verify.py --output %TEMP%\nova-core-12\harden_handles_after` | `0` | PASS：3 档（`wasm` / `wasm_undefined` / `wasm_address`）`cycles=100000 checks=2752620 failures=0 leaks=0 overall_hash=4ed669c057f6a720` |
| `RUN-CORE12-DOMAINS-AFTER` | 修复后下游消费者 `tests/memory_domains/verify.py` | `python -B tests/memory_domains/verify.py --output %TEMP%\nova-core-12\memory_domains_after` | `0` | PASS：双档（Release + ASan/UBSan/LSan）`cases=23 checks=2964 failures=0 leaks=0 digest=ddd49e3f06e44610`，含 `LSAN-SELFTEST PASS`、`SHIPPING-DEMOTION PASS`、`OWNER-RETRY` 与 `THREADS PASS` |
| `RUN-CORE12-DOCS-SCRIPTS` | 文档与脚本门禁 | `python -B scripts/check_docs.py` 与 `python -B -m unittest discover -s scripts -p "test_*.py"` | `0` / `0` | PASS：文档检查 `exit=0`；脚本单测 `Ran 122 tests OK` |

### 系统性 N = 1..K 分配失败注入覆盖明细（`RUN-CORE12-PROBE-AFTER`）

| 套件 | 被测类型与路径 | 干净分配点 `K` | 已测点 | 命中点 | 首个漏测点 | 附加失败注入维度 | 断言数 | 修复前失败 | 修复后失败 |
| --- | --- | ---: | ---: | ---: | --- | --- | ---: | ---: | ---: |
| `T01_HeapAllocator` | `HeapAllocator` / `AllocatorContext` | 6 | 6 | 6 | `0` (无) | 多对齐（1..256 B）与 0 B 块完整性 | 4,425 | 0 | 0 |
| `T02_LinearArena` | `LinearArena` | 1 | 1 | 1 | `0` (无) | 193 B / 64 B 对齐失败保游标、256 B 满载 +1 拒绝、Reset 恢复 | 19 | 0 | 0 |
| `T03_LeaseSpace` | `LeaseSpace` | 2 | 2 | 2 | `0` (无) | 存活期内 0 残留校验 + 无效态拒绝 `BeginFrame`/`Allocate*` | 44 | **7** | **0** |
| `T04_PagedPool` | `PagedPool<TrackedItem, 4>` | 7 | 7 | 7 | `0` (无) | 257 项跨 5 页 + `Entry[4]->Entry[8]` 扩容 + 拒绝释放回滚 | 5,625 | 0 | 0 |
| `T05_SlabAllocator` | `SlabAllocator` | 6 | 6 | 6 | `0` (无) | 5 尺寸档（16..256 B）+ Class 0 跨页溢出（33 块） | 10,351 | 0 | 0 |
| `T06_UniqueShared` | `Unique<T>` / `Shared<T>` | 6 | 6 | 6 | `0` (无) | 6 节点复合所有权图部分构造销毁 + 旧图存活完整性 | 89 | 0 | 0 |
| `T07_TrackedAllocators` | `TrackedMemorySession` / `HostOwnedAllocator<16>` / `DomainBoundAllocator` | 4 | 4 | 4 | `0` (无) | 分域账本一致 + 非法对齐与尺寸溢出拒绝 | 56 | 0 | 0 |
| `T08_Array` | `Array<TrackedItem>` | 3 | 3 | 3 | `0` (无) | 另测 `k = 1..8` 元素搬迁失败逆序销毁（精确 `k-1` 项） | 861 | 0 | 0 |
| `T09_SmallVector` | `SmallVector<TrackedItem, 4>` | 2 | 2 | 2 | `0` (无) | 另测 inline->heap `k = 1..4` 搬迁失败逆序销毁与内联保护 | 284 | 0 | 0 |
| `T10_String_Intern` | `String` / `StringInternTable` | 17 | 17 | 17 | `0` (无) | 自引用追加扩容 + 10 项驻留（桶扩容/条目扩容/字节分配） | 420 | 0 | 0 |
| `T11_FlatHashMap` | `FlatHashMap<uint64_t, T>` & `FlatHashMap<MoveOnlyKey, T>` | 8 | 8 | 8 | `0` (无) | 移动专有键双分配 `RehashTo`（`slots` + `originIndices`）+ `k = 1..6` 搬迁失败 | 268 | 0 | 0 |
| `T12_SnapshotPublisher` | `SnapshotPublisher<TrackedItem>` | 2 | 2 | 2 | `0` (无) | 持有旧读者并发发布 + `k = 1..6` 复制失败逆序销毁 | 185 | 0 | 0 |
| **合计** | **12 组全覆盖** | **64** | **64** | **64** | **`NONE:0`** | **零未覆盖点，精确 `ctor == dtor`，0 泄漏字节** | **22,627** | **7** | **0** |

> 原始日志与产物留存目录：`C:\Users\admin\AppData\Local\Temp\nova-core-12\`（含 `probe_core12.cpp`、`probe_core12_{before,after}_{rel,san}.{js,wasm}`、`stress_wasm_oom/summary.json`、`stress_wasm_oom_after/summary.json`、`harden_handles_after/`、`memory_domains_after/`、`foundation-build/`）。

## 分项判定与独立复核

按[完成标准 15 项检查](../../docs/engineering/DEFINITION_OF_DONE.md#15-项验收检查)逐项记录：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | --- | --- |
| 01 功能 | `CORE-12`、`MEM-01..07` 正常分配、租约、池、容器流程 | `RUN-CORE12-PROBE-AFTER`（22,627 断言）、`RUN-CORE12-FOUNDATION-AFTER`（7,496 断言） | 通过 | 无 |
| 02 边界 | 0 B、对齐上限、256 B 满载 +1、跨页扩容、`LeaseSpace` 零容量/非法态拒绝、7 个单头独编 | `RUN-CORE12-PROBE-AFTER`（7/7 单头 `exit=0`）、`RUN-CORE12-HANDLES-AFTER`（2,752,620 断言） | 通过 | 无 |
| 03 错误 | `N = 1..64` 逐次 OOM 与 `k = 1..M` 搬迁/复制失败返回空/错误状态，不静默吞错 | `RUN-CORE12-PROBE-BEFORE`（检出 7 处 `LeaseSpace` 缺陷）→ `RUN-CORE12-PROBE-AFTER`（0 失败） | 通过 | 无 |
| 04 恢复 | 保留原失败反例；失败后旧数据完整可读、无残留内存，解除注入后首次及后续操作成功 | `RUN-CORE12-PROBE-BEFORE` + `RUN-CORE12-PROBE-AFTER` + `RUN-CORE12-STRESS-AFTER`（`recoveries=6`） | 通过 | 无 |
| 05 生命周期 | 精确 `ctor == dtor`、`doubleDtor == 0`、逆序销毁仅限已构造项、`LeaseSpace` 帧代次与跨帧隔离 | `RUN-CORE12-PROBE-AFTER`、`RUN-CORE12-HANDLES-AFTER`、`RUN-CORE12-DOMAINS-AFTER` | 通过 | 无 |
| 06 内存 | 零泄漏字节、ASan+UBSan+LSan LIVE 活性自检 + 0 报错、`ActiveBytes == 0`、`LLVM_NM_STL_HITS == 0` | `RUN-CORE12-PROBE-AFTER`（`PROBE_LSAN status=CLEAN`）、`RUN-CORE12-STRESS-AFTER`、`RUN-CORE12-DOMAINS-AFTER` | 通过 | 无 |
| 07 并发 | 分域记账并发安全性（`memory_domains` 2 workers / 8192 blocks） | `RUN-CORE12-DOMAINS-AFTER`（`THREADS PASS workers=2 blocks=8192`） | 通过 | 分配失败注入本身主要针对单所有者分配器与容器 |
| 08 性能 | 非本项核心验收目标，附带核对 `memory_domains` 零堆分配记账成本无退化 | `RUN-CORE12-DOMAINS-AFTER`（`COST PASS heap_calls=0 ledger_pair_ms=0.433`） | 通过 | 无 |
| 09 跨端 | WASM Release 与 WASM ASan+UBSan+LSan 双档摘要一致；Windows/Android/iOS 原生主机 leg 未在当前环境实跑 | `RUN-CORE12-STRESS-AFTER`（`digest=865638f1017750ba`）、`RUN-CORE12-DOMAINS-AFTER`（`digest=ddd49e3f06e44610`）、`RUN-CORE12-PROBE-AFTER` | 未测 | 缺 Windows/Android/iOS 原生编译器；负责人：原生工具链集成；复测条件：在含原生 C++20 编译器环境重跑 `probe_core12.cpp` |
| 10 正式集成 | 已通过 `stress_wasm_oom`（Asset+Scene+VFX）、`harden_handles`、`memory_domains` 正式引擎静态库消费验证 | `RUN-CORE12-STRESS-AFTER`、`RUN-CORE12-HANDLES-AFTER`、`RUN-CORE12-DOMAINS-AFTER` | 通过 | 无（纯基础设施层消费验证，独立游戏产品级验收另归 M5/PILOT） |
| 11 真实制品 | WASM 构建开关、链接图、导入审计、零 STL 符号审计全部留证 | `RUN-CORE12-STRESS-AFTER`、`RUN-CORE12-HANDLES-AFTER`、`RUN-CORE12-PROBE-AFTER` | 通过 | 仅覆盖 Emscripten `wasm32` 制品；原生四端制品见检查 09 |
| 12 可观测性 | 每次运行记录运行号、精确 `K`/命中点/`first_uncovered`、失败首因与日志路径 | 本文档与 `%TEMP%\nova-core-12\` 原始日志 | 通过 | 无 |
| 13 自动化回归 | `check_docs.py`、`scripts/test_*.py`、`nova_foundation_tests`、`stress_wasm_oom`、`harden_handles`、`memory_domains` 全过 | `RUN-CORE12-DOCS-SCRIPTS`、`RUN-CORE12-FOUNDATION-AFTER`、`RUN-CORE12-STRESS-AFTER`、`RUN-CORE12-HANDLES-AFTER`、`RUN-CORE12-DOMAINS-AFTER` | 通过 | 无 |
| 14 兼容 | `LeaseSpace` 布局/ABI/公开签名零变更，所有既有消费者无回归重跑通过 | `RUN-CORE12-FOUNDATION-AFTER`、`RUN-CORE12-HANDLES-AFTER`、`RUN-CORE12-DOMAINS-AFTER` | 通过 | 无 |
| 15 独立复核 | 待独立复核人 `@rev-core-infra` 核查 `lease.hpp` 补丁、复跑 `probe_core12.cpp` 与本证据报告 | 待填 | 未测 | 负责人：`@rev-core-infra`；复测条件：按本文命令复跑 `probe_core12.cpp`、`nova_foundation_tests` 与 `stress_wasm_oom` |

### 独立复核意见

*待 `@rev-core-infra` 填写复核日期、复现命令、分项意见与结论。*
