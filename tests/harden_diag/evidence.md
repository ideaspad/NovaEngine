# Diagnostics & Profiler 加固与性质回归验证证据（`tests/harden_diag/`）

## 当前二维范围复测（2026-12-15）

复用下方 Windows x64 两个构建目录，分别以 `cmake --build "$root/$profile" -j 4` 增量构建并执行 `harden_diag_runner.exe`。日志为各目录的 `results2d.txt`。当前活动的 4 个图元缓冲分配点均逐次注入 OOM，保留计数越界、非法名称、重复关闭和陈旧令牌回归。回收优先级测试的第三个内存域使用字形图集。

| 档位 | 检查 | 失败 | 泄漏 | 热路径分配 | 指纹 |
| --- | ---: | ---: | ---: | ---: | --- |
| Development | 2097 | 0 | 0 | 0 | `6ef3cb247a6c8191` |
| Shipping | 2053 | 0 | 0 | 0 | `34dd5d09f3d5d47d` |

本次未重跑 WASM 和 Sanitizer。下方数据属于范围调整前的历史构建。

## §5 所列三处缺陷的修复范围与迁移

保留下方原始测试和未覆盖项。新增测试用旧引擎重放越界增量、长名占槽与重复结束，并以相同输入检验修复。

- `Counter` 越界返回 `ErrorCode::Overflow`，保留原值、样本数和不可用状态。作用域名称限 1 至 31 字节，含内嵌 NUL 或过长时返回未激活令牌。调用者须提供可区分的短名。
- `BeginScope` 和 `EndScope` 的函数签名保持原样。`CpuScopeToken` 增加来源和代次信息，`CpuProfiler` 增加固定表，同一实例最多同时打开 64 个作用域。达到上限返回未激活令牌，已激活的令牌仍可正常结束。遗弃的令牌由 `Reset` 统一清理。实例沿用单写者约束。
- 这两个 C++ 类型的布局变化，消费者需随库全量重编，禁止持久化或跨实例生命周期使用令牌。撤回时同步还原两份 telemetry 源文件并重编，保留失败用例。原始六配置数字只描述下方历史批次。

### 本轮定向复测（2026-12-15）

Windows x64，MinGW 15.1.0，工具目录 `C:/AA/.temp/NovaEngine/TASK-008-03/toolchain`，在 PATH 前置其 `w64devkit/bin` 和工具目录本身。原始引擎和相同的新增用例在输出目录的 `before` 子树。运行日志分别见 `red/failure.txt` 和 `DEVELOPMENT/results.txt`。

| 引擎 | 配置 | 检查 | 失败 | 泄漏 | 热路径分配 |
| --- | --- | ---: | ---: | ---: | ---: |
| 修复前 | Development | 2116 | 30 | 0 | 0 |
| 修复后 | Development | 2116 | 0 | 0 | 0 |
| 修复后 | Shipping | 2053 | 0 | 0 | 0 |

Shipping 汇总指纹 `4711bbf3d82da5c1`，日志见 `SHIPPING/results.txt`。两档 PE 导入表只含 KERNEL32.dll 和 msvcrt.dll。

旧代码复现了上下界越界、非法名称占槽、令牌重复关闭和跨实例或重置后使用。30 是失败断言数，含同一长名反复提交。前后原有五组汇总指纹均为 `143d9fa5c5f3bdbc`，与历史批次的 G5 指纹不同。新增断言单独决定退出码，不能以指纹相同推定修复成功。另将原 `tests/diagnostics/test_diagnostics.cpp` 链到新的 Development 库，376 项全部通过。独立包含 `telemetry.hpp` 的 C++20 翻译单元语法检查通过。本轮未重跑 WASM、Sanitizer 或真实宿主集成。

```powershell
$root = "C:/AA/.temp/NovaEngine/fix1215/diag"
cmake -S "$root/before/tests/harden_diag" -B "$root/red" -G Ninja
cmake --build "$root/red" -j 3
& "$root/red/harden_diag_runner.exe"
foreach ($profile in @("DEVELOPMENT", "SHIPPING")) {
    cmake -S tests/harden_diag -B "$root/$profile" -G Ninja "-DNOVA_DIAG_PROFILE_MODE=$profile"
    cmake --build "$root/$profile" -j 4
    & "$root/$profile/harden_diag_runner.exe"
}
```

## 历史批次

日期：2026-12-15 · 负责切片：`tests/harden_diag/`（Diagnostics & Profiler：计数器溢出与饱和、作用域失衡防护、热路径零分配、快照确定性与跨端指纹一致）。

## 1. 写入范围与交付文件

写入范围严格限定在唯一新建目录 `tests/harden_diag/`（4 个文件），未修改 `engine/diagnostics/`、`tests/diagnostics/` 或任何目录外文件：

- `tests/harden_diag/CMakeLists.txt`：独立构建 `nova_foundation`、`nova_diagnostics` 与 `harden_diag_runner`，严格启用 `-std=c++20 -Wall -Wextra -Werror -fno-rtti -fno-exceptions -ffp-contract=off`，支持 `DEVELOPMENT`/`SHIPPING` 构建档及 `undefined`/`address` Sanitizer。
- `tests/harden_diag/harden_diag_runner.cpp`：自有 C++20 严格零 STL（遵循 `docs/adr/0012-stl-boundary.md` 与 `docs/engineering/CPP_STYLE.md`），5 组性质/边界回归测试与规范 FNV-1a 64 位指纹采集。
- `tests/harden_diag/verify.py`：双端（Windows x64 + Emscripten wasm32）× 两档（`DEVELOPMENT` + `SHIPPING`）+ wasm32 UBSan/ASan 共 6 套配置自动编译、静态零分配/零 STL/导入表审计、实跑及跨端哈希一致校验脚本（支持 `--output` 隔离输出目录）。
- `tests/harden_diag/evidence.md`：本验证证据报告。

全部临时构建与日志均落盘于仓库外目录 `C:/AA/.temp/NovaEngine/unit-harden-14/`（汇总见 `summary.json`）。

## 2. 复现命令与环境

工具链：MinGW `g++.exe (GCC) 15.1.0`、`em++ 3.1.41`、`node v26.8.1`、`cmake 3.27.0-rc4`、`ninja 1.13.1`、`Python 3.11+`。

```powershell
python -B tests/harden_diag/verify.py --output C:/AA/.temp/NovaEngine/unit-harden-14
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

- `tests/harden_diag/verify.py`：退出码 `0`，全部 6 套配置通过。
- `scripts/check_docs.py`：退出码 `0`（`OK 143 documents ... 446 execution units`，ADR-0012 源码扫描 0 违规）。
- `scripts` 单元测试：退出码 `0`（`Ran 43 tests ... OK`）。

## 3. 六配置实跑与跨端指纹矩阵

| 配置 | 目标 ABI | 构建档 | Sanitizer | 检查项 (`checks`) | 失败 / 泄漏 / 热路径分配 | `libnova_diagnostics.a` 静态堆符号 | Shipping `DebugDraw` 符号 | 总指纹 (`overall`) | 耗时 |
| --- | --- | --- | --- | ---: | :---: | :---: | :---: | :---: | ---: |
| `native_dev` | Windows x64 (`g++ 15.1.0`) | Development | none | 2074 | `0 / 0 / 0` | `0` (`nm -u`) | N/A | `1ef11f0f36601aab` | 1.78s |
| `wasm_dev` | wasm32 (`em++ 3.1.41`, Node) | Development | none | 2074 | `0 / 0 / 0` | `0` (`llvm-nm -u`) | N/A | `1ef11f0f36601aab` | 0.72s |
| `wasm_dev_ubsan` | wasm32 (`em++ 3.1.41`, Node) | Development | `undefined` | 2074 | `0 / 0 / 0` | N/A (san) | N/A | `1ef11f0f36601aab` | 0.86s |
| `wasm_dev_asan` | wasm32 (`em++ 3.1.41`, Node) | Development | `address` | 2074 | `0 / 0 / 0` | N/A (san) | N/A | `1ef11f0f36601aab` | 1.11s |
| `native_ship` | Windows x64 (`g++ 15.1.0`) | Shipping | none | 2011 | `0 / 0 / 0` | `0` (`nm -u`) | **0** | `352faebc98808932` | 0.89s |
| `wasm_ship` | wasm32 (`em++ 3.1.41`, Node) | Shipping | none | 2011 | `0 / 0 / 0` | `0` (`llvm-nm -u`) | **0** | `352faebc98808932` | 0.91s |

- **Development 四目标逐组指纹完全一致**：`g1=11fac14b666a185a`、`g2=1b276839f9410180`、`g3=551cf348b4d2cacd`、`g4=198fd960f561ce90`、`g5=ffd3d9fcb157fbd7`、`overall=1ef11f0f36601aab`。
- **Shipping 双目标逐组指纹完全一致**：`g1=11fac14b666a185a`、`g2=1b276839f9410180`、`g3=f440d9e6b1914a46`、`g4=465f9c2542f3b4bf`、`g5=ffd3d9fcb157fbd7`、`overall=352faebc98808932`。
- **二进制纯净度与链接边界**：所有 `.map` 链接图无引擎高层/图形/音频/脚本/OS 禁止依赖；`nm -C`/`llvm-nm -C` 零 STL 容器符号；Native Release PE（`objdump -p`）仅导入 `kernel32.dll` 与 `msvcrt.dll`；WASM Release 模块仅导入允许集合内的最小 Emscripten/WASI 原语。

## 4. 加固覆盖清单（5 组）

| 组别 | 核心覆盖内容 |
| --- | --- |
| `G1` 计数器溢出、算术饱和与容量护栏 | `Histogram` 全 385 桶单调性校验、33 次翻倍合并将桶计数推至 `UINT32_MAX` 并验证再写入/再合并饱和不回绕且 `Percentile()` 有界、`RecordMs` 畸形输入（负值/`-0.0`/`NaN`/`±Inf`/`DBL_MAX`）与非法分位拒绝；`MemoryTagRegistry` 单域 `UINT64_MAX` 溢出、跨域全局 CPU 求和溢出、GPU 估计分账独立性、`pendingFenceBytes` 越界/下溢/抢先释放拦截、`MemoryPressureController` `UINT64_MAX` 准入防回绕与恶作剧回调夸大回收量钳制；`DiagnosticsServer` `INT64_MAX`/`INT64_MIN` 安全极值往返、32 指标 / 8 直方图容量上限、类型错配与畸形 `Gauge`/`Sample` 不污染旧值；`GpuTimestampCorrelator` 48 位与 64 位回绕、倒序帧号延迟钳 0、畸形周期/掩码/溢出至 `Inf` 强制报告 `Unavailable`、64 挂起槽满载与 `OnDeviceLost` 清空；`TelemetryRingBuffer` 容量 1 与 500 轮交替推弹回绕。 |
| `G2` 作用域失衡与剖析器护栏 | 默认未激活 `CpuScopeToken`、伪造越界 `scopeSlot`、`Reset()` 后陈旧令牌、空名与禁用态（不调用 `clockFn`）、跨线程 `EndScope` 返回 `CrossContext` 且不污染直方图/事件环、时钟倒退（`endNs < startNs`）返回 `InvalidArgument`、0 耗时与 `UINT64_MAX` 耗时边界、50 个未闭合遗弃作用域与交错 `correlationId` 并发作用域不卡死剖析器、31 字节精确命名与 16 命名槽上限、空指针 `ScopedCpuZone` 与递归嵌套、Shipping 编译剔除 `NOVA_PROFILE_SCOPE`/`NOVA_PROFILE_FRAME` 零参数求值、事件环 `DropNewest`/`OverwriteOldest` 溢出时直方图仍完整保留 100/100 样本。 |
| `G3` 热路径零分配与故障注入 | 通过 `FaultInjectingAllocator` 对 `DebugDrawCollector::Initialize` 当时的所有内部缓冲分配逐一注入 OOM，证实每次部分初始化失败均返回 `OutOfMemory` 且 0 泄漏、`MemoryTag::Diagnostics` 活字节归零；覆盖 `UINT32_MAX` 乘法溢出预算、非法 `AllocatorContext`、零预算初始化（0 分配）、不经 `Shutdown` 直接重初始化、幂等双 `Shutdown`、负半径/`NaN`/空网格/短折线等畸形几何输入；在初始化后连续运行 20 帧全子系统热路径（二维调试绘制、超预算丢弃+`ClearWorld`、`CpuProfiler`、`DiagnosticsServer`、`GpuTimestampCorrelator`、`MemoryTagRegistry`/`MemoryPressureController`、`StructuredLogger`），实测 Foundation 热路径分配/释放均为 `0 / 0`；并由 `nm -u`/`llvm-nm -u` 静态证实 `libnova_diagnostics.a` 含 `0` 条直接 `malloc`/`calloc`/`realloc`/`free`/`operator new`/`operator delete` 未定义符号。 |
| `G4` 快照确定性与次序无关性 | 逐字段规范编码（小端整数 + IEEE-754 位模式 + `-0.0` 归一，零结构体填充字节）校验 `DiagnosticsServer::CaptureSnapshot`（全量/截断/空指针）、`Histogram::Merge` 交换律与结合律（`(A+B)+C` vs `C+(B+A)`）、`MemoryPressureController` 回调逆序注册优先级排序稳定性、`MemoryDomainSnapshot`、`FailureCaptureBuffer::SerializedSummary`、`CrashMarkerRecord` 及 `DebugDrawCollector` 多帧残留状态；同进程重复运行、换序运行及跨 Native/WASM/UBSan/ASan 哈希全部逐位一致。 |
| `G5` 脱敏边界、限流淘汰与崩溃标记防篡改 | `RedactText` 容量 `0`/`1`/`8` 截断与金丝雀护卫、空/空指针输入、大小写不敏感令牌/支付/路径与转义引号密码脱敏、词边界非敏感字段防误杀；`StructuredLogger` 超过 32 键触发轮询淘汰、超过 32 条记录环形覆写及时间戳倒退防无符号下溢；`FailureCaptureBuffer` 对 `INT32_MIN` 信号号安全格式化（零有符号取反 UB）、超长消息首部脱敏与首错锁存 10 次幂等；`CrashMarkerStateMachine` 优先级矩阵与逐字段单比特翻转篡改检测；`NOVA_VERIFY(false, ErrorCode::Ok, ...)` 自动收敛为 `ErrorCode::InternalError`。 |

## 5. 只读审计发现与环境缺口（供后续引擎源码排期参考）

因本任务写入范围严禁改动 `engine/diagnostics/`，以下为实测中观察到但不阻塞当前回归的只读加固建议与环境说明：

1. **`DiagnosticsServer::Counter` 未检查有符号溢出**（`engine/diagnostics/telemetry.cpp:492`）：`slot->counterValue += delta` 直接对 `int64_t` 相加，超过 `INT64_MAX`/`INT64_MIN` 会触发 C++ 有符号溢出 UB；建议后续改为溢出检测并返回 `ErrorCode::Overflow` 或饱和算术。本套件通过 `INT64_MAX`/`INT64_MIN` 边界安全往返验证当前行为，避免触发 UBSan 中断。
2. **`CpuProfiler` 超长作用域名称（>=32 字节）重复占槽**（`engine/diagnostics/telemetry.cpp:19-28, 204-218`）：`CopyBoundedLabel` 将名称截断至 31 字节存储，而 `LabelEquals` 比较 `strlen(stored) != view.Size()`，导致同一 >=32 字节长名称每次调用 `BeginScope` 均无法命中已有槽位。建议在 `LabelEquals` 或调用前统一按截断前缀比对或显式拒绝超长名。
3. **`CpuProfiler::EndScope` 缺少单次消费/代次校验**（`engine/diagnostics/telemetry.cpp:239-266`）：`EndScope` 接收 `const CpuScopeToken&` 且令牌无代次号，重复对同一令牌调用 `EndScope` 会二次记账；建议后续将令牌改为可变消费或增加 `epoch`/代次防重放。
4. **原生 Sanitizer 环境说明**：宿主机 MinGW `w64devkit` 工具链未附带 `libubsan`/`libasan`，因此 UBSan 与 ASan 均在 Emscripten `wasm32` 目标上完整实跑通过（`wasm_dev_ubsan` 与 `wasm_dev_asan` 均 0 错误且哈希与 Native 逐位一致）。
