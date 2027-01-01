# Starfall 星潮

点 LAUNCH 起飞。飞船自动射击，点左右半屏换道。护盾挡住第一次伤害，之后每次碰撞损失一条命。初始有三条命。避开陨石和无人机，坚持 25 秒并收集至少 6 颗水晶获胜。右上角可以暂停，结算后点 PLAY AGAIN 重玩。

## 用独立的 Windows SDK 运行

将 `Starfall/` 与 `NovaSDK/` 解压到同一目录。按 `NovaSDK/README.md` 第 1 节核对安装摘要、.NET 10 和 x64 开发者终端。只使用这款游戏时将手册中的 `$games` 设为 `@('Starfall')`。无需取得引擎仓库或另一款游戏。以下命令从上述两个目录的共同上级运行。

~~~powershell
$nova = '.\NovaSDK\nova.py'
$project = (Resolve-Path '.\Starfall').Path
python -B $nova inspect --project $project
if ($LASTEXITCODE) { throw '工程检查失败' }
$out = Join-Path $PWD ('Starfall-dev-' + [guid]::NewGuid().ToString('N'))
$json = python -B $nova build --project $project --profile development --dotnet (Get-Command dotnet.exe).Source --out $out
if ($LASTEXITCODE) { throw ($json -join "`n") }
$build = ($json | ConvertFrom-Json).result
python -B $nova run --package $build.package --pin $build.receipt
~~~

横屏窗口默认 640 × 360，游戏设计尺寸为 960 × 540。在 `Scripts/Game.cs:13` 调试入口。要创建工作区、试改业务、调试或导出玩家包，继续按随包手册操作。下文涉及引擎仓库的链接和命令供仓内开发使用。

## 在引擎仓库内启动

按 [Windows 开发指南](../../docs/engineering/LIB_GAMEPLAY.md) 第 1 至 3 节运行，保留默认工程 `games/Starfall`。在仓库根目录只需检查入口时运行下列命令。

```powershell
python -B tools/project_builder/nova_game.py inspect --project games/Starfall
```

[工程清单](nova.project.json) 指定横屏和纹理槽位。[Starfall.csproj](Starfall.csproj) 随 `Scripts/` 递归收集游戏代码，编辑源文件后重新执行指南第 2 节的准备步骤和第 3 节的编译步骤。

| 想修改的行为 | 从这里开始 |
| --- | --- |
| 开始、暂停、继续、结算、重新开局 | [Scripts/Game.cs](Scripts/Game.cs) |
| 换道、碰撞、护盾、水晶和胜负 | [Scripts/Simulation.cs](Scripts/Simulation.cs) |
| 飞船、障碍物、射击与特效 | [Scripts/Flight.cs](Scripts/Flight.cs) |
| 按钮、界面缩放与输入优先级 | [Scripts/Hud.cs](Scripts/Hud.cs) |

## 检查玩法

每秒 100 个逻辑步，共 8 波。首波水晶在左，此后每波换边。每 3 秒一波，按波开始时的左右选择核对结果，L 代表左，R 代表右。

| 逐波输入 | 水晶数 | 25 秒时结果 |
| --- | ---: | --- |
| `LRLRLRLR` | 8 | 胜 |
| `LRLRLRLL` | 7 | 胜 |
| `LRLRLRRL` | 6 | 胜 |
| `LRLRLLRL` | 5 | 负 |

以上是固定选道的对照。途中换道可能避开两侧而漏掉水晶。水晶数量与含击杀奖励的总分分开核对。改规则或美术后，复跑[规则测试](../../tests/library/starfall/model/run.py)，再按目标核对 [Windows](../../tests/library/starfall/windows.py) 或 [Web](../../tests/library/starfall/web.cjs) 上的实际输入和画面，同步检查自动玩家和截图采样依据。

## 重绘素材

构建直接读取 [Assets](Assets/) 中两套各 16 张 PNG。要重新绘制，在 Windows PowerShell 5.1 的仓库根目录执行下列代码，将结果写到仓外。字体和光栅化环境会影响图像字节。制图程序不参加游戏编译。

```powershell
Add-Type -Path (Resolve-Path games/Starfall/Assets/StarArt.cs).Path -ReferencedAssemblies System.Drawing
[StarArt]::Run((Join-Path $env:TEMP ("Starfall-" + [guid]::NewGuid().ToString('N'))))
```
