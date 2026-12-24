# CORE-17 任务证据记录：句柄与代次（Handles & Generations）

依据 [核心研发验收矩阵 CORE-17](../../docs/engineering/CORE_ACCEPTANCE.md#core-17)、[任务证据模板](../../docs/templates/EVIDENCE.md)、[研发交付与验收标准](../../docs/engineering/DEFINITION_OF_DONE.md) 与 [验证指南](../../docs/engineering/TESTING.md) 记录本次同版实跑与源码核查证据。本轮实测未发现阻塞或功能缺陷，零源码修改，仅交付本证据报告供独立复核。

## 任务与预登记

| 项目 | 记录内容 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) 领域 `01 Foundation`（关联 `06 Scene`）；主责 `CORE-17` / 原主责 [C01-01](../../specs/009-industrial/work.md)（关联 [C06-01](../../specs/009-industrial/work.md)）；需求 `PRD-004`、`PRD-006`；核心规格 `MEM-04`/`MEM-06`/`MEM-07`（[Foundation 迁移设计](../../docs/foundation.md)、[内存所有权契约](../../docs/memory.md)）及 `WORLD`/`POOL`（[场景契约](../../docs/scene.md)）；前次记录 [tests/harden_handles/evidence.md](../../tests/harden_handles/evidence.md) |
| 验收范围 | 交付物：本证据报告 `reports/core/CORE-17.md`（零源码改动；`engine/foundation/handles/` 在基线 `bc8b5af` 不存在，Foundation 代际句柄/对象池位于 `engine/foundation/memory/{paged_pool.hpp,lease.hpp,ownership.hpp}` 及 `engine/foundation/accounting/host_memory_trim.hpp`，Scene 实体/世界代际句柄位于 `engine/scene/world/{entity.hpp,entity.cpp,world.hpp,world.cpp}` 与 `engine/scene/components/component_pool.hpp`，按只读核查与全量实跑验收）。正式消费者：`nova_foundation`、`nova_scene`、`engine/runtime_2d/` 及 `tests/harden_handles/`、`tests/entity_handle_compat/`。适用目标：Windows x64 MSVC Release、Emscripten wasm32 Release / UBSan / ASan（Node 宿主）。排除范围：Android/iOS 真机长稳、GPU 呈现、外部游戏发布审批（不外推，逐项记未测或范围外） |
| 预期 | 正常输入：首槽（index 0 / 1 边界，含 `WorldKey` 1-based slot 1）创建、读写、销毁与代次递增正确。失败输入：过期句柄、重复销毁、畸形位模式（`generation=0` / `typeTag=0` / `poolId=0` / 越界下标）、跨池/跨世界/跨会话同局部下标句柄、接近最大代次回绕（16 位 `0xFFFF`、24 位 `0x00FFFFFF`、48 位 `kMaxWorldGeneration`）后旧/伪造句柄必须全部拒绝，且不破坏同槽新对象或相邻哨兵槽位，代次满后永久隔离/退役而不回绕至 0 或 1。恢复后首次操作：拒绝非法操作及 OOM 注入恢复后，新对象正常可读写、合法销毁与后续分配成功，退出时堆活跃计数/字节/非法释放/跨域释放全为 0。跨目标确定性：MSVC x64 Release 与 Emscripten wasm32 Release/UBSan/ASan 逻辑摘要逐位一致 |
| 输入 | 1. [tests/harden_handles/verify.py](../../tests/harden_handles/verify.py)：固定种子 `0x20261215484E444C`，`cycles=100000`（加 20,000 轮 `MaxGeneration=16` 高频隔离、10,000 帧 `LeaseSpace`、25,000 轮 `SlabAllocator`）。2. [tests/entity_handle_compat/verify.py](../../tests/entity_handle_compat/verify.py)：RFC-0005 统一 64 位句柄与 4 组互操作套件。3. 根工程 `nova_foundation_tests`（55 用例）与 `nova_scene_tests`（43 用例）。4. 仓外零 STL C++20 专项探针 `%TEMP%\nova-core-17\probe\core17_probe.cpp`（SHA-256 `A52F5F35CEF52BC5DFCDA99516ADCB41DBD468886530814035DFFB8A6C3F98DF`），覆盖首槽、接近代次回绕、同槽重用与跨世界/跨池隔离四类矩阵 |

## 运行与复测

全部构建、中间产物、探针源码与日志均隔离在仓外 `%TEMP%\nova-core-17\`（实际路径 `C:\Users\admin\AppData\Local\Temp\nova-core-17\`），未污染仓库工作树。

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；执行者：`core-17`（Claim owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；运行号：`CORE17-20261224-bc8b5af`；宿主：`Windows 10 (Microsoft Windows NT 10.0.19045.0)` x64；前次基线记录：`339b0396`（[tests/harden_handles/evidence.md](../../tests/harden_handles/evidence.md)） |
| 构建 | 源码基线：`bc8b5aff6146ce979e1d876dfb49daa336a5bbb1`（`bc8b5af`，零源码补丁）；工具链：Emscripten `emcc 3.1.41-git (71634e036d20209a5d81c2b2171e145b44de1e12)`（`C:\nv41sdk\env.ps1`）、MSVC `19.44.35229.0`（VS 2022 BuildTools `vcvars64.bat`）、CMake `4.5.1`、Ninja `1.13.2`、Node `v26.13.0`、Python `3.14.6`；编译开关：WASM `-std=c++20 -Wall -Wextra -Werror -fno-rtti -fno-exceptions`（Release `-O2`，UBSan/ASan `-O1 -fno-sanitize-recover=all -g`），MSVC `/std:c++20 /O2 /MD /W4 /WX /permissive- /utf-8 /GR- /EHs-c-`；隔离缓存：`EM_CACHE` 由 `C:\nv41sdk\env.ps1` 与各套 `--output` 隔离 |
| 环境 | 离线本地 Windows x64 开发机；无真机/GPU 依赖（纯无头 CPU/Node WASM 核心计算与内存验证）；测量范围：Foundation 与 Scene 句柄/代次/对象池/世界管理器确定性、零泄漏及 Sanitizer 实测 |
| 执行 | 见下方 5 组实跑汇总表，所有命令退出码均为 `0`，0 失败、0 跳过、0 内存泄漏、0 非法/跨域释放、0 Sanitizer 报错 |
| 原始材料 | 1. `%TEMP%\nova-core-17\harden_handles\summary.json`（SHA-256 `1D8FA6D221B668A7CADE1E46E61591CFBDBEAFCD8FD0DFAC78BFFFCFA90E4CFE`）及 `sanitizer_selfcheck.json`、`runs/`、`commands.log`。2. `%TEMP%\nova-core-17\entity_handle_compat\summary.json`（SHA-256 `1938DF4D8D8DD972ED2AF6C386F04F0CAF15EC5771632AB7A701AF22C309E226`）。3. `%TEMP%\nova-core-17\msvc_foundation_scene\` 与 `%TEMP%\nova-core-17\wasm_foundation_scene\`。4. `%TEMP%\nova-core-17\probe\core17_probe.cpp`（SHA-256 `A52F5F35CEF52BC5DFCDA99516ADCB41DBD468886530814035DFFB8A6C3F98DF`，`cpp_violations` 静态扫描 0 违规）及 4 套构建产物（`core17_probe_msvc.exe`、`core17_probe_wasm.js`、`core17_probe_wasm_ubsan.js`、`core17_probe_wasm_asan.js`） |

### 实跑命令与观测汇总

| 运行项 | 目标 / 构建档 | 实际命令（仓根执行） | 退出码 | 实测结果与指纹 |
| --- | --- | --- | ---: | --- |
| R1 `harden_handles` | Emscripten wasm32 Release + UBSan + ASan（Sanitizer 自检先证 `LIVE`：`undefined` defect=`1`/clean=`0`，`address` defect=`1`/clean=`0`） | `. C:\nv41sdk\env.ps1; python -B tests/harden_handles/verify.py --output "$env:TEMP\nova-core-17\harden_handles"` | `0` | 3 目标全通：`cycles=100000`、`checks=2,752,620`、`failures=0`、`allocs=1,125/1,125`、`active=0/0B`、`invalid_deallocs=0`、`cross_deallocs=0`；三档 `overall_hash=4ed669c057f6a720` 逐位一致（`wasm` 0.21s、`wasm_undefined` 0.21s、`wasm_address` 0.41s）；`nm` 零 STL 容器符号、WASM 导入纯净、链接图零上层依赖 |
| R2 `foundation_tests` + `scene_tests` (MSVC) | Windows x64 MSVC 19.44 Release（`/W4 /WX /GR- /EHs-c-`） | `vcvars64.bat && cmake -S . -B "%TEMP%\nova-core-17\msvc_foundation_scene" -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON -DNOVA_BUILD_RENDERING=OFF -DNOVA_BUILD_HEADLESS=ON -DNOVA_BUILD_FOUNDATION_TESTS=ON && cmake --build ... --target nova_foundation_tests nova_scene_tests && nova_foundation_tests.exe && nova_scene_tests.exe` | `0` | `NOVA_FOUNDATION_TESTS`: `cases=55 checks=7,496 failures=0`（含 `MEM-04` 35 checks、`MEM-04b` 1,756 checks、`MEM-06/06b` 76 checks、`MEM-07` 64 checks、`C02-TRIM-03` 52 checks）；`nova_scene_tests`: `43/43 passed`（含 `WORLD-01..05`、`POOL-01..05`、`WORLD-REPLACE-LATE-01`、`WP04-WORLD-MULTI-TICKET`） |
| R3 `foundation_tests` + `scene_tests` (WASM) | Emscripten wasm32 Release + Node v26.13.0 | `. C:\nv41sdk\env.ps1; emcmake cmake -S . -B "$env:TEMP\nova-core-17\wasm_foundation_scene" -G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_TESTING=ON -DNOVA_BUILD_RENDERING=OFF -DNOVA_BUILD_HEADLESS=ON -DNOVA_BUILD_FOUNDATION_TESTS=ON; cmake --build ... --target nova_foundation_tests nova_scene_tests; node ...\nova_foundation_tests.js; node ...\nova_scene_tests.js` | `0` | `NOVA_FOUNDATION_TESTS`: `cases=55 checks=7,496 failures=0`；`nova_scene_tests`: `43/43 passed`（`WASM_EXIT foundation=0 scene=0`） |
| R4 `entity_handle_compat` | Emscripten wasm32 Release + Node v26.13.0 | `. C:\nv41sdk\env.ps1; python -B tests/entity_handle_compat/verify.py --output "$env:TEMP\nova-core-17\entity_handle_compat"` | `0` | `PASS (23/23 checks)`：`live_bridge` 17/17、`compat_core` 1,368/1,368、`scene_interop` 22/22、`reflection_interop` 17/17、0 STL 违规、单头独立编译通过、重复执行 stdout 逐字节一致、WASM 导入纯净、`legacy_duplicate` 负例按预期报重定义 |
| R5 仓外零 STL 专项探针 `core17_probe` | MSVC x64 Release + Emscripten wasm32 Release / UBSan / ASan（4 目标同源） | MSVC: `cl /nologo /MD /std:c++20 /O2 /W4 /WX /permissive- /utf-8 /GR- /EHs-c- ... core17_probe.cpp nova_scene.lib nova_foundation.lib`; WASM: `em++ -std=c++20 -Wall -Wextra -Werror -fno-rtti -fno-exceptions {-O2 | -O1 -fsanitize=undefined/address -fno-sanitize-recover=all -g} ...` | `0` | 4 目标全部 0 失败、0 泄漏、0 Sanitizer 报错且摘要逐位一致：`checks=131,300`、`failures=0`、`allocs=134/134`、`active_count=0`、`active_bytes=0`、`invalid_deallocs=0`、`cross_deallocs=0`、`digest=a4dc92bf28738e03`（`first_slot_boundary` 50、`near_gen_wraparound` 131,150、`same_slot_reuse` 51、`cross_world_and_pool_isolation` 48 + 平衡断言 1）；`check_docs.py::cpp_violations` 静态扫描 `ZERO_STL_VIOLATIONS 0` |

### `harden_handles` 分套实测明细（三档一致）

- `SUITE_CYCLES_100K`（`1,733,504` checks，hash `e063740f5862e106`）：`cycles=100,000`、`acquires=43,651`、`releases=43,651`、`resolves=12,844`、`stale_rejects=143,500`、`aba_rejects=96,581`、`max_pages=11`、`quarantined=612`。
- `SUITE_GEN_WRAP`（`395,476` checks，hash `75ffc89dad50e602`）：`wrap_steps=65,791`、`quarantined=68`、`stale_rejects=65,952`，覆盖 `MaxGeneration=1 / 2 / 3 / 255 / 0xFFFF / 0xFFFFFFFF`。
- `SUITE_ABA_STALE`（`399,439` checks，hash `4b28538baf5fb776`）：`aba_depth=512`、`malformed_rejects=22`、`oom_injections=5`、`aligned_checked=300`。
- `SUITE_LEASE_SLAB`（`201,367` checks，hash `1d773fc6fb2d5dcf`）：`lease_frames=10,000`、`lease_rejects=10,045`、`zero_end_verified=1`、`slab_ops=25,000`、`slab_bad_frees=13,420`。
- `SUITE_OWNERSHIP`（`22,834` checks，hash `80da2a6ac24ba7f8`）：`ref_cycles=10,000`、`double_release_blocked=2,000`、`resurrection_blocked=2,000`、`snapshots=32`。

### 文档与仓库门禁检查

- `python -B scripts/check_docs.py`：退出码 `0`（`OK 211 documents, 7 PRDs, 32 ADRs, 7 specs, 45 requirements, 45 scenarios, 45 tasks, 12 experiments, 461 execution units`）。
- `python -B -m unittest discover -s scripts -p "test_*.py"`：退出码 `0`（`Ran 122 tests in 38.689s, OK`）。

## 分项判定与独立复核

按[十五项检查](../../docs/engineering/DEFINITION_OF_DONE.md)逐项记录。仅对本轮实测支持的条目记 `通过`，未覆盖或待复核条目诚实保留 `未测` 或附依据的 `N/A`（最终以独立复核人确认）。

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | --- | --- |
| 01 功能 | `CORE-17` 首槽（index 0/1）、正常分配/解析/更新/销毁与代次递增（`PRD-004`/`PRD-006`） | `CORE17-20261224-bc8b5af`：R1 (`2,752,620` checks)、R2/R3 (`7,496` + `43/43`)、R5 (`first_slot_boundary` 50 checks)，0 失败 | 通过 | 无 |
| 02 边界 | 首槽 index 0 vs 1、`WorldKey` slot 0 非法/slot 1 合法、16/24/48 位最大代次回绕边界与永久隔离/退役、越界下标与畸形位模式拒绝 | R1 (`SUITE_GEN_WRAP` `395,476` checks、`SUITE_ABA_STALE` 22 畸形句柄)、R4 (23/23)、R5 (`near_gen_wraparound` 131,150 checks：验证 `PagedPool<0xFFFF>` 65,535 步隔离、`EntityRegistry` `0x00FFFFFD..0x00FFFFFF` 退役、`WorldManager` `kMaxWorldGeneration-1..kMaxWorldGeneration` 退役跳过 slot 1) | 通过 | 无 |
| 03 错误 | 过期句柄、重复销毁、伪造 `gen=0`/`tag=0`/`poolId=0`、跨世界/跨池/跨会话请求返回明确错误码/空指针且零副作用 | R1 (`143,500` stale + `96,581` ABA + `10,045` lease + `13,420` slab 拒识)、R5 (`same_slot_reuse`、`cross_world_and_pool_isolation`)，验证 `InvalidHandle`/`StaleLease`/`CrossContext`/`Overflow` | 通过 | 无 |
| 04 恢复 | 失败查找/销毁、OOM 注入（5 处页表/页分配失败）与非法操作后，原有效对象完好，解除故障后下次合法创建/读写/销毁成功 | R1 (`oom_injections=5` 后恢复至 9 页 513 活对象)、R2/R3 (`WORLD-CAPACITY` 分配失败回滚)、R5（非法销毁旧句柄后新占位对象可读可写并正常销毁） | 通过 | 无 |
| 05 生命周期 | 创建、同槽重用（含同地址 ABA）、替换、销毁、双重销毁拦截、永久退役、作用域析构全清理与跨世界迟到回调拦截 | R1 (`aba_depth=512`、`double_release_blocked=2,000`、`resurrection_blocked=2,000`)、R2/R3 (`WORLD-REPLACE-LATE-01`)、R5（`PagedPool` 3 代同址重用、`SceneWorld` 同槽重用与 `onDestroy` 计数验证、同址 placement-new `PagedPool` ABA、复用世界槽位拦截旧 `Completion`/`WorldTicket`） | 通过 | 无 |
| 06 内存 | 退出零泄漏、分配/释放严格配对、零非法/跨域释放、Emscripten ASan/UBSan 活性自检 `LIVE` 且 0 报错 | R1 (`allocs=1,125/1,125`、`active=0/0B`、WASM ASan/UBSan 均 `LIVE` 且 0 错)、R5 (`allocs=134/134`、`active=0/0B`、WASM ASan/UBSan 0 错) | 通过 | Windows 原生 ASan 未在本轮启用（以 Emscripten 实活 ASan/UBSan 覆盖同源 C++ 代码）；如需原生 ASan 可在 MSVC `/fsanitize=address` 另行复测 |
| 07 并发 | 句柄与池多线程并发归属验证 | `PagedPool`（单所有者，仅 `poolId` 分配用 `std::atomic`）、`EntityRegistry`/`SceneWorld`（契约规定 Owner 线程写入，见 `entity.hpp`）；`SharedCount` 原子引用计数已测单线程语义 | 未测 | 多线程并发 `SharedCount` 竞争及多线程跨世界任务排空归 `CORE-15`/`CORE-16`/`CORE-24` 专项复核 |
| 08 性能 | 句柄热路径预算与长稳采样 | 本任务为正确性与边界加固（无新增预算阈值变更）；实测 `harden_handles` 100k 循环 0.21s (WASM Release)，`nova_scene_tests` `SCALE-50K` 10ms/4ms | N/A | 依据：CORE-17 仅验收句柄与代次边界正确性，稳定帧分配与长稳预算归 `CORE-20` 与 `SUST-02`；待独立复核人确认 N/A |
| 09 跨端 | 同源构建同输入逐位一致 | R1 (WASM Release/UBSan/ASan `overall_hash=4ed669c057f6a720` 一致)、R2 vs R3 (MSVC x64 vs WASM Release 同通)、R5 (MSVC x64 Release + WASM Release/UBSan/ASan 四档 `digest=a4dc92bf28738e03` 逐位一致) | 通过 | 桌面 Windows MSVC 与 Node WASM 已实跑一致；Android/iOS 真机端归跨端发布批次，不外推 |
| 10 正式集成 | 正式引擎消费路径验证 | 本轮覆盖 `nova_foundation` 与 `nova_scene` 正式库（`EntityRegistry`、`SceneWorld`、`WorldManager`、`ComponentPool`、`PagedPool`、`LeaseSpace`）；未在本轮单独运行完整 `Runtime2D` + 外部游戏导出链 | 未测 | 完整 Runtime2D 多世界切换与跨模块事务由 `CORE-24`/`CORE-25` 及 `engine/runtime_2d/verify.py` 复核 |
| 11 真实制品 | 源码基线、工具链、编译开关、摘要与符号/导入隔离可追溯 | 冻结基线 `bc8b5af`；R1 核验 `compile_commands.json` 标志、`.map` 链接图、`llvm-nm` 零 STL 符号及 WASM 最小导入；R4 核验 4 份 WASM 模块导入纯净 | 通过 | 无 |
| 12 可观测性 | 运行号关联全部原始日志、摘要 JSON、探针源码 SHA-256 与逐项检查计数 | 已记录全部文件 SHA-256、命令、退出码、分项哈希与内存明细 | 通过 | 无 |
| 13 自动化回归 | 仓内文档与脚本门禁 + 模块测试与加固套件全绿 | R1–R5 全通，`python -B scripts/check_docs.py` 与 `python -B -m unittest discover -s scripts -p "test_*.py"` 退出码 `0` | 通过 | 无 |
| 14 兼容 | 句柄位布局、大小/对齐与跨桥兼容契约无破坏 | R4 (`entity_handle_compat` 23/23：64 位 `EntityHandle` 8B、`EntityRef` 16B、Legacy Scene/Packed/Reflection 桥接及负例拒识全通)；`PagedPool::Ticket` 维持 8B `trivially_copyable`；零公共头变更 | 通过 | 无 |
| 15 独立复核 | 由实现者以外的复核人复核差异、证据、N/A 依据并重跑关键用例 | 待 `@rev-core-infra` 独立复核 | 未测 | 负责人：`@rev-core-infra`；复测条件：在 `core-17` worktree 核对 `bc8b5af` 父提交、干净工作树、写集仅含 `reports/core/CORE-17.md`，并在仓外独立重跑 `tests/harden_handles/verify.py` 与 `nova_foundation_tests` |

## 源码核查与边界说明

1. **目录定位与零源码修改依据**：基线 `bc8b5af` 中不存在 `engine/foundation/handles/` 目录。Foundation 代际句柄与对象池实现位于 [paged_pool.hpp](../../engine/foundation/memory/paged_pool.hpp)、[lease.hpp](../../engine/foundation/memory/lease.hpp)、[ownership.hpp](../../engine/foundation/memory/ownership.hpp) 及 [host_memory_trim.hpp](../../engine/foundation/accounting/host_memory_trim.hpp)（`engine/foundation/memory/` 由并行任务 `CORE-12` 认领）；Scene 实体与世界代际句柄实现位于 [entity.hpp](../../engine/scene/world/entity.hpp)、[entity.cpp](../../engine/scene/world/entity.cpp)、[world.hpp](../../engine/scene/world/world.hpp) 与 [world.cpp](../../engine/scene/world/world.cpp)（由遗留 `high20-lead` 持有 `Review`）。全量源码审计及 4 目标实跑未发现违反 CORE-17 契约的缺陷，因此按[完成标准](../../docs/engineering/DEFINITION_OF_DONE.md)零源码改动交付本验收报告。
2. **三项非阻塞设计观察（供后续演进参考，均不构成 CORE-17 失败）**：
   - `EntityHandle::IsValid()`（[entity.hpp](../../engine/scene/world/entity.hpp#L17-L19)）仅判断 `raw != 0`（未像 `UnifiedEntityHandle::IsValid()` 一样在值类型层同时要求 `Generation() != 0 && TypeTag() != 0`）；但所有运行时入口（`EntityRegistry::IsAlive`、`SceneWorld::Data/SetLocal/SetMeta/Destroy`）均按 `At(h.Index()) == h` 校验完整 64 位位模式，R5 已实测确认畸形非零原始值（`tag=0` 或 `generation=0`）全部被安全拒绝且不误伤活体对象。
   - 默认紧凑档 `PagedPool<T, 0xFFFFu>::Ticket` 为保持 `sizeof(Ticket) == 8` 使用 16 位 `poolId`（`NextPagedPoolId16()` 回绕时跳过 0，每 65,535 次建池循环；宽代次档使用 32 位 `poolId`）；`Acquire` 分配失败返回 `nullptr` 时不主动清零 `outTicket`，调用方须先判空返回指针。
   - `HostMemoryTrimCoordinator::TrimPoolHandle`（[host_memory_trim.hpp](../../engine/foundation/accounting/host_memory_trim.hpp#L56-L67)）在 32 位 `generation` 回绕时跳过 0（`0xFFFFFFFF -> 1`）且不内嵌协调器实例 ID（属单协调器内部控制句柄，不承诺跨协调器实例隔离）。
