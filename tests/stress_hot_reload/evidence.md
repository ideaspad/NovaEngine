# 50 轮连续真实 daScript 0.6.6 热重载耐力压测证据（`tests/stress_hot_reload/`）

2026-12-15 · 工作目录 `C:/AA/tools/GameEngine` · 父仓库基线 `339b0396f23a4b65b6634369a35c7524168d9f9b`。覆盖 [脚本规范](../../docs/scripting.md)、[ADR-0012](../../docs/adr/0012-stl-boundary.md)、[Foundation 证据](../../engine/foundation/evidence.md)、[Reflection 证据](../../engine/reflection/evidence.md)、[Reload 证据](../reload/evidence.md) 与 [真实 daScript 热重载证据](../reload_dascript/evidence.md)。

- **写入范围**：严格限定在新建目录 `tests/stress_hot_reload/`（`test_stress_hot_reload.cpp`、`verify.py`、`evidence.md` 与 `scripts/` 下 7 份真实 `.das` 源码），零改动目录外任何文件。
- **仓外临时构建与日志**：`C:/AA/.temp/NovaEngine/e2e-suite-7/`（支持任意仓外 `--output` 目录；含 `summary.json`、`em-cache/` 及 `verified/{native,wasm}/` 下的构建树、链接图、符号审计、导入审计与可执行产物）。

---

## 1. 复现命令与工具链环境

在 `C:/AA/tools/GameEngine` 下用 PowerShell 执行：

```powershell
$env:NOVA_TOOLCHAIN_ROOT = 'C:/AA/.temp/NovaEngine/TASK-008-03/toolchain'
$env:PYTHONDONTWRITEBYTECODE = '1'
python -B tests/stress_hot_reload/verify.py --output C:/AA/.temp/NovaEngine/e2e-suite-7
python -B scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

| 组件 | 实测版本 / 锁定值 |
| --- | --- |
| daScript 源码与解释器库 | `0.6.6`（锁定提交 `886801f9d006a878deb83de86f73f02545459338`，干净工作树） |
| Native x64 编译器 | `g++.exe (GCC) 15.1.0`（w64devkit） |
| WASM32 编译器与宿主 | `emcc 3.1.41-git (71634e036d20209a5d81c2b2171e145b44de1e12)` / `Node v26.8.1` |
| 构建与校验工具 | Python `3.11.0`、CMake `3.27.0-rc4`、Ninja `1.13.2` |

复用经 SHA-256 校验的锁定解释器静态库（来源 `C:/AA/.temp/NovaEngine/TASK-001-01/run-20261215/{native,wasm}/`）：

| 目标 | `libnova_das_full.a` SHA-256 | `libnova_das_uriparser.a` SHA-256 |
| --- | --- | --- |
| Native x64 | `9f58b0aa230544f76783d785028f517a81024e2f588b46e6fa1d947ad5f4532d` | `09eb6bc590f647324045f80ea50fe87c9f6b91ef7514b9ed671a36cae1da32c5` |
| Emscripten wasm32 | `ae0d42e0dc89a4f06f9d61da326a9bc157e00927211d67573283be79bf0f1bd8` | `79c8bd77b5ec105eaa5ff23e5e7b5d438412b3d7183a814ad164632003a6474e` |

---

## 2. 端到端串联架构与 50 轮压测闭环

本套件无任何 Mock 绕过，真实链接并端到端串联四个子系统：
1. **Foundation**（`engine/foundation`）：自定义零 STL `TrackingAllocator` 封装 `HeapAllocator` 与 `MemoryAccounting`，实时追踪全局峰值、每轮周期水印 `W_c`（cycle peak active bytes）及退出零泄漏。
2. **Reflection**（`engine/reflection`）：预检阶段在 `ClassDB` 注册 `PlayerV1`、`PlayerV2`、`PlayerV3` 类型元数据，通过 `BuildStateSchemaFromType` 导出权威 `StateSchema`，与真实 daScript `describe()` 导出的布局逐字段核对类型、稳定 ID 与默认值。
3. **Scripting Reload**（`engine/scripting/reload`）：使用真实 `DependencyGraph`（预检缺失依赖与环依赖拒载，运行期维护 2 程序闭包 `kPlayer=11 -> kPeer=22`）、`ReloadSession`（4 活跃实例、2 活跃事件回调、显式 `CallLease` 排空、Tick 边界提交与旧回调撤销）与 `MigrateState`。
4. **daScript 0.6.6 Reload Bridge**（`engine/modules/dascript/reload/dascript_reload.cpp` + `libnova_das_full.a`）：通过 `TrackedDaScriptFactory` 包装真实 `DaScriptReloadFactory`，精确计数每个 `DaScriptReloadProgram`（对应 1 个真实 `das::Context`）的创建、活跃峰值与销毁。

### 2.1 三版本 Schema 演进链与固定宽周期戳

每轮 `cycle = 1..50` 将 7 份 `.das` 模板首行固定宽注释 `// cycle=000` 原地替换为 `// cycle=%03u`，保证每轮真实编译全新唯一源码且字节长度恒定：

| 剧本 | 文件 | 持久字段布局（含 64 位低 32 位同值碰撞 `7`） | 触发语义 / 预期结果 |
| --- | --- | --- | --- |
| V1 | [v1.das](scripts/v1.das) | `score(7:Int64=0)`, `shield(13:Bool=true)` | `click`: `score += delta*10`，`delta>1` 翻转 `shield`，`delta<0` 脏写后 `panic("v1 rollback panic")` |
| V2 | [v2.das](scripts/v2.das) | `bonus(4294967303:Int64=5)`, `score(7:Int64=0)`, `shield(13:Bool=true)` | `v1->v2` 重排偏移、保留 8 项、新增 4 项 `bonus=5`；`click`: `score += delta*20+bonus`, `bonus+=1`，`delta<0` 触发 `v2 rollback panic` |
| V3 | [v3.das](scripts/v3.das) | `combo(8589934599:Int64=3)`, `turbo(29:Bool=false)`, `score(7:Int64=0)` | `v2->v3` 保留 4 项 `score`、新增 8 项 (`combo`/`turbo`)、显式丢弃 8 项 (`bonus`/`shield` 并校验 `droppedIds`)；`delta<0` 触发 `v3 rollback panic` |
| 语法错误 | [syntax_err.das](scripts/syntax_err.das) | 缺右操作数表达式 | `ReloadPhase::Prepare` 报 `CompileFailed`（含 `syntax_err.das:<line>` 非零行号），整批撤回 |
| 类型冲突 | [type_err.das](scripts/type_err.das) | 将 `score(7)` 由 `Int64` 改为 `Bool` | 在第 2 程序 `kPeer` 迁移阶段报 `IncompatibleContent`（`from=Int64 to=Bool`），撤回第 1 程序已暂存状态 |
| 签名错误 | [wrong_sig.das](scripts/wrong_sig.das) | `click(delta:int)` 缺 `var ReloadState` | 在第 2 程序 `ReloadPhase::Binding` 报 `IncompatibleContent`，整批撤回 |
| 策略违规 | [policy_err.das](scripts/policy_err.das) | 声明可变全局 `var forbidden_global` | 被 `CodeOfPolicies::no_global_variables` 拦截于 `ReloadPhase::Prepare`，整批撤回 |

### 2.2 50 轮耐力压测操作统计（Native x64 与 wasm32 完全一致）

| 压测维度 | 50 轮累计次数 | 校验内容 |
| --- | ---: | --- |
| 完整轮次（`v1 -> v2 -> v3 -> v1`） | 50 | 每轮完整经历 3 次双程序热更提交 + 全套异常注入回滚 |
| 真实多程序 Schema 迁移提交（`CommitPrepared`） | 150 | 版本 `1 -> 151`，Tick `0 -> 200`，旧回调撤销 `300` 次、活跃回调恒为 `2` |
| 语法错误编译回滚（`syntax_err.das`，奇偶交替目标） | 50 | `CompileFailed` + 路径/非零行号诊断，活跃版本与状态 0 变化 |
| 类型冲突迁移回滚（`type_err.das`，第 2 程序失败） | 50 | `IncompatibleContent` + `fieldId=7` + `from=Int64 to=Bool`，整批撤回 |
| 签名绑定失败回滚（`wrong_sig.das`） | 26 | 覆盖第 1、50 轮及所有偶数轮，`ReloadPhase::Binding` 整批撤回 |
| 策略护栏违规回滚（`policy_err.das`） | 26 | 覆盖第 1、50 轮及所有奇数轮，`no_global_variables` 拦截撤回 |
| 候选显式取消回滚（`CancelPrepared`） | 11 | 覆盖第 1、50 轮及每 5 轮，活跃 Context `2 -> 4 -> 2` 且旧版继续执行 |
| 运行期 Panic 事务回滚与 Context 重启恢复（V1/V2/V3 各 50 次） | 150 | 脏写草稿丢弃、`m_context->restart()` 恢复后下一有效调用精确通过 |
| 在途 `CallLease` 排空拒载 / Tick 边界拒载 | 50 / 100 | 覆盖 `InFlightCalls()==1`、待提交态阻塞写、`BeginTick` 中途与过期 Tick 号拒载 |
| 真实 `DaScriptReloadProgram` / `das::Context` 生命周期 | 创建 `501` / 销毁 `501` | 每轮稳态恒为 `2`、暂存峰值恒为 `4`、退出活跃 `0`、泄漏 **`0`** |

---

## 3. 双端实跑结果、有界峰值（`W50 <= W1`）与确定性一致

剔除平台指标行 `METRIC` 后的全部 9 行确定性输出在 Windows x64 与 Emscripten wasm32 上 **100% 逐字节一致**（规范输出 SHA-256：`b09610ebcb949441a2fd3743f5ec0ac8d7e4ca077519716ab6ba4bc41fd43792`；50 轮全状态累积 SHA-256：`d5aa30a7574aef4d6d058a6ebad203e8ea3f126ac28787b09cb2501493d2515a`）：

```text
PASS PRECHECK classdb_parity=3 graph_negatives=2
PASS CYCLE_CHECKPOINT c=1 ver=4 tick=4 scores=94,45,78,33 ctx_live=2 ctx_peak=4 w_le_w1=1 steady_eq=1
PASS CYCLE_CHECKPOINT c=10 ver=31 tick=40 scores=850,275,600,330 ctx_live=2 ctx_peak=4 w_le_w1=1 steady_eq=1
PASS CYCLE_CHECKPOINT c=25 ver=76 tick=100 scores=2110,650,1470,825 ctx_live=2 ctx_peak=4 w_le_w1=1 steady_eq=1
PASS CYCLE_CHECKPOINT c=50 ver=151 tick=200 scores=4210,1275,2920,1650 ctx_live=2 ctx_peak=4 w_le_w1=1 steady_eq=1
PASS TORTURE_50 cycles=50 commits=150 syntax_rb=50 type_rb=50 sig_rb=26 policy_rb=26 cancel_rb=11 panic_rb=150 drain_rej=50 tick_rej=100
PASS DIGEST sha256=d5aa30a7574aef4d6d058a6ebad203e8ea3f126ac28787b09cb2501493d2515a
PASS BOUNDED_PEAK w50_le_w1=1 max_le_w1=1 steady_eq=1 peak_live_ctx=4 created_ctx=501 destroyed_ctx=501 end_live_ctx=0 leaked_ctx=0
SUMMARY checks=4240 active=0 bytes=0 leaked_ctx=0 clean=1
```

| 指标 | Windows x64（MinGW GCC 15.1.0） | Emscripten wasm32（3.1.41 / Node 26.8.1） | 判定 |
| --- | ---: | ---: | :---: |
| 断言检查总数（`checks`） | `4,240` | `4,240` | PASS |
| 50 轮累积状态 SHA-256 | `d5aa30a7...93d2515a` | `d5aa30a7...93d2515a` | 逐位一致 |
| Cycle 1 峰值水印 `W1`（Foundation active bytes） | `8,548 B` | `8,068 B` | 基线 |
| Cycle 50 峰值水印 `W50`（Foundation active bytes） | `8,548 B` | `8,068 B` | **`W50 == W1` (`W50 <= W1`)** |
| 全 50 轮最大峰值 `Wmax` | `8,548 B` | `8,068 B` | **`Wmax == W1` (`Wmax <= W1`)** |
| 每轮末稳态字节 `steady_bytes`（Cycle 1..50 恒等） | `4,228 B` | `3,796 B` | 0 漂移 |
| 全局峰值 `global_peak_bytes`（含 Phase 0 3 程序预检） | `9,273 B` | `8,625 B` | 有界 |
| WASM 线性内存（`W1` / `W50` / `Wmax`） | N/A | `33,554,432 / 33,554,432 / 33,554,432 B` | **32 MiB 零扩容** |
| 真实 `das::Context`（创建 / 销毁 / 峰值 / 泄漏） | `501 / 501 / 4 / 0` | `501 / 501 / 4 / 0` | **0 泄漏** |
| 退出 Foundation 活跃分配数 / 字节 / 非法释放 | `0 / 0 / 0` | `0 / 0 / 0` | **0 泄漏** |
| 50 轮实跑耗时 | `1,301.459 ms` | `1,844.910 ms` | PASS |
| 产物二进制 SHA-256 | `91bd5538...d078a936`（`stress_hot_reload.exe`） | `92118dae...56effe77`（`stress_hot_reload.wasm`） | 已记录 |

注：Native x64 与 wasm32 指针字长不同（64 位 vs 32 位），故 Foundation 原始字节水印（`8,548 B` vs `8,068 B`）按目标 ABI 合理差异；两端均严格满足 `W50 == W1 == Wmax` 且 WASM 线性内存全程保持初始 `32 MiB` 零增长（说明 daScript 内部第三方 C++ 堆同样无泄漏累积）。

---

## 4. ADR-0012、链接图与仓库门禁审计

| 审计项 | 结果 | 实测证据 |
| --- | :---: | --- |
| ADR-0012 自有 C++ 零 STL 扫描 + 反例自检 | PASS | `test_stress_hot_reload.cpp` 通过 `scripts/check_docs.py::cpp_violations` 与严格 `\bstd\s*::` / `#include <daScript/` / `\bdas::` 扫描；反例注入 `#include <vector>` 与 `std::string` 均被检出 |
| 公共头独立编译（`dascript_reload.hpp`） | PASS | 双端以 `-std=c++20 -O2 -Wall -Wextra -Werror -fno-rtti -fno-exceptions -ffp-contract=off -H -fsyntax-only` 通过，零 `dascript-886801f9` / `daScript/ast/` 传递泄露 |
| 消费者与核心归档符号纯度（`nm -C` / `llvm-nm -C`） | PASS | `consumer.o` 与 `core/libnova_script_reload.a` 零 `das::` 与禁用 `std::` 容器符号 |
| 真实解释器链接图核验（`stress_hot_reload.map`） | PASS | 双端链接图均包含 `libnova_das_full.a`、`compileDaScript`、`libnova_script_reload.a` 与 `bridge.o` |
| 二进制导入表 | PASS | Native PE (`pei-x86-64`) 仅导入 `dbghelp.dll`、`KERNEL32.dll`、`msvcrt.dll`、`SHELL32.dll`（无 `libstdc++` DLL 依赖）；WASM 仅标准运行库导入 |
| 源码完整性前后哈希校验 | PASS | 验证前后 `engine/scripting/reload/`、`engine/modules/dascript/reload/`、`tests/stress_hot_reload/` 全部文件 SHA-256 零变动 |
| 全仓文档与脚本回归 | PASS | `python -B scripts/check_docs.py` 与 `python -B -m unittest discover -s scripts -p "test_*.py"` 全部退出 0 |

---

## 5. 适用边界说明

- 本套件验证桌面 Windows x64（MinGW GCC 15.1.0）与 Node wasm32（Emscripten 3.1.41）开发态解释器下的单线程事务热重载耐力、三版本 Schema 迁移、四类回滚与 Context/内存有界性；未覆盖发布态 Standalone AOT/Nano、文件监听或多工作线程并发热更。
- 第三方 `daScript 0.6.6` 内部堆由供应商运行库管理，不经过 Foundation `HeapAllocator`；本套件通过 `TrackingAllocator` + `MemoryAccounting` 精确约束 Foundation 水印 `W50 <= W1`、通过 `TrackedReloadProgram` 精确验证 `501/501` 真实 `das::Context` 零泄漏，并在 wasm32 下辅以线性内存（全程 `33,554,432 B` 零扩容）交叉佐证第三方堆无泄漏。
