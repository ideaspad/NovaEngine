# CORE-02 任务证据记录：组合键与消费顺序（C14-01）

遵循[证据模板](../../docs/templates/EVIDENCE.md)、[核心研发验收矩阵 · CORE-02](../../docs/engineering/CORE_ACCEPTANCE.md#core-02) 与[研发交付与验收标准](../../docs/engineering/DEFINITION_OF_DONE.md)。

> **总体裁决**：**FAIL（核心缺陷在基线 `bc8b5af` 上已独立复现）/ SOURCE-WRITE BLOCKED（源码修改受旧版 `Review` 认领 `high20-lead: C14-1220-ui` 阻塞）**。
>
> 现有回归 `engine/input/verify.py`（12 组 / 1,581 检查 / 0 泄漏）与 `nova_runtime_2d_input_transaction`（PASS / 0 泄漏）在 `bc8b5af` 上全部通过，但均未覆盖 CORE-02 的 5 项关键边界。仓外零 STL C++20 独立复现程序 `repro_core02.cpp`（连接真实 `nova_input` + `nova_runtime_2d`）在 19 项细分检查中取得 **11 PASS / 8 FAIL（0 内存泄漏）**，确证以下实测缺陷：
> 1. **场景 (a) 失败（误触发）**：同一步 `A↓ A↑ B↓` 误触发 Chord `A+B`（`InputRouter+EvaluateFrame` 与 `InputSystem2D` 均实测 `chordMatches=1`，预期 `0`），原因是 `InputSequenceMatcher::EvaluateFrame` 仅按 `ActionSnapshot::{held, justPressed}` 判定 Chord，完全忽略 `ActionFrame::Edges()` 的步内先后顺序。
> 2. **事件时间戳缺失（场景 a 补充）**：`Edge` 未携带原始事件时间戳，`EvaluateFrame` 将步内全部按下压平为同一个 `timestampNs`，导致同一步间隔 11 ms（`A↓@1ms`, `B↓@12ms`）击穿 `maxStepGapNs = 5ms` 门限（实测 `matches=1`，预期 `0`）。
> 3. **场景 (c) 失败（`consumeOnTrigger` 对低优先级接收者无效）**：`consumeOnTrigger` 在整个 C++ 源码中仅在 `input_router.cpp:3431` 用于控制单个 Sequence 槽自身的后缀重叠；Chord 路径完全未读取该字段，Sequence 路径按注册槽位而非优先级遍历，且 `InputSystem2D::CommitStep` 在 `EvaluateFrame` 之前写入 `ActionInputBuffer`。实测高优先级 Chord/Sequence 开启 `consumeOnTrigger=true` 后，低优先级 Chord、低优先级 Sequence 与 `ActionInputBuffer` 仍全部触发/保留（与 `false` 行为完全一致）。
> 4. **场景 (b) 有条件通过（依赖错误路径）**：同一步 `A↓ B↓ A↑` 触发 Chord `A+B` 恰好 1 次且下一空闲步不重发（PASS），但其 `ActionSnapshot` 与 `A↓ A↑ B↓` 逐字节完全一致，仅因忽略 `Edges()` 才碰巧命中；修复 (a) 时必须改由 `Edges()` 重放并回归 (b)。
> 5. **场景 (d) 分层结果**：`InputSystem2D` 与 `Runtime2DApp`（PostUpdate 故障注入回滚）通过，回滚再提交不重发；但直调 `InputRouter` + `InputSequenceMatcher` 缺少快照/回滚契约，候选期评估后回滚重试会重复触发（`attempt1=1 seq=1` -> `retry=1 seq=2`）。另确认 `Runtime2DApp` 仅暴露 `const InputSystem2D* Input() const` 且 `ProjectConfig` 无 `combos` 字段，正式宿主无法通过公开入口注册组合键，且 `CommitStep` 在 `StepWorld` 之后评估组合键导致脚本桥存在 1 步延迟。
> 6. **场景 (e) 分层结果**：`InputSystem2D::OnFocusLost` 与 `Runtime2DApp::OnFocusLost` 完整清除卡键、缓冲与残余组合态（PASS）；但直调 `InputRouter::OnFocusLost` + `InputSequenceMatcher::EvaluateFrame` 时，`EvaluateFrame` 跳过 `EdgeKind::Cancel` 边沿，导致失焦前的 Sequence 前缀残留并在后续单按 `B↓` 时误触发（实测 `staleSeqHits=1`，预期 `0`）。

---

## 任务与预登记

| 项目 | 记录内容 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) **领域 14（Input）**；主责工作包 [C14-01](../../specs/009-industrial/work.md) / [CORE-02](../../specs/core-work.md)；关联子项 [INPUT-01..05, ROUTE-01..04](../../specs/004-m3/work.md)、[C22-03](../../specs/009-industrial/work.md)；需求 [PRD-003, PRD-006](../../docs/product/PRD.md)、`FR-004-01`、`TEST-004-01`；模块规格 [docs/input.md](../../docs/input.md)；前次记录 [engine/input/evidence.md](../../engine/input/evidence.md) |
| 验收范围 | **交付物**：本只读验收与缺陷复现证据报告 `reports/core/CORE-02.md`（认领者 `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`，写集仅限本文件）。**正式消费者**：`engine/runtime_2d`（`InputSystem2D`、`Runtime2DApp`、`runtime_script_world.cpp`）及 `engine/input` 公共入口（`InputRouter`、`InputSequenceMatcher`、`ActionInputBuffer`）。**目标等级**：领域 14 L3 工程核心验收复核。**适用目标与构建档**：Emscripten wasm32 Release（Node.js 运行器，严格 `-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off`）及 `NullDevice` 无头运行时。**排除范围**：源码修复（受旧版 `Review` 认领 `high20-lead: C14-1220-ui` 阻塞，严禁修改 `engine/input/input_router.cpp`、`engine/input/input_router.hpp`、`engine/input/tests/test_input.cpp`、`engine/runtime_2d/tests/test_input_transaction.cpp`）、原生桌面/移动真机键鼠触屏硬件、浏览器真实 GPU 渲染。 |
| 预期 | (a) 同一步 `A↓ A↑ B↓` 绝不触发 Chord `A+B`（`chordMatches == 0`），而同一步顺序 Sequence `A -> B` 应触发 1 次；同一步两键按下实际间隔超出 `maxStepGapNs` 应不触发。<br>(b) 同一步 `A↓ B↓ A↑` 触发 Chord `A+B` 恰好 1 次（`step1 == 1`），后续空闲步不再触发（`step2 == 0`）。<br>(c) `consumeOnTrigger` 切换 `true` / `false` 应明确改变低优先级接收者（低优先级 Chord/Sequence、`ActionInputBuffer` / 下游动作消费者）的接收结果：`true` 消费成员动作、屏蔽低优先级接收者；`false` 允许透传触发。<br>(d) 固定步回滚（`RollbackStep` / `PostUpdate` 故障注入）后重试并提交，组合键与动作仅触发 1 次，不重发、不漏发。<br>(e) `OnFocusLost` 必须立即清除按住键位、缓冲项与未完成组合/锁存状态，失焦后单按后续键不误触发旧 Sequence，重新按键无需先收 `KeyUp` 即可响应。<br>**允许误差**：精确计数与布尔判定（误差为 0），堆分配器退出时 `ActiveBytes == 0`、`ActiveCount == 0`、`InvalidDeallocationCount == 0`。 |
| 输入 | **现有套件**：`engine/input/tests/test_input.cpp`（12 组 / 1,581 检查）、`engine/input/tests/purity_probe.cpp`、`engine/runtime_2d/tests/test_input_transaction.cpp`。<br>**仓外独立零 STL 复现程序**：`%TEMP%\nova-core-02\repro_core02.cpp`（SHA-256：`647CEB76FDE44ED4B07C2A1AFAD209F9E7596A44686F55CCDB39831ECE05951D`）。<br>**固定输入与步长**：`ActionDef {A=10, B=11, C=12}` 映射 `{KeyJ, KeyK, KeyL}`，固定步长 `stepDurationNs = 16,666,667 ns`（60 Hz），确定性微秒事件时间戳（无随机种子，起始快照空状态）。 |

---

## 阻塞声明（Legacy Claim Blocker）

开始前执行 `python -B scripts/agent_claims.py list --legacy` 确认以下与 CORE-02 修复直接相关的源码与测试文件均处于 `high20-lead` 的 2026-12-21 `Review` 遗留认领中：

- `high20-lead` / `C14-1220-ui`（`Review`）：
  - `engine/input/input_router.cpp`
  - `engine/input/input_router.hpp`
  - `engine/input/tests/test_input.cpp`
  - `engine/runtime_2d/tests/test_input_transaction.cpp`
- `high20-lead` / `C14-1220-config`、`C14-1220-contract`（相关 `engine/runtime_2d/input_system_2d.cpp` 路径）

依据 `AGENTS.md` 与任务指令，本轮**未修改上述任何文件**，全部验证与 C++20 复现程序均在仓外 `%TEMP%\nova-core-02` 构建并运行，待集成负责人完成旧认领交接后即可按文末修复方案落地代码与回归用例。

---

## 运行与复测

### 轮次汇总

| 项目 | Run 1：`engine/input/verify.py` | Run 2：`nova_runtime_2d_input_transaction` | Run 3：独立零 STL C++20 `repro_core02` | Run 4：文档与脚本门禁 |
| --- | --- | --- | --- | --- |
| **身份** | 2026-12-24 / `core02-r1-input` / `core-02`（`7ec40b9c-a2ca-406b-9d93-fde2418fe34c`） | 2026-12-24 / `core02-r2-r2d-tx` / `core-02` | 2026-12-24 / `core02-r3-repro` / `core-02` | 2026-12-24 / `core02-r4-docs` / `core-02` |
| **构建** | 基线 `bc8b5aff6146ce979e1d876dfb49daa336a5bbb1`（0 源码改动）；Emscripten 3.1.56（`57b21b8fdcbe3ebb523178b79465254668eab408`）、CMake 4.5.1、Ninja 1.13.2、Node v26.13.0；选项 `-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off`；制品 `nova_input_tests.wasm`（SHA-256 `24AD3354E1C04135DCAFB45620BCABA5FE8429F016DE1C383D6DDFC3C1D54636`） | 同基线 `bc8b5af`；仓外 CMake 封装 `%TEMP%\nova-core-02\harness\CMakeLists.txt`，`NOVA_RUNTIME_2D_ENABLE_UI=ON`（RmlUi `58c75153`）、`NOVA_RUNTIME_2D_ENABLE_DASCRIPT=OFF`、`NOVA_RUNTIME_2D_ENABLE_AI_PROBE=OFF`；注：基线 `runtime_project_textures.cpp:949` 在 emsdk 3.1.56 下存在既有 `-Wunused-but-set-variable`，仅对 `nova_runtime_2d` 放宽该项警告转错；制品 `nova_runtime_2d_input_transaction.wasm`（SHA-256 `BEE6A36879272C9251F152379D6D86A7293D12816D6DBA248018ADAC586A9411`） | 同基线 `bc8b5af` 与 `harness_build`；`repro_core02.cpp` 自身保持严格 `-std=c++20 -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off`（0 告警抑制），链接真实 `nova_runtime_2d` + `nova_input`；源码 SHA-256 `647CEB76FDE44ED4B07C2A1AFAD209F9E7596A44686F55CCDB39831ECE05951D`，制品 `repro_core02.wasm`（SHA-256 `734D260C17BF371A1A4333129C46D61CDC0F06C229A0B457FA93D7B9BD41DC0D`）；`llvm-nm -C repro_core02.cpp.o` 与源码正则核查 STL 命中均 = 0 | Python 3.14.6，仓库根目录离线检查（无构建制品） |
| **环境** | Windows 开发机，离线执行，仓外目录 `%TEMP%\nova-core-02\input_verify`，无头 Node.js v26.13.0，预建 `C:\Users\admin\.nova_toolchains\emsdk\cache` | 同左，仓外目录 `%TEMP%\nova-core-02\harness_build`，`NullDevice` 无头 RHI | 同左，仓外目录 `%TEMP%\nova-core-02\harness_build`，`NullDevice` 无头 RHI | 同左，纯 Python 3.14.6 标准库 |
| **执行** | `python -B engine/input/verify.py --abi wasm --output "$env:TEMP\nova-core-02\input_verify"` -> **退出码 0**；`NOVA_INPUT_TESTS groups=12 checks=1581 leaks=0`，`NOVA_INPUT_PURITY ok`，`PASS headers=5 targets=2 abis=wasm groups=12`，轨迹指纹 `b14a8d5e85510038` | `cmake --build "$env:TEMP\nova-core-02\harness_build" --target nova_runtime_2d_input_transaction` + `node "...\bin\nova_runtime_2d_input_transaction.js"` -> **退出码 0**；末行 `C14 Runtime2D rollback, late input, pointer identity and Wave 10 input integration PASS`，0 泄漏 | `cmake --build "$env:TEMP\nova-core-02\harness_build" --target repro_core02` + `node "...\repro_core02.js"` -> **退出码 1**（按预期复现缺陷）；`SUMMARY: passed=11 failed=8 leaks=0` | `python -B scripts/check_docs.py` -> **退出码 0**（211 docs, 7 PRDs, 32 ADRs, 7 specs, 45 reqs, 45 scenarios, 45 tasks, 12 exps, 461 units）；`python -B -m unittest discover -s scripts -p "test_*.py"` -> **退出码 0**（122/122 OK, 38.881s） |
| **原始材料** | `%TEMP%\nova-core-02\input_verify\wasm_nova_input_tests.log`、`wasm_nova_input_purity_probe.log`、`wasm_input_symbols.log`、`wasm_nova_input_tests_imports.log` | `%TEMP%\nova-core-02\harness_build\bin\nova_runtime_2d_input_transaction.js` 与运行日志 | `%TEMP%\nova-core-02\repro_core02.cpp`、`%TEMP%\nova-core-02\harness_build\repro_core02.js` 与完整输出（详见下节） | 标准输出记录见上行 |

---

## CORE-02 五大场景实测对照与最小反例

### 场景实测总表（`core02-r3-repro`）

| 场景与检查 ID | 入口层 | 固定输入与条件 | 预期 | 实测输出 | 判定 |
| --- | --- | --- | --- | --- | :---: |
| **(a1)** `CORE-02-a1-router-chord` | `InputRouter` + `InputSequenceMatcher::EvaluateFrame` | 同一步 `A↓(1ms) A↑(2ms) B↓(3ms)`，注册 Chord `A+B`（`1001`, gap=50ms） | `chordMatches == 0` | `edges=[Press(10,seq=2), Release(10,seq=3), Press(11,seq=4)]`，**`chordMatches=1`** | **失败** |
| **(a1 对照)** `CORE-02-a1-router-seq-contrast` | `InputRouter` + `InputSequenceMatcher::EvaluateFrame` | 同上帧，注册 Sequence `A->B`（`1002`） | `seqMatches == 1` | `seqMatches=1`（`comboId=1002`） | **通过** |
| **(a2)** `CORE-02-a2-inputsystem2d-chord` | `InputSystem2D` | 同一步 `A↓(1ms) A↑(2ms) B↓(3ms)`，注册 Chord `A+B`（`2001`） | `chordMatches == 0` | **`chordMatches=1, hasMatch=1`** | **失败** |
| **(a3)** `CORE-02-a3-intra-step-timestamp-gap` | `InputRouter` + `InputSequenceMatcher::EvaluateFrame` | 同一步 `A↓(1ms) B↓(12ms)`（实际间隔 11 ms），Chord `maxStepGapNs=5ms` | `matches == 0` | **`matches=1`**（步内事件均被赋步时间戳 `16,666,667 ns`，差值=0） | **失败** |
| **(b1)** `CORE-02-b1-router-chord-once` | `InputRouter` + `InputSequenceMatcher::EvaluateFrame` | 同一步 `A↓(1ms) B↓(2ms) A↑(3ms)`，随后空闲步 2（B 仍按住） | `step1 == 1, step2 == 0` | `edges=[Press(10,seq=2), Press(11,seq=3), Release(10,seq=4)]`，`step1=1, step2_idle=0`（注：`ActionSnapshot` 与 a1 逐字节一致） | **通过**（有前提） |
| **(b2)** `CORE-02-b2-inputsystem2d-chord-once` | `InputSystem2D` | 同上 | `step1 == 1, step2 == 0` | `step1=1, has=1, step2_idle=0` | **通过**（有前提） |
| **(c1-on)** `CORE-02-c1-chord-consume-true` | `InputRouter` + `InputSequenceMatcher::EvaluateFrame` | 注册低优先 Chord `3002`(p=10)、低优先 Sequence `3003`(p=5)、高优先 Chord `3001`(p=30, **`consumeOnTrigger=true`**)；输入 `A↓ B↓` | 仅 `3001` 触发（`total==1`, `lowChord==0`, `lowSeq==0`） | **`totalMatches=3, topId=3001, lowChordFired=1, lowSeqFired=1`** | **失败** |
| **(c1-off)** `CORE-02-c1-chord-consume-false` | 同上 | 同上，将 `3001` 切为 **`consumeOnTrigger=false`** | 全部触发（`total==3`, `lowChord==1`, `lowSeq==1`） | `totalMatches=3, topId=3001, lowChordFired=1, lowSeqFired=1`（与 `true` 无差异） | **通过**（对照） |
| **(c2-on)** `CORE-02-c2-seq-consume-true` | `InputSequenceMatcher::RecordActionPress` | 低优先 Seq `3102`(p=10) + 高优先 Seq `3101`(p=30, **`consumeOnTrigger=true`**)；输入 `A`(t1) -> `B`(t2) | 仅 `3101` 触发（`total==1`, `lowSeq==0`） | **`totalMatches=2, topId=3101, lowSeqFired=1`** | **失败** |
| **(c2-off)** `CORE-02-c2-seq-consume-false` | 同上 | 同上，将 `3101` 切为 **`consumeOnTrigger=false`** | 均触发（`total==2`, `lowSeq==1`） | `totalMatches=2, topId=3101, lowSeqFired=1`（与 `true` 无差异） | **通过**（对照） |
| **(c3 现状对照)** `CORE-02-c3-seq-self-overlap-baseline` | `InputSequenceMatcher::RecordActionPress` | 自重叠 Sequence `[A, A]` 输入 `A, A, A` | 核实当前 `consumeOnTrigger` 唯一实际语义 | `consume=true:(0,1,0)`，`consume=false:(0,1,1)` | **通过**（现状基线） |
| **(c4)** `CORE-02-c4-inputsystem2d-buffer-consume` | `InputSystem2D` | Chord `3301`（`consumeOnTrigger=true`），输入 `A↓ B↓` 并提交 | Chord 命中且成员 `A`/`B` 在 `ActionInputBuffer` 中被消费（`0,0`） | **`chordHit=1, ActionInputBuffer(A)=1, (B)=1`** | **失败** |
| **(d1-chord)** `CORE-02-d1-inputsystem2d-chord-rollback` | `InputSystem2D` | `A↓ B↓ A↑` -> `BeginStep(1)` -> `RollbackStep(1)` -> `BeginStep(1)` -> `CommitStep(1)` -> 空闲步 2 | 回滚前 0 触发，提交后触发 1 次，步 2 不重发 | `open=0, afterRb=0, chordFired=1, trigSeq=1, nextIdle=0`（注：同时注册的 Seq `4002` 因缺陷 c 也伴随触发使 `commit=2`） | **通过** |
| **(d1-seq)** `CORE-02-d1-inputsystem2d-seq-rollback` | `InputSystem2D` | 步 3 `A↓ A↑`，步 4 `B↓` 经 `BeginStep`/`RollbackStep`/`BeginStep`/`CommitStep`，步 5 空闲 | 回滚前 0 触发，提交后仅 1 次，步 5 不重发 | `beforeRb=0, afterCommit=1, commitCount=1, nextIdle=0` | **通过** |
| **(d2)** `CORE-02-d2-runtime2d-rollback-no-refire` | `Runtime2DApp` + `NullDevice` | 步 2 输入 `A↓ B↓ A↑`，`postUpdatePluginHook` 注入失败 -> 回滚 -> 清故障重试 -> 步 3 释放 | 失败步 `simTick` 不变、阶段 `RollbackPendingRetry`、无缓冲泄漏；重试提交保留完整 3 条边沿且步 3 不重发 | `failOk=1, rbPhase=1, tick(fail=1,commit=2), buf(fail=0,commit=1), edges3=1, noRefireT3=1` | **通过**（注：组合键未接入 `Runtime2DApp` 公开入口） |
| **(d3)** `CORE-02-d3-direct-matcher-no-rollback-api` | `InputRouter` + `InputSequenceMatcher` | `A↓ B↓ A↑` -> `BeginStep(1)` + `EvaluateFrame` -> `RollbackStep(1)` -> `BeginStep(1)` + `EvaluateFrame` | 重试不重发或提供事务快照/恢复 | **`attempt1=1 (seq=1), retry=1 (seq=2)`**（重复触发 2 次） | **失败** |
| **(e1)** `CORE-02-e1-inputsystem2d-focus-lost` | `InputSystem2D` | 步 1 按住 `A`（启动 Seq `A->B` 并入缓冲）-> `OnFocusLost`（无 `KeyUp`）-> 步 2 验证 Cancel -> 步 3 单按 `B↓` -> 步 4 直接重按 `A↓`；另测按住 Chord `A+B` 失焦后重按 | 失焦立即清键/缓冲/组合，步 2 发 `Cancel`，步 3 不触发旧 Seq，步 4 首按 `A↓` 立即响应，Chord 失焦后可再触发 | `before(held=1,buf=1) imm(held=0,buf=0,combo=0) f2Cancel=1 staleSeq=0 freshA=1 chord(pre=1,post=1)` | **通过** |
| **(e2)** `CORE-02-e2-runtime2d-focus-lost` | `Runtime2DApp` + `NullDevice` | 按住 `A` -> `OnFocusLost` + `OnFocusGained` -> 推进 -> 无 `KeyUp` 直接重按 `A↓` | 失焦后清键清缓冲，重按 `A↓` 立即响应 | `heldBefore=1, cleared=1, freshA=1` | **通过** |
| **(e3)** `CORE-02-e3-direct-matcher-cancel-clears-seq` | `InputRouter` + `InputSequenceMatcher` | 步 1 `A↓`（Seq 进度=1）-> `router.OnFocusLost()` -> 步 2 输出 `[Cancel(act=10,seq=3)]` 经 `EvaluateFrame` -> 步 3 单按 `B↓` | `EdgeKind::Cancel` 应清除残余 Seq 进度，`staleSeqHits == 0` | **`staleSeqHits=1`**（失焦前前缀泄露至步 3 触发） | **失败** |

---

### 缺陷根因与精确代码定位

#### 缺陷 1（P0 · 场景 a）：`InputSequenceMatcher` 忽略 `ActionFrame::Edges()`，导致同一步 `A↓ A↑ B↓` 误触发 Chord `A+B`

- **代码定位**：
  - [engine/input/input_router.cpp](../../engine/input/input_router.cpp) L3616–L3690（`InputSequenceMatcher::EvaluateFrame`）与 L3510–L3586（`InputSequenceMatcher::Evaluate`），核心缺陷在 L3646–L3662：
    ```cpp
    if (found && pressed) {
        slot.memberPressNs[k] = timestampNs;
    }
    if (!found || (!held && !pressed)) {
        allActiveNow = false;
    }
    ```
- **最小反例**：
  - 输入：同一步 `Step(1)` 依次注入 `Down(A, 1000us)`、`Up(A, 2000us)`、`Down(B, 3000us)`。
  - `ActionFrame` 产出：
    - `A`: `held=0, justPressed=1, justReleased=1, buffered=1`
    - `B`: `held=1, justPressed=1, justReleased=0, buffered=1`
    - `Edges()`: `[Press(10,seq=2), Release(10,seq=3), Press(11,seq=4)]`
  - **关键观测**：`A↓ A↑ B↓` 与 `A↓ B↓ A↑` 的 `ActionSnapshot` **逐字节完全相等**，唯一区别在于 `Edges()` 的边沿先后顺序。`EvaluateFrame` 对 `ComboKind::Sequence` 已在 L3692–L3711 按 `frame.Edges()` 顺序回放，却对 `ComboKind::Chord` 仅读取 `ActionSnapshot` 汇总布尔值（`held || justPressed`），从而将非重叠的 `A↓ A↑ B↓` 误判为同时按住（实测 `chordMatches=1`，预期 `0`）。
- **影响**：快速点按 `A` 松开后在同一步内按 `B` 必误触发 `A+B` 组合技；反之修复后须以步前按住态 + 逐条重放 `frame.Edges()` 判定是否曾达到全成员同时按住，确保 `A↓ A↑ B↓` 产出 `0`、`A↓ B↓ A↑` 产出 `1`。

#### 缺陷 2（P1 · 场景 a 延伸）：`Edge` 缺失原始事件时间戳，步内 `maxStepGapNs` 失效

- **代码定位**：
  - [engine/input/input_router.hpp](../../engine/input/input_router.hpp) L21–L26：`struct Edge { ActionId action; uint64_t sequence; EdgeKind kind; };` 未保留 `RawEvent::timestampUs`（或纳秒偏移）。
  - [engine/input/input_router.cpp](../../engine/input/input_router.cpp) L3651：`slot.memberPressNs[k] = timestampNs;` 将步内所有按下统一赋值为单一步时间戳 `timestampNs`。
- **最小反例**：`A↓@1000us` + `B↓@12000us`（同一步内相隔 11 ms），Chord 配置 `maxStepGapNs = 5ms` -> 实测 `maxNs - minNs == 0 <= 5ms` 误触发（`matches=1`，预期 `0`）。在 30 Hz（33.3 ms/步）下失真进一步放大。

#### 缺陷 3（P0 · 场景 c）：`consumeOnTrigger` 对 Chord 完全失效，对 Sequence 与下游接收者均不抑制低优先级消费

- **代码定位**：
  - [engine/input/input_router.hpp](../../engine/input/input_router.hpp) L415 声明 `bool consumeOnTrigger = true;`。
  - [engine/input/input_router.cpp](../../engine/input/input_router.cpp) L3431 是全仓 C++ 代码中对 `consumeOnTrigger` 的**唯一读取点**，仅用于 `RecordActionPress` 决定当前单个 Sequence 槽触发后是否清空自身后缀进度（`slot.progress = 0u` vs 最长前后缀重叠）。
  - `ComboKind::Chord` 路径（L3515–L3580、L3630–L3690）完全未读取 `p.consumeOnTrigger`。
  - `RecordActionPress`（L3411–L3500）按 `m_slots` 注册顺序遍历，而非按 `priority` 降序裁决并屏蔽低优先级槽。
  - [engine/runtime_2d/input_system_2d.cpp](../../engine/runtime_2d/input_system_2d.cpp) L1152–L1156：`m_actionBuffer.RecordFromFrame` 先于 `m_comboMatcher.EvaluateFrame` 执行，且匹配器未返回被消费的 `ActionId` 集合，导致触发 `consumeOnTrigger=true` 的组合键后成员动作仍留在 `ActionInputBuffer` 与 `ActionFrame` 中供低优先级接收者重复消费。
- **最小反例**：
  - `CORE-02-c1-chord-consume-true`：高优先 Chord `3001`(p=30, `consumeOnTrigger=true`) 与低优先 Chord `3002`(p=10)、低优先 Sequence `3003`(p=5) 同时触发，结果与 `consumeOnTrigger=false` 完全相同（均 `totalMatches=3`）。
  - `CORE-02-c2-seq-consume-true`：高优先 Sequence `3101`(p=30, `consumeOnTrigger=true`) 与低优先 Sequence `3102`(p=10) 同时触发（`totalMatches=2`）。
  - `CORE-02-c4-inputsystem2d-buffer-consume`：`InputSystem2D` 触发 `consumeOnTrigger=true` 的 Chord `3301` 后，`HasBufferedAction(A)` 与 `HasBufferedAction(B)` 仍为 `true`。

#### 缺陷 4（P1 · 场景 d/e 独立接口与集成边界）：`InputSequenceMatcher` 缺少 `EdgeKind::Cancel` 清理与事务回滚契约，且 `Runtime2DApp` 未接入组合键公开配置

- **代码定位**：
  - [engine/input/input_router.cpp](../../engine/input/input_router.cpp) L3693–L3695：`if (edges[i].kind != EdgeKind::Press || edges[i].action == 0u) continue;` 丢弃 `EdgeKind::Cancel`。在直接调用 `InputRouter::OnFocusLost()` + `InputSequenceMatcher::EvaluateFrame()` 时，失焦产生的 `Cancel` 边沿未清理进行中的 Sequence 进度（`CORE-02-e3` 实测 `staleSeqHits=1`）。
  - [engine/input/input_router.hpp](../../engine/input/input_router.hpp) L436–L475：`InputSequenceMatcher` 未集成到 `InputRouter` 候选/回滚状态，也未提供快照/回滚接口，直接调用方在候选步评估并回滚重试时会出现重发（`CORE-02-d3` 实测 `attempt1=1 seq=1` -> `retry=1 seq=2`）或对持续按住 Chord 漏发。
  - [engine/runtime_2d/runtime_app.hpp](../../engine/runtime_2d/runtime_app.hpp) L767 与 [engine/runtime_2d/runtime2d_types.hpp](../../engine/runtime_2d/runtime2d_types.hpp) L633–L636：`Runtime2DApp` 仅返回 `const InputSystem2D* Input() const`，且 `ProjectConfig` 未暴露 `customCombos`；同时 [engine/runtime_2d/input_system_2d.cpp](../../engine/runtime_2d/input_system_2d.cpp) L1154 在 `CommitStep`（`StepWorld` 之后）才调用 `EvaluateFrame`，若后续脚本通过 [engine/runtime_2d/runtime_script_world.cpp](../../engine/runtime_2d/runtime_script_world.cpp) L672 `HasComboMatchBridgeCallback` 查询，将在 `T+1` 步才可见（1 步延迟）。

---

## 分项判定与独立复核（15 项验收检查）

按[十五项检查](../../docs/engineering/DEFINITION_OF_DONE.md)逐项记录（复用运行号 `core02-r1-input`、`core02-r2-r2d-tx`、`core02-r3-repro`、`core02-r4-docs`）：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | :---: | --- |
| **01 功能** | [CORE-02](../../docs/engineering/CORE_ACCEPTANCE.md#core-02) 场景 (a)–(e)、[docs/input.md](../../docs/input.md) §5 | `core02-r1-input`（12 组 / 1,581 通过）、`core02-r2-r2d-tx`（PASS）、`core02-r3-repro`（11 PASS / 8 FAIL：a1/a2/a3/c1-on/c2-on/c4/d3/e3 复现失败） | **失败** | 修复缺陷 1–4 需解除 `high20-lead: C14-1220-ui` 认领；由 C14-01 / CORE-02 负责人修改并复跑 `repro_core02` 与 `test_input` / `test_input_transaction` |
| **02 边界** | 步内多边沿顺序、同一步时间戳边界、消费优先级顺序、公共头隔离（5/5 独立头） | `core02-r1-input`（5/5 公共头 `-H` 隔离与直接链接 `nova_foundation;nova_camera_2d` 通过）、`core02-r3-repro`（步内边沿/时间戳/消费边界复现失败） | **失败** | 同 01，需补齐 Chord 边沿回放、事件时间戳与优先级消费裁决 |
| **03 错误** | 无效模式拒绝、非法参数/重复 ID 拒绝、容量溢出重同步 | `core02-r1-input`（`W9-C14` 模式校验与 `INPUT-02`/`C14-01` 溢出重同步全通过） | **通过** | 现有输入校验与溢出路径无回归 |
| **04 恢复** | 固定步回滚不重发、失焦清空卡键/缓冲/组合且下次操作立即生效 | `core02-r2-r2d-tx`（PASS）、`core02-r3-repro`（`d1`/`d2`/`e1`/`e2` PASS；直调 `InputSequenceMatcher` 的 `d3`/`e3` FAIL） | **失败** | `InputSystem2D`/`Runtime2DApp` 侧已通过；需补齐 `InputSequenceMatcher` 对 `EdgeKind::Cancel` 的清理及事务回滚语义 |
| **05 生命周期** | 设备连接/断连/代次、切世界清理、失焦/挂起与退出归零 | `core02-r1-input`、`core02-r2-r2d-tx`、`core02-r3-repro`（`e1`/`e2` 通过，全部退出 0 泄漏、`NullDevice liveResources == 0`） | **通过** | 切世界、模态、失焦生命周期在 `InputSystem2D` / `Runtime2DApp` 路径通过 |
| **06 内存** | `HeapAllocator` 0 泄漏、0 非法释放、零 STL（ADR-0012） | `core02-r1-input`（`leaks=0`，`libnova_input.a` 0 STL 符号）、`core02-r2-r2d-tx`（`ActiveCount==0, ActiveBytes==0`）、`core02-r3-repro`（`leaks=0`，`repro_core02.cpp.o` `llvm-nm` 0 STL 命中） | **通过** | 本轮未运行 WASM ASan/UBSan 档（见 09/13 缺口） |
| **07 并发** | 单主线程所有权与同步非重入回调契约（[docs/input.md](../../docs/input.md) §2） | `core02-r1-input`（`C14-01` 重入拦截 PASS）；`InputRouter`/`InputSequenceMatcher` 为主线程独占组件 | **N/A** | 依据：`docs/input.md` §2 规定输入路由与组合匹配在主线程串行执行，不涉多线程写并发；未覆盖跨线程宿主回调边界（待独立复核人确认） |
| **08 性能** | [docs/input.md](../../docs/input.md) §6 参考预算（200 绑定/256 事件 p95 ≤ 0.5 ms） | 本轮为功能缺陷复现，未采集组合匹配微基准分布 | **未测** | 需在修复缺陷 1–3 后于固定硬件档采集带边沿重放与优先级消费的每步耗时分布 |
| **09 跨端** | 四端（Windows/Android/iOS/Web）及原生/WASM 对照 | 本轮仅实跑 Emscripten wasm32（Node v26.13.0）无头对照；原生桌面/移动浏览器/真机未运行 | **未测** | 修复后需补充原生与 Web/移动浏览器同输入轨迹对照 |
| **10 正式集成** | `Runtime2DApp` / 脚本桥 / 项目配置正式消费组合键 | 代码核查 + `core02-r3-repro` 确证：`Runtime2DApp` 仅暴露 `const InputSystem2D*`，`ProjectConfig` 无 `combos` 字段，正式游戏无法配置组合键；`CommitStep` 晚于 `StepWorld` | **阻塞** | 关联 CORE-01 与 `high20-lead` 遗留认领（`C14-1220-ui`、`C14-1220-config`），需打通 `ProjectConfig` -> `InputSystem2D` -> 候选步组合评估 -> 脚本桥 64 位 ID |
| **11 真实制品** | 正式导出包与实机运行 | 本轮仅构建运行仓外 WASM 测试与独立复现程序，未构建导出正式游戏包 | **未测** | 依赖缺陷修复与 CORE-01 导出贯通后由正式导出链复测 |
| **12 可观测性** | 运行号关联源码修订、输入/制品 SHA-256、逐场景日志与首错定位 | `core02-r1..r4` 全部留存精确修订 `bc8b5af`、4 份 SHA-256、完整日志与逐项 `[PASS]/[FAIL]` 输出 | **通过** | 已完整记录首错与对照 |
| **13 自动化回归** | `check_docs.py`、`scripts/test_*.py`、`engine/input/verify.py`、`nova_runtime_2d_input_transaction`、`repro_core02` | `core02-r4-docs`（`check_docs.py` exit 0，`scripts` 122/122 OK）；`core02-r1-input`（exit 0）；`core02-r2-r2d-tx`（exit 0）；`core02-r3-repro`（exit 1，确证 8 项缺陷） | **失败** | 现有回归未覆盖 CORE-02 反例；待旧认领释放后将 5 类反例并入 `test_input.cpp` 与 `test_input_transaction.cpp` 并复跑三档（Release/ASan/UBSan） |
| **14 兼容** | 公共头 `input_router.hpp` / `Edge` / `InputSequenceMatcher` ABI 与消费者影响 | 已识别修复 `Edge` 时间戳与 `InputSequenceMatcher` 消费/回滚语义将影响 `engine/input` 与 `engine/runtime_2d` 消费者；本轮零修改 | **阻塞** | 按 [ADR-0030](../../docs/adr/0030-pre-release-iteration.md) 需在认领释放后同步更新 `input_router.hpp/.cpp`、`input_system_2d.cpp`、测试及 `test_action_map.py` 消费者 |
| **15 独立复核** | 由实现者以外的独立复核人核查本报告与复现结果 | 待 `@rev-core-p0` 复核 | **未测** | 负责人：`@rev-core-p0`；复测条件：按本文命令在仓外重建并核验 `repro_core02.cpp` 输出与代码行定位 |

### 独立复核记录

- 复核人：待填（`@rev-core-p0`）
- 日期：待填
- 复现命令与结论：待填

---

## 解除阻塞后的推荐修复方案（供交接）

待 `high20-lead: C14-1220-ui` 认领交接后，按以下最小契约收口全部 5 项 CORE-02 验收场景：

1. **步内边沿重放与时间戳（修复缺陷 1、2）**：
   - 在 `Edge` 增加相对事件时间戳（`uint64_t timestampUs` 或 `timestampNs`，由 `RawEvent::timestampUs` 透传），并保留步前各动作按住状态（或在 `InputSequenceMatcher` 内维护每个动作的实时 `held` 跟踪，按 `frame.Edges()` 逐条推进 `Press`/`Release`/`Cancel`）。
   - 对 `ComboKind::Chord`：在逐条重放 `frame.Edges()` 时，于每条 `Press` 边沿更新对应成员 `memberPressNs[k] = edgeTsNs` 并检查是否**此刻**所有成员均处于 `held == true` 且修饰键满足且 `maxNs - minNs <= maxStepGapNs`；在每条 `Release`/`Cancel` 边沿将对应成员置 `held = false` 并解除 `chordActive`。由此同一步 `A↓ A↑ B↓` 永不重叠（0 触发），`A↓ B↓ A↑` 恰好触发 1 次（且步内 `A↓@1ms B↓@12ms` 超 5 ms 门限不触发）。
2. **`consumeOnTrigger` 优先级消费（修复缺陷 3）**：
   - 统一按 `(priority DESC, comboId ASC)` 对候选项裁决（同一步内同一边沿位置的高优先级 Chord/Sequence 先于低优先级模式评估）。
   - 当命中且 `pattern.consumeOnTrigger == true` 时：记录该步被消费的成员 `ActionId` 掩码/列表，阻断同一事件/步内共享任一已消费成员的低优先级 Chord/Sequence 触发，并向 `InputSystem2D` 返回 `consumedActionMask` 以从 `ActionInputBuffer`（及可选下游动作分发）移除已消费按下。
   - 当 `pattern.consumeOnTrigger == false` 时：不标记消费，低优先级模式与 `ActionInputBuffer` 按原顺序继续接收。
3. **取消边沿与事务回滚（修复缺陷 4）**：
   - `InputSequenceMatcher::EvaluateFrame` 处理 `EdgeKind::Cancel`：清除关联动作的按住追踪、解除关联 Chord 锁存并重置包含该动作（或全局失焦取消）的 Sequence 进度。
   - 为 `InputSequenceMatcher` 增加零分配 `Snapshot` / `Restore`（或在 `InputSystem2D::BeginStep` 对 `m_comboMatcher` 拍快照并在 `BeginStep` 评估候选组合键、`RollbackStep` 恢复快照、`CommitStep` 发布），同时消除脚本桥 `HasComboMatch` 的 1 步延迟并保证直调与 `Runtime2DApp` 路径回滚重试均不重发。
   - 在 `test_input.cpp` 与 `test_input_transaction.cpp` 固化上述 (a)–(e) 全部正反例作为长期回归。
