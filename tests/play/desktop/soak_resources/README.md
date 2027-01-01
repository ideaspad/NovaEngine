# Windows 长稳资源采样

[resources.py](resources.py) 供两作的长稳驱动调用。开测前按[计时约定](../../../../specs/012-game/data-model.md#cost)登记机器、显卡与后端、窗口、驱动、预热、负载、时长和允许差异。按[性能预算](../../../../docs/engineering/PERFORMANCE_BUDGET.md)同时保留失败轮次和原始样本。

## 接入

在 Windows x64 上从已核验的玩家窗口取得 `child`、`exe`。前者为驱动自己启动且仍存活的 `subprocess.Popen`，后者为其 EXE 路径。每轮为 `folder` 选仓外全新目录。将当前模块目录加入 Python 搜索路径，导入 `resources`。在首帧确认后进入以下作用域，让所有待测输入和画面落在同一时间范围内。

~~~python
with resources.monitor(child, exe, folder) as session:
    run_workload()

close_player_and_wait()
exit_record = resources.after_exit(child, folder, session["pin"])
~~~

`run_workload` 和 `close_player_and_wait` 由游戏驱动提供。驱动须保证异常时也关闭并等待自己启动的游戏。退出采样作用域时玩家应仍然存活。采样器只使用调用方的进程句柄，校验 PID 与可执行文件。它自行回收采样线程与查询工具，保留玩家句柄供调用方处理。若工作负载抛出异常，仅保留已写的原始记录。

分别保管 `session["pin"]` 和 `exit_record["pin"]` 供复核。在另一进程调用 `resources.verify(folder, report_pin)` 和 `resources.verify_exit(folder, report_pin, exit_pin)`。这两项只读既有记录。驱动另核对玩家退出码为零、游戏健康收据、进程、版本和操作链。跨语言比对创建时间时将双方 ISO 时间经 `datetime.fromisoformat` 解析后比较，精度到微秒。

## 返回值与原始记录

| 对象 | 字段与含义 |
| --- | --- |
| `session` | 进入作用域后可读 `pid`、`exe`、`exePin`、`startUtc`、`beginNs`。正常退出后增加 `endNs`、`summary` 和 `pin`。起止与采样时间均为 Python `time.perf_counter_ns()` |
| `interval.json` | 进程身份、工作负载区间、采样周期和显卡查询字段顺序 |
| `samples.jsonl` | 每条含 `startNs`、`endNs`，另有 `process` 计数或 `gpu` 查询状态与 CSV 原文。首轮和末轮在工作负载前后各采一次 |
| `report.json` 与 `session["summary"]` | 含区间、两份原始记录的摘要以及 `process`、`gpu`。每类附样本数、最大读取耗时和最大采样间隔。数值摘要保留首、尾、最小、最大、尾减首及缺失数 |
| `exit.json` | 绑定报告摘要和 PID，记录创建与退出时间、退出码、进程全生命周期累计 `cpuNs` 和系统峰值。函数返回值额外包含本文件摘要 `pin` |

进程每秒读一次。工作集、私有提交、峰值工作集和峰值提交均用字节。原始内核与用户计数单位为 100 纳秒，`process.cpuNs` 是首末采样之间两项增量之和。句柄数、线程数、GDI 和 USER 数为瞬时观测。线程枚举限于该子进程的可查询线程，线程创建或退出可能与采样重叠。缺失读数保留 null。

每五秒对显卡 0 运行一次系统目录中的 `nvidia-smi.exe`，单次超时 1.5 秒，使用只读 GPU 查询。机器须事先核对显卡 0 与游戏使用的适配器。温度、功耗、频率、利用率和降频属于整块显卡。报告分别统计 `hwThermal`、`swThermal`、`powerCap`、`idle` 的活跃和缺失样本数。驱动支持时，`hwThermalUs.delta`、`swThermalUs.delta`、`powerCapUs.delta` 为两端累积计数的微秒差。计数回退或端点缺失时差值为 null。单次查询失败计入 `failedQueries`，核对缺口后再作结论。短暂事件可能落在两次采样之间。采样间隔不代表游戏帧间隔。

## 测试

从仓库根执行 `python -I -B -S -X utf8 -m unittest discover -s tests/play/desktop/soak_resources -v`。测试用合成显卡行检查计数重置、缺项与错版，用驱动自己的控制台子进程检查身份、采样、异常清理和退出时间。测试不启动游戏、不查询实际 GPU。
