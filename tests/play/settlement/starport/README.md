# 星港首次落稳的本地判据

本目录覆盖 [PLSTATE-03](../../../../specs/012-game/contracts/recovery.md) 的单局状态。按[独立操作表](scenarios.py)在 1080 × 1800 运行[原作星港](../../../../games/Starport/Scripts/Game.cs)的[可玩适配](../../view/starport/stage.py)。沿用[双会话回放](../../loop/port/README.md)的已安装预览库、交付库与轨迹判据。游戏、SDK 和玩家存档保持原样。该测试以 CPU 回执模拟提交和展示，没有接入发行规则、业务更新 B 或设备。

## 复跑

在仓库根使用 Windows x64、Python 3.11+ 和 .NET SDK 10.0.405。准备包含 `RuntimeSDK/`、星港两档会话及各自 `presentation/` 库和旁边 JSON 回执的 S3 候选目录。默认核对 candidate3 的 `runtime-sdk.json` 摘要，其他可信安装可用 `--runtime-pin` 传入另行确认的值。

~~~powershell
$net = (Get-Command dotnet.exe).Source
$kit = (Resolve-Path '../candidate3').Path
$out = Join-Path (Split-Path $PWD.Path) ('PortState-' + [guid]::NewGuid().ToString('N'))
python -I -B -S -X utf8 tests/play/settlement/starport/run.py --candidate $kit --dotnet $net --out $out
if ($LASTEXITCODE) { throw "查看 $out 下对应档位的日志与首个分歧" }
Get-Content -Raw -LiteralPath "$out/result.json" | ConvertFrom-Json
~~~

## 核对结果

[本地观察器](Session.cs)只在内存中保存本局状态。单帧只接受一个动作。更新成功而提交或展示失败时保留真实位置。首次落稳必须先离开过地面，再确认展示落地画面。同一帧中先收到的换语不能抵扣首次落稳后的操作。

已锁定时在地面切一次语言，若提交或展示失败，保留换语后的姿态和锁定状态。只有本实例的新帧确认展示对应姿态后才解除限制。挂起保留待确认状态，重开丢弃。未发生换语时只重绘不能解锁。补显示不重放原输入，也不自动起飞。

[回放程序](Program.cs)用同帧按下、释放操作两键。夹具在开局给定是否要求地面换语。询问遭拒时仍核对原画面上的右键，记录 `hit=2`、`denied=true`、`edges=0`、`clicked=0`。这是夹具拦截的请求，不能据此声称原游戏已接收点击后拒绝了起飞。再次允许后须发起新的输入。

[独立复核](facts.py)按十一局输入比对运动、喷焰、回执及状态变化。四个 100 毫秒下降步后仍余约 0.04 高度，扣除悬浮后离地约 1.68 像素。分别检验此时反向起飞、换语后再落稳、换语所在帧恰好触地。另测未提交、未展示、连续失败后补显示、挂起恢复和重开。重放旧事件时令旧帧号更大、前态完全相同，单独核对实例身份。

`events.json` 保存输入。两档的 `frames.jsonl` 保存前后状态、确认版本、点击和原始精灵命令。各自核对源快照或内容目录摘要后，其他字段逐帧全等。`result.json` 汇总实际源码、安装回执、关键高度和十四个改坏录制的反例。
