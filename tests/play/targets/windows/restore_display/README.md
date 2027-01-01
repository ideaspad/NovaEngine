# PLPORT-01　最小化恢复与系统显示记录

本工具只读一次已封存的 Windows 正式预算或长稳记录。先按[分轮对照](../comparison/README.md)用独立摘要和原卡执行原驱动回放。星港须按档位提供缩放直显的构建与像素证明。此处沿用复验通过的结果，不重新安装或启动游戏。八个组合各有三轮预算、一轮长稳时，分别运行 32 次，不能跨进程拼接事件。

## 运行

在同版干净检出根目录用 Python 3.11+。保留原记录目录的全部文件。取其 report.json 的独立 SHA-256 作为 `$reportPin`。首次输出选已存在的仓外独立目录中的新文件，将终端返回的 pin 另存为 `$reviewPin`。复算要求新算的字节、原输出和独立摘要三者一致。

~~~powershell
$dir = 'tests/play/targets/windows/restore_display'
python -I -B -S -X utf8 -m unittest discover -s $dir -v
$argsForReview = @('--source', $trialDirectory, '--pin', $reportPin, '--out', $newFile)
python -I -B -S -X utf8 "$dir/run.py" @argsForReview
python -I -B -S -O -X utf8 "$dir/run.py" @argsForReview --check $reviewPin
~~~

终端的 restores、displayed 和 clicks 分别计恢复次数、请求后有新提交且取得有效系统显示时间的次数、后续有完整点击的次数。缺样保留 null，不插值。反例单测只用合成事件和替身，不计入实测。

## 对照方法与边界

- [汇总器](../comparison/aggregate.py)核对原件清单、游戏、档位、版本、健康回执及可见链。再将 play/capture.json 同 display 下的 observer.json、report.json 和 present.csv 按 PID、HWND、采集摘要、频率、唯一交换链绑定。复算[显示分布](../../../desktop/display_timing/display_timing.py)以及[原前台分段](../intervals/tails.py)。有未知显示结果、记录倒序或摘要不符时失败。CSV 的 record 为从 1 起的数据序号，表头另占一行。丢弃调用仍占序号，关闭请求及以后的调用只计入 tailRows。
- restores 按原时间逐次列出。所有时间以原单调时钟的纳秒表示。phase 根据恢复请求落点区分预热、固定窗与末局。requestNs 是驱动开始执行恢复操作的时刻。foregroundNs 和 focusedNs 是首次观测到前台及键盘焦点的时刻。restoredNs 还包含驱动的稳定等待。每段截止到下次开始最小化或关闭请求，右边界不含。
- fromRequest 和 fromFocus 分别从恢复请求和焦点观测开始。firstCall 是第一条新的 Present 调用，可能丢弃。firstDisplay 是该段最早的系统显示记录，可能来自边界之前在途的提交。firstNewDisplay 要求提交和系统显示都在该段内。其时间为调用 QPC 换算纳秒后加上有效的 msUntilDisplayed。initialDrops 单列边界后开头连续丢弃的调用。firstNewDisplayDelayNs 从相应边界计起。
- capture 是恢复后首张留存客户区图，复核 [星潮](../../../desktop/soak_fall/workload.py)结算和徽章，或[星港](../../../desktop/soak_port/workload.py)中文空中姿态及喷焰。observedNs 取[客户区复制](../../../acceptance/desktop.py)同步完成时的计数，endNs 另记取回像素缓冲后的返回时间。captureStartMinusFirstNewDisplayNs 只比较采图开始与请求后首次新系统显示的时间。二者没有共同帧号，不能认定该图就是恢复首帧。nextClick 复核后续操作的目标、按下松开、捕获与对应轮次。星潮末局可在恢复取图后直接退出。
- 这些记录在最小化前没有按住按钮。旧松开失效与新输入的可见作用另见[独立实窗验证](../input_recovery/README.md)。这里不证明内部执行计数、设备丢失恢复、特定适配器或面板出光时间。
