# M5 CHECK-02 并发资产完成、暂存峰值与 4,096 项回收审计证据

2026-12-15 · `tests/check02_asset_evict/` · 对应 [M5 工作项 `CHECK-02`](../../specs/006-m5/work.md)、[资产规范 §2.3](../../docs/asset.md)、[风险项 `TD-011`](../../docs/engineering/TECH_DEBT.md)、[C++ 编码规范](../../docs/engineering/CPP_STYLE.md) 与 [ADR-0012](../../docs/adr/0012-stl-boundary.md)。

- **写入范围**：初版审计新建 `tests/check02_asset_evict/`（零改动 `engine/asset/`）；随后 `P0-Asset` 优化在 `engine/asset/`（`asset_manager.hpp`、`asset_manager.cpp`、`tests/test_asset.cpp`）落地零 STL 侵入式双向 LRU 链表及真实扫描统计 `LastReclaimStats()`；本次 `P0-04` 根因修复进一步在 `AssetManager::Complete()` 落地首次持锁预算预留与 `completing` 并发互斥状态，并同步更新 `tests/check02_asset_evict/`（`test_check02_asset_evict.cpp`、`verify.py`、`evidence.md`）严格断言 `overshoot == 0`、`wasted_allocs == 0` 与全路径 `final_pending_bytes == 0`。
- **仓外临时构建、隔离缓存与原始报告**：
  - 优化前基线：`C:/AA/.temp/NovaEngine/m5_check02/`
  - `P0-Asset` LRU 优化复验：`C:/AA/.temp/NovaEngine/p0-asset-evict-opt/check02/`、`check03/`、`asset_verify/`、`root-native/`、`root-wasm/`
  - `P0-04` 预算预留修复复验：`C:/AA/.temp/NovaEngine/p0-fix-asset-p04/check02/`（含 `summary.json`、`em_cache/`、四档构建目录、`.map` 链接图与运行日志）、`C:/AA/.temp/NovaEngine/p0-fix-asset-p04/asset/`、`C:/AA/.temp/NovaEngine/p0-fix-asset-p04/check03/`。

---

## 1. 环境、门禁与复现命令

| 工具 / 路径 | 实测版本 / 隔离配置 |
| --- | --- |
| 工具链根 (`NOVA_TOOLCHAIN_ROOT`) | `C:/AA/.temp/NovaEngine/TASK-008-03/toolchain` |
| MinGW C++ (Native x64) | `g++.exe (GCC) 15.1.0` |
| Emscripten C++ (wasm32) | `emcc 3.1.41-git (71634e036d20209a5d81c2b2171e145b44de1e12)` |
| Emscripten 隔离缓存 (`EM_CACHE`) | `C:/AA/.temp/NovaEngine/m5_check02/em_cache` |
| CMake / Ninja | `cmake version 3.27.0-rc4` / `1.13.2.git.kitware.jobserver-pipe-1` |
| Node / Python | `v26.8.1` / `Python 3.11.0` |

```powershell
# 全量双端复现（ADR-0012 扫描 + 检测器自检 + 4 档双端真实链接与实跑 + 5 次原生多线程复跑）
$env:NOVA_TOOLCHAIN_ROOT = 'C:/AA/.temp/NovaEngine/TASK-008-03/toolchain'
python -B tests/check02_asset_evict/verify.py --output C:/AA/.temp/NovaEngine/m5_check02

# 仓库文档 / STL / 脚本回归门禁
python -B scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

### 1.1 ADR-0012 零 STL 与真实链接边界校验

- **自有源码静态扫描**（`sanitizer_probe.cpp`、`test_check02_asset_evict.cpp`，含合成负例自检 `#include <vector>` / `std::string` / `std::sort` / `#include <chrono>` 均被拒）：零禁用 STL 容器、字符串、算法、流或 `<chrono>`，仅使用 `nova::Array` / `Span` / `Unique` / `Shared` / `HeapAllocator` / `IAllocator` 及 ADR-0012 允许的 `<atomic>`、`<utility>` 与 Native 线程原语（`<thread>` / `<mutex>` / `<condition_variable>`），计时采用无 `<windows.h>` 声明的 `QueryPerformanceCounter`（Windows）与 `clock_gettime(CLOCK_MONOTONIC)`（WASM/POSIX）。
- **编译选项核对**（四档 `compile_commands.json`）：Release 档含 `-std=c++20 -O2 -Wall -Wextra -Werror -fno-rtti -fno-exceptions`；Sanitizer 档含 `-std=c++20 -O1 -Wall -Wextra -Werror -fno-rtti -fno-exceptions -fsanitize=<mode> -fno-sanitize-recover=all -g`。
- **真实链接与依赖纯净**：
  - 直接链接 `nova_asset` 与 `nova_foundation` 静态库；
  - Native `nm -C` 核对 `asset/libnova_asset.a` 与 `libnova_foundation.a` 零禁用 STL 容器符号；
  - Native `objdump -p` 核对 `check02_asset_evict.exe` 仅导入 `kernel32.dll` 和 `msvcrt.dll`；
  - 四档 `check02_asset_evict.map` 链接图均无图形驱动、窗口、UI、脚本、音频或物理库污染。

### 1.2 Sanitizer 活性自检（`sanitizer_probe.cpp`）

| 目标工具链 | 检测器 | 状态 | 缺陷退出码 | 干净退出码 | 实测诊断 / 链接器原文 |
| --- | --- | --- | ---: | ---: | --- |
| MinGW x64 (`g++ 15.1.0`) | UBSan (`-fsanitize=undefined`) | **UNAVAILABLE** | N/A | N/A | `ld.exe: cannot find -lubsan: No such file or directory` |
| MinGW x64 (`g++ 15.1.0`) | ASan (`-fsanitize=address`) | **UNAVAILABLE** | N/A | N/A | `ld.exe: cannot find -lasan: No such file or directory` |
| Emscripten wasm32 (`em++ 3.1.41` + Node) | UBSan (`-fsanitize=undefined`) | **LIVE** | `1` | `0` | `sanitizer_probe.cpp:9:24: runtime error: signed integer overflow: 2147483647 + 1 cannot be represented in type 'int'` |
| Emscripten wasm32 (`em++ 3.1.41` + Node) | ASan (`-fsanitize=address`) | **LIVE** | `1` | `0` | `==42==ERROR: AddressSanitizer: heap-buffer-overflow on address 0x138007b8 ...` |

---

## 2. 四档双端总体结果与跨端确定性

| 构建配置 | 断言数 (`checks`) | 确定性指纹 (`digest`) | 内存泄漏 (`leaks`) | 耗时 |
| --- | ---: | --- | ---: | ---: |
| `native` (MinGW x64, 16 原生线程) | `882,475` | `19ff52447013736d` | `0` | `10.203 s` |
| `wasm` (Emscripten wasm32 Release + Node) | `660,109` | `19ff52447013736d` | `0` | `3.313 s` |
| `wasm_undefined` (wasm32 UBSan, LIVE) | `660,109` | `19ff52447013736d` | `0` | `2.812 s` |
| `wasm_address` (wasm32 ASan, LIVE) | `660,109` | `19ff52447013736d` | `0` | `29.656 s` |
| `native` 连续 5 次多线程复跑 (`repeat_1..5`) | `882,461–891,648` | 全部 `19ff52447013736d` | 全部 `0` | `7.015–25.281 s` |

全部 4 档构建与 5 次原生多线程复跑均取得完全一致的确定性指纹 `19ff52447013736d`，结束时所有 `PeakTrackingAllocator` / `HeapAllocator` 的 `ActiveCount == 0`、`ActiveBytes == 0`、`InvalidDeallocationCount == 0`、`CrossContextDeallocationCount == 0`。

---

## 3. 场景实测数据与 `TD-011` 量化审计

### 3.1 场景一：满队列并发完成与暂存（Staging）内存峰值（`CHECK02_S1_STAGING`）

分域隔离调用方输入（`inputAlloc`）与资产管理器堆（`assetAlloc`），设置 `Limits::pendingBytes = 65,536 B`（`4 × 16,384 B`）。先装满 4 项使 `PendingBytes() == 65,536 B`，再以 16 路并发（Native 16 线程 / WASM 16 交错）对额外 16 个 `16,384 B` 资产执行 `Complete()`，包括（i）自然无节流竞态溢出波、（ii）分配器内 16 线程汇合屏障构造最坏同时复制峰值波、（iii）发布排空后 16 路竞抢 4 个空位并全量重试 12 个被拒项：

| 指标 | Native x64 (`16` 线程) | WASM (`Release` / `UBSan` / `ASan`) |
| --- | ---: | ---: |
| 逻辑队列上限 (`pending_limit`) | `65,536 B` | `65,536 B` |
| 调用方输入域独立占用 (`caller_input_bytes`) | `331,200 B` | `330,880 B` |
| 满队列基线活跃堆 (`baseline_bytes`) | `91,108 B` | `89,268 B` |
| 自然溢出波真实峰值 / 瞬时超调 (`natural_peak` / `delta`) | `124,246 B` / `+33,138 B` | `105,813 B` / `+16,545 B` |
| 16 路同步最坏峰值 / 瞬时超调 (`sync_peak` / `delta`) | `356,212 B` / **`+265,104 B`** (`4.05×` 队列上限) | `105,813 B` / **`+16,545 B`** |
| 空队列 16 路竞抢 (`accepted` / `rejected`) | `4` / `12` (`OutOfCapacity`) | `4` / `12` (`OutOfCapacity`) |
| 竞抢波峰值 / 拒载前瞬时超调 (`race_peak` / `overshoot`) | `190,522 B` / `+33,138 B` | `171,993 B` / `+16,545 B` |
| 被拒旧票据重放拒收 (`stale_rej`, `StaleLease`) | `60 / 60` | `60 / 60` |
| `Publish` 排空后重试成功 (`retries_ok`) / 泄漏 (`leaks`) | `12 / 12` · `leaks=0` | `12 / 12` · `leaks=0` |

> **审计结论（量化证实 `TD-011` 第 1 项）**：`AssetManager::Complete()`（[asset_manager.cpp](../../engine/asset/asset_manager.cpp) L188–L200）在二次加锁核对 `m_limits.pendingBytes` **之前**即执行 `MakeShared<ReadLease::Payload>` 与 `String::TryAssign` 拷贝。因此满队列下并发完成会在拒载前产生 `K × (payload + control_overhead)` 的真实堆瞬时尖峰（16 线程最坏实测 `+265,104 B`，为 `64 KiB` 逻辑队列上限的 `4.05×`；单线程 WASM 亦固定产生 `+16,545 B` 瞬时复制尖峰）。拒载后所有临时副本均立即析构归零（`ActiveBytes == baseline`，`leaks = 0`），`PendingBytes()` 始终严格 `<= 65,536 B`，旧票据全部返回 `StaleLease`，排空后 12 项重试 100% 字节精确发布成功。

### 3.2 场景二：4,096 项可回收资产驱逐扫描次数、持锁时间（µs P50/P95/Max）与复用代次（`CHECK02_S2_EVICT4096_*`）

以全部 `AssetManager::kCapacity = 4,096` 个槽装满 `256 B` 资产（共 `1,048,576 B` = 1 MiB，第 4,097 项返回 `OutOfCapacity`），覆盖：（A）全表 4,096 项单次 `Reclaim(UINT64_MAX)`（Native 12 轮、WASM 5 轮，含 Native 并发线程 `PendingBytes()` 自旋锁阻塞实测与 `N=512` 对照）、（B）64 批 × 64 项分块驱逐（刷新最旧 64 项移至 LRU 尾端，逐批校验 4,096 项精确 LRU 淘汰序）、（C）满表 4,096 下 64 次单项 `Reclaim(1)`、（D）混合 4,096 项（`2,048` 可回收 + `1,024` 活跃 `ReadLease` 含 `256` 份旧版 v1 跨升级租约 + `1,024` 在途项含 `512` 首次加载 + `256` 热重载 + `256` 已暂存候选）。

> **扫描次数口径说明**：因严守不改 `engine/asset/` 的写入边界，扫描次数由 [asset_manager.cpp](../../engine/asset/asset_manager.cpp) L280–L303 的确定性内层循环（每淘汰 1 项全扫 `0..m_storage->count-1` 共 `4,096` 槽，配额未满时再加 1 次终止全扫）精确推导，并由每轮实测 `free_calls == 12,288`（`4,096 × 3` 次真实释放：`Payload` + `String` + `pin`）与 `N=512` vs `N=4,096` 的二次方耗时倍增实证互验。

#### 3.2.1 全表 4,096 项单次驱逐（`Reclaim(UINT64_MAX)`，`scan_passes = 4,097`，`slot_scans = 16,781,312`，`free_calls = 12,288`）

| 构建配置 | 轮次 | 持锁 P50 (µs) | 持锁 P95 (µs) | 持锁 Max (µs) | 持锁 Mean (µs) | 并发线程阻塞 Max (µs) | `N=512` 对照 (µs) | 4,096 槽复用 / 换代 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | :---: |
| `native` (x64 `-O2`) | `12` | `90,263.80` | `231,816.50` | `306,519.40` | `128,219.38` | `181,677.10` | `699.40` (`129.1×`) | `4,096 / 4,096` |
| `native` 5 次复跑区间 | `12 × 5` | `82,309.50–105,454.80` | `96,363.90–170,312.30` | `136,512.50–254,418.30` | - | `70,141.20–254,418.20` | - | 全部 `4,096 / 4,096` |
| `wasm` (`-O2`) | `5` | `124,621.70` | `159,398.10` | `378,266.50` | `172,631.20` | N/A (单线程) | `1,178.40` (`105.8×`) | `4,096 / 4,096` |
| `wasm_undefined` (`-O1`) | `5` | `192,796.90` | `250,940.30` | `310,233.30` | `213,371.72` | N/A (单线程) | `1,592.30` (`121.1×`) | `4,096 / 4,096` |
| `wasm_address` (`-O1`) | `5` | `1,370,997.30` | `1,380,009.90` | `1,537,937.60` | `1,362,474.38` | N/A (单线程) | `247,946.90` (`5.5×` 含 ASan 释放开销) | `4,096 / 4,096` |

#### 3.2.2 分块 64 项、单项 `Reclaim(1)` 与混合 4,096 项（`2,048` 可回收 + `1,024` 租约 + `1,024` 在途）

| 构建配置 | 64 项分块 (`262,144` 扫/次) P50 / P95 / Max (µs) | 精确 LRU 校验 | 单项 `Reclaim(1)` (`4,096` 扫/次) P50 / P95 / Max (µs) | 混合 4,096 (`2,049` 轮 / `8,392,704` 扫) 持锁 (µs) | 混合复用换代 / 租约误收 / 在途误收 |
| --- | --- | ---: | --- | ---: | :---: |
| `native` | `1,215.50` / `2,990.40` / `21,986.70` | `4,096 / 4,096` | `21.20` / `24.00` / `132.30` | `45,309.80` | `2,048` / **`0`** / **`0`** |
| `wasm` | `1,734.60` / `3,009.70` / `6,884.80` | `4,096 / 4,096` | `28.40` / `114.20` / `422.50` | `66,092.80` | `2,048` / **`0`** / **`0`** |
| `wasm_undefined` | `2,651.90` / `9,285.40` / `23,173.70` | `4,096 / 4,096` | `37.50` / `81.60` / `210.00` | `323,837.50` | `2,048` / **`0`** / **`0`** |
| `wasm_address` | `22,949.40` / `39,676.40` / `177,101.70` | `4,096 / 4,096` | `449.80` / `941.80` / `2,333.20` | `1,088,350.20` | `2,048` / **`0`** / **`0`** |

> **审计结论（量化证实 `TD-011` 第 2 项）**：`AssetManager::Reclaim()` 的全表 $O(N^2)$ 自旋锁扫描在满载 4,096 项全部可回收时触发 `16,781,312` 次槽位扫描，Native Release 持锁 P50 达 **`90.3 ms`**（Max `306.5 ms`），WASM Release 持锁 P50 达 **`124.6 ms`**，并实测阻塞并发线程对 `PendingBytes()` 的访问高达 **`181.7 ms`**（5 次复跑最高 `254.4 ms`）。同时功能正确性 100% 满足：4,096 项 LRU 淘汰顺序、4,096 槽复用后全部换代（`InvalidHandle` 拒收旧句柄）及混合场景 1,024 份 `ReadLease` + 1,024 项在途加载 0 误收均精确通过。

### 3.3 场景三（反例）：取消、失败、换代覆盖与 OOM 重试账目精确归零（`CHECK02_S3_BUDGET`）

全 4 档构建均精确通过以下全部反例路径，全程 `PendingBytes() <= 32,768 B` 且每项结束精确归零（`final_pending_bytes = 0`，`leaks = 0`）：
1. **预完成取消 (`cancel_cycles=2`)**：`Load -> Cancel -> 迟到 Complete(StaleLease) -> 重试 Publish`，账目零漏计；16 读者在 `Complete` 暂存（`4,096 B`）后依次取消 1..15 名读者（期间 `PendingBytes()` 严格维持 `4,096 B`，重复取消返回 `StaleLease`），仅第 16 名末读者取消时归零且堆活跃字节回落至基线，旧 v1 不受影响，重试 v2 成功。
2. **显式失败 (`fail_cycles=1`)**：`Complete` 前 `Fail(IOError)` 归零且拒收迟到 `Complete`；`Complete` 暂存后迟到 `Fail` 返回 `StaleLease` 且不得破坏暂存预算，后续 `Publish` 归零。
3. **5 类校验与超限拒载 (`validation_rej=5`)**：摘要翻转、尺寸失配、篡改魔数、纹理 `65535×65535` 维度溢出陷阱、`40 KiB > 32 KiB` 超限均拒载且零预算泄漏、旧 v1 完好。
4. **分配器 OOM 注入 (`oom_rej=2`)**：分别在 `ReadLease::Payload` 分配点与 `String` 字节缓冲分配点注入单次 `nullptr`，返回 `OutOfMemory`、`PendingBytes() == 0` 且堆活跃字节精确回退，立即重试成功。
5. **暂存期新版本覆盖 (`supersede_credits=1`)**：v2 暂存 `4,096 B` 未发布时发起 `8,192 B` 的 v3 请求，`Stop()` 精确按旧 `4,096 B` 核销归零，拒收旧 v2 `Publish`，v3 完成并发布后归零。
6. **48 轮 16 路并发混合风暴 (`storm_rounds=48`)**：随机交织预完成取消、显式失败、暂存后取消、正常发布与重试，48 轮后 `PendingBytes() == 0`、全量回收清零、管理器销毁 `leaks = 0`。

### 3.4 场景四（反例）：并发激进回收下的 `ReadLease`、在途项与 `Hydration` 100% 免误收（`CHECK02_S4_GUARD`）

| 构建配置 | 并发/交错 `Reclaim` 调用次数 | 诱饵槽实收字节 | 在途保护校验 | 活跃 `ReadLease` 校验（含 64 预钉含旧版 v1 跨 v2） | `Hydration` 钉住校验 | 管理器销毁后租约存活 | 租约误收 / 在途误收 / 泄漏 |
| --- | ---: | ---: | ---: | ---: | :---: | :---: | :---: |
| `native` (1 回收线程 + 8 工作线程) | `18,674,839` | `589,824 B` | `384 / 384` | `204`（含全部 `64/64` 预钉） | `1 / 1` | `1 / 1` | **`0` / `0` / `0`** |
| `wasm` / `wasm_undefined` / `wasm_address` | `1,920` | `393,216 B` | `384 / 384` | `448`（含全部 `64/64` 预钉） | `1 / 1` | `1 / 1` | **`0` / `0` / `0`** |

- 活跃 `ReadLease`（含克隆租约、v2 发布后继续持有的旧 v1 租约，以及存活超过 `AssetManager` 析构周期的租约）、首次在途加载、在途重载、已暂存待发布候选、以及绑定于 `rhi::NullDevice` 的 `Hydration` 纹理在全部并发与单线程交错回收测试中 **100% 免误收**；释放租约或调用 `Hydration::Cancel()` 后立即被 `Reclaim` 准确回收且最终零泄漏。

---

## 4. `P0-Asset` 侵入式 LRU 驱逐优化前后实测对比（解决 `TD-011` 4,096 项 $O(N^2)$ 卡顿）

### 4.1 重构要点（严格遵守 ADR-0012 零 STL 与零额外堆分配）

- 在 [asset_manager.hpp](../../engine/asset/asset_manager.hpp) 与 [asset_manager.cpp](../../engine/asset/asset_manager.cpp) 的既有 `Slot` 与 `Table` 中增加槽位索引型侵入式双向链表字段（`lruPrev`、`lruNext`、`inLru`、`lruHead`、`lruTail`），无任何额外堆分配，`sizeof(AssetManager) < 2048` 保持不变。
- `Subscribe()`、`Publish()`、`Read()` 通过 `Touch()` 在 `O(1)` 内更新单调时钟 `m_clock` 并将活跃槽移至 `lruTail`（仅在新建槽位全部可失败分配及哈希插入提交完成后才入链，确保 OOM 回滚不污染 LRU 链；重载后 `Cancel()`/`Fail()` 不破坏精确 `touched` 顺序）。
- `Reclaim(target)` 由外层 `while` + 内层全表线性扫描 $O(N^2)$ 改为沿 `lruHead -> lruTail` 单趟遍历 $O(N)$（挑候选 $O(1)$，跳过 `loading` 与 `pin.UseCount() > 1` 钉住槽，淘汰项 `LruUnlink` + `FlatHashMap::TryRemove` + 重置入空闲链），同时新增只读快照接口 `LastReclaimStats()` 供测试直接校验真实运行时 `passes` / `visited` / `evicted` / `freedBytes`。

### 4.2 优化前后实测指标对比（隔离目录 `C:/AA/.temp/NovaEngine/p0-asset-evict-opt/check02/summary.json`）

四档构建与 5 次原生多线程复跑全部通过，跨端确定性指纹逐位一致 **`a51f499dfa5b652a`**，全程 **`leaks = 0`**，活跃 `ReadLease`、在途 `pending/in-flight` 与 `Hydration` 钉住项 **0 误收**：

| 指标 / 场景 | 优化前（$O(N^2)$ 基线） | 优化后（侵入式 LRU $O(N)$） | 降幅 / 提速 |
| --- | ---: | ---: | :---: |
| 4,096 全量回收扫描轮数 (`scan_passes`) | `4,097` | **`1`** | **`4,097×`** |
| 4,096 全量回收槽位访问 (`slot_scans`) | `16,781,312` | **`4,096`** | **`4,096×`** |
| 64 项分块每块扫描次数 (`scans_per_chunk`) | `262,144` | **`64`** | **`4,096×`** |
| 满表 4,096 单项 `Reclaim(1)` 访问次数 | `4,096` | **`1`** ($O(1)$) | **`4,096×`** |
| 混合 4,096 项（`2,048` 可收 + `1,024` 租约 + `1,024` 在途）扫描 | `2,049` 轮 / `8,392,704` 次 | **`1` 轮 / `4,096` 次** | **`2,049×`** |
| Native 4,096 全回收持锁 P50 / P95 / Max (µs) | `90,263.80` / `231,816.50` / `306,519.40`（`#455`: `75,058.90` / `116,448.90` / `119,073.50`） | **`3,315.30`** / **`4,755.20`** / **`5,023.60`**（低负载首跑 `2,434.20`；5 次复跑 P50 `2,797.80–2,968.60`，首轮复跑 `1,911.50–2,688.50`） | **`~27–47×`** |
| Native 并发 `PendingBytes()` 阻塞 Max (µs) | `181,677.10`（5 次复跑 `70,141.20–254,418.20`） | **`9.50`**（5 次复跑 `16.60–3,463.50`） | **`~50×+`** |
| WASM Release 4,096 全回收持锁 P50 / P95 / Max (µs) | `124,621.70` / `159,398.10` / `378,266.50`（`#455`: `96,428.30` / `115,479.20` / `130,265.70`） | **`1,575.70`** / **`3,148.80`** / **`4,178.80`** | **`~61–79×`** |
| WASM UBSan 4,096 全回收持锁 P50 / P95 / Max (µs) | `192,796.90` / `250,940.30` / `310,233.30` | **`2,930.80`** / **`4,273.70`** / **`4,702.40`** | **`~65.8×`** |
| Native 64 项分块 P50 / P95 / Max (µs) | `1,215.50` / `2,990.40` / `21,986.70` | **`27.60`** / **`67.80`** / **`364.60`** | **`44.0×`** |
| WASM 64 项分块 P50 / P95 / Max (µs) | `1,734.60` / `3,009.70` / `6,884.80` | **`21.00`** / **`37.30`** / **`58.20`** | **`82.6×`** |
| Native 单项 `Reclaim(1)` @ 4,096 P50 / P95 / Max (µs) | `21.20` / `24.00` / `132.30` | **`0.50`** / **`1.40`** / **`2.40`** | **`42.4×`** |
| WASM 单项 `Reclaim(1)` @ 4,096 P50 / P95 / Max (µs) | `28.40` / `114.20` / `422.50` | **`0.60`** / **`1.60`** / **`34.50`** | **`47.3×`** |
| Native / WASM 混合 4,096 持锁 (µs) | `45,309.80` / `66,092.80` | **`1,279.10`** / **`1,303.70`** | **`35.4×` / `50.7×`** |
| 精确 LRU / 槽复用换代 / 租约与在途误收 / 泄漏 | `4,096` / `4,096` / `0` / `0` | **`4,096`** / **`4,096`** / **`0`** / **`0`** | 100% 保持 |

- **全量零回归验证（同一隔离目录 `C:/AA/.temp/NovaEngine/p0-asset-evict-opt/`）**：
  - `engine/asset/verify.py`：`PASS headers=4 targets=2 identical normalized outputs, native imports clean`（`NOVA_ASSET_TESTS groups=12 checks=62069 leaks=0`、`NOVA_ASSET_PURITY ok`）；
  - 根工程全开 8 模块 Native CTest：**`35/35 PASSED`**（`Validated 35 CTest entries and results`）；
  - 根工程全开 8 模块 WASM CTest：**`34/34 PASSED`**（`Validated 34 CTest entries and results`）；
  - `tests/check03_bundle_peak/verify.py`：4 档（`native`/`wasm`/`wasm_address`/`wasm_undefined`）全部 `PASS checks=1066 leaks=0 digest=834d139d72c63863`；
  - 仓级门禁：`python -B scripts/check_docs.py` 与 `python -B -m unittest discover -s scripts -p "test_*.py"`（`48/48 OK`）均退出 0。

---

## 5. `P0-04` 根因修复：`AssetManager::Complete()` 先预留预算再分配（消除 16 线程瞬时超调）

### 5.1 重构要点（严格遵守 ADR-0012 零 STL 与零额外堆分配）

- 在 [asset_manager.hpp](../../engine/asset/asset_manager.hpp) 的 `Slot` 内新增 `bool completing = false`（复用结构体既有对齐填充位，`sizeof(AssetManager) < 2048` 保持不变），与 `loading` / `candidate` 组成三态状态机：待完成（`loading && !completing && !candidate`）→ 已预留分配中（`loading && completing && !candidate`）→ 已暂存待发布（`loading && !completing && candidate`）。
- 重构 [asset_manager.cpp](../../engine/asset/asset_manager.cpp) 的 `Complete(t, bytes)`：
  1. **首次持锁**：校验 `Pending(t)`、`!s->candidate && !s->completing`（阻断同票据并发二次预留与重复分配），校验 `bytes.Data() && bytes.Size() == expected.size`（不符则立即 `Stop(*s, IncompatibleContent)` 零分配拒载），随即校验 `expected.size <= m_limits.pendingBytes - m_pending`：超限直接锁内 `Stop(*s, OutOfCapacity)` 返回 `OutOfCapacity`（**0 次堆分配、0 字节拷贝**）；通过则立即 `m_pending += expected.size; s->completing = true;` 预留预算后释放锁。
  2. **无锁阶段**：锁外执行 `Valid()`、FNV-1a 校验与 `MakeShared<ReadLease::Payload>` + `String::TryAssign`；若校验失败或 OOM，先在锁外释放局部 `candidate = {}`。
  3. **二次持锁与安全归还**：若仍归属本票据且成功，则置 `s->completing = false` 并挂入 `s->candidate`（不重复加 `m_pending`）；若校验失败/OOM，则归还本次局部保存的 `expected.size` 并 `Stop(*s, code)`；若期间被 `Cancel` / 新版本 `Subscribe` 换代取代，则**先释放锁并析构局部 `candidate`**，再短持锁归还 `m_pending -= expected.size` 返回 `StaleLease`，确保物理堆释放严格先于预算归还且 `m_pending` 永不泄漏或下溢。
  4. **全路径并发交错**：`Fail()` 在 `s->completing` 时返回 `StaleLease`（与已挂 `candidate` 保持一致的完成互斥语义）；`Stop()` 仅在 `s.candidate` 非空时扣减 `m_pending` 并清 `s.completing = false`；`Reclaim()` 跳过 `slot.loading` 槽位；取消后再回收复用槽位时，迟到 `Complete()` 仅归还自身局部 `expected.size` 而不触碰复用后的新槽。

### 5.2 修复前后实测峰值对比（隔离目录 `C:/AA/.temp/NovaEngine/p0-fix-asset-p04/check02/summary.json`）

四档构建（`native` / `wasm` / `wasm_undefined` / `wasm_address`）与 5 次原生多线程复跑全部通过，跨端确定性指纹逐位一致 **`aa528d8e2d0d9c44`**（Native `898,852` 断言 / WASM `676,646` 断言），全程 **`leaks = 0`**，4,096 项侵入式 LRU 驱逐（`1` 轮 / `4,096` 次扫描，Native P50 `1,227.50 us`、WASM P50 `910.40 us`、`single_at_4096_p50` `0.30–0.40 us`）、`S3` 反例（含新增 `completing` 中途 `Cancel` / `Fail` / 换代交错）与 `S4` 并发激进回收护栏（0 误收）100% 保持：

| 场景 / 指标（`pending_limit = 65,536 B`） | 修复前（`m5_check02`）Native / WASM | 修复后（`p0-fix-asset-p04`）Native / WASM | 变化 |
| --- | --- | --- | :---: |
| 满队列自然 16 路溢出波瞬时超调 (`natural_transient_delta`) | `+33,138 B` / `+16,545 B` | **`0 B`** / **`0 B`** | **清零（`-100%`）** |
| 满队列 16 路同步最坏峰值 / 瞬时超调 (`sync_peak` / `sync_transient_delta`) | `356,212 B` (`+265,104 B`, `4.05×`) / `105,813 B` (`+16,545 B`) | **`92,172 B` (`0 B`)** / **`90,332 B` (`0 B`)** | **清零（`-265,104 B` / `-16,545 B`）** |
| 空队列 16 路竞抢 4 槽峰值 / 瞬时超调 (`race_peak` / `race_overshoot`) | `190,522 B` (`+33,138 B`) / `171,993 B` (`+16,545 B`) | **`158,448 B` (`0 B`)** / **`156,512 B` (`0 B`)** | **清零（`-100%`）** |
| 被拒超额请求无谓堆分配次数 (`wasted_allocs`) | 未清零（每次拒载 2 次分配+2 次释放） | **`0`** / **`0`** | **零无谓分配** |
| 同票据 16 路并发重复 `Complete()` (`dup_accepted` / `dup_stale`) | 未覆盖 | **`1` / `15`**（仅 2 次分配、0 释放、0 超调） | **新增强门禁** |
| 取消 / 失败 / OOM / 换代 / `completing` 交错 `final_pending_bytes` / `leaks` | `0` / `0` | **`0`** / **`0`**（4 档 + Native ×5 全过） | **100% 零泄漏** |

- **全量零回归验证（隔离目录 `C:/AA/.temp/NovaEngine/p0-fix-asset-p04/`）**：
  - `python -B tests/check02_asset_evict/verify.py --output C:/AA/.temp/NovaEngine/p0-fix-asset-p04/check02`：4 档 + Native ×5 全部 `CHECK02_VERIFY_PASS digest=aa528d8e2d0d9c44`；
  - `python -B engine/asset/verify.py --output C:/AA/.temp/NovaEngine/p0-fix-asset-p04/asset`：`PASS headers=4 targets=2 identical normalized outputs, native imports clean`（`NOVA_ASSET_TESTS groups=12 checks=62098 leaks=0`、`NOVA_ASSET_PURITY ok`）；
  - `python -B tests/check03_bundle_peak/verify.py --output C:/AA/.temp/NovaEngine/p0-fix-asset-p04/check03`：4 档（`native` / `wasm` / `wasm_address` / `wasm_undefined`）全部 `PASS checks=1096 leaks=0 digest=1c800e87451b9ca0`；
  - 仓级门禁：`python -B scripts/check_docs.py` 与 `python -B -m unittest discover -s scripts -p "test_*.py"`（`48/48 OK`）均退出 0。

---

## 6. 适用边界、剩余风险归档与说明

1. **`TD-011` 状态说明**：
   - `TD-011` 第 2 项（`Reclaim()` 4,096 项 $O(N^2)$ 全表扫描 75–130 ms 卡顿）已通过零 STL 侵入式双向 LRU 链表完成根治（扫描由 `16,781,312` 降至 `4,096`，持锁 P50 降至 `0.91–1.23 ms`，单项降至 `0.30–0.40 us`）；
   - `TD-011` 第 1 项（`P0-04`：`Complete()` 复制前无预算预留导致满队列 16 路并发瞬时堆超调 `+265,104 B` / `4.05×`、WASM `+16,545 B`）已通过首次持锁预算预留与 `completing` 状态机完成根治（Native 16 线程与 WASM 全 4 档均实测 `natural_transient_delta == 0`、`sync_transient_delta == 0`、`race_overshoot == 0`、`wasted_allocs == 0`）；
   - 注：WASM ASan（`wasm_address`）单测中 4,096 项全量回收主要耗时来自 ASan 自身的 12,288 次堆释放隔离区/红区检查开销，与扫描算法无关（其扫描已同样降至 `1` 轮 / `4,096` 次且 676,646 项断言 0 泄漏通过）。
2. **宿主检测器与后端边界**：MinGW `w64devkit` GCC 15.1.0 缺 `libasan`/`libubsan`，已通过自检如实记为 `UNAVAILABLE`；所有自有与链接代码均已在自检 `LIVE` 的 Emscripten 3.1.41 wasm32 ASan + UBSan 实跑通过且 0 泄漏。`Hydration` 钉住测试使用 `rhi::NullDevice`，真实 GPU 像素回读由 `CHECK-01` 另行覆盖。
