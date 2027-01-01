# 星潮实时领取与查账

Windows x64 CPU 回归，覆盖开发档和玩家档、A 与 B。读取[徽章回归](../../flow/badge/README.md)
已核验的五个托管库和原生特效库，按该轮独立记录的 `summary.json` 摘要逐一校验。
游戏代码取当前工作区。B 仅替换对应的 [BadgeAccount.cs](../../../../games/updates/Starfall/B/Application/Badge/BadgeAccount.cs)。
原档、原包和旧证据保持只读。所有构建和测试存档放到新建的仓外目录。

[Launcher](../../../../hosts/windows/application/Launcher.cs) 在两种零参数玩家中提供展示时钟。
[游戏入口](../../../../games/Starfall/Application/Game/StarfallGame.cs) 据此打开实时模式。
受控会话及显式步进的旧测试仍在输入帧完成结算，单独传时钟给面板只校正特效首段时间。
启动时同步查账。实时模式胜利时在后台重读，未取得当前记录前只展示不可点击的 CHECK。
领取或主动查账时，面板保持原按钮的按下外观并停用重复请求。离开场景后，历史请求仍会完成，
下一次胜局查账不会重播星光。退出须等待已接受的任务结束。

## 复跑

在项目根用 Python 3.11+、.NET SDK 10.0.405 执行。示例中 `--libraries` 指向既有徽章 CPU
回归目录，`--out` 须未占用。更换参考库时须使用对应批次的独立摘要。

~~~powershell
$env:TEMP = $env:TMP = 'E:/Nova91-badge'
python -I -B -S -X utf8 tests/play/desktop/badge_async/check.py `
    --dotnet C:/NovaRFFlowRun/private/dotnet.exe --out E:/Nova91-badge/recheck01 `
    --libraries E:/NovaFix90-badge/badge01 `
    --pin 995c92d1808bedd709ada3f2396fe944bdd3f6193940460c62c7bf2613a75b94
~~~

[驱动](check.py)仅在仓外的账户副本中给入口、真实刷盘前后及成功替换后增加观察点。
[测试](TestAsync.cs)在受阻期间继续投递按下、释放及取消，核对按钮颜色与位移、星光、
原账本字节、请求次数和最终余额。另测启动后外部到账、写进度受阻后 CHECK 补记、
切场景和快速关闭。每次重新编译独立的规则和档位，不跨档加载。

| 每组合 | 判据 |
| --- | --- |
| 8 颗，正常刷盘 | 领取成功且仅首次显示 12 颗星 |
| 6、7、8 颗，开始刷盘后阻塞 150 ms | A 均成功，B 仅 8 颗成功，拒绝时余额为零、无星光 |
| 8 颗，开始刷盘后阻塞 800 ms | 必须记作超时，阻塞期间仍能绘制，真正落库前不得显示成功 |

`summary.json` 含源文件、二进制和存档摘要。每条 `ms` 从提交释放输入计到首份最终状态绘制指令，
`startMs`、`firstFlushMs`、`flushedMs`、`publishedMs` 分别记录自同一起点到达领取入口、
进入首个刷盘前观察点、最后一次刷盘返回观察点和最后一份正式记录发布后的时刻。
`maxUiMs` 只量这段时间内最慢一次面板更新和模拟展示回执，`blockedFrames` 只计人为阻塞中绘制的帧。
普通组及 150 ms 组超过 750 ms 即失败。800 ms 反例必须明确记录 `within750=false`。
真实玩家的 [OWNED](../../flow/player_fall/pixels.py) 和 [DENIED](../fall_pack/battle.py)
仍需分别核对窗口像素与首次展示时间。断点和重启另见[持久化回归](../badge_latency/README.md)。

## 2027-01-01 本机记录

保留 `E:/Nova91-badge/final01/pack-B-run.log`。6 颗额外阻塞 150 ms 的拒绝样本曾超过
750 ms，当时尚无分段计时，无法据此断言哪一步占用最多。加入分段观察后，保持原门槛和原场景复跑。
`E:/Nova91-badge/final02/summary.json` 的 SHA-256 为
`35c46d2c8cb34e5372772bef9ab92bf812430b9b30e5231b102b9673a9be73a9`。
四组合共 2,169 帧、5,215 次检查，无额外等待的 4 次为 123.50–617.94 ms，额外阻塞 150 ms 的
12 次为 264.15–652.74 ms，额外阻塞 800 ms 的 4 个反例均如实超时，为 933.08–981.20 ms。
20 项中最慢的一次面板更新和模拟展示回执耗时 0.2372 ms。测量只覆盖该面板的 CPU 操作。
