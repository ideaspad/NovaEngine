# Windows 双游戏长稳统计

[budget.py](budget.py) 仅读取单轮原件，按[成本约定](../../../../specs/012-game/data-model.md#cost)分列进程、托管运行时、提交和显示。使用同一台机器、同一次启动产生的证据。常规 pack 和零参数 preview 由玩家录制的 profile、schema 和健康回执配对。驱动另行核对安装包、业务版本、路线与退出状态。

## 调用与复算

将本目录加入 Python 3.11+ 的导入路径。在所有采样器结束、玩家正常退出并写完报告后调用。

~~~python
from pathlib import Path
import json
import budget

summary = budget.analyze(Path(out), start, warmup, duration, foreground)
encoded = json.dumps(summary, sort_keys=True, allow_nan=False, separators=(",", ":"))
~~~

返回值为可序列化字典，函数不写文件。由驱动保留参数、原始证据、完整返回值与独立摘要。复算时先核对驱动报告摘要，再传入同一组参数并比对整个结果，包括 pins。局部的报告与原件互校只能发现内容不一致，不能替代独立保管的摘要。

- out 下需要 play/capture.json、play/health.json 以及 [display](../display_timing/README.md)、[runtime](../runtime_counters/README.md)、[resources](../soak_resources/README.md) 三个目录的原始文件和 report.json。所有玩家步骤应落在托管计数器作用域中。可选 [output](../output_timing/README.md) 目录须含 output.json，若有 report.json 则同时复核。
- start 为 Python 单调时钟秒数。warmup 和 duration 分别为预热秒数和随后实测秒数。wall 取含首尾的指定区间，保留主动暂停。foreground 传入按时间排序且互不重叠的 `[{"start": a, "end": b}, ...]`，使用同一时钟。区间裁剪到 wall，空列表代表没有前台。若前台与玩家最小化区间重叠会拒绝。nonForegroundMs 包括所有未归入前台的时间，suspensionMs 单列主动最小化至恢复的记录。

## 读数

wall 和 foreground 使用相同字段。以纳秒筛选，时间统计以毫秒返回。每段只取完整落在该段内的样本，差值不会跨前台段、输出采样组或 GPU 查询失败点。

- presentCall 按 PresentMon 提交时间计入，dropped 和 unknown 也按提交时刻归属。osDisplay 按提交时刻加显示延迟独立裁剪，排除掉帧。整份录制含未知显示时刻或 divisor 大于 1 时，osDisplay 留空。PresentMon 自身失败会保留 presentMonError。
- output 仅统计能归属到星港客户区的桌面更新，主动暂停和采集组切换均会断开间隔。outputObserver.excludedWholeRun 只提供整轮排除计数。错误、遮挡、合并、漏采都会影响覆盖。三路读数分别解释，physicalDisplay 始终为空。
- fps 是事件数除以所选壁钟秒数，包含缺口时间。observedFps 是有效相邻间隔数除以这些间隔的累计时间。前者在缺测时可能偏低，后者忽略未覆盖时间。p50Ms、p95Ms、p99Ms 取最近秩，maxMs 为最大间隔。over16_67ms、over33_33ms、over50ms、over100ms 按严格大于计数，对应 Fraction 的分母为有效间隔数。这里不设达标门槛。
- observedMs 为有效相邻采样起点间隔之和，uncoveredMs 为选定时长减去 observedMs，分为段首尾 edgeMs 和中断 breakMs。空段全计入 edgeMs。maxUncoveredMs 为最大单处缺口。相邻有效事件之间的长等待会保留在间隔分布中。覆盖表示可配对时间，无法证明每帧都被采到。
- process、gpu、runtime 的分位数描述各自采样间隔。process.cpuNs 是各段进程内核和用户时间增量之和。内存、句柄、线程及板卡指标按段内样本统计，delta 只累计有效段内变化。板卡值包含其他进程负载。runtime.allocatedBytes、pauseMs、collections 为观测范围内的进程计数增量。maxIntervalPauseMs 是单个采样间隔内的累计暂停，不能推出最长一次暂停。堆与提交量取采样中最近一次 GC 报告的最大值。样本不足的增量及分位数留空，边界外不插值、不外推。

## 离线自测

在仓库根执行，测试只生成临时样例。

~~~powershell
python -I -B -S -X utf8 -m unittest discover -s tests/play/desktop/soak_metrics -v
python -I -B -S -O -X utf8 -m unittest discover -s tests/play/desktop/soak_metrics -v
~~~
