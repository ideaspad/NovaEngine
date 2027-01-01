# 目录迁移与交接

[总纲](../../../docs/architecture.md#52-仓库目录与迁移) · [仓库地图](../../../docs/architecture/repository.md) · [双工程](dual-project.md) · [原宿主清单](../../../docs/architecture/host-layout.md) · [工作包](../tasks.md) · [子项](../work.md)

目标是让团队从游戏工程发现正式入口，让同一项变更能通过独立验证。每一批移动都回答四个问题。现行调用者是谁，迁移后应改哪份源，怎样知道没有漏掉消费者，失败时恢复哪一组文件。**目标树不作为当前工作目录。** 不建空壳目录，不用复制两套实现来维持旧路径。

<a id="p0"></a>
## 首批交付

| 工作 | 原入口与限制 | 交付和可验证的变化 |
| --- | --- | --- |
| PLTREE-01 | 旧 §5.2 只有规划树，实际代码已有新库、框架与宿主 | [总图](../../../docs/architecture/repository.md#current)覆盖受版本控制的全部业务根目录，并将当前和目标分开。原生、C#、宿主、安装物各有源码归属和消费关系 |
| PLTREE-02 | 接手游戏要先从阶段代号或某个测试猜工程名 | 从[根说明](../../../README.md)、[文档总索引](../../../docs/INDEX.md)、[任务索引](../../../docs/TASKS.md)到两份工程、工具与测试。规范、分工、实施契约和看板反查同一组编号，旧交接入口保留 |
| PLTREE-03 | 新源码位置写进游戏、工具和测试入口，旧链接未必有人发现 | [文档检查](../../../scripts/check_docs.py)覆盖指定源码根下的 README 相对链接和围栏，[回归](../../../scripts/test_repository_links.py)验证坏链接、越界和恢复。报告与冻结证据保留原语境 |
| PLTREE-04 | 新目录可脱离主图，产品可能从测试目录导入实现 | [目录测试](../../../scripts/test_repository_layout.py)校验当前根、导航、直接引用与反向依赖反例。运行时动态加载另做隔离测试，见 PLPAIR |
| PLPAIR-01、02 | `games/<游戏>/*.cs` 与素材共存，测试组装器枚举脚本 | 项目根 `nova.project.json` 和同名 `.csproj`，业务源以 `Scripts/Game.cs` 为入口，资产留在 `Assets/`。保留实际玩法和全部 PNG |
| PLPAIR-03、04 | 各自的 `tests/library/<应用>/assemble.py` 和 `samples/library/cook_*.py` | 共用 [nova_game.py](../../../tools/project_builder/nova_game.py) 及 `nova_builder` 的工程、内容模块。旧命令只做兼容。工程声明槽位，独立测试守住历史身份 |
| PLPAIR-05、06 | 桌面 SDK 依靠平台测试目录，默认 CPU 检查缺少星港 | 正式桌面 SDK 工具和 CMake 入口归 `tools/project_builder/`。开发机独立构建两款游戏，默认 CI 跑两款与既有检查。以[验收矩阵](dual-project.md#checks)判定 |

协作按[登记规程](../../../docs/engineering/COLLABORATION.md)执行。`TASK-010-13` 的候选范围包含共用入口，实际分端占用见 [LIB 工作表](../../010-library/work.md#分端写入范围)。本批逐文件登记与交还以下共用件，不能据此接管整个目录、设备或原验收。

- `tools/project_builder/` 下的 `build_desktop_sdk.py`、`windows_sdk.cmake`、`nova_game.py`、`nova_builder/managed_game.py`、`nova_builder/game_content.py`。
- `tests/library/platform/` 下的 `build_desktop_sdk.py`、`windows_sdk.cmake`、`test_desktop_sdk.py`、`test_verify_game.py`，以及 `ci/library/verify_game.py`。各端独占子目录与 Android、移动 Web 原时段不移交。
- 各组集成者合并索引、状态、证据。独立作者按文件交接，库、平台和迁移负责人仍在原包处理其余生产修复。遇到共享路径先查实际登记与原包，获交接后再登记。任务表的候选范围本身不授予写权。

**父包重叠的实测。** 以 010 的 13 和本批 18 同时登记整包 `Active`，文档检查会拒绝上面十处重叠。两端实际占用和十份交接文件没有交集，仍不能同时保留两个整包预约。后续再开共享文件时，按[原规程](../../010-library/contracts/dispatch.md#先排除手工登记的重叠)由集成者先逐件确认交接，将当批候选范围缩到实际写集，同步父包、功能组和分端表。上界仍冲突时交对应原包写者或等其归还。完整来源清单留在交接记录。未得到交接的端和设备继续保留，不改原状态或放宽检查。

<a id="batches"></a>
## 后续物理移动

PLLAYOUT 从双工程在同一安装物上完成首件后开始。表中列出**目标去向**。首批工作保留现存框架和宿主的真实路径。后续每批以移动同一份实现为原则，按依赖更新生成器、CMake、项目文件、导出清单、CI、文档与验证输入。若某个目录拆分无实际收益，记录消费证据并更新决定后才可变更范围。

| 子项 | 从当前来源到目标职责 | 批次内顺序与退出要求 |
| --- | --- | --- |
| PLLAYOUT-01 | [C# 绑定与框架](../../../sdk/README.md)的 `sdk/csharp/`、`sdk/scene/`、`sdk/presentation/` 等 → `framework/` | 按安装单元先绑定再场景和表现，分清 `Nova.UI.cs` 与 `Nova.Ui.cs`。保持安装名、大小写、声明摘要和裁剪根。两个工程、原生入口、现有可选包从搬迁的前缀独立复建 |
| PLLAYOUT-02 | `shells/`、`templates/library/` 和可复用运行代码 → `hosts/shared/` 与各目标 | 先无窗口，再按[宿主逐端对照](../../../docs/architecture/host-layout.md#migration)迁移。窗口、输入、暂停、呈现、退出与更新入口各只有一个所有者。原模板单独测试生成，逐端重跑，不以桌面代移动 |
| PLLAYOUT-03 | 正式项目、绑定、烘焙、检查和安装配方 → `tools/` 与 `sdk/` | 固定公开 CLI、参数、退出码和安装路径。核对导出清单、许可、工具搬迁、离线首件与错误恢复。平台验证驱动留在测试，生产路径不导入验证器 |
| PLLAYOUT-04 | [专项工程](../../../samples/README.md)及星辉可运行项目 → `samples/` | Circuit、Orbit 保持旧入口至原调用方复验。星辉先拆开项目和观测、答案、录制，保留双卡专项失败。移走 tests 后样例仍可运行，样例不进入默认 SDK |
| PLLAYOUT-05 | [历史验收和夹具](../../../tests/README.md) → `tests/` 内按能力组织 | 先比发现清单、ID、参数和反例，再移动夹具与套件。保留原编号到新命令的对应关系，不移动旧报告。源码树、安装物、CI 各跑一次，故意漏一条须失败 |
| PLLAYOUT-06 | [原生领域](../../../engine/README.md)按真实依赖拆分 → `engine/` 模块及装配桥 | 先标定目标与公开头，再分离共享服务、宿主装配与开发适配。复测独立原生、可选场景、混合批次、两款游戏、符号与自有代码约束。重命名本身不产生独立模块 |
| PLLAYOUT-07 | 已退出使用的转发、旧脚本和旧位置 → 留证后逐个移除 | 等 PLSHIP 和旧链切换签收。核对旧调用者、两款工程和无 VM 入口，移走缓存后重新安装。实测不再需要旧路径，原记录仍可追溯，方能删除相应转发 |

<a id="exit"></a>
## 保护仍在使用的入口

- PLLAYOUT-03 仍需处理 [V05 SDK 打包](../../../tools/project_builder/nova_library_sdk.py) 经[旧样例模块](../../../tools/project_builder/nova_builder/library_sample.py)读取的[图片](../../../tests/authoring/fixture_project/assets_src/hero.png)和[原生入口](../../../tests/library/embed/main.cpp)。先核许可和真实消费者，再改成显式样例输入或单独安装。移走测试树后复跑无样例安装，另验旧样例构建、内容与最小原生消费。首批独立性检查仅覆盖新的双工程和桌面 SDK 工具。
- [基线复验](../../../tests/refactor/baseline/run.py)包含 Circuit 文件摘要和旧 SDK 入口。[Windows 会话](../../../tests/refactor/session/windows/materials.py)重放原交付。迁移前后各跑一次。不能直接重写旧摘要来消除差异。
- [宿主检查](../../../ci/library/verify_host.py)按用例名发现测试。保留原用例清单、失败输入和返回码，逐项比对。测试总数相同仍可能漏掉一个旧用例。
- 每批记录旧路径、目标路径、公开安装名、直接及间接调用方、版本、实物摘要、失败输入与恢复结果。内容不变却出现差异时，先区分换行、工具链、绝对路径、签名和真正的行为变化。制品变化触发受影响的逐端复验。
- 缺源、正反结果不一致、从旧机器全局路径补件、旧游戏失效或出现双份可改源码时，保留失败目录，按清单还原本批源、构建定义和消费端。用原有效制品恢复服务，再从干净前缀复测。禁止覆盖他人工作区或清理他人缓存。
- 发行、默认选择与退役依[原 12 项](../plan.md#legacy)和[平台验收](targets.md)。已知新制品的事前复核仍由原负责人办理。目录清理结果不会反向成为原工作的开工依赖。
