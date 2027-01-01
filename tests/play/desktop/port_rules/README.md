# 星港先落稳再换语

[恢复契约](../../../../specs/012-game/contracts/recovery.md) · [末段下降](../../../../specs/012-game/contracts/game.md#descent) · [安装基线](../../../../specs/012-game/evidence/TASK-012-12.md) · [原游戏](../../../../games/Starport/Application/README.md)

PLROUND-02 的业务 B 只替换 [Game.cs](../../../../games/updates/Starport/B/Application/Game/Game.cs) 与 [Controls.cs](../../../../games/updates/Starport/B/Application/Game/Controls.cs)。两件文件在更新目录中保留相对游戏根的路径。构建时把它们放入仓外游戏副本，同目录的其余文件继续用封存 A 的输入。原工程、窗口程序、图像、场景和业务声明均保留。两版各有单独的业务程序集。

## 玩家会看到什么

从英文地面直接升空，等升到最高处再降落。下降时右键已显示 LAUNCH，仍可按它反向。此时切换语言只改变文字。等第一次落稳后按升空，B 的火箭留在地面，左键上方出现 SWITCH 或“切换”。此时点左键。新语言成功显示后，再点右键才能起飞。第二次降落后可以直接起飞。关闭并重开游戏，首飞和首次落地规则从头开始。

落稳以升空后高度参数首次归零且该帧已展示为准。落稳前按下的按钮在落稳时失效。受理地面换语后保留这次更新和绘制命令，等本实例收到对应的新展示回执。未展示时不接受下一次更新，恢复显示无需补点，也不会重放被拒的起飞。开发档拒绝起飞的原因是 `ground_switch_required`，请求号为空，`launched` 保持零。

## 从仓库根复跑

在已核验四档封存及原安装的 Windows x64 上使用 .NET SDK 10.0.405 和 Python 3.11+。`--preview` 和 `--pack` 各接收原安装目录、原构建记录和单独留存的记录摘要。安装目录须直接包含 Starport.exe。`--out` 必须指向新的仓外目录，不能放进源工程。

`--source` 默认读取仓库里的 `games/Starport`。若新检出改变了换行，指定封存 A 的完整 `work/game` 目录，其中应有 `nova.project.json`、`Scripts/`、`Assets/` 和 `Application/`。核对两档 `build.json` 中的每个原始输入，包括随后会被 B 覆盖的文件。换行、缺件或其他摘要差异都会中止，程序不会从另一棵源树补件。以下示例选用本批开发档封存的源目录。

~~~powershell
$build = 'E:/NovaS4-1dc/Final02'
$installed = 'C:/NovaS4-1dc'
$net = 'C:/NovaRFFlowRun/private/dotnet.exe'
$preview = 'ff64966f535053ceb4e3017513d83f1cec98a75ce2658811d27b6a7ca2b4b7a2'
$pack = 'ace6b03bf365daaf3498f6464bda34252138edf969e782766d218c3f3cdcfe26'
$out = Join-Path (Split-Path $PWD.Path) ('StarportRules-' + [guid]::NewGuid().ToString('N'))
python -I -B -S -X utf8 tests/play/desktop/port_rules/run.py --dotnet $net --out $out --source "$build/Starport-preview/work/game" --preview "$installed/Install02Dev/Starport" "$build/Starport-preview/build.json" $preview --pack "$installed/Install02Pack/Starport" "$build/Starport-pack/build.json" $pack
if ($LASTEXITCODE) { throw '星港业务回归失败，请保留输出并核对首次差异' }
Get-Content -Raw -LiteralPath "$out/result.json" | ConvertFrom-Json
~~~

[复跑程序](run.py)先核对安装清单和已封存的业务源字节。源文件换行变化也会改变原始摘要。原版取安装中的 DLL，新版只在仓外编译业务。每版在独立进程加载，复用原来的程序集和内容。切勿向安装目录复制测试程序。交换开发和玩家安装，或单独改错一个构建记录摘要，检查都应报错。恢复原输入后用新目录重跑。

[操作检查](Program.cs)在五种视口发送按下和松开，核对落稳前还剩 0.04 高度参数时的反向、换语和离地距离。另测同帧换语和落稳、跨帧按下失效、未确认展示与重试、单次解锁、双实例迟交和重新启动。开发档另读拒绝原因。玩家档沿用原有接口。两档各自记录 A 的 145 帧与 B 的 380 帧，比较相同版本两档的逐场次绘制命令摘要。

此项只验证 CPU 入口、绘制命令和回执顺序。它不使用签发文件，不会暂存或安装更新。实际窗口展示失败、设备暂停恢复、业务签发、冷启选择和离线恢复按各自的实测另验。
