# CORE-21 任务证据记录：实体与层级变换（Entities & Hierarchy Transforms）

参照[核心研发验收矩阵 CORE-21](../../docs/engineering/CORE_ACCEPTANCE.md#core-21)、[任务证据模板](../../docs/templates/EVIDENCE.md)、[研发交付与验收标准](../../docs/engineering/DEFINITION_OF_DONE.md)、[验证指南](../../docs/engineering/TESTING.md)与 [ADR-0012](../../docs/adr/0012-stl-boundary.md) 记录本次同版实跑、缺陷修复与复测证据。

## 任务与预登记

| 项目 | 记录内容 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) 领域 `06 Scene`；台账子项 `CORE-21`（[core-work.md](../../specs/core-work.md)）；主责原编号 `C06-01`（[009-industrial/work.md](../../specs/009-industrial/work.md) / `TASK-009-08`）；需求 `PRD-001`、`PRD-006`；模块规格 [docs/scene.md](../../docs/scene.md)（`TREE-01..04`、`WORLD-CAPACITY`、`WP04-HIERARCHY-DIRTY-DEPTH`）；前次记录 [engine/scene/evidence.md](../../engine/scene/evidence.md)、[tests/scene_stress/evidence.md](../../tests/scene_stress/evidence.md)；认领标识 `7ec40b9c-a2ca-406b-9d93-fde2418fe34c` |
| 验收范围 | **交付物**：1) 修复 [engine/scene/hierarchy/hierarchy.cpp](../../engine/scene/hierarchy/hierarchy.cpp) 中 `Hierarchy::SetParent(..., keepWorld=true)` 在局部逆乘有限但回乘 `parent->worldMatrix.Compose(local)` 溢出为非有限值（NaN/Inf）时误提交并毒化后续 `Refresh()` 的真实缺陷（严格 ADR-0012 零 STL，无 ABI/布局变更）；2) 仓外零 STL C++20 专项探针 `%TEMP%\nova-core-21\probe\probe_core21.cpp`（4 组跨目标全通）及本证据报告 `reports/core/CORE-21.md`。<br>**独占写集**：`engine/scene/hierarchy/`、`reports/core/CORE-21.md`（`tests/scene_stress/` 由遗留 `high20-lead` `C26-1221-link-columns` Review 持有，严格只读执行零修改）。<br>**正式消费者**：`nova_scene`（[world.cpp](../../engine/scene/world/world.cpp)、[world_sync.cpp](../../engine/scene/world/world_sync.cpp)、`prefab.cpp`、`snapshot/{json,binary}.cpp`）、`engine/runtime_2d/`、`nova_scene_tests`、`tests/scene_stress/`。<br>**目标等级与构建档**：领域 06 工程核心验收，覆盖 Windows x64 MSVC 19.44 Release（`/W4 /WX /GR- /EHs-c-`）与 Emscripten `wasm32` Release / ASan / UBSan（`-Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off`，Node 宿主）。<br>**排除范围**：Android/iOS 真机长稳、GPU 渲染与外部游戏发布审批（未测不外推，按 15 项检查逐条标明）。 |
| 预期 | **正常输入**：1) 单世界批量建深树（`SyncPlanner::Sync` 反序输入 1,280 实体、最大深度 `181 >= 64`）与逐步 `Spawn + SetParent + Refresh` 逐字节一致，所有节点深度与 `worldMatrix` 匹配独立根到叶参考合成；2) 保世界变换重挂（`ReparentKeepWorld`）与保局部变换重挂（`SetParent`）覆盖 64 层深子树、一般仿射（平移/旋转/非均匀缩放/切变/负行列式反射）、重挂到根及脏态重挂，矩阵精确对等。<br>**失败输入**：自挂（根/中/叶）、直接 1 跳与深层 95 跳环、15 步间接延迟成环（精准报 `position=14`）、过期/回收/越界/畸形位/跨世界句柄、非有限局部矩阵、奇异/近奇异父矩阵、`affine inverse` 溢出与 `parent * local` 回乘溢出均必须拒绝且零修改树与快照（`HierarchyComponent` 镜像、`ReadSnapshot`、`scene::Canonical` 逐字节不变）。<br>**恢复后首次操作**：拒绝失败操作并丢弃坏延迟队列后，执行合法重挂/批量同步重试，结果与无故障对照世界的逐步操作逐字节一致；退出时堆活跃计数/字节/非法释放/跨域释放全为 0，MSVC 与 WASM Release/ASan/UBSan 四目标摘要逐位一致。 |
| 输入 | 1) [tests/scene_stress/verify.py](../../tests/scene_stress/verify.py)（只读：9 用例、50K 并发实体分片、256 节点深环、1,000 步确定性指纹与 `TX-01`）；<br>2) [engine/scene/verify.py](../../engine/scene/verify.py) 与 MSVC `nova_scene_tests`（43 用例 + 16 头文件独立编译）；<br>3) 仓外零 STL C++20 探针 `%TEMP%\nova-core-21\probe\probe_core21.cpp`（SHA-256 `E986BA16E6C06BA8194F0EE734A17472BD7E3D2520B4537173B33F90ADC00494`，`check_docs.py::cpp_violations` 0 违规），含 `T1_DEEP_BATCH`、`T2_REPARENT_MODES`、`T3_REJECTIONS_ZERO_MUTATION`、`T4_RETRY_STEP_PARITY` 四组（共 `1,160,447` 断言）。 |

## 发现与修复的真实缺陷（`Hierarchy::SetParent(..., keepWorld=true)` 回乘溢出毒化树）

### 根因与最小反例

在基线 `f82b667` 的 [engine/scene/hierarchy/hierarchy.cpp](../../engine/scene/hierarchy/hierarchy.cpp#L119-L159) 中，`Hierarchy::SetParent(child, parent, keepWorld=true)` 在计算 `local = inverse.Compose(node.worldMatrix)` 后仅校验 `Finite(local)`，未校验回乘 `parent->worldMatrix.Compose(local)` 是否有限：

- **最小反例**（`T3_REJECTIONS_ZERO_MUTATION`）：
  - `extremeP.local = Transform2D(1e20f, 1e20f, 0.0f, 0.0f, 1e-18f, 0.0f)`（有限、`det = 100.0f > 1e-12f`，`TryInverse` 成功得到有限逆矩阵 `[[1e-20, -1e18, 0], [0, 1e18, 0]]`）；
  - `extremeC.local = Transform2D(1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1e20f)`（有限平移）；
  - `local = inverse.Compose(extremeC.worldMatrix)` 得 `m02 = -1e38f`、`m12 = +1e38f`，6 个分量全部有限，通过 `Finite(local)`；
- **修前实测观测**（MSVC x64 Release，退出码 `1`）：
  - `w.ReparentKeepWorld(extremeC, extremeP)` **错误返回 `Ok`**，提交了 `Detach(extremeC)`、覆写了 `extremeC.local` 与 `extremeC.parent = extremeP`；
  - 紧随其后的 `w.Refresh()` 在合成 `extremeP.worldMatrix.Compose(extremeC.local)` 时触发 `(1e20 * -1e38) + (1e20 * +1e38) = -inf + inf = NaN`，失败并返回 `ErrorCode::Overflow (25)`（日志：`DEFECT_DETECTED: ReparentKeepWorld(extremeC, extremeP) succeeded, then Refresh() returned code=25!`），整棵场景树的后续刷新被毒化。

### 修复方案（严格 ADR-0012 零 STL，无公共头/ABI 变更）

在 [engine/scene/hierarchy/hierarchy.cpp](../../engine/scene/hierarchy/hierarchy.cpp#L142-L149)（修复后 SHA-256 `D1FDC19EE2C4B8979C097FB76616F6570A043461175152124E9FBD296B4CD58D`，`+3 / -0` 行；`hierarchy.hpp` 零改动，SHA-256 `BCC9033679170F547A2EB1A3A48CB4A324E9EC8BD8EBBE6BCC710FC4DE12F477`）：

```cpp
        if (parent.IsValid() && !Finite(Get(parent)->worldMatrix.Compose(local))) {
            return scene::Fail(ErrorCode::Overflow, "world matrix");
        }
```

在 `Detach(child)` 与任何树状态修改之前，以 O(1) 零分配校验 `parent->worldMatrix.Compose(local)` 的有限性；若回乘溢出，直接返回 `ErrorCode::Overflow`，保证 `HierarchyComponent`、`ReadSnapshot()` 与 `scene::Canonical()` 保持 100% 未改动，随后对 `extremeC` 执行合法 `ReparentKeepWorld(extremeC, chain[0])` 与 `Refresh()` 可立即恢复成功。

## 运行与复测

全部构建、探针源码、中间产物与日志均隔离在仓外 `%TEMP%\nova-core-21\`（`C:\Users\admin\AppData\Local\Temp\nova-core-21\`），零污染仓库源树。

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；执行者：`core-21`（Claim owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；运行号：`CORE21-20261224-f82b667`；宿主：`Windows 10` x64；基线提交：`f82b667d938374c34b20fa7f81fda259df2e9ffa`（`f82b667`） |
| 构建 | 补丁仅修改 `engine/scene/hierarchy/hierarchy.cpp`（`+3 / -0` 行）；工具链：MSVC `19.44.35229.0`（`D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat`）、Emscripten `emcc 3.1.41-git (71634e036d20209a5d81c2b2171e145b44de1e12)`（`C:\nv41sdk\env.ps1`）、CMake `4.5.1`、Ninja `1.13.2`、Node `v26.13.0`、Python `3.14.6`；编译开关：MSVC `/std:c++20 /O2 /MD /W4 /WX /permissive- /utf-8 /GR- /EHs-c-`，WASM `-std=c++20 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off`（Release `-O2`，ASan/UBSan `-O1 -g -fsanitize={address|undefined} -fno-sanitize-recover=all`） |
| 环境 | 离线本地 Windows x64 开发机；纯 CPU/Node WASM 无头场景验证（无 GPU/真机依赖）；测量范围：层级树构建、重挂、环与失效句柄拒绝、原子回滚、恢复对等与零泄漏 |
| 执行 | 修复前复现 `probe_core21` 缺陷（退出码 `1`）；修复后 4 目标探针、MSVC/WASM `nova_scene_tests`、`tests/scene_stress` 三档与仓库文档/脚本门禁全部退出码 `0`，0 失败、0 跳过、0 内存泄漏、0 Sanitizer 报错 |
| 原始材料 | 1) `%TEMP%\nova-core-21\scene_stress\summary.json`（修前 SHA-256 `A49BFF555EAC2CA3AD1BF5AFC8C154EB654F0484EB2F6E87EEB3A1DAA51E7B81`）与 `%TEMP%\nova-core-21\post_fix_scene_stress\summary.json`（修后 SHA-256 `D3350F076FE0D4110DF0ED4127DC657C6E12630896ED7730905020001EFCDD37`）；2) `%TEMP%\nova-core-21\scene_verify\` 与 `%TEMP%\nova-core-21\post_fix_scene_verify\`；3) `%TEMP%\nova-core-21\msvc_scene\` 与 `msvc_scene_tests.{stdout,stderr}.txt`；4) `%TEMP%\nova-core-21\probe\probe_core21.cpp`（SHA-256 `E986BA16E6C06BA8194F0EE734A17472BD7E3D2520B4537173B33F90ADC00494`）及 4 套构建产物（`probe_core21_msvc.exe`、`probe_core21_wasm_{rel,asan,ubsan}.{js,wasm}`） |

### 实跑命令与观测汇总

| 运行号 | 阶段 / 目标 | 实际命令（仓根执行，产物隔离在 `%TEMP%\nova-core-21\`） | 退出码 | 实测结果与指纹 |
| --- | --- | --- | ---: | --- |
| `R1-STRESS-PRE` | 修前 `tests/scene_stress`（只读，WASM Release/ASan/UBSan） | `. C:\nv41sdk\env.ps1; python -B tests/scene_stress/verify.py --output "$env:TEMP\nova-core-21\scene_stress"` | `0` | PASS：3/3 WASM 目标、9/9 用例、ASan/UBSan 活体自检 `LIVE`、1,000/1,000 步一致 `stream_sha256=0c50392320bd785f1769652b27c94a68ff5df9938f22c2ff6bd8993d289b47f4`（`9,420,620 B`）、0 泄漏、0 STL 违规 |
| `R2-SCENE-PRE` | 修前 `nova_scene_tests`（MSVC x64 + WASM） | MSVC CMake/Ninja + `nova_scene_tests.exe`；`python -B engine/scene/verify.py --output "$env:TEMP\nova-core-21\scene_verify"` | `0` / `0` | PASS：MSVC `43/43 passed`；WASM `43/43 passed`（16/16 单头独编、最小导入、`trace`/`mutant` 字节校验通过） |
| `R3-PROBE-PRE` | 修前 `probe_core21`（MSVC x64 Release `/W4 /WX`） | `cl /std:c++20 /O2 /W4 /WX /GR- /EHs-c- ... probe_core21.cpp nova_scene.lib nova_foundation.lib && probe_core21_msvc.exe` | `1` | **复现真实缺陷**：`T1_DEEP_BATCH`、`T2_REPARENT_MODES` 通过；`T3_REJECTIONS_ZERO_MUTATION` 检出 `ReparentKeepWorld(extremeC, extremeP)` 误返回 `Ok` 后 `Refresh()` 失败报 `ErrorCode::Overflow (25)` |
| `R4-PROBE-MSVC` | 修后 `probe_core21` + `nova_scene_tests` + 单头独编（MSVC x64 Release `/W4 /WX`） | 重编 `nova_scene_tests` 并执行；编译执行 `probe_core21_msvc.exe`；单头独编 `hierarchy/hierarchy.hpp` | `0` | **PASS**：`nova_scene_tests` `43/43 passed`；`hierarchy.hpp` 单头 MSVC `/W4 /WX` 通过；`probe_core21` `passed=4/4 checks=1,160,447 failures=0 allocs=1,615/1,615 leaks=0 digest=eeba424cacb95054` |
| `R5-PROBE-WASM` | 修后 `probe_core21`（WASM Release + ASan + UBSan） | `. C:\nv41sdk\env.ps1; em++ -std=c++20 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off {-O2 \| -O1 -g -fsanitize=address/undefined -fno-sanitize-recover=all} ... && node probe_core21_wasm_{rel,asan,ubsan}.js` | `0` / `0` / `0` | **PASS（四端逐位一致）**：Release、ASan、UBSan 全部 0 错 0 泄漏且同为 `passed=4/4 checks=1,160,447 failures=0 allocs=1,615/1,615 leaks=0 digest=eeba424cacb95054`，与 MSVC 摘要逐位一致 |
| `R6-STRESS-POST` | 修后 `tests/scene_stress`（只读，3 档 WASM） | `. C:\nv41sdk\env.ps1; python -B tests/scene_stress/verify.py --output "$env:TEMP\nova-core-21\post_fix_scene_stress"` | `0` | **PASS**：3/3 目标（Release `pure_p95=4.600us`/`full_p95=127.400us`，ASan `29.300/575.500us`，UBSan `6.200/187.400us`）、9/9 用例、31 文件零 STL 审计（含修后 `hierarchy.cpp`）、17 单头独编、ASan/UBSan 活体自检 `LIVE`、77 只读源零漂移、1,000 步流 SHA-256 `0c503923...89b47f4` 逐字节一致、0 泄漏 |
| `R7-SCENE-POST` | 修后 `engine/scene/verify.py`（WASM） | `. C:\nv41sdk\env.ps1; python -B engine/scene/verify.py --output "$env:TEMP\nova-core-21\post_fix_scene_verify"` | `0` | **PASS**：16/16 场景头文件独编、WASM 导入纯净、`43/43 passed`（`stdout` SHA-256 `96471a1b...1b36912135ca`、`trace` `ae6919e1...f90`、`mutant` `b5ff4cb8...1b0`）、源树零漂移 |
| `R8-REPO-GATES` | 仓内零 STL 与文档/脚本门禁 | `python -B scripts/check_docs.py`、`python -B -m unittest discover -s scripts -p "test_*.py"` 及 `check_docs.cpp_violations` 扫描 `probe_core21.cpp` + `hierarchy.{hpp,cpp}` | `0` / `0` | **PASS**：`PROBE_STL_VIOLATIONS 0`、`HIERARCHY_STL_VIOLATIONS 0`；`check_docs.py` `OK 211 documents, 7 PRDs, 32 ADRs, 7 specs, 45 requirements, 45 scenarios, 45 tasks, 12 experiments, 461 execution units`；脚本单测 `Ran 122 tests in 32.128s, OK` |

### `probe_core21` 四组专项覆盖明细（4 目标逐位一致）

- **`T1_DEEP_BATCH`**：`SyncPlanner::Sync` 接收反序 1,280 实体（128 节主干 + 4 条 64 节深支链 + 896 扇出节点，最大深度 `181 >= 64`），与反序槽位逐步 `Spawn + SetParent + Refresh` 对照世界比对 `ReadSnapshot`、`scene::Canonical` 及全部 1,280 节点独立根到叶矩阵合成均精确一致；验证自底向上脏标记与超过容量 `2,048` 次脏根入队触发 `m_dirtyRootsFull` 全表扫描（含 `child.Index() < parent.Index()` 反序槽位场景）。
- **`T2_REPARENT_MODES`**：64 层深子树在 20 层与 30 层分支及根节点之间反复执行 `ReparentKeepWorld`（保世界变换）与 `SetParent`（保局部变换），覆盖二进精确矩阵（位级相等）、一般非均匀缩放/旋转/切变/负行列式反射（`<= 1e-4` 误差）、重挂前父子均脏（确认按最新未刷新变换保世界）及已脏子树保局部重挂深度重算（64 节点全校验）。
- **`T3_REJECTIONS_ZERO_MUTATION`**：96 层深链与辅助实体上执行 **96 次负例拒绝**（根/中/叶自挂、直接/95 跳深环、15 步间接延迟成环精确报 `position=14`、9 类失效/回收/越界/畸形位/跨世界句柄、NaN/±Inf 局部变换、零/共线/近奇异父矩阵、`affine inverse` 溢出、`extremeP * local` 回乘溢出及 `RefreshAtomic` 溢出原子回滚），每次拒绝后核验全部节点 `HierarchyComponent` 镜像、`ReadSnapshot` 与 `scene::Canonical` 零改动，且 `extremeP` 拒绝后立即可重挂到 `chain[0]` 并刷新成功。
- **`T4_RETRY_STEP_PARITY`**：向恢复世界注入多类失败（直接环、深环、非法句柄、延迟成环批、`SyncPlanner` 环批），确认 `DiscardPending()` 后与纯净对照世界一致；随后在恢复世界执行 `ReparentKeepWorld`、批量 `DeferParent + Commit` 与 `SetLocal + Refresh`，与纯净对照世界逐步操作结果在 `ReadSnapshot`、`scene::Canonical` 及 80 节点逐项 `depth`/`local`/`worldMatrix`/`dirty` 上 100% 精确一致。

## 分项判定与独立复核

按[十五项检查](../../docs/engineering/DEFINITION_OF_DONE.md)逐项记录：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | --- | --- |
| 01 功能 | `CORE-21`、`PRD-001`/`006` 批建深树、重挂保世界/保局部与世界矩阵传播 | `R4-PROBE-MSVC`、`R5-PROBE-WASM`（1,160,447 断言）、`R6-STRESS-POST`（9/9）、`R7-SCENE-POST`（43/43） | 通过 | 无 |
| 02 边界 | 深度 >= 64（实测 181 与 255）、1,280/50K 实体、脏根溢流全扫描、`child.Index() < parent.Index()` 反序槽、17 头文件独编 | `R4-PROBE-MSVC`、`R5-PROBE-WASM`、`R6-STRESS-POST`（`CYCLE-01` 深度 255、`SCALE-01` 50K、`17/17` WASM 单头）、MSVC `hierarchy.hpp` 单头独编 | 通过 | 无 |
| 03 错误 | 自挂、直接/深环、15 步间接延迟环、失效/回收/畸形/跨世界句柄、奇异父矩阵、非有限局部矩阵、逆乘与回乘溢出均返回准确错误码且零副作用 | `R3-PROBE-PRE`（检出回乘溢出缺陷）→ `R4-PROBE-MSVC` / `R5-PROBE-WASM`（96 项负例全拒、树与快照零损）、`R6-STRESS-POST`（`CYCLE-01/02`、`TX-01`） | 通过 | 无 |
| 04 恢复 | 保留修前失败反例；所有失败后树与快照不变；清故障重试与无故障逐步操作逐字节等价 | `R3-PROBE-PRE` + `R4-PROBE-MSVC` / `R5-PROBE-WASM`（`T3` 即时恢复 + `T4` 80 节点与纯净对照世界逐字节一致） | 通过 | 无 |
| 05 生命周期 | 实体创建、重挂、级联销毁、槽位回收升代、旧句柄拒绝与作用域退出全归还 | `R4-PROBE-MSVC`、`R5-PROBE-WASM`、`R6-STRESS-POST`（`SCALE-01..03`、`MULTI-01`） | 通过 | 无 |
| 06 内存 | 退出零泄漏、分配/释放严格配对、Emscripten ASan/UBSan 活体自检 `LIVE` 且 0 报错、`check_docs` 零 STL 违规 | `R4-PROBE-MSVC` / `R5-PROBE-WASM`（`allocs=1,615/1,615 leaks=0`、ASan/UBSan 0 错）、`R6-STRESS-POST`（ASan/UBSan `LIVE`、0 错 0 泄漏、31 文件 0 STL 违规） | 通过 | Windows 原生 MSVC ASan 未单开（已由 Emscripten 活体 ASan/UBSan + MSVC `HeapAllocator` 零泄漏全覆） |
| 07 并发 | `SceneWorld`/`Hierarchy` 为单所有者线程写入契约（见 [docs/scene.md](../../docs/scene.md)）；多线程并发归并归 `CORE-15`/`CORE-16` | 源码契约与 `MULTI-01` 8 独立世界隔离实测通过 | N/A | 依据：`Hierarchy` 明确约定 Owner 线程独占访问，不提供内部锁；多线程任务归并由 `CORE-16` 专项验收，待独立复核人确认 N/A |
| 08 性能 | 复核修后无吞吐/延迟退化，并记录同构建实测 | `R6-STRESS-POST`（WASM Release `det1000_pure_step` P95 `4.600 us`、`det1000_full_tick` P95 `127.400 us`、`scale50k_world_churn` P95 `19.500 us`） | 通过 | 仅记录当前桌面 Node WASM 实测；四端 30 分钟长稳预算归 `SUST-02` |
| 09 跨端 | 同源构建同输入逐位一致 | `R4-PROBE-MSVC` vs `R5-PROBE-WASM`（MSVC x64 Release + WASM Release/ASan/UBSan 四档 `digest=eeba424cacb95054` 逐位一致）、`R6-STRESS-POST`（WASM 三档 1,000 步流 SHA-256 逐字节一致） | 通过 | 桌面 Windows MSVC x64 与 Node WASM 已实跑一致；Android/iOS 真机归跨端发布批次，不外推 |
| 10 正式集成 | 正式 `nova_scene` 静态库（`SceneWorld`、`SyncPlanner`、`Snapshot`、`WorldManager`）全路径消费验证 | `R4-PROBE-MSVC`、`R5-PROBE-WASM`、`R6-STRESS-POST`、`R7-SCENE-POST` | 未测 | 完整 `Runtime2DApp` 跨模块固定步与真实游戏导出链由 `CORE-25`/`CORE-28` 及 `engine/runtime_2d/verify.py` 专项复核（当前模块级证据达 L2） |
| 11 真实制品 | 源码基线、补丁哈希、工具链、编译选项、链接图与最小 WASM 导入全部可追溯 | 基线 `f82b667`、`hierarchy.cpp` SHA-256 `D1FDC19E...4CD58D`、`R6-STRESS-POST` 与 `R7-SCENE-POST` 链接图与导入审计纯净 | 通过 | 无 |
| 12 可观测性 | 运行号关联全部原始摘要 JSON、日志、探针源码哈希、失败首因与恢复证据 | 本文档与 `%TEMP%\nova-core-21\` 全部留存原始日志与摘要 | 通过 | 无 |
| 13 自动化回归 | 文档门禁、脚本单测、`nova_scene_tests`、`tests/scene_stress` 与专项探针全绿 | `R4`–`R8` 全通 | 通过 | 无 |
| 14 兼容 | `HierarchyComponent` 布局（`trivially_copyable`）与 `Hierarchy` 公开签名零变更；下游场景套件与规范序列化零破坏 | `R4`–`R7` 全部消费者重编重跑通过，1,000 步规范流与 `nova_scene_tests` `trace`/`mutant` 摘要保持完全一致 | 通过 | 无 |
| 15 独立复核 | 待独立复核人 `@rev-r2-scene` 核对 `hierarchy.cpp` 差异、证据与 N/A 依据并复跑回归 | 待填 | 未测 | 负责人：`@rev-r2-scene`；复测条件：核对写集仅含 `engine/scene/hierarchy/hierarchy.cpp` 与 `reports/core/CORE-21.md`，复跑 `tests/scene_stress/verify.py`、`nova_scene_tests` 与 `probe_core21` 反例 |

### 独立复核意见

*待 `@rev-r2-scene` 填写复核日期、复现命令、分项意见与最终结论。*
