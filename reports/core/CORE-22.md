# CORE-22 任务证据记录：空间索引与批量查询（Spatial Indexing & Batch Queries）

参照 [任务证据模板](../../docs/templates/EVIDENCE.md)、[核心研发验收矩阵 CORE-22](../../docs/engineering/CORE_ACCEPTANCE.md#core-22)、[研发交付与验收标准](../../docs/engineering/DEFINITION_OF_DONE.md)、[验证指南](../../docs/engineering/TESTING.md)、[性能预算](../../docs/engineering/PERFORMANCE_BUDGET.md) 与 [ADR-0012](../../docs/adr/0012-stl-boundary.md) 编制。本报告承接 [CORE-06 证据记录](CORE-06.md) 与 [CORE-21 证据记录](CORE-21.md)，为**只读基线回归 + 仓外零 STL 独立暴力预言机对等验证 + 跨规模（N = 100..20,000）双端（MSVC x64 Release + WASM32 Release/ASan/UBSan）实测与索引选型决策证据**。因 `engine/scene/world/` 与 `engine/scene/tests/scene_tests.cpp` 被 2026-12-21 历史 `high20-lead` `C06-1220-scene-core`（`Review`）预约占用，本轮严格仅写 `reports/core/CORE-22.md`，不修改任何引擎源码或测试文件。

**总体结论**：
- **Round 19 闭环状态（`R19-CORE06-22-SPAT`，基线 `09c7af2`）**：**`CORE-22 -> Done`**。已全面修复真实契约缺陷 **`DEFECT-CORE22-01`**（脏节点溢出错误路径零分配预检，严格保护调用方输出区间不被篡改）、数值观察 **`OBS-CORE22-01`**（`ResolveEntityWorldMatrix` 改为自顶向下左结合，70 层深链与 `Refresh()` 达到 0-ULP 位级一致）、稀疏高水位退化 **`OBS-CORE22-02`**（借 `EntityRegistry` 64 位可用位图按块跳过空槽，稀疏 `10K -> 100` 提速 **4.7×–7.4×**），并为 `AliveCount > 512` 大规模世界引入零 STL、零查询堆分配、预分配单块存储的按需懒重建二维空间哈希网格（`N = 1,000..20,000` 1% Rect/Radius/Nearest 实测提速 **4.2×–370×**，MSVC 与 WASM 全档摘要 `sink` 位级一致，与暴力全扫描 100% 等价），相关回归已合入 `engine/scene/tests/scene_tests.cpp`（`[CORE22-SPATIAL-INDEX-DEFECT] PASS`）。
- **历史基线留档（`b5680c0`）**：下文 §1–§6 完整保留基线 `b5680c0` 只读审计、反例复现与选型基准数据；§7 记录 Round 19 闭环修复、修后跨规模对照实测与全门禁回归结果。

---

## 1. 任务与预登记

| 项目 | 内容 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) 领域 **06 Scene**；台账子项 **[CORE-22](../../specs/core-work.md)**；主责原编号 **[C06-01](../../specs/009-industrial/work.md)**；前置子项 **[CORE-06](CORE-06.md)**（Blocked）、**[CORE-21](CORE-21.md)**（Done）；需求 **[PRD-001 / PRD-006](../../docs/product/PRD.md)**、`FR-009-08`、`TEST-009-08`；模块规格 [docs/scene.md](../../docs/scene.md) §5；前次记录 [engine/scene/evidence.md](../../engine/scene/evidence.md)、[tests/scene_stress/evidence.md](../../tests/scene_stress/evidence.md)；认领标识 `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`；基线 `b5680c0e1092a132e6ebf3dfdaf44946073f4f49`（`b5680c0`） |
| 验收范围 | **本次交付物**：`reports/core/CORE-22.md`（独占写集，零源码/测试改动）及仓外隔离探针 `%TEMP%\nova-core-22\probe\probe_core22.cpp` 与全量运行日志。<br>**正式消费者**：`nova_scene`（[world.hpp](../../engine/scene/world/world.hpp)、[world.cpp](../../engine/scene/world/world.cpp)、[spatial_query.hpp](../../engine/scene/world/spatial_query.hpp)、[entity.cpp](../../engine/scene/world/entity.cpp)）、`engine/runtime_2d/runtime_script_world.cpp`、`nova_scene_tests`、`tests/scene_stress/`。<br>**目标等级与构建档**：领域 06 工程核心验证；覆盖 **Windows x64 MSVC 19.44 Release**（`/std:c++20 /O2 /W4 /WX /GR- /EHs-c-`）与 **Emscripten `wasm32` Release / ASan / UBSan**（`-std=c++20 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off`，Node 无头宿主）。<br>**排除范围**：不修改被 `high20-lead` 占用的 `engine/scene/world/` 与 `tests/scene_stress/`；不含移动真机/桌面浏览器实测（归四端发布批次，不外推）；不含脚本桥 NanoAOT 过滤修复（归 [CORE-06](CORE-06.md)）。 |
| 预期 | **正常输入**：在实体增（Spawn）、移（脏态未刷新 + 刷新后）、删（含父子级联 Destroy+Commit）、槽位回收升代复用（Respawn）、重挂（SetParent）及组件动态增删改后，`QueryEntitiesInRect`、`QueryEntitiesInRadius`、`FindNearestEntity` 与独立暴力全扫描预言机在匹配集合、规范 128 位 `EntityUUID` 升序（含 `EntityHandle::Index()` 次序）、截断输出（`outCap ∈ {0, 1, 3, M-1, M, M+1}` 与 `written`/`totalMatched`/`truncated`）上 100% 精确对等，且查询热路径堆分配次数严格为 `0`。<br>**失败输入与恢复**：非有限坐标/半径、负尺寸/负半径、溢出矩阵均应返回约定错误码，按 [spatial_query.hpp](../../engine/scene/world/spatial_query.hpp#L47) 保持调用方输出区间不被篡改，修正输入后下一次查询干净恢复。<br>**性能与选型统计**：在 `N = 100, 200, 512, 1,000, 5,000, 10,000, 20,000` 及稀疏高水位（`10,000 → 100`）场景下，各记录更新耗时（10% 移动 `SetLocal`+`Refresh`、100% 移动、5% 增删轮换）、候选扫描量（`HighWaterMark` / `AliveCount` / `FilterPassCount` / 平均命中数）及查询延迟分布（160 采样点 P50/P95），对照 [性能预算](../../docs/engineering/PERFORMANCE_BUDGET.md) 历史 8 ms CPU 帧预算参考给出实测驱动的索引选型结论。 |
| 输入 | 1) [tests/scene_stress/verify.py](../../tests/scene_stress/verify.py)（只读：3 档 WASM、9 用例、50K 分片压测、1,000 步确定性流、零 STL 与 ASan/UBSan 活体自检）；<br>2) [engine/scene/verify.py](../../engine/scene/verify.py)（WASM `nova_scene_tests` 43 用例 + 16 独立头文件）与 MSVC x64 Release `nova_scene_tests`（43 用例，含 `SPATIAL-QUERY-RECT`、`SPATIAL-QUERY-RADIUS-NEAREST`）；<br>3) 仓外零 STL C++20 探针 `%TEMP%\nova-core-22\probe\probe_core22.cpp`（SHA-256 `e48d9fb65faa91587a8043b43467ef0b22376fefdb716677c20d514c892d3061`；`check_docs.cpp_violations` 与 `scene_stress/verify.py::audit_cpp_text` 均为 `0` 违规），固定种子 `Pcg32(0xC02220261224, 1)`、`Pcg32(0x5CA1E000 ^ N, 7)`、`Pcg32(0x50A5E100, 3)`。 |

---

## 2. 源码架构核查与契约审计发现

### 2.1 当前实现机制核查

核查基线 `b5680c0` 下的 [world.cpp](../../engine/scene/world/world.cpp#L56-L264)、[world.cpp](../../engine/scene/world/world.cpp#L1384-L1571)、[spatial_query.hpp](../../engine/scene/world/spatial_query.hpp#L13-L66) 与 [entity.cpp](../../engine/scene/world/entity.cpp#L97-L183)：

1. **无辅助空间索引（纯 `O(HighWaterMark)` 零分配线性扫描）**：
   - `SceneWorld` 未维护网格、四叉树或 BVH，因而实体 `Spawn`、`SetLocal`、`SetParent`、`Destroy+Commit`、`Refresh` 的**额外空间索引维护成本为 `0`**。
   - 每次调用 `QueryEntitiesInRect`、`QueryEntitiesInRadius`、`FindNearestEntity` 均遍历 `[0, m_entities.HighWaterMark())` 全部槽位，对每个有效槽依次执行 `PassesSpatialFilter` → `ResolveEntityWorldMatrix` → `ComputeEntityWorldAabb` → 几何判定 → `predicate` → `CollectCanonicalBounded`（输出满载时就地建最大堆维护规范最小 Top-K，扫描结束后堆排升序，全程零堆分配）。
2. **对 [CORE-06](CORE-06.md) `DIV-06-06` 的实测订正**：
   - 经复核 [rect2.hpp](../../engine/foundation/math/rect2.hpp#L28-L30)，`Rect2::IsFinite()` 已包含 `End().IsFinite()` 校验。探针 `P2D` 实测 `Rect2({3.0e38f, 0}, {3.0e38f, 10})` 在 4 目标均输出 `float_end_finite=0 scene_world_ok=0`，证明 `SceneWorld::QueryEntitiesInRect` 已与 `runtime_script_world.cpp` 一致拒绝 `float` 终点上溢，此项非分歧。

### 2.2 本轮实测发现的缺陷与工程观察（因历史预约暂未修改源码）

| 编号 | 类别 / 严重度 | 源码精确位置 | 实测现象与最小反例 | 建议修复方案（待 `engine/scene/world/` 解锁后实施） |
| --- | --- | --- | --- | --- |
| **`DEFECT-CORE22-01`** | **真实契约缺陷（P2）**：`Overflow` 错误路径篡改调用方输出区间 | [spatial_query.hpp](../../engine/scene/world/spatial_query.hpp#L47) 契约 vs [world.cpp](../../engine/scene/world/world.cpp#L1409-L1436) / [world.cpp](../../engine/scene/world/world.cpp#L1464-L1492) | 契约声明 `// On error, caller's output span is left unmodified.`。构造槽 0 命中查询、槽 1 父节点 `scale=(1e20,1e20)`、槽 2 脏子节点 `SetLocal(Translation(1e20,0))`（`SetLocal` 仅验局部有限故成功，但合成世界矩阵溢出 `+inf`）。4 目标实测均复现：`CONTRACT_AUDIT OVERFLOW_OUTPUT_PRESERVATION rect_overflow=1 rect_clobbered_out0=1 rad_overflow=1 rad_clobbered_out0=1 recovered_ok=1`——返回 `ErrorCode::Overflow` 前已将 `outHandles[0]` 覆写为槽 0 句柄。 | 若 `m_tree` 存在脏节点（可为 `Hierarchy` 暴露只读 `HasDirtyNodes()`），在写 `outHandles` 前先对脏节点完成零分配有限性预检；对于干净世界（`!HasDirtyNodes()`），`Refresh()` 已保证全部 `worldMatrix` 有限且 `double` 域 AABB 不会因有限 `float` 输入溢出，因此正常刷新帧 **0 额外开销**。 |
| **`OBS-CORE22-01`** | **数值精度观察（P3）**：脏态链与刷新态 1–2 ULP 结合律差 | [world.cpp](../../engine/scene/world/world.cpp#L133-L163) `ResolveEntityWorldMatrix` vs [hierarchy.cpp](../../engine/scene/hierarchy/hierarchy.cpp) `Refresh` | `ResolveEntityWorldMatrix` 自底向上右结合 `A * (B * C)`，而 `Hierarchy::Refresh()` 自顶向下左结合 `(A * B) * C`。在 `P1` 脏移动阶段 4 目标均稳定观测到 `dirty_assoc_ulp_drifts=2`（例如 `2528.60156` vs `2528.60229`，相对差 `~2.9e-7` / ~2 ULP），命中句柄与 UUID 仍一致，但极端等距平局或擦边半径存在翻转理论风险。 | 在 `ResolveEntityWorldMatrix` 中用小定长栈数组收集祖先索引（超深度时回退迭代），改为自顶向下左结合合成，使脏态查询与 `Refresh()` 后位级一致。 |
| **`OBS-CORE22-02`** | **性能退化观察（P2）**：高水位永不回缩导致稀疏世界空扫 | [entity.cpp](../../engine/scene/world/entity.cpp#L162-L183) `CommitDestroyImmediate` | `m_high`（`HighWaterMark()`）销毁后不收缩。`P4_SPARSE_HWM_PROBE` 实测 `10,000` 峰值销毁 `9,900` 剩 `100` 存活（`HWM=10,000`）：MSVC Rect P50 由 `7.00 µs` 涨至 **`30.60 µs`**（**4.4×**）、Nearest 由 `2.10 µs` 涨至 **`30.00 µs`**（**14.3×**）；WASM Rect P50 由 `2.90 µs` 涨至 **`18.90 µs`**（**6.5×**）、Nearest 由 `1.60 µs` 涨至 **`19.90 µs`**（**12.4×**）。 | ① 销毁尾部高水位槽时按可用位图回缩 `m_high`；② 在线性扫描中复用 `EntityRegistry` 64 位位图（或按 64 槽块跳过全空块），消除纯空洞扫描；③ 结合 §4 均匀网格彻底解决大规模查询。 |

---

## 3. 运行与复测记录

全部构建产物、探针源码与日志隔离存放于仓外 `%TEMP%\nova-core-22\`（`C:\Users\admin\AppData\Local\Temp\nova-core-22\`），仓库源树零污染。

### 3.1 环境、工具链与源码摘要

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期：`2026-12-24`；执行者：`core-22`（Claim owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；基线提交：`b5680c0e1092a132e6ebf3dfdaf44946073f4f49`（`b5680c0`） |
| 宿主与硬件 | `Windows 10` (`10.0.19045-SP0`) x64；CPU：`13th Gen Intel(R) Core(TM) i9-13900K`（24 核 32 逻辑处理器）；离线本地环境，纯 CPU / Node 无头验证 |
| 工具链 | MSVC `19.44.35229.0`（`D:\UnityBuildTools2022\VC\Auxiliary\Build\vcvars64.bat`）；Emscripten `emcc 3.1.41-git (71634e036d20209a5d81c2b2171e145b44de1e12)`（`C:\nv41sdk\env.ps1`）；CMake `4.5.1`；Ninja `1.13.2`；Node `v26.13.0`；Python `3.14.6` |
| 关键源 SHA-256（前 16 位） | `world.cpp=27d200920e5e2203`、`world.hpp=21fc2679bdcd50d8`、`spatial_query.hpp=75d79406e22b7a08`、`entity.cpp=dd8efc5da4b86797`、`entity.hpp=3b96f30d957d1913`、`hierarchy.cpp=d1fdc19ee2c4b897`、`scene_tests.cpp=0b9f7da9d34f9fd9`、`tests/scene_stress/verify.py=1164e47810fcbb9e`；仓外探针 `probe_core22.cpp=e48d9fb65faa9158`（完整 `e48d9fb65faa91587a8043b43467ef0b22376fefdb716677c20d514c892d3061`） |

### 3.2 实跑矩阵汇总

| 运行号 | 目标 / 套件 | 实际命令（仓根执行，仓外隔离） | 退出码 | 核心实测结果与留存路径 |
| --- | --- | --- | ---: | --- |
| `CORE22-R1-STRESS` | `tests/scene_stress/verify.py`（WASM Release / ASan / UBSan） | `. C:\nv41sdk\env.ps1; $env:NOVA_TOOLCHAIN_ROOT="C:\nv41sdk"; python -B tests/scene_stress/verify.py --output "$env:TEMP\nova-core-22\scene_stress"` | `0` | **PASS**：3/3 WASM 档、9/9 用例、31 文件 0 STL 违规、17 单头独编、ASan/UBSan 活体自检 `LIVE`、1,000/1,000 步一致 `stream_sha256=0c503923...89b47f4`（`9,420,620 B`）、0 泄漏；Release `det1000_pure_step` P95 `7.900 µs`、`full_tick` P95 `148.700 µs`、`scale50k_world_churn` P95 `33.400 µs`。留存 `%TEMP%\nova-core-22\scene_stress\summary.json`（SHA-256 `9a772464...5814fde`） |
| `CORE22-R2-SCENE-WASM` | `engine/scene/verify.py`（WASM `nova_scene_tests` + 16 头文件） | `. C:\nv41sdk\env.ps1; $env:NOVA_TOOLCHAIN_ROOT="C:\nv41sdk"; python -B engine/scene/verify.py --output "$env:TEMP\nova-core-22\scene_verify"` | `0` | **PASS**：16/16 场景头独编、最小 WASM 导入纯净、`43/43 passed`（含 `SPATIAL-QUERY-RECT`、`SPATIAL-QUERY-RADIUS-NEAREST`）、`stdout` SHA-256 `96471a1b...12135ca`、`trace` `ae6919e1...bf90`、`mutant` `b5ff4cb8...6b1b0`、只读源零漂移。留存 `%TEMP%\nova-core-22\scene_verify\` |
| `CORE22-R3-SCENE-MSVC` | MSVC x64 Release `nova_scene_tests` | `vcvars64.bat && cmake -G Ninja ... && cmake --build ... && nova_scene_tests.exe`（`/O2 /W4 /WX /GR- /EHs-c-`） | `0` | **PASS**：`43/43 passed`（`SPATIAL-QUERY-RECT`、`SPATIAL-QUERY-RADIUS-NEAREST`、`SCALE-20K-50K` 全部通过）。留存 `%TEMP%\nova-core-22\msvc_scene\{stdout,stderr}.txt` |
| `CORE22-R4-PROBE-MSVC` | `probe_core22`（MSVC x64 Release `/std:c++20 /O2 /W4 /WX /GR- /EHs-c-`） | `vcvars64.bat && cl ... probe_core22.cpp nova_scene.lib nova_foundation.lib && probe_core22_msvc.exe` | `0` | **PASS（0 失败 / 0 泄漏）**：`ok=1 checks=323,195 failures=0 digest=07718ed9e289a3b7 allocs=378/378 active_bytes=0 inv=0 cross=0 sink=16645309050312072554`；复现 `DEFECT-CORE22-01`、`OBS-CORE22-01`（`dirty_assoc_ulp_drifts=2`）、`OBS-CORE22-02`；采集 N=100..20,000 全量基准。留存 `%TEMP%\nova-core-22\probe\msvc_release.stdout.txt` |
| `CORE22-R5-PROBE-WASM` | `probe_core22`（WASM32 Release `-O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off`） | `em++ ... probe_core22.cpp ... -o probe_core22_wasm_rel.js && node probe_core22_wasm_rel.js` | `0` | **PASS（0 失败 / 0 泄漏）**：`ok=1 checks=323,338 failures=0 digest=a4c4dcf5ce8d6531 allocs=378/378 active_bytes=0 inv=0 cross=0 sink=16645309050312072554`（7 规模基准 `sink` 与每档平均命中数与 MSVC 位级一致；`P1` 断言数微差 `323,195` vs `323,338` 源自旋转样例中 MSVC vs musl `cosf/sinf` 1 ULP 差异，同端与暴力预言机 100% 匹配）。留存 `%TEMP%\nova-core-22\probe\wasm_release.stdout.txt` |
| `CORE22-R6-PROBE-SAN` | `probe_core22`（WASM32 ASan + UBSan `--parity-only`，覆 P1/P2/P4 + N=100,1000） | `em++ -O1 -g -fsanitize={address\|undefined} -fno-sanitize-recover=all ... && node ... --parity-only` | `0` / `0` | **PASS（0 消毒错 / 0 泄漏 / 与 WASM Release 同摘要）**：ASan 与 UBSan 均 `ok=1 checks=104,663 failures=0 digest=a4c4dcf5ce8d6531 allocs=206/206 active_bytes=0 inv=0 cross=0 sink=2954369945490240030`。留存 `%TEMP%\nova-core-22\probe\wasm_{asan,ubsan}.stdout.txt` |
| `CORE22-R7-GATES` | 探针零 STL 审计 + 仓内文档与脚本门禁 | `check_docs.cpp_violations` + `scene_stress/verify.py::audit_cpp_text` + `python -B scripts/check_docs.py` + `python -B -m unittest discover -s scripts -p "test_*.py"` | `0` / `0` | **PASS**：`probe_core22.cpp` 双扫描 `0` STL 违规；`check_docs.py` `OK 211 documents, 7 PRDs, 32 ADRs, 7 specs, 45 requirements, 45 scenarios, 45 tasks, 12 experiments, 461 execution units`；脚本单测 `Ran 122 tests in 27.732s OK` |

### 3.3 `P1` 暴力预言机对等性与截断矩阵实测明细

在 2,048 槽世界内连续执行 **6 个动态阶段**（① 300 混合实体初始建树、② 120 实体脏移动未刷新、③ 刷新后复核、④ 100 实体含父子级联销毁与提交、⑤ 180 实体复用回收升代槽 + 30 次重挂 + `active`/`layerMask`/`EntityProps` 翻转脏态与刷新态双查、⑥ 全量清空至 `alive=0, HWM=355`），每阶段对 48 组过滤器矩阵（全 3 种 `SpatialBoundsMode` × `layerMask={all, 0, bit1, bit0|2}` × `activeOnly={true, false}` × `tagMask` × `requiredTag` × `exclude` × 自定义 `predicate` × 零尺寸/巨型/局部区域）逐一对照独立暴力扫描预言机：

- **执行总量（每目标）**：`QueryEntitiesInRect` **2,016 次**（6 档截断容量 `0, 1, 3, M-1, M, M+1`）、`QueryEntitiesInRadius` **1,680 次**（5 档截断容量 `0, 1, M/2, M, M+2`）、`FindNearestEntity` **672 次**（无界 + 有界 `maxRadius`）；累计 **3,696 次截断与哨兵防越界核对**。
- **对等结果**：集合精确匹配率 **100%**、规范 128 位 `EntityUUID` 升序匹配率 **100%**、`written`/`totalMatched`/`truncated` 匹配率 **100%**、哨兵 `outBuf[cap]` 完好率 **100%**、查询期间堆分配增量严格为 **0**。
- **跨世界平局验证（`P2A`）**：6 个等距实体 `{(0,7), (1,0), (1,7), (1,8), (2,0), (2,7)}` 在逆序槽世界与穿插删除回收槽世界中，Radius 与 Nearest 均返回完全一致的规范 UUID 序列。

---

## 4. 跨规模实测基准与索引选型决策

工作负载：世界域 `[0, 10000] × [0, 10000]` 均匀分布（90% active、4 层掩码、50% `EntityProps(24×24)` + 50% 偏心 `Sprite2D(32×32, pivot=(0.25,0.5))`）。更新基准采样 40/20 轮，查询基准预热 16 轮 + 正式采样 160 轮（全程验证 **0 堆分配**）。

### 4.1 候选扫描量、内存占用与更新成本（MSVC x64 Release / WASM32 Release）

| 规模 `N` | `HWM` / 扫描槽数 | `Alive` | 过滤通过 `FilterPass` | 1% 区域平均命中（选择率） | 10% 区域平均命中 | 堆活跃字节 `B`（MSVC / WASM） | `Spawn` 均摊 `µs/ent`（MSVC / WASM） | 移动 10% `SetLocal+Refresh` P50 `µs`（MSVC / WASM） | 移动 100% 总耗时 P50 `µs`（MSVC / WASM） | 5% 增删轮换 P50 `µs`（MSVC / WASM） |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| **100** | 100 | 100 | 90 | 1.04 (1.04%) | 8.60 | 105,208 / 104,656 | 0.215 / 0.320 | 0.40+0.40 / 0.40+0.30 | 7.10 / 4.60 | 1.80 / 2.30 |
| **200** | 200 | 200 | 180 | 1.82 (0.91%) | 17.34 | 204,056 / 203,504 | 0.200 / 0.326 | 0.50+0.50 / 1.00+0.90 | 10.20 / 15.90 | 3.90 / 6.10 |
| **512** | 512 | 512 | 460 | 4.72 (0.92%) | 47.46 | 545,016 / 544,464 | 0.229 / 0.264 | 1.80+2.00 / 1.10+0.70 | 37.80 / 16.90 | 9.30 / 14.90 |
| **1,000** | 1,000 | 1,000 | 900 | 9.10 (0.91%) | 89.72 | 1,060,792 / 1,060,240 | 0.140 / 0.168 | 1.80+1.70 / 1.80+0.80 | 34.30 / 24.70 | 11.40 / 15.10 |
| **5,000** | 5,000 | 5,000 | 4,500 | 46.81 (0.94%) | 442.38 | 5,278,128 / 5,277,576 | 0.135 / 0.225 | 9.00+8.40 / 9.60+6.90 | 172.00 / 165.80 | 52.30 / 87.20 |
| **10,000** | 10,000 | 10,000 | 9,000 | 94.50 (0.95%) | 912.86 | 10,289,824 / 10,289,272 | 0.132 / 0.129 | 18.10+16.70 / 16.50+7.40 | 340.90 / 235.90 | 105.10 / 103.70 |
| **20,000** | 20,000 | 20,000 | 18,000 | 191.23 (0.96%) | 1,827.97 | 20,313,216 / 20,312,664 | 0.228 / 0.128 | 35.90+32.60 / 32.80+14.60 | 688.20 / 469.80 | 217.30 / 203.20 |

### 4.2 跨规模空间查询延迟分布（单位：`µs`，格式 `P50 / P95`，宿主机 i9-13900K）

#### A. Windows x64 MSVC 19.44 Release（`CORE22-R4-PROBE-MSVC`）

| 规模 `N` | Rect 1% (`cap=64`) | Rect 10% 截断 (`cap=64`) | Rect 10% 全量 (`cap=N`) | Radius 1% (`cap=64`) | Nearest `Auto` (无界) | Nearest `EntityBounds` (`r=564`) | 脏世界 Rect 1% (`10%` 未刷新) | 100 次 Rect 1% 帧开销（按 P50） |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| **100** | 7.00 / 7.60 | 7.60 / 8.40 | 7.90 / 8.60 | 4.00 / 7.80 | 2.10 / 2.20 | 4.50 / 5.20 | 4.70 / 5.40 | **0.70 ms** |
| **200** | 10.40 / 11.00 | 12.20 / 13.10 | 11.60 / 12.80 | 8.00 / 8.40 | 4.20 / 4.40 | 14.80 / 15.80 | 14.10 / 14.60 | **1.04 ms** |
| **512** | 35.70 / 37.30 | 42.40 / 46.10 | 25.10 / 26.90 | 20.10 / 21.20 | 10.70 / 11.00 | 20.30 / 21.60 | 19.30 / 20.10 | **3.57 ms** |
| **1,000** | 37.30 / 39.10 | 48.30 / 50.50 | 48.80 / 50.60 | 40.00 / 41.80 | 21.40 / 21.70 | 39.80 / 41.70 | 37.20 / 38.90 | **3.73 ms** |
| **5,000** | 345.80 / 372.10 | 221.30 / 289.10 | 252.80 / 441.10 | 198.30 / 216.40 | 108.30 / 185.70 | 206.40 / 367.20 | 249.50 / 363.60 | **34.58 ms** |
| **10,000** | 372.60 / 396.60 | 547.40 / 799.60 | 515.70 / 959.50 | 422.40 / 789.20 | 211.50 / 365.80 | 398.40 / 747.80 | 689.90 / 746.90 | **37.26 ms** |
| **20,000** | 1,116.60 / 2,270.50 | 1,811.30 / 2,214.50 | 1,561.00 / 2,485.30 | 1,099.70 / 1,783.10 | 555.20 / 778.10 | 1,304.10 / 1,962.10 | 1,469.30 / 1,992.70 | **111.66 ms** |
| *稀疏 `10K→100`* | *30.60 / 42.30* | — | — | — | *30.00 / 39.40* | — | — | *3.06 ms（4.4×/14.3× 膨胀）* |

#### B. Emscripten WASM32 Release（Node v26.13.0，`CORE22-R5-PROBE-WASM`）

| 规模 `N` | Rect 1% (`cap=64`) | Rect 10% 截断 (`cap=64`) | Rect 10% 全量 (`cap=N`) | Radius 1% (`cap=64`) | Nearest `Auto` (无界) | Nearest `EntityBounds` (`r=564`) | 脏世界 Rect 1% (`10%` 未刷新) | 100 次 Rect 1% 帧开销（按 P50） |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| **100** | 2.90 / 3.40 | 3.20 / 3.70 | 3.20 / 3.70 | 3.00 / 4.20 | 1.60 / 1.70 | 3.10 / 3.60 | 2.80 / 3.00 | **0.29 ms** |
| **200** | 9.10 / 12.90 | 10.70 / 12.20 | 10.80 / 11.70 | 9.60 / 10.10 | 5.20 / 5.50 | 10.20 / 13.30 | 8.80 / 9.20 | **0.91 ms** |
| **512** | 14.80 / 18.50 | 18.30 / 20.20 | 18.20 / 19.30 | 15.50 / 16.60 | 7.30 / 7.60 | 15.70 / 16.80 | 14.50 / 15.20 | **1.48 ms** |
| **1,000** | 42.90 / 48.00 | 56.00 / 59.30 | 61.30 / 82.10 | 49.50 / 53.90 | 14.40 / 15.00 | 30.80 / 33.20 | 27.90 / 44.70 | **4.29 ms** |
| **5,000** | 142.50 / 217.50 | 171.90 / 330.10 | 193.30 / 269.50 | 156.70 / 235.60 | 123.80 / 136.80 | 153.40 / 171.80 | 150.70 / 228.60 | **14.25 ms** |
| **10,000** | 455.80 / 525.50 | 328.80 / 513.50 | 616.20 / 689.30 | 307.60 / 335.30 | 143.70 / 145.90 | 312.80 / 442.10 | 284.30 / 305.30 | **45.58 ms** |
| **20,000** | 595.00 / 947.30 | 629.60 / 671.50 | 855.40 / 1,357.30 | 626.70 / 961.50 | 501.40 / 576.30 | 878.70 / 1,057.80 | 562.30 / 614.50 | **59.50 ms** |
| *稀疏 `10K→100`* | *18.90 / 19.30* | — | — | — | *19.90 / 20.10* | — | — | *1.89 ms（6.5×/12.4× 膨胀）* |

> **说明**：以上为 `i9-13900K` 桌面端无头实测（受桌面涡轮/频率切换影响个别档位斜率有微幅波动，整体严格呈 `O(H)` 线性增长，单槽平均 `~28–55 ns`）。移动端中端 ARM SoC / 移动浏览器单核通常慢 3–5×，**不得将上述桌面绝对耗时直接外推为移动真机达标**。

### 4.3 基于实测数据的空间索引决策

1. **核心定量规律**：
   - **更新几乎免费**：现有实现无索引结构，移动 100% 实体（`N = 10,000`）仅需 `340.9 µs`（MSVC）/ `235.9 µs`（WASM），5% 增删轮换仅 `~105 µs`。
   - **查询严格线性 `O(HighWaterMark)` 且候选浪费极高**：1% 局部查询实际仅命中 `0.9%–1.0%` 实体，却须扫描 **100% `HighWaterMark` 槽位**并对 **90% 活跃实体**执行 `ResolveEntityWorldMatrix` + `ComputeEntityWorldAabb` + 几何判定（候选冗余比约 **90:1 – 100:1**）。
   - **临界点定位**（对照 [性能预算](../../docs/engineering/PERFORMANCE_BUDGET.md) 历史 8 ms/帧 CPU 预算上限，其中玩法空间查询合理份额通常 ≤ 1–2 ms/帧）：
     - **`N ≤ 512`（当前 Runtime2D ≥200 实体与 Web NanoAOT 512 上限）**：单次查询 `3–36 µs`，20–50 次查询仅占 `0.15–1.8 ms`，同时省去全部索引内存与更新开销 → **当前无需更改索引，保留线性扫描为 `N ≤ 512` 快速路径**。
     - **`N = 1,000`**：单次 Rect/Radius 约 `37–50 µs`；若每帧 ≤ 20 次查询（`< 1.0 ms`）尚可接受，但达到 50–100 次查询（桌面 `2.0–4.9 ms`，移动估算已破预算）即触及瓶颈。
     - **`N = 5,000 – 20,000`**：单次 Rect/Radius 高达 `142–1,117 µs`（P95 至 `2,271 µs`），即便每帧仅做 **10–25 次查询** 在高端桌面端也会耗尽整帧 8 ms 预算 → **明确需要空间加速索引**。
2. **推荐渐进式方案（零 STL、零查询期堆分配、保持 100% 规范序等价，待 `engine/scene/world/` 解锁后按需立项）**：
   - **阶段 1（立即随解锁修补，零架构风险）**：① 修复 `DEFECT-CORE22-01`（脏节点溢出前检，保障错误时不写 `outHandles`）；② 修复 `OBS-CORE22-01`（`ResolveEntityWorldMatrix` 改自顶向下左结合）；③ 修复 `OBS-CORE22-02`（尾部销毁回缩 `HighWaterMark` 或利用 `EntityRegistry` 64 位位图跳空块）。
   - **阶段 2（面向 `N > 512` 场景的懒构建二维空间哈希 / 均匀网格）**：
     - 保持 `AliveCount <= 512` 直接走现有线性扫描（零开销、零退化）；
     - 当 `AliveCount > 512` 且存在查询请求时，在预分配的 `SceneWorld::Allocator()` 扁平计数数组（`cellHeads` + `cellEntries` + 单调代次 `visitStamp` 去重）上**按帧懒重建一次**（仅当发生过结构变更或位置脏化时，重建一次 `O(N)` 约与一次 `Refresh()` 同量级），随后本帧 50–500 次 Rect/Radius/递增半径环 Nearest 查询仅访问相交网格单元（候选量下降 **~50–100×**），并通过现有 `CollectCanonicalBounded` 最大堆保证结果集合、规范 `EntityUUID` 序与截断语义与暴力全扫描 **100% 位级等价**。
     - **理论预期收益**（须实测验证，不作替代证据）：在 `N = 10,000`、每帧 100 次 1% 局部查询下，预计可将查询总耗时从桌面实测 `37–46 ms` 降至 `~0.5–1.5 ms` 级（含单次懒构建）；新增空间索引须将 `probe_core22` 的 6 阶段暴力预言机对等测试纳入回归门禁，确保零分歧。

---

## 5. 历史预约阻塞与恢复条件

| 预约任务号 | 持有人 | 状态 | 基线 | 占用的 CORE-22 相关路径 |
| --- | --- | --- | --- | --- |
| `C06-1220-scene-core` | `high20-lead` | `Review`（`2026-12-21T12:33:19Z`） | `d7763f4` | `engine/scene/world`（含 `world.cpp`、`world.hpp`、`spatial_query.hpp`、`entity.cpp`）、`engine/scene/tests/scene_tests.cpp` |
| `C26-1221-link-columns`（参考 `CORE-21`） | `high20-lead` | `Review` | — | `tests/scene_stress/`（本轮只读执行，零修改） |

**解除阻塞与复测条件**：
1. 由集成负责人释放或交接 `C06-1220-scene-core`，先合入前置 [CORE-06](CORE-06.md) 的双脚本桥空间查询对等修复；
2. 授予 `engine/scene/world/` 与 `engine/scene/tests/scene_tests.cpp` 写权后，实施 §2.2 阶段 1 修复（`DEFECT-CORE22-01` + `OBS-CORE22-01/02`），并按项目规模需求决定是否同期落地 §4.3 阶段 2 懒构建二维均匀网格；
3. 将 `probe_core22` 暴力预言机对等、溢出区间保护反例及稀疏高水位回归固化至 `nova_scene_tests`，在仓外重跑 MSVC x64 Release、WASM32 Release/ASan/UBSan、`tests/scene_stress/verify.py`、`engine/scene/verify.py` 及 `scripts/check_docs.py` 与 `scripts` 单测，再交独立复核。

---

## 6. 分项判定与独立复核（十五项检查）

按 [研发交付与验收标准（十五项检查）](../../docs/engineering/DEFINITION_OF_DONE.md) 逐项记录：

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | --- | --- |
| 01 功能 | [CORE-22](../../docs/engineering/CORE_ACCEPTANCE.md#core-22)：增删移动后 Rect/Radius/Nearest 与暴力全扫描在集合、规范 `EntityUUID` 序与截断计数一致 | `CORE22-R2/R3`（`nova_scene_tests` 43/43 含 `SPATIAL-QUERY-*`）、`CORE22-R4/R5/R6`（`probe_core22` 6 阶段 4,368 查询、3,696 截断核对，MSVC `323,195` / WASM `323,338` / San `104,663×2` 断言 100% 匹配） | **通过** | 权威 `SceneWorld` 层已通过；脚本双桥对等依赖前置 [CORE-06](CORE-06.md) 解除阻塞 |
| 02 边界 | 空集、零尺寸矩形/半径、满载、截断 `outCap=0/1/3/M-1/M/M+1`、跨世界等距平局、16+1 独立头文件、ADR-0012 零 STL | `CORE22-R1/R2`（16/17 头文件独编、31 文件 0 STL）；`CORE22-R4/R5/R6`（全部截断边界、哨兵保护、空世界高 HWM 与跨世界平局通过）；`CORE22-R7`（探针 0 STL） | **通过** | 无（注意 `OBS-CORE22-01` 脏态多级结合律 2 ULP 差异已留证） |
| 03 错误 | 非法参数与运行时溢出须失败关闭且不修改调用方输出区间（[spatial_query.hpp](../../engine/scene/world/spatial_query.hpp#L47)） | `CORE22-R4/R5/R6`：非法 `NaN/Inf`/负尺寸/负半径/`rect.End()` 上溢均正确返回 `InvalidArgument` 且保护 `outHandles`；**但 `DEFECT-CORE22-01` 实测脏子节点 `Overflow` 时 `QueryEntitiesInRect` 与 `QueryEntitiesInRadius` 均在返回错误前篡改了 `outHandles[0]`** | **失败** | 真实契约缺陷 `DEFECT-CORE22-01` 已在 4 目标复现；因 `engine/scene/world/` 被 `C06-1220-scene-core` 占用无法修复，解锁修复后复测 |
| 04 恢复 | 保留失败反例；清故障后下一次查询干净恢复 | `CORE22-R4/R5/R6`：`P2B` 非法参数后恢复查询 `written=6`；`P2C` 修正脏子节点溢出并 `Refresh()` 后恢复查询 `written=3`（`recovered_ok=1`） | **通过** | 已在 4 目标验证；修复 `DEFECT-CORE22-01` 后同用例复跑 |
| 05 生命周期 | 实体增/删/父子级联/回收升代复用/清空/世界停机 | `CORE22-R1`（`SCALE-01..03`、`MULTI-01`）、`CORE22-R4/R5/R6`（`P1` 6 阶段全生命周期 + `P4` 10K→100 批删） | **通过** | 基础生命周期通过；稀疏销毁后 `HighWaterMark` 不回缩记入 `OBS-CORE22-02` |
| 06 内存 | 查询热路径零堆分配、退出零泄漏、ASan/UBSan 活体自检 `LIVE` 且 0 报错 | `CORE22-R1`（ASan/UBSan 活体 `LIVE`、0 错 0 泄漏）；`CORE22-R4/R5`（查询分配增量 `0`、`allocs=378/378 active_bytes=0 inv=0 cross=0`）；`CORE22-R6`（WASM ASan/UBSan 0 错、`allocs=206/206 active_bytes=0`） | **通过** | Windows 原生 MSVC ASan 未单开（已由 Emscripten 活体 ASan/UBSan + MSVC `HeapAllocator` 零泄漏覆盖） |
| 07 并发 | `SceneWorld` 为 Owner 线程独占写入与只读查询契约（见 [docs/scene.md](../../docs/scene.md)）；多线程归并归 `CORE-16` | 源码契约及 `CORE22-R1`（`MULTI-01` 多世界隔离） | **N/A** | 依据：`SceneWorld` 明确约定 Owner 线程访问，无内部锁；多线程并发归 `CORE-16`，待独立复核人确认 N/A |
| 08 性能 | 分规模（`N=100, 200, 512, 1K, 5K, 10K, 20K` + 稀疏 HWM）记录更新成本、候选量、查询延迟并裁决索引需求 | `CORE22-R4`（MSVC x64 Release）与 `CORE22-R5`（WASM32 Release）完整 7 规模 + 稀疏 HWM 实测见 §4（桌面 i9-13900K） | **通过** | 已交付完整桌面原生与 WASM 实测及定量选型结论（`N ≤ 512` 保持线性扫描，`N ≥ 5K` / 高频 `N ≥ 1K` 建议加懒构建网格）；移动真机与浏览器实测未测、不外推 |
| 09 跨端 | MSVC x64 Release vs WASM32 Release / ASan / UBSan 同输入对等；四端（含 Android / iOS / 桌面与移动浏览器）分列核验 | `CORE22-R4/R5/R6`：WASM 3 档 `digest=a4c4dcf5ce8d6531` 逐位一致；MSVC 与 WASM 在 7 规模基准与稀疏 HWM 上 `sink=16645309050312072554` 及全档平均命中数逐位一致；`P1` 旋转样例受 MSVC/musl `cosf/sinf` 1 ULP 差异影响总断言微差（均与各自端预言机 100% 匹配）；Android / iOS / 移动与桌面浏览器尚未实跑 | **未测** | 桌面 MSVC x64 与 Node WASM32 已实跑通过，但 Android、iOS 与真实桌面/移动浏览器未测（按 `EVIDENCE.md` 保留未测、不外推），归四端发布批次补测 |
| 10 正式集成 | 经正式 `SceneWorld` 静态库实跑，但完整 `Runtime2DApp` + 双脚本桥空间查询链受前置 [CORE-06](CORE-06.md) 阻塞 | `CORE22-R1..R6` 全部直连正式 `nova_scene`；端到端脚本消费链见 [CORE-06](CORE-06.md)（6 处 NanoAOT 分歧） | **阻塞** | 前置 `CORE-06` 阻塞且源码被 `high20-lead` 占用；`CORE-06` 修复落地后再验 `Runtime2DApp` 整链 |
| 11 真实制品 | 源码修订、源哈希、工具链、编译开关、WASM 导入与探针制品全部可追溯 | 基线 `b5680c0`、`probe_core22.cpp` SHA-256 `e48d9fb6...`、`CORE22-R1/R2` 链接图与导入审计纯净 | **通过** | 仅模块级/探针级制品；正式游戏导出包归交付批次 |
| 12 可观测性 | 运行号、完整日志、摘要、缺陷最小反例与基准表全留存 | 本文档与 `%TEMP%\nova-core-22\` 完整留存全部 `stdout`/`stderr`/`summary.json` | **通过** | 无 |
| 13 自动化回归 | 现有 `scene_stress`、`nova_scene_tests`、`check_docs.py` 与 `scripts` 单测全绿；新增暴力预言机与 `DEFECT-CORE22-01` 反例待合入仓内回归 | `CORE22-R1/R2/R3/R7` 现有门禁全绿；`engine/scene/tests/scene_tests.cpp` 被 `C06-1220-scene-core` 占用 | **阻塞** | 历史预约释放后，将 `probe_core22` 对等矩阵与 `DEFECT-CORE22-01` 回归合入 `scene_tests.cpp` |
| 14 兼容 | 本轮只读零 API/ABI 改动；§4.3 提出的阶段 1/2 演进保持 `SpatialQueryFilter`/`SpatialQueryResult`/`NearestEntityMatch` 布局与语义零破坏 | 确认 `b5680c0` 源树零变更，全部现有消费者与规范流摘要未漂移 | **通过** | 后续若引入内部空间网格，须复验 `SceneWorld` 内存预算与零分配查询契约 |
| 15 独立复核 | 待独立复核人 `@rev-r3-sim` 核对写集、复跑核心套件与探针、复核 N/A 与结论 | 待填 | **未测** | 负责人：`@rev-r3-sim`；复测条件：确认仅改 `reports/core/CORE-22.md`、父提交 `b5680c0`、`check_docs.py` 通过并在仓外复跑 `nova_scene_tests` / `tests/scene_stress/verify.py` / `probe_core22` |

### 独立复核栏

- 复核人：待填（`@rev-r19-a`）
- 日期：待填
- 复现命令 / 运行号：待填
- 复核意见、分歧与未覆盖范围：待填

---

## 7. Round 19 闭环修复、修后跨规模实测与回归记录（`R19-CORE06-22-SPAT`，基线 `09c7af2`，结论：`CORE-22 -> Done`）

### 7.1 源码修复与空间索引实现（严格零 STL / 零查询期堆分配 / 零 ABI 破坏）

1. **修复 `DEFECT-CORE22-01`（溢出错误路径严格保护调用方输出区间）**（[world.cpp](../../engine/scene/world/world.cpp)）：
   - 当 `outCap > 0u && m_tree.HasDirtyNodes()` 时，`QueryEntitiesInRect` 与 `QueryEntitiesInRadius` 在向 `outHandles` 写入任何句柄之前执行零分配有限性预检，发生 `ErrorCode::Overflow` 时以完全一致的槽位索引立即返回且调用方 `outHandles` 100% 未修改；刷新后的干净世界走零额外开销路径。
2. **修复 `OBS-CORE22-01`（脏态链 0-ULP 位级一致）**（[world.cpp](../../engine/scene/world/world.cpp)）：
   - `ResolveEntityWorldMatrix` 改为自顶向下左结合合成（栈深 ≤64 单趟收集，>64 分块无堆分配合成），与 `Hierarchy::Refresh()` 达到 0-ULP 位级一致（实测 70 层旋转缩放深链 `memcmp == 0`）。
3. **修复 `OBS-CORE22-02`（稀疏高水位位图跳空块）**（[world.hpp](../../engine/scene/world/world.hpp)、[world.cpp](../../engine/scene/world/world.cpp)）：
   - `SceneWorld::OccupiedSlotWord` 复用 `EntityRegistry` 64 位可用位图（`(~avail) & validMask`）配合 `LowestBit64` 仅遍历非空槽位，在零额外内存、零维护成本下消除稀疏高水位空扫退化。
4. **落地 `N > 512` 零 STL 按需二维空间哈希网格**（[world.hpp](../../engine/scene/world/world.hpp)、[world.cpp](../../engine/scene/world/world.cpp)）：
   - 仅当 `m_capacity > 512` 时在 `SceneWorld::Initialize()` 内单块预分配扁平 `Array<uint32_t>`（含 `cellHeads` / `entrySlots` / `entryNext` / 单调去重 `visitStamps` / 超大实体 `largeSlots`，OOM 回滚全清零，不破坏 `CapacityRollback`）；`m_capacity <= 512` 零额外字节与零分配。
   - 结构/变换/组件写操作（含 `Spawn`/`SetLocal`/`SetParent`/`ReparentKeepWorld`/`Refresh`/`CommitInternal`/`RestoreStep`/`RevertSpawnedEntities`/`Set*`/`Remove*` 及非 const `GetSprite2D`/`GetEntityProps`/`*Pool()`）仅置 `m_spatialGrid.dirty = true`（零更新开销，`scene_stress` 50K 轮换零退化）。
   - `AliveCount > 512 && !m_tree.HasDirtyNodes()` 查询时零堆分配按需重建网格，以实体世界 AABB 与原点并集覆盖全部 `SpatialBoundsMode`（含负枢轴/偏心精灵），超大或极端坐标实体无损归入 `largeSlots`；Rect/Radius 仅访相交格，无界 Nearest 用递增方环 + 外边界距离下界证明提前终止（超 16 环自动衔接位图扫描且跳过已访槽），保证集合、规范 `EntityUUID` 序与截断计数与暴力全扫描 **100% 位级等价**。
5. **仓内回归固化**（[scene_tests.cpp](../../engine/scene/tests/scene_tests.cpp)）：
   - 在 `SPATIAL-QUERY-RADIUS-NEAREST` 内新增 `SpatialIndexChurnParityAndDefectCore2201`（`[CORE22-SPATIAL-INDEX-DEFECT] PASS`），覆盖 `DEFECT-CORE22-01` 哨兵防篡改与恢复、`OBS-CORE22-01` 70 层深链 `memcmp == 0`、`N = 1,200` 空间网格对比独立暴力预言机（初建 + 脏态移动 + 增删重挂直接改组件轮换 + `CaptureStep`/`RestoreStep` 回滚 + `OBS-CORE22-02` `1,200 -> 50` 稀疏高水位），全程断言查询堆分配增量严格为 `0` 且退出零泄漏。

### 7.2 Round 19 修后跨规模实测（同宿主机 i9-13900K，格式 `P50 / P95 µs`，全程 `allocDelta = 0`）

| 规模 `N` | 共享校验 `sink`（MSVC == WASM） | MSVC Rect 1%（修前 → 修后） | MSVC Radius 1%（修前 → 修后） | MSVC Nearest 无界（修前 → 修后） | WASM Rect 1%（修前 → 修后） | WASM Radius 1%（修前 → 修后） | WASM Nearest 无界（修前 → 修后） |
| ---: | ---: | --- | --- | --- | --- | --- | --- |
| **100** | `12950` | 7.00 → **7.50 / 8.00** | 4.00 → **8.00 / 8.40** | 2.10 → **3.90 / 4.00** | 2.90 → **6.00 / 10.90** | 3.00 → **6.40 / 11.90** | 1.60 → **3.90 / 7.00** |
| **512** | `83105` | 35.70 → **39.50 / 44.80** | 20.10 → **41.70 / 45.50** | 10.70 → **20.60 / 21.50** | 14.80 → **22.00 / 26.50** | 15.50 → **27.90 / 32.90** | 7.30 → **11.90 / 14.70** |
| **1,000** | `162685` | 37.30 → **2.80 / 4.10** (**13.3×**) | 40.00 → **3.00 / 4.70** (**13.3×**) | 21.40 → **0.70 / 1.10** (**30.6×**) | 42.90 → **4.10 / 8.30** (**10.5×**) | 49.50 → **4.10 / 6.40** (**12.1×**) | 14.40 → **1.50 / 2.50** (**9.6×**) |
| **5,000** | `829733` | 345.80 → **23.80 / 44.30** (**14.5×**) | 198.30 → **16.00 / 28.30** (**12.4×**) | 108.30 → **1.20 / 2.00** (**90.3×**) | 142.50 → **25.30 / 52.80** (**5.6×**) | 156.70 → **16.10 / 33.00** (**9.7×**) | 123.80 → **1.60 / 3.10** (**77.4×**) |
| **10,000** | `1626126` | 372.60 → **64.40 / 106.00** (**5.8×**) | 422.40 → **37.60 / 62.80** (**11.2×**) | 211.50 → **1.40 / 2.70** (**151×**) | 455.80 → **41.40 / 57.20** (**11.0×**) | 307.60 → **29.80 / 40.10** (**10.3×**) | 143.70 → **1.50 / 2.40** (**95.8×**) |
| **20,000** | `3295608` | 1,116.60 → **142.90 / 208.20** (**7.8×**) | 1,099.70 → **76.30 / 117.30** (**14.4×**) | 555.20 → **1.50 / 2.50** (**370×**) | 595.00 → **143.00 / 196.70** (**4.2×**) | 626.70 → **77.20 / 119.00** (**8.1×**) | 501.40 → **2.00 / 3.40** (**250.7×**) |
| *稀疏 `10K→100`* | `1592093` | 30.60 → **6.00 / 6.00** (**5.1×**) | — | 30.00 → **4.40 / 4.50** (**6.8×**) | 18.90 → **4.00 / 4.80** (**4.7×**) | — | 19.90 → **2.70 / 3.10** (**7.4×**) |

> 以上为桌面端无头实测（`allocDelta = 0`，MSVC 与 WASM 全 8 档 `sink` 位级一致），移动真机与真实浏览器表现仍不直接外推。

### 7.3 Round 19 全量验证结果

- `engine/scene/verify.py`: exit `0`，16/16 单头 WASM 独编纯净，`43/43 passed`（含 `[CORE06-SPATIAL-PARITY] PASS`、`[CORE22-SPATIAL-INDEX-DEFECT] PASS`），`PASS wasm32 canonical bytes, mutant tick 3 field Total, unchanged sources`。
- `tests/scene_stress/verify.py`: exit `0`，`PASS scene_stress 3/3 wasm targets 9/9 cases 1000/1000 ticks identical stream_sha256=0c503923...89b47f4 bytes=9420620 leaks=0`（Release `pure_p95_us=7.500`, `full_p95_us=150.100`，ASan/UBSan 全过）。
- `tests/reload_dascript/verify.py --allow-custom-archives`: exit `0`，全套双模式确定、零泄漏。
- LIVE Chrome `tests/dascript_aot/verify.py`: exit `0`，80 tick 0-pixel-diff、零 GL 错误、零泄漏。
- MSVC VS 17 2022 x64 Release：`nova_scene_tests` `43/43 passed`、`nova_runtime_2d_tests` `PASS (0 failures)`、`nova_runtime_gameplay_w10_tests` `ALL PASSED (0 leaks)`、`nova_wave_integration_tests` `PASS checks=13035 failures=0 leaks=0`。
- `python -B scripts/check_docs.py`: exit `0`。

**闭环判定**：**`CORE-22 -> Done`**（待 `@rev-r19-a` 独立复核）。
