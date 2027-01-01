# Windows 正式预算的同操作序列补充对照

对应 [PLPORT-01](../../../../../specs/012-game/work.md)。原预算按预热 30 秒后的固定 120 秒统计。起点附近同一个动作可能在不同轮次落在窗内或窗外。本工具另取事先指定的连续操作段，逐轮列出间隔和覆盖。保留[正式对照](../comparison/README.md)中的时间窗、条件差异和缺测标记。补充结果不参与原预算中位数、40 份完整矩阵判定或发布验收。

## 输入和执行

先使用[正式对照的逐份回放](../comparison/README.md#按索引逐份回放)核验同一份索引，独立保管索引 SHA-256 与回放回执。接受以下两种索引。

- 32 份，含 8 组冷启动报告和 24 份预算。正式对照使用 `--partial --replay`。
- 40 份，在上述基础上加齐 8 份长稳。正式对照使用 `--replay`。

[run.py](run.py) 复用原索引和清单核验，检查所有报告的摘要、来源、进程与统计口径。不会启动游戏、再次执行原驱动或自动证明先前已完成图片回放。32 份与 40 份索引的摘要不同，分别生成独立输出。冷启与长稳均不参与这一段的时间统计。

在仓库根以 Python 3.11+ 执行。令 `$index` 和 `$indexPin` 指向已复验的索引及其摘要，`$out` 为仓外、各原件目录外、新建的 JSON 文件名，父目录须已存在。保管首次命令返回的 pin，作为第二条命令的 `$actionPin`。复算核对摘要和全部输出字节，不会覆盖原件。

~~~powershell
$suite = 'tests/play/targets/windows/action_window'
$read = @('--index', $index, '--index-pin', $indexPin, '--out', $out)
python -I -B -S -X utf8 "$suite/run.py" @read
python -I -B -S -O -X utf8 "$suite/run.py" @read --check $actionPin
python -I -B -S -X utf8 -m unittest discover -s $suite -v
~~~

## 固定边界和读数

起点为第一项按下动作的 start，终点为最后一项松开动作的 time，均包含端点。每段必须完全位于原 120 秒预算窗内的同一连续前台段。

| 游戏 | 第一项 | 最后一项 | 操作总数 | 其中取图 |
| --- | --- | --- | ---: | ---: |
| [星潮](../../../desktop/soak_fall/README.md) | r2-death-start-down | r6-5-lane-8-up | 86 | 4 |
| [星港](../../../desktop/soak_port/README.md) | port-0007-zh-down | port-0029-land-up | 190 | 6 |

每款游戏都要齐备发行、零参数预览两档，A、B 两版，各三轮。每作 12 份序列的操作类型、名称、顺序、取图和逻辑坐标必须逐项相同。缺项、跨暂停、边界重复或原前台分布无法复算时整批拒绝。不会选择更快的轮次、平移端点或移除段内长间隔。

- `games` 保留两款游戏各自的完整序列与摘要。`trials` 的 24 行按索引顺序记录，同档同版本按索引先后编号。每行保留原报告、CSV 和操作摘要、PID、原预算窗、前台段、所取操作段与实际时长。
- 使用[原始时间戳核验](../intervals/README.md)复算完整前台统计，再按[原统计口径](../../../desktop/soak_metrics/README.md)分别裁剪提交调用 presentCall 和系统显示 osDisplay。已知丢弃计在提交侧，不生成显示戳。显示按真实系统时间裁剪，可能包含在起点前提交的画面。两路样本数之差不能代替丢弃数。
- 每路保留样本数、有效间隔数、最近秩 P99、最大间隔、严格超过 50 和 100 ms 的次数、首尾缺口和未覆盖时间。firstRecord 和 lastRecord 为去掉表头后的 CSV 数据行序号，从 1 起算。fps 使用实际段长。按键和取图序列一致仍无法保证帧内工作量、执行节奏和系统负载相同，不能据此推断因果或物理出光时间。
