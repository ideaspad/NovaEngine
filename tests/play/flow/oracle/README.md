# 正式游戏随包 A 的独立操作卡

[玩法表](../../../../specs/012-game/contracts/game.md) · [会话和业务结果](../../../../specs/012-game/contracts/session.md) · [安装封存](../../../../specs/012-game/contracts/recovery.md)

测试负责人先固定输入和预期，游戏团队独立实现，复核者再按原始材料核对。以下命令从仓库根执行。`$out` 选新的仓外目录。只需 Python 3.11+ 标准库和两份已登记的 PLCASE-02 路线表。

~~~powershell
$out = Join-Path $env:TEMP ("随包 A " + [guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Path $out
$oracle = 'tests/play/flow/oracle'
python -I -B -S -X utf8 "$oracle/freeze.py" "$out/expected.json"
python -I -B -S -X utf8 "$oracle/cards.py" "$out/expected.json" "$out/actions.json"
python -I -B -S -X utf8 "$oracle/freeze.py" "$out/expected.json" --verify
python -I -B -S -X utf8 -m unittest discover -s $oracle -p 'test_*.py'
~~~

| Windows x64 首次冻结 | SHA-256 | 用途 |
| --- | --- | --- |
| `expected.json` | `b83f9ed7468ce2911cfcda9c8b31514e6efcff846ed0cb1d7194ffee1b75027e` | 独立复核用。含原始航线、交会、时序、星港五档 1,620 帧参考、随包 A 规则及核验条件 |
| `actions.json` | `2ca905535503c6ab95cab839f93dc8221386b61d30686ed40063202cd55e5d02` | 操作者用。含 6 张星潮卡和 10 张星港卡。每张卡从独立初始档开始 |

[生成器](freeze.py)仅运行经过摘要核对的[星潮路线](../../acceptance/starfall/routes.py)和[星港路线](../../acceptance/starport/routes.py)。原作基线保留原始标题页和按钮。正式游戏从机库出发，胜局另有领取，星港增加一次连续的下降末段换语与再次升空。[提取器](cards.py)接受指定摘要的预期文件，把本轮要操作的步骤单独列出。首次写入均要求新文件名。两份摘要不能证明实机验收通过。

## 怎样使用

- **先确定身份。** 每个工程分别记录同版 SDK、项目、声明、资源、宿主、框架、运行时、后端、业务模块、安装档位与实际入口。各档按自己的启动记录复核。玩家档只靠外部输入、画面与独立保存材料验收。开发档另核对事件与回执。
- **按展示操作。** `tap` 给出视口坐标或控件名。名称用于提示操作者。等目标显示后在同一目标按下并释放。记录真实客户区坐标、映射、展示代次和先后顺序。操作卡本身不传给运行时。各步的 `waitMs` 可分摊为多帧。记录实际推进时间，保留中断或限步。
- **星潮。** 按卡顺序实打 5、6、7、8 颗、第四波死亡、暂停后全收集。每局单独从未领档开始。`atBattleStep` 以 10 毫秒为单位，从实际进入战斗时计。暂停的一秒只累计墙上时间。第 25 秒结果面板出现后，仅胜局点领取，再观察星光消失。重试检查新身份、左道、零水晶、三命和护盾。另按 `checks` 核对机库重排、调速、失败恢复、重复回执及返回。
- **星港。** 各档两局。第一局中英切换后降落，第四个有效 100 毫秒步结束时切换语言。下一步落稳并展示后直接起飞。第二局在同一末段时刻反向。核对操作时钟时把降落释放那一帧计入累计下降时间。受控时间下的按下与释放均可用零耗时，不能用屏幕文字或提前推进的时钟判定落地。玩家实时操作另记录实际时刻。其他反例和第二实例参照 `reference.frames` 和 `checks`。
- **保留原始证据。** 按同一操作追到按下、释放、命中、游戏受理、独立账本或轨迹及对应反馈帧。首次读回失败、补图、断线查询和历史缺失分别记录。缺证时保留缺口。禁止补领、改分、改高度或用其他实例补图。分别复核预期偏差、旧状态和恢复后的下一次有效操作。

精确步进判据仅用于有实际时间证据的记录。实时时钟、CPU 指令、GPU 读回与可见窗口独立统计。同一操作表可复用，不同运行的证据不能互相代替。异机离线验收按[独立任务](../../../../specs/012-game/evidence/TASK-012-04.md)保留。
