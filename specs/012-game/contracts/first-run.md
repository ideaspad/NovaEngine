# 用一份 SDK 交付《星潮》和《星港》

[实施计划](../plan.md) · [随仓游戏](../../../games/README.md) · [安装契约](install.md) · [玩法判据](game.md) · [交接记录](../data-model.md) · [双游戏实测记录](../evidence/TASK-012-04.md)

**首件要看两个独立运行的玩家程序。** 接收者先把原作分别复制到仓外，原样复跑，再给每款游戏加一份会被调用的 C# 源文件，最后离开开发环境验包。两款游戏各有源码、素材、输出和记录，共用同一版 SDK。游戏团队可直接打开安装中的 [README](../../../sdk/packaging/GUIDE.md)。维护安装或复跑自动化时见[Windows SDK 指南](../../../docs/engineering/PLAY_SDK.md)。

**S2 同机进度**　[原作](../evidence/TASK-012-01.md)、[同版安装](../evidence/TASK-012-02.md)与 PLFIRST-01、02 已通过。原作和试改发行包均完成故障注入、恢复、真实操作和开发控制拒绝。[04](../evidence/TASK-012-04.md)保留失败及重试。PLFIRST-03 仍需把复验包交到第二台离线 Windows x64 主机。

[场景编辑实测](../evidence/TASK-012-05.md)与本卡按两个入口记录。星潮机库调速和星港中文按钮改宽使用独立场景工程和 D3D12 测试窗口。此卡仍要求完整游戏能从玩家入口独立运行。

## 仓内维护者开工时查什么

在引擎仓库根执行。看板列出前置和占用，写入前还要按[登记示例](../../010-library/contracts/dispatch.md)和[协作规范](../../../docs/engineering/COLLABORATION.md)登记路径、仓外目录与设备。

~~~powershell
git rev-parse --show-toplevel
git rev-parse HEAD
git status --short --untracked-files=all -- .
git diff -- .
git diff --cached -- .
python -B scripts/agent_claims.py list --legacy
python -B scripts/board.py --phase PLAY
~~~

## 仓库侧先验两份副本

从同一版本的干净游戏目录开始。确认系统临时目录在仓库外，工具缓存也按任务隔离。以下 PowerShell 在仓库根运行。每个新根都含空格和中文，准备失败时保留现场，修复后换新目录重试。

~~~powershell
$ErrorActionPreference = 'Stop'
$run = Join-Path ([IO.Path]::GetTempPath()) ("双游戏 交接 " + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path $run | Out-Null
foreach ($name in 'Starfall', 'Starport') {
    $project = Join-Path $run "$name 工作副本"
    $output = Join-Path $run "$name 准备结果"
    Copy-Item -LiteralPath "games/$name" -Destination $project -Recurse
    python -B tools/project_builder/nova_game.py inspect --project $project
    if ($LASTEXITCODE) { throw "$name 工程检查失败" }
    python -B tools/project_builder/nova_game.py prepare --project $project --target windows --profile shipping --out $output
    if ($LASTEXITCODE) { throw "$name 工程准备失败" }
}
$run
~~~

核对每份 `nova.project.json`、`.csproj` 与检查结果。入口均为 `Scripts/Game.cs`，星潮为横屏，星港为竖屏。每个输出目录应有组装后的 `game/`、`content/project.h` 和 `content/windows/shipping/` 下的两套资源与摘要。制图工具不得进入玩家源码。

本段使用仓库工具和默认语言源，`shipping` 只指定资源档位。继续构建时，按[开发指南](../../../docs/engineering/LIB_GAMEPLAY.md)先导出同版平台工具包。给 `prepare` 指定 `--kit` 和 `--kit-pin`，换新输出目录。用返回的 `result.kitPin` 分别构建并验包。仓库侧结果与下述独立安装验收分开存证。

## 谁先交什么

| 交付方 | 首件输入 | 退回条件 |
| --- | --- | --- |
| PLTREE、PLPAIR | 两个可搬迁的项目根、公开工程命令、目录依赖与迁移前后的对照 | 依赖样例或测试目录、按游戏名选择源码、修改输出副本才能生效 |
| PLCASE | 两款游戏分别封存的原版输入、可见结果、源码与素材版本、许可和失败记录 | 只能读取游戏内部状态判分，或用一款游戏的记录替另一款交证 |
| PLKIT | 同版公开安装物、随包说明、工具版本与校验信息，含调试、导出和独立原生入口 | 换安装位置即失败，缺件时从原仓、私有包源或另一套 SDK 补齐 |

## 交给第一位接收者的操作卡

以下是 PLFIRST 的独立验收目标。接收者未参与实现，在干净 Windows x64 与 D3D12 环境中只拿到上述交付物和列明的外部工具。断开引擎源码、内部服务与私有包源，换安装前缀，分别从原作建立两个新的项目根。全程按随包说明操作。

1. **PLFIRST-01　原样复跑。** 命令行、IDE 和 Agent 查到同一应用入口和业务源码。在两份 `Scripts/Game.cs` 分别命中断点。星潮由玩家换道、暂停、继续、结算和重玩。星港切换中文、升空、空中切回英文、降落并再次升空。按[独立输入表](game.md)留存各自的实际画面与操作顺序。
2. **PLFIRST-02　让新源码真的生效。** 从已复跑的原作各开一份副本。每次只改一个副本，在 `Scripts/Features/` 加入 C# 文件并从现有逻辑调用。星潮可在 `Hud.cs` 只改标题页强调色，核对暂停页颜色不变。星港可在 `Game.cs` 把完全起飞后的提升量从屏高的 20% 改为 18%，保留原地面位置和悬浮。核对 IDE、组装结果和实际编译包含新增文件，命中新增代码断点。保留调用但移走新增文件，干净编译必须失败。恢复后换输出目录重建，复验变化及未改范围，另一款游戏保持原样。
3. **PLFIRST-03　脱离开发环境。** 分别导出，按各自回执校验玩家包。把两份完整玩家包单独交给没有 SDK、工程源码、开发缓存与调试器的离线环境。逐款从正式入口冷启，复验改动与原操作。另用损坏内容和缺业务模块的副本检验拒绝，完好包仍可重开。核查发行物无法接入开发控制，另用同版 SDK 复核无托管运行时的[原生入口](../../010-library/contracts/sdk.md)。

每款游戏单列运行号、机器、源差异、安装与制品摘要、实际输入、首次失败、人工协助与恢复后的下一次操作。由另一人按[证据格式](../data-model.md)独立复跑。若只能靠原作者补文件、替换 DLL 或修改引擎才能启动，保留首次错误并退回生产者。

[机库三架飞船的放置与调参](edit.md)由 PLEDIT 另验。PLTYPE 可并行验证项目声明。后续的[陌生团队与独立原创](pilot.md)、[分端实测](targets.md)仍需各自取证。
