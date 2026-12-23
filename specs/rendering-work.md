# 渲染整改派工与交接登记

[分包契约与写集](rendering-plan.md) · [父包及验收命令](../docs/rfc/0012-p0-lean-playable-web-core.md) · [逐项阻断条件](../docs/engineering/RENDERING_ACCEPTANCE.md) · [协作规程](../docs/engineering/COLLABORATION.md) · [证据模板](../docs/templates/EVIDENCE.md)

## 1. 接到一个编号时

1. **查授权。** 后续受领开发任务时，记录用户授权原文或任务链接、适用范围和当前 ADR 状态。已获授权的 RFC-0012 修复按原范围继续。ADR-0007、0008 的 Proposed 不代表正式采纳；[ADR-0026](../docs/adr/0026-native-graphics.md) 已依 2026-12-17 项目负责人决定（Windows Native 采用 Direct3D 12 / DX12）转为 `Accepted`，但 N00–N04 源码实施仍待 G16 归档并释放共享锁后再启动。授权明确覆盖的设计沿用原授权，授权不含的新依赖、正式替换或兼容承诺只停对应改动，不能从排期或历史 Done 推出批准。
2. **查输入。** 在 §2 定位行，按[分包表](rendering-plan.md)找到模块、父包与允许的最大范围。读取 §3 需要的交接物、[验收矩阵 §1.2](../docs/engineering/RENDERING_ACCEPTANCE.md)同号反例及父包命令。指定生产者和至少一个真实消费者。缺失输入仅能先做不依赖它的准备工作。
3. **取得唯一写权。** 集成负责人在同一版本文登记 §4 记录并更新 §2。检查所有 Active、Review、Blocked 行的实际文件与目录前缀冲突、生成器和输出、设备及端口。确认后回告执行者。未领用的空白行没有写权。任务代理交付说明，不能各自编辑这张表。
4. **按交接物实施。** 先交能复用的输入、反例和版本，再交生产者与消费者。发生冲突保留原始反例、两处出处及影响范围，交集成负责人处理。禁止由消费者自行发明字段、临时复制一套实现或越界修改上游。
5. **结案。** 写入实际输入、输出、失败和重试结果、下一次有效操作及缺口，独立复核通过后再标 Done。验收未通过、缺设备或没有实测时单列结论。只有提交接口样本的行仍然未完成。共享文件返工要重新登记并使受影响的下游证据失效。

## 2. 当前登记

2026-12-20 的共享文件与设备接管见 §4 的 H20-1220。仅在本批所需的重叠范围内交接，原成果继续保留。

2026-12-17 16:31 +08 接力组已停止源码写入，交回复核。原批次的锁记录按历史状态保留，不能据此认定原持有人已经退出或仍在写入。接续差异见 §4 的 B-1217-R。

此表是 RFC-0012 的 WP、G、N **人工登记入口**。`board.py`、`work_plan.py` 只处理旧阶段的任务与子项，不读取下列锁与依赖。不要为新派工重开 C 组、覆盖历史结果或改 45 / 461 分母。G00、G01 已完成文档，出处见[交接](../docs/HANDOFF.md)。下表保留原批次负责人，接续状态及交回范围见 §4。

“硬前置”是取得正式集成输入的最小要求。编号默认表示有同版可复用结果，明确写“接口”时只要求 §3 的交接证据。登记号指向 §4 单次记录，`—` 表示尚无持有人、写集或实测。状态按 Planned → Ready → Active → Review → Done 流转，Blocked 继续占用已领范围。任务状态与复测结论分开。

| 项目 | 硬前置 | 交付给下游的内容 | 状态 | 负责人 / 登记号 |
|---|---|---|---|---|
| WP-01 | WP-00 | 基础库与分配失败回归 | Done | `wp01-mem` / `wp01-seq` / `wp01-math-text` / `r2-mod-8` (`R-20261217-01a/b/c`，`#606` + Gate A `#712` 通过) |
| WP-02 | WP-00 | 时钟、暂停和任务接口 | Done | `wp02-kernel` (`R-20261217-02a/b`，`#550`/`#596` + Gate A `#712` 通过) |
| WP-04 | WP-00 | SceneWorld 组件和稳定抽取 | Done | `wp04-scene` (`R-20261217-04`，`#634` + Gate A `#712` 通过，已破 `nova_scene -> nova_kernel` 倒挂) |
| WP-05 | WP-00 | 输入、焦点与取消 | Done | `wp05-input` (`R-20261217-05`，`#545` + Gate A `#712` 通过) |
| G02 | G01 | 资源代次、退役、绑定描述和状态接口 | Done | `g02-rhi-res` (`R-20261217-G02`，`#590`/`#647`/`#676` + Gate A `#712` 通过) |
| G03 | G02 接口 | 命令流、Null、Vulkan、GLES3 协议适配 | Done | `g03-rhi-cmd` (`R-20261217-G03`，`#590` + Gate A `#712` 通过；Android NDK 真机另记缺口) |
| G04 | G02、G03 接口 | WebGL2 解释器与绑定检查 | Done | `g04-webgl2` (`R-20261217-G04`，`#689` + Gate A `#712` 通过) |
| WP-03 | G02、G03、G04 接口 | 所有解释器、设备代理与原包剩余项联合验收 | Done | G02–G04 汇合验收通过（`#590`/`#689` + Gate A `#712`；Android 真机另记缺口） |
| G05 | G01 | 资产租约、版本与视图生命周期 | Done | `g05-asset` (`R-20261217-G05`，`#682` + Gate A `#712` 通过，已破 `nova_asset -> scene/rhi` 倒挂) |
| WP-06 | G05 接口 | Baker、Loc、资产与原包剩余项 | Done | 余项 `wp06-baker-loc` (`R-20261217-06b`，`#656` + `G05` `#682` + Gate A `#712` 通过) |
| Gate A | WP-01 至 WP-06 | 干净构建、功能结果、两套同批性能报告与归因 | Done | `env-gate`（`#712` 单快照 `0903bd85...` 100% PASS：CTest 30/30、Python 单测 222/222、Tier A `357,284 B`/`372,710 B`、Tier B `874,322 B`/`934,882 B`、`check02` 0 超调、`perf-gate 14/14`） |
| G06 | Gate A | 阶段包、反射、目标输入、可复算的样本 | Review | `g06-shader-tool` (`R-20261217-G06`，`#587` `verify-g08-g10` `VERIFIED PASS`；待 WP-07 汇合后标 Done) |
| G07 | G06 接口 | 程序与管线解析、映射、缓存及错误样本 | Review | `g07-shader-rt` (`R-20261217-G07`，`#640`/`#684` `verify-g08-g10` 含 Chrome `wire05` 全项 `VERIFIED PASS`；WP-07 G06–G10 全过，待汇合标 Done) |
| G08 | Gate A | 有序图与执行器输入、失败定位 | Review | `g08-render-core` (`R-20261217-G08`，`#640` `verify-g08-g10` 含 Chrome `wire03` 全项 `VERIFIED PASS`；待 WP-07 汇合后标 Done) |
| G09 | G07、G08 接口 | 保序合批、双布局、资源和上传区间 | Review | `g09-batcher2d` (`R-20261217-G09`，`#654` `verify-g08-g10` 含 Chrome `check01`/`render2d_gpu` 全项 `VERIFIED PASS`；待 WP-07 汇合后标 Done) |
| G10 | G09 接口 | 粒子顺序、混合与恢复 | Review | `g10-vfx` (`R-20261217-G10`，`#530` `verify-g08-g10` `VERIFIED PASS`；待 WP-07/G13 消费端联调后标 Done) |
| WP-07 | G06 至 G10 接口 | 图形模块、工具与 VFX 的包内回归 | Review | G06–G10 均已 `VERIFIED PASS`（`#587`/`#640`/`#654`/`#684`/`#530`），写锁已释放；待 G16 归档后标 Done |
| G11 | Gate A | 字形、网格与纹理失效 | Review | `g11-ui-core` (`R-20261217-G11`，`#627`/`#650` `verify-g11-wp09` 含 `#641` 减重增量全 4 项 `VERIFIED PASS`，写锁已释放；待 G16 汇合后标 Done) |
| WP-08 | G11 接口 | UI 桥与原包回归 | Review | G11 已 `VERIFIED PASS`（`#627`/`#650`），写锁已释放；待 G16 归档后标 Done |
| WP-09 | Gate A | 窗口顺序、模态与关闭失效 | Review | `wp09-windowstack` (`R-20261217-09`，`#627` `verify-g11-wp09` 三档 `VERIFIED PASS`；待 WP-11 消费端联调后标 Done) |
| G12 | G06、G07 接口 | 离线包、目标、拒载样本及冒烟切换入口 | Review | `g12-builder` (`R-20261217-G12`，`#702` `verify-g11-wp09` 全 5 项 `VERIFIED PASS`；待 G15/G16 同批切换实跑后标 Done) |
| WP-10 | G12 接口 | 导出、诊断、Probe 与原包回归 | Review | 余项 `wp10-diag-probe` / `r2-mod-6` (`R-20261217-10b` `#648` + `G12` `#702` 均已 `VERIFIED PASS`；待 G15/G16 汇合后标 Done) |
| G13 | WP-06 至 WP-10 包内交付 | 三条正式帧路径、脚本真值头、异步完成和输入放行接口 | Review | `g13-runtime2d` (`R-20261217-G13`，`#681` `verify-runtime` 全 6 项含 Chrome 与 UI/Probe/daScript 全开 `VERIFIED PASS`；待 WP-11/G16 汇合后标 Done) |
| WP-11 | G13 接口 | Runtime2D、相机与原包回归 | Review | G13 已 `VERIFIED PASS`（`#681`/`#693`），写锁已释放；待 G16 归档后标 Done |
| G14 | WP-11 包内交付 | 解释档和静态档同版迁移、HUD 夹具 | Review | `g14-scripting` (`R-20261217-G14`，`#622`/`#692` `verify-runtime` 含 Chrome `dascript_aot` 全项 `VERIFIED PASS`；待 WP-12/G16 汇合后标 Done) |
| WP-12 | G14 接口 | 脚本与原包回归 | Review | G14 已 `VERIFIED PASS`（`#622`/`#692`），写锁已释放；待 G16 归档后标 Done |
| G15 | WP-10、WP-11、WP-12 包内交付 | 与 G12 原写者合并模板、构建器和运行时 | Review | `g15-web-host` (`R-20261217-G15`，`#721` `verify-runtime` 含 Chrome `web_host` 直出 FBO 0 全项 `VERIFIED PASS`；待 G16 双档验收后标 Done) |
| WP-13 | G15 接口 | Web 组合回归，复核依赖正式消费端的上游断言 | Review | G15 与 G12 已 `VERIFIED PASS`（`#702`/`#717`/`#718`/`#721`），写锁已释放；待 G16 双档 Chrome 验收后标 Done |
| G16 | WP-13 组合回归 | 两档仓外工程与 11 条 Chrome 条件、全仓同批报告 | Ready | **暂停待续（Paused / Ready for 1-cmd resume，`#732` Option A）**：Gate A `#712`（14/14）与 G15 `#721` 已过；仓外 `%TEMP%\nova-g16-acceptance-game` 3/3 签名包已导出（`#726`），Chrome 暴露点号 `gameId` 问题已修为 `nova_g16_starfall_survivor`（`#729`–`#731`）；下轮续跑重导出 + C01–C11 Chrome E2E + `final-review` |
| WP-14 | G16 报告 | 工程结果、缺口和路径释放记录 | Planned | `integrator` + `env-gate` + `verify-runtime` |
| N00 | WP-14 归档并释放共享写集 | 原生构建、Android Vulkan 入口、DXIL/Metal 读写端与四端导出目标登记 | Planned | `native-prep`（仅只读盘点，零源码写权） |
| N01 | N00 共享接口 | Android 两档正式包及设备证据 | Planned | — |
| N02 | N00 共享接口 | Windows DX12 后端、运行壳、表面、字形与正式游戏包 | Planned | — |
| N03 | N00 共享接口 | Metal 后端、平台壳、签名 IPA 和真机记录 | Planned | — |
| N04 | G16、N01、N02、N03 报告 | 同版四端逐端复核与缺口清单 | Planned | — |

## 3. 交接规则

- **包内交付**要求父包内全部工作完成到当前可检验的边界，包括未拆到 G 行的余项。父包负责人只登记余项、公共入口和组合验收。父目录与已分给子项的文件不重复领用。G 行交接口时必须列提供者、生产物路径与 SHA-256、字段版本、一个可复现正例、一个最小反例、预期首错位置、消费人和未完断言。下游可以接入。真实消费端尚未交付时，上游留在 Review 并登记对应验证人及复测点，不能先报 Done。
- **同批切换**以隔离输出或兼容入口维持现有可用组合。G03 交命令定义和反例给 G04，WP-03 在所有解释端一致后才允许新流生效。G06 可先交反射与样本，G07 先接读端和坏包拒绝，G12 再接导出端。G13 先冻结脚本桥真值头，G14 只消费。G15 与 G12 原写者一起切换宿主与冒烟，原写者各改自己的路径。G16 检验真实制品，回填仍需端到端复核的上游项。
- **共享写权交还**必须逐文件登记。已交付文件从原记录的实际写集中划出，保留旧摘要、未合入差异、接收人和时间，再登记新持有人。Review 或 Blocked 不自动解锁。N00 的各公共入口由原属写者按[分包表 §4](rendering-plan.md)串行接管。原生平台可以提前只读准备工具链和目标信息。Web 移动实机证据缺失单独登记，不得据此假定 N 端成功或阻断无关平台准备。
- **复测与回退**按[兼容矩阵](../docs/engineering/COMPATIBILITY.md)。上游输入摘要变化时，集成负责人列出从本表可达且消费了该输入的行，记录修改影响、复跑入口和失效的旧报告。未变化的证据保持原版本。保留首次失败输入及首次不一致，不允许用后一次通过覆盖原结果。

## 4. 单次登记格式

由集成负责人在本节末尾追加一条记录并回填上表。一次只登记一位写者。多写者的联合交付共享一个批次，各有记录。无 Git 时按仓库相对路径记录实际文件 SHA-256、新增路径及本地差异，不能虚构修订号。

| 登记内容 | 必填信息 |
|---|---|
| 身份 | 批次、登记号、WP 与 G/N 子项、授权来源、执行人与独立复核人 |
| 输入 | 代码基线、上游记录、输入工件与摘要、目标档、依赖交付或未满足项 |
| 独占 | 允许的文件全路径清单或目录前缀、只读边界、生成路径、仓外输出、设备、端口和锁定时间。禁止模糊通配符 |
| 交接 | 正常结果、失败结果、原始证据链接、命令、复核结论、消费人、未完断言、受阻原因和解除条件 |
| 退出 | 释放或移交路径、交还时摘要、时间、下一持有人、需重跑的下游及回退制品 |

### 批次 `B-20261217-P0` 单写者锁与登记台账

- **授权来源**：[RFC-0012](../docs/rfc/0012-p0-lean-playable-web-core.md)（`Accepted`）、[RFC-0013](../docs/rfc/0013-rendering-architecture.md)、[ADR-0024](../docs/adr/0024-four-platform-delivery.md)、[ADR-0025](../docs/adr/0025-architecture-consistency.md)、[ADR-0026](../docs/adr/0026-native-graphics.md)（`Accepted`，2026-12-17 Windows DX12 决定 `#153`/`#210`/`#303`）及 2026-12-17 协调派工 `#1–#85`。
- **代码基线**：Git `main` `18da8cf`（`Initial commit: NovaEngine pure 2D offline core engine (ADR-0024 four-platform baseline)`），开工前干净工作树。
- **锁定时间**：`2026-12-17T06:51:00Z`（`integrator` 统一核对全 32 路仓内源码写者 + 1 路集成文档写者 + 2 路仓外 G16 验收工程写者，0 路径重叠、0 父子目录冲突）。
- **只读、复核、审计与协调角色（零仓内引擎源码写权）**：
  - `integrator`：独占 `specs/rendering-work.md`, `docs/HANDOFF.md`, `CHANGELOG.md`, `docs/engineering/PRODUCTION_READINESS.md` 及集成合并/台账核对。
  - `env-gate`：全仓只读；独占仓外输出 `$env:TEMP\nova-p0-gate-*`（工具链发现、Gate A 与 G16 工程回归）。
  - `e2e-chrome-runner`：全仓只读；串行调度本地 Chrome WebGL2 GPU 套件（`$env:TEMP\nova-chrome-e2e\*`），防止多路 GPU 上下文与端口冲突。
  - `wave-merge-helper` / `spec-contract-sync`：全仓只读；协助 `integrator` 做跨模块编译联调（`$env:TEMP\nova-merge-check`）与契约/台账对齐。
  - `native-prep` / `n01-android-design` / `n02-windows-design` / `n03-ios-metal-design`：全仓只读；N00–N03 工具链盘点、蓝图与跨平台兼容性审查。
  - `verify-core` / `verify-wp01` / `verify-wp02-04` / `verify-wp05-06` / `verify-rhi` / `verify-g02-g03` / `verify-g04-webgl2` / `verify-render` / `verify-g06-g07` / `verify-g08-g10` / `verify-ui-tools` / `verify-g11-wp09` / `verify-g12-wp10` / `verify-runtime` / `verify-ext-infra`：全仓只读；独占仓外验证输出 `$env:TEMP\nova-v-*` / `$env:TEMP\nova-verify-*`。
  - `audit-stl-purity` / `audit-dep-graph` / `audit-perf-size` / `audit-memory-ub` / `audit-rendering-matrix` / `audit-docs-scripts`：全仓只读；持续审计 ADR-0012 零 STL、依赖方向、WASM 体积归因、并发/UB/64 KiB 栈安全、验收矩阵覆写与仓库卫生。
  - 仓外 G16 验收工程与测试脚手架（严格遵守 ADR-0022，禁止入仓）：`g16-game-gameplay`（`$env:TEMP\nova-g16-acceptance-game\{nova.project.json,scripts/,assets/,levels/}`，`#441` `verify-runtime` `VERIFIED PASS`，双档 `nova_build.py export/validate` 与 `nova_daslang_host.exe` 实编 `#448` 全过）、`g16-game-ui-loc`（`$env:TEMP\nova-g16-acceptance-game\{ui/,loc/,fonts/}`，`#416` `verify-runtime` `VERIFIED PASS`）及仓外验收脚手架 `g16-harness-1..8`（全 8 路含 Chrome WebGL2 slices 3/6 经 `#416`/`#446`/`#456` `verify-runtime` 独立 `VERIFIED PASS`），待 Gate A 通过后由 `r2-ops-5`/`r2-ops-6`/`verify-runtime`/`e2e-chrome-runner` 执行双档实编 11 条 Chrome 验收。

| 登记号 | WP / G 子项 | 执行人 | 独立复核人 | 独占写入范围（精确路径或以 `/` 结尾目录前缀） | 仓外输出 | 交接 / 依赖边界与当前状态 |
|---|---|---|---|---|---|---|
| `R-20261217-01a` | WP-01 | `wp01-mem` / `r2-mod-8` | `verify-wp01` | `engine/foundation/memory/`, `engine/foundation/accounting/`, `engine/foundation/foundation.hpp`, `engine/foundation/tests/test_memory.cpp`, `engine/foundation/tests/test_accounting.cpp`, `tests/memory_domains/`, `tests/harden_handles/` | `$env:TEMP\nova-wp01-mem` | Done（`#606` `verify-wp01` + Gate A `#712` 通过：`memory_domains` + `harden_handles` 2.75M 三档、0 STL/0 >4KiB 栈帧） |
| `R-20261217-01b` | WP-01 | `wp01-seq` | `verify-wp01` | `engine/foundation/sequence/`, `engine/foundation/hash/`, `engine/foundation/tests/test_sequence.cpp`, `engine/foundation/tests/test_hash.cpp`, `tests/harden_containers/`, `tests/sust01_container_san/` | `$env:TEMP\nova-wp01-seq` | Done（`#606` `verify-wp01` + `#595` `r2-gate-5` + Gate A `#712` 通过：`foundation_tests` 49/7130、`harden_containers` + `sust01` 三档、14/14 不可搬移/只复制探针闭环、保留 `ArrayRelocator` 与 `test_hash.cpp:743-760`） |
| `R-20261217-01c` | WP-01 | `wp01-math-text` / `r2-mod-8` | `verify-wp01` | `engine/foundation/text/`, `engine/foundation/math/`, `engine/foundation/tests/test_text.cpp`, `engine/foundation/tests/test_math.cpp`, `tests/harden_strings/`, `tests/harden_math/` | `$env:TEMP\nova-wp01-math-text` | Done（`#606` `verify-wp01` + Gate A `#712` 通过：`harden_math` + `harden_strings` 40k 三档、33/33 独立头闭合、0 STL） |
| `R-20261217-02a` | WP-02 | `wp02-kernel` | `verify-wp01` | `engine/kernel/core/`, `tests/harden_kernel/` | `$env:TEMP\nova-wp02-kernel` | Done（`#550` `verify-wp01` + Gate A `#712` 通过：四时钟域/64+256 扩容/堆化 `RuntimeTables`、`harden_kernel` 三档 11347 检查 0 泄漏哈希一致、0 STL/0 >4KiB 栈帧） |
| `R-20261217-02b` | WP-02 | `wp02-kernel`（承接原 `wp02-jobs`） | `verify-wp01` | `engine/kernel/jobs/`, `tests/job_stress/` | `$env:TEMP\nova-wp02-jobs` | Done（`#596` `verify-wp01` + Gate A `#712` 通过：`job_stress` 三档 12 矩阵 500 轮 `dag_xor=e6380ef58274da38` 0 泄漏、0 STL） |
| `R-20261217-04` | WP-04 | `wp04-scene` | `verify-wp01` | `engine/scene/`, `tests/scene_stress/`, `tests/entity_handle_compat/`, `tests/stress_multiworld/` | `$env:TEMP\nova-wp04-scene` | Done（`#634` `verify-wp01` + Gate A `#712` 通过：`engine/scene` 40/40、`entity_handle_compat` 23/23、`scene_stress` 与 `stress_multiworld` 三档 43911 检查、仅链 `nova_foundation`、0 STL/0 >4KiB 栈帧） |
| `R-20261217-05` | WP-05 | `wp05-input` | `verify-wp01` | `engine/input/`, `tests/harden_input/` | `$env:TEMP\nova-wp05-input` | Done（`#545` `verify-wp01` + Gate A `#712` 通过：`engine/input` 11/1058、`harden_input` 三档 138788 检查哈希一致、0 STL/0 >4KiB 栈帧） |
| `R-20261217-G02` | WP-03 / G02 | `g02-rhi-res` | `verify-g02-g03` | `engine/rendering/rhi/device/`, `engine/rendering/rhi/resources/`, `engine/rendering/rhi/sync/`, `engine/rendering/rhi/binding/`, `engine/rendering/rhi/rhi.hpp`, `engine/rendering/rhi/CMakeLists.txt`, `tests/harden_rhi_null/` | `$env:TEMP\nova-g02` | Done（`#590`/`#647`/`#676` `verify-g02-g03` + Gate A `#712` 通过：`harden_rhi_null` 三档 2166、Shipping 0 `NullDevice`/STL、`IDevice` 虚表不变、Shipping `.o` 减 51.7 KB） |
| `R-20261217-G03` | WP-03 / G03 | `g03-rhi-cmd` | `verify-g02-g03` | `engine/rendering/rhi/commands/`, `engine/rendering/rhi/backends/null/`, `engine/rendering/rhi/backends/vulkan/`, `engine/platform/gles3/gles3_device.cpp`, `engine/rendering/rhi/tests/`, `tests/rhi/` | `$env:TEMP\nova-g03` | Done（`#590` `verify-g02-g03` + Gate A `#712` 通过：`nova_rhi_tests` 37/1564、`gles3` 87/87、Chrome `CONF-01..05` 全过、Shipping `.o` 减 21.1 KB；Android NDK 真机另记缺口） |
| `R-20261217-G04` | WP-03 / G04 | `g04-webgl2` | `verify-g02-g03` | `engine/rendering/rhi/backends/webgl2/` | `$env:TEMP\nova-g04` | Done（`#689` `verify-g02-g03` + `#600` `r2-gate-4` + Gate A `#712` 通过：Chrome `GL-01..18` 774 检查、PBO 零回读、`#460` W1–W8 与 NV-1..8 闭环、Shipping `.o` 减 47.1 KB） |
| `R-20261217-G05` | WP-06 / G05 | `g05-asset` | `verify-wp01` | `engine/asset/`, `tests/data01_cook_runtime/`, `tests/asset_stress/`, `tests/check02_asset_evict/` | `$env:TEMP\nova-g05` | Done（`#682` `verify-wp01` + Gate A `#712` 通过：仅链 `nova_foundation`、`engine/asset` 96121、`check02` 5x 679495、`asset_stress` 154812、`data01` 三档全过） |
| `R-20261217-06b` | WP-06（余项） | `wp06-baker-loc` | `verify-wp01` | `tools/asset_baker/`, `engine/localization/`, `tests/loc_bidi/`, `tests/e2e_asset_bake/` | `$env:TEMP\nova-wp06-baker-loc` | Done（`#656` `verify-wp01` + Gate A `#712` 通过：`asset_baker` 26/26+`COOK-01..06`、`localization` 11/77484、`loc_bidi` 三档 61/61、`e2e_asset_bake` 三档 109681 检查） |
| `R-20261217-G06` | WP-07 / G06 | `g06-shader-tool` | `verify-g08-g10` | `tools/shader_compiler/` | `$env:TEMP\nova-g06` | Released（`#587`/`#678` `verify-g08-g10` `VERIFIED PASS`，B-1217-R2 停写释锁：33/33 单测 0 跳过、实跑 Slang 2026.24+Vulkan SDK `SL-01..05` 17 模块/21 负例/干净复算 SHA-256 与 DXIL NVSH v1 逐位一致；待 G16 归档后在 §2 标 Done） |
| `R-20261217-G07` | WP-07 / G07 | `g07-shader-rt` | `verify-g08-g10` | `engine/rendering/shader/`, `engine/rendering/core/pipeline_cache.hpp`, `engine/rendering/core/pipeline_cache.cpp`, `tests/shader_runtime/`, `tests/wire05_shader_prewarm/` | `$env:TEMP\nova-g07` | Released（`#640`/`#684` `verify-g08-g10` 全项 `VERIFIED PASS`，B-1217-R2 停写释锁：`shader_runtime` 实跑 Slang SDK 三档 9328 检查一致、`wire05_shader_prewarm` Chrome RTX 3060 Ti WebGL2 `19.38x`/`pixelDiff=0`、`#460` S1–S4 与 DXIL 逐位一致；待 G16 归档后在 §2 标 Done） |
| `R-20261217-G08` | WP-07 / G08 | `g08-render-core` | `verify-g08-g10` | `engine/rendering/core/render_pipeline.hpp`, `engine/rendering/core/render_pipeline.cpp`, `engine/rendering/core/render_target.hpp`, `engine/rendering/core/render_target.cpp`, `engine/rendering/core/core.hpp`, `engine/rendering/core/CMakeLists.txt`, `engine/rendering/core/tests/`, `tests/wire03_rendergraph_2d/` | `$env:TEMP\nova-g08` | Released（`#640`/`#654` `verify-g08-g10` `VERIFIED PASS`，B-1217-R2 停写释锁：`render_core_tests` 14/707、Shipping `-Oz` 0 告警、`wire03_rendergraph_2d` Chrome RTX 3060 Ti WebGL2 `maxChannel=0/pixels=0` + 12 负例 + 合并对比全过；待 G16 归档后在 §2 标 Done） |
| `R-20261217-G09` | WP-07 / G09 | `g09-batcher2d` | `verify-g08-g10` | `engine/rendering/renderer_2d/`, `tests/check01_batcher_gpu/`, `tests/render2d_gpu/` | `$env:TEMP\nova-g09` | Released（`#654` `verify-g08-g10` `VERIFIED PASS`，B-1217-R2 停写释锁：`renderer_2d_tests` 27/501459 零稳态分配、`check01` + `render2d_gpu` Chrome RTX 3060 Ti WebGL2 恢复 0 像素差、9/9 独立头、0 STL/0 >4KiB 栈帧；待 G16 归档后在 §2 标 Done） |
| `R-20261217-G10` | WP-07 / G10 | `g10-vfx` | `verify-g08-g10` | `engine/vfx/`, `tests/vfx2d/`, `tests/vfx_stress/` | `$env:TEMP\nova-g10` | Released（`#530`/`#654` `verify-g08-g10` `VERIFIED PASS`，B-1217-R2 停写释锁：`vfx2d` 2054+697 检查/0 泄漏、`vfx_stress` 2600 检查/0 热分配、0 STL/0 >4096B 栈帧、仅链 `foundation;rhi`；待 G16 归档后在 §2 标 Done） |
| `R-20261217-G11` | WP-08 / G11 | `g11-ui-core` | `verify-g11-wp09` | `engine/ui/rmlui_bridge.cpp`, `engine/ui/ui_system.hpp`, `engine/ui/ui_dom.hpp`, `engine/ui/ui.hpp`, `engine/ui/glyph_atlas.hpp`, `engine/ui/glyph_atlas.cpp`, `engine/ui/web_canvas_glyph.cpp`, `engine/ui/CMakeLists.txt`, `tests/ui/`, `tests/data03_ui_autobind/`, `tests/harden_ui_layout/`（及 `engine/ui/` 根目录新增拆分 TU，不含 `window_stack/` 与 `internal/`） | `$env:TEMP\nova-g11` | Released（`#627`/`#650` `verify-g11-wp09` `VERIFIED PASS`，B-1217-R2 停写释锁：`tests/ui` 18/18、`harden_ui_layout` 6/6 3360 检查、`data03_ui_autobind` Chrome RTX 3060 Ti WebGL2 PASS、`#641` 减重增量复核 PASS、Shipping 7 TU 0 禁用符号/0 >4KiB 栈帧；待 G16 归档后在 §2 标 Done） |
| `R-20261217-09` | WP-09 | `wp09-windowstack` | `verify-g11-wp09` | `engine/ui/window_stack/`, `engine/ui/internal/`, `tests/ui_window_stack/` | `$env:TEMP\nova-wp09` | Released（`#627` `verify-g11-wp09` `VERIFIED PASS`，B-1217-R2 停写释锁：`ui_window_stack` 三档 Release/ASan/UBSan 17/17 3293 检查 0 泄漏、`#453` 全部 5 项与 `#468`/`#497` 闭环；待 G16 归档后在 §2 标 Done） |
| `R-20261217-G12` | WP-10 / G12 | `g12-builder` | `verify-g11-wp09` | `tools/project_builder/`, `engine/packaging/`, `tests/export/`, `tests/harden_export/`, `scripts/test_publish_recovery.py` | `$env:TEMP\nova-g12` | Released（`#702` `verify-g11-wp09` `VERIFIED PASS`，B-1217-R2 停写释锁：去伪造 ELF/WASM、`project_builder` 50/50、`test_delivery_modes` 5/5、`test_publish_recovery` 8/8、`tests/export` 与 `harden_export` 三档 999/999、`packaging` Shipping 5 TU 0 禁用符号/0 >4KiB 栈帧；待 G16 归档后在 §2 标 Done） |
| `R-20261217-10b` | WP-10（余项） | `wp10-diag-probe` / `r2-mod-6` | `verify-g11-wp09` | `engine/diagnostics/`, `engine/ai_probe/`, `tests/diagnostics/`, `tests/harden_diag/`, `tests/harden_ai_probe/` | `$env:TEMP\nova-r2-r2-mod-6-*` | Released（`#648` `verify-g11-wp09` `VERIFIED PASS`，B-1217-R2 停写释锁：`diagnostics` 三档、`harden_diag` 四档、`harden_ai_probe` 三档与 Shipping 全 3 TU 零符号、0 STL/0 >4KiB 栈帧；待 G16 归档后在 §2 标 Done） |
| `R-20261217-G13` | WP-11 / G13 | `g13-runtime2d` | `verify-runtime` | `engine/runtime_2d/runtime_app.hpp`, `engine/runtime_2d/runtime_app.cpp`, `engine/runtime_2d/runtime2d_types.hpp`, `engine/runtime_2d/renderer_2d.hpp`, `engine/runtime_2d/renderer_2d.cpp`, `engine/runtime_2d/input_system_2d.hpp`, `engine/runtime_2d/input_system_2d.cpp`, `engine/runtime_2d/vfx_canvas_output.hpp`, `engine/runtime_2d/vfx_canvas_output.cpp`, `engine/runtime_2d/CMakeLists.txt`, `engine/runtime_2d/verify.py`, `engine/runtime_2d/script_world_api.hpp`, `engine/runtime_2d/ui/`, `engine/runtime_2d/tests/`, `engine/runtime_2d/shaders/`, `engine/camera/`, `tests/harden_camera2d/`, `tests/check04_job_gameplay/`（及 `engine/runtime_2d/` 新增拆分 TU，不含 `script_bridge_das.cpp` 与 `script_host_2d.hpp`） | `$env:TEMP\nova-g13` | Released（`#681`/`#693` `verify-runtime` `VERIFIED PASS`，B-1217-R2 停写释锁：5-TU 拆分、`engine/runtime_2d/verify.py` 6/6 含 UI+Probe+daScript 28/28 与 Chrome WebGL2 GPU PASS、Shipping 0 禁用符号、`harden_camera2d` 三档 31295、`check04` PASS、0 STL/0 >4KiB 栈帧；待 G16 归档后在 §2 标 Done） |
| `R-20261217-G14` | WP-12 / G14 | `g14-scripting` | `verify-runtime` | `engine/runtime_2d/script_bridge_das.cpp`, `engine/runtime_2d/script_host_2d.hpp`, `tests/fixtures/p0_hud/`, `engine/modules/dascript/`, `engine/scripting/`, `templates/web/runtime2d_nano_aot_host.cpp.tmpl`, `templates/web/runtime2d_nano_aot_host.hpp.tmpl`, `templates/web/runtime2d_nano_aot_module.das`, `tests/dascript_aot/`, `tests/reload_dascript/`, `tests/e2e_script_ui/` | `$env:TEMP\nova-g14` | Released（`#622`/`#692` `verify-runtime` 全项 `VERIFIED PASS`，B-1217-R2 停写释锁：113/16 双档契约、`verify_world_bridge`、`reload_dascript`、`e2e_script_ui` 486/486、`dascript_aot` Chrome RTX 3060 Ti 双档 5 帧 0 像素差、0 STL；待 G16 归档后在 §2 标 Done） |
| `R-20261217-G15` | WP-13 / G15 | `g15-web-host` | `verify-runtime` | `templates/web/runtime2d_host.js.tmpl`, `templates/web/runtime2d_main.cpp.tmpl`, `templates/web/runtime2d_index.html.tmpl`, `templates/web/runtime2d_CMakeLists.txt.tmpl`, `templates/web/headers.json.tmpl`, `templates/web/template.json`, `engine/platform/core/`, `tests/harden_pal/`, `tests/web_host/` | `$env:TEMP\nova-g15` | Released（`#721` `verify-runtime` `VERIFIED PASS`，B-1217-R2 停写释锁：12M 洁净、直出 WebGL2 FBO 0、去 JS FBO 补丁、`harden_pal` 三档 8010、`web_host --package --chrome` 全绿含 `WEBGL_lose_context` 恢复与无泄漏关停；待 G16 双档验收后在 §2 标 Done） |
| `R-20261217-E01` | 配套 / C19 | `c19-reflection` / `r2-mod-1` | `verify-wp01` | `engine/reflection/`, `engine/bridges/`, `tools/binding_generator/`, `tests/wire07_generated_bindings/` | `$env:TEMP\nova-r2-mod-1-*` | Done（`#619`/`#673` `verify-wp01` `VERIFIED PASS`：`binding_generator` 10/10、`wire07_generated_bindings` Release/ASan/UBSan 全过 `uiRmlUiProbeStatus=PASS`、`nova_reflection_tests` 15/672、0 STL/0 >4KiB 栈帧） |
| `R-20261217-E02` | 配套 / C21 | `c21-extension` / `r2-mod-2` | `verify-wp01` | `engine/extension/`, `tests/abi_compat/`, `tests/sust03_compat_migration/` | `$env:TEMP\nova-r2-mod-2-*` | Done（`#635`/`#675` `verify-wp01` `VERIFIED PASS`：`nova_extension_tests` 9/635、`abi_compat` 三档 C99 冻结布局逐位一致、`sust03_compat_migration` 三档 54/54、0 STL/0 >4KiB 栈帧） |
| `R-20261217-E03` | 配套 / 壳 | `shell-headless` / `r2-mod-3` | `verify-wp01` | `shells/headless/`, `tests/runtime/` | `$env:TEMP\nova-r2-mod-3-*` | Done（`#569`/`#584`/`#634` `verify-wp01` `VERIFIED PASS`：`shells/headless` 16/16 + `tests/runtime` FUZZ-01..03 三档 + FUZZ-04 24-tick 逐位一致、0 STL/0 >4KiB 栈帧、`evidence.md` 未改） |
| `R-20261217-E04` | 配套 / 壳 | `shell-web` / `r2-mod-4` | `verify-runtime` | `shells/web/` | `$env:TEMP\nova-r2-mod4-*` | Done（`#494`/`#500`/`#504` `verify-runtime` `VERIFIED PASS`：独立/根构建 43/43、Shipping `-Wframe-larger-than=4096` 0 告警、0 STL/禁用符号、`WEB01..03` + `WEB_HARDEN` Chrome WebGL2 PASS；`evidence.md` 未改） |
| `R-20261217-E05` | 配套 / QA | `tool-qa-cli` / `r2-mod-5` | `verify-runtime` | `tools/qa_cli/`, `tests/blind/`, `tests/probe08_gpu/` | `$env:TEMP\nova-r2-mod-5-*` | Done（`#592`/`#594`/`#615` `verify-runtime` `VERIFIED PASS`：`qa_cli` 18/18、`blind` 含实跑 daScript VM 与 BLIND-01..03 逐位一致、`probe08_gpu` Chrome RTX 3060 Ti WebGL2 + 6 负例 PASS、`evidence.md` 未改） |
| `R-20261217-E06` | 配套 / CI | `ci-perf-infra` | `verify-ext-infra` / `env-gate` | `ci/`（严禁改动 `ci/perf_baseline.json` 阈值）, `tests/wasm_budget_2d/` | `$env:TEMP\nova-ci-perf` | Done（`#393`/`#697`/`#698` + Gate A `#712` 通过：`perf_baseline.json` 零改动、`ci` 34/34、单快照 `wasm_budget_2d` Tier A `357,284 B <= 357,852 B` / 首包 `372,710 B`、Tier B `874,322 B`、`perf-gate 14/14 PASS`） |
| `R-20261217-E07` | 配套 / 终审 | `final-review-infra` | `verify-runtime` | `tests/final-review/`, `tests/soak_2d_lifecycle/` | `$env:TEMP\nova-final-review-infra` | Done（`#578`/`#622` `verify-runtime` `VERIFIED PASS`：P1-02 归档完整回读、`final-review` 55/55 `uncategorized=0`、`soak_2d_lifecycle` 三档 434,349 检查 S2 100 轮零增 + S4 70,000 帧代次 65,535 零泄漏，守 `product_release_gate=BLOCKED`） |
| `R-20261217-E08` | 配套 / 专项 | `tests-extra-hardening` / `r2-mod-7` | `verify-wp01` | `tests/bundle/`, `tests/check03_bundle_peak/`, `tests/sust04_crash_diag/`, `tests/reload/` | `$env:TEMP\nova-r2-mod-7-*` | Done（`#663`/`#665`/`#686` `verify-wp01` `VERIFIED PASS`：`bundle` Chrome RTX 3060 Ti 49/49、`check03_bundle_peak` 三档 1096、`sust04_crash_diag` 四档全过、`reload` 39/39、0 STL） |

**合入与门禁次序**：各写者在共享工作树独占路径实施 → 对应只读复核员（`verify-wp01`/`verify-wp02-04`/`verify-wp05-06`/`verify-g02-g03`/`verify-g04-webgl2`/`verify-g06-g07`/`verify-g08-g10`/`verify-g11-wp09`/`verify-g12-wp10`/`verify-ext-infra` 及总复核 `verify-core`/`verify-rhi`/`verify-render`/`verify-ui-tools`/`verify-runtime`）在仓外独立重跑并回传 `VERIFIED PASS` → `integrator` 按波次核对路径边界、清洁度（零 `__pycache__` 与临时文件）与依赖序，推进状态至 `Review` / `Done` 并按波次提交/触发门禁：**Wave 1（WP-01..WP-06）→ `@env-gate` Gate A → Wave 2（WP-07..WP-10）→ Wave 3（WP-11 → WP-12）→ Wave 4（WP-13 → WP-14 / G16）**。

### B-1217-R 接力登记

用户要求“你接力 使用多agent继续开发”。2026-12-17 15:44 +08 由 integrator 接管中断的 B-20261217-P0，沿用 RFC-0012 和上述 ADR 与依赖顺序。基线 18da8cf + 468 项工作区差异，仓外 F:\NovaChecks\relay1217 下 before.csv、before.patch、new.txt、new.tar 保存输入。以当前工作区为准，旧结果只供定位。每行继承上表 R-20261217- 同尾号的全部路径和消费者，其他路径只读。各自使用同一仓外根下的同名目录，禁用共享设备和端口。由 integrator 独占共享文档、本地整合构建、浏览器及实测，复核各路提交物。E06 保持 Review。G16 与 N 系列未放行。

| 写者 | 继承登记尾号 | 状态 |
|---|---|---|
| foundation | 01a/01b/01c | Review |
| kernel | 02a/02b | Review |
| scene | 04 | Review |
| input | 05 | Review |
| resources | G02 | Review |
| commands | G03 | Review |
| webgl | G04 | Review |
| asset | G05 | Review |
| baker | 06b | Review |
| shader_tool | G06 | Review |
| shader_rt | G07 | Review |
| graph | G08 | Review |
| batch | G09 | Review |
| vfx | G10 | Review |
| ui | G11/09 | Review |
| builder | G12 | Review |
| runtime | G13 | Review |
| script | G14 | Review |
| host | G15/E04 | Review |
| support | 10b/E01/E02/E03/E05/E07/E08 | Review |

15:46 +08 交接补充：G13 将 engine/runtime_2d/runtime_app_input.cpp 移交 input，将 engine/runtime_2d/runtime_app_ui_assets.cpp 移交 ui。webgl 独占本地 Chrome 验证至回报时释放。integrator 接管 E06 构建回归，禁改阈值。
15:48 +08 G13 移交新增 engine/runtime_2d/shaders/builtin_shader_passes.json 给 builder，沿用 G06 契约。允许各组在 C 盘临时目录使用带任务名的独占子目录。集成干净构建独占 C:/nr1217。
15:50 +08 G13 将 engine/runtime_2d/input_system_2d.cpp 和 engine/runtime_2d/input_system_2d.hpp 一并移交 input，对齐脚本输入边缘与当前帧。
15:51 +08 G13 测试目录 engine/runtime_2d/tests/ 移交 runtime_tests，独占仓外 C:/nr1217/rt-tests。deps 独占仓外 C:/nr1217/vendor 做锁版脚本依赖构建。
15:52 +08 G13 交出 engine/runtime_2d/vfx_canvas_output.cpp 与 engine/runtime_2d/vfx_canvas_output.hpp 给 vfx。webgl 续用浏览器至复测回报。
15:57 +08 builder 将 scripts/test_publish_recovery.py 单独移交 integrator，验证 Windows 目录链接别名，保留原符号链接用例。
16:00 +08 commands 接管 Chrome 验证 RHI，batch 接力复核 WP02。
16:04 +08 graph 复核 WP01 后接管 01b 中的 engine/foundation/sequence/optional.hpp 与 engine/foundation/tests/test_sequence.cpp。集成负责人复核。
16:08 +08 integrator 接管已交回的 shells/headless/tests.cpp、tests/harden_kernel/harden_kernel.cpp。batch 独立复核，保留错误类型和容量反例。
16:05 +08 runtime_tests 交出 engine/runtime_2d/tests/legacy_hud_locale.hpp 给 ui。按 RFC-0012 支柱 6，调用方可选传入语言候选准备回调，逐步替代专用 HUD 夹具开关。空回调维持普通项目行为，失败保留当前语言，原测试数据随测试调用方迁移。撤回时成对恢复原配置及测试，重编所有消费者。

#### B-1217-R 退出与复核

2026-12-17 16:31 +08 停止本批源码写入。runtime_tests、deps 及所有上表执行者已交回文件，后续只读回归由集成负责人汇总。仓外目录保留，禁止重用旧输出作为新批正式验收。本次依据用户“额度就没有了，你接力”接续原 Active 行，未逐一取得前序写者退出确认。没有从进程存活或目录时间推定持有人，重新派工需核对原工作与本次摘要。接续前后文件摘要在 F:/NovaChecks/relay1217/relay-changes.csv，接力前补丁、未跟踪文件归档与原始失败仍保留。Review 仅表示本轮写集已交回，未宣布任何整包完成。

| 范围 | 消费端实测与反例 | 未完成项 |
|---|---|---|
| WP-01、WP-02、E03 | 只复制类型的 Optional、Choice 在接手头编译失败，修复后 Foundation 47 案 7015 检查。Job 失败回调期间继续领取的反例已复测。MSVC 与 WASM 三档内核各 11347 检查。清理回调按函数判有效，空上下文的有效回调在满容量时拒绝，释放后可重试 | 不可搬移类型原位替换要求参数在旧对象销毁后有效。完整内存专项另验 |
| WP-04、WP-05、G05、WP-06 | 场景 40 案，多世界三档 43911 检查，输入取消和迟到事件三档一致。资产压力 154812 项、预算与旧租约 679495 项。Baker 26 项，重复依赖和批量登记中断均验失败重试 | 批量发布侧车使用硬链接，输出卷须支持该操作。完整 E2E 烘焙另记 |
| G02–G04 | RHI Null 37 案，Chrome CONF-01..05。旧 C07 期望 WebGL2 上传占用 CPU 环，与 RFC-0012 WP-03 直接上传冲突，保留首次失败，改验实际字节和全程空环。WebGL2 18 案 765 检查，实测恢复、坏尾零提交与执行中失败前缀 | GLES3、Vulkan 设备实测待补。多采样器需要显式程序映射，旧无反射路径的歧义配对需复核 |
| G06–G10 | Slang 实编，33 项工具单测，三档真实包各 9308 检查。RenderCore 14 案，Batcher 27 案，VFX 双跑及加载器、压力通过 | Android 真机、完整 GPU 材质与合批专项另验 |
| G11、WP-09、G12、G13–G15 | UI 18 案、窗口栈 Release 17 案。构建器 50 项。脚本双档重载与脚本 UI 486 项。Runtime2D UI 开启、Probe 开启、daScript 关闭的 Node 28 组及 Chrome WebGL2 在 C:/nr1217/rt-tests/run11.log、gl11.log 复核。原层级像素首差 x=248，显式步进后取当前帧，恢复后像素差 0 | 未将禁 UI 时强跑 UI 用例的失败计入通过，未做正式双档浏览器全流程与 G16。关闭 UI 的编译结果不能替代 UI 行为 |
| E06、E07 | 先后保留 C:/nr1217/a、b、c 的失败，d、e 的隔离构建通过。使用仓外 env3.ps1 后执行 python -B ci/verify_clean_build.py --output C:/nr1217/e --jobs 12。构建后快照无漂移，CTest 30/30，脚本、构建器、终审脚本与 CI 单测分别 63、50、55、34 项 | 使用仓外诊断缓存，阈值未改。隔离源码与后续运行时修复分列，未执行产品放行 |

原始记录按负责人保存在 F:/NovaChecks/relay1217 下。C:/nr1217/verify-wp02 保存独立复核，C:/nr1217/vendor 保存依赖，C:/nr1217/rt-tests 保存 Node 与 Chrome 每轮日志。继续集成时先复核尚未通过项和修复后的当前文件，再按 §3 恢复下游验证。G16 与 N00–N04 未开启。

16:33 +08 G14 的 script 已交回模板。集成负责人核对 templates/web/runtime2d_nano_aot_host.cpp.tmpl 交还摘要与 script/files.json 一致，仅回修可选 on_reset 的模板查找，保留仅有 on_step 的导出反例。原失败与修复编译见仓外 optional-reset，交回后按修复版复核。

16:36 +08 G14 模板回修交回。原生成件 before.cpp 编译失败，after.cpp 编译和链接、Node 真实 ABI 及 5 项 Nano 测试通过，日志在 F:/NovaChecks/relay1217/optional-reset。未重跑签名发布全链。E 的性能验证保留失败，CHECK02 通过，Chrome 双档均可复现三槽在途错误，详见[当前交接](../docs/HANDOFF.md)。

### 批次 `B-1217-R2` 接力继续登记

- **授权与接续基线**：2026-12-17 17:17 +08 承接已停写交回的 `B-1217-R`（`#430`–`#435`、`#457` `r2-gate-3` 基线实核），继续按 [RFC-0012](../docs/rfc/0012-p0-lean-playable-web-core.md)、[RFC-0013](../docs/rfc/0013-rendering-architecture.md) 与 [ADR-0024/0025/0026](../docs/adr/README.md) 推进 Gate A 除障、全模块/E2E 补齐与 G16 仓外双档验收。Git 基线 `main` `18da8cf027449632dfdb67817c1264ccb433111c` + 544 项工作树差异（`457 M`、`87 ??`），`F:/NovaChecks/relay1217/post-e.csv` 5/5 摘要全匹配，`C:/nr1217/e` 干净构建与 `CTest 30/30` 完整保留，`ci/perf_baseline.json` 零改动，全仓 `0 __pycache__`。**严禁覆写或回退 `B-1217-R` 与外部协作者已有差异。**
- **外部预约隔离（`.git/nova-claims.sqlite3`，`#457` 实核）**：外部 `codex/lead`（`Review`：`specs/009-industrial/work.md`、`tests/industrial_budget`、`tests/integration/`、`AGENTS.md`、`GEMINI.md`、`docs/engineering/COLLABORATION.md`、`scripts/{agent_claims,test_agent_claims}.py`）及外部 `n32-*`（`Active`：`tests/{shader_stress,stress_wasm_oom,stress_hot_reload,harden_reflection,stress_unicode_i18n,authoring}/`）与本批 `B-1217-R2` 写集 **0 路径重叠**，本批严禁触碰上述路径。外部 `nova-01a28344-5c1b` 当前独占 `device:gpu-01`（`TASK-009-04-n32-chrome`），本批全部 Chrome WebGL2 GPU 套件均经 `e2e-chrome-runner` 串行排队，先核 `python -B scripts/agent_claims.py check --resource device:gpu-01` 后再执行。
- **工具链与仓外隔离输出**：统一先执行 `. F:/NovaChecks/relay1217/env3.ps1`（Shader 套件另设 `VULKAN_SDK=F:/NovaChecks/relay1217/shader_tool/vulkan-sdk-1.4.363.1`、`NOVA_SLANGC=F:/NovaChecks/relay1217/shader_tool/slang-2026.24/bin/slangc.exe`），所有新运行输出写入全新 `$env:TEMP\nova-r2-<worker>-<guid>`（禁止复用 `C:/nr1217/*` 或 `F:/NovaChecks/relay1217/*` 作为新输出目录）。
- **本批写者承接（64 路并发，零路径冲突）**：
  - 原写者延续各自上表 `R-20261217-*` 互斥写集：`wp01-seq`（`01b`）、`wp02-kernel`（`02a`）、`wp04-scene`（`04`，`#439` 已交待复核）、`wp05-input`（`05`）、`wp06-baker-loc`（`06b`）、`g02-rhi-res`（`G02`）、`g03-rhi-cmd`（`G03`）、`g04-webgl2`（`G04`）、`g05-asset`（`G05`）、`g06-shader-tool`（`G06`，`#426` 已交待复核）、`g07-shader-rt`（`G07`）、`g08-render-core`（`G08`）、`g09-batcher2d`（`G09`）、`g10-vfx`（`G10`）、`g11-ui-core`（`G11`）、`wp09-windowstack`（`09`）、`g12-builder`（`G12`）、`g13-runtime2d`（`G13`）、`g14-scripting`（`G14`）、`g15-web-host`（`G15`）、`ci-perf-infra`（`E06`，`#393` 复核后同步 `#423` 修复，维持 `Review`）、`final-review-infra`（`E07`）。
  - 补位互斥写者（`r2-mod-1..8`，接替原已结束写者的精确写集，0 冲突）：

| 补位写者 | 继承尾号 | 独立复核人 | 独占写入范围（与上表精确对应） | 状态 |
|---|---|---|---|---|
| `r2-mod-1` | `E01` | `verify-wp01` | `engine/reflection/`, `engine/bridges/`, `tools/binding_generator/`, `tests/wire07_generated_bindings/` | Done（`#673` `VERIFIED PASS`） |
| `r2-mod-2` | `E02` | `verify-wp01` | `engine/extension/`, `tests/abi_compat/`, `tests/sust03_compat_migration/` | Done（`#675` `VERIFIED PASS`） |
| `r2-mod-3` | `E03` | `verify-wp01` | `shells/headless/`, `tests/runtime/` | Done（`#634` `VERIFIED PASS`） |
| `r2-mod-4` | `E04` | `verify-runtime` | `shells/web/`（不碰 `templates/web/`） | Done（`#504` `VERIFIED PASS`） |
| `r2-mod-5` | `E05` | `verify-runtime` | `tools/qa_cli/`, `tests/blind/`, `tests/probe08_gpu/` | Done（`#615` `VERIFIED PASS`） |
| `r2-mod-6` | `10b` | `verify-g11-wp09` | `engine/diagnostics/`, `engine/ai_probe/`, `tests/diagnostics/`, `tests/harden_diag/`, `tests/harden_ai_probe/` | Released（`#648` `VERIFIED PASS`，待 G16 归档后标 Done） |
| `r2-mod-7` | `E08` | `verify-wp01` | `tests/bundle/`, `tests/check03_bundle_peak/`, `tests/sust04_crash_diag/`, `tests/reload/` | Done（`#686` `VERIFIED PASS`） |
| `r2-mod-8` | `01a` / `01c` | `verify-wp01` | `engine/foundation/memory/`, `engine/foundation/accounting/`, `engine/foundation/text/`, `engine/foundation/math/`, `engine/foundation/foundation.hpp`, `engine/foundation/tests/{test_memory,test_accounting,test_text,test_math}.cpp`, `tests/memory_domains/`, `tests/harden_math/`, `tests/harden_strings/`, `tests/harden_handles/`（不碰 `sequence/`/`hash/`） | Done（`#606` + Gate A `#712`） |

- **本批只读诊断、验证与合规池（零仓内源码写权）**：`r2-gate-1..8`（Gate A 根因、链接图归因、基线审计与专项实测）、`r2-suite-1..8`（全仓分片回归）、`r2-ops-1..4/7/8`（ADR-0012/Shipping 符号、依赖图/头闭合、安全与 64 KiB 栈、验收矩阵跟踪、文档/卫生守护、N00/N02 只读预备）、`r2-ops-5/6`（仅写仓外 `$env:TEMP\nova-g16-acceptance-game`）、`verify-wp01`/`verify-g02-g03`/`verify-g08-g10`/`verify-g11-wp09`/`verify-runtime`/`env-gate`/`e2e-chrome-runner`/`wave-merge-helper`。
- **P0 Gate A 清障与停写交接（2026-12-17 19:50 +08，`#732` Option A）**：原 3 项 Gate A 阻断项（Chrome 连续第 4 帧 3-slot 阻塞、关停 `1 live resource` 泄漏、Tier A Brotli 超 `+10%` 相对基线）已全部根因修复，**0 改动 `ci/perf_baseline.json`**。**官方单快照 Gate A 100% PASS（`#712`）**：根目录 `C:\Users\admin\AppData\Local\Temp\nova-r2-gate-a-abba6179`，单快照 `0903bd85eb3231d11f1a9f62820b18c7a62e2fe707f8f825e5cc6d256538c65f`（`1,432` 文件，`post_run_clean=True`、`post_run_drift=[]`），`CTest 30/30`、Python 单测 `222/222`（`scripts 83`、`project_builder 50`、`final-review 55` `uncategorized=0`、`ci 34`）、`perf_regression_gate --self-test 14/14`、Chrome RTX 3060 Ti `wasm_budget_2d` Tier A `wasm_br=357,284 B <= 357,852 B` / `first_br=372,710 B <= 385,869 B`、Tier B `874,322 B` / `934,882 B`（`totalHits=0`、`shutdownAllClean=True`）、`check02_asset_evict` `679,495` 项 0 超调/0 泄漏、**`perf_regression_gate --require-all-suites 14/14 PASS`**。Wave 1–3 + G15（`WP-01..WP-13`、`G02..G15`、`E01..E08`）及全 8/8 套件分片（55 套件）均已 `VERIFIED PASS`；Pass-4 合规全绿（`#724` STL/Shipping `612` 文件 `0` 违规 + Gate A `.map`/24 制品 `0` 泄漏、`#725` 28 模块 `168/168` 公共头 `-Werror`、`#685` `0` 个 `>4,096 B` 栈帧、`#577` MSVC 19.44 `/W4 /WX` `107/107` Dev + `102/102` Ship、`#723`/`#733` `RENDERING_ACCEPTANCE.md` 签收总表）。**全部 `B-1217-R2` 源码写锁已释放（`Done`/`Released`），未触碰外部 `codex/lead` 预约**；**`G16` 按用户 Option A 暂停在 `Ready`**：仓外 `%TEMP%\nova-g16-acceptance-game` 已产出 3/3 签名包（`#726`），实机 Chrome 暴露并已修复点号 `gameId` 为 `nova_g16_starfall_survivor`（`#729`–`#731`），下轮单步续跑重导出 + C01–C11 Chrome E2E + `tests/final-review/verify.py --tier release --gate-mode engineering`（命令见[当前交接](../docs/HANDOFF.md)）。历史 45/461 分母、历史 `evidence.md`、`product_release_gate = BLOCKED` 与 N00–N04 锁保持不变。

### 批次 `H20-1220` · 运行时集成与分端复测

项目负责人于 2026-12-20 明确同意接管本批所需的重叠路径及设备，要求保留原有成果。集成负责人 `high20-lead` 核对基线 `d7763f495ea87434845003927f070480297e0ec8` 及本机登记后，按用户授权接续原 `integrator` 保留的 `specs/rendering-work.md`、`docs/HANDOFF.md`、`CHANGELOG.md`、`docs/engineering/PRODUCTION_READINESS.md`。2026-12-17 的占用行保留作历史查阅，协作脚本仍按原表列出保守锁。新交接以本段与本机 `C22-1220-runtime` 为准，不再平行领取上述四条路径。

[本批矩阵](maturity-work.md)登记 20 位子任务负责人和集成负责人。具体路径以本机任务记录为准，R32 后续重叠区分单转移。GPU-01 由集成组排期，Redmi 调度自 `N04-1220-device` 开始，设备和编译窗口均串行交回。现有 P23、P24 持续验证，P25 受缺少平台及独立产品证据阻塞。G16、N01 至 N04、WP-14 按实测版本、后端和制品分别计入[本批核查](../reports/maturity-audit.md)，既有工程分母和产品结论保持不变。
