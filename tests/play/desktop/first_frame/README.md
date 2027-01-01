# 首帧提交后的第一秒

[PLROUND-03](../../../../specs/012-game/work.md) · [分段诊断](../performance/README.md) · [正式包冷启](../boot_times/README.md)

## 原件复核

[分析脚本](run.py)接受已独立保管且由原驱动签收的 pair.json 摘要，也可接受同一窗口的 capture.json 和 tmp/frame-meter.json 两个独立摘要。仅处理 v2 诊断件。沿用原窗口复核和分段计数器对进程、版本、首帧提交、输入序列和游戏时钟的检查。默认的 pair 模式信任交接的原判据签收结果，追加 `--probe` 可从头重跑该对窗口的原判据。单窗模式只核对捕获链和计数，不能代替整组玩法复核。

~~~powershell
$case = 'tests/play/desktop/first_frame'
python -I -B -S -X utf8 -m unittest discover -s $case -v
python -I -B -S -X utf8 "$case/run.py" pair $pairDir $pairPin --probe $probe
python -I -B -S -X utf8 "$case/run.py" single $captureDir $capturePin $meterPin
~~~

两种模式均输出 JSON。可追加 `--check $summaryPin`，核对上次同参输出中 report 对象的规范化摘要。单窗口径以外部摘要为准，不从被验目录自行选取可信摘要。

- `startIntervalNs` 和 `surfaceIntervalNs` 是前两帧起点与宿主成功提交返回的间隔。首帧 `PresentedToEnd` 始于业务回调返回，结束于首帧 Render 返回之后。同步确认和诊断开销都在其中，后台工作可能在区间外继续。
- 首秒从首帧 Surface 开始，左闭右开。统计实际返回次数和各次相对偏移，保留首秒结束后首个返回以覆盖边界。跨秒间隔同时列出完整长度和窗口内长度，只有一次返回的一秒也能计入。最长间隔按与首秒的交集长度选取。
- `workNs` 是首秒内各帧 Start 到 End 的墙钟总量，包括帧内阻塞。`betweenFramesNs` 是剩余的帧间时间，含泵消息、限速和等待。它们不代表 CPU 工作量和磁盘等待量。线程与进程 CPU、GC 等取自原分段计数。
- `secondAtCap` 只表示第二帧 ElapsedNs 等于 500 ms。另列实测帧起点间隔超过 500 ms 的部分。两个计时点位置不同，不能用估算差值证明具体丢失的模拟步数。这里没有 DWM 扫描或屏幕显示测点。

## 隔离健康锁对照

[锁试验](hold.py)仅对独立诊断 A 操作。需要原 SDK 的 dotnet.exe、独立交接的 diagnostic.json 摘要和全新仓外目录，其父目录应已存在。由持有 Windows 前台与 GPU 预约的负责人执行。运行时保持桌面无人操作。两版选同一游戏、同一磁盘和画布，各自使用对应的 probe。先约定旧版用 `blocked`，修正版用 `progress`。不依据结果反选判据。

~~~powershell
python -I -B -S -X utf8 "$case/hold.py" live $probe $probePin $out --expect blocked --dotnet $dotnet --exclusive-desktop
python -I -B -S -X utf8 "$case/hold.py" replay $probe $probePin $out --expect blocked --report-pin $reportPin
~~~

试验从新建的独立 A 存档开始，仅创建空 health.lock。复用既有只读独占句柄工具，在启动前验证共享冲突码 32。计时线程收到可见窗口通知约 800 ms 后释放锁，目标是覆盖首次业务 Presented 后约 500 ms。必须实测有效覆盖 250 至 900 ms，计时线程从通知到开始释放需在 800 至 1,000 ms 内。这些是本次故障注入的有效性条件。超时或不相交时保留样本，重新使用新目录试验。

- `blocked` 要求首帧 End 发生在句柄关闭后，释放前没有第二次 Surface 返回。
- `progress` 要求解锁开始前已出现第二次 Surface 返回。报告给出解锁前的后续返回次数。判据只证明锁被持有时仍能继续提交帧，不证明后台线程实际等锁的精确时长。
- 两种判据均通过原有 Window 等待真实回执、复核 PID 和业务身份。保留首槽回执、锁文件与拍摄轨迹，确认首槽原件与本次进程的回执一致。复用冷启测试的画面与输入判据，星潮入战并通过前两波，星港核对英文地面和换语响应。退出后再离线复算，失败时保留原件。试验不改正式包、不伪造回执，不覆盖首次候选 B 的同步选槽提交。
