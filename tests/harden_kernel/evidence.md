# Kernel Module DAG 与生命周期加固回归验证证据（`tests/harden_kernel/`）

## 2026-12-16 TASK-009-08 / C04-01 内核阶段、PostUpdate 最终确认点与整数守恒计量

按 [docs/kernel.md](../../docs/kernel.md)「04 实施决定」§3.1–3.4 与 [docs/runtime-2d.md](../../docs/runtime-2d.md)「22 实施决定」完成 C04-01 核对与加固，严格写入 `engine/kernel/core/` 与 `tests/harden_kernel/`，保留 `fix-kernel-t09`（`kTicksPerSecond = 1.44e14` 整数累加器、失败后置扣账、`m_wasPaused` + `m_lifecycleRevision` 恢复守卫）且零破坏既有 ABI、零 STL（ADR-0012）、无 `w64devkit`（ADR-0021）。

- **改动点**：
  1. `engine/kernel/core/kernel.hpp` / `kernel.cpp`：
     - 修复固定步内触发 `Shutdown()` 时 `m_tick` 误递增缺陷（`!m_frameError.IsOk() || !Published()` 均回退 `m_tick = prevTick` 且不扣累加器）；
     - 新增唯一、作用域托管的 `PluginContext::RegisterFixedStepCommit(onCommit, onRollback)`：所有 `First` / `FixedUpdate` / `PostUpdate` 回调全部无错返回且仍 `Published()` 后、在内核完成 `m_tick` 与累加器扣账后调用无分配不可失败 `onCommit(committedTick)`（内部忽略 `AbortFrame`）；若任一回调（含后继插件的 `PostUpdate`）调用 `AbortFrame` 或 `Shutdown`，在回退 `m_tick` 后调用 `onRollback(committedTick, failedStage, firstError)`；
     - 新增整数精度丢弃账目（`m_droppedWholeSeconds` / `m_droppedSubSecondTicks`）与只读查询 `FixedStepTicks()`、`PendingBacklogTicks()`、`PendingBacklogSeconds()`、`LastFrameReport()`（`FrameReport` 暴露首错阶段、尝试步号、错误码、提交前缀与整数守恒分项），修正累加器与步号溢出前的状态保护；
     - `ServiceRegistry::RegisterRaw` 与 `PluginContext::Register` 先校验 `EffectScope::HasSpace()` 再分配，确保满 16 槽拒载零堆分配；`ModuleGraph::Add` 同时校验名称与稳定 ID。
  2. `tests/harden_kernel/harden_kernel.cpp` / `verify.py`：
     - 扩展 `SUITE_MID_INIT_ROLLBACK`（81 组）覆盖每插件注册服务后、阶段后、事件后分别失败的逆序清理与同实例重启；强化 `SUITE_CONTRACT_GUARDS` 验证中段 `Shutdown()` 不推进 `CurrentTick()`；
     - 新增 `SUITE_FIXED_STEP_ACCOUNTING`（7 组）：`h=10ms, L=95ms, maxSubSteps=4, d=120ms -> 4步 / 丢弃75ms / 余5ms / +5ms->1步` 整数守恒、300ms 抖动 60Hz 精确 18 步、30/60/120 Hz 逐步轨迹一致、3 步第 1/2/3 步首错（`First`/`FixedUpdate`/`PostUpdate`/后继插件 `PostUpdate`）与 `Tick(0)` 消化、截断+中段失败、`Render` 失败保留已提交前缀、`Shutdown()` 回退、暂停清余量与后台恢复首帧零推进零丢弃、`StepFixedTicks(7)` 忽略子步上限且不借用实时余量、热路径 0 堆分配及满作用域零分配拒载。
- **剥离 `w64devkit/bin` 的隔离实测结果**（`EM_CACHE` 与 `--output` 位于仓外 `C:/AA/.temp/NovaEngine/c04-kernel/`，`emcc 3.1.41` + `Node v26.8.1` + `Python 3.11.0`）：
  - `python -B tests/harden_kernel/verify.py --output C:/AA/.temp/NovaEngine/c04-kernel/harden_kernel`：**PASS**；
  - `wasm`（Release `-O2`）、`wasm_undefined`（UBSan LIVE）、`wasm_address`（ASan LIVE）三档全部 **10,852 checks / 0 failures / 0 leaks**，`allocs=11,306/11,306`，`injected_ooms=41`，200 轮重载峰值 `38,050 B / 37,506 B`，三档指纹逐位一致 `overall_hash=4c1c56f69c8d5f36`（`fixed_step_hash=ec43116d5399c6d5`），`kernel.hpp` 独立编译通过（0 告警）。

## 2026-12-15 阶段屏障修订范围与迁移

按 `docs/kernel.md` §3.3 和 `docs/scene.md` §4，原有 `RegisterStageSystem` 签名及同阶段排序保留，
既有 FixedUpdate 回调按决策阶段处理。依赖结构提交、层级刷新或模拟结果的回调须迁移至
`RegisterFixedSystem` 并明确阶段。装配时检查唯一结构提交点和后继阶段的前置依赖。
该接口是内部 C++ 装配契约，阶段条目新增字段，调用者和内核需一起重编。无跨动态库 ABI 兼容承诺。
测试只验证声明阶段的执行次序和回滚，不推断未声明的回调内部读写行为。

本次在 SevenStage 用例中补入逆序注册、极值优先级、逐次缺失前序、重复结构提交、非法阶段、
同一实例重试和连续两步。输出根目录为 `C:/AA/.temp/NovaEngine/fix1215/kernel`。
在 MinGW x64 GCC 15.1.0 下执行下列命令，`fast/native.log` 记录 8,710 项检查、0 失败、
0 泄漏、200 轮重装，摘要 `1262650dc4bedc32`。

```powershell
$out = "C:/AA/.temp/NovaEngine/fix1215/kernel/fast"
cmake -G Ninja -S tests/harden_kernel -B $out -DCMAKE_CXX_COMPILER=g++ -DCMAKE_BUILD_TYPE=Release
cmake --build $out --target harden_kernel -j 3
& "$out/harden_kernel.exe"
```

固定步采用通用阶段 Decision → PrepareCommands → Motion → StructuralCommit → Hierarchy →
GatherInputs → Simulate → ApplyResults。隔离工具链下重建通用阶段版，Node wasm32 Release
输出 `wasm/wasm.log`，同为 8,710 项检查、0 失败、0 泄漏、200 轮重装，全部五组摘要与原生相同。

```powershell
$tc = "C:/AA/.temp/NovaEngine/TASK-008-03/toolchain"
$env:EM_CONFIG = "$tc/emsdk/.emscripten"
$env:PATH = "$tc/emsdk/install/emscripten;$tc;$tc/w64devkit/bin;$env:PATH"
$out = "C:/AA/.temp/NovaEngine/fix1215/kernel/wasm"
emcmake cmake -G Ninja -S tests/harden_kernel -B $out -DCMAKE_BUILD_TYPE=Release
cmake --build $out --target harden_kernel -j 3
node "$out/harden_kernel.js"
```

完整 `verify.py` 初次执行在 F 盘 Emscripten ASan 探针遇到缺少 `bits/alltypes.h`，
MinGW 缺少 ASan 和 UBSan 库。下文前一批次的消毒器与符号审计结果不用于本次变更。

2026-12-15 · 对应 [微内核与基础库规范](../../docs/kernel.md)、[C++ 编码规范](../../docs/engineering/CPP_STYLE.md) 与 [ADR-0012](../../docs/adr/0012-stl-boundary.md)。父仓库基线 `339b0396f23a4b65b6634369a35c7524168d9f9b`。仅新建 `tests/harden_kernel/` 5 文件，零改动 `engine/kernel/`、`engine/foundation/`、`engine/platform/` 及任何目录外源码；临时构建、链接图与汇总 JSON 均位于仓外 `C:/AA/.temp/NovaEngine/unit-harden-5/`。

## 1. 复现命令与工具链环境

在 `c:/AA/tools/GameEngine` 下执行：

```powershell
python -B tests/harden_kernel/verify.py --output C:/AA/.temp/NovaEngine/unit-harden-5
```

| 工具 | 实测版本 |
| --- | --- |
| MinGW C++ | `g++.EXE (GCC) 15.1.0` (`F:\w64devkit\bin\g++.exe`) |
| Emscripten C++ | `emcc 3.1.41 (71634e036d20209a5d81c2b2171e145b44de1e12)` (`F:\emsdk`) |
| CMake / Ninja | `cmake version 3.27.0-rc4` / `Ninja 1.13.1` |
| Node / Python | `Node v26.8.1` / `Python 3.11.0` |

## 2. Sanitizer 探测器自检（ASan / UBSan）

`verify.py` 先编译并运行 [sanitizer_probe.cpp](sanitizer_probe.cpp)（缺陷样本 vs `-DNOVA_CHECK_CLEAN` 干净对照）：

| 目标工具链 | 检测器 | 状态 | 缺陷样本退出码 | 对照样本退出码 | 实测诊断 / 链接器原文 |
| --- | --- | --- | ---: | ---: | --- |
| MinGW x64 (`g++ 15.1.0`) | UBSan (`-fsanitize=undefined`) | **UNAVAILABLE** | N/A | N/A | `F:/w64devkit/bin/ld.exe: cannot find -lubsan: No such file or directory` |
| MinGW x64 (`g++ 15.1.0`) | ASan (`-fsanitize=address`) | **UNAVAILABLE** | N/A | N/A | `F:/w64devkit/bin/ld.exe: cannot find -lasan: No such file or directory` |
| Emscripten wasm32 (`em++ 3.1.41` + Node) | UBSan (`-fsanitize=undefined`) | **LIVE** | `1` | `0` | `sanitizer_probe.cpp:12:29: runtime error: signed integer overflow: 2147483647 + 1 cannot be represented in type 'int'` |
| Emscripten wasm32 (`em++ 3.1.41` + Node) | ASan (`-fsanitize=address`) | **LIVE** | `1` | `0` | `==42==ERROR: AddressSanitizer: heap-buffer-overflow on address 0x13800ba0 ...` |

## 3. 四目标实跑与跨端指纹一致性

四套配置均对 `nova_foundation`、`nova_platform_core`、`nova_jobs`、`nova_kernel` 与 [harden_kernel.cpp](harden_kernel.cpp) 施加一致的编译/检测选项并全量运行：

| 构建配置 | 检查数 (`checks`) | 失败数 | 泄漏 | 分配 / 释放 | 注入 OOM | 200× 重载峰值 (`W1 / W2`) | `overall_hash` | 耗时 |
| --- | ---: | ---: | ---: | ---: | ---: | --- | --- | ---: |
| `native` (MinGW x64 `-O2`) | 8,677 | **0** | **0** | `10,284 / 10,284` | 41 | `51,882 B / 51,338 B` | `400266689227fde4` | 0.34 s |
| `wasm` (Emscripten wasm32 `-O2`) | 8,677 | **0** | **0** | `10,284 / 10,284` | 41 | `36,722 B / 36,178 B` | `400266689227fde4` | 0.94 s |
| `wasm_undefined` (wasm32 UBSan) | 8,677 | **0** | **0** | `10,284 / 10,284` | 41 | `36,722 B / 36,178 B` | `400266689227fde4` | 1.86 s |
| `wasm_address` (wasm32 ASan) | 8,677 | **0** | **0** | `10,284 / 10,284` | 41 | `36,722 B / 36,178 B` | `400266689227fde4` | 3.03 s |

全部 5 组子套件与汇总 FNV-1a64 指纹四端**逐位一致**（`active_count=0`、`active_bytes=0`、`invalid_deallocs=0`、`cross_deallocs=0`、`MemoryAccounting` 域及全局归零）：

- `SUITE_DAG_TOPOLOGY`: `cases=26`, `hash=78e7c5bbd1516525`
- `SUITE_DAG_MALFORMED`: `cases=6`, `hash=2f91211ac28f6b05`
- `SUITE_MID_INIT_ROLLBACK`: `cases=65`, `hash=e3b1b80b35d97a9c`
- `SUITE_CONTRACT_GUARDS`: `cases=5`, `hash=ff888f0cfa898607`
- `SUITE_RELOAD_200X`: `cycles=200`, `hash=7047060e94c38805`

## 4. 加固覆盖矩阵

1. **`SUITE_DAG_TOPOLOGY`（菱形 DAG 与精准逆序销毁）**：
   - 全遍历菱形依赖图 `A <- {B, C} <- D` 的全部 `4! = 24` 种注册排列，断言拓扑序满足依赖约束且同层并列节点严格按注册序打破平局（`B` 与 `C` 先注册者先 `Build`）；
   - 验证 `Shutdown()` 严格按 `Build()` 逆序执行、每个插件 `Shutdown()` 之后立即按 LIFO 逆序执行其 `EffectScope` 清理回调，且在每个插件 `Shutdown()` 期间：其依赖服务仍可解析、依赖它的上游消费者服务已被先行注销；
   - 覆盖 16 节点多层交叉菱形 DAG 与 `jobs::kMaxNodes = 32` 满额边界（第 33 个插件返回 `OutOfCapacity` 且不破坏已注册 32 节点图）。
2. **`SUITE_DAG_MALFORMED`（畸形输入、环诊断与状态门禁）**：
   - 自环（`Self -> Self`）、含上游根与先注册下游阻塞链（`BlockedLeaf -> BlockedTail -> C1 <-> C2`）的 2 节点环、以及含合法菱形与下游扇出的 3 节点环：全部返回 `CyclicDependency`、零插件被 `Build()`，且 `Diagnostic()` 严格输出闭环（`names[0] == names[size-1]`）而不误报上游或下游阻塞节点；
   - 缺失依赖（返回 `MissingDependency` 及 `[Consumer, GhostModule]` 诊断）、重名（`AlreadyExists`）、空指针/空名/内嵌 NUL/非法 UTF-8 描述符（`InvalidArgument`）、缺失宿主 5 项必填服务之一（`MissingDependency`）、非法 `EngineConfig`（`fixedDeltaSeconds`/`maxFrameDelta`/`maxSubSteps` 及 NaN/Inf）与运行期 `AddPlugin`/`Inject`/`Initialize`（`InvalidState`）及 `Tick(NaN/±Inf)` 拒载。
3. **`SUITE_MID_INIT_ROLLBACK`（全节点全阶段中段初始化回滚，65 组用例）**：
   - 8 节点多菱形 DAG（`P0..P7`）在每个节点 `k=0..7` 分别注入 5 类故障（注册前失败、注册服务后中段失败、全部注册后失败、`ctx.CancelStartup()` 取消、`EffectScope` 16 槽满载溢出），共计 `40` 组故障用例；
   - 外加确定性 `TrackedAllocator::ArmFailAfter(0..24)` 逐次分配 OOM 注入（`25` 组，完整覆盖每插件载荷与 Stage 字符串分配，并实测全部 8 插件 `Build` 完成后 `JobSystem::Start` 分配 `Pool` 失败的逆序全回滚）；
   - 每组均验证：失败节点未触发 `Shutdown()`（`JobSystem::Start` 失败则全部 8 节点逆序 `Shutdown()`）、失败节点自身已登记副作用先于前序插件 `Shutdown()` 按 LIFO 清理、已构建前序插件严格逆序 `Shutdown()` + 清理、未构建后续节点零调用、回滚后 `Emit`/`StepFixedTicks` 零残留触发、`ActiveCount/ActiveBytes` 归零、清故障后**同 `EngineApp` 实例重试 `Initialize()` 立即成功**。
4. **`SUITE_CONTRACT_GUARDS`（服务代际、Stage 调度与停机借用闸门）**：
   - `ServiceRegistry` 代际保护（旧 `EffectScope` 析构绝不误删同类型重注册的新代际服务）、满作用域事务回滚（不残留孤立服务项）、`LockForRuntime()`/`UnlockForShutdown()` 门禁与 `EffectScope` 重入 `DisposeAll()` 及析构中 `Track()` 拒绝；
   - 7 个 `Stage` 乱序/负序/同序稳定排序、`headless=true` 跳过 `Extract`/`Render`、`Tick` 尖峰截断与 `maxSubSteps` 丢弃积压统计、`Paused` 暂停抑制、64 槽 Stage 与 ControlEvent 满载拒载回滚；
   - `Token()` 单调代次、旧代次拒入、5 并发 `TryEnter`/`Leave` 停机闸门延迟卸载、帧内 `Stage::First` 触发 `Shutdown()` 与 `Emit()` 回调内触发 `Shutdown()` 均安全截断后续回调并延迟至最后 `Leave()` 后干净卸载。
5. **`SUITE_RELOAD_200X`（200 次完整重载零泄漏与峰值收敛）**：
   - 100 次全新 `EngineApp` 创建/随机置换注册/运行/停机销毁 + 100 次同 `EngineApp` 重复 `Initialize`/`Shutdown` 重载（每第 4 轮先注入中段失败/取消/OOM 并验证回滚再恢复）；
   - 每轮校验 `ActiveCount`/`ActiveBytes` 精准归位、零非法/跨域释放、后半程峰值内存 `peak_w2 <= peak_w1`（无内存缓增爬坡），全程 `10,284` 次分配与 `10,284` 次释放完全配平。

## 5. 零 STL、依赖隔离与仓内脚本门禁

- 源码静态扫描（`verify.py`）确认 [harden_kernel.cpp](harden_kernel.cpp) 与 [sanitizer_probe.cpp](sanitizer_probe.cpp) 零 STL 违规，仅包含白名单头与 ADR-0012 允许原语。
- `compile_commands.json` 核验四套构建均携带 `-std=c++20 -Wall -Wextra -Werror -fno-rtti -fno-exceptions -ffp-contract=off`；`links.txt` 严格限定 `harden_kernel -> nova_kernel -> nova_jobs + nova_platform_core -> nova_foundation`；四套 `.map` 链接图零窗口/GPU/渲染/音频/脚本/物理依赖；Native Release `nm -C` 确认 `libnova_kernel.a`、`libnova_jobs.a` 与 `harden_kernel.cpp.obj` 零禁用 STL 容器符号，`objdump -p` 确认 PE x64 仅导入 `kernel32.dll`/`msvcrt.dll`；WASM Release 仅导入基础内存/栈/abort/WASI fd 原语。
- 仓内门禁：`python -B -m unittest discover -s scripts -p "test_*.py"` 与 `python scripts/check_docs.py`（针对 `tests/harden_kernel/` 零违规）均已核验。

## 6. 边界与缺口说明

- **Native MinGW ASan/UBSan 缺口**：本机 `w64devkit`（`g++ 15.1.0`）未内置 `libasan`/`libubsan`，如实标记为 `UNAVAILABLE`；同一份 `nova_foundation`、`nova_platform_core`、`nova_jobs`、`nova_kernel` 与测试源码已通过 Emscripten 3.1.41 + Node 的实活 UBSan 与 ASan 全量验证（0 错误、0 泄漏）。
- **`ServiceRegistry` 内置堆**：`ServiceRegistry` 内部持有独立 `HeapAllocator m_heap`，未走宿主注入分配器；除宿主注入域 `10,284 / 10,284` 精确归零外，Emscripten ASan 实跑同时覆盖了所有底层 `malloc`/`free` 路径的零越界与零泄漏核验。
