# 星潮活动徽章的慢写入与跨版本恢复

[恢复约定](../../../../specs/012-game/contracts/recovery.md) · [开发档与玩家档](../../flow/badge/README.md) · [A/B 规则](../fall_rules/README.md)

[随包 A](../../../../games/Starfall/Application/Badge/BadgeAccount.cs) 和 [后制 B](../../../../games/updates/Starfall/B/Application/Badge/BadgeAccount.cs) 只在新请求的门槛上有差异。一次申请先在独占写锁内编码各个版本的文档，暂存到五个不同的私有临时文件。允许这些独立文件的写入和强制刷盘同时进行，所有句柄关闭后才依次替换原件。总等待仍受最慢写入和有序替换影响。准备失败不得发布。进程突然退出可能留下临时文件，重启只读正式文件。

| 替换后切点 | 已持久化的事实 | 恢复判据 |
| --- | --- | --- |
| 1 | 客户端原号与当时的战果、门槛 | 独占读取到空账本后撤回未送达申请 |
| 2 | 账本收到同一请求，尚未裁决 | 按原号、原门槛裁决，不能按当前版本重新计算资格 |
| 3 | 余额与裁决一起发布 | 先核对账本，再补进度与凭据 |
| 4 | 客户端已记录进度 | 补齐最终凭据，不再入账 |
| 5 | 凭据完成 | 双查一致且没有新的反馈 |

## 复跑

Windows x64 使用 Python 3.11+ 与 .NET SDK 10.0.405。在仓库根运行。需要 E:/NovaP1-ScenePack/build01 这一批冻结原 A 的源文件或其同字节副本。校验器固定了该文件的摘要。选择全新的仓外输出，原件不改动。

~~~powershell
$dir = 'tests/play/desktop/badge_latency'
$original = 'E:/NovaP1-ScenePack/build01/Starfall-preview/work/game/Application/Badge/BadgeAccount.cs'
$net = 'C:/NovaRFFlowRun/private/dotnet.exe'
python -I -B -S -X utf8 -m unittest discover -s $dir -v
python -I -B -S -X utf8 "$dir/check.py" --original $original --dotnet $net --out E:/NovaFix90-badge/latency01
~~~

[驱动](check.py)在仓外副本的真实 Flush 前后和 File.Move 成功后加观测点，编译 [CPU 程序](Probe.cs)。保留原始编译源、构建日志、cases.jsonl、每次私有存档与 summary.json。不在游戏包或 SDK 中开启试验入口。

- 每个版本各一轮无额外等待与一轮每次刷盘前等 175 ms。记录从调用 Claim 至返回的耗时、并行峰值、刷盘数和替换顺序。两种情形均执行真实刷盘。未使用实际窗口，不能用这个结果签收 750 ms 画面判据。
- 修复 A 与 B 各在第 1 至 5 次刷盘前注入一次写入失败。要求其余任务均已完成、无遗留临时文件、原件仍为空档且结果待核对。
- 两版本分别用 6、7、8 颗，在五处替换后受控退出测试进程。独立复算三份正式文档及其校验和，再以不同版本启动新进程双查。A 中断转 B，B 中断退回原 A。这项验证不涵盖系统断电、真实玩家输入或主机热更流程。原游戏画面与账户回归仍按上方两份指南分别执行。
