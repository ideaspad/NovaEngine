# TASK-002-05 Wave 1 无头运行时模糊测试与故障注入证据（FUZZ-01 / FUZZ-02 / FUZZ-03）

> 2026-12-15 离线二维范围调整。生命周期压力测试改用独立的 EventCounterPlugin。下文为调整前记录，当前改动尚未重新构建。

2026-12-15 · FR-002-05 / TEST-002-05 · [roadmap.md §4.4](../../docs/roadmap.md#44-内存安全与随机-fuzz-红线)。工作目录 `C:\AA\tools\GameEngine`，唯一写入范围 `tests/runtime/`。所有构建树、可执行产物、已保存随机种子、缩减输入与日志均位于仓外 `C:\AA\.temp\NovaEngine\TASK-002-05\fuzz-20261215\`。

> **范围边界**：本波交付并实测 **`FUZZ-01`、`FUZZ-02`、`FUZZ-03`**。**`FUZZ-04`（交叉回放脚本与核心，含四档规模与两种遍历）**依赖 `TASK-002-03`（Reflection / ABI / daScript VM）完成，明确留待后续波次。

## 1. 环境与复现命令

| 工具 | 实测版本 |
| --- | --- |
| MinGW C++ | `g++.EXE (GCC) 15.1.0` (`F:\w64devkit\bin\g++.exe`) |
| Emscripten C++ | `emcc 3.1.41 (71634e036d20209a5d81c2b2171e145b44de1e12)` (`F:\emsdk`) |
| Native Clang | 未安装（`where.exe clang++` 未找到；仅存在 Emscripten 内部 wasm LLVM） |
| CMake / Ninja | `cmake version 3.27.0-rc4` / `Ninja 1.13.1` |
| Node / Python | `Node v26.8.1` / `Python 3.11.0` |

所有 C++ 源码（`sanitizer_probe.cpp`、`scene_property.cpp`、`lifecycle_stress.cpp`）均遵守 ADR-0012 零 STL 约束，以 `-std=c++20 -Wall -Wextra -Werror -fno-rtti -fno-exceptions` 编译；链接图均扫描确认无窗口、GPU、UI、脚本库。

```powershell
# 一键复现 FUZZ-01 / FUZZ-02 / FUZZ-03（双端 + 实活 Emscripten UBSan & ASan）
python tests/runtime/verify.py --output "C:\AA\.temp\NovaEngine\TASK-002-05\fuzz-20261215"

# 文档与 ADR-0012 检查
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

仓外归档清单（`C:\AA\.temp\NovaEngine\TASK-002-05\fuzz-20261215\`）：
- `fuzz01_selfcheck.json`、`fuzz01_selfcheck/commands.log`
- `build_native/`、`build_wasm/`、`build_wasm_undefined/`、`build_wasm_address/`（含各目标 `.map` 链接图）
- `saved_seeds.json`、`minimized_fault.ops`、`fuzz02_runs/commands.log`、`fuzz03_runs/commands.log`
- `summary.json`

---

## 2. FUZZ-01：检测器自检（Sanitizer Self-Check）

独立编译并运行 `tests/runtime/sanitizer_probe.cpp`（绝不链接进回归测试体），对每个目标工具链与检测器分别验证：
1. 注入已知缺陷样本（ASan：`malloc(sizeof(int))` 后越界写 `values[argc]`；UBSan：`INT32_MAX + argc` 有符号溢出）必须非零退出且输出对应检测器诊断；
2. 干净对照样本（`-DNOVA_CHECK_CLEAN`）必须在同一检测器下返回退出码 `0`；
3. 缺失运行库的检测器明确标记为 `UNAVAILABLE` 并保留真实链接器报错，**严禁报 0 错误**。

| 目标工具链 | 检测器 | 状态 | 缺陷样本退出码 | 对照样本退出码 | 实测诊断 / 链接器原文 |
| --- | --- | --- | ---: | ---: | --- |
| MinGW x64 (`g++ 15.1.0`) | UBSan (`-fsanitize=undefined`) | **UNAVAILABLE** | N/A | N/A | `F:\w64devkit\bin/ld.exe: cannot find -lubsan: No such file or directory` |
| MinGW x64 (`g++ 15.1.0`) | ASan (`-fsanitize=address`) | **UNAVAILABLE** | N/A | N/A | `F:\w64devkit\bin/ld.exe: cannot find -lasan: No such file or directory` |
| Emscripten wasm32 (`em++ 3.1.41` + Node) | UBSan (`-fsanitize=undefined`) | **LIVE** | `1` | `0` | `sanitizer_probe.cpp:16:39: runtime error: signed integer overflow: 2147483647 + 1 cannot be represented in type 'int'` |
| Emscripten wasm32 (`em++ 3.1.41` + Node) | ASan (`-fsanitize=address`) | **LIVE** | `1` | `0` | `==42==ERROR: AddressSanitizer: heap-buffer-overflow on address 0x138007b4 ...` |

说明：因本机 `w64devkit` 未附带 `libasan` / `libubsan` 且未安装原生 Windows Clang，本机 Native x64 保留完整 `-O2 -Wall -Wextra -Werror` 构建与回归结果；同时在通过 `FUZZ-01` 自检确认 **LIVE** 的 Emscripten wasm32 上，使用真实 `-fsanitize=undefined -fno-sanitize-recover=all` 与 `-fsanitize=address -fno-sanitize-recover=all`（附加 `-Wno-limited-postlink-optimizations`）完整编译并运行了 `scene_property` 与 `lifecycle_stress` 全部用例。

---

## 3. FUZZ-02：随机增删 / 组件 / 层级模糊测试与种子缩减

可执行目标：`scene_property`（`tests/runtime/scene_property.cpp`）。
覆盖行为：4 个并发世界槽（初始代次 `0x100000001`，高于 32 位）、`Spawn`、`Destroy`、重复 `Destroy` 幂等合并、级联销毁、`Commit`、`ComponentPool<ExtraComponent>` 的 `Add` / `Remove` / 工厂失败原子性 / `Borrow` 期间地址稳定与延迟冲刷、`SetLocal`、`SetParent`（含自环与多跳祖先环注入）、`ReparentKeepWorld`（含奇异矩阵 `SingularMatrix` 保护）、过期句柄与 32 位截断 `WorldKey` 探测、跨世界句柄拒绝、世界销毁与槽位复用（含旧 `Completion` 拒绝）、`ReadSnapshot` 排序与字段一致性校验。每步均对照独立扁平参考 Oracle 检查存活集合、组件值、双向兄弟链表、深度、无环与世界矩阵，并附带负例边界自检（24 位最大代次封存、未退场组件槽位保护、延迟提交环预检原子回滚）。

### 3.1 多目标 / 多检测器运行结果（> 50,000 ops / seed）

| 构建配置 | Seed (`stream`) | 操作数 | 权威状态指纹 (`FNV-1a64`) | 环拒绝 | 奇异矩阵拒绝 | 过期/截断句柄拒绝 | 跨世界拒绝 | 重复销毁合并 | 世界复用 | 级联销毁 | 分配/释放 | 耗时 |
| --- | --- | ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `native` (MinGW x64) | `0x2026121500020501` (`54`) | 52,000 | `b405e7151aaae9ff` | 3,994 | 1,081 | 4,402 | 978 | 3,142 | 513 | 997 | `5152 / 5152` | 0.27 s |
| `wasm` (Node wasm32) | `0x2026121500020501` (`54`) | 52,000 | `b405e7151aaae9ff` | 3,994 | 1,081 | 4,402 | 978 | 3,142 | 513 | 997 | `5152 / 5152` | 0.70 s |
| `wasm_undefined` (UBSan) | `0x2026121500020501` (`54`) | 52,000 | `b405e7151aaae9ff` | 3,994 | 1,081 | 4,402 | 978 | 3,142 | 513 | 997 | `5152 / 5152` | 0.83 s |
| `wasm_address` (ASan) | `0x2026121500020501` (`54`) | 52,000 | `b405e7151aaae9ff` | 3,994 | 1,081 | 4,402 | 978 | 3,142 | 513 | 997 | `5152 / 5152` | 2.08 s |
| `native` (MinGW x64) | `0xDEADBEEF13370002` (`77`) | 52,000 | `5f798b53ffc67bea` | 3,900 | 1,115 | 4,500 | 949 | 3,138 | 527 | 963 | `5291 / 5291` | 0.19 s |
| `wasm` (Node wasm32) | `0xDEADBEEF13370002` (`77`) | 52,000 | `5f798b53ffc67bea` | 3,900 | 1,115 | 4,500 | 949 | 3,138 | 527 | 963 | `5291 / 5291` | 0.52 s |

结论：两端及实活 UBSan / ASan 构建在 52,000 步下产生**逐位一致的状态指纹**，零 Oracle 偏差，零未定义行为或内存错误，堆分配/释放严格配平（0 泄漏）。

### 3.2 种子保存与 Delta-Debugging（ddmin）缩减自检

使用 `--self-test-reducer` 注入多步合成故障（实体同时满足 `depth >= 2` 且挂有 `ExtraComponent`：`SYNTHETIC_FAULT:depth>=2_with_extra`），验证 `MinimizeSequence` 将原始失败前缀缩减至最小可重放序列，并将结果写入 `minimized_fault.ops` 后在 4 个配置的全新进程中通过 `--replay-stdin --inject-fault` 重放：

| 阶段 / 配置 | 结果 |
| --- | --- |
| 缩减器 (`native` & `wasm`) | 首次触发步 `149`（前缀 `150` 步）→ 缩减为 **`12` 步**（266 次评估），两端产出完全一致（SHA-256 `be023ee8f8aaa99c61fa9841b41a44c98b3c1b30d3a62a9c19fae5859101acbd`） |
| 独立重放 (`native`, `wasm`, `wasm_undefined`, `wasm_address`) | 全部在全新进程以 12 步输入精确复现 `failed=1 step=11 reason=SYNTHETIC_FAULT:depth>=2_with_extra fingerprint=4dcc5488c1fa113c` |

（开发自测阶段该缩减器亦真实将测试夹具 `DoProbeStale` 的一次 76 步逻辑错误自动缩减为 5 步最小序列，协助即时定位并修复。）

---

## 4. FUZZ-03：队列满载保护与插件生命周期故障注入

可执行目标：`lifecycle_stress`（`tests/runtime/lifecycle_stress.cpp`）。
使用包裹 Foundation `HeapAllocator` + `MemoryAccounting` 的 `TrackedAllocator`（`IAllocator` 实现，按 `SceneWorlds` 与 `KernelPlugins` 域分级计量并支持确定性第 N 次分配 OOM 注入）覆盖以下压力与故障路径：
1. **`DeferredQueue` 满载 + 零丢失保留 + 重试**：200 轮循环，每轮填满队列容量上限 32 条混合 `Destroy`/`DeferParent` 命令，注入 16 条溢出写入（累计 3,200 次 `OutOfCapacity` 拒绝），逐条比对确认先前 32 条命令位级无损且溢出销毁目标未被标记 `Pending`，提交后全部 32 条生效并立即追加 8 条重试批次提交成功（累计提交 8,000 条命令）。
2. **`EventQueue` 满载 + 排序保留 + `Timeline` 溢出停步**：50 轮 64 项逆序填满 + 溢出拒绝（累计 401 次 `OutOfCapacity` 拒绝，含 `Timeline::Emit` 步内溢出停步不发布）。
3. **`EngineApp` / `EffectScope` / `ServiceRegistry` / `控制事件计数插件` 故障注入与卸载守卫**：200 轮反复创建 → 中途 `Build` 失败（134 次，覆盖中间与末插件失败）或 `CancelStartup`（66 次）→ 验证 `EffectScope` 严格 LIFO 逆序清理、零残留服务/副作用/堆载荷 → 清除故障重试 `Initialize()` 成功 → 验证运行期 `ServiceRegistry` 锁死查找 → 模拟 3 个并发在途回调 `TryEnter` 期间 `Shutdown()` 拒卸并关闭入口 → 逐个 `Leave()` 后最终 `Shutdown()` 完成且重复 `Shutdown()` 幂等（200 次守卫验证）。
4. **模块图错误、作用域满载、OOM 与跨销毁快照引用计数**：验证缺依赖/环/重名模块拒绝（3 例）、`EffectScope(4)` 满载保护与 LIFO 释放、5 次确定性 OOM 注入与 `MemoryAccounting` 无递归诊断记录，以及多副本 `SnapshotReader` 跨越 `WorldManager::Stop` 仅在最终读者退场时归零释放。

| 构建配置 | 延迟队列轮次 / 溢出拒绝 | 事件溢出拒绝 | 生命周期轮次 / 卸载守卫 | 世界域分配/释放 | 插件域分配/释放 | 峰值活跃字节 | 结束活跃/保留字节 | 耗时 |
| --- | --- | ---: | --- | ---: | ---: | ---: | ---: | ---: |
| `native` (MinGW x64) | `200` / `3,200` | 401 | `200` / `200` | `815 / 815` | `2,477 / 2,477` | 107,532 B | **`0` / `0`** | 0.17 s |
| `wasm` (Node wasm32) | `200` / `3,200` | 401 | `200` / `200` | `815 / 815` | `2,477 / 2,477` | 107,324 B | **`0` / `0`** | 0.52 s |
| `wasm_undefined` (UBSan) | `200` / `3,200` | 401 | `200` / `200` | `815 / 815` | `2,477 / 2,477` | 107,324 B | **`0` / `0`** | 0.61 s |
| `wasm_address` (ASan) | `200` / `3,200` | 401 | `200` / `200` | `815 / 815` | `2,477 / 2,477` | 107,324 B | **`0` / `0`** | 1.17 s |

所有 4 组构建均满足：`ActiveCount == 0`、`ActiveBytes == 0`、`InvalidDeallocs == 0`、`CrossContextDeallocs == 0`、`MemoryAccounting::Global().activeBytes == 0`、`reservedBytes == 0`、`pendingFreeBytes == 0`、实活插件实例与载荷计数 `0`。

---

## 5. 缺口与后续工作

1. **Windows Native ASan/UBSan 缺口**：本机 `w64devkit` (`g++ 15.1.0`) 缺少 `libasan`/`libubsan`，且未安装原生 Clang；已通过 Emscripten 3.1.41 + Node 的实活 ASan 与 UBSan 全量覆盖 `FUZZ-02` 与 `FUZZ-03` 全部代码路径。若后续环境补装带 sanitizer 运行库的 Windows Clang/LLVM，可直接复用 `tests/runtime/CMakeLists.txt` 的 `-DNOVA_SANITIZER=address|undefined` 补跑原生端。
2. **`FUZZ-04` 待前置**：`FUZZ-04`（脚本与核心交叉回放、1K/10K/20K/50K 四档规模与两种遍历、脚本故障恢复后指纹一致）等待 `TASK-002-03` 合入后再展开 Wave 2。

## 6. FUZZ-04

2026-12-15 · TASK-002-05 / PRD-006 / FR-002-05 / TEST-002-05。第 5 节第 2 项的等待条件已解除。父仓库基线为 `339b0396f23a4b65b6634369a35c7524168d9f9b`，GameEngine 工作树原有文件均按未跟踪内容保留。新增 `script_core_replay.cpp` 和 `verify_fuzz04.py`。现有运行时 CMake、FUZZ-01..03 和引擎文件保持原样。

### 6.1 复现与边界

在 GameEngine 下执行以下命令，前三个验证入口及 Python 单测均退出 0。旧驱动使用独立输出目录，避免覆盖前批数据。

```powershell
python -B tests/runtime/verify_fuzz04.py
python -B tests/runtime/verify.py --output C:/AA/.temp/NovaEngine/TASK-002-05/fuzz04-20261215/wave1
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

- 环境为 Windows x64 / Intel Core i7-9700K、MinGW GCC 15.1.0、Emscripten 3.1.41、Node 26.8.1、Python 3.11.0、CMake 3.27.0-rc4、Ninja 1.13.1。构建与日志根目录为 `C:/AA/.temp/NovaEngine/TASK-002-05/fuzz04-20261215/`。
- 驱动在该目录生成 CMake 项目钩子，经根工程装配真实目标。校验 daScript 干净提交 `886801f9d006a878deb83de86f73f02545459338`，逐份核对 TASK-001-01/run-20261215 的 full、uriparser 与本轮副本的 SHA-256，哈希取自脚本套件。通过 `compile_commands.json` 和 `replay.map` 复核。回放消费者使用 C++20、-O2、-Wall、-Wextra、-Werror、-fno-exceptions、-fno-rtti、-ffp-contract=off，无供应商头路径。仅复用既有的私有解释器桥和计时桥，Wasm 链接启用原生 EH。
- `scripts/check_docs.py` 扫描自有源码，未报告 STL 违规。额外用 nm / llvm-nm 检查回放消费者对象，`consumer-nm.log` 未出现 std 或 das 命名空间符号。Python 单测通过 43/43。旧驱动的 native、wasm、wasm_undefined、wasm_address 全通过。MinGW 仍缺少原生 ASan 和 UBSan 库。FUZZ-04 为双端 Release 实测，既有检测器结果只覆盖各自测试集。

### 6.2 交叉回放和故障恢复

同一个可执行文件分别用 baseline、recovery 两个进程回放。每次建立两个世界，世界代次从 2³² + 7 开始，第二个世界先停止再复用。两个世界首个实体的局部句柄相同，拒绝跨世界挂载和截断世界键。以种子 `0xf042026` 倒序录入 24 条输入，经 RecordReplay / LoadReplay 还原，两个 Timeline 各执行 24 步。每 4 步创建并销毁一个临时实体，检查槽位代次、层级切换、组件池和事件消费。daScript 以类型化信号更新同世界的第二个实例，其结果经 C99 Mock 累加后回写首个实体的场景属性，供下一步读取。

每步使用小端定宽编码，依次包含版本、两个带长度的 scene::Canonical 快照、三份带实体 UUID、程序版本、类型和稳定字段 ID 的脚本快照、订阅关系及按 UUID 排序的外部组件值和脏计数。每份脚本快照均执行 Capture → Restore → Capture。地址、原生填充与临时 WorldKey 不参与权威比较。C++ 计算 FNV-1a64，Python 逐步独立复算并逐字节比较四条轨迹，再对每步快照和完整串接轨迹计算 SHA-256。

| 校验项 | Windows A / Windows B / Node A / Node B |
| --- | --- |
| 相同轨迹 | 24/24 步完整字节一致，四次运行合计核对 96 个快照 |
| 最终 FNV-1a64 | `46d1a4180bc55992` |
| 最终规范快照 SHA-256（1,139 字节） | `feb46169253d8f1664ea685389b561ea4f1133e1ff855153c032dee4064d152f` |
| 全部 24 步串接 SHA-256 | `9183822d639e8769549ca4603ca9428d4f1dc48dfa6a5d93a6b23ec61c899e70` |
| 释放 | 每个回放与计时进程的 Foundation 活跃分配数、活跃字节、无效释放、跨域释放均为 0。回放退出时 C99 Mock 宿主分配数也为 0 |

仅 B 在第 4 步有效命令前触发 `res://cross.das` 第 9 行 panic。脚本已经写入候选分数和调用计数，返回 InvalidState 后两者均未发布。第 9 步在 L1 候选的第二个实例绑定处拒绝发布。两次注入前后完整快照逐字节一致，两个原实例与程序地址保持不变，信号连接数为 1。随后原程序在当步和后续每步均正常执行，实际信号派发次数每步为 1。

| tick | 四次回放共同的 FNV-1a64，按步序排列 |
| --- | --- |
| 1–4 | `a916583449836ffe` · `0544778abb3703d1` · `0156a8c11c9fb628` · `279b7699b9cb3143` |
| 5–8 | `7a7472b337cefb4a` · `a96c67476ad391af` · `ab857d838f34fbac` · `2cc41db1b81d5398` |
| 9–12 | `f823aada9ea87fdc` · `484fa043cf6fb878` · `d7b7e1f7c79b6f91` · `a1334e24966cd045` |
| 13–16 | `32850b7ae0badab9` · `775117ae4cd77493` · `c3665ac5c969a463` · `876d45a0494f0126` |
| 17–20 | `27de8b290773137b` · `2d2cfd7ac5c6895b` · `90d2a9408dbe706c` · `e96e30b578c66f24` |
| 21–24 | `82d936ad41bd112a` · `2c625cd76161900a` · `0a69de5df1228442` · `46d1a4180bc55992` |

### 6.3 四档规模与两种遍历

每行初值为索引 i，每步增加 3 并记一次脏计数。复用 MeasureE02 的 gen2 解释器入口。单体模式每步 N 次脚本入口和实体查找，批量模式每步一次脚本入口，在每段首行借用连续组件区间，末行立即释放。两种模式都从脚本调用宿主 N 次。每段最多 256 行，各有自己的 EntityRegistry 和 ComponentPool，规模为合计行数。

每模式热身 8 步，之后轮换先后次序，各测 9 组，每组 8 步。表中为各组平均每步耗时的中位数，单位 μs/步。驱动从原始数据复算中位数。每组都检查返回和、访问顺序、逐行数值、脏计数及借用释放。计时不包含建池、编译和结果核对。

| 行数 | 段数 | Windows 单体 | Windows 批量 | Node 单体 | Node 批量 | 160 步后值总和 | 脏计数 |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 1,000 | 4 | 28.425 | 7.237 | 85.575 | 24.688 | 979,500 | 160,000 |
| 10,000 | 40 | 291.212 | 75.637 | 736.225 | 210.562 | 54,795,000 | 1,600,000 |
| 20,000 | 79 | 586.800 | 152.125 | 1554.300 | 420.238 | 209,590,000 | 3,200,000 |
| 50,000 | 196 | 1428.738 | 381.613 | 3956.488 | 1040.963 | 1,273,975,000 | 8,000,000 |

输出根目录的 `summary.json` 汇总工具版本、归档哈希、指纹和计时。两个平台的 `native/` 与 `wasm/` 分别保存 `baseline.log`、`recovery.log`、`*-ticks.json`、`*-final.bin` 和四份 `bench-*.log`。这些数据覆盖无头模拟和解释器调度，未测浏览器、移动真机、渲染、AOT 或完整游戏帧。分配检查只统计所接入的引擎分配器和 Mock 宿主。
