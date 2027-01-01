# 星潮业务 B 的徽章与跨版读档

[双游戏更新与恢复](../../../../specs/012-game/contracts/recovery.md) · [航道与战果](../../../../specs/012-game/contracts/game.md#starfall) · [随包 A 的封存](../../../../specs/012-game/evidence/TASK-012-12.md) · [徽章绘制与本地记录](../../flow/badge/README.md)

PLROUND-02 从已封存的 [A](../../../../games/Starfall/Application/Badge/BadgeAccount.cs) 出发。本页的徽章 CPU 对照只替换 [B 的 BadgeAccount.cs](../../../../games/updates/Starfall/B/Application/Badge/BadgeAccount.cs)。两个版本各自编译，业务不读取选版参数。完整的 B 另含[首次入战预热](../launch_latency/README.md)，组装时按[业务更新手册](../../../../tools/cli/verify/round/README.md)使用全部变更。原工程、宿主、声明、胜负判定和素材均保留。

## 玩家能看到什么

按真实八波航道操作。5 颗失败，6 颗以上且存活仍然获胜。未领时，胜局出现原来的金色 CLAIM。B 中以 6、7 颗松开领取按钮会显示红色 DENIED，余额为 0，没有领取星光。再开一局收齐 8 颗，松开后显示绿色 OWNED，首次到账发射 12 颗星光。第二笔申请使用新请求号，保留此前的拒绝记录。

新规则只影响**新请求**。请求保留发起时的水晶数和最低门槛。同一本地玩家及活动的账本沿用版本 1。A 中已领后进入 B，任何胜局仍显示 OWNED，回到 A 也不会重复入账。

## 离线 CPU 复跑

从仓库根执行 [check.py](check.py)。使用 Windows x64、Python 3.11+ 和 .NET SDK 10.0.405。输出须为全新的仓外目录。命令取两档各自的构建收据、`app/` 里已核对的依赖和原工程输入。若 Git 检出改变了原始脚本换行，可把 `--source` 指向对应封存时的 `Starfall-preview/work/game`。不要改写原始摘要。

~~~powershell
python -I -B -S -X utf8 tests/play/desktop/fall_rules/check.py `
    --builds E:/NovaS4-1dc/Final02 `
    --preview-pin 87ef3151735a870cd2ad4ed2a0593021b87315ad3ea00fdb624fdd98644ed75c `
    --pack-pin 866b04f72e5fccbd77edbc368a675289a315eedfbed068666f30367d8313b4ff `
    --dotnet C:/NovaRFFlowRun/private/dotnet.exe `
    --out E:/NovaP0-FallRules/recheck
~~~

[用例](TestRounds.cs) 复用 [CPU 工程](../../flow/badge/BadgeCheck.csproj)。每次启动只包含一种版本的账本实现。驱动实际战斗模拟、HUD、面板与特效，逐帧核对首次展示、按下、松开和连续重按。开发档另核对业务决定、反馈与事件编号。两个档位的绘制指令摘要逐帧一致才通过。

| 独立存档 | 核对内容 |
| --- | --- |
| `lost-a`、`lost-b`、`seven`、`eight`、`eight-b` | 两版的失败路线、A 的 7 与 8 颗胜利、B 的 8 颗胜利 |
| `prior` | A 以 6 颗领取，B 以 6 和 8 颗胜利，退回 A 又以 8 颗胜利，始终只有一笔 |
| `retry`、`rollback` | B 拒绝 6 颗后在 B 以 8 颗申请，或 B 拒绝 7 颗后退回 A 以 6 颗申请。新请求入账一次，旧拒绝保留 |
| `interrupted`、`unrecorded-denial` | Windows 文件共享允许读进度但拒绝替换。B 已完成账本裁决，凭据仍待核对，界面显示 CHECK。新 A 进程按原号连续读两次，补记后再实际操作 |
| `pending-prior`、`pending-retry` | 从已验证的 6 颗申请分别重建刚收到、尚未裁决的本地记录。A 的请求转到 B 仍可领，B 的请求退到 A 仍须拒绝 |

结果在 `summary.json`，每项命令、退出码和日志名在 `commands.jsonl`。保留完整验证目录供复验。文件写入受阻和待裁决记录重建分别验证两类恢复路径。实际宿主切换、进程强停、签发、GPU 画面和真实点击由对应的桌面集成另验。

运行 `python -B -m unittest discover -s tests/play/desktop/fall_rules -p "test_*.py"` 可单独检查[验收器的反例](test_rules.py)。这些用例只检验错误历史、重复入账、待确认进度、战果改变、拒绝反馈丢失等输入能否被识别。
