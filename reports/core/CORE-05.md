# CORE-05 证据记录：脚本实体完整 128 位身份与双桥近邻查询契约

依据 [任务证据模板](../../docs/templates/EVIDENCE.md)、[验收矩阵 CORE-05](../../docs/engineering/CORE_ACCEPTANCE.md#core-05)、[研发交付与验收标准](../../docs/engineering/DEFINITION_OF_DONE.md) 与 [总纲 §4.1 / §5](../../docs/architecture.md) 编制。本报告为**只读源码核查、实机/WASM 双 VM 反例复现与 ABI 整改设计证据**；受限于目标源码仍被历史 `Review` 预约占用，本轮不修改任何源码或测试文件，结论为 **FAIL（缺陷已在真实 SceneWorld + 真实 daScript 0.6.6 解释器 + 真实 NanoAOT 双桥实测复现） / SOURCE-WRITE BLOCKED**。

---

## 1. 任务与预登记

| 项目 | 内容 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) 领域 **20 Scripting**（兼涉领域 06 Scene、领域 22 Runtime2D）；主责子项 **[CORE-05](../../specs/core-work.md)** / 原工作包 **[C20-01](../../specs/009-industrial/work.md)**；关联子项 **CORE-06**（依赖 CORE-05）、**CORE-27**、**CORE-28**；需求 **[PRD-001 / PRD-006](../../docs/product/PRD.md)**、**FR-009-08**、**TEST-009-08**；认领号 `CORE-05`（owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`，写集仅 `reports/core/CORE-05.md`） |
| 验收范围 | 交付物：`reports/core/CORE-05.md`（缺陷复现原始日志、双桥源码审计、契约整改与迁移方案、阻塞解除条件）。正式消费者：`DasScriptHost2D`（[script_bridge_das.cpp](../../engine/runtime_2d/script_bridge_das.cpp)）、`NanoAotScriptHost2D`（[runtime2d_nano_aot_module.das](../../templates/web/runtime2d_nano_aot_module.das) + [runtime2d_nano_aot_host.cpp.tmpl](../../templates/web/runtime2d_nano_aot_host.cpp.tmpl)）、`Runtime2DApp`（[runtime_script_world.cpp](../../engine/runtime_2d/runtime_script_world.cpp)）。目标平台：Emscripten `wasm32`（Node 无头对照；开发解释档与发行 NanoAOT 档同源双跑）。排除范围：本轮未修改任何源码/模板/测试，不含桌面/移动浏览器图形回归，不含 CORE-06 空间过滤字段（`active`/`layerMask`/偏心精灵）整改。 |
| 预期 | 1. 未命中与合法 128 位 UUID `(high=1, low=0)` 必须严格可区分，且不与失败返回值 `0` 混用（总纲 §4.1 诚实错误与缺失语义）。<br>2. 不同实体 `(1, 7)` 与 `(2, 7)` 必须各自查回完整 128 位 `(high, low)` 身份并修改正确目标，禁止仅凭 `low` 碰撞误伤错误实体。<br>3. 等距排序、世界切换（`WorldKey` 变化）与销毁/失效引用在解释器与 NanoAOT 双桥遵循同一契约；非法参数失败关闭，失败后下一次有效步可干净恢复，堆残留 `active=0 bytes=0`。 |
| 输入 | 1. 现有门禁脚本：[verify_world_bridge.py](../../tests/reload_dascript/verify_world_bridge.py)（输出隔离至 `%TEMP%\nova-core-05\wb`）。<br>2. 仓外独立双 VM 复现脚本：`%TEMP%\nova-core-05\repro\run_repro.py`（输入 `.das` SHA-256 `9ed705106bd83b6682f11f0c31a4f905417fe3dccfe133bb1b3e2322dce9b1b9`；固定 `Pcg32{0x123456789ABCDEF0, 1}`、`fixedDt = 1/60`；接入真实 `SceneWorld` 与 `WorldManager`，分别驱动真实 `DasScriptHost2D` 与真实 `NanoAotScriptHost2D`）。 |

---

## 2. 源码核查与缺陷定位

### 2.1 权威底层身份契约（已完整支持 128 位 UUID + 显式命中标志）

- [engine/scene/world/entity.hpp](../../engine/scene/world/entity.hpp#L44-L53)：`EntityUUID{uint64_t high, low}` 定义 `Valid() { return high || low; }`、`Before(b) { return high != b.high ? high < b.high : low < b.low; }`。**`(high=1, low=0)` 是完全合法的实体身份。**
- [engine/runtime_2d/script_world_api.hpp](../../engine/runtime_2d/script_world_api.hpp#L61-L78)：`ScriptEntityUuid::IsValid()` 定义为 `high != 0u || low != 0u`，`Before()` 按高位优先比较；`ScriptEntityRef{worldKey, handleRaw}` 携带世界代次与本地代际句柄。
- [engine/scene/world/world.cpp](../../engine/scene/world/world.cpp#L1487-L1570) 与 [engine/runtime_2d/runtime_script_world.cpp](../../engine/runtime_2d/runtime_script_world.cpp#L422-L460)：`SceneWorld::FindNearestEntity` 与 `IScriptWorldContext::FindNearestEntity` 均返回 `Result<Optional<...>>`——通过 `Result` 区分错误、通过 `Optional::HasValue()` 区分命中/未命中、通过 `ScriptNearestEntityMatch{ref, uuid{high, low}, worldPosition, distanceSquared}` 完整返回 128 位身份与 `WorldKey`。
- `nova_runtime2d` 其余 Group 2 接口（`find_entity_index_by_uuid`、`entity_uuid_hi`/`lo`、`queue_spawn_entity`、`queue_destroy_entity_by_uuid`、`queue_set_local_transform_by_uuid`、`queue_set_entity_props_by_uuid`、`stage_sprite_visual_by_uuid`）均显式接收完整的 `(uuidHi: uint64, uuidLo: uint64)` 并接受 `(1, 0)`。

### 2.2 双桥缺陷清单（唯一截断与歧义来源）

| 缺陷编号 | 位置与代码片段摘要 | 精确根因 | 可观察故障 |
| --- | --- | --- | --- |
| **DEF-05-A** | [script_bridge_das.cpp](../../engine/runtime_2d/script_bridge_das.cpp#L2295-L2314) `WorldFindNearestEntityFn`<br>[runtime2d_nano_aot_module.das](../../templates/web/runtime2d_nano_aot_module.das#L2874-L2918) `world_find_nearest_entity` | 双桥均以单个 `uint64` 作为返回值：解释桥返回 `res.Value().Value().uuid.low`（未命中或错误均返回 `0u`）；NanoAOT 内部虽计算了 `hasBest`/`bestHi`/`bestLo`，最终仍执行 `return hasBest ? bestLo : 0ul`。 | **三义合一的 `0` 歧义**：返回值 `0ul` 同时代表 (1) 合法实体 `(high=1, low=0)` 命中、(2) 正常未命中、(3) 参数非法/错误锁存失败。脚本侧无法区分。 |
| **DEF-05-B** | 同上，且所有写操作均要求 `(uuidHi, uuidLo)` 双参数（[script_bridge_das.cpp](../../engine/runtime_2d/script_bridge_das.cpp#L1217-L1254)、[runtime2d_nano_aot_module.das](../../templates/web/runtime2d_nano_aot_module.das#L1082-L1120)） | 返回值无声丢弃高 64 位 `uuid.high`。 | **同低位实体碰撞与静默误改**：实体 `(1, 7)`（位于 `(100,0)`）与 `(2, 7)`（位于 `(0,0)`）在双桥均返回 `7ul`。脚本无法反推 `uuidHigh`；若沿用默认/猜测高位 `1ul` 调用 `queue_set_entity_props_by_uuid(world, 1ul, 7ul, ...)`，会**零报错地静默修改 100 单位外的错误实体 `(1, 7)`**，而真正最近的 `(2, 7)` 保持未变。 |
| **DEF-05-C** | [script_bridge_das.cpp](../../engine/runtime_2d/script_bridge_das.cpp#L2313)<br>[runtime2d_nano_aot_module.das](../../templates/web/runtime2d_nano_aot_module.das#L2900-L2918)<br>[verify.py](../../tests/reload_dascript/verify.py#L443-L463) | 双桥内部等距排序均按完整 128 位 `(hi, lo)` 比较（`ScriptEntityUuid::Before` / `hi < bestHi \|\| (hi == bestHi && lo < bestLo)`），但返回阶段丢失 `hi` 与命中标志；且现有测试夹具还将返回值 `int(nearHit)` / `int(tieId)` 截断为 32 位有符号 `int`。 | 等距 `(2, 7)` vs `(1, 7)` 返回 `7ul`（无法确认胜者）；等距 `(1, 5)` vs `(1, 0)` 内部正确选中 `(1, 0)` 后返回 `0ul`（**合法等距胜者退化为假未命中**）；大于 32 位的 `low` 在现有测试绑定路径被再次截断。 |
| **DEF-05-D** | [runtime2d_nano_aot_host.cpp.tmpl](../../templates/web/runtime2d_nano_aot_host.cpp.tmpl#L612-L735)<br>[script_bridge_das.cpp](../../engine/runtime_2d/script_bridge_das.cpp#L3608-L3612)<br>[runtime_app_sim.cpp](../../engine/runtime_2d/runtime_app_sim.cpp#L1073-L1140) | 单步内 `ScriptWorldBridgeCtx` / `Runtime2DWorldCtx` 每次调用重建/清零，但 `world_find_nearest_entity` 不带 `worldKey` 也不带 `uuidHigh`。 | 跨世界切换（`W1 -> W2`）时，`W1` 的 `(2, 7)` 与 `W2` 的 `(1, 7)` 在双桥均返回 `7ul`，掩盖世界切换与身份变更；而底层 C++ `ScriptEntityRef` 已通过 `StaleLease` 严格拦截旧世界/已销毁句柄，`QueueSetEntityPropsByUuid` 在提交时对缺失 UUID 严格返回 `NotFound`，仅脚本近邻查询通道缺失完整身份与世界归属信息。 |
| **DEF-05-E**（伴随核查） | [script_bridge_das.cpp](../../engine/runtime_2d/script_bridge_das.cpp#L977-L1002)<br>[runtime2d_nano_aot_module.das](../../templates/web/runtime2d_nano_aot_module.das#L857-L869)<br>[test_world_modes.cpp](../../tests/reload_dascript/test_world_modes.cpp#L225-L233) | `find_entity_index_by_uuid` 在双桥均未过滤 `alive == 0` 的快照槽位（真实 `ScriptWorldContextAdapter` 只装入存活实体不受影响，但 `MockScriptWorldContext` 允许 `alive=false` 槽位）；另 `WorldEntitySnapshot` 未携带 `MetaComponent::active` 与 `layerMask`（归口 **CORE-06** 处理）。 | 整改 CORE-05 时应同步让 `find_entity_index_by_uuid` 跳过 `!alive` 快照项，消除 Mock 与真实世界行为偏差；空间过滤语义留交 CORE-06 接力。 |

---

## 3. 运行与复测记录

### 3.1 运行 1：现有门禁基线（`verify_world_bridge.py`）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-24`；运行号 `CORE05-RUN-01`；执行者 `core-05`（claim owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；主机 Windows x64（无头 Node 对照） |
| 构建 | 源码修订 `bc8b5aff6146ce979e1d876dfb49daa336a5bbb1`（工作树干净，零源码补丁）；关键文件 SHA-256 前 16 位：`script_world_api.hpp=b0af55d3662b8387`、`script_bridge_das.cpp=f535677daa2d2e44`、`runtime2d_nano_aot_module.das=4ea658a267c706e2`、`runtime2d_nano_aot_host.cpp.tmpl=70d343906a2716d3`、`test_world_modes.cpp=0190b5fc3bf4d0fd`、`verify_world_bridge.py=03705f7d597173d6`；工具链 `C:\nv41sdk`（Emscripten `3.1.41-git 71634e036d20209a5d81c2b2171e145b44de1e12`、Node `v26.13.0`、Python `3.14.6`）；构建档 Release + ASan/UBSan（Emscripten wasm32） |
| 环境 | Windows 宿主机；离线工具链 `NOVA_TOOLCHAIN_ROOT=C:\nv41sdk`；仓外隔离输出目录 `%TEMP%\nova-core-05\wb` |
| 执行 | 命令：`. C:\nv41sdk\env.ps1; $env:NOVA_TOOLCHAIN_ROOT="C:\nv41sdk"; python -B tests/reload_dascript/verify_world_bridge.py --output "$env:TEMP\nova-core-05\wb"`；退出码 **`0`**（耗时 33 s） |
| 原始材料 | 留存路径：`%TEMP%\nova-core-05\wb\summary.json` 及编译/运行日志。实测输出摘要：<br>- `PASS API-PARITY functions=190 constants=32`<br>- `PASS ADR-0012-SCAN files=8`<br>- `PASS HEADERS count=11`<br>- `PASS LEGACY-NANO-PRUNING compiled=1`<br>- `PASS RELEASE` & `PASS ASAN_UBSAN`（双次重跑完全确定）：`PASS WORLD-BRIDGE-NANO entities=256 groups=5 pcg32_lockstep=1 panic_rollback=1 fault_parity=1 reload_rejected_continue=1 identity_gate=1`，`g14_world_bridge_checks=170 active=0 bytes=0 clean=1`<br>- `PASS SCRIPTING-CAPACITY`：`VM-03 VM-04 capacity=2/513` 通过。<br>**结论**：现有门禁虽全绿，但仅核对函数名集合对等，**未覆盖 `low=0`、`high` 碰撞与返回类型宽度**，因此未检出 CORE-05 缺陷。 |

### 3.2 运行 2：仓外独立双 VM 精确反例复现（真实 `SceneWorld` + 真实 `DasScriptHost2D` + 真实 `NanoAotScriptHost2D`）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-24`；运行号 `CORE05-RUN-02`；执行者 `core-05`；关联运行号 `CORE05-RUN-01` |
| 构建 | 源码修订 `bc8b5aff6146ce979e1d876dfb49daa336a5bbb1`（零仓内修改）；链接真实 `engine/scene/world/{entity,world,world_sync}.cpp`、`engine/scene/hierarchy/hierarchy.cpp`、`engine/foundation/nova_foundation.cpp`；解释档链接真实 `engine/runtime_2d/script_bridge_das.cpp` + `libnova_das_full.a` + `libnova_das_uriparser.a`（daScript `0.6.6` / `C:\nr1217\vendor\das`）；NanoAOT 档由 `C:\nv41sdk\vendor\native\nova_daslang_host.exe` 从真实 `templates/web/runtime2d_nano_aot_module.das` + 同源 `.das` 生成 C++ 并经 `standalone_cpp.py` 裁剪后与渲染后的 `templates/web/runtime2d_nano_aot_host.cpp.tmpl` + `libnova_das_nano.a` 链接。<br>产物摘要：`nova_project_rules.das` SHA-256 `9ed705106bd83b6682f11f0c31a4f905417fe3dccfe133bb1b3e2322dce9b1b9`；`core05_interp.wasm` SHA-256 `390f17fd83e7543ab5f34aa49a06cf87093c8bfb81b99cba034c484020605e57`；`core05_nano.wasm` SHA-256 `4a4a45cea8910319a84237552c2ca387c959257564b5342fdacd7c70a39f856b`。 |
| 环境 | Windows 宿主机；Emscripten `3.1.41-git` + Node `v26.13.0`；仓外隔离目录 `%TEMP%\nova-core-05\repro` |
| 执行 | 命令：`. C:\nv41sdk\env.ps1; python -B "$env:TEMP\nova-core-05\repro\run_repro.py"`；退出码 **`0`**（40 s；解释档与 NanoAOT 档各重复执行 2 次字节一致，归一化输出双端逐字一致） |
| 原始材料 | 留存路径：`%TEMP%\nova-core-05\repro\summary.json`、`run_interp_{1,2}.log`、`run_nano_{1,2}.log`。完整实测输出如下： |

```text
=== INTERP OUTPUT ===
[INTERP] CASE_A_AMBIGUITY oracle_hit=(1,0) oracle_miss=none script_hit=0 script_miss=0 find_idx_1_0=0 ambiguous=1
[INTERP] CASE_B_COLLISION oracle_at0=(2,7) oracle_at100=(1,7) script_at0=7 script_at100=7 wrong_target_mutated=(1,7) hp_1_7=999 hp_2_7=200
[INTERP] CASE_C1_TIE_COLLIDE oracle=(1,7) script_ret=7 high_lost=1
[INTERP] CASE_C2_TIE_LOW0 oracle=(1,0) script_ret=0 false_miss=1 find_idx_1_0=1
[INTERP] CASE_C3_TIE_HIGH_FIRST oracle=(1,999) script_ret=999 internal_128bit_tie=1
[INTERP] CASE_D_WORLD_STALE w1_key=393217 w1_ret=7 dead_ret=0 dead_idx=-1 dead_mut_err=2 w2_key=65538 w2_ret=7 w2_idx_old=-1 w2_idx_new=0 invalid_arg_rejected=1 recovery_ret=42 recovery_hp=77
[INTERP] PASS CORE05_REPRO_COMPLETE
HEAP active=0 bytes=0 clean=1

=== NANO_AOT OUTPUT ===
[NANO_AOT] CASE_A_AMBIGUITY oracle_hit=(1,0) oracle_miss=none script_hit=0 script_miss=0 find_idx_1_0=0 ambiguous=1
[NANO_AOT] CASE_B_COLLISION oracle_at0=(2,7) oracle_at100=(1,7) script_at0=7 script_at100=7 wrong_target_mutated=(1,7) hp_1_7=999 hp_2_7=200
[NANO_AOT] CASE_C1_TIE_COLLIDE oracle=(1,7) script_ret=7 high_lost=1
[NANO_AOT] CASE_C2_TIE_LOW0 oracle=(1,0) script_ret=0 false_miss=1 find_idx_1_0=1
[NANO_AOT] CASE_C3_TIE_HIGH_FIRST oracle=(1,999) script_ret=999 internal_128bit_tie=1
[NANO_AOT] CASE_D_WORLD_STALE w1_key=393217 w1_ret=7 dead_ret=0 dead_idx=-1 dead_mut_err=2 w2_key=65538 w2_ret=7 w2_idx_old=-1 w2_idx_new=0 invalid_arg_rejected=1 recovery_ret=42 recovery_hp=77
[NANO_AOT] PASS CORE05_REPRO_COMPLETE
HEAP active=0 bytes=0 clean=1

=== DUAL-VM NORMALIZED PARITY: EXACT MATCH ===
```

**逐例解读（真实 `SceneWorld` 对照 vs 双 VM 脚本桥实测）**：

1. **Case A（未命中 vs `(1, 0)` 歧义）**：真实 `SceneWorld` 命中 `(1, 0)` 且 `find_entity_index_by_uuid(world, 1, 0) == 0`，但解释器与 NanoAOT 的 `world_find_nearest_entity` 对命中 `(1, 0)` 和未命中 `(500, 500)` **均返回 `0`**（`ambiguous=1`）。
2. **Case B（`(1, 7)` vs `(2, 7)` 碰撞与静默误改）**：真实 `SceneWorld` 在 `(0, 0)` 查回 `(2, 7)`、在 `(100, 0)` 查回 `(1, 7)`；双桥对两处查询**均返回 `7`**。脚本缺 `high` 时按默认高位 `1ul` 调用 `queue_set_entity_props_by_uuid(world, 1ul, 7ul, ..., hp=999)`，步骤静默成功并把 **`(1, 7)` 的 HP 从 100 错改为 999**，而真正命中的 **`(2, 7)` HP 保持 200 未变**。
3. **Case C1/C2/C3（等距排序）**：
   - `C3`：`(-10,0)` 的 `(1, 999)` 与 `(+10,0)` 的 `(2, 1)` 等距，双桥均返回 `999`，证实双桥内部已按高位优先 128 位排序。
   - `C1`：`(2, 7)` 与 `(1, 7)` 等距，双桥均返回 `7`，调用方无法分辨胜者。
   - `C2`：`(1, 5)` 与 `(1, 0)` 等距，内部正确选出 `(1, 0)` 后双桥均返回 `0`，把合法等距命中伪装成未命中。
4. **Case D（世界切换、销毁/失效引用、失败关闭与恢复）**：
   - 销毁 `W1`（`worldKey=393217`）中的 `(2, 7)` 后，C++ `ReadEntity(refW1)` 立即返回 `ErrorCode::StaleLease`；双桥 `world_find_nearest_entity` 跳过已销毁实体返回 `0`、`find_entity_index_by_uuid(2, 7)` 返回 `-1` 且不锁存错误；尝试修改已销毁 `(2, 7)` 在双桥均以 `ErrorCode::NotFound`（`dead_mut_err=2`）失败关闭。
   - 切换至 `W2`（`worldKey=65538`，含 `(1, 7)`）后，C++ `ReadEntity(refW1)` 仍以 `StaleLease` 拦截跨世界旧引用；但双桥 `world_find_nearest_entity` 再次返回 `7`，掩盖了 `W1:(2,7) -> W2:(1,7)` 的世界与身份变更。
   - 非法半径 `-1.0f` 在双桥均以 `InvalidArgument` 失败关闭并返回 `0`（第 3 种 `0` 语义）；故障后下一有效步（Tick 11）在双桥均干净恢复，查回 `(1, 42)` 并正确更新 `hp=77`，全程零堆泄漏（`HEAP active=0 bytes=0 clean=1`）。

### 3.3 运行 3：公共文档与脚本门禁

| 项目 | 实测记录 |
| --- | --- |
| 身份 / 运行号 | `2026-12-24` / `CORE05-RUN-03` / `core-05` |
| 命令与结果 | `python -B scripts/check_docs.py`（退出码 `0`）；`python -B -m unittest discover -s scripts -p "test_*.py"`（退出码 `0`，`Ran 122 tests in 40.100s OK`）。 |

---

## 4. 契约与 ABI 整改设计方案（待历史预约释放后按顺序实施）

依据 [ADR-0030](../../docs/adr/0030-pre-release-iteration.md)（正式发布前允许破坏式迭代、同代整套重建）与 [ADR-0012](../../docs/adr/0012-stl-boundary.md)（自有代码零 STL），且保持 `IScriptWorldContext` 冻结虚表 ABI 零破坏（C++ 层 `FindNearestEntity` 已返回完整 `Result<Optional<ScriptNearestEntityMatch>>`）：

### 4.1 推荐契约：显式命中布尔值 + 完整 128 位身份 + 世界归属（零堆分配、纯标量双桥 ABI）

直接替换现有一元 `uint64` 返回的 `world_find_nearest_entity`（禁止保留静默截断高位的旧签名）：

```das
// 返回 true 当且仅当在 maxRadius 内命中存活实体；未命中或参数非法（同时锁存 InvalidArgument）均返回 false。
// 每次调用先清零查询结果槽（hit=false, worldKey=0, uuidHigh=0, uuidLow=0, entityIndex=-1, distSq=0），
// 并在 InvokeWorldEntry / RunWorldEntry 入口强制清零，杜绝跨步/跨世界残留。
def public world_find_nearest_entity(var world : Runtime2DWorldCtx; cx : float; cy : float; maxRadius : float) : bool

// 伴随只读标量查询（未命中或清零后严格返回 false / 0ul / -1 / 0.0f）：
def public world_nearest_entity_hit(world : Runtime2DWorldCtx) : bool
def public world_nearest_entity_uuid_hi(world : Runtime2DWorldCtx) : uint64
def public world_nearest_entity_uuid_lo(world : Runtime2DWorldCtx) : uint64
def public world_nearest_entity_world_key(world : Runtime2DWorldCtx) : uint64
def public world_nearest_entity_index(world : Runtime2DWorldCtx) : int
```

- **存储布局与安全边界**：
  - 解释器侧在栈上瞬态 `ScriptWorldBridgeCtx` 新增 40 B 纯标量缓存字段（总大小仍远低于 768 B / WASM 64 KiB 栈预算）；命中时填充 `nearestHit=true`、`nearestWorldKey=match.ref.worldKey`、`nearestUuid=match.uuid`、`nearestIndex`（由 `FindEntityIndexByUuid` 或直接遍历定位）、`nearestDistSq=match.distanceSquared`。
  - NanoAOT 侧在 `Runtime2DWorldCtx`（`runtime2d_nano_aot_module.das`）新增对称标量字段 `nearestHit: int`、`nearestWorldKey: uint64`、`nearestUuidHigh: uint64`、`nearestUuidLow: uint64`、`nearestEntityIndex: int`、`nearestDistSq: float`；每次 `PopulateWorldCtx` 执行 `memset(&wctx, 0, sizeof(TWorldCtx))` 自动清零并把 `nearestEntityIndex` 置 `-1`（或将 `nearestEntityIndex` 编码为 `nearestHit != 0 ? nearestEntityIndex : -1`）。
  - **备选方案（单调用无状态 out-param）**：`world_find_nearest_entity(var world : Runtime2DWorldCtx; cx, cy, maxRadius : float; var outHi : uint64&; var outLo : uint64&) : bool`，可消除同一表达式中嵌套两次近邻查询的覆写风险，但需额外验证 `uint64&` 在 `das::addExtern` 与 `nova_daslang_host.exe -cross_platform -ctx`（wasm32 + x64）的 C++ Standalone 代码生成兼容性；且无论采用推荐方案还是备选方案，都必须显式暴露命中 `bool` + 128 位 `(hi, lo)` 并废弃旧 `uint64` 返回值。
- **跨世界、销毁与等距一致性**：
  - 命中结果绑定 `nearestWorldKey == world_key(world)`；跨世界持久化场景由调用方核对 `(worldKey, uuidHi, uuidLo)`，配合 `find_entity_index_by_uuid`（同步补齐跳过 `alive == 0` 快照槽位）实现无错误探活，写操作对缺失/已销毁 UUID 继续在提交点以 `NotFound` 失败关闭，C++ `ScriptEntityRef` 继续以 `StaleLease` 拦截跨世界或旧代句柄。
  - 等距排序沿用全引擎唯一规范比较 `high != other.high ? high < other.high : low < other.low`，确保 `(1, 0) < (1, 5)`、`(1, 7) < (2, 7)`、`(1, 999) < (2, 1)` 均携带完整 `(hit=true, hi, lo)` 返回。

### 4.2 同步受影响文件、绑定摘要与测试门禁清单

1. **核心双桥**：[engine/runtime_2d/script_bridge_das.cpp](../../engine/runtime_2d/script_bridge_das.cpp)、[templates/web/runtime2d_nano_aot_module.das](../../templates/web/runtime2d_nano_aot_module.das)、[templates/web/runtime2d_nano_aot_host.cpp.tmpl](../../templates/web/runtime2d_nano_aot_host.cpp.tmpl)（`API_SCHEMA_SHA256` 自动随 `runtime2d_nano_aot_module.das` 变更，拒绝旧代静态 AOT 制品混入）。
2. **契约文档与共享头**：[engine/runtime_2d/script_world_api.hpp](../../engine/runtime_2d/script_world_api.hpp)（无需破坏 C++ ABI，仅补全注释边界）。
3. **自动化回归与对等门禁**：
   - [tests/reload_dascript/verify_world_bridge.py](../../tests/reload_dascript/verify_world_bridge.py)：扩展 `check_dual_mode_api_parity()`，除函数名集合外**同时校验 `world_find_nearest_entity` 及伴随接口的参数签名与返回类型对等**，并将新接口加入必检集合（`w11_fn` / `core05_fn`）。
   - [tests/reload_dascript/test_world_modes.cpp](../../tests/reload_dascript/test_world_modes.cpp) 与 [tests/reload_dascript/verify.py](../../tests/reload_dascript/verify.py)：移除 `int(nearHit)` / `int(tieId)` 32 位截断，把本报告 Case A/B/C1/C2/C3/D 固化为解释器 + NanoAOT 双 VM 必跑回归（同时验证 `VerifyWorldBridge` + `verify.py` 两套门禁）。
4. **下游交接**：CORE-05 落地后移交 **CORE-06**（补齐真实 `SceneWorld` 与 NanoAOT 快照的 `active`/`layerMask`/偏心精灵空间查询对等）与 **CORE-27 / CORE-28**。

---

## 5. 历史预约阻塞与恢复条件

在 `bc8b5af` 基线上，CORE-05 全部目标源码与测试均被历史 `2026-12-21` 的 `Review` 预约占用，按 [多 Agent 协作规程](../../docs/engineering/COLLABORATION.md) 本任务严禁越权写入：

| 预约任务号 | 持有人 | 状态 | 基线 | 占用的 CORE-05 相关路径 |
| --- | --- | --- | --- | --- |
| `C20-1220-scripting-retained` | `high20-lead` | `Review`（`2026-12-21T12:34:25Z`） | `d7763f4` | `engine/runtime_2d/script_bridge_das.cpp`、`tests/reload_dascript/test_nano_field_contract.cpp`、`tests/reload_dascript/test_script_host_2d.cpp` |
| `C20-1220-nano` | `high20-lead` | `Review`（`2026-12-21T12:34:24Z`） | `d7763f4` | `templates/web/runtime2d_nano_aot_host.cpp.tmpl`、`templates/web/runtime2d_nano_aot_module.das`、`tests/reload_dascript/mock_script_world.hpp`、`tests/reload_dascript/test_world_bridge_contract.cpp`、`tests/reload_dascript/test_world_modes.cpp`、`tests/reload_dascript/verify_world_bridge.py` |
| `C22-1220-internal` | `high20-lead` | `Review`（`2026-12-21T12:34:40Z`） | `d7763f4` | `engine/runtime_2d/runtime_app_internal.hpp`、`engine/runtime_2d/script_world_api.hpp` |

**解除阻塞与复测条件**：由集成负责人显式释放或交接上述 3 项历史 `Review` 预约，按 [核心台账共享文件顺序](../../specs/core-work.md#首轮调度)（`05 -> 06 -> 01 -> ...`）授予 CORE-05 源码写权，实施 §4 契约修复并重跑 `verify_world_bridge.py`、`tests/reload_dascript/verify.py`、本报告双 VM 复现集及 `check_docs.py` / `scripts` 单测，验证 Case A/B/C/D 全部转绿后再交独立复核。

---

## 6. 分项判定与独立复核（十五项检查）

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | --- | --- |
| 01 功能 | [CORE-05](../../docs/engineering/CORE_ACCEPTANCE.md#core-05)：区分未命中与 `(1,0)`；区分 `(1,7)` 与 `(2,7)` 并改对目标 | `CORE05-RUN-02`：双 VM 均将 `(1,0)` 命中返回 `0`（与未命中相同），并将 `(2,7)`/`(1,7)` 均返回 `7` 导致错改 `(1,7)`（`hp_1_7=999, hp_2_7=200`） | **失败** | 缺陷已复现；源码被 `high20-lead` 3 项历史预约阻塞；释放写权实施 §4 修复后复测 |
| 02 边界 | 总纲 §4.1、ADR-0012；`low=0`、`high` 碰撞、等距 tie-break、公共头零泄漏 | `CORE05-RUN-01`（`HEADERS=11`、`ADR-0012=8` 通过）；`CORE05-RUN-02`（`CASE_C1/C2` 暴露边界返回值信息丢失） | **失败** | 头隔离通过，但 `low=0` 与同 `low` 等距边界失败；同上解除阻塞后复测 |
| 03 错误 | 总纲 §4.1：缺失、非法参数与合法零值须可区分 | `CORE05-RUN-02`：非法半径 `-1.0f` 正确锁存 `InvalidArgument`，但返回值 `0ul` 与合法实体 `(1,0)` 及正常未命中三义碰撞 | **失败** | 需引入显式 `bool` 命中标志消除三义 `0`；解除阻塞实施 §4 后复测 |
| 04 恢复 | 失败后无副作用，下一次有效步可干净执行 | `CORE05-RUN-02`：Tick 8（`NotFound`）与 Tick 10（`InvalidArgument`）锁存后，Tick 11 干净恢复（`recovery_ret=42 recovery_hp=77`） | **通过** | 已在双 VM 复测通过；修复 §4 后随回归重跑 |
| 05 生命周期 | 销毁实体与跨世界切换后旧引用失效 | `CORE05-RUN-02`：C++ `ReadEntity` 以 `StaleLease` 拦截已销毁及跨世界引用，修改已销毁 UUID 返回 `NotFound`；但双桥 `world_find_nearest_entity` 跨世界 `W1:(2,7) -> W2:(1,7)` 均返回 `7` 掩盖身份变更 | **失败** | 需返回 `worldKey` + 完整 128 位 UUID 并在每次调用清零查询槽；解除阻塞后复测 |
| 06 内存 | 退出零泄漏、ASan/UBSan 零错误 | `CORE05-RUN-01`（Release + ASan/UBSan 均 `active=0 bytes=0 clean=1`）；`CORE05-RUN-02`（双 VM 均 `HEAP active=0 bytes=0 clean=1`） | **通过** | 本轮基线与复现器零泄漏；修复后仍须复跑 ASan/UBSan |
| 07 并发 | 单/多线程归并（CORE-05 仅涉 Owner 线程只读查询与命令暂存） | 本轮未运行多线程作业归并 | **未测** | 范围外/待复核确认是否记 N/A（归口 CORE-16 / CORE-25） |
| 08 性能 | 帧耗时/稳态分配预算（CORE-05 非性能门禁项） | 本轮未采集稳态帧性能样本 | **未测** | 范围外/待复核确认是否记 N/A（归口 CORE-20 / CORE-22） |
| 09 跨端 | 解释器与 NanoAOT 同输入逐字段对照；桌面/移动浏览器分列 | `CORE05-RUN-02`：Emscripten `wasm32` Node 下解释器与 NanoAOT 归一化输出逐字一致（均复现相同缺陷）；未测桌面/移动浏览器 | **失败** | 双 VM 均存在相同缺陷且无浏览器实跑；修复后补齐 `verify.py` 双端回归 |
| 10 正式集成 | 通过 `DasScriptHost2D` / `NanoAotScriptHost2D` 正式脚本宿主入口验证 | `CORE05-RUN-02` 经真实 `DasScriptHost2D`、`NanoAotScriptHost2D` 与真实 `SceneWorld` 执行；尚未经 `Runtime2DApp` 全栈宿主修复验证 | **阻塞** | 源码被 `high20-lead` 占用，无法在正式宿主落修复；解除阻塞后接入 `test_world_modes.cpp` 与 `Runtime2DApp` 回归 |
| 11 真实制品 | 记录构建命令、工具链、制品 SHA-256，开发档与发行档分列 | `CORE05-RUN-02` 已分别构建并实跑开发解释档 `core05_interp.wasm` 与发行静态档 `core05_nano.wasm` 并记录 SHA-256；尚无修复后的正式导出包 | **阻塞** | 仅完成修前反例制品；修后须重出开发/发行两档制品并复核 |
| 12 可观测性 | 运行号、原始日志、摘要与首个差异可定位 | `CORE05-RUN-01/02/03` 均留存仓外完整日志与 `summary.json`，明确记录每例 oracle vs script 差异 | **通过** | 已完整记录；修后追加同格式对照行 |
| 13 自动化回归 | 运行 `check_docs.py`、`scripts` 单测与模块回归 | `CORE05-RUN-01`（`verify_world_bridge.py` exit 0）；`CORE05-RUN-03`（`check_docs.py` exit 0、`scripts` 122/122 OK）；正式反例回归尚未写入 `test_world_modes.cpp` | **阻塞** | 现有回归未覆盖 CORE-05 反例，且测试文件被 `C20-1220-nano` 占用；解除阻塞后补入 |
| 14 兼容 | 受影响 API/ABI、绑定摘要与错配拒绝 | §4 已列出受影响接口、`API_SCHEMA_SHA256` 联动与消费者清单；尚未实施重建与错配拒载实测 | **阻塞** | 依赖 §4 实施后用旧摘要验证错配拒绝 |
| 15 独立复核 | 由实现者以外的复核人核对差异、原始证据与 N/A 依据 | 待 `@rev-core-p0` 独立复核 | **未测** | 交由 `@rev-core-p0` 复核本报告与复现结果 |

### 独立复核栏

- 复核人：待填（`@rev-core-p0`）
- 日期：待填
- 复现命令 / 运行号：待填
- 复核意见、分歧与未覆盖范围：待填
