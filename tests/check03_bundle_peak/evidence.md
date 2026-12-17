# M5 CHECK-03 双包驻留同瞬时峰值与失败回滚验收证据

日期：2026-12-15  
范围：`tests/check03_bundle_peak/` — 对应 [M5 工作板 `CHECK-03`](../../specs/006-m5/work.md) 与 [内存分域契约](../../docs/memory.md)，真实链接 `nova_asset` + `nova_foundation` + `nova_scene`（经 `nova_asset` 传递链接 `nova_rhi` 及其 `NullDevice`），验证跨提交旧包 `ReadLease` / `SnapshotReader` 驻留、旧包/新包/临时区三域同一时点峰值与精确回收回落、末项失败回滚、固定预算 OOM 回滚与预算释放后重试提交，以及逐点 N-th OOM 扫描恢复。

本专项严格限定写入范围为新建目录 `tests/check03_bundle_peak/`，零修改 `engine/` 与其他目录；全部临时构建、隔离 `EM_CACHE` 与日志位于仓外 `C:/AA/.temp/NovaEngine/m5_check03/`。

## 1. 交付文件清单

| 文件 | 用途 |
| --- | --- |
| [CMakeLists.txt](CMakeLists.txt) | 独立 CMake 构建配置，真实链接 `nova_asset` + `nova_foundation` + `nova_scene`，强制 `-std=c++20 -Wall -Wextra -Werror -fno-rtti -fno-exceptions`，支持 Native MinGW x64 与 Emscripten wasm32（Release / ASan+LSan / UBSan）并产出链接图 `.map` |
| [domain_budget_allocator.hpp](domain_budget_allocator.hpp) | 零 STL 的 `ScopedDomainBudgetAllocator`、`DomainScope`、`FixedDomainView` 与独立影子预言机 `SimultaneousPeakOracle`：每次分配在块头永久烙印叶域 `MemoryDomainId`（`BundleA` / `BundleB` / `Scratch` / `Host`），释放时按原始叶域精确入账 `nova::MemoryAccounting`，支持父域硬预算上限与逐点 N-th OOM 注入 |
| [test_check03_bundle_peak.cpp](test_check03_bundle_peak.cpp) | 四组专项场景（`CHECK03-S1..S4`，共 1,066 条断言）：跨提交 `ReadLease` + `SnapshotReader` 同瞬时三域峰值与阶梯回收、3 类末项失败回滚与原局 A 持续可玩、固定预算 OOM 回滚 + 真实 `AssetManager::Reclaim` 释放后同上限重试 + 54 点逐点 OOM 扫描、4 轮双向 `A↔B` 零漂移与 `DomainBoundAllocator` 延迟释放保留峰值校验；默认模式输出跨端逐字节一致，`--arch-metrics` 输出架构实测字节明细 |
| [sanitizer_probe.cpp](sanitizer_probe.cpp) | 消毒器活性自检探针（覆盖堆越界 ASan、有符号溢出 UBSan、刻意 128 B 泄漏 LSan 与干净基线） |
| [verify.py](verify.py) | 一键验证驱动：ADR-0012 零 STL 静态审计（含合成负例自检）、消毒器活性自检、4 档构建（`native`、`wasm`、`wasm_address`、`wasm_undefined`）、`compile_commands.json` 选项检查、链接图/PE 导入表/`nm -C` 符号检查、4 档确定性输出逐字节 SHA-256 比对、`--arch-metrics` 数学不变量校验及仓库级 `check_docs.py` + `scripts` 单测门禁 |
| [evidence.md](evidence.md) | 本验收证据报告 |

## 2. 环境与复现命令

- 操作系统：Windows x64
- 工具链根目录：`NOVA_TOOLCHAIN_ROOT=C:/AA/.temp/NovaEngine/TASK-008-03/toolchain`
- 隔离缓存：`EM_CACHE=C:/AA/.temp/NovaEngine/m5_check03/em_cache`（首次自动从预构建 sysroot 种子化至仓外隔离目录，零共享写竞争）
- Native 编译器：`g++.EXE (GCC) 15.1.0`（`-std=c++20 -O2 -Wall -Wextra -Werror -fno-rtti -fno-exceptions`）
- WASM 编译器：`em++ 3.1.41-git (71634e036d20209a5d81c2b2171e145b44de1e12)`（Release `-O2`；ASan+LSan / UBSan `-O1 -g -fno-omit-frame-pointer -fno-sanitize-recover=all`）
- 构建与运行时：`cmake 3.27.0-rc4`、`ninja 1.13.2`、`Node.js v26.8.1`、`Python 3.11.0`

复现命令（从 `c:/AA/tools/GameEngine` 执行）：

```powershell
$env:NOVA_TOOLCHAIN_ROOT = 'C:/AA/.temp/NovaEngine/TASK-008-03/toolchain'
python -B tests/check03_bundle_peak/verify.py --output C:/AA/.temp/NovaEngine/m5_check03
```

汇总 JSON：`C:/AA/.temp/NovaEngine/m5_check03/summary.json`

## 3. 实测结果

### 3.1 四档构建与双端确定性一致性

| 配置 | 平台/选项 | 断言/失败 | 泄漏 | 确定性摘要 (`digest`) | 规范 stdout SHA-256 | 耗时 |
| --- | --- | --- | --- | --- | --- | --- |
| `native` | MinGW GCC 15.1.0 x64 Release | `1066 / 0` | `0` | `834d139d72c63863` | `25f37010bfc98f2e2fba9b33137b14698b11174278b673a28fb73755362b8665` | `2.437s` |
| `wasm` | Emscripten 3.1.41 wasm32 Release | `1066 / 0` | `0` | `834d139d72c63863` | `25f37010bfc98f2e2fba9b33137b14698b11174278b673a28fb73755362b8665` | `1.781s` |
| `wasm_address` | Emscripten 3.1.41 wasm32 ASan + LSan | `1066 / 0` | `0`（含 `__lsan_do_leak_check()`） | `834d139d72c63863` | `25f37010bfc98f2e2fba9b33137b14698b11174278b673a28fb73755362b8665` | `2.016s` |
| `wasm_undefined` | Emscripten 3.1.41 wasm32 UBSan | `1066 / 0` | `0` | `834d139d72c63863` | `25f37010bfc98f2e2fba9b33137b14698b11174278b673a28fb73755362b8665` | `2.531s` |

四档规范输出逐字节完全一致：

```text
CHECK03-S1 PASS same_instant_sum_exact=1 oracle_peak_match=1 peak_lt_indep_sum=1 lease_dup_unchanged=1 lease_reclaim_exact=1 peak_preserved=1 stale_late_rejected=1 leaks=0
CHECK03-S2 PASS last_item_fault_modes=3 rollback_b_zero=1 rollback_scratch_zero=1 a_playable_each_fail=1 retry_b_commit_ok=1 leaks=0
CHECK03-S3 PASS fixed_budget_oom_rejected=1 reclaim_bytes=262144 retry_under_same_cap_ok=1 oom_sweep_points=54 sweep_recovered=1 leaks=0
CHECK03-S4 PASS pingpong_swaps=4 zero_creep_a=1 zero_creep_b=1 deferred_reserved_peak_exact=1 leaks=0
CHECK03_SUMMARY status=PASS checks=1066 failures=0 leaks=0 digest=834d139d72c63863
```

### 3.2 `CHECK03-S1` 同瞬时峰值与旧租约阶梯回收实测字节（`--arch-metrics`）

分域树：`Root -> Bundles -> {BundleA, BundleB, Scratch}` + `Root -> Host`。挂载 A 时 `Scratch` 先经历一次 `98,304 B`（96 KiB）非重叠早期暂存峰值（此时 `BundleB == 0`）；`A -> B` 切换期 `Scratch` 维持 `49,152 B`（48 KiB）与 `BundleA`、`BundleB` 同时在场。

| 计量点 | Native x64 (`ptr_bits=64`) | Emscripten wasm32 (`ptr_bits=32`, Release & ASan 一致) | 校验关系 |
| --- | --- | --- | --- |
| A 稳态常驻 (`steady_a`) | `215,168 B` | `212,928 B` | `BundleB == 0, Scratch == 0` |
| 同瞬时峰值时刻 `BundleA` | `215,840 B` | `213,568 B` | 含跨提交 `ReadLease` + `SnapshotReader` + 在途加载槽 |
| 同瞬时峰值时刻 `BundleB` | `354,672 B` | `352,432 B` | 候选包 B 全量加载并绑定 |
| 同瞬时峰值时刻 `Scratch` | `49,152 B` | `49,152 B` | 48 KiB 迁移暂存区 |
| **`Bundles` 同一时点峰值 (`peak_bundles`)** | **`619,664 B`** | **`615,152 B`** | 精确等于 `A + B + Scratch` 且与 `SimultaneousPeakOracle` 一致 |
| 三叶域独立峰值之和 (`indep_peak_sum`) | `747,232 B` | `742,752 B` | 严格大于 `peak_bundles`（差额 `127,568 B` / `127,600 B`），证明未用独立峰值相加替代同瞬时峰值 |
| `AtomicCommit()` 后 A 残余 (`retained_after_commit`) | `70,440 B` | `70,352 B` | 旧 `Mount A` 已回收，仅保留跨提交 `ReadLease` + `SnapshotReader`（可读且 FNV-1a64 校验通过） |
| 释放重复租约副本 `leaseALargeDup` 后 (`after_dup`) | `70,440 B` | `70,352 B` | 引用计数 > 1，精确 0 B 变动 |
| 释放最后一份 64 KiB 大载荷租约后 (`after_large`) | `4,648 B` | `4,592 B` | 精确回收 `65,792 B` / `65,760 B` |
| 释放 32x32 纹理租约后 (`after_tex`) | `288 B` | `264 B` | 精确回收 `4,360 B` / `4,328 B`，仅剩 `SnapshotReader` |
| 释放 `SnapshotReader` 后 (`after_snap`) | **`0 B`** | **`0 B`** | `BundleA` 归零、活跃块 `0`、`Bundles` 回落至 `steady_b`（`275,584 B` / `273,344 B`），历史峰值 `peak_bundles` 保留不变 |

### 3.3 `CHECK03-S2` 与 `CHECK03-S3` 失败回滚、原局 A 可玩与预算释放重试

- **`CHECK03-S2` 末项失败回滚（3 种模式）**：
  1. 闭包第 6/6 末项（`Scene`，前 5 项均已加载发布绑定）注入 `ErrorCode::IOError`；
  2. 闭包末项喂入损坏载荷触发 `AssetManager::Complete` 拒绝 `ErrorCode::IncompatibleContent`；
  3. 全部 6 项绑定完成后在 `Finalize` 注入 `NullDevice::SimulateNextSubmitFailure()` 返回 `ErrorCode::InternalError`。
  - 每次失败后：`BundleB == 0 B`（`activeBlocks == 0`）、`Scratch == 0 B`、`NullDevice::LiveTextureCount()` 精确复原、原局 A 立即执行真实 `SceneWorld` 玩法步进（`SetLocal` + `Spawn` + `SetParent` + `Refresh` + 校验世界矩阵与得分 + `ReadSnapshot` + `Destroy` + `Commit` + `ReadLease` 校验）全部通过；清除故障后重试 `Prepare(B) + Bind(B) + AtomicCommit()` 成功。
- **`CHECK03-S3a` 固定硬预算上限 OOM 回滚 + 真实 `AssetManager::Reclaim` 释放预算后同上限重试**：

| 指标 | Native x64 (`ptr_bits=64`) | Emscripten wasm32 (`ptr_bits=32`) |
| --- | --- | --- |
| `Bundles` 固定硬预算上限 (`fixed_cap`) | `684,528 B` | `680,048 B` |
| 回收前 `BundleA`（含 256 KiB 无租约可选缓存） | `477,888 B` | `475,616 B` |
| 首次切换 `A -> B` 结果 | `OutOfMemory`（`FailureRecordCount=1`，`BundleB=0 B`，`Scratch=0 B`，原局 A 零分配热路径继续可玩） | 同左 |
| `activeA->Assets().Reclaim(UINT64_MAX)` 回收量 | `262,144 B`（`BundleA` 回落至 `215,488 B`） | `262,144 B`（`BundleA` 回落至 `213,248 B`） |
| **同一固定预算上限下**重试切换 `A -> B` | **PASS**（峰值 `673,584 B <= 684,528 B`，`BundleA -> 0 B`） | **PASS**（峰值 `669,200 B <= 680,048 B`，`BundleA -> 0 B`） |

- **`CHECK03-S3b` 逐点 N-th 分配 OOM 穷举扫描**：覆盖 `Prepare(B) + Bind(B)` 全部 **54 个**分配点（双端一致），每一点 OOM 后 `BundleB` 与 `Scratch` 均归零、GPU 活跃纹理数复原、原局 A 保持可玩，解除故障后重试提交 B 成功。
- **`CHECK03-S4` 双向多轮切换与延迟释放峰值**：连续 4 轮 `A -> B -> A -> B` 跨提交持租约切换，A/B 稳态字节逐轮严格零漂移；直接验证 `nova::DomainBoundAllocator` 延迟释放 64 B + 新申请 64 B 时 `active=64 B, pendingFree=64 B, reserved=128 B, PeakReservedBytes=128 B`，排空后归零且保留历史峰值 `128 B`。

## 4. 静态边界、消毒器活性与仓库门禁

- **ADR-0012 零 STL 审计**：`domain_budget_allocator.hpp`、`sanitizer_probe.cpp`、`test_check03_bundle_peak.cpp` 0 违规（合成 `<vector>`/`std::string`/`std::unordered_map` 负例自检全拦截）；`nm -C` 核查 `libnova_foundation.a`、`libnova_scene.a`、`libnova_asset.a` 0 禁用 STL 符号。
- **链接边界与导入审计**：4 档 `.map` 均包含 `libnova_asset.a`、`libnova_foundation.a`、`libnova_scene.a` 且无任何图形/窗口/音频/脚本库；Native PE 导入表仅 `['kernel32.dll', 'msvcrt.dll']`。
- **消毒器活性自检**：
  - Emscripten wasm32：ASan（`heap-buffer-overflow` 退出 1 / 干净退出 0）、UBSan（`signed integer overflow` 退出 1 / 干净退出 0）、LSan（128 B 刻意泄漏退出 1，`LeakSanitizer: detected memory leaks`）全部 `LIVE`。
  - 环境差异诚实说明：本机 MinGW `w64devkit`（GCC 15.1.0）未自带 `-lasan`/`-lubsan` 静态运行库，故 Native x64 通过 `ScopedDomainBudgetAllocator` 全块账目 + `MemoryAccounting` 归零核验，全套动态 ASan/UBSan/LSan 覆盖由 Emscripten wasm32 实跑提供。
- **仓库级门禁**：
  - `python -B scripts/check_docs.py`：`OK 125 documents, 7 PRDs, 15 ADRs, 6 specs, 36 requirements, 36 scenarios, 36 tasks, 12 experiments, 410 execution units`
  - `python -B -m unittest discover -s scripts -p "test_*.py"`：`Ran 48 tests ... OK`
