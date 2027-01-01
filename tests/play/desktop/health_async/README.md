# Windows 首帧确认与健康记录

本机 CPU 专项覆盖 [BusinessBoot](../../../../hosts/windows/application/boot/BusinessBoot.cs) 和 [BusinessFormat](../../../../hosts/windows/application/boot/BusinessFormat.cs)。[恢复契约](../../../../specs/012-game/contracts/recovery.md)要求首次有效业务帧后才确认本次尝试。实时窗口在窗口线程同步确认选择，随后由后台任务写入一次本机诊断。受控步进仍同步写诊断。

[启动器](../../../../hosts/windows/application/Launcher.cs)的调用次序也纳入复核。夹具使用替身存储器，验证没有尝试号时不启动准备任务，实时首次尝试只在后台准备一次，准备未结束时禁止确认，受控会话不准备。建窗前结束准备，首帧后再提交选择。实际日志的写入、复读和故障裁定由选择器专项验证。

## 复跑与复核

在项目根使用 Windows x64、Python 3.11+、.NET SDK 10.0.405 和 CoreCLR 10.0.16。先预约全新仓外目录。驱动在该目录保存编译输入、受测程序集、命令、八个独立进程的日志、用户目录和汇总。编译关闭外部包源和共享编译服务，隔离用户目录与缓存。

~~~powershell
$runner = 'tests/play/desktop/health_async/run.py'
$net = 'C:/NovaRFFlowRun/private/dotnet.exe'
$out = 'E:/Nova94-health/run02'
$run = python -I -B -S -X utf8 $runner --out $out --dotnet $net
if ($LASTEXITCODE) { throw 'CPU probe failed' }
$pin = ($run | ConvertFrom-Json).pin
python -I -B -S -X utf8 $runner --out $out --verify $pin
if ($LASTEXITCODE) { throw 'CPU evidence changed' }
~~~

只读复核时用交接方独立保管的 `summary.json` SHA-256 和原输出目录，执行最后的 `--verify` 命令。不启动 .NET。复核会将受测源码和驱动与同版工作区逐字节比较，检查插入点、调用分支、线程归属、文件清单、回执字段、游标、运行日志和汇总。

## 八个用例

[独立夹具](Probe.cs)调用实际启动类，代替安装和业务实例装载，用测试存储器记录调用线程、尝试号和确认次数。仅在仓外启动类副本中插入观测点。原写入、两次强刷和换名顺序不变。控制线程在写入临时回执后、首次强刷前拦住写入者约一秒。实时用例必须在开闸前返回并完成 100 次轮询。退出路径必须等到放行。测试以闸门先后顺序判断阻塞，耗时仅供排查。

| 用例 | 必须观察到的结果 |
| --- | --- |
| command | 调用线程同步等待写入完成，发布槽 00 并更新游标 |
| live | 同步确认后由另一线程写入，轮询消费完成的任务 |
| close | 轮询时写入尚未完成，立即退出仍等到实际写入完成 |
| command-move | 独占正式位置，原调用同步报告拒绝替换 |
| poll-move | 释放闸门后轮询收到写入线程的原始异常 |
| close-move | 退出等待失败任务并传播原始异常 |
| store-failure | 同步确认失败直接传播，不生成诊断和游标 |
| abort-startup | 后台准备未完成时中止启动，退出须等待准备结束再清理本次草稿，选择提交和诊断写入均为零 |

三次替换失败均用 Windows 文件共享实际阻止换名，检查异常对象相同、正式占位文件为空、临时回执完整、游标未前移。除启动中止外，七例均拒绝未启动、零提交号和重复确认。再次轮询和重复释放不会重复传播错误，存储器只收到一次确认。

[帧循环](../../../../hosts/windows/application/FrameLoop.cs)只做调用位置检查。本试验不创建窗口，不测 GPU、实窗首次可见反馈、磁盘掉电或真实应用启动耗时。使用人工提交号 17，不签发或装载业务。实际选择记录与冷启恢复另由[六个强停点](../store_cut/README.md)和[提交故障](../commit_outcome/README.md)验证。
