# Android 补充成本记录离线复核

`replay.py` 每次复算一个已封存的 Android 应用配置。只读本地文件，不启动 ADB 或工具链。结果仅描述这次附加采样。正式构建与真机矩阵另按[上级指南](../README.md)验收。

## 输入与用法

从采集方和构建方分别取得 `after.json` 和 `receipt.json` 的独立 SHA-256 摘要。在仓库根目录用 Python 3.11+ 执行，变量指向已归档的目录和摘要。

```powershell
python -B tests/library/platform/android/cost/replay.py --run $run --after-pin $afterPin --package $package --receipt-pin $receiptPin
python -B -m unittest discover -s tests/library/platform/android/cost -p "test_*.py"
```

- `$package` 包含 `receipt.json` 和 `app/NovaGame.apk`。工具复用 [APK 核对](../run_device.py)及[单格真机日志复放](../check_device_matrix.py)，检查交付物、安装身份、后端、不同进程、恢复后的交互和清理。
- `$run` 包含 `after.json` 和其固定的 34 件。包括 `before.json`、`device.json`、`scoped.txt`、`observations.json`、三份 `am-*.txt`，以及每阶段的 PID、图层、延迟各两份和电池、显示、内存各一份。电池文件仅核对摘要。
- 缺文件、摘要不符、记录歧义、身份变化或原始值与统计不符会导致命令失败。成功时仅向标准输出写一份 JSON。已知摘要只能验证一致性，不能建立原始采集的可信来源。

## 结果口径

三次观察分别为系统报告的首次 COLD、原进程 HOT 回前台和新进程 COLD。系统 TotalTime 和 WaitTime 以毫秒计，无法说明游戏何时响应输入。内存取相同进程的 TOTAL PSS 和 TOTAL RSS 单次快照，单位 KiB。当前内置屏幕的模式频率和渲染频率分别列出，模式表与系统活跃模式和合成器频率交叉核对。

`latencyA` 和 `latencyB` 各自保留同一目标层内相邻有效第二列时间戳的差值，单位纳秒。空行、零值和待定时间戳截断连续段，相邻重复值不贡献间隔。拒绝倒退、负值和时窗重叠。按升序第 ⌈n×p⌉ 项输出 P50、P95、P99 和最大值，单位毫秒。没有可用间隔时 n 为 0，相关分位数为空。报表单列 B，A 供复查。

不同模式、显示窗口或进程的样本不可拼接。采样包含诊断开销，未测进程 CPU、GPU 耗时、游戏内存峰值和设备热稳定性。按[性能预算](../../../../../docs/engineering/PERFORMANCE_BUDGET.md)保留这些缺口。
