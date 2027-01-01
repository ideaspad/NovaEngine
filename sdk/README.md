# C# 接入与 SDK 安装物

[双游戏开发指南](../games/README.md) · [随包使用说明](packaging/GUIDE.md) · [Windows 安装物制作与复验](../docs/engineering/PLAY_SDK.md) · [场景创作手册](packaging/authoring/GUIDE.md) · [组装与交接](../docs/engineering/PLAY_AUTHORING.md) · [可选框架决策](../docs/adr/0034-csharp-game-api.md) · [PLAY 实施计划](../specs/012-game/plan.md)

## 可选的场景和表现

正式应用使用 [Windows 应用 SDK](packaging/application/kit/README.md)，实际编译及签发见[使用步骤](packaging/application/build/README.md)。开发档和玩家档分别按项目和宿主绑定，复建后按[两款游戏的实玩检查](../docs/engineering/PLAY_APPLICATION.md)交付。

[运行库手册](packaging/runtime/GUIDE.md)列出从独立创作副本打开、读取、导出以及安装匹配表现程序集的步骤。调用者可以选择 [World 与 Scene](scene/Nova.Scene.cs)、[UI 展示快照](presentation/ui/Nova.Ui.cs)和[粒子播放器](presentation/vfx/Nova.Effects.cs)。配套[运行示例与迁移](../docs/engineering/PLAY_RUNTIME.md)保留两款原始工程的帧入口。升级时重开工作区、重新核对安装和声明，保留原始源文件。

## 修改《星潮》或《星港》

复验原始工程时，从 [Starfall.csproj](../games/Starfall/Starfall.csproj) 或 [Starport.csproj](../games/Starport/Starport.csproj) 打开工程。两款游戏都从各自的 `Scripts/Game.cs` 经 `GameHost.Bind` 进入 [Game2D](csharp/Nova.Game.cs)。[《星潮》的飞行画面](../games/Starfall/Scripts/Flight.cs)与[《星港》的火箭和按钮](../games/Starport/Scripts/Game.cs)直接使用帧接口，当前均可独立于可选场景框架运行。

拿到 Windows 安装物后，从 `NovaSDK/nova.py` 调用 `workspace` 和 `build`。工作区自动指向安装中的 `kit/sdk/language/share/NovaLanguage`，无需手工拼接工程。使用 C++ 自管窗口和循环可看[原生接入](packaging/native/README.md)。

需要单独排查组件时，再按下面的[仓库构建流程](../docs/engineering/LIB_GAMEPLAY.md)检查。

1. 通过[桌面 SDK 构建器](../tools/project_builder/build_desktop_sdk.py)取得与目标匹配的 SDK。将 MSBuild 属性 `NovaLanguageDir` 指向安装物的 `language/share/NovaLanguage`。从单独的语言组件前缀算起，路径为 `share/NovaLanguage`。
2. 两个工程各自编译 `Scripts/**/*.cs` 和该目录内的 `Nova.Language.cs`、`Nova.Language.g.cs`、`Nova.Game.cs`、`Nova.UI.cs`、`Nova.Vfx.cs`、`Nova.Spatial.cs`。[绑定生成器](csharp/generate.py)按 [ABI 声明](csharp/abi.json)生成配套代码。[语言包安装规则](../engine/scripting/language/CMakeLists.txt)将生成文件与手写文件一起交付。若缺少 `Nova.Language.g.cs`，请检查安装前缀与版本，仓库内的 `sdk/csharp/` 只含生成输入和手写实现。
3. 在仓外指定 `--artifacts-path` 可单独验证托管编译。生成的游戏 DLL 还需与原生桥、平台宿主和内容一起交付。发布候选先用[平台导出](../tools/project_builder/nova_platform.py)生成同版工具包。将 `NovaLanguageDir` 指向包内 `sdk/language/share/NovaLanguage`，用[项目准备](../tools/project_builder/nova_game.py)的 `--kit` 和 `--kit-pin` 核对同一包，再将返回的 `result.kitPin` 交给该包的 `build`。

## 选择接口

| 任务 | 现有游戏使用的接口 | 需要相应能力时可选的框架 |
| --- | --- | --- |
| 飞船、火箭和帧提交 | [Nova.Game.cs](csharp/Nova.Game.cs) 的 `GameObject2D`、`GameFrame` | [Nova.Scene.cs](scene/Nova.Scene.cs) 提供 `SceneGame2D`、`World`、对象、组件、场景和预制体。用 [Nova.Transform.cs](scene/Nova.Transform.cs) 表达层级变换 |
| 界面操作 | [Nova.UI.cs](csharp/Nova.UI.cs) 的 `Nova.Gameplay.UiContext` 处理游戏提供的点击区域 | [Nova.Ui.cs](presentation/ui/Nova.Ui.cs) 的 `Nova.Ui` 命名空间提供界面树绑定、布局快照和命中查询 |
| 火花与喷焰 | [Nova.Vfx.cs](csharp/Nova.Vfx.cs) 的 `VfxPool`、`VfxEmitter` | [Nova.Effects.cs](presentation/vfx/Nova.Effects.cs) 提供 `EffectPlan` 和 `EffectPlayer`，可通过 [Nova.Composition](presentation/vfx/compose/Nova.Composition.cs) 组合界面与粒子 |

**按完整路径和命名空间选用 UI 接口。** `Nova.UI.cs` 与 `Nova.Ui.cs` 来自不同目录，在大小写不敏感的文件系统中复制到同一目录会互相覆盖。保留包目录结构，按需导入即可。

## 可选包如何安装

下表路径相对于**各安装脚本的 `--prefix`**。每行交付源文件和供 MSBuild 导入的属性文件。使用新的仓外前缀，控件包需追加到匹配的 UI 前缀。原生库与业务类型另行配套。

| 安装入口 | 安装后导入的文件 | 使用条件 |
| --- | --- | --- |
| [场景](scene/install.py) | `share/NovaScene/Nova.Scene.props` | 需要同版 [Nova.Spatial.cs](csharp/Nova.Spatial.cs)，双游戏工程已有引用，避免重复编入。见[场景接入与迁移](../tests/refactor/scene/README.md) |
| [场景资产](scene/assets/install.py) | `share/NovaSceneAssets/Nova.SceneAssets.props` | 在引用场景、资产和项目类型的独立库中导入。[仅用内容包的配置](scene/assets/Nova.SceneAssets.props)排除预览源码 |
| [界面](presentation/ui/install.py) | `share/NovaUi/Nova.Ui.props` | 配套 `Nova.Assets` 与原生 `NovaUiBinding` |
| [交互控件](presentation/ui/install_controls.py) | `share/NovaUiControls/Nova.Ui.Controls.props` | 与 UI 基包在同一程序集导入，原生桥启用 `NOVA_UI_CONTROLS` |
| [特效](presentation/vfx/install.py) | `share/NovaEffects/Nova.Effects.props` | 配套 `Nova.Assets` 与原生 `NovaEffects` |
| [画面组合](presentation/vfx/compose/install.py) | `share/NovaComposition/Nova.Composition.props` | 引用 `Nova.Ui` 和 `Nova.Effects`，字形栅格化另需原生 `NovaGlyphs` |

## 目录演进

当前源码入口是 [csharp/](csharp/)、[scene/](scene/) 和 [presentation/](presentation/)。计划将 C# 实现按职责迁到 `framework/`，由 `bindings/` 接语言绑定，`core/` 接应用生命周期，`scene/` 和 `assets/` 接对象与资源引用，`rendering/`、`input/`、`ui/`、`vfx/` 和 `diagnostics/` 分管游戏侧能力。[packaging](packaging/package_windows.py)已经负责 Windows 交付清单和安装组装，版本核对由[安装入口](../tools/cli/install/nova.py)执行。后续目录迁移继续复用同一份框架实现。

每次迁移先记录原接口、安装清单、导入关系与两款游戏的表现，再以同版候选验证前缀搬迁、独立编译和导出，分别复测《星潮》的换道与重玩、《星港》的语言切换与升降。另验可选包独立导入、移除及缺件诊断。通过后再切换入口并清查旧引用。当前项目继续使用上表的安装路径。
