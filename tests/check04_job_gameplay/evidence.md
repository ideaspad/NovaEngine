# M5 CHECK-04 真实玩法多线程调度与取消排空验证证据

2026-12-15 · M5 `CHECK-04` 真实玩法调度与排空专项 · 对应 [specs/006-m5/work.md](../../specs/006-m5/work.md) 与 [docs/job-system.md](../../docs/job-system.md)、[docs/engineering/CPP_STYLE.md](../../docs/engineering/CPP_STYLE.md)、[docs/adr/0012-stl-boundary.md](../../docs/adr/0012-stl-boundary.md)。

- **写入范围**：仅新建 `tests/check04_job_gameplay/`（`CMakeLists.txt`、`gameplay_sim.hpp`、`main.cpp`、`verify.py`、`evidence.md`），零改动 `engine/`。
- **仓外归档目录**：`C:/AA/.temp/NovaEngine/m5_check04/`（使用 `NOVA_TOOLCHAIN_ROOT=C:/AA/.temp/NovaEngine/TASK-008-03/toolchain` 与隔离 `EM_CACHE=C:/AA/.temp/NovaEngine/m5_check04/em_cache`）。

## 1. 环境与复现命令

| 项目 | 实测版本 / 配置 |
| --- | --- |
| 宿主 | Windows x64，8 硬件线程（`std::thread::hardware_concurrency() == 8`，调度器可用上限 `hardware - 1 = 7`） |
| MinGW x64 | `g++.EXE (GCC) 15.1.0`（`NOVA_TOOLCHAIN_ROOT/w64devkit/bin/g++.exe`） |
| Emscripten wasm32 | `emcc 3.1.41-git (71634e036d20209a5d81c2b2171e145b44de1e12)`（`NOVA_TOOLCHAIN_ROOT/emsdk` + 隔离 `EM_CACHE`） |
| CMake / Ninja | `cmake version 3.27.0-rc4` / `Ninja 1.13.2.git.kitware.jobserver-pipe-1` |
| Node / Python | `Node v26.8.1` / `Python 3.11.0` |
| 编译选项 | `-std=c++20 -O2 -Wall -Wextra -Werror -fno-rtti -fno-exceptions -ffp-contract=off`（`CXX_EXTENSIONS OFF`） |
| 真实链接目标 | `nova_check04_job_gameplay` → `nova_scene` + `nova_jobs` + `nova_foundation`（经 `nova_kernel` + `nova_platform_core`） |

复现命令（从 `c:/AA/tools/GameEngine` 执行）：

```powershell
$env:NOVA_TOOLCHAIN_ROOT = "C:/AA/.temp/NovaEngine/TASK-008-03/toolchain"
python -B tests/check04_job_gameplay/verify.py --output C:/AA/.temp/NovaEngine/m5_check04
python scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

## 2. ADR-0012 零 STL 与依赖边界核验

- **源码扫描**：`verify.py` 扫描 `tests/check04_job_gameplay/` 全部 2 个自有 C++ 文件（`gameplay_sim.hpp`、`main.cpp`），仅使用引擎头（`<foundation.hpp>`、`<jobs.hpp>`、`<graph.hpp>`、`<world/world.hpp>`、`<snapshot/snapshot.hpp>`）、C 兼容头及 ADR-0012 允许的同步原语（`<atomic>`、Native `<thread>`），零禁用 STL 容器/字符串/算法。
- **公共头独立编译**：`g++ -std=c++20 -fsyntax-only -Wall -Wextra -Werror -fno-rtti -fno-exceptions -ffp-contract=off` 单独编译 `gameplay_sim.hpp` 通过（0 告警）。
- **链接与导入洁净度**：
  - `links.txt` 确认直接链接 `nova_scene`、`nova_jobs`、`nova_foundation`；双端链接图 `nova_check04_job_gameplay.map` 零图形/窗口/音频/脚本/物理/第三方渲染库依赖。
  - Native x64 `objdump -p` 确认 PE x86-64 仅导入 `KERNEL32.dll` 与 `msvcrt.dll`；`nm -C` 核查 `main.cpp.obj` 与 `libnova_jobs.a`，零禁用 STL 容器/字符串/算法符号。
  - Emscripten wasm32 `WebAssembly.Module.imports` 零 `webgl`/`audio`/`window`/`canvas`/`glfw`/`sdl` 导入。

## 3. 真实玩法仿真负载与确定性对照（正常路径）

### 3.1 负载设计

- **场景实体与层级**：在 `nova::WorldManager` + `nova::SceneWorld`（容量 `1024`）中生成 `513` 个玩法实体（`1` 名 Hero + `512` 名 Hazard/Chaser/Pickup/Drone，含 24 个父子小队层级关系），按 `grain = 32` 切分为 `17` 块（`16 × 32 + 1` 奇数边界）。
- **固定步轨迹与暂停恢复**：`100 Hz` 固定步，共 `66` 帧（前 `30` 正常帧 → `5` 个暂停零步帧 `paused=true` → `1` 个 `Timeline::Frame` 恢复清零保护帧 → 后 `30` 正常恢复帧），总计 `60` 个权威逻辑 tick、`66` 次 UI 控制泵、`48` 条乱序注入并规范排序的 `ExternalCommand`、`4` 次延迟 `DeferParent` 与 `2` 次延迟 `Destroy` 结构提交。
- **每 tick 双阶段真实玩法并行管线**（在 `Timeline::onStage(Stage::FixedUpdate)` 内驱动，所有者线程归并提交）：
  1. `Batch::ParallelFor`（`17` 块）：冻结快照只读，每实体绑定独立 `Pcg32(tick, entityId)`，执行转向积分、边界反弹、48 邻域碰撞分离与 6 步定量射线威胁评估，输出候选态与有序 `jobs::Fact`；
  2. `jobs::Compile` + `JobSystem::Submit`/`Wait`（`8` 节点玩法系统 DAG）：`BroadphaseBin` → 4 路并行（`HazardCollision` / `PickupCollision` / `SquadFlocking` / `ThreatHeatmap`）→ `ScoreAccumA`/`ScoreAccumB`（同写 `kCompScore` 自动按 `stableId 60 < 70` 串行）→ `CommitDigestPrep`，并校验 `Release` 回调逐节点恰执行一次；
  3. 所有者线程写回 `SceneWorld::SetLocal`、发射 8 条聚合 `SceneEvent`、帧边界经 `WorldManager::Request`/`Complete` 提交 Hero 权威得分，并对**每一步**执行 `nova::scene::Canonical()` 编码与 `nova::scene::Compare()` 逐字段全量比对（对比 `sched_w0` 参考轨迹）。

### 3.2 跨线程数与双端逐位一致结果（60/60 步 0 差异）

- **跨平台全 60 步规范摘要 SHA-256**：`44ee68e13318707eaa438ce5c3aa5b5a74f3f0ddd35157769db32c57c0e80fb3`
- **合并轨迹摘要 `traj_hash`**：`7a9a988cb6828ab4`（最终得分 `419773`，存活实体 `511`）
- Native x64（`no_scheduler` + `0/1/2/4/7` workers，共 6 档）与 Emscripten wasm32（`no_scheduler` + `0` inline，共 2 档）全部 **60 步规范二进制编码（约 73.8–74.1 KB/步）`scene::Compare()` 差异数为 0**，且每步 `scene_hash`/`sim_hash`/`combined` 逐位一致：

| 关键 Tick | 说明 | `scene_hash` (`Hash64`) | `sim_hash` (`FNV-1a64`) | `combined` | Hero 分数 | 存活实体 | 规范字节 |
| ---: | --- | --- | --- | --- | ---: | ---: | ---: |
| 1 | 首步 | `d6dc2a2bb73d44e5` | `c4e3e7dade1901d8` | `21ff5202d47e4822` | 766 | 513 | 74,096 |
| 30 | 暂停前末步 | `25c73c11710235ee` | `8f73f829588fa517` | `0c210eb23788859e` | 145,210 | 512 | 73,887 |
| 31 | 跨越 5 暂停帧+1 保护帧后首恢复步 | `52b5eff2e9115b1f` | `49c591f474b196b1` | `31f00531ac693151` | 153,029 | 512 | 73,953 |
| 60 | 终步 | `0ebd15efca9a143a` | `cc9c5c1e4c7a31d0` | `136961dcded91a47` | 419,773 | 511 | 73,810 |

### 3.3 调度器档位实测对比（Native x64 与 Emscripten wasm32）

#### A. 已调用 `nova::JobSystem` 调度器档位

| 目标 | 档位 | 实际 Worker | 调度次数 | Claim / Return | 窃取数 (`stolen`) | 休眠数 (`sleeps`) | 每帧 P50 (us) | 每帧 P95 (us) | 每帧 Mean (us) | 60 步总耗时 (us) | 分配 / 释放 | 泄漏 |
| --- | --- | ---: | ---: | --- | ---: | ---: | ---: | ---: | ---: | ---: | --- | ---: |
| Native x64 | `sched_w0`（内联） | 0 | 120 | 1,500 / 1,500 | 0 | 0 | 591 | 1,955 | 1,026 | 61,586 | 439 / 439 | 0 |
| Native x64 | `sched_w1` | 1 | 120 | 1,500 / 1,500 | 0 | 120 | 529 | 1,458 | 1,292 | 77,569 | 319 / 319 | 0 |
| Native x64 | `sched_w2` | 2 | 120 | 1,500 / 1,500 | 627 | 363 | 302 | 651 | 354 | 21,258 | 319 / 319 | 0 |
| Native x64 | `sched_w4` | 4 | 120 | 1,500 / 1,500 | 865 | 710 | 252 | 629 | 509 | 30,578 | 319 / 319 | 0 |
| Native x64 | `sched_w7`（满载） | 7 | 120 | 1,500 / 1,500 | 1,032 | 1,241 | 252 | 638 | 315 | 18,957 | 319 / 319 | 0 |
| Emscripten wasm32 | `sched_w0`（内联） | 0 | 120 | 1,500 / 1,500 | 0 | 0 | 440 | 1,056 | 800 | 48,010 | 439 / 439 | 0 |

> 注：`sched_w0` 比其余档位多 120 次配对分配/释放（439 vs 319），系 `sched_w0` 作为参考档每步额外执行一次 `ReadSnapshot()` 捕获全量参考规范字节所致，全部 0 泄漏。多核下 `sched_w7` 较 `sched_w0` 内联实现每帧 P50 加速 `2.35x`（591 → 252 us）、60 步总耗时加速 `3.25x`（61,586 → 18,957 us）。

#### B. 单列对照：未调用调度器直跑基线（`no_scheduler`）

该对照样例显式跳过 `nova::JobSystem` 与 `nova::jobs::Batch`（`scheduled=0`, `dispatches=0`），直接按顺序调用相同的纯块计算函数、事实排序与 8 节点 DAG 计算函数，用于量化调度开销并防止未调用调度器的样例混入多核验收：

| 目标 | 档位 | `dispatches` | 逐步规范摘要 | 每帧 P50 (us) | 每帧 P95 (us) | 每帧 Mean (us) | 60 步总耗时 (us) | 分配 / 释放 | 泄漏 |
| --- | --- | ---: | --- | ---: | ---: | ---: | ---: | --- | ---: |
| Native x64 | `no_scheduler` | 0 | 与全部调度档 60/60 步逐位一致（`7a9a988cb6828ab4`） | 570 | 2,734 | 959 | 57,576 | 198 / 198 | 0 |
| Emscripten wasm32 | `no_scheduler` | 0 | 与全部调度档 60/60 步逐位一致（`7a9a988cb6828ab4`） | 397 | 588 | 435 | 26,115 | 198 / 198 | 0 |

对比可见：`sched_w0`（内联调度）相对 `no_scheduler` 的中位调度开销在 Native 为 `+21 us`（`+3.7%`）、在 Wasm 为 `+43 us`（`+10.8%`），而 Native 开启 `2/4/7` 个工作线程后均显著快于未调调度器直跑基线（`sched_w7` P50 为基线的 `0.44x`，总耗时为基线的 `0.33x`）。

## 4. 反例验证：慢任务、取消排空与迟到结果零副作用

以下反例在 Native x64 全 5 档（`0/1/2/4/7` workers）与 Emscripten wasm32（`0` inline）上均实跑通过，0 副作用泄漏、0 内存泄漏：

| 编号 | 反例场景 | 实测观测与通过条件 | 结果 |
| --- | --- | --- | --- |
| `NEG-B1` | 慢任务 + `Batch::Cancel()` 途中取消排空 | 17 块玩法批次中工作线程进入慢任务并故意在取消发出后延迟 1.5 ms 完成（`late_completed == claimed`：Native 5 档实测 `1/1/2/4/3` 块完成，未领取块均跳过）；`Cancel()` 返回 `Canceled`，`Finish()` 返回 `InvalidState`，513 项哨兵输出缓冲与 `SceneWorld` 规范字节 0 改写（`side_effects=0`），同池恢复批次通过，0 泄漏 | PASS（Native 5 档 + Wasm 1 档） |
| `NEG-B2` | 慢任务 + `WorldManager::Stop()` 卸载与槽位复用迟到结果拒收 | 慢 DAG 持 `SnapshotReader` 与 `W1` 异步票据运行中停止 `W1` 并同槽复用创建新代次世界 `W2`（`score=77`）；`Wait(W2)` 返回 `Canceled` 且 `Release` 逐节点恰执行 1 次；迟到 `Complete(W1)` 被拒（`InvalidHandle`）、伪造 `W2` 旧请求被拒（`StaleLease`）、错会话被拒（`CrossContext`）；途中 `CancelAndDrain` 排空后 `W2` 得分与规范字节 0 污染（`w2_polluted=0`），0 泄漏 | PASS（Native 5 档 + Wasm 1 档） |
| `NEG-B3` | 中间块早败 + 慢兄弟块排空 + 输入序首错 | 3 块批次中块 2 立即失败、块 1 延迟 2 ms 失败、块 0 延迟 4 ms 成功；Native `4/7` workers 下 `Batch::Finish()` 等慢块 0 排空后严格按**输入序**报告 `first_err_pos=1`（非墙钟先败的块 2），`claimed==returned==3`，零半批提交（`half_commit=0`），0 泄漏 | PASS（Native 5 档 + Wasm 1 档） |
| `NEG-B4` | 玩法 DAG 环检测与写写冲突串行化 | `Motion → Collision → Score → Motion` 环装配返回 `CyclicDependency`（`cycle_code=5, diag_len=4`）；逆序登记的两个 `kCompScore` 写入系统由 `Compile` 确定性串行化为 `1->0`（`stableId 60 -> 70`） | PASS（Native + Wasm） |
| `NEG-B5` | 20 轮连续启停与取消排空回收 | 连续 20 轮 `JobSystem::Start` + `WorldManager::Create` + `Batch::Cancel` + `WorldManager::Stop` + `JobSystem::Stop` 循环，`allocs=240 == frees=240`，每轮结束 `ActiveCount=0, ActiveBytes=0` | PASS（Native + Wasm） |

## 5. 仓外产物索引

`C:/AA/.temp/NovaEngine/m5_check04/`：
- 汇总报告：`summary.json`、`commands.log`
- 构建与链接审计：`build_native_x64/`、`build_wasm32_inline/`（含 `links.txt`、`compile_commands.json`、`nova_check04_job_gameplay.map`）
- 专项日志：`header_standalone_check.log`、`native_x64_pe_imports.log`、`native_x64_nm_main_obj.log`、`native_x64_nm_jobs.log`、`wasm32_inline_wasm_imports.log`、`run_native_x64.log`、`run_wasm32_inline.log`
