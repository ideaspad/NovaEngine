# NovaEngine 仓库地图

[项目首页](../../README.md) · [架构总纲](../architecture.md#52-仓库目录与迁移) · [ADR-0039](../adr/0039-repository-layout.md) · [迁移步骤](../../specs/012-game/contracts/layout.md) · [当前工作包](../TASKS.md)

一项修改应能从玩家看见的结果，找到项目源、负责它的模块和独立验证入口。这里列的是**源树**。用户安装的 SDK 由发布工具按目标组装，安装路径无需复刻仓库。

<a id="start"></a>
## 从任务找入口

| 现在要做什么 | 去哪里改 | 怎样核对 |
| --- | --- | --- |
| 给飞船增加一种敌人 | [星潮脚本](../../games/Starfall/Scripts/Simulation.cs) 与[游戏工程](../../games/Starfall/Starfall.csproj) | 从工程清单查参与编译的文件，先测路线，再用同一工程导出。新增脚本不应要求修改组装器 |
| 改火箭的交互或喷焰 | [星港入口](../../games/Starport/Scripts/Game.cs) 和[素材说明](../../games/Starport/README.md) | 复测语言、状态、五种尺寸和持续喷焰。方向标记由平台消费，最终以实机显示为准 |
| 改通用组件、UI 或资源服务 | [C# 入口](../../sdk/README.md) → [引擎领域](../../engine/README.md) | 先区分项目策略、框架行为和设备能力。修改共享代码后双游戏都复测 |
| 修改打包、启动或恢复 | [工具](../../tools/README.md) → [宿主与导出清单](host-layout.md) | 对照目标的 SDK 接口、编译输入、制品和剔除清单，实机按端另验 |
| 处理陌生任务 | [任务索引](../TASKS.md) → [看板](../engineering/WORK.md) → [协作入口](../../AGENTS.md) | 确认编号、路径、实际占用和失败输入。开发者和 Agent 使用同一份工程与权限 |
| 调查一次失败 | [测试导航](../../tests/README.md) → [验证规程](../engineering/TESTING.md) | 先定位输入和首次失败，确认复跑用同版制品。历史报告中的旧路径按其基线理解 |

<a id="current"></a>
## 当前目录和目标归属

下表逐项覆盖版本库的业务目录。**当前入口**是能定位的文件，**目标归属**是分批迁移时的约束。未建的目标路径只用于设计，不能写进今天的执行命令。

| 当前目录 | 内容与入口 | 目标归属和约束 |
| --- | --- | --- |
| `engine/` | [22 个原生领域](../../engine/README.md)，兼有旧程序集成和新库 | 保持 C++ 技术服务。按依赖拆出宿主装配、开发适配和工具，逐件处置旧入口 |
| `sdk/` | [语言桥、场景、表现与安装定义](../../sdk/README.md) | C# 框架和绑定源逐包归 `framework/`。SDK 持有安装清单、公开目标、校验和交付配置，不复制第二套实现 |
| `hosts/` | [Windows 游戏宿主](../../hosts/README.md) | 负责窗口、生命周期与应用装配。保留独立原生消费，开发桥仅供开发档 |
| `shells/` | [平台宿主源清单](host-layout.md#inputs) | 与公共执行代码按目标并入 `hosts/`。保留无窗口入口与原生独立接入 |
| `templates/` | [模板组装](../../tools/project_builder/nova_builder/platform.py)，含共享运行代码 | 只保留工程脚手架、平台配置及生成输入。帧驱动和窗口执行逻辑归宿主 |
| `tools/` | [工程、资产、着色器、绑定与检查](../../tools/README.md) | 面向开发者的正式工具，提供稳定命令和可机读结果。生产流程不从测试树发现依赖 |
| `games/` | [星潮与星港](../../games/README.md) | 持续改版的游戏，拥有自己的代码、素材、清单和业务状态。工程可移到仓外 |
| `samples/` | [教学和专项输入](../../samples/README.md)，保留旧命令 | Circuit、Orbit 与可玩教学示例。抽出可独立运行的星辉商店前先解开对录制和判据的依赖 |
| `tests/` | [验证入口与测试材料](../../tests/README.md) | 存放断言、恢复、平台、成本和 Agent 对照。生产脚本归工具，公共测试只消费它们 |
| `probes/` | [历史实验入口](../roadmap.md) | 保留可复核的小实验。需另设 `experiments/` 时先证明迁移收益，避免两地并存相同探针 |
| `cmake/` | [原生库工程](../../cmake/library/CMakeLists.txt) 与[根构建](../../CMakeLists.txt)的共用配置 | 编译、安装和目标依赖。明确新库和旧组合的不同入口，不能据目录名推断已退役 |
| `ci/` | [宿主发现](../../ci/library/verify_host.py)、[游戏检查](../../ci/library/verify_game.py) | 编排和收集结果。阶段编号、平台和配置是选择条件，不能成为某游戏的产品依赖 |
| `scripts/` | [文档检查](../../scripts/check_docs.py)、[看板](../../scripts/board.py)、[登记](../../scripts/agent_claims.py) | 维护仓库与协作。游戏团队无需安装看板和任务台账 |
| `docs/` | [产品、架构、决策、研发规范](../INDEX.md) | 写明稳定事实、目标边界、决策依据和重审条件。当前阶段从任务索引进入 |
| `specs/` | [工作包和验收](../../specs/README.md) | 计划和证据按原编号保存。看板从表格派生，历史编号不回收 |
| `reports/` | [架构复审材料](../../reports/architecture-639675f/README.md)、[双游戏旧证据](../../reports/library-integration-r02.md) | 记录特定基线的观察、命令和差距。提供复跑入口，不替代对应任务的签收 |

根目录保留构建入口、许可证与第三方说明、Git 与格式配置、项目说明及各开发工具的协作入口。`.codex/`、`.cursor/` 等环境配置不参与游戏构建。第三方源码和工具链按各模块的[接入规则](../third-party.md)提供，无需为示意图创建一个空的供应商目录。

<a id="target"></a>
## 长期目标树

~~~text
NovaEngine/
  engine/       foundation, core, platform, graphics, rendering, assets, scene,
                input, text, ui, vfx, scripting, diagnostics, bridges
  framework/    bindings, core, scene, assets, rendering, input, ui, vfx, diagnostics
  hosts/        shared, windows, android, ios, web, headless
  sdk/          native, managed, manifests, packaging
  tools/        cli, project_builder, asset_baker, shader_compiler,
                binding_generator, authoring, inspection
  templates/    game, native, platform
  games/        Starfall, Starport
  samples/      Circuit, Orbit, StarlightShop
  tests/        unit, integration, end_to_end, platforms, performance, agent, fixtures
  probes/       仅实验与测量
  cmake/  ci/  scripts/
  docs/   specs/  reports/
~~~

这是目标职责分组。小模块可以只在父目录注册，保留精确且已有消费者的名称。是否从 `asset` 改为 `assets`，或从现有 RHI 抽出 `graphics`，取决于独立消费和实际构建边界。旧模块未出现在简图中不表示获准删除。[领域表](../../engine/README.md)逐项说明现有落点。

- **谁拥有源码。** 一个实现只有一处修改点。游戏的运行规则、稳定标识、方向和素材归工程。工具和宿主按清单消费。公共 SDK 中只复制安装所需文件，编译缓存与运行录像放仓外。C# 框架的资产层使用资源接口，不另持同一设备资源的寿命。
- **谁可以依赖谁。** 游戏可经官方框架和绑定使用原生能力，也可走独立原生入口。宿主装配选定组件。引擎、框架、SDK 和生产工具不能反向引用具体游戏、教学工程或独立验收答案。发行端剔除开发控制。
- **先定公开名称，再定物理位置。** 模块、资产身份和安装路径分开管理。旧名能通过薄转发保留时，转发只有一条路径。禁止两份可编辑的实现。仅大小写不同的文件在 Windows 合并前须消歧。
- **如何扩展。** 添加脚本先看项目的 `Scripts/`。跨项目机制先提交两个消费例和最小失败输入。平台适配查目标清单，工具新增入口要能在移走测试树后复验。新顶层目录需明确责任方、使用者、入口和退出条件，同次更新此表与校验。

**仍待迁移的例外。** 双游戏准备与桌面 SDK 有独立生产入口。旧版 [nova_library_sdk.py](../../tools/project_builder/nova_library_sdk.py) 经 [library_sample.py](../../tools/project_builder/nova_builder/library_sample.py) 取测试树中的图片与原生样例。移走测试树仍会影响这条旧路径，按 [PLLAYOUT-03](../../specs/012-game/contracts/layout.md#exit) 独立消除依赖并复验。

<a id="move"></a>
## 目录迁移的验收

先冻结旧入口及实际消费者。用[双游戏契约](../../specs/012-game/contracts/dual-project.md)核对项目、构建和安装物，再按[逐批迁移](../../specs/012-game/contracts/layout.md)复验路径、用例集合、运行结果与回退。发现丢用例或产品引用测试文件时整批退回。先前的阶段代码 CORE、LIB、REF、PLAY 继续用于追踪历史，新增生产路径按能力命名。
