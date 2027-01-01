# Windows 双游戏同批更新与故障复验

[PLROUND-02](../../../../specs/012-game/work.md) · [恢复契约](../../../../specs/012-game/contracts/recovery.md) · [四档交叉复核](../cross/README.md)

在仓库根用 Windows x64、Python 3.11+ 执行。交接人应独立提供 `public.json` 和该文件的 SHA-256。先核实交接单中 .NET 10.0.16 和预建 Nova.Issuer.dll 的绝对路径与来源。脚本会实际调用这两项工具。输入还需同目录的 `matrix.json`、故障试验的 `recovery.json`、交接单指定的封存收据及各档只读原件。不需要签发材料。

脚本按交接单摘要读入数据，核对封存时刻、SDK、公钥、宿主和业务摘要，沿用原驱动、原判据和原始报告。四条路线按下表选择。

| 路线 | 交接档 | 对应实测 |
| --- | --- | --- |
| `fall_pack` | 星潮 pack | [玩家包战斗、领取和重启](../fall_pack/README.md) |
| `fall_play` | 星潮 preview | [开发档更新、门槛和重试](../fall_play/README.md) |
| `port_pack` | 星港 pack | [玩家包换语、落稳和再飞](../port_pack/README.md) |
| `port_play` | 星港 preview | [开发档更新和重启](../port_play/README.md) |

## 预检

以下 `$public`、`$pin` 从独立交接获取，`$base` 是已预约的仓外根目录。每次给 `--out` 分配不存在的新路径。失败输出也要保留。

~~~powershell
$suite = 'tests/play/desktop/updated_routes'
$pub = @('--public', $public, '--pin', $pin)
python -I -B -S -X utf8 -m unittest discover -s $suite -p 'test_*.py' -v
foreach ($route in 'fall_pack','fall_play','port_pack','port_play') {
    python -I -B -S -X utf8 "$suite/run.py" prepare $route @pub --out "$base/pre-$route"
    if ($LASTEXITCODE) { throw $route }
}
foreach ($game in 'Starfall','Starport') {
    python -I -B -S -X utf8 "$suite/recover.py" prepare $game @pub --out "$base/pre-$game"
    if ($LASTEXITCODE) { throw $game }
}
~~~

`prepare` 只做 CPU 预检。玩法路线在空用户目录真实暂存 B 并回读日志。故障路线使用原预检，附上另一游戏开发档 B 和同游戏的独立 C。预检不产生实窗记录，不能用于签发故障后的修正版 D。

## 现场操作与回读

先独占 Windows 桌面与 GPU，再一次运行一条命令。保持桌面无遮挡，玩家包运行时避免外部输入。开发档采用浮动录制，玩家档允许采集器在首次操作前最小化并恢复自己的游戏窗口。把 `$route` 设为表中一项，`$game` 依次取 `Starport`、`Starfall`。每项成功后单独保管原报告的摘要。脚本将摘要写入标准错误的 `capture` 行，再用原工具独立回读并核对摘要和结果。末行 JSON 的 `result` 是原工具回读结果。

~~~powershell
python -I -B -S -X utf8 "$suite/run.py" live $route @pub --exclusive-desktop --out "$base/$route"
if ($LASTEXITCODE) { throw $route }
python -I -B -S -X utf8 "$suite/recover.py" live $game @pub --exclusive-desktop --out "$base/fault-$game"
if ($LASTEXITCODE) { throw $game }
~~~

两款开发档先完成[故障试验](../recovery/README.md)。星潮还要用刚保管的 `$fallFaultPin` 执行未领取路线。该路线和后续修复使用与原故障档相同的卷。

~~~powershell
python -I -B -S -X utf8 "$suite/recover.py" unclaimed Starfall @pub --exclusive-desktop --out "$base/unclaimed" --recovery "$base/fault-Starfall" --recovery-pin $fallFaultPin
if ($LASTEXITCODE) { throw 'unclaimed' }
~~~

将实际故障与未领取报告交给签发人。按[修复试验](../repaired/README.md)获取对应的 `$candidateD` 目录、独立的 D 清单摘要 `$dPin`。按游戏选择故障报告摘要 `$faultPin`，星潮另取 `$unclaimedPin`。两款分别执行。

~~~powershell
$extra = @()
if ($game -eq 'Starfall') {
    $extra = @('--unclaimed', "$base/unclaimed", '--unclaimed-pin', $unclaimedPin)
}
python -I -B -S -X utf8 "$suite/recover.py" repair $game @pub --exclusive-desktop --out "$base/repair-$game" --recovery "$base/fault-$game" --recovery-pin $faultPin --candidate-d $candidateD --candidate-d-pin $dPin @extra
if ($LASTEXITCODE) { throw $game }
~~~

如仍有 A、B 和公开交接单，可把路线报告中所有输入摘要与交接原件再次匹配，随后调用原工具回读。下列 `$reportPin` 必须取自该路线独立保管的报告摘要。

~~~powershell
python -I -B -S -X utf8 "$suite/run.py" verify $route @pub --out "$base/$route" --report-pin $reportPin
~~~

仅有报告目录与摘要时按上表对应原工具的 `--verify` 命令回读。现场命令不涉及网卡和外部机器。本机结果不能证明物理断网或跨机交付。
