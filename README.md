# NovaEngine

NovaEngine 面向可长期维护、跨平台交付的商业二维游戏。目标是可嵌入的 C++ 引擎库，C# 首接 CoreCLR，Native 与 Web 同级。游戏控制业务和推进策略，开发者与外部 Agent 共用 SDK、开放工程与本地开发工具。

**从两款游戏进入工程。** [《星潮》](games/Starfall/README.md)是横屏飞行射击，[《星港》](games/Starport/README.md)是竖屏火箭和双语交互。两款游戏各带自己的工程、C# 脚本和 PNG，随 Git 维护。从[正式工程与随包 A](docs/engineering/PLAY_APPLICATION.md)进入完整玩法，复核星潮领取和星港落稳。原作首件按[随包手册](sdk/packaging/GUIDE.md)仅解压自己的一款，创建工作区、命中断点并导出 Windows 玩家包。引擎维护者见[制作同版 SDK 与复验](docs/engineering/PLAY_SDK.md)和[游戏目录](games/README.md)。在仓库根执行以下命令可以只读查看工程和重构进度。

~~~powershell
python -B tools/project_builder/nova_game.py inspect --project games/Starfall
python -B tools/project_builder/nova_game.py inspect --project games/Starport
python -B scripts/board.py --phase PLAY
~~~

**按任务找代码。** [仓库地图](docs/architecture/repository.md) · [原生引擎](engine/README.md) · [C# 与 SDK](sdk/README.md) · [宿主](docs/architecture/host-layout.md) · [开发工具](tools/README.md) · [测试](tests/README.md) · [专项样例](samples/README.md)。

**给场景挂组件和改值。** 从[星潮机库](games/authoring/Starfall/nova.project.json)和[星港按钮](games/authoring/Starport/nova.project.json)各取一份创作工程，按[创作手册](sdk/packaging/authoring/GUIDE.md)打开。C# 类型和工厂随代码构建，已有 JSON 字段直接读取。可验证调速、状态拆分、撤销与发行读包。复建工具或查本机实测见[交付指南](docs/engineering/PLAY_AUTHORING.md)。

**试玩场景循环、UI 和特效。** [运行指南](docs/engineering/PLAY_RUNTIME.md)从星潮出发和返回机库、星港换语和升降开始。通过[开发会话](tests/play/session/cli/README.md)从已显示的画面找到放置和字段，预演一次修改，批准后重读并撤销。两作的独立验收程序与原工程分开。

**重构主线。** [双游戏架构](docs/architecture/second-game.md)和 [SPEC-012 实施计划](specs/012-game/plan.md)从[现有工程复建](specs/012-game/contracts/dual-project.md)推进到干净安装、编辑、游戏运行、业务更新和四端交付。[目录迁移](specs/012-game/contracts/layout.md)随实际消费者推进。各项实测与待办见[看板源表](specs/012-game/work.md)。

## 星辉商店专项练习

**先玩一次。** [星辉商店体验包](tests/refactor/consumer/lab/README.md)把离线试玩、可改的 C# 工程、七组 JSON 和画面检查器放在一起。将 ZIP 解压到新目录，打开 `StarlightLab`，双击 `StarlightShop/Play.cmd`。试玩无需安装 SDK。完整步骤见[随包说明](tests/refactor/consumer/lab/Start.txt)。

**只改右卡。** 在[试玩副本](tests/refactor/consumer/portable/README.md)里，给右侧卡片加一条 [JSON 覆盖](specs/011-refactor/data-model.md)，保存后按 F5。右剑与按钮上的宝石会一起变淡，左侧保持原样。无需重新构建内容包。试着把要求改成“宝石不许变”，用[两种验收目标](tests/refactor/consumer/lab/README.md#先约定范围再验收)检查同一对录制。

**再改模板、按钮与星光。** 在支持 F6 的开发版中按[四类 JSON 练习](tests/refactor/consumer/portable/README.md)改共享剑、右按钮文字与宽度、发射数。F6 重读整个试玩工程，成功才重开一局，失败仍可继续领取。F5 只更新场景里的右卡覆盖，保留领取进度。详见[逐帧对照](tests/refactor/consumer/reopen/README.md)。

**试一条 C# 规则。** 取得[独立开发工程](tests/refactor/consumer/sourcekit/README.md)后，在解压目录用 .NET 10 SDK 执行 `dotnet run -c Release`。按[入门](tests/refactor/consumer/sourcekit/GUIDE.md)改两行，让玩家先领左卡才能领右卡。只重编游戏，不用构建引擎。

## 现有框架与历史交接

**游戏框架与 Agent 重构。** [SPEC-011 实施计划](specs/011-refactor/plan.md)连接 [C++ 直绘](engine/library/direct/public/nova/direct.hpp)、[可选 C# 场景框架](sdk/scene/Nova.Scene.cs)和[开发工具对照](tests/refactor/acceptance/trials/README.md)。[目标架构](docs/architecture/agent-native.md)说明职责，[执行子项](specs/011-refactor/work.md)记录验收状态。运行 `python -B scripts/board.py --phase REF` 查看前置。[各端更新验证](specs/011-refactor/evidence/TASK-011-13.md)尚有缺口，原默认模板与发行入口保留。

**工具对照结果。** [正式试验](specs/011-refactor/evidence/TASK-011-14.md#正式一次对照的结果)两组各通过 0/60，暂停切换默认工具。[公开双卡练习](tests/refactor/acceptance/placement/README.md)把实例选择、项目授权、预览和写后重读分开。运行[离线复验](specs/011-refactor/plan.md#离线重验公开候选)可以核对原答，即使不调用模型也能检查错误目标和过期批准。

**原有 LIB 研发与交付**　先看[总纲与架构图](docs/architecture.md)、[已定边界](docs/adr/0033-engine-library.md)，再按 [SPEC-010 开发交接](specs/010-library/plan.md)选择[可执行子项](specs/010-library/work.md)。用 `python -B scripts/board.py --phase LIB` 查前置，按[协作规程](docs/engineering/COLLABORATION.md)登记后写入。设计与平台可行性分开验收。

**第一次接手**　看板只筛前置。若仍从首项开始，读 [LBBASE-01 仓外消费者](specs/010-library/contracts/first-consumer.md)，再照[领任务和交证示例](specs/010-library/contracts/dispatch.md)检查实际写权和证据。以下历史批次的调度顺序、旧 VM 和固定步测试仅用于复核对应版本。

**旧实现基线**　[CORE 研发台账](specs/core-work.md) · [原验收](docs/engineering/CORE_ACCEPTANCE.md) · [迁移取舍](specs/010-library/research.md)。这些结果不计入 LIB。

**未发布期**　按 [ADR-0030](docs/adr/0030-pre-release-iteration.md) 直接修改契约并整套重建，取消前版兼容要求。[特效主规格](docs/vfx.md) · [粒子实施拆解](specs/vfx-plan.md) · [专项验收](docs/engineering/VFX_ACCEPTANCE.md)。

**2026-12-20 运行链整改**　[实施与交接](specs/maturity-work.md) · [提交与恢复](docs/rfc/0019-runtime-transactions.md) · [设备缓存身份](specs/c08-cache-identity.md) · [25 个领域复核](reports/maturity-audit.md)。本批基于 `d7763f4`。RHI、脚本桥与运行时结构已变更，宿主、工具、脚本制品与测试需同版重建。

**R32 · 2026-12-18**　[历史交接](reports/r32-status.md) · [任务台账](specs/r32-work.md) · [25 领域 L4 复核](reports/r32-domains.md)。基线 `7a737b2` 加 R32 改动。工程回归 46/46，性能 14/14，G16 桌面双档各 11 项通过。N04 已核四份同源包输入，待 Mac 同版验收及独立复核。25 个领域保持 L3，发布仍为 BLOCKED。

## 既有核心与专项记录

**二维游戏表现**　[Spine 与 RmlUi 选型](docs/adr/0029-presentation.md) · [特效、组件与绘制方案](docs/rfc/0016-presentation.md) · [实施阶段](specs/presentation-plan.md) · [任务台账](specs/presentation-work.md) · [验收矩阵](docs/engineering/PRESENTATION_ACCEPTANCE.md)。选型已定，技术方案评审中。

**二维渲染整改**　[架构原则](docs/adr/0025-architecture-consistency.md) · [渲染架构](docs/rfc/0013-rendering-architecture.md) · [原生后端](docs/rfc/0014-native-graphics.md) · [原派工记录](specs/rendering-work.md) · [分包实施](specs/rendering-plan.md) · [验收矩阵](docs/engineering/RENDERING_ACCEPTANCE.md)

**[总体架构与模块职责](docs/architecture.md) · [实施顺序](specs/implementation.md) · [原任务与交付要求](specs/009-industrial/work.md) · [25 领域交付状态](docs/engineering/PRODUCTION_READINESS.md)**

**历史交付基线 [TASK-009-08 至 11](specs/009-industrial/plan.md)**　25 个领域、30 个实施子项（`C01-01` 至 `C26-02`）已完成实施，原独立复核批次中 46/46 项执行通过，R31 同批归档回读通过（见[R32 交接](reports/r32-status.md)），当时进入纯核心引擎 Beta 候选稳定化、性能回归归因与跨模块异常加固阶段。该批产品发布门禁保持 `BLOCKED`。

原核心按调用方驱动和固定步事务验证。后续按应用帧、资源版本与实际消费者复核。按 [ADR-0022](docs/adr/0022-showcase-regression.md) 移除的内置工程和对应专项不进入计划，已有引擎与工具验证继续保留。

[ADR-0020](docs/adr/0020-core-scope.md) 保留 25 个领域，含 Testing & CI，并移出小游戏与自研动画。按 [ADR-0024](docs/adr/0024-four-platform-delivery.md)（取代 [ADR-0021](docs/adr/0021-drop-native-windows.md)，鸿蒙不纳入当前范围）与 [ADR-0026](docs/adr/0026-native-graphics.md)，**Windows（Native Win32 / Direct3D 12）、Android（GLES3 + Vulkan）、iOS（Metal）、Web（WASM + WebGL2）均为正式游戏交付与开发验证目标**（Web 制品供桌面与移动浏览器分测）。Windows D3D12、Android GLES3 与 [Vulkan 1.1](docs/adr/0028-android-vulkan11.md)、iOS Metal 及 WebGL2 均有开发包实测。iOS 设备和验证边界见 [N03 复验](reports/ios-N03-device.md)。四端尚缺同版、同一游戏的完整复核。

M0–M5 和 IA–IE、IG 继续用于原任务调度与追溯。核心模块可独立交接，完整产品验收需要外部调用方制品及实际设备证据。当前尚未放行。范围详见[扩展边界](docs/architecture/EXTENSIONS.md)。

## 技术方案

- [总体架构](./docs/architecture.md) 定义 A01–A10、模块关系、共享不变量和编译依赖。
- [技术选型评审](./docs/design-review.md) 说明候选方案、取舍、反例与改变判断的条件。
- [架构决策记录](./docs/adr/README.md) 和 [非功能需求](./docs/architecture/NFR.md) 分别说明决策状态和质量约束。

### 基础设施与依赖

- [Foundation 与 Godot Core 迁移](docs/foundation.md) · [内存所有权与失败恢复](docs/memory.md) · [Job System](docs/job-system.md)
- [第三方依赖边界](docs/third-party.md) · [自有 C++ 规范](docs/engineering/CPP_STYLE.md) · [迁移与私有桥实验](probes/foundation/evidence.md)

### 子系统规格

| 领域 | 技术文档 |
| --- | --- |
| 核心与平台 | [微内核与基础库](./docs/kernel.md) · [全平台 PAL](./docs/platform.md) · [场景与实体](./docs/scene.md) |
| 脚本与数据 | [脚本与反射](./docs/scripting.md) · [资产管线](./docs/asset.md) · [多语言本地化](./docs/localization.md) |
| 图形与表现 | [图形 RHI](./docs/rhi.md) · [二维渲染](./docs/renderer-2d.md) · [界面系统](./docs/ui.md) · [特效系统](./docs/vfx.md) · [相机与屏幕适配](./docs/camera.md) |
| 交互与模拟 | [输入动作系统](./docs/input.md) |
| 工具与工程质量 | [诊断与剖析](./docs/diagnostics.md) · [AI Probe](./docs/ai-probe.md) · [导出与打包发布](./docs/packaging.md) · [Testing & CI](./docs/engineering/TESTING.md) · [本地验证指南](./ci/README.md) |

## 验证标准与实验记录

[验证标准与预算](./docs/roadmap.md) 定义 P0-1 至 P0-4、E01–E05、E07–E09、测量口径与反例。实际观察见[实验记录](probes/common/evidence.md)，覆盖范围以每份记录的环境与产物为准。

## 实施与协作

- [实施安排与里程碑](specs/implementation.md) 汇总跨模块分期和优先级。具体计划及任务分列在[阶段规格](specs/README.md)和[任务索引](docs/TASKS.md)。
- [文档地图](docs/INDEX.md) · [工作指南](AGENTS.md) · [历史交接](docs/HANDOFF.md) · [变更记录](CHANGELOG.md)
- [产品需求](docs/product/PRD.md) · [提案](docs/rfc/README.md) · [C++ 编码规范](docs/engineering/CPP_STYLE.md) · [测试指南](docs/engineering/TESTING.md)

- [实施任务与自动看板](docs/engineering/WORK.md) · [模块实施补充](docs/engineering/IMPLEMENTATION.md) · [按技术章节查工作](specs/coverage.md)。在项目根运行 `python -B scripts/board.py --phase LIB` 查看本轮调度摘要。

按 [ADR-0023](docs/adr/0023-drop-remote-ci-repro.md) 保留本地隔离构建、CTest 发现检查、14 项性能回归、原子导出恢复和同版终审。按[部署规程](docs/operations/DEPLOYMENT.md)核验整批归档。历史平台探针只用于追溯原结论。

在含 `AGENTS.md` 和 `scripts/` 的 NovaEngine 项目根使用 Python 3.11+ 检查文档和追踪关系。

```sh
python -B scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```
