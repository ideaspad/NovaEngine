# 双游戏工程契约

[仓库地图](../../../docs/architecture/repository.md) · [目录迁移](layout.md) · [工程入口](../../../games/README.md) · [构建指南](../../../docs/engineering/LIB_GAMEPLAY.md) · [公开安装首件](first-run.md) · [验收表](../spec.md)

本页限定 TASK-012-18。开发者在仓内改一款游戏，或复制整份工程到任意合法目录，使用同一套正式工具。先用开发机证明游戏、测试和样例可以拆开。只凭一套公开安装物在新机器从零开发、调试和离线运行，另由 PLKIT、PLFIRST 验收。

<a id="inputs"></a>
## 哪些文件属于游戏

| 维护者 | 星潮 | 星港 |
| --- | --- | --- |
| 游戏团队写工程声明 | [清单](../../../games/Starfall/nova.project.json) 与 [Starfall.csproj](../../../games/Starfall/Starfall.csproj) | [清单](../../../games/Starport/nova.project.json) 与 [Starport.csproj](../../../games/Starport/Starport.csproj) |
| 游戏程序员写 `Scripts/` | [Game](../../../games/Starfall/Scripts/Game.cs)、[Simulation](../../../games/Starfall/Scripts/Simulation.cs)、[Flight](../../../games/Starfall/Scripts/Flight.cs)、[Hud](../../../games/Starfall/Scripts/Hud.cs) | [Game](../../../games/Starport/Scripts/Game.cs) |
| 项目负责方向、身份与素材 | `starfall`、`landscape`，飞船和水晶等 16 个槽，两套 PNG | `starport`、`portrait`，`00` 至 `15` 两套 PNG，包括预绘的中英字图 |
| 引擎团队提供 | 两作共用[框架与 SDK](../../../sdk/README.md)、[工程工具](../../../tools/README.md)和[平台宿主](../../../docs/architecture/host-layout.md) | 同一版本，工程名、目录位置、内容及版本收据分别管理 |

`nova.managed-game.v1` 明确声明 `format`、`namespace`、`application`、`assetRoots`、`textures`。这个版本只服务现有双主题 C# 路径。支持的 `.csproj` 子集和输入检查由[工程读取器](../../../tools/project_builder/nova_builder/managed_game.py)实现。静态检查不执行 MSBuild，真正的编译单独验收。

- `application.project` 是根目录的 C# 工程，`entry` 是 `Scripts/Game.cs`。`sources` 指向 `Scripts`。编译全部 `Scripts/**/*.cs` 并保留相对层次，允许两个子目录的同名源文件。IDE 与组装器须取得相同业务源集合。星潮素材中的生成脚本不参与编译。
- 程序集面向 .NET 10。IDE 通过 `NovaLanguageDir` 引入 `Nova.Language.cs`、`Nova.Language.g.cs`、`Nova.Game.cs`、`Nova.UI.cs`、`Nova.Vfx.cs`、`Nova.Spatial.cs`。准备阶段提供游戏、UI、VFX 三份托管源码和 `Nova.Game.cpp`，语言核心与空间组件由平台构建提供。各阶段输入范围不同，须来自配套版本。
- `assetRoots` 当前只含 `Assets`。`textures.themes` 固定顺序为 `p`、`q`。两目录各有 16 个对应 PNG。`firstGuid + 槽序号` 为交付纹理身份，`previewGuid` 单列。只改贴图可以保留槽位。调换星潮的 `ship` 与 `gem` 可通过通用结构检查，却会交换飞船和水晶资源。两个游戏各自的[兼容测试](../../../tests/library/gameplay/test_texture_slots.py)核对桥接表、双主题及预览。改变槽序或 GUID 要给出迁移、旧数据处理和新对照。
- 该限制来自现有内容路径，不能推为所有资产必须两套主题、16 个槽。星辉、Circuit、Orbit 及原生应用各用自己的契约。工程清单是作者输入，生成的 V05 内容清单由原有构建器消费。既有 JSON 场景、预制体、UI、VFX 普通数值修改继续[直接重读](edit.md)。

<a id="commands"></a>
## 当前可复跑步骤

下面的 PowerShell 在仓库根运行。Python 3.11 以上，临时目录须在仓外。本例使用随源码的语言输入。需要重建发行候选时按[指南](../../../docs/engineering/LIB_GAMEPLAY.md)从同版 SDK 导出平台工具包，给 `prepare` 成对指定 `--kit` 和 `--kit-pin`。每次准备选全新输出目录。

~~~powershell
$work = Join-Path ([IO.Path]::GetTempPath()) ("NovaPair-" + [Guid]::NewGuid().ToString("N"))
foreach ($name in "Starfall","Starport") {
    python -B tools/project_builder/nova_game.py inspect --project "games/$name"
    if ($LASTEXITCODE) { throw "inspect $name" }
    python -B tools/project_builder/nova_game.py prepare --project "games/$name" --target windows --profile shipping --jobs 2 --out "$work/$name"
    if ($LASTEXITCODE) { throw "prepare $name" }
}
~~~

[正式 CLI](../../../tools/project_builder/nova_game.py) 的标准输出是一条 JSON。`inspect` 只列项目相对输入和声明。`prepare` 每次选择一个目标 `windows/android/ios/web` 和一个档位 `development/shipping`。成功退出 0，`result.game` 指向 `game/`，`result.content` 指向 `content/<target>/<profile>/`。其中 `p/`、`q/` 与 `pins.json` 一起交给 [nova_platform.py](../../../tools/project_builder/nova_platform.py) 的 `build`，随后用该次收据 `verify`。`content/project.h` 与游戏桥来自同一项目，准备过程本身不生成玩家程序。

**同版校验。** `--kit` 指向已导出的工具包根，`--kit-pin` 为导出时的摘要。核对目标和包内语言输入，返回 `result.kitPin`、`result.sdkPin`。IDE 使用包内 `sdk/language/share/NovaLanguage`，后续 `build --kit-pin` 传入本次 `result.kitPin`，禁止改用另一套摘要。只需准备输入时也可选用单独的 `--language` 目录或默认源码。两种简化用法没有绑定到具体平台工具包。

坏参数、缺件、非法工程和输出冲突返回 2 及 `ok=false`、`stage`、`error.code`。发布前用初始输入逐项核对暂存的相对路径和内容。若构建时短暂替换脚本或 PNG，实际使用了改动版本，即使随后恢复了源文件也应报 `source_changed`，待输入稳定再重试。不得覆盖现有输出，失败不得只留下游戏或只留下内容。测试应验证纠错后新路径可用。

<a id="checks"></a>
## 逐项验收范围

| 子项 | 交付与正常验证 | 最小反例与恢复 |
| --- | --- | --- |
| PLPAIR-01、02 | 各自比较原 C# 正文与 32 个 PNG。复制到仓外含中文和空格的目录，编译 Release。对照 MSBuild 与工具收集的业务源 | 在 `Scripts/` 内加嵌套文件，`Assets/` 内放无关脚本。前者应编入，后者排除。漏入口或 SDK 缺件应失败，补齐再编 |
| PLPAIR-03 | 复制工具、现有两个生成器和外置语言源，不带仓内游戏、样例或测试。改项目名后仍能检查和准备 | 跨版工具包、非法路径、大小写冲突、错误 PNG、同名占用或中途改源。保留原文件，清除原因后重试 |
| PLPAIR-04 | 对照旧 `cook_*` 和 `assemble.py`，两作 × 四目标 × 两档 × 两主题共 32 份内容。核对头、素材身份、交付摘要和组装源码，另验 Relay 的素材覆盖 | 调槽后兼容测试必须失败，复位后桥、预览和两个主题同时恢复。更换主题不得带入另一工程 |
| PLPAIR-05 | 正式 [Windows/Web SDK 工具](../../../tools/project_builder/build_desktop_sdk.py) 在移除 `games/`、`tests/`、`samples/` 的源树中可用。与[旧入口](../../../tests/library/platform/build_desktop_sdk.py)的 `--no-halo` 比同配置清单与文件 | 旧默认仍能带 Halo，正式工具在缺构建输入时明确报告，不从另一树补件。补齐后另起干净构建 |
| PLPAIR-06 | 两作仓外副本分别以同版 SDK 执行 Windows shipping 构建和验包。默认 [CPU 检查](../../../ci/library/verify_game.py) 兼顾星潮、星港和原有用例 | 收据错配、删除必要结果均应失败，恢复本包收据和完整输入后通过。包校验不证明窗口显示、更新或设备行为 |

验收记录按[证据格式](../data-model.md#evidence)逐项附上。首件继续验证设备、断点、独立安装、代码修改可见和脱源运行。两款游戏目前以 C# 直接绘制 PNG，后续的[机库、按钮改版与业务更新](game.md)不能凭本页通过。
