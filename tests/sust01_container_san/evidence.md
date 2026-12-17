# SPEC-009 SUST-01 容器迁移强失败保护、分配器归属与原生 x64 ASan/UBSan 实测记录

> **红线与阻塞诚实声明（严禁外推）**：
> - **原生 Windows x64 UBSan（硬件陷阱模式 `-fsanitize=undefined -fsanitize-undefined-trap-on-error`）**：**LIVE 并全量实测通过**（PE `0x8664 (AMD64)`，3/3 活性 UB 缺陷探针精准触发 `0xC000001D` 陷阱，全套 788 项断言 0 陷阱 / 0 失败 / 0 泄漏）。同时如实记录 MinGW-w64 GCC 15.1.0 缺失 `-lubsan` 诊断运行库（**原生 x64 UBSan 诊断运行库模式：BLOCKED**），诊断文本级 UBSan 由 Emscripten WASM32 `-fsanitize=undefined` 同步对照。
> - **原生 Windows x64 ASan**：**BLOCKED（本机环境缺失运行库）**——VS2022 MSVC `14.44.35207` `lib\x64\*asan*` 为 **0 个文件**（`vcvars64.bat` 实编报错 `LINK : fatal error LNK1104: 无法打开文件“clang_rt.asan_dynamic_runtime_thunk-x86_64.lib”`）；MinGW-w64 GCC 15.1.0 报错 `ld.exe: cannot find -lasan`；本机 VS2022 LLVM 无 `clang++.exe`/`clang-cl.exe`、`emsdk` `clang++` 无 Windows x64 `clang_rt.asan*` 库。**绝不拿 x86 MSVC ASan 或 Emscripten WASM32 ASan 冒充原生 x64 ASan**；原生 x64 ASan 红线保持 `BLOCKED` 直至补齐 x64 ASan 运行环境复测。

## 1. 身份与适用范围

| 项目 | 记录 |
| --- | --- |
| 日期 / 运行号 | `2026-12-16` / `run-20261216` |
| 执行者 | `spec009-sust01` |
| 需求 / 用例 / 子项 | `FR-009-05` / `TEST-009-05` / `SUST-01`（领域 01 Foundation，见 [specs/009-industrial/work.md](../../specs/009-industrial/work.md)、[docs/foundation.md §5](../../docs/foundation.md)） |
| 写入范围 | `engine/foundation/`（7 处向后兼容零 STL 根因修复）与新建 `tests/sust01_container_san/`（`sust01_support.hpp`、`sust01_san_probe.cpp`、`sust01_container_tests.cpp`、`verify.py`、`evidence.md`） |
| 隔离输出目录 | `C:/AA/.temp/NovaEngine/spec009_sust01/run-20261216`（工具链根 `NOVA_TOOLCHAIN_ROOT=C:/AA/.temp/NovaEngine/TASK-008-03/toolchain`，独立 `EM_CACHE=C:/AA/.temp/NovaEngine/spec009_sust01/em_cache`） |

## 2. 复现并根治的 `engine/foundation/` 真实缺陷（向后兼容、零 STL）

针对 [docs/foundation.md §5](../../docs/foundation.md) 指出的 ARR-03/04 缺口与容器迁移审计，共定位并修复 4 类根因缺陷（全部保持 ADR-0012 零 STL、30/30 公共头独立编译通过、既有接口 100% 向后兼容）：

| 编号 | 文件 | 复现的根因缺陷 | 修复方案 |
| --- | --- | --- | --- |
| D1 | [array.hpp](../../engine/foundation/sequence/array.hpp)、[small_vector.hpp](../../engine/foundation/sequence/small_vector.hpp) | `Array::Reserve` 与 `SmallVector::Reserve` 始终调用 `ArrayRelocator<T>::MoveConstruct`，失败时仅调用 `Destroy(candidate)`；当首项已破坏性移走源对象所有权、第 k 项失败时，前 `k-1` 项源对象被破坏且其持有资源随候选析构永久丢失。 | 新增 `detail::RelocateConstructElement` / `detail::RollbackRelocatedElement` 特征分派：（1）支持 `ArrayRelocator<T>::kPreferCopyOnRelocate = true`，可失败路径强制走 `CopyConstruct`，绝不破坏性移动源值；（2）支持自定义 `ArrayRelocator<T>::RollbackMove(source, candidate)` 逆序回滚；（3）对非可拷贝且可无异常移动赋值的仅移动类型，在第 k 项失败时自动逆序将 `candidate[i-1]` 移回 `source[i-1]` 再销毁空壳候选。 |
| D2 | [flat_hash_map.hpp](../../engine/foundation/hash/flat_hash_map.hpp) | （a）`RehashTo` 迁槽过程中直接破坏性移动并立即 `DestroySlot(entry)`，无第 k 项迁移失败回滚；（b）`InsertInternal` 在触发 `RehashTo` 后才读取 `key`/`value`，当参数为指向表内元素的别名引用（如 `map.TryInsert(newKey, *map.Find(oldKey))`）时触发 Heap-Use-After-Free。 | （a）`TryRelocateSlotInto` 经 `RelocateConstructElement` 构造候选槽且全部迁完前不销毁旧表，第 k 项失败时逆序还原源值并释放新槽，旧表/代次/值 100% 完好；（b）`IsInsideSlots` 检测自别名，别名场景先物化本地副本再扩容，非别名场景仍先扩容避免 OOM 消费调用方右值；补齐 `TryInsertOrAssign(K&&, V&&)` 与 `GetAllocator()`。 |
| D3 | [string.hpp](../../engine/foundation/text/string.hpp) | （a）`TryAppend(str.View())` 触发 `EnsureCapacity` 扩容释放旧缓冲后继续 `memcpy(..., view.Data(), ...)`，造成 Heap-Use-After-Free；（b）`TryAssign(str.View().Substr(offset, len))` 在重叠内存区间调用 `memcpy`，触发重叠拷贝 UB / ASan `memcpy-param-overlap`。 | 新增 `TryAliasOffset` 在扩容前记录自别名偏移，扩容后改为从新 `m_data + offset` 经 `memmove` 写入，彻底消除自追加 UAF 与自赋值重叠 UB，且 OOM 时保持旧值/指针/容量/代次不变。 |
| D4 | [queue.hpp](../../engine/foundation/sequence/queue.hpp)、[paged_pool.hpp](../../engine/foundation/memory/paged_pool.hpp)、[string_name.hpp](../../engine/foundation/text/string_name.hpp) | `Queue::TryWrite` 批量写入直接 placement-new，第 k 项构造失败时未逆序销毁已构造项；`SmallVector`/`FlatHashMap`/`PagedPool`/`StringInternTable` 缺少 `GetAllocator()` 查询接口；`StringInternTable::TryIntern` 缺少 `UINT32_MAX - 1` 计数回绕保护。 | `Queue::TryWrite` 改经 `ArrayRelocator<T>::CopyConstruct` 构造并在第 k 项失败时逆序 `Destroy` 回滚，`m_head`/`m_count` 不变；补齐 `GetAllocator()` 及 `StringInternTable` 上限检查。 |

## 3. 原生 x64 消毒器工具链探测与活性缺陷自检

复现命令：

```powershell
$env:NOVA_TOOLCHAIN_ROOT = 'C:/AA/.temp/NovaEngine/TASK-008-03/toolchain'
$env:EM_CACHE = 'C:/AA/.temp/NovaEngine/spec009_sust01/em_cache'
python -B tests/sust01_container_san/verify.py --output C:/AA/.temp/NovaEngine/spec009_sust01/run-20261216
```

### 3.1 原生 x64 与 WASM32 消毒器探测结论

| 目标 / 工具链 | 消毒器 | 状态 | 实测工具版本 / PE 头 / 精确证据或阻塞原因 |
| --- | --- | --- | --- |
| MinGW-w64 GCC `15.1.0`（`w64devkit` x64） | **原生 x64 UBSan（Trap 模式）** | **LIVE** | PE `0x8664 (AMD64)`；`-fsanitize=undefined -fsanitize-undefined-trap-on-error`；`clean` 退出 `0`，3 项活性缺陷（`ub_overflow`、`ub_shift`、`ub_null`）全部触发 `0xC000001D`（`STATUS_ILLEGAL_INSTRUCTION`）硬件陷阱 |
| MinGW-w64 GCC `15.1.0`（`w64devkit` x64） | 原生 x64 UBSan（`libubsan` 诊断运行库） | **BLOCKED** | `ld.exe: cannot find -lubsan: No such file or directory`（`exit=1`） |
| MinGW-w64 GCC `15.1.0`（`w64devkit` x64） | **原生 x64 ASan** | **BLOCKED** | `ld.exe: cannot find -lasan: No such file or directory`（`exit=1`） |
| VS2022 MSVC `19.44.35229`（`vcvars64.bat` x64） | **原生 x64 ASan** | **BLOCKED** | `D:\BuildTools\VS2022\VC\Tools\MSVC\14.44.35207\lib\x64\*asan*` = **0 文件**；链接报错 `LINK : fatal error LNK1104: 无法打开文件“clang_rt.asan_dynamic_runtime_thunk-x86_64.lib”`（`exit=2`） |
| 宿主 LLVM / Clang x64 | 原生 x64 ASan / UBSan | **BLOCKED** | `D:\BuildTools\VS2022\VC\Tools\Llvm` 仅含 `clang-format.exe` / `clang-tidy.exe`（无 `clang++`/`clang-cl`）；`C:\Program Files\LLVM` 不存在；`F:\emsdk\upstream\lib` 无 Windows x64 `clang_rt.*san*` 库 |
| Emscripten `3.1.41` + Node `v26.8.1`（对照） | WASM32 ASan | **LIVE** | `-fsanitize=address -fno-sanitize-recover=all`；`clean` 退出 `0`；`asan_hbo`（`heap-buffer-overflow`）、`asan_uaf`（`heap-use-after-free`）、`asan_nova_uaf`（`heap-use-after-free`）3/3 捕获（`defect_exit=1`） |
| Emscripten `3.1.41` + Node `v26.8.1`（对照） | WASM32 UBSan | **LIVE** | `-fsanitize=undefined -fno-sanitize-recover=all`；`clean` 退出 `0`；`ub_overflow`（`signed integer overflow`）、`ub_shift`（`shift exponent 32`）、`ub_null`（`load of null pointer`）3/3 捕获（`defect_exit=1`） |

## 4. SUST-01 全套容器专项测试实测结果（5 目标逐位一致）

ADR-0012 零 STL 静态审计：`tests/sust01_container_san/` 全部 3 个 C++/HPP 文件 `violations=0`。

| 目标配置 | 产物 / PE 架构 | 断言数 | 失败 | 分配 / 释放 | 泄漏 | 耗时 | 确定性总哈希 `overall_hash` |
| --- | --- | ---: | ---: | --- | ---: | ---: | --- |
| `native_x64_release` | `sust01_native_x64_release.exe` (`0x8664 AMD64`, 215,811 B) | 788 | 0 | 228 / 228 | 0 | 0.19s | `d73d9bde6651efe8` |
| `native_x64_ubsan_trap` | `sust01_native_x64_ubsan_trap.exe` (`0x8664 AMD64`, 917,024 B) | 788 | 0 | 228 / 228 | 0 | 0.95s | `d73d9bde6651efe8` |
| `wasm32_release` | `sust01_wasm32_release.js` | 788 | 0 | 228 / 228 | 0 | 0.50s | `d73d9bde6651efe8` |
| `wasm32_asan` | `sust01_wasm32_asan.js` | 788 | 0 | 228 / 228 | 0 | 0.94s | `d73d9bde6651efe8` |
| `wasm32_ubsan` | `sust01_wasm32_ubsan.js` | 788 | 0 | 228 / 228 | 0 | 1.52s | `d73d9bde6651efe8` |

8 组专项套件明细（5 目标输出完全一致）：

| 套件 | 覆盖内容 | 断言数 | 失败 | 套件哈希 |
| --- | --- | ---: | ---: | --- |
| `SUITE_ARR_MOVEONLY_ROLLBACK` | `Array<MoveOnlyResourcePayload>` 首项移走所有权、第 `k=1..5` 项及 `AllocationGate` 注入失败逆序归还所有权 + 满载零分配拒载 + 恢复重试 | 143 | 0 | `39e2fbbd3cda0e0d` |
| `SUITE_ARR_COPY_GATE` | `Array<CopyPreferredResourcePayload>` 经 `AllocationGate` 第 `k=1..5` 项克隆失败回滚（`destructiveMoves==0`、原缓冲指针不变、逆序析构、恢复重试） | 126 | 0 | `d3ef4a115865e6ef` |
| `SUITE_SMALLVEC_ROLLBACK` | `SmallVector` `inline->heap` 与 `heap->heap` 双阶段 `k=1..N` 仅移动回滚、`AllocationGate` 拷贝回滚与自定义 `RollbackMove` 钩子 | 176 | 0 | `5af7e3435cc5fd55` |
| `SUITE_HASHMAP_ROLLBACK_ALIAS` | `FlatHashMap`（含 100% 碰撞键）`k=1..6` 扩容/插入迁移失败回滚 + 自别名插入触发 Rehash（零 UAF、OOM 保旧表） | 160 | 0 | `511a463bb108388b` |
| `SUITE_QUEUE_SNAPSHOT_ROLLBACK` | `Queue<CopyPreferredResourcePayload, 5>` 跨环回缝批写第 `k=1..4` 项失败回滚 + `SnapshotPublisher` 第 `k=1..4` 项发布失败保旧快照 | 57 | 0 | `c7b8404a94982dbe` |
| `SUITE_STRING_ALIAS_OOM` | `String::TryAppend(str.View())` 多轮扩容自追加（零 UAF）、`TryAssign` 重叠子串（零重叠 UB）、OOM 保旧值与 `StringInternTable` 代次失效 | 27 | 0 | `c35a3b1a51471f4e` |
| `SUITE_ALLOCATOR_OWNERSHIP` | `Array`/`SmallVector`/`FlatHashMap`/`String`/`Unique`/`Shared`/`PagedPool`/`StringInternTable` 跨分配器移动归属与 `CrossDealloc` 负例拒绝 | 32 | 0 | `7b67dd98e02f3084` |
| `SUITE_ITERATOR_BORROW_POOL` | `StorageGeneration`/`RehashGeneration` 借用失效重取、`PagedPool` 隔离、`LeaseSpace` 帧代次失效、`ComponentPool` 满载拒载与交换删除反向索引核对 | 67 | 0 | `1e3c4d1c8a2cc54f` |

## 5. 全仓回归与文档/脚本门禁

| 检查项 | 隔离输出 / 命令 | 实测结果 |
| --- | --- | --- |
| Foundation 原生 x64 构建、单测与链接/独立头门禁 | `NOVA_FOUNDATION_BUILD_ROOT=C:\AA\.temp\NovaEngine\spec009_sust01\foundation_reg`：`cmake --preset native-mingw` + `nova_foundation_tests` + `nova_verify_foundation_links` | **PASS**（30/30 公共头独立编译 0 越界，`machine=0x8664`，仅导入 `KERNEL32.dll,msvcrt.dll`，**37 cases / 3,607 checks / 0 failures**） |
| Foundation WASM32 构建、单测与链接/独立头门禁 | 同上 `wasm-emscripten` + `nova_foundation_tests` + `nova_verify_foundation_links` | **PASS**（30/30 公共头独立编译 0 越界，仅 3 项 `env`/`wasi_snapshot_preview1` 导入，**37 cases / 3,607 checks / 0 failures**） |
| `tests/harden_containers/verify.py` 4 档回归 | `python -B tests/harden_containers/verify.py --output C:/AA/.temp/NovaEngine/spec009_sust01/harden_containers_reg` | **PASS**（`native`/`wasm`/`wasm_undefined`/`wasm_address` 4 目标一致：**2,652 checks / 0 failures / 0 leaks**，`allocs=4032/4032`，`containers_hash=147b1179554d827b`，`sparseset_hash=d539739a83c5c269`） |
| 文档门禁 | `python -B scripts/check_docs.py` | **exit 0**（`OK 147 documents, 7 PRDs, 19 ADRs, 7 specs, 42 requirements, 42 scenarios, 42 tasks, 12 experiments, 435 execution units`） |
| 脚本单测 | `python -B -m unittest discover -s scripts -p "test_*.py"` | **exit 0**（**54/54 OK**） |

## 6. 结论、未解除阻塞与复测条件

- **已验证通过项**：容器迁移第 k 项失败强回滚保护（含仅移动破坏性迁移回滚、可拷贝零破坏性迁移与 `AllocationGate` 注入）、自别名 UAF/重叠 UB 根治、跨分配器归属追踪、迭代/借用失效及 `ComponentPool` 反向索引、原生 x64 Release、**原生 x64 UBSan（Trap 模式 + 3/3 活性缺陷陷阱）**、Emscripten WASM32 Release/ASan/UBSan 对照与既有 Foundation 全量回归均 0 失败、0 泄漏、5 目标确定性哈希逐位一致。
- **未解除的外部环境阻塞**：
  - **原生 Windows x64 ASan** 因本机缺少 VS2022 `x64 AddressSanitizer` 组件（`lib\x64\*asan*` 为 0）及 MinGW `-lasan` 维持 **BLOCKED**；
  - **原生 Windows x64 UBSan 诊断运行库（`-lubsan`）** 在本机 `w64devkit` 维持 **BLOCKED**（硬件陷阱模式已 LIVE 实跑）。
- **复测关闭条件**：在本机安装 VS2022 `x64 AddressSanitizer` 组件（或安装含 `clang_rt.asan_dynamic-x86_64` 与 `clang_rt.ubsan_standalone-x86_64` 的 Windows LLVM/Clang x64 工具链，或在 Linux x86_64 GCC/Clang 执行器上）重跑 `python -B tests/sust01_container_san/verify.py`，待原生 x64 ASan 活性探针与全套测试实跑通过后方可关闭原生 x64 ASan 阻塞。
- **原始制品留存**：`C:/AA/.temp/NovaEngine/spec009_sust01/run-20261216/summary.json` 及 `logs/` 全部编译/探针/运行日志。
