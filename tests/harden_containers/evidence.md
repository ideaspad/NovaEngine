# Foundation 容器与 SparseSet 加固与性质回归证据（`tests/harden_containers/`）

2026-12-15 · 对应 [Foundation 迁移与容器契约](../../docs/foundation.md)、[Foundation 实现证据](../../engine/foundation/evidence.md)、[C++ 编码规范](../../docs/engineering/CPP_STYLE.md) 与 [ADR-0012](../../docs/adr/0012-stl-boundary.md)。父仓库基线 `339b0396f23a4b65b6634369a35c7524168d9f9b`。仅在 `tests/harden_containers/` 新增文件，未改动 `engine/foundation/`、`engine/scene/` 及任何既有目录；全部构建产物、日志与汇总位于仓外 `C:/AA/.temp/NovaEngine/unit-harden-2/`。

## 1. 复现命令与工具链环境

在 `c:/AA/tools/GameEngine` 下执行：

```powershell
python -B tests/harden_containers/verify.py --output C:/AA/.temp/NovaEngine/unit-harden-2
```

| 工具 | 实测版本 |
| --- | --- |
| MinGW C++ | `g++.EXE (GCC) 15.1.0` (`F:\w64devkit\bin\g++.exe`) |
| Emscripten C++ | `emcc 3.1.41 (71634e036d20209a5d81c2b2171e145b44de1e12)` |
| CMake / Ninja | `cmake version 3.27.0-rc4` / `Ninja 1.13.1` |
| Node / Python | `Node v26.8.1` / `Python 3.11.0` |

## 2. Sanitizer 探测器自检（ASan / UBSan）

`verify.py` 先独立编译并执行 [sanitizer_probe.cpp](sanitizer_probe.cpp)（含已知缺陷样本与 `-DNOVA_CHECK_CLEAN` 干净对照）：

| 目标工具链 | 检测器 | 状态 | 缺陷退出码 | 对照退出码 | 实测诊断 / 链接器原文 |
| --- | --- | --- | ---: | ---: | --- |
| MinGW x64 (`g++ 15.1.0`) | UBSan (`-fsanitize=undefined`) | **UNAVAILABLE** | N/A | N/A | `F:\w64devkit\bin/ld.exe: cannot find -lubsan: No such file or directory` |
| MinGW x64 (`g++ 15.1.0`) | ASan (`-fsanitize=address`) | **UNAVAILABLE** | N/A | N/A | `F:\w64devkit\bin/ld.exe: cannot find -lasan: No such file or directory` |
| Emscripten wasm32 (`em++ 3.1.41` + Node) | UBSan (`-fsanitize=undefined`) | **LIVE** | `1` | `0` | `sanitizer_probe.cpp:16:39: runtime error: signed integer overflow: 2147483647 + 1 cannot be represented in type 'int'` |
| Emscripten wasm32 (`em++ 3.1.41` + Node) | ASan (`-fsanitize=address`) | **LIVE** | `1` | `0` | `==42==ERROR: AddressSanitizer: heap-buffer-overflow on address 0x138007b4 ...` |

## 3. 四目标实跑与跨端指纹一致性

本目录构建两个独立可执行目标：
- `harden_containers`（仅链接 `nova_foundation`，覆盖 `Array`、`SmallVector`、`Span`/`FixedArray`/`Snapshot`、`FlatHashMap`、`Queue`[RingBuffer]、`PagedPool`）；
- `harden_sparseset`（链接 `nova_foundation` + `engine/scene/world/entity.cpp`，覆盖基于 Foundation `Array` + `FixedArray` + `TrySwapRemove` 构建的 `ComponentPool<T>` SparseSet）。

| 构建配置 | 总检查数 | 失败数 | 分配 / 释放 | 活跃字节 / 非法释放 / 跨域释放 / 对齐违规 | `containers_hash` | `sparseset_hash` | 耗时 |
| --- | ---: | ---: | ---: | --- | --- | --- | ---: |
| `native` (MinGW x64 `-O2`) | 2,622 | **0** | `4,004 / 4,004` | `0 B / 0 / 0 / 0` | `e796440d4e5600b5` | `c576ed9ce3f4e207` | 0.56 s |
| `wasm` (Emscripten wasm32 `-O2`) | 2,622 | **0** | `4,004 / 4,004` | `0 B / 0 / 0 / 0` | `e796440d4e5600b5` | `c576ed9ce3f4e207` | 3.02 s |
| `wasm_undefined` (wasm32 UBSan) | 2,622 | **0** | `4,004 / 4,004` | `0 B / 0 / 0 / 0` | `e796440d4e5600b5` | `c576ed9ce3f4e207` | 3.47 s |
| `wasm_address` (wasm32 ASan) | 2,622 | **0** | `4,004 / 4,004` | `0 B / 0 / 0 / 0` | `e796440d4e5600b5` | `c576ed9ce3f4e207` | 2.80 s |

分项指纹（四目标逐位一致）：

| 套件 | 目标 | 检查数 | 失败数 | FNV-1a64 指纹 |
| --- | --- | ---: | ---: | --- |
| `SUITE_ARRAY` | `harden_containers` | 214 | 0 | `85f99311c1ba6cf0` |
| `SUITE_HASHMAP` | `harden_containers` | 998 | 0 | `6c1a11e5fbd1ec5d` |
| `SUITE_RINGBUFFER` | `harden_containers` | 90 | 0 | `42c6fe9215ed593c` |
| `SUITE_PAGEDPOOL` | `harden_containers` | 1,233 | 0 | `52eafd37633ed309` |
| `SUITE_SPARSESET` | `harden_sparseset` | 87 | 0 | `c576ed9ce3f4e207` |

## 4. 加固覆盖矩阵

### 4.1 `Array<T>`、`SmallVector<T, N>`、`Span`/`FixedArray`/`Snapshot`（`SUITE_ARRAY`）

- **Move-only 与所有权**：验证 `MoveOnlyTracked`（带生存期金丝雀防重复析构/悬空析构）、`Unique<MoveOnlyTracked>`、`nova::String`、非 `noexcept` 移动构造的 `MoveOnlyPotentiallyThrowing`（覆盖 `ArrayRelocator` 第 3 分支）、可拷贝但非 `noexcept` 移动的 `CopyFallbackOnRelocate`（覆盖拷贝回退分支）以及 `alignas(64) AlignedMoveOnly64` 过对齐元素。
- **缩容 / 溢出 / 回滚护栏**：验证 `Reserve(smaller)` 严格无操作、`Reserve(SIZE_MAX)` 与乘法溢出拒绝且零分配、`Reset()` 释放内存并重置代次后可再 `Reserve` 复用、显式 shrink-by-move 缩容（32 -> 4）、OOM 保留原指针/容量/代次/元素、跨分配器移动赋值与自移动赋值；穷举 `k = 1..5` 的 `ArrayRelocator` 失败逆序析构回滚；运行 2,000 步 `Array<Unique<MoveOnlyTracked>>` 随机差分模糊测试。
- **`SmallVector<T, N>` 边界**：覆盖 `InlineCapacity = 0`、`alignas(64)`、`inline -> heap` 与 `heap -> heap` 双阶段 OOM 及第 `k` 项回滚、`Reset()` 缩回内联存储且后续写入零分配、完整 2x2 移动赋值矩阵（`inline<->inline/heap` + 自移动 + 跨分配器）。
- **`Span`/`FixedArray`/`Snapshot`**：覆盖 `Span(nullptr, 100)` 归一化、`TrySubspan` `SIZE_MAX` 溢出拒绝、`FixedArray<MoveOnlyTracked, 0/3>`、`SnapshotPublisher` 对不可拷贝 `MoveOnlyTracked` 干净返回 `false` 且零泄漏，以及多读者 `OwnedHeapValue` 快照。

### 4.2 `FlatHashMap<K, V>`（`SUITE_HASHMAP`）

- **移动语义与负载边界**：`static_assert` 校验容器本身非拷贝/不抛移动；跨分配器移动赋值与自移动赋值；无效分配器与 `Reserve(SIZE_MAX)` / `(SIZE_MAX >> 2) + 1` 溢出拒载；在精确 75% 满载（6/8）且 `FailAll()` 注入下验证重复 `TryInsert`（`AlreadyExists`）与 `TryInsertOrAssign`（`Ok`）零分配、第 7 键触发 `OutOfMemory` 并完整保留旧表、删除 1 键后在 `FailAll()` 下零分配插入新键成功。
- **极端碰撞、回绕删除与无墓碑长稳**：100% 恒定哈希碰撞（`ConstHashKey` 64 键跨 `8 -> 16 -> 32 -> 64 -> 128` 扩容、头/中/尾/隔三删除与复插）；构造精确命中 `cap=8` 桶 `6, 7, 0, 1, 3` 的探测链验证后移删除跨越 `0 <-> 7` 物理回绕边界并在理想桶处正确终止；在 6/8 满载恒定哈希下执行 **5,000 轮**删旧插新循环，断言 `Capacity() == 8`、`RehashGeneration() == 1` 且零新增分配（无墓碑漂移）。
- **缩容 / `Release()` / 持堆值与随机差分**：携带 Foundation 堆缓冲的 `OwnedHeapValue` 扩至 300 键（`cap=512`）后删至 10 键，经 `ExportSorted` 压缩重建缩容至 `cap=16`，再经 `Release()` 归零复用；对 `Mod8Key` 高碰撞键空间运行 3,000 步随机差分模糊测试（混合插入、覆盖、删除、查找、预留、`Clear`、`Release`、定期 OOM 与全量 `ExportSorted` 对账）。

### 4.3 `Queue<T, LogicalCapacity>` RingBuffer（`SUITE_RINGBUFFER`）

- **批写原子性与畸形输入**：覆盖 `TryWrite(nullptr, 0)`（成功）、`TryWrite(nullptr, 1 / UINT32_MAX)`（拒绝）、非空状态下 `count = UINT32_MAX` 防 32 位整数回绕溢出、空读保持输出哨兵不变、`Span` 与指针双接口。
- **多容量回绕差分与持堆/过对齐载荷**：覆盖非二次幂及二次幂逻辑容量 `1, 2, 3, 5, 7, 8, 13, 16, 17`（各 2,500 步随机批写/批读/`Clear`，共 22,500 步对账参考环形模型）；`Queue<OwnedHeapValue, 5>` 验证 `TryRead` 即时析构、满载整批拒绝、`Clear()` 与 `~Queue()` 回绕析构零泄漏；验证 `alignas(64)` 队列槽对齐。

### 4.4 `PagedPool<T, MaxGeneration>`（`SUITE_PAGEDPOOL`）与 `ComponentPool<T>` SparseSet（`SUITE_SPARSESET`）

- **`PagedPool`**：以 move-only `Unique<MoveOnlyTracked>` 与 `AlignedMoveOnly64` 扩展 5 页（320 槽）验证页表翻倍时所有既有指针地址稳定；OOM 注入验证未消费移动源对象且旧票据全部完好；耗尽第 0 页全部 64 槽代次（`MaxGeneration=3`）触发永久隔离并自动开辟新页；拒绝全部畸形/过期/重复释放票据；运行 2,000 步随机差分测试。
- **`ComponentPool<T>` SparseSet**：以 `MoveOnlyTracked`、`Unique<MoveOnlyTracked>`、`nova::String`、`AlignedMoveOnly64` 验证 `Reserve` 第 1/2/3 内部数组分段 OOM 注入与重试零泄漏、`Construct` 失败不变性、尾项交换删除反向修补 `m_sparse`、`Unbind` 回调重入拒载（`InvalidState`）、嵌套 `Query` 借用（深度 2）延迟编辑队列合并（`Remove -> Add`、行数/编辑槽上限拦截、最外层释放时原子刷新）、过期/回收代次句柄与未注销组件防护，以及 2,000 步每步全量稠密-稀疏双射校验的随机差分模糊测试。

## 5. 零 STL 与依赖隔离核验

- 源码静态扫描（`verify.py`）确认 `tests/harden_containers/` 全部 `.cpp`/`.hpp` 符合 ADR-0012，零受禁 STL 容器/字符串/算法引用。
- `compile_commands.json` 核验四套配置中全部自有编译单元均携带 `-std=c++20 -Wall -Wextra -Werror -fno-rtti -fno-exceptions`（Release `-O2`，Sanitizer `-O1`）。
- 符号、链接图与导入表核验：`nm -C` 确认 `libnova_foundation.a` 及两个目标的 `.obj` 零 STL 容器/字符串符号；四套 `harden_containers.map` 零 `nova_scene`/`nova_kernel`/`nova_rhi`/窗口/GPU/UI/脚本/物理库依赖；四套 `harden_sparseset.map` 零 `nova_kernel`/`nova_rhi`/窗口/GPU/UI/脚本/物理库依赖；Native Release 两目标均仅导入 `kernel32.dll` 与 `msvcrt.dll`；WASM Release 两目标均仅导入基础 Emscripten 内存/栈/WASI fd 原语。

## 6. 边界与缺口说明

- **容器既有元素约束（只读核验记录）**：按 [Foundation 实现证据](../../engine/foundation/evidence.md) §5，`FlatHashMap<K, V>` 容器本身为 move-only，但其键/值当前要求默认构造与拷贝语义；`Queue<T, N>` 为不可移动/不可拷贝的固定存储环形队列且 `TryWrite` 当前采用拷贝构造（`TryRead` 使用移动赋值+立即析构）。本套件对 `Array`、`SmallVector`、`PagedPool`、`ComponentPool` 全量实测了严格 move-only 元素类型，对 `FlatHashMap` 与 `Queue` 以持 Foundation 堆内存的 `OwnedHeapValue` 实测了非平凡生命周期与零泄漏，不改动受保护源码。
- **Native MinGW Sanitizer 缺口**：本机 `w64devkit` (`g++ 15.1.0`) 缺少 `libasan`/`libubsan`，但全部代码与被测头文件已在 Emscripten 3.1.41 + Node 的实活 UBSan 与 ASan 下全量通过（0 错误、0 泄漏）。
