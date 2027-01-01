# Windows 开发档故障后的独立修正版

[PLROUND-02](../../../../specs/012-game/work.md) · [冷启和恢复](../../../../specs/012-game/contracts/recovery.md) · [前置故障](../recovery/README.md) · [星潮操作](../fall_play/README.md) · [星港操作](../port_play/README.md)

本次实测延续两款游戏已隔离失败候选的用户目录。宿主、安装 A、预建签发工具和公钥保持原样，修正版 D 沿用 B 的玩法。每次实测前独占 Windows-GPU。预检报告、合成日志和旧版素材均不能充当前置实窗记录。

## 先留存同一批故障

按[故障驱动](../recovery/README.md)分别运行两款开发档，完成实际启动并独立保管报告摘要。下列 $recovery、$recoveryPin 是本游戏已通过的实测目录和对应摘要。$app、$dotnet、$issuer 取自该批交接。所有新目录须在仓外、互相独立且事前不存在，故障档和本轮输出使用同一卷。保留原始故障录制。

星潮在 B 未确认后回到 A 的实玩已领到徽章。追加下列独立用户档，让未确认 B 退回 A 后只观察机库、未发奖，保留 D 的首次实领机会。星港跳过此步。

~~~powershell
$trial = 'tests/play/desktop/repaired'
$common = @('--app',$app,'--dotnet',$dotnet,'--issuer',$issuer,
            '--recovery',$recovery,'--recovery-pin',$recoveryPin)
python -I -B -S -X utf8 "$trial/unclaimed.py" @common --out $unclaimed
if ($LASTEXITCODE) { throw 'No unclaimed profile' }
~~~

由独立签发者在取得两款游戏故障报告及星潮未领档摘要后构建并签发各自 D。交接候选三文件目录 $candidateD 和清单原字节摘要 $dPin。签发次序另由交接记录核实。驱动核验旧报告、基线、公钥、签名和模块摘要，拒用 A、B、C 的程序集冒充 D。

## 再向故障档交付 D

下列命令每作运行一次。先按该作填写 $common。星潮的 $unclaimedPin 取上一步报告摘要。

~~~powershell
$extra = @()
if (Test-Path (Join-Path $app 'Starfall.exe')) {
    $extra = @('--unclaimed',$unclaimed,'--unclaimed-pin',$unclaimedPin)
}
python -I -B -S -X utf8 "$trial/run.py" @common @extra --candidate-d $candidateD --d-pin $dPin --out $out
if ($LASTEXITCODE) { throw 'Correction failed' }
~~~

驱动在操作前备份并比对旧用户目录，随后直接使用原专用试验档。不要使用日常用户存档。遇到失败须保留原始目录，重新准备对应前置档，不要原地重试或清档。

| 前置档 | 确认 D 后的选择 | 星潮实玩 |
| --- | --- | --- |
| denied-confirm | 第 6 代，当前 D，无上一版，B 仍隔离 | A 六颗已领，D 八颗不得重发 |
| later-write | 第 8 代，当前 D，上一版 B，C 仍隔离 | B 六颗曾拒绝，D 八颗以新号领一次，此后不重发 |
| no-credit | 第 6 代，当前 D，无上一版，B 仍隔离 | A 尚未领，D 八颗领取一次，此后不重发 |

每档暂存后移开候选来源，核对第一个 D 实例的尝试号、有效呈现和确认回执，再冷启 D，重交已隔离的候选仍须被拒。星港 D 每次从新局验证首次落稳后直升被拒、地面换语不自动起飞、再点升空成功。两作在 later-write 档内再暂移已确认的 D 模块，须回到 B 实玩。移开 B 模块后须回到随包 A 实玩。原槽文件复原，再启仍为 A，并保留 C、D、B 的隔离顺序。临时移开的文件只来自本次私有用户槽。

## 仅读取录制

实跑末行给出报告摘要 $pin。分别保管两作报告和每次试验的原文件。在仓库根复核无需再占用窗口或签发工具。

~~~powershell
python -I -B -S -X utf8 "$trial/run.py" --out $out --verify $pin
if ($LASTEXITCODE) { throw 'Correction replay failed' }
python -I -B -S -X utf8 "$trial/unclaimed.py" --out $unclaimed --verify $unclaimedPin
if ($LASTEXITCODE) { throw 'Unclaimed replay failed' }
python -I -B -S -X utf8 -m unittest discover -s tests/play/desktop/repaired -p 'test_*.py'
~~~

复核使用本次封存的旧报告、原故障检查点和用户备份，另按前置驱动回读旧批次完整录制。正式帧由各自操作驱动独立重算。离源结论限于移开交付目录和本机进程端点观测。物理断网、断电、Web、其他设备和玩家档均须另验。
