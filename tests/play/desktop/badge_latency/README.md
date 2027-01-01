# 星潮活动徽章的慢写入与跨版本恢复

[恢复约定](../../../../specs/012-game/contracts/recovery.md) · [开发档与玩家档](../../flow/badge/README.md) · [A/B 规则](../fall_rules/README.md)

[随包 A](../../../../games/Starfall/Application/Badge/BadgeAccount.cs) 和 [后制 B](../../../../games/updates/Starfall/B/Application/Badge/BadgeAccount.cs) 只在新请求的门槛上有差异。一次申请对应下表五个有序替换。所有临时文件分别强制刷盘。正式发布始终在独占写锁内，准备失败不得发布。进程突然退出可能留下临时文件，重启只读正式文件。

## 实时慢盘路径的影响与迁移

最后一波穿越后，实时玩家可用上次已核实的账本和当前水晶数，后台试写五份一次性的私有临时文件。未点击的胜局也可能产生临时写入。这些文件不占用资格，不改变三份正式记录，查账与重启均忽略。取消本局时回收临时文件，退出时等任务结束。受控步进保留原路径。

只有胜利后玩家实际释放领取按钮才允许提交。获取写锁、重读正式记录并按实际战果重新编码后，逐项核对候选所属账号实例、水晶数、目标、顺序与文件字节。缺失、失败或过时就丢弃并准备新文件。发布开始后若中断，只走原待核对和恢复流程。正式格式、版本门槛、反馈条件和五个切点均不变。无须迁移存档，两个版本均须用新源码重建。慢盘可能仍在准备中，不能预先显示已领。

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
