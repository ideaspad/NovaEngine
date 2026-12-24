# CORE-24 任务证据记录：多世界切换与跨世界隔离

依据 [核心研发验收矩阵 CORE-24](../../docs/engineering/CORE_ACCEPTANCE.md#core-24)、[核心派工台账](../../specs/core-work.md)、[任务证据模板](../../docs/templates/EVIDENCE.md)、[研发交付与验收标准](../../docs/engineering/DEFINITION_OF_DONE.md) 与 [测试指南](../../docs/engineering/TESTING.md) 记录本次同版实跑、仓外零 STL 专项探针验证与源码核查证据。

**结论摘要（2026-12-24 · 基线 `f82b667`）**

- **核心验收结论：PASS（零源码修改，只读全量实跑验证通过）**。
- **既有压力套件 `tests/stress_multiworld/verify.py`**：Emscripten WASM32 Release / UBSan / ASan 三档全通（Sanitizer 活性自检均 `LIVE`），`checks=43,911`、`failures=0`、`leaks=0`、`stale_rejected=1,383`，三档整体指纹 `overall_sha256=86029b46d07c504b4c3246a1f8bf4e9132a00878c0ecd9254fdf9d5b27d8e004` 逐位一致；自有源码 STL 扫描 0 违规、单头独立编译通过、链接图与 WASM 导入洁净、126 个只读引擎文件零漂移。
- **仓外零 STL C++20 专项探针 `probe_core24.cpp`**：
  - 核心隔离套件（S1 同局部实体索引跨世界/ABA 槽复用、S2 切换期旧世界输入与异步票据隔离、S3 九类世界切换失败恢复与零泄漏）在 **MSVC x64 Release + Emscripten WASM32 Release / UBSan / ASan** 四目标全通，`checks=256`、`failures=0`、`leaks=0`，四目标 64 位摘要 `97a1b5e33387774b` 逐位一致，`cpp_violations` 静态扫描 0 违规、`llvm-nm` 0 禁用 STL 符号、WASM 最小导入 6 项。
  - 正式消费者 `Runtime2DApp` 端到端套件（S4：`LoadLevel` / `Restart` 失败恢复、同局部实体索引复用、旧输入 + `RuntimeWorldTicket` + `RuntimeAsyncReadTicket` 隔绝、零泄漏）在 **MSVC x64 Release** 全通，`checks=328`（含 S1–S4）、`failures=0`、`NullDevice.liveResources=0`、`HeapAllocator` 零泄漏（`digest=7cfe08e532edf243`）。
- **基础场景单测 `nova_scene_tests`（MSVC x64 Release）**：`43/43 passed`（含 `WORLD-01..05`、`SCENE-SWITCH-01`、`WORLD-REPLACE-LATE-01`、`WP04-WORLD-MULTI-TICKET`）。
- **权属与写集**：`engine/scene/world/` 与 `tests/stress_multiworld/` 由遗留 2026-12-21 `high20-lead` `Review` 认领占用，本轮零修改；本次独占写集严格限定为 `reports/core/CORE-24.md`。

---

## 任务与预登记

| 项目 | 填写一次，变更时保留旧版本 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) 领域 `06 Scene`（联动 `03 Jobs`、`14 Input`、`18 VFX`、`22 Runtime2D`）；主责 `CORE-24` / 原主责 [C06-01](../../specs/009-industrial/work.md)（关联 `FIX-01`、`C22-02`）；前置 `CORE-15`、`CORE-17`；需求 `PRD-002`、`PRD-006`；规格 [场景与混合实体架构 §2–§3](../../docs/scene.md)；前次记录 [tests/stress_multiworld/evidence.md](../../tests/stress_multiworld/evidence.md) |
| 验收范围 | **交付物**：本只读验收证据报告 `reports/core/CORE-24.md` 及仓外可复现零 STL C++20 探针（`%TEMP%\nova-core-24\probe\probe_core24.cpp`）。<br>**正式消费者**：`nova::WorldManager` / `nova::SceneWorld`（[world.hpp](../../engine/scene/world/world.hpp)、[world.cpp](../../engine/scene/world/world.cpp)、[json.cpp](../../engine/scene/snapshot/json.cpp)）、`nova::input::InputRouter`（[input_router.hpp](../../engine/input/input_router.hpp)、[input_router.cpp](../../engine/input/input_router.cpp)）、`nova::vfx::VfxSystem`、`nova::runtime2d::Runtime2DApp`（[runtime_app.hpp](../../engine/runtime_2d/runtime_app.hpp)、[runtime_app_sim.cpp](../../engine/runtime_2d/runtime_app_sim.cpp)、[input_system_2d.cpp](../../engine/runtime_2d/input_system_2d.cpp)）。<br>**适用目标与构建档**：Windows x64 MSVC Release（`/W4 /WX /GR- /EHs-c-`）、Emscripten WASM32 Release / UBSan / ASan（Node 宿主，`-Wall -Wextra -Werror -fno-rtti -fno-exceptions -ffp-contract=off`）。<br>**排除范围**：不修改被 `high20-lead` 占用的 `engine/scene/world/` 与 `tests/stress_multiworld/`；不含 Android/iOS 真机、桌面/移动真浏览器实跑及独立游戏导出包验收（均诚实标为 `未测`，不外推）。 |
| 预期 | 1. **局部编号复用隔离**：两个同时存活世界以及 `Stop` 后 ABA 同槽重建的新世界分配逐位相同的局部 `EntityHandle`（`Index=0,1,2`，`Generation=1`，`TypeTag=1`），`EntityRef{worldKey, local}` 须严格按完整 `WorldKey` 隔离，跨世界销毁/重挂/伪造票据均拒载（`InvalidHandle`/`StaleLease`/`CrossContext`），目标世界规范字节零变化。<br>2. **切换期旧输入与异步票据隔离**：世界切换（`WorldManager::Replace` + `InputRouter::EnterWorld` + `VfxSystem::SetActiveWorld` / `Runtime2DApp::LoadLevel`）前后投递旧世界排队按键、指针捕获、缓冲输入、暂存 UI 命令、未提交输入候选、`InjectBatch(oldScope)`、`ReplayRaw(oldWorld)`、`ReplayLogical(oldWorld)`、实体 `Completion`、世界 `WorldTicket`、`RuntimeWorldTicket`、`RuntimeAsyncReadTicket` 及旧 `WorldKey` VFX 提取，均不得污染新世界状态、哈希、回调或渲染粒子；新世界自身新输入与新票据按契约恰好生效一次（重放返 `StaleLease`）。<br>3. **切换失败恢复与零泄漏**：空候选、未初始化候选、错 `WorldKey` 候选、借用组件池屏障（`CanRetire()==false`）、损坏 JSON、重复 UUID、缺父节点、环状层级、候选构建中途 OOM、`Runtime2DApp` 重置错误与重复 UUID 快照等切换失败后，原世界键/指针/规范快照/在途有效票据保持完好，候选资源与分配器零泄漏，原世界能继续正常推进固定步，且后续合法切换成功。 |
| 输入 | 1. [tests/stress_multiworld/verify.py](../../tests/stress_multiworld/verify.py)：固定种子 `0x202612154D574C44`（4 套多世界套件：4 并发世界乱序销毁 + ABA 复用推进 500 步、突变敏感性、置换销毁 + 共享 VFX 切换、12 组有向跨世界攻击矩阵）。<br>2. 仓外零 STL C++20 探针：`%TEMP%\nova-core-24\probe\probe_core24.cpp`（SHA-256：`F7BC832F6F09A06221943152A75236E0251887C2FCF336D58DF3C77C39C62083`），会话 `0xC0240001..0xC0240003` / `0xC024AA01`，固定步长 `1/60 s`，套件 S1–S4。<br>3. 仓内场景单测：`nova_scene_tests`（`engine/scene/tests/scene_tests.cpp`，43 个用例）。 |

---

## 运行与复测

全部构建目录、缓存、探针源码与运行日志均严格隔离在仓外 `%TEMP%\nova-core-24\`（实际路径 `C:\Users\admin\AppData\Local\Temp\nova-core-24\`），工作树零污染。

### 公共环境与构建基线

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；运行号：`CORE24-20261224-f82b667`；执行者：`core-24`（Claim owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；宿主：`Microsoft Windows NT 10.0.19045.0`（Windows 10 x64，32 逻辑线程）；前次记录：[tests/stress_multiworld/evidence.md](../../tests/stress_multiworld/evidence.md) |
| 构建 | 源码基线：`f82b667d938374c34b20fa7f81fda259df2e9ffa`（`f82b667`，零源码补丁）；工具链：Emscripten `emcc 3.1.41-git (71634e036d20209a5d81c2b2171e145b44de1e12)`（`C:\nv41sdk\env.ps1`）、MSVC `19.44.35229.0`（VS 2022 BuildTools `vcvars64.bat`）、CMake `4.5.1`、Ninja `1.13.2`、Node `v26.13.0`、Python `3.14.6`；编译开关：WASM `-std=c++20 -Wall -Wextra -Werror -fno-rtti -fno-exceptions -ffp-contract=off`（Release `-O2`，UBSan/ASan `-O1 -g -fno-sanitize-recover=all`），MSVC `/std:c++20 /O2 /MD /W4 /WX /GR- /EHs-c- /utf-8 /permissive- /fp:precise /Zc:__cplusplus` |
| 环境 | 本地离线 Windows x64 无头/Node 环境；无真机或物理 GPU 依赖（`Runtime2DApp` 绑定 `rhi::NullDevice`）；测量范围：多世界核心逻辑隔离、输入与异步票据边界、失败恢复、内存零泄漏及 WASM Sanitizer 覆盖 |
| 执行 | 下表 `RUN-C24-01` 至 `RUN-C24-05` 及仓内文档/脚本门禁全部退出码 `0`，0 失败、0 泄漏、0 Sanitizer 诊断 |
| 原始材料 | 1. `%TEMP%\nova-core-24\stress_multiworld\summary.json`（SHA-256：`1F4AD93667949EE10D9C4937B3178B1EED570EEB874D462097301C527A9ABF33`）、`sanitizer_selfcheck.json`、`runs/`、`commands.log`。<br>2. `%TEMP%\nova-core-24\probe\probe_core24.cpp`（SHA-256：`F7BC832F6F09A06221943152A75236E0251887C2FCF336D58DF3C77C39C62083`）与 `CMakeLists.txt` 及 5 份构建目录（`build_msvc_r2d`、`build_msvc_core`、`build_wasm_rel`、`build_wasm_ubsan`、`build_wasm_asan`）。<br>3. `%TEMP%\nova-core-24\msvc_scene\engine\scene\nova_scene_tests.exe`。 |

### 实跑命令与观测汇总

| 运行号 | 目标与构建档 | 实际命令（仓根执行） | 退出码 | 核心实测结果与指纹 | 判定 |
| --- | --- | --- | ---: | --- | --- |
| `RUN-C24-01` | `tests/stress_multiworld/verify.py`（WASM32 Release + UBSan + ASan，含 Sanitizer 活性自检） | `. C:\nv41sdk\env.ps1; python -B tests/stress_multiworld/verify.py --output "$env:TEMP\nova-core-24\stress_multiworld"` | `0` | 3 目标全通：`checks=43,911`、`failures=0`、`leaks=0`、`stale_rejected=1,383`；Sanitizer 自检 `undefined`（defect=`1`/clean=`0`）与 `address`（defect=`1`/clean=`0`）均 `LIVE`；三档 `overall_sha256=86029b46d07c504b4c3246a1f8bf4e9132a00878c0ecd9254fdf9d5b27d8e004` 逐位一致（Release `0.12s`、UBSan `0.13s`、ASan `0.31s`）；STL 违规 `0`、单头独编 `PASS`、126 只读引擎文件无漂移 | **通过** |
| `RUN-C24-02` | `probe_core24`（MSVC x64 Release，含 `Runtime2DApp` 正式消费者 S1–S4） | `vcvars64.bat && cmake -G Ninja -S "%TEMP%\nova-core-24\probe" -B "...\build_msvc_r2d" -DCMAKE_BUILD_TYPE=Release -DNOVA_ROOT=<repo> -DNOVA_CORE24_WITH_RUNTIME2D=ON && cmake --build ... --target probe_core24 && probe_core24.exe` | `0` | `CORE24_S1_IDENTICAL_INDICES checks=54 failures=0`、`CORE24_S2_STALE_INPUT_TICKETS checks=131 failures=0`、`CORE24_S3_FAILED_SWITCH_ZERO_LEAK checks=71 failures=0`、`CORE24_S4_RUNTIME2D_APP checks=72 failures=0`；`CORE24_PROBE_ALL_PASS checks=328 failures=0 runtime2d=1 digest=7cfe08e532edf243`；`NullDevice.liveResources=0`、`HeapAllocator` 零泄漏 | **通过** |
| `RUN-C24-03` | `probe_core24`（MSVC x64 Release，核心套件 S1–S3） | `vcvars64.bat && cmake -G Ninja -S "%TEMP%\nova-core-24\probe" -B "...\build_msvc_core" -DCMAKE_BUILD_TYPE=Release -DNOVA_ROOT=<repo> -DNOVA_CORE24_WITH_RUNTIME2D=OFF && cmake --build ... --target probe_core24 && probe_core24.exe` | `0` | `CORE24_PROBE_ALL_PASS checks=256 failures=0 runtime2d=0 digest=97a1b5e33387774b`（与 WASM32 三档逐位一致） | **通过** |
| `RUN-C24-04` | `probe_core24`（Emscripten WASM32 Release + UBSan + ASan，核心套件 S1–S3） | `. C:\nv41sdk\env.ps1; emcmake cmake -G Ninja -S ... -B ...\build_wasm_{rel,ubsan,asan} -DNOVA_CORE24_WITH_RUNTIME2D=OFF [-DNOVA_SANITIZER=undefined\|address] && cmake --build ... --target probe_core24 && node probe_core24.js` | `0`（3/3） | Release / UBSan / ASan 三档全部 `CORE24_PROBE_ALL_PASS checks=256 failures=0 runtime2d=0 digest=97a1b5e33387774b`（与 MSVC x64 Release 逐位一致），0 ASan/UBSan 报错；`cpp_violations` 静态扫描 `0` 违规、`llvm-nm` `WASM_OBJ_STL_HITS=0`、`probe_core24.wasm` 仅 6 项最小导入（`emscripten_memcpy_big`、`emscripten_resize_heap`、`__handle_stack_overflow`、`fd_close`、`fd_write`、`fd_seek`） | **通过** |
| `RUN-C24-05` | `nova_scene_tests`（MSVC x64 Release） | `vcvars64.bat && cmake -S . -B "%TEMP%\nova-core-24\msvc_scene" -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON -DNOVA_BUILD_RENDERING=OFF -DNOVA_BUILD_HEADLESS=ON -DNOVA_BUILD_FOUNDATION_TESTS=OFF -DNOVA_BUILD_SCENE_TESTS=ON && cmake --build ... --target nova_scene_tests && nova_scene_tests.exe` | `0` | `43/43 passed`（含 `WORLD-01..05`、`SCENE-SWITCH-01`、`WORLD-REPLACE-LATE-01`、`WP04-WORLD-MULTI-TICKET`、`SYNC-PREFLIGHT-01`、`BATCH-ROLLBACK-01`） | **通过** |

### 分套明细与覆盖实证

1. **`tests/stress_multiworld` 分套结果（`RUN-C24-01`，三档 WASM 逐位一致）**：
   - `SUITE_PRIMARY_500`：`checks=13,025`、`failures=0`、`teardowns=5`、`post_teardown_ticks=500`、`stale_rejected=1,186`、`sha256=3ec25ca1eff2b77a46ca1f3bf82f9a8d305220336fcc9fcecd38a327d8038c00`（含 W0 销毁后 W4_Reuse 同槽代次递增复用，并以 W0 旧句柄轰炸）。
   - `SUITE_MUTANT_SENSITIVITY`：`repeat_match=1`、`mutant_diverged=1`、`mutant_sha256=fd6b30b54b6ebc5d0c427d89806a8a86e5a848eb7f4dd876450d766e2ed79ca0`。
   - `SUITE_PERMUTED_VFX`：`checks=3,741`、`failures=0`、`teardowns=4`、`post_teardown_ticks=130`、`stale_rejected=149`、`sha256=48be16a0333bd0be1ef742d16d09714d1923a3f4dfe17c09111239b706975c26`（共享 `VfxSystem::SetActiveWorld` 切离 W3 时旧实例与拖尾立即销毁）。
   - `SUITE_CROSS_MATRIX`：`checks=1,093`、`failures=0`、`teardowns=4`、`stale_rejected=48`、`sha256=cb6df3b437c67668bd782bbc4a518b1aeab57763b031446b3c6f9e99e6f73695`（4 并发世界 12 组有向跨世界攻击后各世界规范字节零变化）。

2. **`probe_core24.cpp` 专项验证明细（`RUN-C24-02` / `RUN-C24-03` / `RUN-C24-04`）**：
   - **S1 同局部实体索引跨世界与 ABA 复用（54 checks）**：同时创建 `worldA`（槽 1 代 1）与 `worldB`（槽 2 代 1），各生成 3 个实体并断言逐位相同的 64 位 `EntityHandle`（`Index=0,1,2`、`aH[i].raw == bH[i].raw`）。跨世界 `Destroy`/`DeferParent` 返 `InvalidHandle`，伪造跨世界 `Completion`/`WorldTicket` 返 `StaleLease`，错会话返 `CrossContext`，`worldB` 规范字节零差异。`Stop(worldA)` 后 `Create` 得 `worldC`（复用槽 1 代 2 且实体句柄再次逐位等于 `aH[i]`），投递 `worldA` 过期 `Completion`/`WorldTicket`/`EntityRef` 全部拒载（`InvalidHandle`），`worldB` 原有效票据完成一次成功、重放返 `StaleLease`，析构后 `HeapAllocator` 零泄漏。
   - **S2 世界切换期旧输入与异步票据隔离（131 checks）**：在 `world1` 产生带 6-tick 缓冲的 Jump 按键、UI 目标 `777` 的鼠标捕获与 UI 命令，并在切换前继续入队 `KeyD`、暂存 `UiCommandRecord{world1}`、打开未提交的 `BeginStep(2)` 候选；同时验证 `WorldTicket` 满额边界（`kMaxWorldTicketsPerSlot=16`，第 17 张返 `OutOfCapacity`，取消至 2 张在途）及实体 `Completion` 与 `VfxSystem` 活体实例。执行 `NextReplacementKey` → 构建同局部实体句柄（`w2Ent[i].raw == w1Ent[i].raw`）候选 → `Replace(world1, cand)` → `router.EnterWorld(world2)` → `vfxSys.SetActiveWorld(world2, true)`。验证：指针捕获自动发送 `Cancel`、未提交候选丢弃、旧 VFX 销毁；投递旧 `InjectBatch(world1)` 与 `StageUiCommand(world1)` 均返 `VersionMismatch`，`RawReplay` 拒收旧世界 `RawEvent`（`VersionMismatch`），`LogicalReplay` 拒收旧世界 `ActionFrame`（`InvalidState`）；`world2` 无新输入推进一步确认无残留按下/缓冲/UI 命令；全部旧 `Completion`/`WorldTicket`/伪造票据/旧 `WorldKey` VFX 提取均拒载且零污染 `world2` 规范字节；随后 `world2` 合法新输入、新 `WorldTicket` 与新 `Completion` 均单次成功且退出零泄漏。
   - **S3 九类世界切换失败恢复与零泄漏（71 checks）**：依次注入 `Replace` 空候选（`InvalidArgument`）、未初始化候选（`InvalidArgument`）、错 `WorldKey` 候选（`InvalidHandle`）、组件池借用屏障（`CanRetire()==false` → `InvalidState`）、`Restore` 损坏 JSON（`InvalidEncoding`）、重复 UUID（`DuplicateKey`）、缺父节点（`MissingDependency`）、环状层级（`CyclicDependency`）、以及通过 `FaultingAllocator` 在候选分配第 0..5 次注入 6 轮 OOM（`OutOfMemory`）。每次失败后原 `world1` 指针与规范字节完全不变、稳态失败前后活跃块数与字节差为 0、预留有效 `WorldTicket` 与 `Completion` 仍可消费、原世界继续推进 `+20` 固定步且层级刷新正确，随后合法 `Restore` 切换成功且所有分配器退出归零。
   - **S4 正式消费者 `Runtime2DApp` 端到端多世界切换（72 checks，`RUN-C24-02`）**：在 `Runtime2DApp` + `NullDevice` + `IGameSimulation` 下，先对 `world_alpha`（`levelId=1`）注入 `LoadLevel` 失败（`OnReset` 返错与重复 UUID 候选预检失败），验证 `ActiveWorldKey` 与 `ComputeWorldStateHash` 不变、原 `RuntimeWorldTicket` 仍有效且原世界继续推进 `+5` 步并渲染成功；随后入队旧键鼠输入、申请 `RuntimeWorldTicket` 与 `res://assets/alpha.bin` `RuntimeAsyncReadTicket`，执行 `LoadLevel(2, "world_beta")` 切换至同槽 `gen+1` 新世界，通过 `QueryActiveSceneEntities` 实证 4 个实体复用逐位相同的局部句柄（`Index=0..3`、`h2.raw == h1.raw`）；新世界首步实测无任何旧按键/缓冲/指针渗入，投递旧 `RuntimeWorldTicket` 至 `CompleteWorldJobTicket` 与 `CommitWorldJobResults` 均返 `StaleLease`，投递旧 `RuntimeAsyncReadTicket` 返回 `false`、`lateRetiredDrops >= 1` 且旧回调零触发，新世界新票据与异步读均正常送达一次；再验证 `Restart()` 失败保活推进 `+3` 步及重试成功，`Shutdown()` 后 `NullDevice.liveResources=0`、`HeapAllocator` 零泄漏。

### 仓内文档与脚本门禁

- `python -B scripts/check_docs.py`：退出码 `0`（`OK 211 documents, 7 PRDs, 32 ADRs, 7 specs, 45 requirements, 45 scenarios, 45 tasks, 12 experiments, 461 execution units`）。
- `python -B -m unittest discover -s scripts -p "test_*.py"`：退出码 `0`（`Ran 122 tests in 52.071s, OK`）。

---

## 分项判定与独立复核

按[十五项检查](../../docs/engineering/DEFINITION_OF_DONE.md)逐项记录：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | --- | --- |
| 01 功能 | 双世界同局部编号隔离、原子切换、旧输入与异步票据不污染新世界、切换失败保活原世界（`CORE-24` / `PRD-002` / `PRD-006`） | `CORE24-20261224-f82b667`：`RUN-C24-01`（`43,911` checks）、`RUN-C24-02`（`328` checks）、`RUN-C24-03`/`04`（`256` checks）、`RUN-C24-05`（`43/43`），0 失败 | **通过** | — |
| 02 边界 | 同局部索引 `0,1,2`、同世界槽 ABA 代次递增、`kMaxWorldTicketsPerSlot (16)` 满额与超限、`CanRetire()` 借用屏障、JSON 容量与单向依赖边界 | `RUN-C24-01`（12 组跨世界矩阵、链接图洁净）、`RUN-C24-02`/`04`（S1 局部句柄逐位相等、S2 满 16 票据+第 17 拒载、S3 借用屏障） | **通过** | — |
| 03 错误 | 错世界/旧句柄/伪造票据/错会话/坏 JSON/环/缺父/OOM 返回明确错误码（`InvalidHandle`/`StaleLease`/`CrossContext`/`VersionMismatch`/`InvalidState`/`OutOfCapacity`/`InvalidEncoding`/`DuplicateKey`/`MissingDependency`/`CyclicDependency`/`OutOfMemory`）且零副作用 | `RUN-C24-01`（`1,383` stale 拒载）、`RUN-C24-02`/`03`/`04`（S1–S4 全错误码与规范字节零差分断言） | **通过** | — |
| 04 恢复 | 9 类底层切换失败与 3 类 `Runtime2DApp` `LoadLevel`/`Restart` 失败后，原世界完好继续推进并可随后成功切换 | `RUN-C24-02`/`03`/`04`（S3 失败后原世界推进 `+20` 步再 `Restore` 成功；S4 `LoadLevel`/`Restart` 失败后原世界推进 `+5`/`+3` 步再切换成功） | **通过** | — |
| 05 生命周期 | 并发世界乱序 `Stop`、同槽 ABA `Create`、`Replace`/`Restore`、`Runtime2DApp` 切关/重开/关停，迟到回调与快照引用按契约退休或保活 | `RUN-C24-01`（乱序销毁 + 留存 `SnapshotReader` 跨 `Stop` 可读后释放）、`RUN-C24-02`/`04`（S1/S2/S4 票据、异步读与 VFX 全生命周期） | **通过** | — |
| 06 内存 | 退出 `ActiveCount==0`、`ActiveBytes==0`、0 非法/跨域释放；失败切换候选零残留；Emscripten ASan/UBSan 实活自检 `LIVE` 且 0 报错 | `RUN-C24-01`（`leaks=0`，WASM ASan/UBSan 0 错）、`RUN-C24-02`（`NullDevice.liveResources=0`，`HeapAllocator` 归零）、`RUN-C24-04`（WASM ASan/UBSan 0 错）、S3 失败前后稳态字节差为 `0` | **通过** | 本轮未另开 Windows MSVC 原生 `/fsanitize=address` 档（已由 Emscripten 实活 ASan/UBSan 覆盖同源 C++ 源码） |
| 07 并发 | 多线程任务池与世界切换排空并发归属 | 本轮验证单线程所有者切换事务、`WorldTicket`/`RuntimeAsyncReadTicket` 边界；多线程工作池排空与跨世界取消已由前置 `CORE-15` 覆盖 | **未测** | 多线程并发切换与跨模块联合提交分别归 `CORE-15`、`CORE-16` 与 `CORE-25` |
| 08 性能 | 多世界切换耗时与长稳驻留预算 | `CORE-24` 为正确性与隔离验收，无独立吞吐阈值变更；参考实测：`stress_multiworld` WASM Release `0.12s`，`nova_scene_tests` `SCALE-20K` 2 世界峰值 `17,466,640 B` | **N/A** | 依据：`CORE-24` 验收多世界切换语义与零泄漏，稳态帧分配与长稳预算归 `CORE-20` 及 `SUST-02`；待独立复核人确认 N/A |
| 09 跨端 | Windows / Android / iOS / Web（桌面与移动浏览器）四端同输入对照 | `RUN-C24-03`（MSVC x64 Release）与 `RUN-C24-04`（Node WASM32 Release/UBSan/ASan）四档 `digest=97a1b5e33387774b` 逐位一致；`RUN-C24-01` 三档 WASM 一致 | **未测** | 本轮仅覆盖 Windows 原生 MSVC 与 Node WASM32；缺 Android/iOS 与桌面/移动真浏览器实跑（不外推） |
| 10 正式集成 | 正式消费者 `Runtime2DApp` 执行 `LoadLevel`/`Restart` 多世界切换、输入清零、作业与异步读票据隔离及失败恢复 | `RUN-C24-02`（S4 `Runtime2DApp` + `NullDevice` 72 checks 全通） | **通过** | 仅证明引擎与 Runtime2D 层（最高 L2/L3）；正式外部游戏与 UI/脚本联合事务继续由 `CORE-25` 及 `C25`/`C26` 覆盖 |
| 11 真实制品 | 源码基线、工具链、编译开关、链接图、符号与 WASM 导入隔离可追溯 | `RUN-C24-01`（`compile_commands.json`、`.map`、`llvm-nm`、WASM 导入全检）、`RUN-C24-04`（`WASM_OBJ_STL_HITS=0`、WASM 导入 6 项） | **未测** | 模块与无头二进制已核验，未构建和运行独立游戏发行导出包（归 `C25`/`C26`） |
| 12 可观测性 | 运行号关联全部命令、退出码、原始哈希、探针 SHA-256 与仓外产物路径 | `CORE24-20261224-f82b667` 完整记录 `RUN-C24-01..05` 与摘要 SHA-256 | **通过** | — |
| 13 自动化回归 | `tests/stress_multiworld/verify.py`、`nova_scene_tests`、`probe_core24`、`scripts/check_docs.py` 与 `scripts` 单测全通过 | `RUN-C24-01..05` 全退 0；仓内文档检查与脚本单测均通过 | **通过** | — |
| 14 兼容 | ADR-0012 零 STL、公共头与依赖边界无破坏、零源码/ABI 改动 | `RUN-C24-01`（STL 0 违规、单头独编 `PASS`）、`RUN-C24-04`（`PROBE_STL_VIOLATIONS=0`、`WASM_OBJ_STL_HITS=0`） | **通过** | — |
| 15 独立复核 | 由实现/验证者之外的复核人核对差异、证据、N/A 依据并重跑关键用例 | 待 `@rev-r2-scene` 独立复核 | **未测** | 负责人：`@rev-r2-scene`；复测条件：核对父提交 `f82b667`、写集仅含 `reports/core/CORE-24.md`、在仓外重跑 `tests/stress_multiworld/verify.py` 与 `probe_core24.cpp` |

### 独立复核记录

- 复核人：待填（`@rev-r2-scene`）
- 日期：待填
- 复现命令 / 运行号：待填
- 结论与意见：待填

---

## 源码核查与边界说明

1. **只读验证与遗留认领边界**：`engine/scene/world/` 与 `tests/stress_multiworld/` 当前处于历史 2026-12-21 `high20-lead` `Review` 认领，本轮严格遵守独占写集未修改任何引擎或测试源码。全部验收项均在基线 `f82b667` 上实测通过，无待修阻断缺陷。
2. **两项契约细节说明（非缺陷，供上层消费者对齐）**：
   - `InputRouter::ReplayLogical`（[input_router.cpp](../../engine/input/input_router.cpp) `RouterState::Logical`）对不匹配的 `frame.m_scope`（含旧 `world` 键）返回 `ErrorCode::InvalidState`（`WrongSource()`），而 `InjectBatch`、`StageUiCommand` 与 `ReplayRaw` 返回 `ErrorCode::VersionMismatch`；两者均严格拒载且不写入候选/已发布帧。
   - `Runtime2DApp::SubmitAsyncRead`（[runtime_app.cpp](../../engine/runtime_2d/runtime_app.cpp)）经 PAL `AsyncReadQueue` 强制校验虚拟路径前缀（如 `res://...`），且 `LoadLevel` / `Restart` 在 `CommitCandidateWorldTransitionNoFail` 阶段调用 `hostServices->asyncQueue.SetOwner(runtimeSessionId, activeWorldKey, worldDataVersion, true)` 同步退役旧世界在途读请求，保证迟到回调不触发。

---

## 交接摘要

```text
CORE-24 / C06-01 / PRD-002,PRD-006 / 7ec40b9c-a2ca-406b-9d93-fde2418fe34c (core-24) / @rev-r2-scene
HEAD f82b667 (零源码修改) / 写集仅 reports/core/CORE-24.md / 遗留占用 high20-lead Review (engine/scene/world/, tests/stress_multiworld/)
tests/stress_multiworld/verify.py (WASM32 Rel/UBSan/ASan): PASS (checks=43911 failures=0 leaks=0 stale_rejected=1383 overall_sha256=86029b46d07c504b...)
probe_core24.cpp (零 STL C++20): MSVC x64 Rel + WASM32 Rel/UBSan/ASan 4 目标一致 PASS (checks=256 failures=0 digest=97a1b5e33387774b); MSVC+Runtime2DApp 正式消费者 S1-S4 PASS (checks=328 failures=0 leaks=0 digest=7cfe08e532edf243)
nova_scene_tests (MSVC x64 Rel): 43/43 passed
证据路径：reports/core/CORE-24.md；仓外产物：%TEMP%\nova-core-24
交接目标：@rev-r2-scene 独立复核；未覆盖项为 Android/iOS 与真浏览器跨端实跑及独立游戏发行包验收
```
