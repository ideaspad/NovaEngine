# Orbit 双玩法回归

[Game.cs](Game.cs) 把 [Relay](../../../probes/new-game/relay.das) 和 [Gate](../../../probes/combined/game.das) 的整数规则移到新 LIB。旧脚本按拍号计算，本示例选用每拍 200 毫秒。点菜单左侧进入 Relay，两次点击需落在不同拍上且相隔最多三拍，每对 25 分，48 拍内达到 50 分即胜。点右侧进入 Gate，每击前进 16，得 10 分，120 拍内从 360 到 424 即胜。上方显示分数与进度。局中右上角或结算后的 MENU 可切换玩法。

在 [Starfall 指南](../../../docs/engineering/LIB_GAMEPLAY.md)完成第 1 步后，用以下命令替代第 2 步。脚本复用 Starfall 素材，覆盖六张图，再烘焙独立的两套内容。然后继续指南第 3 步。

```powershell
$game = "$run/orbit"
python -B tests/library/relay/assemble.py --language "$sdk/language/share/NovaLanguage" --out $game
if ($LASTEXITCODE) { throw 'Orbit 组装失败' }
$pair = "$game-content/windows/shipping"
$pins = Get-Content -Raw "$pair/pins.json" | ConvertFrom-Json
python -B tests/library/relay/model/run.py --out "$run/orbit-model" --dotnet $net
```

[规则测试](../../../tests/library/relay/model/run.py)读取两个旧函数的语句，转换循环和语句结束符后与 C# 的 Round 逐拍比较。该测试不启动旧虚拟机。[Windows 回归](../../../tests/library/relay/windows.py)按顺序接收包目录、回执 SHA-256、仓外新日志路径。实测期间保持窗口可见，脚本会检查两个模式的胜败、数码分数、超时、重开和输入回执。
