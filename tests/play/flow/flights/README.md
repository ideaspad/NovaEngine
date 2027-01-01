# 星潮开发档实玩与离线复核

[PLRACE-01、02](../../../../specs/012-game/work.md) · [业务 A 的操作卡](../oracle/README.md) · [宿主输入](../../../../hosts/windows/application/README.md) · [本地账本](../badge/README.md)

从同一 SDK 构建的**已安装星潮 preview** 启动，使用项目自己的 `Starfall.exe`、窗口、原始 PNG、场景和随包业务 A。只向本次启动的可见子窗口发送 Win32 指针消息。宿主开发会话负责时间和观测。测试不传分数、判定或命中对象。玩家档另从外部输入和可见结果验收。

## 运行

在项目根使用 Python 3.11+。先按[协作规程](../../../../docs/engineering/COLLABORATION.md)取得本机 `Windows-GPU` 时段。测试期间保持桌面可见、窗口无遮挡。不得指向玩家包、仓内原工程或已有证据目录。

若桌面有浮动工具，可按[窗口驱动说明](../driver/README.md)为本次测试进程设置 `NOVA_CAPTURE_FLOATING=1`，让驱动移动自有窗口。每步仍检查遮挡，失败时保留中断记录。

~~~powershell
$flow = 'tests/play/flow/flights'
$app = 'E:\独立安装\Starfall'
$out = Join-Path $env:TEMP ("星潮开发档 " + [guid]::NewGuid().ToString("N"))
python -I -B -S -X utf8 "$flow/run.py" --app $app --out $out
~~~

可重复指定 `--case` 选择部分测试。未指定时运行下表全部项目。两份冻结输入可由 `--oracle <目录>` 提供，文件名为 `expected.json` 与 `actions.json`。不传该参数时按[冻结步骤](../oracle/freeze.py)从独立 PLCASE 表重建，再按同样的 SHA-256 验证。每组使用新建的本地测试存档，只有 revisit 在两次启动之间显式保留同一档。

| 测试名 | 真实操作与判据 |
| --- | --- |
| five、six、seven、eight | 按八波选道。逐步核对位置、护盾、生命、拾取、击杀和战斗分。25 秒后分别亮 5、6、6、6 格，奖励星 0、0、1、2。胜局实点徽章，重试时新飞船回左道，150 毫秒上限仍生效 |
| death、pause | 连续错四次在第 1100 步失败。暂停组在第 250 步冻结一秒，核对切换帧、屏幕、时钟和下一次正常换道 |
| recovery | 仅在仓外复制的安装中暂时拿走飞船模板，确认保留旧机库和像素。补回原件后在按下和松开之间用 F5 重读，旧按压无效。新按压进入战斗，结束后返回新机库，再出发 |
| midpoint | 首波 1.9 秒换道，在 2 秒处于两道之间，既不拾取也不受击 |
| locked | 六晶胜局中使用本次空档的只读句柄造成独占写入失败。核对 CHECK 阶段没有受理结论、到账或星光。归还句柄，核对旧账后重新点击领取 |
| revisit | 六晶胜局领取后关闭进程，同档冷启打出八晶再点击。只保留原请求、一次入账和第一次星光 |

从 `--out/report.json` 查每个会话的 `capturePin` 和差异。各子目录保留原始 `commands.txt`、`replies.jsonl`、`capture.json`、独立账本副本、设备 RGBA 与客户区 P6。复用 [PLFIRST](../../acceptance/frames.py) 的像素测量，逐张核对战斗画面的亮格、暗格、奖励星与结算颜色。领取后分开核对按钮、12 条绘制指令、125 毫秒时已分散的星光和 501 毫秒后的实际消散。若出现失败，保留运行目录和首个错误。恢复后换新输出目录重测。

## 无设备复核

记录成功时终端输出 `pin`。将它作为 `$pin` 交给复核者，使用同一份完整原件。复核只读，不启动宿主，不重新领取。若要检查验收器本身，可单独运行第二条。

~~~powershell
python -I -B -S -X utf8 "$flow/run.py" --verify $pin --out $out
python -I -B -S -X utf8 -m unittest discover -s $flow -p 'test_*.py'
~~~

本批证据限本机受控时钟、定向窗口输入和模拟账户。跨设备、物理按键、正式服务端发奖和后制业务另验。激活后失败在独立场景提供者用例检查，应用中没有植入失败脚本。
