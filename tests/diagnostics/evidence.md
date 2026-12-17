# TASK-005-09 性能诊断、调试绘制、内存压力与崩溃脱敏验收

## 当前二维范围复测（2026-12-15）

诊断只保留二维图元与通用遥测。删除专属类型、绘制宏、缓冲区和内存域后，`MemoryTag` 编号与快照布局变化。所有消费者需同步重编，旧快照不能按新枚举序号解释。跨世界清理用世界 200 的持久圆和世界 100 的线验证，连续 3 帧各提交 10,500 条线，每帧保留 10,000 条并报告 500 条丢弃。保留异常输入、跨线程和失败恢复测试。

Windows x64 MinGW 15.1.0 的 Development 与 Shipping 用同档加固库分别编译运行 `test_diagnostics.cpp`、`purity_probe.cpp`、`bench_overhead.cpp`。两档主测分别通过 372 和 345 项，纯净度探针分别输出 `draw_eval=1` 和 `draw_eval=0`，均无泄漏。Shipping 库 `nm -C` 未检出 DebugDraw 符号。每种模式 180 帧，工作负载校验和 `053ce23e9a81c7e5`，Development 关闭和开启采样的 P95 为 0.049 和 0.159 ms，图元缓冲区计量 491,776 B。该专项没有测量真实游戏帧和宿主崩溃。

原始日志位于 `C:/AA/.temp/NovaEngine/fix1215/diag/{DEVELOPMENT,SHIPPING}/` 的 `test_diagnostics.txt`、`purity_probe.txt`、`bench_overhead.txt`。本次未重测 WASM。以下历史数据仅描述早期构建。

## 历史批次

2026-12-15，覆盖 `docs/diagnostics.md` 与 `specs/005-m4/work.md` 的 `DIAG-01` 至 `DIAG-06`。父仓库 `C:/AA/tools` 基线为 `339b0396f23a4b65b6634369a35c7524168d9f9b`。写入范围严格限定在 `engine/diagnostics/` 与 `tests/diagnostics/`，未改动顶层 `CMakeLists.txt`、`specs/*`、`docs/*` 或其他模块。

## 复现命令与环境

在 `GameEngine` 根目录使用 PowerShell（工具链：MinGW GCC `15.1.0` 位于 `F:/w64devkit/bin`、Emscripten `3.1.41` 位于 `F:/emsdk/upstream/emscripten`、Node `v26.8.1`、CMake `3.27.0-rc4`、Ninja `1.13.1`、Python `3.11+`）：

```powershell
$env:PYTHONDONTWRITEBYTECODE="1"
python -B tests/diagnostics/verify.py --output C:/AA/.temp/NovaEngine/TASK-005-09/diagnostics-20261215
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

三条命令退出码均为 `0`。`check_docs.py` 通过（142 份文档与全仓库 ADR-0012 源码检查），`scripts` 单元测试 `43/43` 通过。全部构建产物、链接映射、符号表、导入表与运行日志均位于仓库外目录 `C:/AA/.temp/NovaEngine/TASK-005-09/diagnostics-20261215/`（汇总见 `summary.json`）。

## 双端与三构建档汇总

| 目标 | 构建档 | `nova_diagnostics_tests` | `nova_diagnostics_purity_probe` | 公开头独立编译 | Shipping `DebugDraw` 符号 | 直接链接边界 (`nova_diagnostics`) |
| --- | --- | --- | --- | --- | --- | --- |
| Windows x64 (`g++ 15.1.0`) | Debug | 5 组，378 项检查，0 失败，泄漏 0 | `draw_eval=1 verify_eval=1 leaks=0 ok` | 6/6 (dev+ship) | N/A | `nova_foundation` |
| wasm32 (`em++ 3.1.41`, Node `26.8.1`) | Debug | 5 组，378 项检查，0 失败，泄漏 0 | `draw_eval=1 verify_eval=1 leaks=0 ok` | 6/6 (dev+ship) | N/A | `nova_foundation` |
| Windows x64 (`g++ 15.1.0`) | Development | 5 组，376 项检查，0 失败，泄漏 0 | `draw_eval=1 verify_eval=1 leaks=0 ok` | 6/6 (dev+ship) | N/A | `nova_foundation` |
| wasm32 (`em++ 3.1.41`, Node `26.8.1`) | Development | 5 组，376 项检查，0 失败，泄漏 0 | `draw_eval=1 verify_eval=1 leaks=0 ok` | 6/6 (dev+ship) | N/A | `nova_foundation` |
| Windows x64 (`g++ 15.1.0`) | Shipping | 5 组，345 项检查，0 失败，泄漏 0 | `draw_eval=0 verify_eval=1 leaks=0 ok` | 6/6 (dev+ship) | **0** (`nm -C` 库与全可执行文件) | `nova_foundation` |
| wasm32 (`em++ 3.1.41`, Node `26.8.1`) | Shipping | 5 组，345 项检查，0 失败，泄漏 0 | `draw_eval=0 verify_eval=1 leaks=0 ok` | 6/6 (dev+ship) | **0** (`llvm-nm -C` 库与目标文件) | `nova_foundation` |

同一构建档下，Windows x64 与 Emscripten wasm32 的 `nova_diagnostics_tests` 与 `nova_diagnostics_purity_probe` 归一化输出逐行完全一致。所有原生 PE 可执行文件（`objdump -p`）仅导入 `KERNEL32.dll` 与 `msvcrt.dll`；所有 wasm 模块导入均限定在最小 WASI/Emscripten 运行时集合内。

## 分项结果（`DIAG-01`..`DIAG-06`）

| 编号 | 结果与验证方式 |
| --- | --- |
| DIAG-01 | 通过。`diag_profile.hpp/.cpp` 实现 `NOVA_DIAG_PROFILE_DEBUG`、`NOVA_DIAG_PROFILE_DEVELOPMENT`、`NOVA_DIAG_PROFILE_SHIPPING`（及 `NOVA_DIAG_SHIPPING=1`）三档编译切换与 `NOVA_DEBUG_ASSERT` / `NOVA_ASSERT` / `NOVA_VERIFY` 三级断言：Debug 执行并上报全部断言；Development 编译剔除 `NOVA_DEBUG_ASSERT`（参数不求值）并保留 `NOVA_ASSERT`/`NOVA_VERIFY`；Shipping 编译剔除 `NOVA_DEBUG_ASSERT` 与全部 `DebugDraw` 入口、`NOVA_ASSERT` 脱敏降级、`NOVA_VERIFY` 始终保留副作用并返回 `ErrorCode`。`DiagnosticsServer` 对未注册/未采样/标记不支持的指标显式返回 `MetricState::Unavailable`（绝不静默返回 0），并拒绝超上限的高基数标签注册。 |
| DIAG-02 | 通过。`debug_draw.hpp/.cpp` 实现固定预算 `DebugDrawCollector`、`DebugDraw2D`（线段/矩形/圆/线框标记/折线/网格，区分 `World`/`Screen`），由注入 `AllocatorContext` 一次性预分配并计入 `MemoryTag::Diagnostics`（<= 8 MiB）。验证 `BeginFrame`/`EndFrame` 按帧确定性清理、持久图元到期清理、`ClearWorld` 隔离销毁世界、预算满时安全停止追加并累加 `frameDroppedPrimitives`/`totalDroppedPrimitives`/`budgetExceeded`，以及 3 帧 10K 二维线段压测零越界零泄漏。Shipping 下 `NOVA_DEBUG_DRAW_*` 宏完全不求值参数，`nm`/`llvm-nm` 证实库与目标文件含 **0** 个 `DebugDraw` 符号。 |
| DIAG-03 | 通过。`telemetry.hpp/.cpp` 实现有界环形队列 `TelemetryRingBuffer`（覆盖验证 `DropNewest` 丢弃计数与 `OverwriteOldest` 覆写计数）、零堆分配可合并 `Histogram`（验证两线程 1 ms / 10 ms 合并后 p95 ≈ 10 ms，拒绝平均各线程 p95，空直方图返回 `Unavailable(NoSamples)`，拒绝 NaN/负值）、`CpuProfiler`（拒绝跨线程闭合返回 `CrossContext`；Shipping 编译剔除 `NOVA_PROFILE_SCOPE`）以及 `GpuTimestampCorrelator`（延迟 N+2 帧读回精确匹配 `submissionFrameId`、32 位计数器回绕计算准确；缺时间戳支持、`disjoint == true`、`deviceLost == true` 与 `OnDeviceLost` 均标记 `MetricState::Unavailable`，绝不填 0）。 |
| DIAG-04 | 通过。`memory_pressure.hpp/.cpp` 实现按域 `MemoryTag` 账本（`Core`、`Scene`、`Script`、`RHI_CPU`、`RHI_GPU_Est`、`UI`、`GlyphAtlas`、`Asset`、`Animation`、`VFX`、`Save`、`Diagnostics` 等），验证 `allocated - freed == live` 严格配平、全局同时刻高水位不等于各域历史峰值之和、CPU 与 `RHI_GPU_Est` 分账不混加、`Diagnostics` 自监控 <= 8 MiB。`MemoryPressureController` 按优先级确定性执行 Soft/Hard 回收回调并防护递归重入，分别记录 `requestedReleaseBytes`（11 MiB）、`reclaimedNowBytes`（5 MiB）与 `pendingFenceBytes`（2 MiB）；被引用/在途快照拒绝回收后保持原状，`pendingFenceBytes` 在 `OnFenceCompleted` 前继续计入已占容量且不被重复授予新负载。 |
| DIAG-05 | 通过。`log_crash.hpp/.cpp` 实现零分配确定性脱敏 `RedactText`，覆盖认证令牌（`Bearer ...`、`token=...`）、密码（`password=...`、`passwd=...`）、支付凭据（`card=...`、`cvv=...`）、玩家聊天载荷（`chat=...` 与敏感结构化字段）以及三平台个人路径（`C:\Users\...`、`/Users/...`、`/home/...`），验证序列化日志与失败现场不含任何敏感原文；`StructuredLogger` 实现窗口内重复日志限流（10 条发 3 抑 7，跨窗上报抑制计数）并分离错误码与本地化键；预分配信号安全 `FailureCaptureBuffer` 仅用原子状态机（零 `malloc`/锁/`snprintf`）锁存首错、`build_id`、`tick`、`world`、内存高水位与脱敏摘要；`CrashMarkerStateMachine` 准确区分 `CleanSession`、`ConfirmedCrash`、`OsMemoryTermination`、`UserClosed` 与 `UnknownInterrupt`（单凭残留标记或损坏校验和绝不归因为 OOM 或崩溃）。 |
| DIAG-06 | 通过。`bench_overhead.cpp` 在相同确定性负载（12 轮 × 15 帧 = 180 帧，含 10,000 条 2D DebugDraw 线与 CPU 作用域采样，双端三档校验和均为 `053ce23e9a81c7e5`）下对照 Development ON、Development OFF 与 Shipping Compiled-Out，输出分位直方图（p50/p95/p99/max/mean）及每轮原始均值，保留全部异常/抖动轮次（`samples == 180` 零丢弃）。 |

## `DIAG-06` 实测开销对照（12 轮 × 15 帧，含 10K DebugDraw 线）

所有模式运行完全相同的基线负载（校验和 `053ce23e9a81c7e5`），全部 180 帧原始样本与抖动轮次均完整保留：

| 平台 | 模式 | p50 (ms) | p95 (ms) | p99 (ms) | max (ms) | 诊断自占字节 | 相对同档 OFF p95 增量 |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Windows x64 (`g++ 15.1.0`) | `shipping_compiled_out` | 0.0010 | 0.0010 | 0.0050 | 0.0120 | 0 B | 编译剔除 |
| Windows x64 (`g++ 15.1.0`) | `dev_diag_off`（运行时关闭） | 0.0450 | 0.0470 | 0.0470 | 0.0500 | 555,776 B | 基线 |
| Windows x64 (`g++ 15.1.0`) | `dev_diag_on`（10K 线 + 采样全开） | 0.1430 | 0.1510 | 0.1540 | 0.1540 | 555,776 B | +0.1040 ms（<= 1 ms） |
| wasm32 (`em++ 3.1.41`, Node `26.8.1`) | `shipping_compiled_out` | 0.0030 | 0.0040 | 0.0170 | 0.0180 | 0 B | 编译剔除 |
| wasm32 (`em++ 3.1.41`, Node `26.8.1`) | `dev_diag_off`（运行时关闭） | 0.0710 | 0.0830 | 0.0960 | 0.0960 | 555,776 B | 基线 |
| wasm32 (`em++ 3.1.41`, Node `26.8.1`) | `dev_diag_on`（10K 线 + 采样全开） | 0.0910 | 0.1030 | 0.1670 | 0.3570 | 555,776 B | +0.0200 ms（<= 1 ms） |

注：`dev_diag_off` 仍保留了 10,000 次运行时关闭分支调用（0.045 ms），而 `shipping_compiled_out` 通过编译期宏彻底移除循环体（0.001 ms、0 个 `DebugDraw` 符号），直接印证 `docs/diagnostics.md` §1“不以运行时 `if` 冒充编译剔除”的设计边界。诊断自占内存 `555,776 B`（约 `542.8 KiB`）远低于 `8 MiB` 上限。

## 架构边界、ADR-0012 与已知缺口

- **依赖方向与纯净度**：`nova_diagnostics` 仅链接 `nova_foundation`（`links.txt` 精确匹配）；6 个公开头在仅提供 `engine/diagnostics` 与 `engine/foundation` 路径下于 `g++` 与 `em++` 独立编译通过（含 Development 与 Shipping 两档），`-H` 追踪无 OS/GPU/Renderer/Scene/UI/Script 传递头；全部 8 个自有翻译单元均满足 `-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off` 且零 STL。
- **已知缺口（未在当前宿主执行）**：
  1. 操作系统级崩溃转储（Windows MiniDump/PDB 符号化、macOS/iOS 系统报告与 dSYM UUID、Android native tombstone/ANR、鸿蒙 fault log、Web/微信小游戏 `wx.onError` / SourceMap 离线还原）与真实受控子进程信号注入未在本任务宿主执行；本任务验证了信号安全预分配摘要缓冲区与 `crash_marker` 状态机逻辑。
  2. 真实 Vulkan/D3D12/WebGL2 GPU 硬件 `QuerySet` 时间戳采集与 Tracy 原生后端网络接入未在当前无 GPU 宿主执行；本任务通过确定性延迟 N+2 帧读回与 `disjoint`/`DeviceLost`/`UnsupportedBackend` 注入验证了关联器与不可用口径。
  3. 微信小游戏真机驻留增量基线与空宿主自然波动采样需在微信真机独占环境中单独执行。
