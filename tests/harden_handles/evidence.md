# Foundation 代际句柄与对象池加固验证证据（`tests/harden_handles/`）

2026-12-15 · 对应 [Foundation 迁移设计](../../docs/foundation.md)、[内存所有权契约](../../docs/memory.md)、[C++ 编码规范](../../docs/engineering/CPP_STYLE.md) 与 [ADR-0012](../../docs/adr/0012-stl-boundary.md)。父仓库基线 `339b0396f23a4b65b6634369a35c7524168d9f9b`。仅在 `tests/harden_handles/` 新增 5 个文件，未改动 `engine/foundation/` 及任何既有目录；全部构建产物、日志与汇总位于仓外 `C:/AA/.temp/NovaEngine/unit-harden-4/`。

## 1. 复现命令与工具链环境

在 `c:/AA/tools/GameEngine` 下执行：

```powershell
python -B tests/harden_handles/verify.py --output C:/AA/.temp/NovaEngine/unit-harden-4
```

| 工具 | 实测版本 |
| --- | --- |
| MinGW C++ | `g++.EXE (GCC) 15.1.0` |
| Emscripten C++ | `emcc 3.1.41 (71634e036d20209a5d81c2b2171e145b44de1e12)` |
| CMake / Ninja | `cmake version 3.27.0-rc4` / `Ninja 1.13.2.git.kitware.jobserver-pipe-1` |
| Node / Python | `Node v26.8.1` / `Python 3.11.0` |

## 2. Sanitizer 探测器自检（ASan / UBSan）

`verify.py` 先独立编译并运行 [sanitizer_probe.cpp](sanitizer_probe.cpp)（含已知缺陷样本与 `-DNOVA_CHECK_CLEAN` 干净对照）：

| 目标工具链 | 检测器 | 状态 | 缺陷样本退出码 | 对照样本退出码 | 实测诊断 / 链接器原文 |
| --- | --- | --- | ---: | ---: | --- |
| MinGW x64 (`g++ 15.1.0`) | UBSan (`-fsanitize=undefined`) | **UNAVAILABLE** | N/A | N/A | `ld.exe: cannot find -lubsan: No such file or directory` |
| MinGW x64 (`g++ 15.1.0`) | ASan (`-fsanitize=address`) | **UNAVAILABLE** | N/A | N/A | `ld.exe: cannot find -lasan: No such file or directory` |
| Emscripten wasm32 (`em++ 3.1.41` + Node) | UBSan (`-fsanitize=undefined`) | **LIVE** | `1` | `0` | `sanitizer_probe.cpp:16:39: runtime error: signed integer overflow: 2147483647 + 1 cannot be represented in type 'int'` |
| Emscripten wasm32 (`em++ 3.1.41` + Node) | ASan (`-fsanitize=address`) | **LIVE** | `1` | `0` | `==42==ERROR: AddressSanitizer: heap-buffer-overflow on address 0x138007b4 ...` |

## 3. 四目标实跑与跨端指纹一致性

确定性种子 `0x20261215484E444C`、`cycles=100000`，对 `nova_foundation` 与 `harden_handles_runner` 施加相同编译/消毒选项并跨 4 套目标全量实跑：

| 构建配置 | 总检查数 | 失败数 | 分配 / 释放 | 活跃字节 / 非法释放 / 跨域释放 | `cycles_hash` | `wrap_hash` | `aba_hash` | `lease_slab_hash` | `ownership_hash` | `overall_hash` | 耗时 |
| --- | ---: | ---: | ---: | --- | --- | --- | --- | --- | --- | --- | ---: |
| `native` (MinGW x64 `-O2`) | 2,750,620 | **0** | `1,123 / 1,123` | `0 B / 0 / 0` | `e063740f5862e106` | `75ffc89dad50e602` | `4b28538baf5fb776` | `1d773fc6fb2d5dcf` | `80da2a6ac24ba7f8` | `77aca5332ac58cd9` | 0.03 s |
| `wasm` (wasm32 `-O2`) | 2,750,620 | **0** | `1,123 / 1,123` | `0 B / 0 / 0` | `e063740f5862e106` | `75ffc89dad50e602` | `4b28538baf5fb776` | `1d773fc6fb2d5dcf` | `80da2a6ac24ba7f8` | `77aca5332ac58cd9` | 0.20 s |
| `wasm_undefined` (UBSan) | 2,750,620 | **0** | `1,123 / 1,123` | `0 B / 0 / 0` | `e063740f5862e106` | `75ffc89dad50e602` | `4b28538baf5fb776` | `1d773fc6fb2d5dcf` | `80da2a6ac24ba7f8` | `77aca5332ac58cd9` | 0.16 s |
| `wasm_address` (ASan) | 2,750,620 | **0** | `1,123 / 1,123` | `0 B / 0 / 0` | `e063740f5862e106` | `75ffc89dad50e602` | `4b28538baf5fb776` | `1d773fc6fb2d5dcf` | `80da2a6ac24ba7f8` | `77aca5332ac58cd9` | 0.38 s |

结论：Windows x64、WASM Release、WASM UBSan、WASM ASan 四目标全部分项哈希与 `overall_hash=77aca5332ac58cd9` **逐位一致**，0 失败、0 泄漏、0 未定义行为、0 内存越界。

## 4. 专项加固覆盖矩阵

1. **`SUITE_CYCLES_100K`（`1,733,504` 检查，hash `e063740f5862e106`）**：
   - 100,000 轮确定性 Oracle 模型校验（`PagedPool<TrackedPayload>`，默认 `MaxGeneration=0xFFFFu`）：`43,651` 次 Acquire、`43,651` 次 Release、`12,844` 次 Resolve+变更、`143,500` 次过期票据拒识（其中 `96,581` 次命中已被新对象占用的同槽 ABA 句柄），全程断言 `LiveCount == Oracle == TrackedPayload::live`、`LiveCount + QuarantinedSlotCount <= TotalSlotCount`、无重复 `(index, generation)` 签发。
   - 伴随 20,000 轮 `PagedPool<TrackedPayload, 16>` 高频隔离压测：触发页表扩容（峰值 `11` 页，跨过 `4 -> 8 -> 16` 页指针数组倍增），累计永久隔离 `612` 槽位，验证隔离计数单调不减、隔离槽位全代次永久拒识，以及含存活对象析构时的零泄漏与零双重析构。
2. **`SUITE_GEN_WRAP`（`395,476` 检查，hash `75ffc89dad50e602`）**：
   - `MaxGeneration=1` 单次槽位耗尽整页 64 槽并自动隔离全部 64 槽、开辟第 2 页（`index=64, gen=1`）。
   - `MaxGeneration=2 / 3 / 255` 及默认 16 位上限 `0xFFFFu (65,535)` 全量步进回绕边界（共 `65,791` 步、`68` 槽位隔离校验、`65,952` 次过期探针拒识）：第 65,536 次申请精确触发槽位永久隔离而非回绕至 0/1，哨兵槽位完好无损。
   - `MaxGeneration=0xFFFFFFFFu` 验证 32 位边界不发生无符号溢出并拒识伪造最大代次票据。
3. **`SUITE_ABA_STALE`（`399,439` 检查，hash `4b28538baf5fb776`）**：
   - 同地址 512 代连续 ABA 链（逐代断言新旧指针地址相等并回扫全部历史旧票据与未来票据 `g+1`），验证新对象零污染。
   - 空池/满页/多页 22 类畸形与越界票据矩阵（`kInvalidIndex`、`gen=0`、`TotalSlotCount`、`0xFFFFFFFE`、`0xFFFFFFFF`）、跨池票据隔离（校验 `a0.index == b0.index && a0.generation == b0.generation && a0 != b0`、`poolId` 区分及跨池 `Resolve`/`Release` 严格拒收）、`alignas(64)` 超对齐非平凡对象（`300` 次对齐与复用校验）。
   - 故障注入（5 处 OOM 点：首张 `Page**` 表、首张 `Page`、`4->8` 页表扩容、`Page 4` 存储、`8->16` 页表扩容）及无效 `AllocatorContext` 拒识与恢复后零泄漏。
4. **`SUITE_LEASE_SLAB`（`201,367` 检查，hash `1d773fc6fb2d5dcf`）**：
   - `LeaseSpace` 10,000 帧代次推进、`10,045` 次过期/篡改/跨域/同地址 ABA（帧区与跨帧区重置复址）租约拒识、对齐与溢出检查、构造期 OOM 回滚；并验证 `arenaEnd` 末尾零长租约回归修复（`zero_end_verified=1`）：帧区与跨帧区末尾零长租约均成功 `Resolve`/`Release`、计数归零且 `ResetCrossFrameIfIdle()` 成功回收，同时伪造末尾非零 `sizeBytes=1` 仍严格拒载。
   - `SlabAllocator` 25,000 轮五档大小类随机分配/释放、`13,420` 次非法释放拒识（空指针、错档位、未对齐内部指针、重复释放、ABA 复址旧释放、栈指针、跨实例指针）及 OOM 恢复。
5. **`SUITE_OWNERSHIP`（`20,834` 检查，hash `80da2a6ac24ba7f8`）**：
   - `SharedCount` 10,000 轮引用计数流转，2,000 次归零后防复活（`TryRetain` 拒识）与 2,000 次重复释放拦截；`Unique<T>`/`Shared<T>` 移动/自定义删除器/OOM；`SnapshotPublisher<T>` 32 代单调发布、旧读者隔离与 OOM 回滚。

## 5. 零 STL 与依赖隔离核验

- 源码静态扫描（`verify.py` 及 `scripts/check_docs.py`）确认 `tests/harden_handles/` 全部 C++ 文件严格零 STL 违规。
- `compile_commands.json` 核验自有目标均携带 `-std=c++20 -Wall -Wextra -Werror -fno-rtti -fno-exceptions`（Release `-O2`，Sanitizer `-O1`）。
- `nm -C` 确认 `libnova_foundation.a` 与 `harden_handles_runner.cpp.obj` 零 STL 容器/字符串符号；四套 `.map` 链接图零上层模块（Kernel/PAL/Scene/RHI/UI/Script/Save/Physics/Audio/GPU）依赖；Native Release 仅导入 `kernel32.dll` 与 `msvcrt.dll`；WASM Release 仅导入最小 Emscripten/WASI 原语。
- 仓内门禁：`python scripts/check_docs.py` 退出 0（`OK 143 documents, ...`），`python -B -m unittest discover -s scripts -p "test_*.py"` 通过（`43/43 OK`）。

## 6. 边界发现与缺口说明

- **`PagedPool` 跨池句柄隔离同步（2026-12-15）**：`engine/foundation/memory/paged_pool.hpp` 引入非零单调 `poolId`（默认 16 位代次下维持 `sizeof(Ticket) == 8`）并在 `Resolve`/`Release` 中 O(1) 校验池身份后，已同步将 `3C` 旧断言 `a0 == b0` 更新为 `a0.index == b0.index && a0.generation == b0.generation && a0 != b0`，并补充 `poolA.PoolId() != poolB.PoolId()` 及跨池 `Resolve`/`Release` 双向拒收断言（总检查数 `2,750,617 -> 2,750,620`，四目标实跑 `overall_hash=77aca5332ac58cd9` 逐位一致、0 失败 0 泄漏）。
- **`LeaseSpace` 零字节末尾边界修复回归确认**：此前本套件发现的 `engine/foundation/memory/lease.hpp` 末尾零长租约（`payload == arenaEnd`）无法 `Resolve`/`Release` 导致跨帧租约计数滞留问题已由 `fix-foundation-bugs` 修复；`SUITE_LEASE_SLAB` 已同步升级为正向护栏断言（`zero_end_verified=1`），实测帧区与跨帧区末尾零长租约均可正常 `Resolve`/`Release`、计数清零并允许 `ResetCrossFrameIfIdle()`，而伪造非零长度在末尾越界仍被拦截。
- **Native MinGW ASan/UBSan 缺口**：本机 `w64devkit` (`g++ 15.1.0`) 缺少 `libasan`/`libubsan`；同一源码与 `nova_foundation` 已在 Emscripten 3.1.41 + Node 的实活 ASan 与 UBSan 上全量实跑通过（0 错误、0 泄漏）。
