# SPEC-009 SUST-04 验收证据：单会话诊断关联、关闭诊断开销实测与跨进程异常重启防重报归因

> **任务依据**：[specs/009-industrial/work.md](../../specs/009-industrial/work.md) `SUST-04`、[docs/diagnostics.md](../../docs/diagnostics.md) §1/§3/§4/§5/§6、[specs/009-industrial/data-model.md](../../specs/009-industrial/data-model.md)、[ADR-0012](../../docs/adr/0012-stl-boundary.md)。
> **写入范围**：严格限定在 `tests/sust04_crash_diag/`（新建零 STL 验证套件 `CMakeLists.txt`、`sust04_common.hpp`、`sust04_session.cpp`、`sust04_bench.cpp`、`sust04_crash_proc.cpp`、`sanitizer_probe.cpp`、`verify.py`、`evidence.md`）。`engine/diagnostics/` 未复现阻塞缺陷，保持零改动；未修改根 `CMakeLists.txt`、`engine/runtime_2d/`、`docs/`、`specs/`。

---

## 1. 环境与可复现命令

- **宿主环境**：Windows x64
- **工具链**（`NOVA_TOOLCHAIN_ROOT=C:/AA/.temp/NovaEngine/TASK-008-03/toolchain`）：
  - `g++`: `g++.EXE (GCC) 15.1.0`
  - `em++`: `Emscripten 3.1.41-git (71634e036d20209a5d81c2b2171e145b44de1e12)`（独立 `EM_CACHE=C:/AA/.temp/NovaEngine/spec009_sust04/em_cache`）
  - `cmake`: `3.27.0-rc4`
  - `ninja`: `1.13.2.git.kitware.jobserver-pipe-1`
  - `node`: `v26.8.1`
  - `python`: `3.11.0 (AMD64)`
- **隔离产物根目录**：`C:/AA/.temp/NovaEngine/spec009_sust04/`（汇总报告 `summary.json`、活性自检 `sanitizer_selfcheck.json`、诊断回归 `diag_regression/summary.json`）

```powershell
$env:NOVA_TOOLCHAIN_ROOT = 'C:/AA/.temp/NovaEngine/TASK-008-03/toolchain'
$env:PYTHONDONTWRITEBYTECODE = '1'

# 1. SUST-04 双端 6 档全量验证（含真实跨进程崩溃重启 + Emscripten ASan/UBSan/LSan）
python -B tests/sust04_crash_diag/verify.py --output C:/AA/.temp/NovaEngine/spec009_sust04

# 2. 原有 diagnostics 双端三档 0 回归复测（复用隔离 EM_CACHE）
$env:EM_CACHE = 'C:/AA/.temp/NovaEngine/spec009_sust04/em_cache'
python -B tests/diagnostics/verify.py --output C:/AA/.temp/NovaEngine/spec009_sust04/diag_regression

# 3. 仓级文档 / ADR-0012 与脚本单测门禁
python -B scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

四条命令退出码均为 **`0`**。

---

## 2. 6 构建档编译、纯度与 Sanitizer 活性汇总

| 构建档 | 编译器与参数 | 编译耗时 | 产物字节 (`session` / `bench` / `crash_proc`) | Shipping `DebugDraw` / `ScopedCpuZone` 符号 | 导入表 / 链接图 |
| --- | --- | ---: | --- | :---: | --- |
| `native_dev` | `g++ 15.1.0` (`-O2`, `DEVELOPMENT`) | 6.141 s | `633,676` / `620,669` / `149,672` B | N/A (`DebugDrawCollector` 存在) | 仅 `kernel32.dll`, `msvcrt.dll` |
| `native_ship` | `g++ 15.1.0` (`-O2`, `SHIPPING`) | 6.625 s | `623,004` / `608,646` / `149,672` B | **0 / 0** (`nm -C` 库+全可执行) | 仅 `kernel32.dll`, `msvcrt.dll` |
| `wasm_dev` | `em++ 3.1.41` (`-O2`, `DEVELOPMENT`) | 46.251 s | `82,234` / `42,379` / `56,278` B (`.wasm`) | N/A (`DebugDrawCollector` 存在) | 最小 WASI/Emscripten 导入集 |
| `wasm_ship` | `em++ 3.1.41` (`-O2`, `SHIPPING`) | 51.423 s | `77,518` / `41,908` / `56,278` B (`.wasm`) | **0 / 0** (`llvm-nm -C` 库+`.o`) | 最小 WASI/Emscripten 导入集 |
| `wasm_dev_ubsan` | `em++ 3.1.41` (`-O1 -g -fsanitize=undefined`) | 29.454 s | `1,534,662` / `1,415,924` / `1,354,203` B | N/A | 0 UBSan 报错 |
| `wasm_dev_asan` | `em++ 3.1.41` (`-O1 -g -fsanitize=address`) | 29.046 s | `2,981,749` / `2,797,586` / `2,735,175` B | N/A | 0 ASan / 0 LSan 报错 |

- **ADR-0012 零 STL 与头纯度**：5 个 C++/H 文件静态扫描 0 违规（含负例自检），`sust04_common.hpp` 在 `g++`/`em++` 的 Dev 与 Shipping 档独立编译 `-H` 追踪 0 越界依赖；所有自有翻译单元满足 `-std=c++20 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off`。
- **Sanitizer 活性自检**（`sanitizer_probe.cpp`）：
  - `emscripten_wasm32` **UBSan**：`LIVE`（负例触发 `runtime error: signed integer overflow` 退出 `1`，正例退出 `0`）
  - `emscripten_wasm32` **ASan**：`LIVE`（负例触发 `ERROR: AddressSanitizer: heap-buffer-overflow` 退出 `1`，正例退出 `0`）
  - `emscripten_wasm32` **LSan**：`LIVE`（负例触发 `ERROR: LeakSanitizer: detected memory leaks` 退出 `1`）
  - `mingw_x64` **UBSan / ASan**：`UNAVAILABLE`（当前 `w64devkit` 工具链缺失 `libubsan` / `libasan`，如实记录不冒充）

---

## 3. 支柱一：单会话全链路诊断关联实测（`nova_sust04_session`）

同一会话固定绑定 `session_id=2026121501`、`build_id=nova-sust04-0.9.0-rc1`，跨 16 帧、一次换关（`worldKey` `100 -> 200`）与一次设备丢失重建（第 11 帧 `OnDeviceLost`）：

| 构建档 | 检查项 / 失败 / 泄漏 | CPU Scopes | GPU 样本 (可用 / 不可用) | `MemoryAccounting` 同刻峰值 vs 分域峰值和 | 脱敏计数 | 宏求值 (`draw/trace/dbgAssert/verify`) | 确定性摘要 (`digest`) |
| --- | :---: | ---: | :---: | --- | ---: | :---: | --- |
| `native_dev` | 236 / 0 / 0 | 3 | 20 / 2 (+`DeviceLost`) | `388,608 B < 486,912 B` | 34 | `1 / 1 / 0 / 1` | `3c5e30169842e0c0` |
| `wasm_dev` | 236 / 0 / 0 | 3 | 20 / 2 (+`DeviceLost`) | `388,608 B < 486,912 B` | 34 | `1 / 1 / 0 / 1` | `3c5e30169842e0c0` |
| `wasm_dev_ubsan` | 236 / 0 / 0 | 3 | 20 / 2 (+`DeviceLost`) | `388,608 B < 486,912 B` | 34 | `1 / 1 / 0 / 1` | `3c5e30169842e0c0` |
| `wasm_dev_asan` | 236 / 0 / 0 | 3 | 20 / 2 (+`DeviceLost`) | `388,608 B < 486,912 B` | 34 | `1 / 1 / 0 / 1` | `3c5e30169842e0c0` |
| `native_ship` | 232 / 0 / 0 | 1 | 20 / 2 (+`DeviceLost`) | `327,680 B < 425,984 B` | 34 | **`0 / 0 / 0 / 1`** | `08aa4472f8b03177` |
| `wasm_ship` | 232 / 0 / 0 | 1 | 20 / 2 (+`DeviceLost`) | `327,680 B < 425,984 B` | 34 | **`0 / 0 / 0 / 1`** | `08aa4472f8b03177` |

关键验证结论：
1. **CPU/GPU 时间线与不可用口径**：同帧记录 `SimStep`/`RenderPrep` 及带 `correlationId` 的 `AsyncJob`（拒绝跨线程闭合返回 `ErrorCode::CrossContext`）；双队列（`WorldPass`/`AsyncPostPass`）延迟 N+2 帧读回精确归入原 `submissionFrameId`、覆盖 32 位回绕，且 `OnDeviceLost`、`GpuDisjoint`、`UnsupportedBackend` 均显式标为 `MetricState::Unavailable`（绝不填 0）。
2. **分域 `MemoryAccounting` 与 `MemoryTagRegistry` 联动**：逐帧核对 `reservedBytes == activeBytes + pendingFreeBytes` 与 CPU 账本配平、`RHI_GPU_Est`（`524,288 B`）与 CPU 分账不混加；错峰场景验证全局同时刻峰值严格小于各域历史峰值之和；`MemoryPressureController` 区分 `requestedReleaseBytes`（`1,572,864 B`）、`reclaimedNowBytes`、`pendingFenceBytes`（`524,288 B`）与 `refusedPinnedObjects=2`；停机后 `HeapAllocator` / `MemoryAccounting` / `MemoryTagRegistry` 全部归零。
3. **首错锁存与完整隐私脱敏**：暂停期间单调时钟限流准确（10 条发 3 抑 7，跨窗报告 `suppressedSinceLastEmit=7`）；`FailureCaptureBuffer::CaptureSignalSafe` 仅锁存首错（二次错误 `SubsequentAttemptCount=1` 不覆盖）；覆盖 `Cookie` / `Set-Cookie`、URL 凭据（`https://svc_user:...@cdn.nova.example/...`）、`Bearer JWT`、裸 `JWT`、Windows/JSON/macOS/Linux/`file://` 本地路径、密码、卡号/CVV 与聊天载荷，未截断全量测试与日志/失败摘要均 **0 敏感原文泄露**且保留安全字段（`@cdn.nova.example/pak/v1.nvp?ok=1`、`safe_tag=SUST04_SAFE_OK`、`build_id`、`frame`、`tick`、`world`）。
4. **双端逐位一致**：Development 4 档（Native + WASM + UBSan + ASan）摘要均为 `3c5e30169842e0c0`，Shipping 2 档（Native + WASM）摘要均为 `08aa4472f8b03177`。

---

## 4. 支柱二：开启 vs 关闭诊断（Dev vs Shipping）精确微秒开销实测（`nova_sust04_bench`）

同输入确定性负载：16 轮 × 20 帧 = **320 帧**（每帧 1,024 实体模拟 + 4,096 条 2D DebugDraw 线调用点），全部模式与双端工作负载校验和逐位一致为 **`3bc0c2c154637075`**，**320/320 原始样本与全部抖动轮次（`*`）完整保留，零丢弃**：

| 平台 | 模式 | `min` (µs) | `p50` (µs) | `p95` (µs) | `p99` (µs) | `mean` (µs) | `max` (µs) | 保留抖动轮次 | 诊断自占内存 | 相对同平台基线 p95 增量 |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | :---: | ---: | --- |
| Windows x64 | `shipping_compiled_out` | 1.000 | 1.000 | **1.100** | 1.100 | 1.038 | 1.100 | 0 | 0 B | 编译剔除纯基线 |
| Windows x64 | `shipping_retained_diag` | 1.000 | 1.100 | **3.100** | 3.600 | 1.234 | 16.800 | 0 | 0 B | **+2.000 µs**（保留计数+限流日志+marker） |
| Windows x64 | `dev_diag_off`（运行时关闭） | 20.600 | 20.700 | **29.400** | 82.700 | 23.553 | 282.100 | 0 | 208,384 B | +28.300 µs（运行时分支成本） |
| Windows x64 | `dev_diag_on`（全开 + 4K 线） | 60.500 | 64.700 | **86.400** | 446.200 | 100.138 | 4773.300 | **3** | 208,384 B | **+57.000 µs**（vs `dev_off`）/ **+85.300 µs**（vs `ship_out`） |
| wasm32 (Node) | `shipping_compiled_out` | 3.300 | 3.401 | **3.801** | 20.201 | 3.870 | 44.400 | 0 | 0 B | 编译剔除纯基线 |
| wasm32 (Node) | `shipping_retained_diag` | 3.299 | 3.400 | **7.300** | 21.401 | 7.062 | 603.800 | **2** | 0 B | **+3.499 µs**（保留计数+限流日志+marker） |
| wasm32 (Node) | `dev_diag_off`（运行时关闭） | 31.000 | 32.001 | **48.600** | 105.000 | 39.366 | 1570.001 | **1** | 208,384 B | +44.799 µs（运行时分支成本） |
| wasm32 (Node) | `dev_diag_on`（全开 + 4K 线） | 59.200 | 63.701 | **98.500** | 331.800 | 73.867 | 878.901 | **3** | 208,384 B | **+49.900 µs**（vs `dev_off`）/ **+94.699 µs**（vs `ship_out`） |

- **二进制体积差值（`nova_sust04_bench`）**：Windows x64 `620,669 B -> 608,646 B`（`-12,023 B`），WASM `.wasm` `42,379 B -> 41,908 B`（`-471 B`）；`nova_sust04_session` Windows x64 `633,676 B -> 623,004 B`（`-10,672 B`），WASM `.wasm` `82,234 B -> 77,518 B`（`-4,716 B`）。
- **原始 16 轮均值保留（µs，`*` 标记保留的抖动异常轮次）**：
  - `native_dev/dev_diag_off`: `20.690, 20.725, 35.130, 22.425, 20.840, 20.940, 22.805, 27.015, 27.010, 22.395, 23.915, 23.515, 22.325, 22.385, 23.860, 20.875`
  - `native_dev/dev_diag_on`: `64.675, 77.050, 69.875, 64.720, 65.060, 106.890*, 69.265, 85.130*, 68.530, 64.105, 64.160, 66.955, 66.510, 537.650*, 65.820, 65.810`
  - `native_ship/shipping_compiled_out`: `1.040, 1.040, 1.035, 1.030, 1.040, 1.030, 1.050, 1.045, 1.030, 1.040, 1.040, 1.035, 1.040, 1.040, 1.035, 1.045`
  - `native_ship/shipping_retained_diag`: `2.175, 1.065, 1.070, 1.400, 1.070, 1.050, 1.380, 1.040, 1.075, 1.375, 1.055, 1.080, 1.400, 1.075, 1.055, 1.375`
  - `wasm_dev/dev_diag_off`: `35.595, 36.010, 33.010, 116.735*, 33.540, 35.215, 32.860, 33.305, 33.895, 35.230, 36.495, 31.850, 31.790, 32.315, 36.225, 35.780`
  - `wasm_dev/dev_diag_on`: `83.130, 65.405, 85.915*, 117.275*, 80.425, 85.815*, 64.660, 74.785, 66.900, 64.225, 63.970, 65.355, 63.830, 63.275, 71.230, 65.680`
  - `wasm_ship/shipping_compiled_out`: `5.690, 4.365, 3.500, 5.530, 3.455, 3.455, 3.490, 3.455, 3.450, 3.470, 3.645, 3.445, 4.295, 3.670, 3.570, 3.430`
  - `wasm_ship/shipping_retained_diag`: `23.350*, 3.495, 3.430, 4.430, 3.500, 3.410, 4.530, 3.465, 34.345*, 5.480, 3.775, 4.730, 4.090, 3.460, 3.480, 4.030`

---

## 5. 支柱三：真实跨进程受控崩溃与防重复计报重启归因（`nova_sust04_crash_proc`）

以下 4 组共 13 个真实独立子进程在 **全部 6 个构建档**（`native_dev`, `native_ship`, `wasm_dev`, `wasm_ship`, `wasm_dev_ubsan`, `wasm_dev_asan`；WASM 通过 `NODERAWFS` 读写实际磁盘文件）上 **100% 通过**：

| 场景 | 子进程序列 | 退出码 | 归因结果与防重报断言 |
| --- | --- | :---: | --- |
| **S1 已证实崩溃 + 防重报** | 进程 1 (`session=1001`, 写盘 `crash_marker.bin` + 脱敏 `failure_summary.txt`, `_Exit(77)` 不调 `EndSessionCleanly`) -> 进程 2 (`session=1002` 冷重启) -> 进程 3 (`session=1003` 二次冷重启) | `77 -> 0 -> 0` | 进程 2 识别 `outcome=ConfirmedCrash`、`prev_session_id=1001`、`prev_first_error=13` (`DeviceLost`)、`prev_last_tick=240`、`summary_correlated=1`、`summary_secrets_clean=1`、**`reported_count=1`**，原子归档至 `archive_marker_1001.bin` 并写入干净 `1002` 标记；进程 3 识别 `outcome=CleanSession`、**`reported_count=0`** |
| **S4 过期残余标记重放防重报** | 将 `archive_marker_1001.bin` 回拷覆盖 `crash_marker.bin`，启动进程 4 (`session=1004`) | `0` | 命中原子去重账本 `reported_ledger.txt`，识别 `prev_session_id=1001` 后 **`dup_suppressed=1`、`reported_count=0`** 并重新归档推进，绝不重复计报 |
| **S2 未正常退出（仅残余标记）** | 进程 1 (`session=2001`, 仅写活跃标记后 `_Exit(88)`) -> 进程 2 (`session=2002`) -> 进程 3 (`session=2003`) | `88 -> 0 -> 0` | 进程 2 严格归为 **`outcome=UnknownInterrupt`**（绝不误归为 `ConfirmedCrash` 或 `OsMemoryTermination`）、`prev_session_id=2001`、`reported_count=1`；进程 3 `CleanSession`、**`reported_count=0`** |
| **S3 损坏标记安全恢复（3 子类）** | 3a 截断 17 B / 3b 篡改 `confirmedCrashFlag` 未更新校验和 / 3c 0 字节空文件 -> 冷重启恢复进程 -> 次轮冷重启进程 | `0 -> 0`（全 3 子类） | 首轮冷重启 0 崩溃/0 UB/0 ASan，`corrupted=1`、`outcome=UnknownInterrupt`（篡改标记绝不误报 `ConfirmedCrash`）、`reported_count=1` 并隔离损坏文件、推进合法标记；次轮重启 `corrupted=0`、`CleanSession`、**`reported_count=0`** |

---

## 6. 回归与仓级门禁实测

| 检查项 | 实际结果 | 退出码 |
| --- | --- | :---: |
| `tests/diagnostics/verify.py`（Debug / Development / Shipping × Native / WASM） | `PASS headers=6 profiles=3 dual-target identical outputs, shipping 0 DebugDraw symbols, native imports clean, bench_checksum=053ce23e9a81c7e5`（Debug 466 / Dev 464 / Ship 431 项检查 0 失败 0 泄漏） | `0` |
| `python -B scripts/check_docs.py` | `OK 147 documents, 7 PRDs, 19 ADRs, 7 specs, 42 requirements, 42 scenarios, 42 tasks, 12 experiments, 435 execution units` | `0` |
| `python -B -m unittest discover -s scripts -p "test_*.py"` | `Ran 54 tests ... OK`（54/54） | `0` |

---

## 7. 边界声明与已知缺口

1. **硬件 GPU `QuerySet` 与真实游戏渲染帧**：本套件使用 `GpuTimestampCorrelator` 验证了延迟 N+2 帧读回关联、32 位回绕、`OnDeviceLost`、`GpuDisjoint` 与 `UnsupportedBackend` 的完整契约，但未在 Vulkan/D3D12/WebGL2 真卡上采集硬件 `QuerySet` 时间戳（另见 `docs/diagnostics.md` §6）。
2. **原生 x64 Sanitizer 与操作系统级崩溃转储**：本机 `w64devkit` 工具链缺失 `libasan`/`libubsan`（已如实标 `UNAVAILABLE`），ASan/UBSan/LSan 实测由 Emscripten wasm32 活性自检 + 全量跑测闭合；OS 级 MiniDump/PDB、Android tombstone/ANR、iOS dSYM 与微信真机 `wx.onError`/SourceMap 离线还原需在对应目标真机与符号服务器上验收。
