# 统一交付任务索引

**当前主线**　按 [SPEC-012 星潮与星港](../specs/012-game/plan.md)执行 `python -B scripts/board.py --phase PLAY`。先看[仓库地图](architecture/repository.md)、[双工程验收](../specs/012-game/contracts/dual-project.md)、[安装首件](../specs/012-game/contracts/first-run.md)和[子项](../specs/012-game/work.md)。[同一 Windows SDK](engineering/PLAY_SDK.md)已完成两作原版与试改开发版和发行版的[本机交互验收](../specs/012-game/evidence/TASK-012-04.md)，04 留待异机。03 [类型](../specs/012-game/evidence/TASK-012-03.md)与 05 [编辑](../specs/012-game/evidence/TASK-012-05.md)已交[同版创作工具与两份源工程](engineering/PLAY_AUTHORING.md)。06 游戏循环与 07 表现已通过 [Windows 独立验收](engineering/PLAY_RUNTIME.md)。09 的[选择、受限修改与撤销](../specs/012-game/evidence/TASK-012-09.md)已验证。[10 本地模拟结算与首降](../specs/012-game/evidence/TASK-012-10.md)已完成独立复核。[08 两款正式工程](../specs/012-game/evidence/TASK-012-08.md)和 [09 同次操作的业务结果](../specs/012-game/evidence/TASK-012-09.md)已通过本机验收。按[应用指南](engineering/PLAY_APPLICATION.md)复核 [12 四档 A、B 和故障恢复](../specs/012-game/evidence/TASK-012-12.md)。PLROUND-02 待确认后的物理断网冷启，PLFIRST-03 待异机复验。[11 更新先验](../specs/012-game/evidence/TASK-012-11.md)已签收 Windows、桌面 Web 和 Android 三项，iOS 与渠道待补。PLAY 阶段的子项用 PL 前缀。历史 M3 的 PLAY 功能组和 GAME-01、GAME-02 保持原义。

**重构实施**　按 [SPEC-011 重构计划](../specs/011-refactor/plan.md) 执行 `python -B scripts/board.py --phase REF`，从[任务表](../specs/011-refactor/tasks.md)和[子项](../specs/011-refactor/work.md)确认前置。既有 [LIB 交接](../specs/010-library/plan.md) 继续使用 `--phase LIB`，原平台与发行验收分别交证。两阶段共用[写入登记](engineering/COLLABORATION.md)。

## 既有任务和证据

原 45 包与 CORE 记录供追溯，不能据此推断 LIB 已开发。以下顺序只适用于复查原工作，既有 Active、Blocked、Review 行仍有占用。

**历史派工记录 · 2026-12-25（Rounds 1–21 终盘基线 `d7eb419`）**　[核心研发派工台账](../specs/core-work.md) · [逐项验收](engineering/CORE_ACCEPTANCE.md) · [同版工程复核汇总](../reports/core/CORE-FINAL-AUDIT.md)。历史 225 条遗留锁已释放完成，全部 7/7 Wave 13 代码分支已合入主线；**`CORE-01`–`CORE-50` 全部 50/50 已独立复核正式闭环（50 Done / 0 Blocked / 0 Planned）**，全部 9/9 P0 闭环、脚本绑定动态审计 `P0=0 / P1=0 / MISSING_API=0`。接手后续独立游戏生产验证、外部硬件平台实测或发布准备前，仍请先运行 `python -B scripts/agent_claims.py list --legacy` 并按[角色与登记](engineering/COLLABORATION.md)逐路径登记。

**Rounds 1–13 加固与联验摘要（`33aaac9`）**　Rounds 1–5 完成 50/50 独立复核与未占用缺陷修复（Round 5 将 `CORE-13` 转 Done）；Rounds 6–13 在严格遵守 [ADR-0012](adr/0012-stl-boundary.md) 零 STL 约束与零 ABI 破坏前提下，持续完成全部未占用核心源码、公共头、构建工具链、CI 门禁与核心验证器深度修复/加固（均经独立复核合入主线）。Post-R12 主线联合验证（`f07d8d2`，32/32 项全过、0 失败 0 泄漏）覆盖 MSVC x64 Release 11/11（0 `LNK4044`、`nova_wave_integration_tests` 12,940 项、`nova_foundation_tests` 68/9,136、`nova_verify_foundation_links` 36/36）、双真机 GPU（RTX 3060 Ti D3D12 `passed_hardware_d3d12` 与 Chrome ANGLE WebGL 2.0 22/22 982 项）及跨后端 `gpu_pixel_parity` 12/12 场景全过，并复核 `scripts/test_*.py` 176/176 与 `check_docs.py` 211 文档 0 错；Round 13（`f07d8d2..a75e753`，15/15 复核通过、66 文件，汇总于 `33aaac9`）修复 `NovaViewElement` 重入与 `DebugDraw2D` 溢出/枚举缺陷，完成剩余未占用引擎头、CI 门禁（`45 -> 60`）与核心验证器闭环。**诚实成熟度与发布门禁（严禁外推）**：25 个核心领域正式评级保持 **25/25 L3（0 L4 / 0 L5）**（见[25 领域交付总表](engineering/PRODUCTION_READINESS.md)），**`product_release_gate = BLOCKED`**，复杂文本与 RTL 保持 **`certified = false` / `certifiedShaping = false`**；macOS / Xcode 27 / iOS Metal & Safari、Android NDK 实编与物理非 Adreno 多 GPU、移动端浏览器实测、第 2 款外部独立游戏、人工盲测（`BLIND-03` / `PILOT-01..04`）及商业签名发布均维持未测/阻塞。

**未发布期**　按 [ADR-0030](adr/0030-pre-release-iteration.md) 直接修改契约并整套重建，取消前版兼容要求。[特效主规格](vfx.md) · [粒子实施拆解](../specs/vfx-plan.md) · [专项验收](engineering/VFX_ACCEPTANCE.md)。

**2026-12-20 运行链整改**　[实施与交接](../specs/maturity-work.md) · [提交与恢复](rfc/0019-runtime-transactions.md) · [设备缓存身份](../specs/c08-cache-identity.md) · [25 个领域复核](../reports/maturity-audit.md)。本批基于 `d7763f4`。RHI、脚本桥与运行时结构已变更，宿主、工具、脚本制品与测试需同版重建。

**R32 · 2026-12-18**　[历史交接](../reports/r32-status.md) · [任务台账](../specs/r32-work.md) · [25 领域 L4 复核](../reports/r32-domains.md)。基线 `7a737b2` 加 R32 改动。工程回归 46/46，性能 14/14，G16 桌面双档各 11 项通过。N04 已核四份同源包输入，待 Mac 同版验收及独立复核。25 个领域保持 L3，发布仍为 BLOCKED。

**P00–P25 二维表现**　先看[阶段与共享写者](../specs/presentation-plan.md)，再查[工作包台账](../specs/presentation-work.md)和[验收行 V00–V17](engineering/PRESENTATION_ACCEPTANCE.md)。首包 P00 冻结输入。领写前同时核对渲染台账和实际登记。

[历史交接](HANDOFF.md) · [研发路线图](../specs/implementation.md) · [规格目录](../specs/README.md) · [角色与登记](engineering/COLLABORATION.md)

**领到 WP、G、N 编号时从[R32 台账](../specs/r32-work.md)开始，并核对[原派工保留范围](../specs/rendering-work.md)。** 先定位唯一写者、交接版本和依赖，再按下方分包与验收表执行。旧 C 组、历史任务表和看板不能用来认领这些新行。

**二维渲染整改**　[分包与交接](../specs/rendering-plan.md)中的 G00 文档、G01 六项契约已一次交付。[渲染规格](rfc/0013-rendering-architecture.md)、[原生规格](rfc/0014-native-graphics.md)（含 [ADR-0026](adr/0026-native-graphics.md) Windows DX12 / Android GLES3+Vulkan / iOS Metal 正式定案）和[验收矩阵](engineering/RENDERING_ACCEPTANCE.md)为同一版。G16 和 WP-14 已有 R32 工程验收，N00–N03 已有各平台开发证据。按 [R32 台账](../specs/r32-work.md)复核 N04，不增加历史任务分母。

**N01 Android Vulkan**　按 [RHI §7.2.1](rhi.md#721-android-vulkan-设备选择与回收)和[版本覆盖矩阵](engineering/RENDERING_ACCEPTANCE.md#android-vulkan-版本覆盖)复核同一 Vulkan 包的两条路径，结果交 [N04](../specs/r32-work.md)。[RFC-0017](rfc/0017-android-vulkan-capabilities.md) 的候选组合另行评审。

**N03 iOS Metal**　从 [M00–M10 开发任务表](../specs/metal-plan.md)接手。先按 [ADR-0031](adr/0031-ios-metal-baseline.md) 对齐 Xcode 27、iOS / iPadOS 15.0 和设备报告，再按 [RFC-0018](rfc/0018-metal-capabilities.md) 逐项验证增强功能，交 [A0–A8](engineering/RENDERING_ACCEPTANCE.md#ios-metal-兼容性) 与 N04 复核。

**P0 精简加固与并行分包 [RFC-0012](rfc/0012-p0-lean-playable-web-core.md)**　Wave 0（`WP-00`）已落地契约冻结与文档对齐；Phase A（`WP-01` 至 `WP-06` 六路并行止血瘦身）→ Gate A → Phase B（`WP-07` 至 `WP-14` 端到端闭环）为原计划顺序。WP-14 已完成 R31、R32 工程回归，产品放行仍被阻塞。性能超红线在实现阶段仅实测留档、不改基线阈值。

**原核心实施包 [TASK-009-08 至 11](../specs/009-industrial/tasks.md)**　按[实施顺序](../specs/implementation.md)派发 25 个领域、30 个子项。先对照[写入范围](../specs/coverage.md)及[原表末尾 C 组](../specs/009-industrial/work.md)认领。技术方案见交付列链接，命令和交接规则见[执行说明](../specs/009-industrial/plan.md)。历史任务不重开。

**先查[25 领域交付总表](engineering/PRODUCTION_READINESS.md)，再从该行定位已有任务。** 按功能组查[归属与写入范围](../specs/coverage.md)，在对应 `tasks.md` 查询工作包负责人，在 `work.md` 查询子项负责人、前置和证据。已有子项覆盖本次需求时沿用原编号。共同使用的测试或工具由一个任务维护，其他领域引用它的结果。

| 需要做的工作 | 从哪里进入 | 交付时一并核对 |
| --- | --- | --- |
| 01–06 基础、内存、调度、平台、世界 | [M1](../specs/002-m1/work.md) · [M3](../specs/004-m3/work.md) | FIX、WIRE、BUD、SUST 对应的恢复、实际消费、峰值和长稳 |
| 07–11 图形与相机 | [M2](../specs/003-m2/work.md) · [M5](../specs/006-m5/work.md) | 按[渲染矩阵](engineering/RENDERING_ACCEPTANCE.md)复核 WIRE、BUD、正式帧、恢复和实际呈现，四平台分开留证 |
| 12–16、18 资产、界面、输入与特效 | [M3](../specs/004-m3/work.md) · [M4](../specs/005-m4/work.md) | DATA、FIX 对应的项目驱动、失败回滚和下一次输入 |
| 19–22 反射、脚本、插件与 Runtime2D | [M0](../specs/001-m0/work.md) · [M1](../specs/002-m1/work.md) · [M4](../specs/005-m4/work.md) · [M5](../specs/006-m5/work.md) | WIRE、FIX、SUST、PILOT 对应的正式调用、兼容与独立项目 |
| 23–26 诊断、Probe、构建与 CI | [M4](../specs/005-m4/work.md) · [M5](../specs/006-m5/work.md) | SUST、PILOT 对应的问题归因与盲测，C25 本地导出恢复、C26 同版工程门禁 |

## 按原编号定位工作包

下表保留 M0–M5 的 35 个工作包和 IA–IE、IG 的 10 个工作包供工具读取，范围见 [ADR-0023](adr/0023-drop-remote-ci-repro.md)。两组编号在同一交付过程中使用。表内旧平台与自研动画任务按[范围迁移规划](../specs/retired-0020.md)归档，不进入现行交付要求。

| 阶段 | 项数 | 工作包与状态来源 | 执行顺序 |
| --- | --- | --- | --- |
| [LIB 库式引擎](../specs/010-library/plan.md) | 14 | [TASK-010-01 至 14](../specs/010-library/tasks.md) | 先做 LBBASE-01，按[执行子项](../specs/010-library/work.md)分别验证原生、托管、内容、开发会话和实机 |
| [REF 研发体验与引擎重构](../specs/011-refactor/plan.md) | 15 | [TASK-011-01 至 15](../specs/011-refactor/tasks.md) | 先准备普通工程、声明、直接绘制和业务启动验证，再按[附加前置](../specs/011-refactor/work.md)汇合 |
| [PLAY 星潮与星港双游戏重构](../specs/012-game/plan.md) | 19 | [TASK-012-01 至 19](../specs/012-game/tasks.md) | 先验目录和双工程，干净安装与各端排险并行，随后交付编辑、运行、更新和[同版复验](../specs/012-game/work.md) |
| [M0 选型验证](../specs/001-m0/plan.md) | 10 | [TASK-001-00 至 09](../specs/001-m0/tasks.md) | 复核空壳和基础库，核对现行 Web 目标与 Shader，合并脚本与 UI 后同壳复测 |
| [M1 无头核心](../specs/002-m1/plan.md) | 4 | [TASK-002-01 至 03、05](../specs/002-m1/tasks.md) | 装配 → 世界与本地回放 → 脚本 → 故障回归 |
| [M2 二维渲染](../specs/003-m2/plan.md) | 3 | [TASK-003-01 至 03](../specs/003-m2/tasks.md) | 命令状态 → 两个真实后端与二维画序 |
| [M3 完整二维玩法](../specs/004-m3/plan.md) | 5 | [TASK-004-01 至 05](../specs/004-m3/tasks.md) | 调用方输入 → UI 与资产 → 换包、真机和恢复 |
| [M4 二维开发与性能](../specs/005-m4/plan.md) | 11 | [TASK-005-02 至 05](../specs/005-m4/tasks.md) · [TASK-005-07 至 11](../specs/005-m4/tasks.md) · [TASK-006-01、02](../specs/006-m5/tasks.md) | AI、热更与本地化并行，补资产、特效和诊断，命令行导出后做性能对照 |
| [M5 二维交付终审](../specs/006-m5/plan.md) | 2 | [TASK-006-03、04](../specs/006-m5/tasks.md) | 独立运行、故障恢复与同制品预算复核，通过后再评估交付 |
| [IA 正确性与故障恢复](../specs/009-industrial/plan.md) | 1 | [TASK-009-01](../specs/009-industrial/tasks.md) | 逐一触发 REC-01 至 05，覆盖启动和退出期间的迟到回调 |
| [IB 正式运行时集成](../specs/009-industrial/plan.md) | 5 | [TASK-009-02、TASK-009-08 至 11](../specs/009-industrial/tasks.md) | 08 核心实现，09 开发观察，10 导出与宿主模板，11 工程复核，02 保留正式消费者验证。分批占用重叠范围 |
| [IC 项目内容生产](../specs/009-industrial/plan.md) | 1 | [TASK-009-03](../specs/009-industrial/tasks.md) | 增量构建后在同一局热替换并注入末项错误 |
| [ID 性能与资源预算](../specs/009-industrial/plan.md) | 1 | [TASK-009-04](../specs/009-industrial/tasks.md) | 记录体积、逐次启动、峰值、尾帧与专项相对回归 |
| [IE 长稳与同代契约](../specs/009-industrial/plan.md) | 1 | [TASK-009-05](../specs/009-industrial/tasks.md) | 执行失败迁移、插件重载、运行时检测与长稳压力 |
| [IG 独立项目与发布验证](../specs/009-industrial/plan.md) | 1 | [TASK-009-07](../specs/009-industrial/tasks.md) | 外部作者提供独立工程后复核，交付同局画面与盲测及逐目标证据 |

## 原任务执行入口

[各领域共用的验收项](../specs/009-industrial/work.md) · [25 领域交付总表](engineering/PRODUCTION_READINESS.md)

[工作规则](engineering/WORK.md) · [功能覆盖](../specs/coverage.md) · [M0](../specs/001-m0/work.md) · [M1](../specs/002-m1/work.md) · [M2](../specs/003-m2/work.md) · [M3](../specs/004-m3/work.md) · [M4](../specs/005-m4/work.md) · [M5](../specs/006-m5/work.md)

[验收记录](../reports/m5/audit.md)区分模块交付和产品可用。受理真实反例时先修复能复现的问题，随后用同一输入验证修复及恢复。
