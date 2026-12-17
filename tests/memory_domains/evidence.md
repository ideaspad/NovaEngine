# M1 内存域、帧线性区、延迟释放围栏与分配失败强保证验收证据

## 2026-12-16 TASK-009-08 / C02-01 分域账本顺序

本节覆盖 Foundation 和 [专项验证](verify.py)，由 codex-c02 交给 C22-02。旧批次数据另列。当前目录无 Git 元数据，初始 17 个文件。改动前 SHA-256 前 12 位包括 memory_accounting.hpp `CAFFA8E753D7`、domain_bound_allocator.hpp `F96A8DD1A953`、slab_allocator.hpp `D2B3FB6DD608`、test_main.cpp `5037B44A6923`、verify.py `B1CDF803E063` 和本文件 `5AFBC01E1DC3`。

### C22-02 接入

[注入接口](../../engine/foundation/accounting/tracked_memory_session.hpp)在既有 [账本](../../engine/foundation/accounting/memory_accounting.hpp)旁保存失效样本和未成功撤销的块。实例和各叶域不新增逐块头。宿主只提供请求量时，登记请求和保留均传原字节数。不要将 [DomainBoundAllocator](../../engine/foundation/accounting/domain_bound_allocator.hpp) 的对齐保留量用在正式路径。

1. 在 [Runtime2D](../../engine/runtime_2d/runtime_app.cpp) 的装配阶段核验父上下文和五个建域结果，任一无效即停止。冻结域树后，按实例持有唯一的 `nova::TrackedMemorySession session(memLedger, parentAllocator)`。runtime2d_root 只汇总，runtime2d、render2d、ui2d、jobs2d 共用此对象。父上下文和账本必须活到全部子对象和未撤销块排空。每块沿用分配时的域、指针、大小、对齐及父上下文。调用方保证活块只归还一次，父不支持并发时由所属线程预留。
2. `TrackedDomainAllocator::Allocate` 直接返回 `session.Allocate(domain, bytes, alignment, monotonicNs)`。时间由调用方在锁外采集，传本次操作的单调纳秒。非空已登记。空指针不得发布候选，保留旧对象。父拒绝进失败明细。登记拒绝自动撤销，失败时保留块并锁停整个实例。每个在途分配预留一个潜在撤销位置，第 33 个同时在途请求在调父之前返回空并记录 OutOfCapacity。已交付块数不受此上限影响。
3. `TrackedDomainAllocator::Deallocate` 调一次 `session.Release(domain, ptr, bytes, alignment, monotonicNs)`。仅 `TrackedRelease::Rejected` 映射为 false，原所有者保留块，排除拒绝原因后可重试。`Released`、`ReleasedUnaccounted` 均映射为 true 并立即放弃指针。后者父已释放，禁止重试、补扣或报告排空。通过现有诊断通路在锁外报告失效。
4. 同一采样点一次调用 `session.CopySnapshot(out)`，使用调用者预留的 `TrackedMemorySnapshot`。全局看 `out.trust.GlobalTrusted()`，域看 `out.DomainTrusted(id)`。分别用 `firstFault` 与 `firstInvalid` 区分登记拒绝和首次失效，事件含错误类别、域、故障序号、操作时间、字节和对齐。各域首次失效时间和序号见 `invalidSince[id]`，共享祖先保留最早一次。失效域和祖先的最后可信值在 `lastTrustedDomains[id]`，全局在 `lastTrustedGlobal`。失效后原始值只能诊断，后续零值不可参与验收。保持 RuntimeMemoryReport 布局，由诊断另传可信度。仅工作线程静止时借用 MemoryLedger() 和原始明细，关闭前归还。
5. 实例本体由原父上下文创建。成功补记 `memLedger.OnAllocate(domRuntime, implBytes, implBytes)` 后才置登记标志。若拒绝则逆序撤回已成功的步骤，按原上下文释放，撤销失败需由本体外的所有者保留原址和首错。退出时先停工作线程和子分配，排空读者、围栏和子对象。检查 `session.DrainRetained()`，失败时保留实例重试，成功也不解除 stopped。检查本体 `OnFree` 后再析构和归还父块。若注销失败，保留所有权并报告失败。若析构后父拒绝，只能从外部保留的父上下文重试原始归还，不得再次析构或注销。

### 最小回放与成本

- [转发](test_tracked_session.cpp)先持有 9 B，兄弟域累计后根余量恰为 4 B。请求 5 B 使父成功、登记失败，撤销一次，旧值 71 和旧账保留。首次改为 4 B 成功。父拒绝归还时原块可读，放开后首次归还成功。另以 32 层重入叠加撤销拒绝，锁停后兄弟域申请不进父，解除父拒绝后排空仍停。
- [失效](test_tracked_session.cpp)以 64 B、32 B 两块注入 1 B 错扣。第一次父释放成功而叶余额仅 63 B，冻结当时全局 95 B、叶 63 B，兄弟仍可信。第二次失效及后续正常分配归还使原始值到零，首个失效时间仍为 333，首个叶和全局样本不变。兄弟域从 444 才失效。
- [账本](test_ledger_order.cpp)保留分配、扣账、待释放扣减的全局及祖先预检，逐字段核验失败前后所有域。32 层、16 条失败后丢弃第 17 条，恢复首次申请和归还成功。祖先余额不足时标记与完成均保留块状态。双 64 B 下活跃 64 B，排空保留峰值 128 B。
- [容量](test_capacity_boundaries.cpp)和 [Arena](test_arena_lease.cpp)检查 wasm32 乘加和对齐、193 B 边界、五档小块、回绕隔离。页表和页都成功后才换表，失败保留输出票据与旧地址。4 扩至 8 时短暂多保留旧表 16 B 请求量。域账更新 O(深度)，快照最多复制 32 域和固定可信度记录。当前锁覆盖统计、块状态、失效和采样，父回调在锁外。

### 同版专项证据

- Windows 宿主，Python 3.11.0，Emscripten 3.1.41-git，Node 26.8.1，PATH 排除 w64devkit/bin。工具链根为 `C:/AA/.temp/NovaEngine/TASK-008-03/toolchain`，仅从 SDK 读入编译器、配置和对应的预编译库。独立缓存为 `C:/AA/.temp/NovaEngine/codex-c02/em_cache`。先查 `python -B tests/memory_domains/verify.py --help`，再运行 `python -B tests/memory_domains/verify.py --output C:/AA/.temp/NovaEngine/codex-c02/memory_domains`。
- wasm32 Release 与 ASan/UBSan/LSan 均通过 22 例、2,835 项检查，摘要 `96d6cec06624f256`，零失败、零泄漏。故意泄漏 128 B 的探针被捕获。自有 C++ 扫描 21 个文件并复核禁用类型负例，七个相关头独立包含编译通过。Release 链接图按脚本检查。此项无新增私有供应商桥接。
- [成本探针](test_memory_cost.cpp)在 Release 下先分别触发 malloc、calloc、realloc 验证链接拦截可用，再对两层域树运行 10,000 对记账和归还、10,000 次快照复制及 32 次失败记录。合计零次被拦截调用。前两段单次运行分别为 0.408 ms、1.854 ms。wasm32 账本 4,296 B，实例附加状态 3,504 B，快照 5,312 B。该样本仅说明这次 Node 运行，未测浏览器、设备驻留、诊断开关和正式路径锁等待。
- [pthread 专项](test_memory_threads.cpp)使用固定 64 MiB 共享堆。两个工作线程分配、标记和完成 8,192 块，主线程本次完成 19,834 次快照复制，重叠时待释放 128 B，排空后保留峰值 128 B。两次并发释放后扣账失败均只释放一次，首个失效事件保持不变，未受影响的兄弟域仍可信。主脚本退出 0，用例行 SHA-256 为 `c54211bb8e90c225ddb0ba4994ea1a157f2c33c3ca64e1afe4992c837189dec1`。
- 加页失败且父也拒绝归还候选表时，保留容量供首次重试，不增页数、不改票据。扩容后旧表归还失败时保留在新表的末尾空位，下次加页先重试，拒绝则不再申请。原表释放成功后才复用该位置。容器析构仍要求父能接受有效归还，永久拒绝不能靠析构重试解决。
- 下列早期 Windows 运行记录仅作历史对照。Runtime2D 正式装配、CHECK-03、生命周期与整局产品验收另交接，本次未执行。

## 2026-12-15 延迟回收保留量峰值修复（DOM-04）

[分配器](../../engine/foundation/accounting/domain_bound_allocator.hpp)的 `PeakReservedBytes()` 记录该分配器生命周期内同一时点的活跃载荷与待回收载荷之和的最大值。账本的 `peakActiveBytes` 仍只计活跃载荷。[DOM-04](test_domains.cpp) 将 64 B 转为待回收后再申请 64 B，保留峰值应达 128 B，活跃峰值仍为 64 B。两块均待回收时再申请 17 B、按 16 B 对齐，保留峰值应达 160 B。乱序释放并清空后当前保留量归零，再申请 96 B 不应覆盖历史峰值。失败申请同样不改变峰值。

Windows x64、MinGW GCC 15.1.0 轻量回归运行 DOM-01 至 DOM-04。修复前 233 条检查中有 6 条失败，均为新增 DOM-04 用例。修复后 233 条全部通过，退出码 0。两次记录在 `C:/AA/.temp/NovaEngine/fix1215/foundation/reserved-peak/` 的 `before.log` 和 `after.log`。本次未运行 WASM、消毒器或全套回归。下方 12 场景双端结果属于修复前批次，完整验证驱动现要求 13 场景。

从 GameEngine 根目录使用 PowerShell 复测，要求 MinGW x64 的 g++ 已在 PATH。

```powershell
$out = Join-Path $env:TEMP ("nova-dom-" + [guid]::NewGuid())
New-Item -ItemType Directory -Path $out | Out-Null
$runner = @'
#include "test_harness.hpp"
int main() {
    nova::memtest::TestContext context;
    nova::memtest::RunDomainAccountingSuite(context);
    printf("checks=%llu failures=%llu\n",static_cast<unsigned long long>(context.checks),static_cast<unsigned long long>(context.failures));
    return context.failures || context.cases != 4;
}
'@
$runner | g++ -std=c++20 -O1 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -Iengine/foundation -Itests/memory_domains tests/memory_domains/test_domains.cpp -x c++ - -o "$out/dom.exe"
if ($LASTEXITCODE -eq 0) { & "$out/dom.exe" }
```

## 2026-12-15 分配器接入复测（STAT-01 至 STAT-03）

原批次的域分配器只存在于测试框架。现已迁入 [Foundation](../../engine/foundation/accounting/domain_bound_allocator.hpp) 并通过 `foundation.hpp` 导出。原有消费者继续使用 `AllocatorContext`，装配方可创建 `MemoryAccounting`、登记叶域、构造 `DomainBoundAllocator` 并传入其 `Context()`。旧的 `HeapAllocator` 和 ABI 保持原样，未自动替换所有宿主的分配器。

单一所有者线程串行操作账本与其分配器。上下文及在途分配须在分配器销毁前释放，账本最后销毁。保留量按实际申请的对齐后载荷容量计，块头、前置对齐间隙和系统堆开销不在其中。延迟释放由调用方在读者退出且围栏完成后显式确认。专项保留原有逐点 OOM 注入，注入逻辑仅在测试子类内。新增校验包括无效域、非法对齐、大小溢出、失败后真实数组分配及释放。

仓外复测目录为 `C:/AA/.temp/NovaEngine/fix1215/foundation/`。首次 Native 通过，WASM 因混用了两套 Emscripten 配置缺少 `bits/alltypes.h`，保留 `wasm_asan_build.log`。使用同一套工具链重新构建的命令如下。复跑时使用新的空输出目录，验证器会重建指定目录。

```powershell
$tc = 'C:/AA/.temp/NovaEngine/TASK-008-03/toolchain'
$env:PATH = "$tc/w64devkit/bin;$tc/emsdk/install/emscripten;$env:PATH"
$env:EM_CONFIG = "$tc/emsdk/.emscripten"
$env:EMCC_CORES = '2'
python -B tests/memory_domains/verify.py --output C:/AA/.temp/NovaEngine/fix1215/foundation/isolated
```

复测退出码 0。MinGW GCC 15.1.0 x64 与 Emscripten 3.1.41、Node v26.8.1 wasm32 各通过 12 个场景、1,674 条检查，逐场景输出一致，摘要 `d11813a6ae1dc5f2`。Native 导入表只有 kernel32 和 msvcrt，零泄漏结论限于测试计数器。WASM 开启 ASan、UBSan、LSan，无错误报告，128 B 故意泄漏负控按预期失败。两端均通过新增公共头独立语法编译。尚未核对业务宿主整局的 CPU、GPU、音频和系统内存预算。

## 原批次记录（测试专用分配器）

Date: 2026-12-15
Scope: `tests/memory_domains/` — 专项覆盖 M1 内存域、帧线性区与任务临时区隔离、读者引用与设备围栏延迟释放、以及逐点 OOM 注入下 `Array` / `SmallVector` / `SparseSet` (`ComponentPool` + `GrowableSparseSet`) / `FlatHashMap` 的强失败恢复与零泄漏验证。

本任务严格限定写入范围为新建目录 `tests/memory_domains/`，未修改 `engine/foundation/`、`engine/scene/`、`engine/rendering/`、`engine/diagnostics/`；全部临时构建与日志均位于仓外 `C:/AA/.temp/NovaEngine/memory_domains/`。

## 1. 交付文件清单

| 文件 | 用途 |
| --- | --- |
| `tests/memory_domains/test_harness.hpp` | 零 STL 测试框架、`DomainBoundAllocator`（将真实堆分配实时挂接至 `nova::MemoryAccounting` 叶域，支持跨域释放拒载、延迟释放挂账与逐点 OOM 注入）、`TrackedElement`（`nova::ArrayRelocator` 第 k 项失败与逆序析构记录）、事务型可扩容 `GrowableSparseSet<T>` |
| `tests/memory_domains/test_domains.cpp` | 覆盖 ①：跨域/跨实例释放拒载（`HeapAllocator`、`DomainBoundAllocator`、`SlabAllocator`）、父→子→叶 10 域树实时账目与 500 步 PRNG 独立预言机比对、同一时点峰值与独立叶峰值之和区分、预分配 16 槽零递归分配失败诊断 |
| `tests/memory_domains/test_arena_lease.cpp` | 覆盖 ②：帧线性区经典 256 B 反例（已用 193 B → `align=64` 申请 1 B 失败游标保持 193 → `align=1` 申请 63 B 精确填满 256 B）、`2^31 * 4 B` 跨端（wasm32 溢出拒载 vs x64 8 GiB 合法）校验、`LeaseSpace` 10 帧代际失效与跨帧任务租约隔离、任务独立 `LinearArena` 跨帧结果转交接收方域 |
| `tests/memory_domains/test_deferred_fence.cpp` | 覆盖 ③：快照读者引用计数延迟释放（`SnapshotPublisher`/`Snapshot`/`SharedCount` 禁零复活与双释放检测）、GPU 三帧延迟释放队列（`nova::rhi::DeferredDeletionQueue` + `MemoryAccounting` + `MemoryTagRegistry` 错代次拒载、未完成围栏禁扣减、硬压准入防双计）、读者引用 + 设备围栏 + 所有者线程双门控两种释放顺序组合 |
| `tests/memory_domains/test_oom_containers.cpp` | 覆盖 ④：逐点 OOM 注入与第 k 项搬移失败回滚——`Array<TrackedElement>`（5 阶扩容 OOM + `k=1..8` 逆序回滚）、`SmallVector<TrackedElement,4>`（内联转堆 OOM + `k=1..4` 回滚）、`ComponentPool<TrackedElement>`（3 内部数组逐点 OOM + 借用延迟提交 + 换删修复稀疏表）、`GrowableSparseSet<TrackedElement>`（3 缓冲事务扩容逐点 OOM + `k=1..4` 回滚 + 稀疏↔稠密双射校验）、`FlatHashMap<ChainKey, TrackedElement>`（超长强碰撞链头/中/尾与回绕后移删除、6 阶 rehash 阈值逐点 OOM 注入、OOM 期间槽内覆盖/链中删插零分配、恢复后再扩容成功与 `ExportSorted` 规范一致） |
| `tests/memory_domains/test_main.cpp` | 测试主入口，链接 `nova::FoundationVersionTag()`，汇总检查数与确定性摘要，在 Emscripten ASan 构建下显式调用 `__lsan_do_leak_check()` |
| `tests/memory_domains/verify.py` | 零 STL 静态审计（含负例自检）、Native x64 编译/链接图/PE 导入检查与实跑、Emscripten wasm32 ASan/UBSan/LSan 编译与实跑、LSan 刻意 128 B 泄漏负例自检、双端输出与摘要逐项一致性核对 |
| `tests/memory_domains/evidence.md` | 本验收证据报告 |

## 2. 环境与复现命令

- 操作系统：Windows x64
- Native 编译器：`g++.EXE (GCC) 15.1.0`（`-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -nodefaultlibs`）
- WASM 编译器：`emcc / em++ 3.1.41`（`-std=c++20 -O1 -g -Wall -Wextra -Werror -fno-exceptions -fno-rtti -fsanitize=address,undefined -fno-omit-frame-pointer -sENVIRONMENT=node -sWASM_ASYNC_COMPILATION=0 -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=67108864 -sSTACK_OVERFLOW_CHECK=2`）
- Node.js：`v26.8.1`
- Python：`3.11.0`

直接链接的真实引擎实现单元（零修改）：
- `engine/foundation/nova_foundation.cpp`
- `engine/scene/world/entity.cpp`
- `engine/rendering/rhi/resources/deferred_deletion.cpp`
- `engine/diagnostics/memory_pressure.cpp`

复现命令（从 `c:/AA/tools/GameEngine` 执行）：

```powershell
python -B tests/memory_domains/verify.py --output C:/AA/.temp/NovaEngine/memory_domains
```

## 3. 实测结果与双端一致性

### 3.1 总体结果

| 验证项 | Native x64 (`g++ 15.1.0`) | Emscripten wasm32 (`em++ 3.1.41` ASan/UBSan/LSan) |
| --- | --- | --- |
| 零 STL 静态审计 + 负例自检 | PASS（6 文件 0 违规，合成 `<vector>`/`std::string`/`std::unordered_map` 均被拒） | 同左 |
| 编译告警（`-Wall -Wextra -Werror`） | 0 警告 / 0 错误（exit 0） | 0 警告 / 0 错误（exit 0） |
| 链接边界与导入审计 | 链接图无 GUI/GPU/音频/脚本库；PE 导入仅 `['kernel32.dll', 'msvcrt.dll']` | ASan + UBSan + LSan 运行时无报错 |
| 用例数 / 检查数 / 失败数 | `12 cases / 1665 checks / 0 failures` | `12 cases / 1665 checks / 0 failures` |
| 内存泄漏与活跃对象残留 | `leaks=0`（分配器全清零 + `TrackedElement::live==0`） | `leaks=0`（分配器全清零 + `TrackedElement::live==0` + `__lsan_do_leak_check()` 0 泄漏） |
| 指针位宽与 `2^31 * 4B` 检查 | `ptr_bits=64`（`CheckByteSize(2^31, 4) == true`, 8 GiB） | `ptr_bits=32`（`CheckByteSize(2^31, 4) == false`, 溢出拒载且输出不变） |
| 确定性摘要（`digest`） | `8d15dc13e2db20b5` | `8d15dc13e2db20b5`（双端一致） |
| 12 组用例行规范 SHA-256 | `8a2c0c326661135d629bfac0069e380b847d5d1d1e6d5e26654e48d7efe986a6` | `8a2c0c326661135d629bfac0069e380b847d5d1d1e6d5e26654e48d7efe986a6`（逐字节一致） |
| LSan 负例自检（刻意泄漏 128 B） | N/A（MinGW w64devkit 未自带 libasan/libubsan） | PASS（`LeakSanitizer: detected memory leaks`，非零退出） |

### 3.2 逐用例执行明细（双端一致）

```text
PASS LINK-00 foundation static library link (1 checks)
PASS DOM-01 cross-domain and cross-allocator free rejection (40 checks)
PASS DOM-02 parent-child-leaf real-time accounting and same-instant peak (113 checks)
PASS DOM-03 preallocated failure diagnostics zero recursive allocation (52 checks)
PASS ARENA-01 classic 256B/193B align=64 fail then align=1 63B fill + overflow (40 checks)
PASS ARENA-02 frame lease epoch expiry and job scratch cross-frame isolation (269 checks)
PASS FENCE-01 snapshot reader-ref deferred release and SharedCount guards (30 checks)
PASS FENCE-02 GPU device fence 3-frame deferred deletion and epoch rejection (48 checks)
PASS FENCE-03 combined reader-ref + device-fence + owner-thread dual gate (34 checks)
PASS OOM-01 Array and SmallVector point-by-point OOM + k-th relocation rollback (451 checks)
PASS OOM-02 ComponentPool and GrowableSparseSet point-by-point OOM + bijection recovery (161 checks)
PASS OOM-03 FlatHashMap point-by-point rehash OOM + collision-chain backward-shift deletion (426 checks)
```

## 4. 仓库级门禁与说明

- `python -B -m unittest discover -s scripts -p "test_*.py"`：PASS（43 tests OK）。
- `python -B scripts/check_docs.py`：测得本目录（`tests/memory_domains/`）无任何文档断链；运行瞬间报出的 2 处断链均来自其他并发协作者尚未落盘的 `docs/rfc/0005-entity-handle-unification.md`（指向 `../../tests/entity_handle_compat/evidence.md`），与本专项写入范围无关。
- 已知环境差异说明：本机 MinGW `g++ 15.1.0`（w64devkit）未附带 `-lasan`/`-lubsan` 静态运行库，因此 Native x64 通过 `DomainBoundAllocator` / `HeapAllocator` 逐块账目 + `TrackedElement::live` 计数 + `-Wall -Wextra -Werror` 验证零泄漏；全套 ASan + UBSan + LSan 动态内存越界/未定义行为/泄漏检测在 Emscripten wasm32 端完整实跑并通过了刻意泄漏 128 B 的 LSan 负例自检。
