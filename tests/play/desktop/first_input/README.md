# 健康回执写入前的首次输入

PLROUND-03 的本机独立诊断使用[普通 v2 帧计数版](../performance/README.md)的两个玩家包。正式包、签发、窗口库和游戏均保持原样。对每次启动创建独立试验账户，B 在同一个新账户先正常暂存和确认，再测首次冷启已确认的 B。只持有本账户的 health.lock，不触碰选择锁、业务数据或其他用户目录。试验结束后保留账户与证据，正常使用原安装，无须迁移。

[原健康锁试验](../first_frame/README.md)证明延迟写回执时还能继续提交。这里复用它的只读独占句柄及 Windows 错误码 32，提前到放锁之前按[冷启路线](../boot_times/README.md)实际点击、核对原始客户区像素。继续运行原回读、身份、计时、输入和像素判据。诊断的 ready 指前台焦点与客户区就绪，真实健康原件另记读取时间。本组结果独立存放，不能替代正式包冷启或其他版本的实测。

## 执行

在项目根使用 Windows x64 和 Python 3.11+。`$probe` 为[帧计数工具](../performance/build_probe.py)带 `--detailed` 生成的普通玩家版仓外目录，`$probePin` 为独立保管的 diagnostic.json 摘要。每次在 A 或 B 中指定一个版本，分配独立且父目录已经存在的全新仓外输出路径。驱动使用原本机 dotnet 和已核对的 Nova.Issuer.dll 做验证与暂存，无须签发材料。禁止使用另加慢写延迟的包。

仅 live 需要独占预约 Windows 前台及 GPU。保持桌面空闲，逐条串行执行。保存末行 reportPin 作为 `$reportPin`。退出后自动复验一次，可另行执行 replay。保留失败输入，重测时另开目录。

~~~powershell
$case = 'tests/play/desktop/first_input'
$argsForTrial = @('--probe', $probe, '--probe-pin', $probePin, '--out', $out, '--version', $version)
python -I -B -S -X utf8 -m unittest discover -s $case -p 'test_*.py' -v
python -I -B -S -X utf8 "$case/run.py" live @argsForTrial --dotnet $dotnet --exclusive-desktop
python -I -B -S -X utf8 "$case/run.py" replay @argsForTrial --report-pin $reportPin
~~~

## 时序和判据

- A 启动前创建空锁文件。B 使用同一新账户正常暂存，先以原启动方式确认并关窗，保留第 0 号回执，复核选择代次 1 到 3。试验冷启需保持已确认的第 3 代。两种情况都只在目标进程启动前打开本次独立账户的锁。A 的目标为第 0 号槽，B 为第 1 号槽。
- [采集器](record.py)首次找到此 PID 的可见 HWND 时通知独立线程。计时线程在该时点后 940 ms 释放句柄，不等输入、像素或文件系统查询。这个时点早于正常健康写入的重试上限，实际覆盖以 v2 的首帧 Presented 为起点另算。保留[原试验的有效覆盖区间](../first_frame/README.md) 250 到 900 ms。发现窗口后超过 1 秒才完成释放、本次未持有到反馈或未推进第二帧，均不通过。
- 等到可见窗口出现后 350 ms，再核对客户区位置、焦点和尺寸，保留原 150 ms 稳定等待及模块、端口检查。使用未改动的[实战开头](../boot_times/route.py)从最多 20 张连续原始图中检查首张符合要求的机库静止飞机或英文地面。采集真实按下和松开，核对星潮进入战斗并通过前两波，星港切成中文。判据只要求初画面、首次操作和响应在锁内，后续航线继续按原时限执行。
- 每次反馈取图后再核查同一进程前台窗口、目标槽及临时文件均未出现。锁关闭后才用原玩家观察工具匹配 PID、启动时刻、模块、首帧提交和真实健康原件。[复算](timing.py)要求首帧 End 早于按下，按下和松开均被 v2 记录，松开所在帧提交返回和正确反馈截图都在放锁前。将真实回执和光标字节与试验账户再次比对。缺图、失焦、外部输入、误用其他进程、早放锁或回执不匹配都会失败。
- `holdAfterPresentedNs` 为首帧业务 Presented 返回至开始放锁的实测重叠。`feedbackAfterUpNs` 为松开消息返回至首次正确响应取样结束，`feedbackBeforeUnlockNs` 为该样本到放锁的余量。`observedHealthAfterUnlockNs` 包括轮询与归档。此试验无法精确给出后台首次等锁时刻、文件系统持久化时刻或显示器出光时刻。
