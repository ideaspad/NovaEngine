# 从显示长间隔回到原始记录

对应 [PLPORT-01](../../../../../specs/012-game/work.md)。先按[分轮对照](../comparison/README.md)的独立摘要与 `--replay` 复核正式窗口。[复查工具](tails.py)只接受其中一次已签收的预算或长稳录制。它不运行游戏、不修改原件，也不替代画面复核。每次写到单独的仓外新文件。

## 运行

从交接记录取原始 report.json 的 SHA-256 作为 `$reportPin`。在仓库根使用 Python 3.11+。首次执行后独立保管输出的 pin，作为复算时的 `$reviewPin`。

~~~powershell
$suite = 'tests/play/targets/windows/intervals'
python -I -B -S -X utf8 -m unittest discover -s $suite
$read = @('--source', $trialDirectory, '--pin', $reportPin, '--out', $newFile)
python -I -B -S -X utf8 "$suite/tails.py" @read
python -I -B -S -O -X utf8 "$suite/tails.py" @read --check $reviewPin
~~~

## 口径

- 复用原始[采样](../../../desktop/soak_metrics/README.md)与[显示时钟](../../../desktop/display_timing/README.md)。核对每份文件清单、游戏、进程、档位、缩放证明与单条交换链，再从原 CSV 重算完整前台分布。缺少可见显示戳、时序逆转或任一汇总字段不一致时拒绝生成结果。不能用可用片段替换缺测。
- `presentCall` 含实际提交调用，`osDisplay` 使用系统显示时刻。已知丢弃的调用没有显示戳。保留前后两次真实显示间隔，并按原前台区间分段。既不跨最小化补帧，也不把显示时刻解释成面板出光。
- `longest` 给出前台最长五个间隔，数量少于五个时全列。同长按时间先后排列。`first.record` 和 `last.record` 是 CSV **去掉表头后从 1 开始**的数据序号，按原次序保留丢弃记录。`interveningRecords` 是两个端点之间的数据条数。时间戳为 QPC 纳秒，`offsetNs` 自固定统计窗起点计算，`foregroundIndex` 从 0 开始。
- `adjacent` 列出本段内在长间隔中结束的操作，另附其前后最近一次操作。偏移以间隔左端为零，包含采图。时间相邻无法证明因果。`minutes` 每分钟按间隔起点计数，跨分钟的间隔不切开也不重复计算。无可用间隔时最大值留空。严格大于 50 与 100 ms 的次数沿用单轮统计口径，均非发布阈值。
