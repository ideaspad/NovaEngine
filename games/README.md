# 星潮与星港

两款游戏随 Git 一起维护，使用同一套开发工具。完整玩法从 [星潮应用](Starfall/Application/README.md) 或 [星港应用](Starport/Application/README.md) 进入。按[正式工程指南](../docs/engineering/PLAY_APPLICATION.md)使用同一份 NovaApplicationSDK。

验证最初的独立工程时，只需把一款工程与 `NovaSDK/` 并排解压，按[随包手册](../sdk/packaging/GUIDE.md)开发、调试和导出。先确认游戏工程，再在工程里改代码或素材。构建输出可以丢弃重建。要修改框架、平台宿主或工具，见[仓库地图](../docs/architecture/repository.md)。

| 游戏 | 可玩的内容 | 工程入口 |
| --- | --- | --- |
| [Starfall · 星潮](Starfall/README.md) | 横屏飞行、左右换道、收集水晶、暂停和重玩 | [清单](Starfall/nova.project.json) · [C# 工程](Starfall/Starfall.csproj) · [游戏入口](Starfall/Scripts/Game.cs) · [素材](Starfall/Assets/) |
| [STARPORT · 星港](Starport/README.md) | 竖屏火箭升降、中英文切换、触摸和喷焰 | [清单](Starport/nova.project.json) · [C# 工程](Starport/Starport.csproj) · [游戏入口](Starport/Scripts/Game.cs) · [素材](Starport/Assets/) |

## 试玩新的场景和界面

复核 S3 时按[运行指南](../docs/engineering/PLAY_RUNTIME.md)体验机库出战与返回、星港中文地面按钮加宽和连续尾焰。[Windows 开发验收版](../tests/play/view/desktop/README.md)从原脚本、原纹理和隔离的场景内容组装。该演示中星潮的胜利星光由固定测试事件触发，试玩不写账户。上表的原工程入口仍用于前后对照。

## 独立的创作工程

同名的 [authoring/Starfall](authoring/Starfall/) 和 [authoring/Starport](authoring/Starport/) 各含清单、身份账、C# 声明、场景和模板。它们用于复验一架飞船的速度和一个按钮的宽度。按[创作工具手册](../sdk/packaging/authoring/GUIDE.md)把所选的一份单独复制到仓外，用 `NovaAuthoring` 打开。原作的游戏入口与 PNG 保持原样。完整可玩游戏和五文件创作工程使用不同的工作目录。

## 检查新拉取的仓库

在 NovaEngine 仓库根目录用 Python 3.11+ 只读查询。开发者、IDE 和 Agent 使用同一个工程根。`--project` 接收目录，也可以传整份游戏工程复制到仓外后的路径。

```powershell
python -B tools/project_builder/nova_game.py inspect --project games/Starfall
python -B tools/project_builder/nova_game.py inspect --project games/Starport
```

在返回的 JSON 中，核对 `result.entry` 为 `Scripts/Game.cs`，`result.sources` 包含自己要改的文件，`result.orientation` 分别为 `landscape`、`portrait`。如果命令失败，查看退出码、`error.code` 和 `error.reason`，修复后再查。

## 编译和修改

1. **找到要改的文件。** 在 `Scripts/` 下新增或编辑业务代码，允许嵌套子目录。对照 `nova.project.json` 的 `textures.slots` 修改 `Assets/p/` 和 `Assets/q/` 中的 PNG。每套各 16 张。现有画面由 C# 绘制，工程清单描述入口、方向与素材。
2. **检查编译。** 按 [Windows 开发指南](../docs/engineering/LIB_GAMEPLAY.md) 准备同版 SDK 和 `NovaLanguageDir`，可用 `.csproj` 检查 C# 代码。该项目输出类库，游戏由平台宿主启动。
3. **运行游戏。** 用 [nova_game.py](../tools/project_builder/nova_game.py) 的 `prepare` 生成仓外的 `game/` 和 `content/`，再通过 [nova_platform.py](../tools/project_builder/nova_platform.py) 打包。修改后始终从工程源重新准备，避免在生成目录里丢失改动。参见 [星潮桌面操作](Starfall/README.md) 和 [星港 Android 操作](Starport/README.md#在引擎仓库内准备-android-内容)。

本节命令用于仓库内分步排查。要在仓外新建项目或复验同一 SDK 的两个独立交付物，见[安装指南](../docs/engineering/PLAY_SDK.md)。原作与试改版的实机覆盖分列在[首件记录](../specs/012-game/evidence/TASK-012-04.md)。

## 验收范围

以下检查在临时目录使用两款游戏的默认素材，核对源文件、纹理和屏幕方向，无需手机或旧安装包。原有 [星潮内容](../samples/library/cook_starfall.py)、[星港内容](../samples/library/cook_starport.py) 和两款游戏的 [横屏组装](../tests/library/starfall/assemble.py)、[竖屏组装](../tests/library/starport/assemble.py) 命令保留用于兼容回归。

```powershell
python -B tests/library/gameplay/test_game_inputs.py
```

原始实测见 [R02 集成记录](../reports/library-integration-r02.md)，后续变更见 [R03 集成记录](../reports/library-integration-r03.md)。历史截图只覆盖当时的版本。独立作者、设备与发行验收仍按[产品验证规程](../docs/engineering/PRODUCTION_VALIDATION.md)分别记录。
