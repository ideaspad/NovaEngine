# Starfall 星潮

点 LAUNCH 起飞，点击左右半屏换道。飞船自动射击，接住蓝色水晶，避开陨石与无人机。初始护盾可挡一次伤害，三条命耗尽就会失败。坚持 25 秒并收集至少 6 颗水晶获胜。右上角可暂停，结算后点 PLAY AGAIN 重玩。

从[完整构建指南](../../../docs/engineering/LIB_GAMEPLAY.md)开始。图像位于 [StarfallArt](../StarfallArt/)，两套主题各 16 张。构建直接读取 PNG。要重新绘制，在 Windows PowerShell 5.1 的仓库根目录运行以下两行。字体和光栅化环境可能影响字节结果。

```powershell
Add-Type -Path (Resolve-Path samples/library/StarfallArt/StarArt.cs).Path -ReferencedAssemblies System.Drawing
[StarArt]::Run((Join-Path $env:TEMP ("Starfall-" + [guid]::NewGuid().ToString('N'))))
```

[规则层](Simulation.cs)按百分之一秒推进。改目标或刷新节奏后运行[规则回归](../../../tests/library/starfall/model/run.py)。[场景绘制](Flight.cs)使用持续的对象身份与瞬态粒子。[界面](Hud.cs)优先消费按钮输入，[入口](Game.cs)负责窗口缩放、切换状态与本局重置。另有 [Windows](../../../tests/library/starfall/windows.py) 和 [Web](../../../tests/library/starfall/web.cjs) 实际输入及画面测试。改规则或美术时，需同步检查自动玩家与采样依据。
