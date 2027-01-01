# 两款游戏的本地业务验收

[TEST-012-10](../../../specs/012-game/evidence/TASK-012-10.md) · [状态与中断约定](../../../specs/012-game/contracts/recovery.md) · [原作操作表](../../../specs/012-game/contracts/game.md) · [窗口候选](../view/desktop/README.md)

这些测试使用临时虚构账户和独立文件。门槛和限制取自验收输入。它们不改变游戏脚本、SDK、试玩包和已有玩家进度。始终在仓外空目录运行，禁接真实账户或外部结算服务。

| 测试 | 怎样得到事实 | 故意制造的失败 |
| --- | --- | --- |
| [星潮账本](starfall/README.md) | 每份目录仅对应一个应用、玩家和活动组合。凭据、进度与模拟收件箱分开，按请求号读回原决定 | 回退旧凭据时进度已领。离线显示待核对，在线查询只恢复凭据，禁止重发和重放星光 |
| [星潮飞行](flight/README.md) | 通过换道、每次 10 毫秒的原版模拟取得终局。进程退出后按请求逐项读独立账本 | 严格门槛拒绝后给出错误的成功反馈。虽能画出 12 颗星光，实际余额仍为零。反向禁用效果不阻止入账 |
| [进程强停](faults/README.md) | 子进程在指定切点报告并阻塞。父进程仅中止自己启动的测试子进程，用相同目录新开工作进程 | 写凭据、发送、结算、保存、确认的前后，以及旧请求号、进度回退、损坏原件和迟到回包 |
| [星港落稳](starport/README.md) | 对照两档在当前实例确认显示的高度与语言。先离开地面，着地且展示成功才算首降 | 末段或着地当帧切换不解锁，已受理的地面切换要等同一状态补显成功才解锁。解锁后仍需下一次按键 |

## 复跑

从仓库根执行，先按[安装复验](../loop/install/README.md)和[桌面构建](../view/desktop/README.md)准备原版同批输入。以下是本机交接路径。新构建请改为验过摘要的对应路径。前置输入齐全后，以下命令无须桌面独占或网络。

~~~powershell
$net = 'C:/NovaRFFlowRun/private/dotnet.exe'
$matrix = 'E:/NovaS3-typefactory-check/candidate3'
$play = 'E:/NovaS3-1dc/host08'
$out = 'E:/NovaState-' + [guid]::NewGuid().ToString('N')
$t = 'tests/play/settlement'
python -I -B -S -X utf8 "$t/flight/run.py" --dotnet $net --host $play --out "$out/flight"
if ($LASTEXITCODE) {throw 'flight'}
python -I -B -S -X utf8 "$t/faults/run.py" --dotnet $net --out "$out/faults"
if ($LASTEXITCODE) {throw 'faults'}
python -I -B -S -X utf8 "$t/starport/run.py" --dotnet $net --candidate $matrix --out "$out/port"
if ($LASTEXITCODE) {throw 'port'}
~~~

逐档复核 `flight/report.json` 的实际战果与 `flight/accounts.json` 的磁盘数据。`faults/result.json` 列出每个切点、发送和查询次数、请求历史及步骤摘要。检查各步骤原件，重点核对已到账、进度未写的情况。`port/result.json` 汇总预览与导出两档的真实姿态、显示回执与本地判据。

模拟收件箱通过本地独占写者确认未送达。真实远端若无明确结果，只能等待补查。受控进程强停的结果不能外推到系统断电、网络、业务版本选择、正式账户或设备。原始窗口结果另见[运行记录](../../../docs/engineering/PLAY_RUNTIME.md)。
