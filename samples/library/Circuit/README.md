# Circuit 电池工坊

把金色电池推上绿色插座。电池只能推，不能拉，也不能一次推两块。第一关向右走三步就能通电。第二关有两块电池，第三关有三块。全部接通后点右侧按钮进入下一关，第三关完成后可从头再玩。

- 在手机上点方向键、撤销和重置。Windows 和 Web 还可用方向键或 WASD 移动，Z 撤销最近的操作（最多 256 步），R 重置本关，Enter 过关或重玩。
- [Puzzle.cs](Puzzle.cs) 维护 9×7 地形、人物、电池身份和历史。[Controls.cs](Controls.cs) 按输入边沿顺序合并按键和 UI 点击。[Game.cs](Game.cs) 在 960×540 设计坐标中绘制。电池从未通电变为通电时产生五个粒子，保持通电不会重播。
- [纹理表](../CircuitArt/textures.json) 的顺序对应游戏中的槽位。图已随源码提供。要重新出图，可在 Windows PowerShell 中用 `Add-Type -Path samples/library/CircuitArt/CircuitArt.cs -ReferencedAssemblies System.Drawing` 编译[绘图源](../CircuitArt/CircuitArt.cs)，再对新的仓外目录调用 `[CircuitArt]::Run($folder)`。

## 用单个资源包构建

在项目根按 [Windows 入门](../../../docs/engineering/LIB_GAMEPLAY.md) 第 1 节准备不带 Halo 的 SDK。用下面的命令代替第 2 节。

```powershell
$pair = "$run/content/windows/shipping"
$game = "$run/game"
python -I -B -S samples/library/cook_game.py --manifest samples/library/CircuitArt/textures.json --target windows --profile shipping --out "$run/content" --jobs 2
if ($LASTEXITCODE) { throw '资源生成失败' }
$pins = Get-Content -Raw "$pair/pins.json" | ConvertFrom-Json
python -B tests/library/circuit/assemble.py --header "$run/content/project.h" --language "$sdk/language/share/NovaLanguage" --out $game
if ($LASTEXITCODE) { throw '源码组装失败' }
```

执行入门第 3 节的第一个代码块导出工具包。在同一个 PowerShell 窗口中构建，不传备用版本或预览图。

```powershell
$package = "$run/circuit"
python -B $driver build --kit-pin $kitPin --profile shipping --language managed --project $game --base "$pair/p" --base-pin $pins.p --dotnet $dotnet --out $package --jobs 4
if ($LASTEXITCODE) { throw '游戏构建失败' }
```

按构建返回的回执摘要验包，从 `$package/app` 启动 NovaGame.exe。每次重编使用新的输出目录。自动化验证见 [托管游戏回归](../../../ci/library/verify_game.py) 的 `--suite circuit`、[Windows 实机](../../../tests/library/circuit/windows.py) 和 [Web 实机](../../../tests/library/circuit/web.cjs)。后两项按独立棋盘模型核对画面，分别运行默认指针模式和 `--keyboard`。Windows 测试期间请保持游戏在前台且无遮挡。
