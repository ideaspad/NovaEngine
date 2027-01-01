# 星潮战果与模拟账本

[PLSTATE-01](../../../../specs/012-game/contracts/recovery.md) 使用本地虚构账户。水晶门槛是测试参数，未安装或切换业务版本。每次运行只写独立夹具目录，不接触真实账户与玩家存档。强停与离线恢复矩阵由相邻的 faults 用例负责。

在仓库根用 Python 3.11+、.NET 10 和现有 S3 候选运行，输出指定新的仓外目录。

~~~powershell
python -I -B -S -X utf8 tests/play/settlement/flight/run.py --host E:/NovaS3-1dc/host08 --dotnet C:/NovaRFFlowRun/private/dotnet.exe --out E:/NovaS3-State-Hangar/flight3
~~~

[运行器](run.py)先用[独立操作表](../../acceptance/starfall/routes.py)生成 routes.json。[战斗](Flight.cs)每 10 毫秒推进一次[原版模拟](../../../../games/Starfall/Scripts/Simulation.cs)，只在指定步调用 Select 换道。每次交会核对位置、水晶、生命、护盾，终局再核对胜负和时间。只有获胜才将实际胜负和水晶数交给[本地客户端](../starfall/StarfallClaims.cs)。击杀分不参与资格判断。

在 [Program.cs](Program.cs) 中，每组新资格都从空目录开始，同资格跨局只重开原目录。用独立账本核对每次操作前后余额、请求数及已决数。report.json 的 cases 记录 21 次正常或对照尝试，lost 另列结算后丢失回包、离线待核对、重新查询原请求和重复回包。C# 进程退出后，Python 从磁盘读取每份 ledger.json，按实际战果核对资格、请求号、门槛、结果与余额，摘要见 accounts.json。

| 路径 | 应核对的事实 |
| --- | --- |
| m6、m8 | 5 颗和提前死亡不发请求。6、7 颗获胜后仅较低门槛到账。8 颗在两个新档均到账。首波中途换道可得 7 颗且保盾 |
| carried、other-player、other-activity | 原资格以 6 颗领取后，改用 8 颗门槛再胜也不增发。换玩家或活动分别使用独立的新资格 |
| strict | 同资格 6、7 颗均被拒，8 颗到账一次。关闭反馈时仍可查到余额增加，旧拒绝回包和后续改用 6 颗门槛不回退权益 |
| m8-LRLRLRRL | 以 6 颗获胜，按 8 颗门槛拒绝。正常回执无星光。fault 单独向表现层送一次合成正信号，记录 12 条星光命令。余额仍为零，识别为 false_success |

星光来自[原有反馈代码](../../view/feedback/BadgeFeedback.cs)，仅检查 CPU 绘制命令。合成故障不会改变请求、账本或客户端回执。这些输出不能代替正式 A 的领取操作、后制更新、画面呈现或 PLTRACE-03 验收。
