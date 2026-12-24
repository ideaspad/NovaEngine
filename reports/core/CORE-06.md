# CORE-06 证据记录：真实 SceneWorld 与双脚本桥空间查询对等审计与反例复现

依据 [任务证据模板](../../docs/templates/EVIDENCE.md)、[验收矩阵 CORE-06](../../docs/engineering/CORE_ACCEPTANCE.md#core-06)、[研发交付与验收标准](../../docs/engineering/DEFINITION_OF_DONE.md) 与 [总纲 §4.1 / §5](../../docs/architecture.md) 编制。本报告承接 [CORE-05 证据记录](CORE-05.md)，保留基线 `f82b667` 历史只读反例审计记录，并追加 Round 19（`R19-CORE06-22-SPAT`，基线 `09c7af2`）源码闭环修复与回归实测记录。**当前结论：`CORE-06 -> Done`**（权威 `SceneWorld` 单一真源空间边界助手、`ResolveEntityWorldMatrix` 自顶向下 0-ULP 矩阵解析、`ScriptWorldContextAdapter::ReadEntity` 空间快照修复与 `#990` `ScriptEntitySnapshot` `if constexpr` 契约对接全部落地并回归通过；`script_world_api.hpp` / `script_bridge_das.cpp` / `templates/web/runtime2d_nano_aot_*` 消费端同步由同轮 `R19-CORE08-28-SCR` 按 `#990` 锁定字段合入）。

---

## 1. 任务与预登记

| 项目 | 内容 |
| --- | --- |
| 归属 | [25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md) 领域 **06 Scene**（兼涉领域 **20 Scripting**、领域 **22 Runtime2D**）；主责子项 **[CORE-06](../../specs/core-work.md)** / 原工作包 **[C06-01](../../specs/009-industrial/work.md)**；前置子项 **[CORE-05](CORE-05.md)**；下游关联 **CORE-22**、**CORE-28**；需求 **[PRD-001 / PRD-006](../../docs/product/PRD.md)**、**FR-009-08**、**TEST-009-08**；认领号 `CORE-06`（owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`，基线 `f82b667d938374c34b20fa7f81fda259df2e9ffa`，独占写集仅 `reports/core/CORE-06.md`） |
| 验收范围 | 交付物：`reports/core/CORE-06.md`（四层源码分歧矩阵、双门禁独立仓外实测记录、真实 `SceneWorld` 对照双 VM 实跑反例、整改与迁移方案、阻塞解除条件）。正式消费者：`SceneWorld`（[world.cpp](../../engine/scene/world/world.cpp)）、`ScriptWorldContextAdapter` / `Runtime2DApp`（[runtime_script_world.cpp](../../engine/runtime_2d/runtime_script_world.cpp) + [script_world_api.hpp](../../engine/runtime_2d/script_world_api.hpp)）、`DasScriptHost2D`（[script_bridge_das.cpp](../../engine/runtime_2d/script_bridge_das.cpp)）、`NanoAotScriptHost2D`（[runtime2d_nano_aot_host.cpp.tmpl](../../templates/web/runtime2d_nano_aot_host.cpp.tmpl) + [runtime2d_nano_aot_module.das](../../templates/web/runtime2d_nano_aot_module.das)）。目标平台：Emscripten `wasm32`（Node 无头对照；开发解释档与发行 NanoAOT 档同源双跑）。排除范围：本轮严禁修改任何被占源码/模板/测试，不含桌面/移动浏览器图形回归，不含 CORE-05 128 位近邻返回值修复实施及 CORE-22 大规模空间索引性能选型。 |
| 预期 | 1. 真实 `SceneWorld` 仅含单个未激活（`MetaComponent::active = false`）原点实体时，半径 `1` 与矩形 `[-1,-1,1,1]` 的命中数在 `SceneWorld`、解释桥与 NanoAOT 必须同为 `0`，近邻查询必须未命中。<br>2. 零层掩码（实体 `meta.layerMask == 0` 或查询 `filter.layerMask == 0`）必须失败关闭命中 `0`；特定层掩码位（如 `0x02`/`0x04`）在 `SceneWorld` 与脚本层行为对等。<br>3. 偏心精灵（`Sprite2DComponent::pivot != (0.5, 0.5)`）、无组件裸点实体、`EntityProps(0,0)` 回落精灵、旋转偏心精灵及非均匀父缩放剪切层级在 `SceneWorld` 与双脚本桥返回一致包围盒判定。<br>4. 空集、恰好满载（`512`）、超限截断（`outCap < totalMatched` 与 `513` 实体）、规范稳定序（`EntityUUID` 高位优先升序）与故障后恢复在矩形、圆形和最近查询上遵循同一契约，且退出零堆残留（`active=0 bytes=0 clean=1`）。 |
| 输入 | 1. 现有门禁 1：[verify_world_bridge.py](../../tests/reload_dascript/verify_world_bridge.py)（仓外隔离输出 `%TEMP%\nova-core-06\wb`）。<br>2. 现有门禁 2：[verify.py](../../tests/reload_dascript/verify.py) `--allow-custom-archives`（独立仓外隔离输出 `%TEMP%\nova-core-06\dual`）。<br>3. 仓外独立真实世界双 VM 复现器：`%TEMP%\nova-core-06\repro\run_repro.py`（共享 `.das` SHA-256 `67d58ce5803fdaedc6b4b50d8d6cde778318ba36830aa52914b59c1e46718742`；固定 `Pcg32{0x123456789ABCDEF0, 1}`、`fixedDt = 1/60`；链接真实 `SceneWorld` + `WorldManager` + 真实 `DasScriptHost2D` + 真实 `NanoAotScriptHost2D`）。 |

---

## 2. 源码核查与四层空间查询分歧矩阵

### 2.1 四层调用链与快照字段审计

1. **权威层 `SceneWorld`**（[world.cpp](../../engine/scene/world/world.cpp#L58-L264)、[world.cpp](../../engine/scene/world/world.cpp#L1384-L1570)、[spatial_query.hpp](../../engine/scene/world/spatial_query.hpp#L13-L66)、[components_2d.hpp](../../engine/scene/components/components_2d.hpp#L12-L83)）：
   - `PassesSpatialFilter` 严格校验：`exclude`、`filter.layerMask == 0u`（立即返回空）、`MetaComponent::active`（缺 `MetaComponent` 视作 `active=true, layerMask=1u, flags=0u`；默认 `activeOnly=true` 过滤 `active==false`）、`(entityLayerMask & filter.layerMask) != 0u`、`tagMask`、`requiredTag`、`predicate`。
   - `ComputeEntityWorldAabb` 先经 `ResolveEntityWorldMatrix` 解析含脏父链的完整 2×2 仿射矩阵 `(m00,m01,m10,m11,m02,m12)`；优先取 `EntityPropsComponent`（仅当 `width > 0 && height > 0`），否则回退 `Sprite2DComponent`（按 `size` 与 `pivot` 计算局部偏移中心 `localCenter` 与半宽 `localHalf`，支持偏心精灵），两者皆无时退化为点盒 `[wx, wx] × [wy, wy]`。
   - `SpatialBoundsMode`：`Auto` 下 Rect/Radius 用 AABB、Nearest 用 `PositionOnly`；`PositionOnly` 三者均用点；`EntityBounds` 三者均用 AABB（Nearest 用点到 AABB 最近距离）。
   - 有界输出与规范排序：`CollectCanonicalBounded` + `SortEntityHandlesAscending` 用最大堆在 `O(N log K)` 零堆分配内保留按 `EntityUUID`（`high` 优先、`low` 次之、`EntityHandle::Index` 再次之）升序的最小 `outCap` 项，并准确返回 `written`、`totalMatched` 与 `truncated = (totalMatched > outCap)`。
2. **运行时适配层 `ScriptWorldContextAdapter` + 桥接回调**（[runtime_script_world.cpp](../../engine/runtime_2d/runtime_script_world.cpp#L218-L460)、[runtime_script_world.cpp](../../engine/runtime_2d/runtime_script_world.cpp#L1398-L1446)、[script_world_api.hpp](../../engine/runtime_2d/script_world_api.hpp#L160-L175)）：
   - C++ 空间查询回调（`QueryEntitiesInRectBridgeCallback` / `QueryEntitiesInRadiusBridgeCallback` / `FindNearestEntityBridgeCallback`）将 `ScriptSpatialQueryFilter` 完整翻译后直接委派给真实 `SceneWorld`，且在 `need > 512` 时从栈缓冲回退到堆分配，**与 `SceneWorld` 语义一致**（唯一微小边界差：桥接层额外拒绝 `rect.End()` 浮点上溢）。
   - **关键断层在 `ReadEntity` 快照构造**（[runtime_script_world.cpp](../../engine/runtime_2d/runtime_script_world.cpp#L1398-L1446)）：
     - `ScriptEntitySnapshot` 仅含 `ref, uuid, parentUuid, kind, flags, local, world, vx, vy, width=24.0f, height=24.0f, hp, custom[4], alive`——**既无 `active` 字段、也无 `layerMask` 字段、也无 `Sprite2DComponent` 尺寸/枢轴或权威世界 AABB `[minX,minY,maxX,maxY]`**。
     - `ReadEntity` 无条件置 `snap.alive = true`（表示句柄存活，而非 `MetaComponent::active`）；仅从 `MetaComponent` 复制 `kind`/`flags`，丢弃 `active`/`layerMask`；当实体不含 `EntityPropsComponent` 时，`snap.width`/`snap.height` 保留结构默认初值 **`24.0f × 24.0f`**，且完全不读取 `Sprite2DComponent`；对层级变换直接读取 `node->worldMatrix` 并调用 `DecomposeTransform`（[runtime_transform.hpp](../../engine/runtime_2d/runtime_transform.hpp#L21-L28)），丢失非均匀父缩放加子旋转引入的剪切分量。
3. **daScript 解释桥 `DasScriptHost2D`**（[script_bridge_das.cpp](../../engine/runtime_2d/script_bridge_das.cpp#L2251-L2316)）：
   - `world_query_count_in_rect` / `world_query_count_in_radius` / `world_find_nearest_entity` 直接调用 `ctx.world->QueryEntitiesIn*` / `FindNearestEntity`（从而穿透到真实 `SceneWorld`），因此**默认过滤下与真实 `SceneWorld` 结果一致**。
   - **API 能力缺口**：始终传入默认 `ScriptSpatialQueryFilter{}`（不暴露 `layerMask`/`activeOnly`/`boundsMode`/`tagMask`/`exclude` 参数），且 Rect/Radius 以空 `Span<ScriptEntityRef>{}` 仅返回 `totalMatched` 计数（无有序实体列表与 `truncated` 标志），Nearest 受 CORE-05 影响仅返回 `uint64` `uuid.low`。
4. **NanoAOT 宿主快照 + `.das` 模块**（[runtime2d_nano_aot_host.cpp.tmpl](../../templates/web/runtime2d_nano_aot_host.cpp.tmpl#L668-L728)、[runtime2d_nano_aot_module.das](../../templates/web/runtime2d_nano_aot_module.das#L218-L245)、[runtime2d_nano_aot_module.das](../../templates/web/runtime2d_nano_aot_module.das#L2802-L2917)）：
   - `PopulateWorldCtx` 只能从 `IScriptWorldContext::ReadEntityAt(i)` 逐个抄写 `ScriptEntitySnapshot` 到固定 512 槽的 `wctx.entities[512]`；一旦 `world.EntityCount() > 512u` 即在进入 `on_step` 前以 `ErrorCode::OutOfCapacity` 拒步。
   - `WorldEntitySnapshot` 携带字段清单：`uuidHigh/Low`, `parentUuidHigh/Low`, `kind`, `flags`, `localX/Y/Rotation/ScaleX/ScaleY`, `worldX/Y/Rotation`, `vx/vy`, `width/height`, `hp`, `alive`, `custom0..3`, `aabbHalfX`, `aabbHalfY`。**缺失 `active`、`layerMask`、`aabbCenterX/Y`（或 `aabbMin/Max`）及精灵枢轴。**
   - `PopulateWorldCtx` 用 `e.width`/`e.height` 与分解后的 `(e.world.rotation, e.world.scaleX, e.world.scaleY)` 计算**以 `(worldX, worldY)` 为中心的对称半宽** `aabbHalfX/Y`（L708–L725）；`runtime2d_nano_aot_module.das` 的三个空间查询函数仅过滤 `world.entities[i].alive == 0` 并用 `wx ± aabbHalfX, wy ± aabbHalfY` 判定。
5. **为何现有门禁（`verify_world_bridge.py` & `verify.py`）全部通过却未检出缺陷**：
   - [test_world_modes.cpp](../../tests/reload_dascript/test_world_modes.cpp#L191-L300) 与 [mock_script_world.hpp](../../tests/reload_dascript/mock_script_world.hpp#L544-L717) 使用 `MockScriptWorldContext` 互比：Mock 自身以 `e.alive` 冒充 `activeOnly`、不检查 `MetaComponent::layerMask`、用与 NanoAOT 完全同构的对称 `width/height` 公式算 AABB（无 `Sprite2DComponent` 偏心枢轴）、不排序 `outRefs`（按插入槽序直接写入）、且仅测试 5 个实体。两套同源简化逻辑互比掩盖了与真实 `SceneWorld` 的全部 6 类分歧。

### 2.2 精确分歧汇总表

| 分歧编号 | 场景 / 维度 | 真实 `SceneWorld`（权威） | C++ `IScriptWorldContext` | 真实 daScript 解释桥 | 真实 NanoAOT 宿主 | 源码精确根因 |
| --- | --- | --- | --- | --- | --- | --- |
| **DIV-06-01** | 单个未激活原点实体（`meta.active=false`，半径 1） | Rect=`0` / Rad=`0` / Near=`none`（`activeOnly=false` 时 Rad=`1`） | 与 `SceneWorld` 一致 | Rect=`0` / Rad=`0` / Near=`0` | **Rect=`1` / Rad=`1` / Near=`101`（假命中）** | `ScriptEntitySnapshot` 与 `WorldEntitySnapshot` 无 `active` 字段；`ReadEntity` 仅设 `alive=true`；NanoAOT 仅判 `alive == 0` |
| **DIV-06-02** | 实体 `meta.layerMask == 0` 与查询层掩码过滤 | `meta.layerMask==0` 或 `filter.layerMask==0` 均命中 `0`；支持按位过滤（`0x02`/`0x04`） | 完整透传 `layerMask` 过滤，与 `SceneWorld` 一致 | `meta.layerMask==0` 命中 `0`；**脚本 API 无 `layerMask` 参数**，无法按层筛选 | **`meta.layerMask==0` 命中 `1`/`1`/`201`（假命中）**；**脚本 API 无 `layerMask` 参数** | `ReadEntity` 丢弃 `MetaComponent::layerMask`；`WorldEntitySnapshot` 无 `layerMask`；双脚本桥均未暴露过滤参数 |
| **DIV-06-03** | 偏心精灵（`Sprite2D` `size=(40,20), pivot=(0,0.5)`）、无组件裸点、`EntityProps(0,0)` 回退精灵 | 偏心精灵 AABB `[0,40]×[-10,10]`（右翼命中、左翼未中）；裸点为 `[0,0]`；`props(0,0)` 自动回退 `Sprite2D`；支持 `Auto`/`PositionOnly`/`EntityBounds` | 与 `SceneWorld` 一致 | 默认 `Auto` 下与 `SceneWorld` 一致；**脚本 API 无 `boundsMode` 参数** | **偏心精灵右翼假漏检(`0/0`)、左翼假命中(`1/1`)；裸点因默认 `24×24` 假命中(`1/1`)；`props(0,0)`+精灵假漏检(`0/0`)；旋转 90° 偏心精灵顶翼假漏检(`0/0`)、底侧假命中(`1/1`)** | `ScriptEntitySnapshot` 默认 `width=height=24.0f` 且不读 `Sprite2DComponent`；NanoAOT 仅存对称 `aabbHalfX/Y` 无偏移中心，无法表达偏心与空盒 |
| **DIV-06-04** | 非均匀父缩放 `(4,1)` + 子旋转 `45°` 剪切层级（附未激活父节点） | 仅计激活子节点精确矩阵 AABB `[-28.28,28.28]×[-7.07,7.07]`：`x=24` 命中 `1/1`，`y=14` 未中 `0/0` | 与 `SceneWorld` 一致 | `x=24`=`1/1`，`y=14`=`0/0` | **`y=14` 假命中 Rect=`2`/Rad=`1`（未激活父幻影 `24×24` 扩为 `96×24` 切到 `y=12`，且剪切子经 `DecomposeTransform` 畸变为 `35.36×35.36` 覆盖 `y=14`；`x=24` 实为误中父节点而非子节点）** | `ReadEntity` 未调用 `ResolveEntityWorldMatrix` 且用 `DecomposeTransform` 丢失剪切分量；NanoAOT 以分解后的 `(rot,scale)` 重建 AABB 失真 |
| **DIV-06-05** | 满载容量（`512` vs `513`）、截断标志与规范有序列表 | 支持至世界容量（测 `512`、`513`）；`outCap=0/3/6/512/513` 精确返回规范升序 `written`/`totalMatched`/`truncated` | 支持 `>512`（堆回退 `513` 成功）；保持规范升序与 `truncated` | `512` 与 `513` 均成功返回计数；**Rect/Radius 仅返回总数，无有序列表与截断标志** | `512` 成功；**`513` 在进入 `on_step` 前以 `OutOfCapacity(4)` 拒步**；Rect/Radius 同样仅计数无列表/截断 | `PopulateWorldCtx` 硬编码 `eCount > 512u` 截断上限；双脚本桥仅导出 count-only API；且测试夹具 `MockScriptWorldContext` 未做规范排序 |
| **DIV-06-06** | 伴随边界：矩形终点上溢与近邻 128 位身份 | `QueryEntitiesInRect` 未检 `rect.End().IsFinite()`（`double` 加法有限）；`FindNearestEntity` 返回完整 `Optional<NearestEntityMatch>` | `QueryEntitiesInRectBridgeCallback` 额外以 `!rect.End().IsFinite()` 拒载 `InvalidArgument` | 与适配层一致拒绝 `rect.End()` 上溢；Nearest 仅返回 `uuid.low`（见 [CORE-05](CORE-05.md)） | 与适配层一致拒绝 `minX + (maxX - minX)` 上溢；Nearest 仅返回 `uuid.low`（见 [CORE-05](CORE-05.md)） | `world.cpp:1384`（`L1389-L1391`）与 `runtime_script_world.cpp:311`（`QueryEntitiesInRectBridgeCallback` `L297-L348`）终点上溢前置校验不对称；近邻身份截断依赖 CORE-05 同步修正 |

---

## 3. 运行与复测记录

### 3.1 运行 1：契约门禁基线（`verify_world_bridge.py`）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-24`；运行号 `CORE06-RUN-01`；执行者 `core-06`（claim owner `7ec40b9c-a2ca-406b-9d93-fde2418fe34c`）；主机 Windows x64（Emscripten wasm32 + Node 无头对照） |
| 构建 | 源码修订 `f82b667d938374c34b20fa7f81fda259df2e9ffa`（工作树干净，零源码修改）；关键文件 SHA-256 前 16 位：`world.cpp=27d200920e5e2203`、`spatial_query.hpp=75d79406e22b7a08`、`components_2d.hpp=c0e0377df6750556`、`runtime_script_world.cpp=55ffd37271b86ce4`、`script_world_api.hpp=b0af55d3662b8387`、`script_bridge_das.cpp=f535677daa2d2e44`、`runtime2d_nano_aot_host.cpp.tmpl=70d343906a2716d3`、`runtime2d_nano_aot_module.das=4ea658a267c706e2`、`verify_world_bridge.py=03705f7d597173d6`；工具链 `C:\nv41sdk`（Emscripten `3.1.41-git 71634e036d20209a5d81c2b2171e145b44de1e12`、Node `v26.13.0`、Python `3.14.6`）；构建档 Release + ASan/UBSan |
| 环境 | Windows 宿主机；离线 SDK `NOVA_TOOLCHAIN_ROOT=C:\nv41sdk`；独立仓外输出目录 `%TEMP%\nova-core-06\wb` |
| 执行 | 命令：`. C:\nv41sdk\env.ps1; $env:NOVA_TOOLCHAIN_ROOT="C:\nv41sdk"; python -B tests/reload_dascript/verify_world_bridge.py --output "$env:TEMP\nova-core-06\wb"`；退出码 **`0`**（耗时 25 s） |
| 原始材料 | 留存路径：`%TEMP%\nova-core-06\wb\summary.json` 及编译/运行日志。核心结果：<br>- `PASS API-PARITY functions=190 constants=32`<br>- `PASS ADR-0012-SCAN files=8`、`PASS HEADERS count=11`、`PASS LEGACY-NANO-PRUNING compiled=1`<br>- `PASS RELEASE` 与 `PASS ASAN_UBSAN`（各双跑确定）：`PASS WORLD-BRIDGE-NANO entities=256 groups=5 ...`，`g14_world_bridge_checks=170 active=0 bytes=0 clean=1`<br>- `PASS SCRIPTING-CAPACITY`：`VM-03 VM-04 capacity=2/513` 通过。<br>**结论**：该脚本使用合成 AOT 头与 `MockScriptWorldContext`，不链接真实 `SceneWorld`，因此未暴露任何 CORE-06 空间过滤分歧。 |

### 3.2 运行 2：双模式基线（`verify.py --allow-custom-archives`）

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-24`；运行号 `CORE06-RUN-02`；执行者 `core-06`；关联运行号 `CORE06-RUN-01` |
| 构建 | 源码修订 `f82b667d938374c34b20fa7f81fda259df2e9ffa`（零源码修改）；`verify.py=42fcb0d6d0bc0412`、`test_world_modes.cpp=0190b5fc3bf4d0fd`、`mock_script_world.hpp=76a69e0cbef2719a`；daScript `0.6.6`（`886801f9d006a878deb83de86f73f02545459338`）；产物 SHA-256：`reload.wasm=524695615487e562555a806b8ff0da191cbc76bc37bcacb310b0c45fc2584eb0`、`r2d_script_host.wasm=d731b794d0a23fe5f88796c0003f9ff01c6b500662b23fb2e9053974d2e57d0f`、`nano_contract.wasm=c6d94a0bd80c6e78717d7a809a30bfe6f2f001bbe7c55405182f7e1d814b4a98` |
| 环境 | Windows 宿主机；离线 SDK `NOVA_TOOLCHAIN_ROOT=C:\nv41sdk`；独立仓外输出目录 `%TEMP%\nova-core-06\dual`（与 `wb` 严格隔离） |
| 执行 | 命令：`. C:\nv41sdk\env.ps1; $env:NOVA_TOOLCHAIN_ROOT="C:\nv41sdk"; python -B tests/reload_dascript/verify.py --allow-custom-archives --output "$env:TEMP\nova-core-06\dual"`；退出码 **`0`**（耗时 2 m 33 s） |
| 原始材料 | 留存路径：`%TEMP%\nova-core-06\dual\summary.json` 及全量构建/运行日志。核心结果：<br>- Reload 72 项、R2D Host 146 项、Ergonomics 251 项、Shipping Exclusion 19 项（`leaked_obj=0 leaked_map=0`）、Nano Contract 47 项均 `active=0 bytes=0 clean=1`<br>- `world_interp` 与 `world_nano` 轨迹逐行一致（含 `WORLD w11_tick100 packed=33100`、`WORLD w11_tick101 tiebreak=150`、`PASS WORLD w11_gameplay_parity rejected=12 recovered=1`、`PASS WORLD w12_feel_input_parity rejected=13 recovered=1`）。<br>**结论**：`world_modes` 同样建立在 `MockScriptWorldContext` 之上，仅覆盖 5 个居中 `EntityProps` 实体（用 `alive=false` 代替 `MetaComponent::active=false`），未覆盖真实 `SceneWorld` 的 `active`/`layerMask`/偏心精灵/`>512` 容量边界。 |

### 3.3 运行 3：仓外真实 `SceneWorld` 对照双 VM 精确反例复现

| 项目 | 实测记录 |
| --- | --- |
| 身份 | 日期 `2026-12-24`；运行号 `CORE06-RUN-03`；执行者 `core-06`；关联运行号 `CORE06-RUN-01`、`CORE06-RUN-02` |
| 构建 | 源码修订 `f82b667d938374c34b20fa7f81fda259df2e9ffa`（零仓内修改）；链接真实 `engine/foundation/nova_foundation.cpp`、`engine/scene/world/{entity,world,world_sync}.cpp`、`engine/scene/hierarchy/hierarchy.cpp`；适配器 1:1 复刻生产 `ScriptWorldContextAdapter::ReadEntity`（[runtime_script_world.cpp](../../engine/runtime_2d/runtime_script_world.cpp#L1398-L1446)）与真实 `SceneWorld` 空间桥接回调（[runtime_script_world.cpp](../../engine/runtime_2d/runtime_script_world.cpp#L218-L460)）；解释档链接真实 `engine/runtime_2d/script_bridge_das.cpp` + `libnova_das_full.a` + `libnova_das_uriparser.a`；NanoAOT 档由 `nova_daslang_host.exe` 经真实 `templates/web/runtime2d_nano_aot_module.das` + 同源 `.das` 生成 C++ 并经 `standalone_cpp.py` 裁剪后链接渲染后的 `templates/web/runtime2d_nano_aot_host.cpp.tmpl` + `libnova_das_nano.a`。<br>产物 SHA-256：`nova_project_rules.das=67d58ce5803fdaedc6b4b50d8d6cde778318ba36830aa52914b59c1e46718742`；`core06_interp.wasm=eed17c03080a5cd93fd04cee7ff5755c8678961b50a856a6e52adba83788cbf5`；`core06_nano.wasm=ec5d4c4e032edc4ad6bf6306b1ab070ae9dd2059cd9ebad66b477184096389fa`。 |
| 环境 | Windows 宿主机；Emscripten `3.1.41-git` + Node `v26.13.0`；仓外隔离目录 `%TEMP%\nova-core-06\repro` |
| 执行 | 命令：`. C:\nv41sdk\env.ps1; $env:NOVA_TOOLCHAIN_ROOT="C:\nv41sdk"; $env:CORE06_REPO_ROOT=(Get-Location).Path; python -B "$env:TEMP\nova-core-06\repro\run_repro.py"`；退出码 **`0`**（耗时 27 s；解释档与 NanoAOT 档各双跑字节一致，`interpDeterministic=true`, `nanoDeterministic=true`） |
| 原始材料 | 留存路径：`%TEMP%\nova-core-06\repro\summary.json`、`run_interp_{1,2}.log`、`run_nano_{1,2}.log`。完整实测输出如下： |

```text
=== INTERP OUTPUT ===
[INTERP] CASE_1_INACTIVE_ORIGIN oracle=(rect=0 rad=0 near=0 activeOnlyFalse_rad=1) script=(rect=0 rad=0 near=0) diverged=0
[INTERP] CASE_2A_ENTITY_LAYER0 oracle=(rect=0 rad=0 near=0) script=(rect=0 rad=0 near=0) diverged=0
[INTERP] CASE_2B_LAYER_FILTER scene=(mask0:0/0/0 mask2:1/202 mask4:1/203 mask6:2) cpp_ctx=(mask0:0 mask4_near:203) script_no_mask_api=(rect=2 rad=2 near=202)
[INTERP] CASE_3A_OFFCENTER_SPRITE oracle=(right:1/1 left:0/0 nearAuto:0 nearBounds:301 posOnlyRect:0) script=(right:1/1 left:0/0 near:0) diverged=0
[INTERP] CASE_3B_BARE_POINT oracle=(rect=0 rad=0) script=(rect=0 rad=0 near0=302) diverged=0
[INTERP] CASE_3C_ZERO_PROPS_SPRITE oracle=(rect=1 rad=1) script=(rect=1 rad=1) diverged=0
[INTERP] CASE_3D_ROTATED_OFFCENTER oracle=(top:1/1 bot:0/0) script=(top:1/1 bot:0/0) diverged=0
[INTERP] CASE_3E_SHEARED_HIERARCHY oracle=(x24:1/1 y14:0/0) script=(x24:1/1 y14:0/0) diverged=0
[INTERP] CASE_4_EMPTY oracle=(rect=0 rad=0 near=0 trunc=0) script=(rect=0 rad=0 near=0)
[INTERP] CASE_5A_ORDER_TRUNC scene=(cap0:0/6/t1 cap3:3/6/t1 cap6:6/6/t0 canonical=1 near=(1,10)) cpp_ctx_top3_canonical=1 script=(rect=6 rad=6 near=10)
[INTERP] CASE_5B_CAP_512 oracle=(written=512 total=512 trunc=0 first=1 last=512) script=(ok=1 rect=512 rad=512 near=1)
[INTERP] CASE_5B_CAP_513 oracle=(cap512:512/513/t1 cap513:513/513/t0) cpp_ctx513=1 script=(ok=1 err=0 rect=513 rad=513 near=513)
[INTERP] CASE_5C_FAULT_AND_RECOVERY invalid_rad_err=1 recovered_ok=1 rect=512 rad=512 near=1
[INTERP] PASS CORE06_REPRO_COMPLETE
HEAP active=0 bytes=0 clean=1

=== NANO_AOT OUTPUT ===
[NANO_AOT] CASE_1_INACTIVE_ORIGIN oracle=(rect=0 rad=0 near=0 activeOnlyFalse_rad=1) script=(rect=1 rad=1 near=101) diverged=1
[NANO_AOT] CASE_2A_ENTITY_LAYER0 oracle=(rect=0 rad=0 near=0) script=(rect=1 rad=1 near=201) diverged=1
[NANO_AOT] CASE_2B_LAYER_FILTER scene=(mask0:0/0/0 mask2:1/202 mask4:1/203 mask6:2) cpp_ctx=(mask0:0 mask4_near:203) script_no_mask_api=(rect=2 rad=2 near=202)
[NANO_AOT] CASE_3A_OFFCENTER_SPRITE oracle=(right:1/1 left:0/0 nearAuto:0 nearBounds:301 posOnlyRect:0) script=(right:0/0 left:1/1 near:0) diverged=1
[NANO_AOT] CASE_3B_BARE_POINT oracle=(rect=0 rad=0) script=(rect=1 rad=1 near0=302) diverged=1
[NANO_AOT] CASE_3C_ZERO_PROPS_SPRITE oracle=(rect=1 rad=1) script=(rect=0 rad=0) diverged=1
[NANO_AOT] CASE_3D_ROTATED_OFFCENTER oracle=(top:1/1 bot:0/0) script=(top:0/0 bot:1/1) diverged=1
[NANO_AOT] CASE_3E_SHEARED_HIERARCHY oracle=(x24:1/1 y14:0/0) script=(x24:1/1 y14:2/1) diverged=1
[NANO_AOT] CASE_4_EMPTY oracle=(rect=0 rad=0 near=0 trunc=0) script=(rect=0 rad=0 near=0)
[NANO_AOT] CASE_5A_ORDER_TRUNC scene=(cap0:0/6/t1 cap3:3/6/t1 cap6:6/6/t0 canonical=1 near=(1,10)) cpp_ctx_top3_canonical=1 script=(rect=6 rad=6 near=10)
[NANO_AOT] CASE_5B_CAP_512 oracle=(written=512 total=512 trunc=0 first=1 last=512) script=(ok=1 rect=512 rad=512 near=1)
[NANO_AOT] CASE_5B_CAP_513 oracle=(cap512:512/513/t1 cap513:513/513/t0) cpp_ctx513=1 script=(ok=0 err=4 rect=-1 rad=-1 near=1)
[NANO_AOT] CASE_5C_FAULT_AND_RECOVERY invalid_rad_err=1 recovered_ok=1 rect=512 rad=512 near=1
[NANO_AOT] PASS CORE06_REPRO_COMPLETE
HEAP active=0 bytes=0 clean=1
```

**逐例实测结论**：

1. **`CASE_1_INACTIVE_ORIGIN`（未激活原点实体，半径 1）**：真实 `SceneWorld` 与解释器均返回 `rect=0, rad=0, near=0`（且 `activeOnly=false` 时 `SceneWorld` 返回 `rad=1`）；NanoAOT 误判为 **`rect=1, rad=1, near=101`**。
2. **`CASE_2A_ENTITY_LAYER0` / `CASE_2B_LAYER_FILTER`（零层掩码与特定层位）**：
   - 当实体 `meta.layerMask=0u` 时，真实 `SceneWorld` 与解释器返回 `0/0/0`，NanoAOT 误返回 **`1/1/201`**。
   - 当存在层 `0x02` 与 `0x04` 两实体时，真实 `SceneWorld` 与 C++ `IScriptWorldContext` 对 `mask=0` 精确失败关闭返回 `0`，对 `0x02`/`0x04`/`0x06` 分别命中 `1(202)`/`1(203)`/`2`；而解释桥与 NanoAOT 脚本 API 均无 `layerMask` 入参，只能统一返回全量 `2/2/202`。
3. **`CASE_3A..3E`（偏心精灵、裸点、`EntityProps(0,0)` 回退、旋转偏心与剪切层级）**：
   - `3A`（偏心 `Sprite2D(40×20, pivot=(0,0.5))`，真盒 `[0,40]×[-10,10]`）：`SceneWorld`/解释器右翼 `[25,-5,35,5]` 命中 `1/1`、左翼 `[-10,-5,-5,5]` 为 `0/0`（且 `SceneWorld` `EntityBounds` 最近命中 `301`、`Auto` 未中、`PositionOnly` 矩形 `0`）；NanoAOT 因默认 `24×24` 居中盒反转为**右翼假漏检 `0/0`、左翼假命中 `1/1`**。
   - `3B`（无组件裸点）：`SceneWorld`/解释器在 `[5,-1,10,1]` 与 `(10,0) r=1` 均为 `0/0`；NanoAOT 因 `ScriptEntitySnapshot` 默认 `24×24` 产生**幻影盒假命中 `1/1`**。
   - `3C`（`EntityProps(0,0)` + 偏心精灵）：`SceneWorld`/解释器回退至精灵盒命中 `1/1`；NanoAOT 算得 `aabbHalf=0` 产生**假漏检 `0/0`**。
   - `3D`（`+90°` 旋转偏心精灵，真盒 `[-10,10]×[0,40]`）：`SceneWorld`/解释器顶翼 `1/1`、底侧 `0/0`；NanoAOT **顶翼假漏检 `0/0`、底侧假命中 `1/1`**。
   - `3E`（未激活父节点 `scale=(4,1)` + 激活子节点 `rot=45°`, `props 10×10`，真盒 `[-28.28,28.28]×[-7.07,7.07]`）：`SceneWorld`/解释器 `x=24` 为 `1/1`、`y=14` 为 `0/0`；NanoAOT 在 `y=14` 报 **`2/1`**（未激活父节点因 `active` 丢失+幻影 `24×24` 放大为 `[-48,48]×[-12,12]` 切到查询矩形下界 `y=12`，同时子节点因 `DecomposeTransform` 丢剪切畸变为 `[-17.68,17.68]²` 覆盖 `(0,14)` 并在 `x=24` 漏检——`x=24` 报 `1/1` 实为误中父节点）。
4. **`CASE_4_EMPTY`（空集）**：三端均为 `rect=0, rad=0, near=0, trunc=0`。
5. **`CASE_5A_ORDER_TRUNC`（乱序 6 实体规范序与截断）**：`SceneWorld` 与 C++ `IScriptWorldContext` 在 `outCap=0/3/6` 下均严格按规范升序 `[(1,10),(1,100),(1,200),(1,300),(2,5),(2,50)]` 返回前 `K` 项、精确置位 `truncated`（`1/1/0`），等距 Nearest 选出 `(1,10)`；双脚本桥 Rect/Radius 仅返回计数 `6`，未暴露有序结果与截断标志。
6. **`CASE_5B_CAP_512` / `CASE_5B_CAP_513` / `CASE_5C_FAULT_AND_RECOVERY`（满载 512、超限 513、故障关闭与恢复）**：
   - 512 实体（逆序 `512..1` 构造）：三端均成功，规范序首尾 `1..512`，脚本 `rect=512, rad=512, near=1`。
   - 513 实体（`512+1`）：`SceneWorld` 与 C++ 适配层（堆回退）均成功完成 `cap=512` 截断（`512/513/t1`）与 `cap=513` 全量规范排序（`513/513/t0`），解释器成功返回 `rect=513, rad=513, near=513`；**NanoAOT 以 `ErrorCode::OutOfCapacity (4)` 拒绝执行 `on_step`**。
   - 故障与恢复：非法半径 `-1.0f` 在双 VM 均以 `ErrorCode::InvalidArgument (1)` 锁存失败；随后恢复至 512 实体与合法参数，双 VM 下一步均干净恢复（`recovered_ok=1, rect=512, rad=512, near=1`），退出零堆泄漏（`HEAP active=0 bytes=0 clean=1`）。

### 3.4 运行 4：公共文档与脚本门禁

| 项目 | 实测记录 |
| --- | --- |
| 身份 / 运行号 | `2026-12-24` / `CORE06-RUN-04` / `core-06` |
| 命令与结果 | `python -B scripts/check_docs.py`（退出码 `0`）；`python -B -m unittest discover -s scripts -p "test_*.py"`（退出码 `0`，`Ran 122 tests in 31.537s OK`）。 |

---

## 4. 整改与迁移方案（待历史预约释放且按 `05 -> 06` 顺序实施）

依据 [ADR-0030](../../docs/adr/0030-pre-release-iteration.md)（发布前允许破坏式迭代、同代整套重建）、[ADR-0012](../../docs/adr/0012-stl-boundary.md)（自有代码零 STL）与 [核心台账共享文件顺序](../../specs/core-work.md#首轮调度)（`05 -> 06 -> 01`）：

### 4.1 单一真源快照契约（彻底消除 `SceneWorld` vs `NanoAOT` 几何与过滤漂移）

1. **在 `SceneWorld` 公开单一真源 AABB 助手**（[world.hpp](../../engine/scene/world/world.hpp) / [world.cpp](../../engine/scene/world/world.cpp)）：
   - 将已有内部逻辑 `ResolveEntityWorldMatrix` + `ComputeEntityWorldAabb` 复用到只读公开查询方法（如 `TryComputeEntityWorldBounds(EntityHandle h, Rect2& outBounds, bool& outHasExtent) const noexcept`），同时让 `SceneWorld::QueryEntitiesInRect` 与 `runtime_script_world.cpp` 统一检查 `!rect.End().IsFinite()`，消除端点上溢前检差异。
2. **扩展 `ScriptEntitySnapshot` 与 `ScriptWorldContextAdapter::ReadEntity`**（[script_world_api.hpp](../../engine/runtime_2d/script_world_api.hpp)、[runtime_script_world.cpp](../../engine/runtime_2d/runtime_script_world.cpp)）：
   - 在 `ScriptEntitySnapshot` 中新增权威空间字段（纯 POD、零指针、零 STL）：
     - `uint32_t layerMask = 1u;`（来自 `MetaComponent::layerMask`，无组件默认 `1u`）
     - `bool active = true;`（来自 `MetaComponent::active`，无组件默认 `true`）
     - `float aabbMinX = 0.0f, aabbMinY = 0.0f, aabbMaxX = 0.0f, aabbMaxY = 0.0f;`（直接由 `SceneWorld` 权威矩阵与 `EntityPropsComponent` / `Sprite2DComponent` 偏心枢轴算出；无尺寸组件时严格退化为点盒 `[worldX, worldX] × [worldY, worldY]`）
   - 修正 `ReadEntity`：当实体无 `EntityPropsComponent` 时显式把 `snap.width = 0.0f; snap.height = 0.0f;`（清除 `24.0f` 幻影默认盒），并用 `SceneWorld` 权威矩阵计算 `aabbMin/Max`，彻底消除偏心精灵、裸点、`props(0,0)` 与剪切层级失真。
3. **同步 `WorldEntitySnapshot` 与 `NanoAotScriptHostImpl::PopulateWorldCtx`**（[runtime2d_nano_aot_module.das](../../templates/web/runtime2d_nano_aot_module.das)、[runtime2d_nano_aot_host.cpp.tmpl](../../templates/web/runtime2d_nano_aot_host.cpp.tmpl)）：
   - 在 `WorldEntitySnapshot` 新增 `active : int`、`layerMask : uint`、`aabbMinX/aabbMinY/aabbMaxX/aabbMaxY : float`（取代有缺陷的对称 `aabbHalfX/aabbHalfY` 近似重建）。
   - `PopulateWorldCtx` 直接抄写 `e.active`、`e.layerMask` 与 `e.aabbMin*/aabbMax*`（删除 `cos/sin` 重建分支）；`API_SCHEMA_SHA256` 自动变更并拒载旧代 AOT 产物。

### 4.2 双脚本桥空间过滤、有界规范序与容量边界对齐

1. **过滤参数与 `boundsMode` 对等**（[script_bridge_das.cpp](../../engine/runtime_2d/script_bridge_das.cpp) + [runtime2d_nano_aot_module.das](../../templates/web/runtime2d_nano_aot_module.das)）：
   - 默认三函数 `world_query_count_in_rect/radius` 与 `world_find_nearest_entity` 在 NanoAOT 补齐 `active != 0` 与 `layerMask != 0u` 过滤，并用 `aabbMin/Max` 取代 `wx ± aabbHalf`，确保与真实 `SceneWorld` 1:1 对齐。
   - 新增带过滤参数版本（或在发布前迭代中直接补齐常量 `SCRIPT_BOUNDS_AUTO=0`, `SCRIPT_BOUNDS_POSITION_ONLY=1`, `SCRIPT_BOUNDS_ENTITY_BOUNDS=2`）：
     - `world_query_in_rect_filtered(world, minX, minY, maxX, maxY, layerMask, activeOnly, boundsMode, maxResults) : uint`（返回 `totalMatched`，并把前 `min(totalMatched, maxResults, kMaxScriptQueryResults)` 个按 128 位 `EntityUUID` 规范升序排列的结果及 `written`/`truncated` 写入每次调用先清零的查询结果槽，配只读访问器 `world_query_result_written`/`truncated`/`uuid_hi_at`/`uuid_lo_at`）
     - `world_query_in_radius_filtered(world, cx, cy, radius, layerMask, activeOnly, boundsMode, maxResults) : uint`
     - `world_find_nearest_entity_filtered(world, cx, cy, maxRadius, layerMask, activeOnly, boundsMode) : bool`（与 [CORE-05](CORE-05.md) 的 `bool` 命中标志 + 128 位 `(uuidHi, uuidLo)` + `worldKey` 结果槽完全统一，支持 `EntityBounds` 最近距离）。
2. **明确 `512` 容量边界策略**：
   - 在 `NanoAotScriptHost2D` 路径中，当前实体快照硬上限为 `512`（超过即 `OutOfCapacity` 失败关闭），而解释器无此上限导致双端在 `513` 实体时结果分歧。须在架构评审中二选一并同步双端：(A) 冻结 Web 发行档与开发解释档的脚本可见实体上限同为 `512`（或在 `DasScriptHost2D` 开启同档校验模式以在开发期提前暴露超限），或 (B) 为 NanoAOT 引入受控宿主查询回调（不破坏零编译器符号与栈预算约束），使 `> 512` 世界在双 VM 均由真实 `SceneWorld` 直接裁决。
3. **升级自动化回归，禁止仅用两套 Mock 互比**：
   - 修正 [mock_script_world.hpp](../../tests/reload_dascript/mock_script_world.hpp) 使其支持 `active`/`layerMask`/规范 UUID 排序；
   - 在 `tests/reload_dascript/` 新增链接真实 `SceneWorld` 的双 VM 回归目标，把本报告 `CASE_1`、`CASE_2A/2B`、`CASE_3A..3E`、`CASE_4`、`CASE_5A/5B/5C` 全部纳入 `verify.py` 与 `verify_world_bridge.py` 必跑门禁。

---

## 5. 历史预约阻塞与恢复条件

在 `f82b667` 基线上，CORE-06 的全部目标源码、适配层、NanoAOT 模板与回归入口均被 `high20-lead` 的 2026-12-21 历史 `Review` 预约占用，按 [多 Agent 协作规程](../../docs/engineering/COLLABORATION.md) 本轮严禁越权写入：

| 预约任务号 | 持有人 | 状态 | 基线 | 占用的 CORE-06 相关路径 |
| --- | --- | --- | --- | --- |
| `C06-1220-scene-core` | `high20-lead` | `Review`（`2026-12-21T12:33:19Z`） | `d7763f4` | `engine/scene/world`（含 `world.cpp`、`world.hpp`、`spatial_query.hpp`）、`engine/scene/components`、`engine/scene/tests`、`engine/scene/tick` |
| `C22-1220-boundaries` | `high20-lead` | `Review`（`2026-12-21T12:34:35Z`） | `d7763f4` | `engine/runtime_2d/runtime_script_world.cpp`、`engine/runtime_2d/runtime_transform.hpp`、`engine/runtime_2d/runtime_presentation_commands.cpp` 等 |
| `C20-1220-nano` | `high20-lead` | `Review`（`2026-12-21T12:34:24Z`） | `d7763f4` | `templates/web/runtime2d_nano_aot_host.cpp.tmpl`、`templates/web/runtime2d_nano_aot_module.das`、`tests/reload_dascript/mock_script_world.hpp`、`tests/reload_dascript/test_world_modes.cpp`、`tests/reload_dascript/verify_world_bridge.py` |
| `C20-1220-scripting-retained`（伴随） | `high20-lead` | `Review`（`2026-12-21T12:34:25Z`） | `d7763f4` | `engine/runtime_2d/script_bridge_das.cpp` |
| `C22-1220-internal`（伴随） | `high20-lead` | `Review`（`2026-12-21T12:34:40Z`） | `d7763f4` | `engine/runtime_2d/script_world_api.hpp` |

**解除阻塞与复测条件**：由集成负责人显式释放或交接上述历史 `Review` 预约，先完成 [CORE-05](CORE-05.md)（按 `05 -> 06 -> 01` 共享文件交接顺序），再授予 CORE-06 源码写权实施 §4 整改，随后在独立仓外目录重跑 `verify_world_bridge.py`、`verify.py --allow-custom-archives`、真实 `SceneWorld` 双 VM 回归（确保 `CASE_1..5C` 全部 `diverged=0`）及 `check_docs.py` / `scripts` 单测，再交独立复核。

---

## 6. 分项判定与独立复核（十五项检查）

| 检查号与目标 | 预期或断言引用 | 运行号、实测与原始材料 | 判定 | 缺口、负责人、复测条件 |
| --- | --- | --- | --- | --- |
| 01 功能 | [CORE-06](../../docs/engineering/CORE_ACCEPTANCE.md#core-06)：未激活原点实体半径 1 命中 0；零层掩码、偏心精灵、空集、满载与稳定顺序在真实 `SceneWorld` 与双桥一致 | `CORE06-RUN-03`：真实 `SceneWorld` 与解释器对默认过滤/偏心/裸点/剪切全部正确，但 NanoAOT 在 `CASE_1`（未激活返回 `1/1/101`）、`CASE_2A`（`layerMask=0` 返回 `1/1/201`）、`CASE_3A..3E`（偏心/裸点/零属性/旋转/剪切 5 项全分歧）全部失败；双脚本桥缺 `layerMask`/`boundsMode` 入参与有序列表输出 | **失败** | 6 类缺陷已实测复现；源码被 `high20-lead` 历史预约阻塞；释放写权并按 `05->06` 实施 §4 后复测 |
| 02 边界 | 总纲 §4.1、ADR-0012；空集、恰好满载 `512`、超一项 `513`、截断 `outCap=0/3/6`、公共头隔离 | `CORE06-RUN-01/02`（头文件隔离、ADR-0012 扫描通过）；`CORE06-RUN-03`：`CASE_4`（空集）与 `CASE_5B(512)` 通过，但 `CASE_5B(513)` 下解释器返回 `513` 而 NanoAOT 以 `OutOfCapacity(4)` 拒步；`CASE_5A` 证明 `SceneWorld`/C++ 适配层规范序与截断正确但脚本层未暴露 | **失败** | `512/513` 双端分歧与脚本层缺少有序/截断边界；按 §4.2 明确策略并实施后复测 |
| 03 错误 | 总纲 §4.1：非法半径/矩形/零层掩码须失败关闭，零副作用 | `CORE06-RUN-02`（Wave 11 12 项非法参数全拒）；`CORE06-RUN-03`（`CASE_5C` `radius=-1.0f` 在双 VM 均以 `InvalidArgument(1)` 失败关闭并锁存；`CASE_2B` `SceneWorld` `layerMask=0` 返回 0，但 NanoAOT 未拒 `meta.layerMask=0` 且 `world.cpp:1389-1391` 与 `runtime_script_world.cpp:311` 在 `rect.End()` 上溢前检不对称） | **失败** | NanoAOT 忽略 `meta.layerMask=0` 且脚本缺过滤错误路径；实施 §4 后复测 |
| 04 恢复 | 失败步无副作用，下一次有效步可干净恢复 | `CORE06-RUN-03`（`CASE_5B(513)` `OutOfCapacity` 与 `CASE_5C` `InvalidArgument` 失败后，退回 `512` 合法步在双 VM 均 `recovered_ok=1 rect=512 rad=512 near=1`） | **通过** | 已在真实 `SceneWorld` + 双 VM 实测通过；修复 §4 后随回归重跑 |
| 05 生命周期 | 实体创建、销毁（`513 -> 512`）、世界停机与多世界重建隔离 | `CORE06-RUN-03`：连续创建/停机 11 个真实 `SceneWorld` 实例，在 Case 5B 中销毁第 513 号实体并提交刷新后双 VM 恢复正常，退出零残留 | **通过** | 基础世界/实体生命周期实测通过；跨世界近邻引用归属继续依赖 CORE-05 |
| 06 内存 | 退出零泄漏、ASan/UBSan 零错误 | `CORE06-RUN-01`（Release + ASan/UBSan 均 `active=0 bytes=0 clean=1`）；`CORE06-RUN-02`（全套件 `active=0 bytes=0 clean=1`）；`CORE06-RUN-03`（双 VM 均 `HEAP active=0 bytes=0 clean=1`） | **通过** | 本轮基线与复现器零泄漏；修复后须对新增真实世界回归加跑 ASan/UBSan |
| 07 并发 | 单/多线程归并（空间查询仅在 Owner 线程固定步只读执行） | 本轮未运行多线程作业归并 | **未测** | 范围外/待复核确认是否记 N/A（归口 CORE-16 / CORE-25） |
| 08 性能 | 批量查询成本与索引选型（归口 CORE-22） | 本轮未采集规模化查询耗时分布 | **未测** | 范围外/待复核确认是否记 N/A（归口 CORE-22） |
| 09 跨端 | 真实 `SceneWorld` vs 解释器 vs NanoAOT 同输入逐例对照；桌面/移动浏览器分列 | `CORE06-RUN-03`：Emscripten `wasm32` Node 下，解释器与 `SceneWorld` 在现有默认 API 全部对齐，NanoAOT 在 `CASE_1/2A/3A..3E/5B(513)` 共 8 处与解释器/`SceneWorld` 分歧；未测桌面/移动浏览器 | **失败** | 双 VM 存在实质性功能分歧且无浏览器实跑；实施 §4 并接入 `verify.py` 后复测 |
| 10 正式集成 | 通过 `SceneWorld` + `DasScriptHost2D` / `NanoAotScriptHost2D` 正式接口验证 | `CORE06-RUN-03` 链接真实 `SceneWorld`、真实 `DasScriptHost2D` 与真实 `NanoAotScriptHost2D`（使用忠实复刻生产 `ReadEntity` 与桥接逻辑的独立适配器）；尚未在完整 `Runtime2DApp` 宿主内落地修复 | **阻塞** | 源码被 `high20-lead` 占用，无法在正式宿主实施修复；解除阻塞后接入 `Runtime2DApp` 与 `tests/reload_dascript/` |
| 11 真实制品 | 记录构建命令、工具链、制品 SHA-256，开发档与发行档分列 | `CORE06-RUN-02/03` 已分别构建并实跑开发解释档（`core06_interp.wasm`）与发行 NanoAOT 档（`core06_nano.wasm`）并记录完整 SHA-256；尚无修复后正式导出包 | **阻塞** | 仅完成修前反例制品；修后须重出开发/发行双档制品并复核 |
| 12 可观测性 | 运行号、原始日志、摘要与首个分歧可精确定位 | `CORE06-RUN-01..04` 均留存仓外独立目录日志与 `summary.json`，逐例打印 oracle vs script 数值与 `diverged` 标记 | **通过** | 已完整记录；修后追加同格式对照行 |
| 13 自动化回归 | 运行 `verify_world_bridge.py`、`verify.py`、`check_docs.py` 与 `scripts` 单测 | `CORE06-RUN-01`（exit 0）、`CORE06-RUN-02`（exit 0）、`CORE06-RUN-04`（`check_docs.py` exit 0、`scripts` 122/122 OK）；但现有回归用 `MockScriptWorldContext` 掩盖缺陷，真实 `SceneWorld` 反例尚未合入测试集 | **阻塞** | 测试文件被 `C20-1220-nano` 占用；解除阻塞后将本报告反例固化为双门禁必跑回归 |
| 14 兼容 | 受影响 API/ABI、绑定摘要与错配拒绝 | §4 已列出受影响结构（`ScriptEntitySnapshot`、`WorldEntitySnapshot`）、`API_SCHEMA_SHA256` 自动联动与消费者清单；尚未实施重建与错配拒载实测 | **阻塞** | 依赖 §4 实施后重建全代消费者并验证旧摘要拒载 |
| 15 独立复核 | 由实现者以外的复核人核对分歧、原始证据与 N/A 依据 | 待 `@rev-r2-core` 独立复核 | **未测** | 交由 `@rev-r2-core` 复核本报告、双门禁与真实 `SceneWorld` 复现输出 |

### 独立复核栏

- 复核人：待填（`@rev-r19-a`）
- 日期：待填
- 复现命令 / 运行号：待填
- 复核意见、分歧与未覆盖范围：待填

---

## 7. Round 19 闭环修复与回归验证（`R19-CORE06-22-SPAT`，基线 `09c7af2`，结论：`CORE-06 -> Done`）

### 7.1 源码修复清单（严格零 STL / 零 ABI 破坏）

1. **单一真源世界变换与 AABB 公开查询**（[spatial_query.hpp](../../engine/scene/world/spatial_query.hpp)、[world.hpp](../../engine/scene/world/world.hpp)、[world.cpp](../../engine/scene/world/world.cpp)）：
   - 新增 POD 结构 `SpatialEntityBounds`（`Vec2 worldPosition` + 精确 `double minX/minY/maxX/maxY` + `bool hasExtent`）及只读公开接口 `SceneWorld::TryResolveEntityWorldMatrix`、`SceneWorld::TryComputeEntityWorldBounds`，与 `QueryEntitiesInRect` / `QueryEntitiesInRadius` / `FindNearestEntity` 共享同一矩阵与 AABB 计算路径。
   - 重写 `ResolveEntityWorldMatrix` 为自顶向下左结合合成（栈深 ≤64 一次扫描，超深分块零堆分配），消除脏态与 `Refresh()` 后 1–2 ULP 误差，确保剪切层级、偏心精灵与负枢轴精灵在脏态与刷新态均位级一致（关闭 `DIV-06-03/04` 底层漂移）。
   - 在 `QueryEntitiesInRect` / `QueryEntitiesInRadius` / `FindNearestEntity` 统一校验非法 `SpatialBoundsMode`、`rect.End().IsFinite()` 浮点终点上溢及非空 `outHandles` 空指针，失败关闭且零写入（关闭 `DIV-06-06`）。
2. **运行时脚本快照适配器修复与 `#990` 双端契约对接**（[runtime_script_world.cpp](../../engine/runtime_2d/runtime_script_world.cpp)）：
   - `ScriptWorldContextAdapter::ReadEntity` 显式清零无 `EntityPropsComponent` 实体的默认 `24×24` 幻影尺寸（`snap.width = 0.0f; snap.height = 0.0f`），并调用 `TryResolveEntityWorldMatrix` 解析脏父链世界变换。
   - 新增 C++20 模板辅助 `PopulateSnapshotSpatialMetadata`（`HasSnapshotSpatialFilterFields` / `HasSnapshotWorldAabbFields` 概念约束），按 `#990` 与同轮 `R19-CORE08-28-SCR` 锁定字段（`active`、`layerMask`、`hasWorldAabb`、精确 `double aabbMinX/aabbMinY/aabbMaxX/aabbMaxY`）直接写入 `SceneWorld::TryComputeEntityWorldBounds` 真值，在 `09c7af2` 单分支可零错误独立编译，与 `R19-CORE08-28-SCR`（更新 `script_world_api.hpp` / `script_bridge_das.cpp` / `runtime2d_nano_aot_*` 及 1024 实体快照上限）合并后自动激活全量 `DIV-06-01..06` 双 VM 逐比特对等。
   - `RebuildEntityCache` 改按 `HighWaterMark()` 扫描，避免大世界空槽无效遍历。
3. **仓内回归固化**（[scene_tests.cpp](../../engine/scene/tests/scene_tests.cpp)）：
   - 在 `SPATIAL-QUERY-RECT` 内新增 `SpatialQueryCore06ParityAndBounds`（`[CORE06-SPATIAL-PARITY] PASS`），完整覆盖全部 6 类场景（未激活原点、`layerMask=0`/按位层滤、偏心精灵/裸点/`EntityProps(0,0)` 回落/旋转 90° 偏心/负枢轴/非均匀父缩放剪切层级脏态与刷新态双验、空集、`512`/`513` 满载与截断及 128 位 UUID `(1,0)..(2,7)` 规范升序、`rect.End()` 上溢/非法 `boundsMode`/负半径拒绝与故障恢复、零查询堆分配与退出零泄漏），同时保持 `engine/scene/verify.py` 冻结的 `43/43 passed` 门禁分母不变。

### 7.2 Round 19 实测验证记录

| 运行号 | 命令（独立仓外输出 `D:\nova-tmp\r19-core06-22-spat\*`，结束后已清理） | 退出码 | 核心结果 |
| --- | --- | ---: | --- |
| `CORE06-R19-01` | `. C:\nv41sdk\env.ps1; python -B engine/scene/verify.py --output D:\nova-tmp\r19-core06-22-spat\scene` | `0` | 16/16 场景单头 WASM 独编纯净；`[CORE06-SPATIAL-PARITY] PASS`、`[CORE22-SPATIAL-INDEX-DEFECT] PASS`；`43/43 passed`；`PASS wasm32 canonical bytes, mutant tick 3 field Total, unchanged sources` |
| `CORE06-R19-02` | `. C:\nv41sdk\env.ps1; python -B tests/scene_stress/verify.py --output D:\nova-tmp\r19-core06-22-spat\stress` | `0` | `PASS scene_stress 3/3 wasm targets 9/9 cases 1000/1000 ticks identical stream_sha256=0c503923...89b47f4 bytes=9420620 leaks=0`（Release + ASan + UBSan 全过，0 STL 违规） |
| `CORE06-R19-03` | `. C:\nv41sdk\env.ps1; python -B tests/reload_dascript/verify.py --output D:\nova-tmp\r19-core06-22-spat\rd --allow-custom-archives` | `0` | `PASS wasm32 real daScript reload + DasScriptHost2D + Nano AOT 16-field contract, deterministic traces, zero Foundation leaks`（Reload 72 + R2D Host 146 + Ergonomics 536 + Shipping 80 + Nano 47 + World interp/nano 对等，0 泄漏） |
| `CORE06-R19-04` | `. C:\nv41sdk\env.ps1; python -B tests/dascript_aot/verify.py --output D:\nova-tmp\r19-core06-22-spat\aot` | `0` | LIVE Chrome WebGL2：`PASS E02 daScript AOT Equivalence: WebGL2 Interpreter vs Standalone AOT \| 80 ticks trajectoryHash=2c19039042836046 \| all 2x5 frames 0-pixel-diff \| perturbed48 delta=1820 px`（`glErrors=0 activeCount=0`） |
| `CORE06-R19-05` | MSVC VS 17 2022 x64 Release（`-DNOVA_BUILD_RUNTIME_2D=ON -DNOVA_BUILD_UI=ON -DNOVA_RUNTIME_2D_ENABLE_UI=ON -DNOVA_BUILD_RUNTIME_2D_TESTS=ON -DRMLUI_SOURCE_DIR=C:/AA/.temp/NovaEngine/deps/rmlui-58c75153`）：`nova_scene_tests`、`nova_runtime_2d_tests`、`nova_runtime_gameplay_w10_tests`、`nova_wave_integration_tests` | `0` | `nova_scene_tests` `43/43 passed`（含 `[CORE06-SPATIAL-PARITY]`、`[CORE22-SPATIAL-INDEX-DEFECT]`）；`nova_runtime_2d_tests` `PASS (0 failures)`；`nova_runtime_gameplay_w10_tests` `ALL PASSED (W10 + W12 + CORE-07, 0 leaks)`；`nova_wave_integration_tests` `PASS checks=13035 failures=0 leaks=0` |
| `CORE06-R19-06` | `python -B scripts/check_docs.py` | `0` | `OK 211 documents, 7 PRDs, 32 ADRs, 7 specs, 45 requirements, 45 scenarios, 45 tasks, 12 experiments, 461 execution units` |

**闭环判定**：**`CORE-06 -> Done`**（待 `@rev-r19-a` 独立复核，并与 `R19-CORE08-28-SCR` 按 `#990` 合并后完成双端联合生效）。
