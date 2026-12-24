# CORE-14 帧临时内存与跨帧租约生命周期验收证据记录

参照[核心研发验收矩阵 CORE-14](../../docs/engineering/CORE_ACCEPTANCE.md#core-14)、[任务证据模板](../../docs/templates/EVIDENCE.md)、[完成标准](../../docs/engineering/DEFINITION_OF_DONE.md)与 [ADR-0012](../../docs/adr/0012-stl-boundary.md)。

## 任务与预登记

| 项目 | 内容 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) 领域 02（Memory）；台账子项 `CORE-14`（[core-work.md](../../specs/core-work.md)）；主责原编号 `C02-01`（[009-industrial/work.md](../../specs/009-industrial/work.md) / `TASK-009-08`）；需求 `PRD-004`、`PRD-006`；依赖 `CORE-12`（[CORE-12.md](CORE-12.md)）；模块规格 [docs/memory.md](../../docs/memory.md)、[docs/foundation.md](../../docs/foundation.md)（`MEM-02`、`MEM-03`、`MEM-07`）；基线 `f82b667`；认领标识 `7ec40b9c-a2ca-406b-9d93-fde2418fe34c` |
| 验收范围 | **交付物**：1) 修复 [engine/foundation/memory/lease.hpp](../../engine/foundation/memory/lease.hpp) 中两处真实跨帧/跨实例生命周期缺陷（`ResetCrossFrameIfIdle()` 缺少跨帧复位代次防护导致旧 `CrossFrame` 票据读取并可伪造释放新活块载荷；以及 `LeaseSpace` 销毁重建复用相同底层地址时的顺序生命周期 ABA 缺陷）；2) 仓外零 STL C++20 探针（`%TEMP%\nova-core-14\probe_core14.cpp`）及本证据报告 `reports/core/CORE-14.md`。<br>**独占写集**：`engine/foundation/memory/`、`reports/core/CORE-14.md`（`tests/memory_domains/`、`tests/stress_wasm_oom/`、`tests/harden_handles/` 保持只读未改动）。<br>**正式消费者**：`engine/foundation` 帧线性分配器与租约空间（[linear_arena.hpp](../../engine/foundation/memory/linear_arena.hpp)、[lease.hpp](../../engine/foundation/memory/lease.hpp)）、[engine/foundation/tests/test_memory.cpp](../../engine/foundation/tests/test_memory.cpp)、[tests/memory_domains/verify.py](../../tests/memory_domains/verify.py)、[tests/stress_wasm_oom/verify.py](../../tests/stress_wasm_oom/verify.py)、[tests/harden_handles/verify.py](../../tests/harden_handles/verify.py)。<br>**目标等级与构建档**：领域 02 工程核心验收（MSVC 19.44.35229.0 x64 Release `/W4 /WX` + Emscripten `wasm32` Release `-O2 -Wall -Wextra -Werror` + Emscripten `wasm32` ASan+UBSan+LSan `-O1`，全部关闭异常与 RTTI）。<br>**排除范围**：Android/iOS 原生主机工具链（当前环境具备 Windows MSVC x64 与 Emscripten 3.1.41-git + Node v26.13.0，Android/iOS leg 按 [ADR-0024](../../docs/adr/0024-four-platform-delivery.md) 诚实标为未测）。 |
| 预期 | **正常输入**：1) `LinearArena` 5 层嵌套 `Mark()`/`Rewind()` 临时作用域保留外层数据并精确复用内层地址；2) `1, 2, 4, 8, 16, 32, 64` 对齐边界及 `193 B / 256 B` 经典填充与复位后复分配全通过；3) `LeaseSpace` 帧租约每帧复位、`CrossFrame` 稳定票据跨 256 帧保持原址与字节完整，以及独立任务临时 `LinearArena` 跨帧移交稳定副本；4) `ActiveCount == 0`、`ActiveBytes == 0`、`PROBE_LSAN status=CLEAN`。<br>**失败输入**：1) 非法回退标记（`mark > UsedBytes()` / 过期深层标记 / `SIZE_MAX`）拒绝且不改游标；2) 非法对齐（`0`、非二次幂 `3..255`、超 `baseAlignment`、`SIZE_MAX`）在非零与零字节请求下均 fail-closed 且不改游标与输出参数；3) 精确耗尽与耗尽 `+1 B` 拒绝且保旧数据与输出哨兵；4) 复位/重建复用**完全相同内存地址**后，旧帧票据、旧 `CrossFrame` 票据（含新载荷中出现旧 64 B 头字节重放）及已销毁 `LeaseSpace` 的旧票据必须全部被 `Resolve` / `Release` 在 O(1) 内拒绝，绝不读取、写入或释放新活块。<br>**恢复后首次操作**：`Reset()`、`BeginFrame()` 与 `ResetCrossFrameIfIdle()` 后立即再次分配成功并复用起始地址，连续多轮零泄漏；保留 CORE-12 部分构造 OOM 零残留回滚契约。 |
| 输入 | 1) 仓外探针 `C:\Users\admin\AppData\Local\Temp\nova-core-14\probe_core14.cpp`（SHA-256: `7BB75E7DA315E3B654871D66314995542B06799028EDF473AAA216E09B0BADDA`），包含 4 组确定性套件（`S01..S04`，共 11,430 项断言）；<br>2) 只读运行 `tests/memory_domains/verify.py`（23 用例 + pthread 并发 + LSan 负例自检）；<br>3) `nova_foundation_tests`（55 用例，7,496 断言，WASM32 + MSVC x64 双档）；<br>4) 只读运行 `tests/stress_wasm_oom/verify.py`（4 场景 + WASM 固定内存上限探针，种子 `0x20261215E2E00010`）与 `tests/harden_handles/verify.py`（100,000 轮，3 构建档，种子 `0x20261215484E444C`）。 |

## 发现与修复的真实缺陷（`LeaseSpace` 跨帧复位与跨实例地址复用 ABA）

### 根因与最小反例

在基线 `f82b667` 的 [engine/foundation/memory/lease.hpp](../../engine/foundation/memory/lease.hpp)（修复前保留了 CORE-12 部分构造回滚修复）中，实际探针 `S04_CrossFrameAsyncTicketAndReuse` 复现出 **2 处真实缺陷（共 15 处断言失败，MSVC x64 / WASM Release / WASM ASan+UBSan+LSan 三档 100% 一致复现）**：

1. **缺陷 1：`ResetCrossFrameIfIdle()` 缺少跨帧复位代次（`m_crossEpoch`），旧 `CrossFrame` 票据在复用同一区域后会读取并可破坏新活块载荷（`S04` 4B，7 处失败）**：
   - 最小反例：在 `LeaseSpace(alloc, 512, 512)` 依次申请 `c1(64 B)`（占 `[0..128)`）与 `c2(64 B)`（头 `[128..192)`、载荷 `[192..256)`），随后释放 `c1`/`c2` 并调用 `ResetCrossFrameIfIdle()`。紧接着申请 `c3(256 B)`（头 `[0..64)`、用户载荷 `[64..320)`），此时 `c3` 的活载荷完整覆盖 `c2` 旧头与旧载荷地址。
   - 故障表现：原 `LeaseSpace::Resolve()` 对 `LeaseKind::CrossFrame` 未做任何跨复位代次校验，直接对 `HeaderAddress(c2)`（`crossBase + 128`，此时属于 `c3` 的活载荷）执行 64 B `memcpy`，违反 `lease.hpp` “绝不触碰已回收存储”契约；当 `c3` 用户载荷中出现匹配旧头的 64 B 数据（如序列化回放或拷贝缓冲）时，`Resolve(c2)` 误返回指向 `c3` 载荷内部的非空指针，`Release(c2)` 误返回 `true` 并向 `c3` 载荷写入 8 B 零值，同时将 `m_crossLeaseCount` 从 `1` 错减为 `0`，导致随后 `ResetCrossFrameIfIdle()` 在 `c3` 仍存活时将 `c3` 整块清空。
2. **缺陷 2：`LeaseSpace` 令牌缺少实例身份，销毁重建复用相同底层地址时旧票据可劫持新实例活块（`S04` 4C，8 处失败）**：
   - 最小反例：使用复用同址的宿主/池分配器（建模 `HeapAllocator`/malloc LIFO 复用或世界重载），构造 `space1`、`BeginFrame()` 并申请 `staleFrame(64 B)` 与 `staleCross(64 B)` 后销毁 `space1`；随后构造 `space2`（获得完全相同的 `m_frameArena`/`m_crossArena` 基址）、`BeginFrame()` 并申请 `newFrame(64 B)` 与 `newCross(64 B)`。
   - 故障表现：因每个 `LeaseSpace` 的 `m_frameEpoch` 与 `m_nextToken` 均从 `0` 起步，`space2` 颁发的 `newFrame` / `newCross` 与 `space1` 的 `staleFrame` / `staleCross` 在 `token`、`epoch`、`sizeBytes`、`payload`、`kind` 上逐位相同；迟到回调将 `staleFrame` / `staleCross` 传入 `space2.Resolve()` 均误返回新活块地址，传入 `space2.Release()` 直接销毁 `space2` 的活租约。

### 修复方案（严格 ADR-0012 零 STL，完整保留 CORE-12 修复与 `Lease`/`LeaseHeader` 布局）

在 [engine/foundation/memory/lease.hpp](../../engine/foundation/memory/lease.hpp)（修复后 SHA-256: `AD1B55CCF9AB36A96222E783A110C5A3443365E3FBF3FD0CE3A362D7653C9D9C`，`+49 / -14` 行；[linear_arena.hpp](../../engine/foundation/memory/linear_arena.hpp) 无缺陷未修改，SHA-256: `C14D260AF9E6C1A0A12CF53E05B80AA65B9C24CA9280190ECABA82C010396808`）：

- **实例级令牌命名空间（防跨实例/顺序生命周期 ABA）**：引入零 STL `detail::NextLeaseSpaceTokenBase()`（仅用 `<atomic>` `std::atomic<uint64_t>`，与 `allocator.hpp` / `paged_pool.hpp` 一致），在有效构造时将单调非零 32 位实例标识写入 `m_nextToken` 高 32 位，低 32 位保留每实例顺序号（`1..UINT32_MAX`）。`Resolve()` 在读取任何 Arena 内存前先以 O(1) 核对 `!IsValid()`、`(lease.token >> 32) == (m_nextToken >> 32)` 且低 32 位非零。
- **跨帧复位代次（`m_crossEpoch`）**：新增 `uint64_t m_crossEpoch`（有效构造初始化为 `1`，无效/失败构造保持 `0`）与只读查询 `CrossFrameEpoch()`。`AllocateCrossFrame()` 在头与票据中写入 `m_crossEpoch`，`ResetCrossFrameIfIdle()` 在空闲复位时防溢出自增 `m_crossEpoch`，`Resolve()` 对 `LeaseKind::CrossFrame` 在读取任何 Arena 内存前先核对 `lease.epoch == m_crossEpoch`。
- **完整保留 CORE-12 修复与结构布局**：构造任一 Arena 失败时仍立即回滚 `m_frameArena = LinearArena{}`（0 活跃块/0 活跃字节，且不消耗实例号、保持 `m_crossEpoch == 0`）；`Lease` 与 64 B `LeaseHeader` 布局零变更。

## 运行与复测

### 环境与工具链（所有运行共用）

| 项目 | 详情 |
| --- | --- |
| 源码基线 | `f82b667d938374c34b20fa7f81fda259df2e9ffa`（补丁仅修改 `engine/foundation/memory/lease.hpp`，`+49 / -14` 行） |
| 宿主与工具链 | Windows (x64)；MSVC `cl 19.44.35229.0`（`D:\UnityBuildTools2022`）；Emscripten `emcc 3.1.41-git (71634e036d20209a5d81c2b2171e145b44de1e12)`（`C:\nv41sdk\emsdk\install\emscripten`）；Node `v26.13.0`；Python `3.14.6`；CMake `4.5.1`；Ninja `1.13.2`；独立仓外缓存 `%TEMP%\nova-core-14\em-cache` |
| 编译选项 | MSVC x64 Release: `/std:c++20 /O2 /W4 /WX /EHs-c- /GR-`；WASM Release: `-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off -sALLOW_MEMORY_GROWTH=1 -sSTACK_OVERFLOW_CHECK=2`；WASM Sanitizer: `-std=c++20 -O1 -g -Wall -Wextra -Werror -fno-exceptions -fno-rtti -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer` + `__lsan_do_leak_check()` |

### 各轮实测记录

| 运行号 | 阶段 / 目标 | 实际命令与关键开关 | 退出码 | 实测结果摘要 |
| --- | --- | --- | ---: | --- |
| `RUN-CORE14-MD-BEFORE` | 修复前 `tests/memory_domains/verify.py`（只读） | `python -B tests/memory_domains/verify.py --output %TEMP%\nova-core-14\md` | `0` | PASS：双档（WASM Release + ASan/UBSan/LSan）`cases=23 checks=2964 failures=0 leaks=0 digest=ddd49e3f06e44610 cases_sha256=8d39d5b3b24d280b2056ce6b647f8595acb6f7b7396d8915a60e627d1bcb812c`；`LSAN-SELFTEST PASS`、`SHIPPING-DEMOTION PASS`、`THREADS PASS` |
| `RUN-CORE14-FND-BEFORE` | 修复前 `nova_foundation_tests`（WASM） | `emcmake cmake -G Ninja -S . -B %TEMP%\nova-core-14\foundation-wasm -DCMAKE_BUILD_TYPE=Release -DNOVA_BUILD_HEADLESS=ON -DNOVA_BUILD_RENDERING=OFF -DBUILD_TESTING=ON && cmake --build ... --target nova_foundation_tests && node .../bin/nova_foundation_tests.js` | `0` | PASS：`cases=55 checks=7496 failures=0 failed_cases=0` |
| `RUN-CORE14-PROBE-BEFORE-MSVC` | 修复前 `probe_core14.cpp`（MSVC x64 Release `/W4 /WX`） | `vcvars64.bat && cl /nologo /std:c++20 /O2 /W4 /WX /EHs-c- /GR- ... probe_core14.cpp engine/foundation/nova_foundation.cpp && probe_core14_before_msvc.exe` | `1` | **复现失败**：`suites=4 checks=11430 failures=15 ptr_bits=64 digest=ddf8d7c212204fe6`（`S01..S03` 0 失败；`S04` 15 处失败：4B 7 处 + 4C 8 处） |
| `RUN-CORE14-PROBE-BEFORE-WASM` | 修复前 `probe_core14.cpp`（WASM Release + ASan/UBSan/LSan） | `em++ ... probe_core14.cpp engine/foundation/nova_foundation.cpp -o probe_core14_before_{rel,san}.js && node ...` | `1` / `1` | **复现失败**：双档均为 `suites=4 checks=11430 failures=15 ptr_bits=32 digest=ddf8d7c212204fe6`（与 MSVC 摘要逐位一致，`PROBE_LSAN status=CLEAN`） |
| `RUN-CORE14-PROBE-AFTER-MSVC` | 修复后 `probe_core14.cpp`（MSVC x64 Release `/W4 /WX`） | 同上编译并执行 `probe_core14_after_msvc.exe` | `0` | **PASS**：`suites=4 checks=11430 failures=0 ptr_bits=64 digest=ddf8dcc212205865` |
| `RUN-CORE14-PROBE-AFTER-WASM` | 修复后 `probe_core14.cpp`（WASM Release + ASan/UBSan/LSan + `llvm-nm`） | 同上编译并执行 `probe_core14_after_{rel,san}.js`；`llvm-nm -C probe_core14_after.o` | `0` / `0` | **PASS**：双档均为 `suites=4 checks=11430 failures=0 ptr_bits=32 digest=ddf8dcc212205865`（与 MSVC 摘要逐位一致）；`PROBE_LSAN status=CLEAN`；`LLVM_NM_STL_HITS=0` |
| `RUN-CORE14-STANDALONE-HDR` | 修复后 `engine/foundation/memory/*.hpp` 7 头文件独编（WASM + MSVC） | 通过 `#include "memory/<hdr>"` 最小桩分别执行 `em++ -std=c++20 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -fsyntax-only` 与 `cl /std:c++20 /W4 /WX /EHs-c- /GR- /Zs` | `0` / `0` | PASS：Emscripten `7/7`，MSVC x64 `7/7` |
| `RUN-CORE14-FND-AFTER` | 修复后 `nova_foundation_tests`（WASM32 + MSVC x64） | 分别重建并运行 `foundation-wasm/bin/nova_foundation_tests.js` 与 `foundation-msvc/bin/nova_foundation_tests.exe` | `0` / `0` | PASS：WASM32 与 MSVC x64 双档均为 `cases=55 checks=7496 failures=0 failed_cases=0` |
| `RUN-CORE14-MD-AFTER` | 修复后 `tests/memory_domains/verify.py`（只读） | `python -B tests/memory_domains/verify.py --output %TEMP%\nova-core-14\md_after` | `0` | PASS：双档 `cases=23 checks=2964 failures=0 leaks=0 digest=ddd49e3f06e44610 cases_sha256=8d39d5b3b24d280b2056ce6b647f8595acb6f7b7396d8915a60e627d1bcb812c`（与修复前逐位一致） |
| `RUN-CORE14-STRESS-AFTER` | 修复后 `tests/stress_wasm_oom/verify.py`（只读） | `python -B tests/stress_wasm_oom/verify.py --output %TEMP%\nova-core-14\stress_wasm_oom_after` | `0` | PASS：ASan/UBSan/LSan 3 项负例自检 `LIVE`；双档 `scenarios=4 checks=1180 injected=113 recoveries=6 leaks=0 digest=865638f1017750ba sha256=2e46cb10ec703b9cb4f68c02f0432aee43d91cdce8edd0a755ad23bf94f25271` |
| `RUN-CORE14-HANDLES-AFTER` | 修复后 `tests/harden_handles/verify.py`（只读） | `python -B tests/harden_handles/verify.py --output %TEMP%\nova-core-14\harden_handles_after` | `0` | PASS：3 档（`wasm` / `wasm_undefined` / `wasm_address`）`cycles=100000 checks=2752620 failures=0 leaks=0 overall_hash=e892ff48328dcf37`（三档哈希一致） |
| `RUN-CORE14-DOCS-SCRIPTS` | 文档与脚本门禁 | `python -B scripts/check_docs.py` 与 `python -B -m unittest discover -s scripts -p "test_*.py"` | `0` / `0` | PASS：文档检查 `exit=0`；脚本单测 `Ran 122 tests OK` |

### `probe_core14.cpp` 分组验收明细（MSVC x64 + WASM Release + WASM ASan/UBSan/LSan）

| 套件 | 验收维度（对应 CORE-14 条款） | 覆盖点摘要 | 修复前失败 | 修复后失败 |
| --- | --- | --- | ---: | ---: |
| `S01_NestedTransientScopes` | 嵌套临时分配与作用域标记 | 5 层嵌套 `Mark()`/`Rewind()`、内层耗尽后回退恢复、同址复用、过期/越界标记拒绝、作用域内 0 B 校验、移动语义转移 | 0 | **0** |
| `S02_AlignmentBoundaries` | 对齐边界与非法对齐拒绝 | `1, 2, 4, 8, 16, 32, 64` 有效对齐；`baseAlignment` 分档上限拒载；23 组非法对齐（`0`、非二次幂、超上限、`SIZE_MAX`）在非零与 0 B 请求下拒载；错位底层指针构造拒载与零泄漏释放 | 0 | **0** |
| `S03_ExhaustionAndRecovery` | 精确耗尽、`+1 B` fail-closed 与复位恢复 | `LinearArena` 100 轮 `193+63=256 B` 与单次 `256/256 B` 耗尽 `+1 B` 拒载与 `Reset()` 恢复；`LeaseSpace` 帧/跨帧精确耗尽 `+1 B`、`< 64 B` 容量拒载、`BeginFrame()`/`ResetCrossFrameIfIdle()` 恢复；CORE-12 N=1/N=2 OOM 回滚复验 | 0 | **0** |
| `S04_CrossFrameAsyncTicketAndReuse` | 跨帧异步票据与同址复用防护 | 4A：256 帧同址复用拒绝旧帧回调并保持跨帧票据完整；4B：`ResetCrossFrameIfIdle()` 后新活块载荷覆盖旧头/旧载荷（含头字节重放）拒绝旧 `CrossFrame` 票据；4C：`LeaseSpace` 销毁重建复用同址拒绝旧实例票据；4D：独立任务 `LinearArena` 跨帧移交稳定副本 | **15** | **0** |
| **合计** | **4 组全覆盖（11,430 断言）** | **MSVC x64 / WASM Release / WASM ASan+UBSan+LSan 三档同摘要 `ddf8dcc212205865`** | **15** | **0** |

> 原始日志与产物留存目录：`C:\Users\admin\AppData\Local\Temp\nova-core-14\`（含 `probe_core14.cpp`、`probe_core14_{before,after}_msvc.exe`、`probe_core14_{before,after}_{rel,san}.{js,wasm}`、`foundation-wasm/`、`foundation-msvc/`、`md/`、`md_after/`、`stress_wasm_oom_after/`、`harden_handles_after/`）。

## 分项判定与独立复核

按[完成标准 15 项检查](../../docs/engineering/DEFINITION_OF_DONE.md#15-项验收检查)逐项记录：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | --- | --- |
| 01 功能 | `CORE-14`、`MEM-02/03/07` 嵌套临时作用域、对齐、耗尽复位、跨帧票据与稳定副本移交 | `RUN-CORE14-PROBE-AFTER-MSVC`、`RUN-CORE14-PROBE-AFTER-WASM`（11,430 断言）、`RUN-CORE14-FND-AFTER`（7,496 断言） | 通过 | 无 |
| 02 边界 | `1..64` 对齐、23 组非法对齐、0 B 边界、精确耗尽与 `+1 B`、`< 64 B` 租约容量、7/7 单头独编 | `RUN-CORE14-PROBE-AFTER-MSVC`、`RUN-CORE14-PROBE-AFTER-WASM`、`RUN-CORE14-STANDALONE-HDR` | 通过 | 无 |
| 03 错误 | 过期/越界标记、非法对齐、耗尽 `+1 B`、旧帧/旧跨帧/旧实例票据均显式返回 `false`/`nullptr` | `RUN-CORE14-PROBE-BEFORE-{MSVC,WASM}`（检出 15 处缺陷）→ `RUN-CORE14-PROBE-AFTER-{MSVC,WASM}`（0 失败） | 通过 | 无 |
| 04 恢复 | 保留修复前 15 处失败反例；失败不破坏旧数据与游标；`Reset()`/`BeginFrame()`/`ResetCrossFrameIfIdle()` 后首分配成功 | `RUN-CORE14-PROBE-AFTER-{MSVC,WASM}`、`RUN-CORE14-STRESS-AFTER`（`recoveries=6`） | 通过 | 无 |
| 05 生命周期 | 跨帧复位、跨帧区空闲复位、实例销毁重建三类同址复用下旧票据 O(1) 拒绝，绝不读写新活块 | `RUN-CORE14-PROBE-AFTER-{MSVC,WASM}`、`RUN-CORE14-HANDLES-AFTER`（2,752,620 断言） | 通过 | 无 |
| 06 内存 | 零泄漏字节、ASan+UBSan+LSan LIVE 活性自检 + 0 报错、`ActiveBytes == 0`、`LLVM_NM_STL_HITS == 0` | `RUN-CORE14-PROBE-AFTER-WASM`（`PROBE_LSAN status=CLEAN`）、`RUN-CORE14-MD-AFTER`、`RUN-CORE14-STRESS-AFTER` | 通过 | 无 |
| 07 并发 | 实例 ID 分配使用无锁 `std::atomic<uint64_t>`；分域并发回归 `memory_domains` 2 workers / 8192 blocks 全过 | `RUN-CORE14-MD-AFTER`（`THREADS PASS workers=2 blocks=8192`） | 通过 | `LinearArena` / `LeaseSpace` 本身为单所有者帧/租约存储，多线程共享需按规格使用独立任务区 |
| 08 性能 | 非本项核心性能验收；确认 `memory_domains` 零堆分配记账与 `harden_handles` 100k 轮耗时无退化 | `RUN-CORE14-MD-AFTER`（`COST PASS heap_calls=0 ledger_pair_ms=0.367`）、`RUN-CORE14-HANDLES-AFTER`（`0.14s`） | 通过 | 无 |
| 09 跨端 | Windows MSVC x64 Release 与 Emscripten WASM32 Release / ASan+UBSan+LSan 三档同摘要 `ddf8dcc212205865`；Android/iOS 原生 leg 未在当前环境实跑 | `RUN-CORE14-PROBE-AFTER-MSVC`、`RUN-CORE14-PROBE-AFTER-WASM`、`RUN-CORE14-FND-AFTER` | 未测 | 缺 Android NDK / macOS iOS 工具链；负责人：原生四端集成；复测条件：在含 Android/iOS 原生 C++20 环境复跑 `probe_core14.cpp` |
| 10 正式集成 | 已通过 `nova_foundation_tests`（双端）、`memory_domains`、`stress_wasm_oom`、`harden_handles` 正式引擎静态库消费验证 | `RUN-CORE14-FND-AFTER`、`RUN-CORE14-MD-AFTER`、`RUN-CORE14-STRESS-AFTER`、`RUN-CORE14-HANDLES-AFTER` | 通过 | 纯基础设施层消费验证，独立游戏产品级验收另归 M5/PILOT |
| 11 真实制品 | MSVC x64 PE 与 Emscripten WASM 构建开关、链接图、WASM 导入审计、零 STL 符号审计全部留证 | `RUN-CORE14-PROBE-AFTER-{MSVC,WASM}`、`RUN-CORE14-MD-AFTER`、`RUN-CORE14-STRESS-AFTER`、`RUN-CORE14-HANDLES-AFTER` | 通过 | 覆盖 Windows x64 与 Emscripten `wasm32`；Android/iOS 制品见检查 09 |
| 12 可观测性 | 每次运行记录运行号、编译开关、文件 SHA-256、失败首因、双端摘要与仓外日志路径 | 本文档与 `%TEMP%\nova-core-14\` 原始日志 | 通过 | 无 |
| 13 自动化回归 | `check_docs.py`、`scripts/test_*.py`、`nova_foundation_tests`（WASM + MSVC）、`memory_domains`、`stress_wasm_oom`、`harden_handles` 全过 | `RUN-CORE14-DOCS-SCRIPTS`、`RUN-CORE14-FND-AFTER`、`RUN-CORE14-MD-AFTER`、`RUN-CORE14-STRESS-AFTER`、`RUN-CORE14-HANDLES-AFTER` | 通过 | 无 |
| 14 兼容 | `LeaseSpace::Lease` 与 64 B `LeaseHeader` 布局/ABI 零变更；`CrossFrameEpoch()` 纯只读增量；所有既有消费者无回归重跑通过 | `RUN-CORE14-FND-AFTER`、`RUN-CORE14-MD-AFTER`、`RUN-CORE14-STRESS-AFTER`、`RUN-CORE14-HANDLES-AFTER` | 通过 | 无 |
| 15 独立复核 | 待独立复核人 `@rev-r2-core` 核查 `lease.hpp` 补丁、复跑 `probe_core14.cpp` 与本证据报告 | 待填 | 未测 | 负责人：`@rev-r2-core`；复测条件：按本文命令复跑 `probe_core14.cpp`、`nova_foundation_tests`、`memory_domains`、`stress_wasm_oom` 与 `harden_handles` |

### 独立复核意见

*待 `@rev-r2-core` 填写复核日期、复现命令、分项意见与结论。*
