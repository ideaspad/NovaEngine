# Windows 玩家 .NET 计数器

用于 PLROUND-03 的独立观测。只在已获准独占 Windows 桌面时由验收程序绑定本轮自己启动的 .NET 10 玩家进程。读数来自 System.Runtime 计量表；以正式包原件启动，不修改玩家目录、运行时、网络或 SDK 设置。采集本身有开销。若进程不支持诊断、连接失败、出现事件丢失或游戏已退出，应保留原始输出并记录缺测。

## 从源重建读数工具

在仓库根执行。使用隔离的新工作目录、x64 Python 3.11+、.NET SDK 10.0.405 和 Microsoft.NETCore.App 10.0.16。先从官方 NuGet 取得 dotnet-counters 10.0.750501，核对授权的离线副本也可使用。下列三个变量请换成实际路径。包下载和签名校验留在构建机，不要在独立离线验收现场装工具。

~~~powershell
$work = 'E:/NovaFix90-runtime'
$dotnet = 'C:/NovaRFFlowRun/private/dotnet.exe'
$reader = Join-Path $work 'rebuild03'
$package = Join-Path $work 'dotnet-counters.10.0.750501.nupkg'
$src = 'tests/play/desktop/runtime_counters'
$env:DOTNET_CLI_HOME = Join-Path $work 'cli'
$env:DOTNET_CLI_TELEMETRY_OPTOUT = '1'
& $dotnet nuget verify $package
if ($LASTEXITCODE) { throw '检查 Microsoft 与 NuGet 签名' }
python -I -B -S -X utf8 "$src/build_reader.py" --package $package --dotnet $dotnet --out $reader
if ($LASTEXITCODE) { throw '检查工具包、SDK 与版本' }
python -I -B -S -X utf8 -m unittest discover -s $src -v
~~~

[构建器](build_reader.py)核对原包 SHA-256，提取读数工具所用的微软官方程序集。构建仅供独立测量，不分发给玩家。10.0.405 原始 csc 编译使用的工具 DLL 目标为 net8.0，产生 CS1701 版本匹配提示。为与外部 QPC 同域核对，[采集器](ReadCounters.cs)使用 TimeStampQPC 而非事件流相对时刻，对应两条 CS0618。保留构建日志，需在使用的 .NET 10 环境实际采集并回读。

## 实测和回放

复用原[玩家窗口](../../flow/player/player_window.py)驱动和独立路线。将 tests/play/desktop/runtime_counters 加入测试进程的导入路径后使用以下调用。player 必须是已成功进入该 Window 上下文的对象，out 取未创建的仓外目录，与玩家原件和原有采集目录分开。每次新进程单独记录。进入计数上下文后开始原负载，退出时玩家必须仍在运行。计数器两端需等待采样，不要将其插入已开始的定时动作序列中。

~~~python
from collect import attach

with attach(player.pid, player.exe, out, dotnet=dotnet, tool=reader / 'ReadCounters.dll'):
    run_original_actions(player)
~~~

report.json 与报告摘要在正常退出时生成。单独保管报告和原游戏 capture.json 的独立摘要。复算只使用原始证据，示例中四个参数由验收人提供。

~~~powershell
python -I -B -S -O -X utf8 "$src/collect.py" --verify $out --pin $reportPin --capture $capture --capture-pin $capturePin
~~~

[回放工具](collect.py)核对同一可执行文件、PID、启动时间、健康记录、原始采样和操作时间。应另跑原游戏的像素、账本及业务复核。若只检查控制台采集器自测，省略最后两个选项即可，不能据此签收玩家行为。

## 读数口径

- 250 毫秒为请求的采样周期。使用工作区间之前最后一个完整样本、之后第一个完整样本，数组位置从零起。窗口边界以 perf_counter_ns 和同机 QPC 对齐，leadMs、tailMs 和 largestIntervalMs 分别报告边界额外时间和最大观测间隔。保留原始 counters.jsonl 和 interval.json。
- allocatedBytes 为进程托管总分配计数之差。pauseMs 为 GC 暂停累计秒数之差转为毫秒。collections 为各代集合计数之差。读数包含监测引起的额外工作，不据此推算单帧或业务净开销。
- maxObservedLastGcHeapBytes 为每次观测的最近一次 GC 各堆大小之和取最大值，maxObservedLastGcCommitBytes 为最近一次 GC 报告的提交量取最大值。没有发生过 GC 时可为零，不能解释为实时堆为空。进程工作集见[独立进程测量](../metrics/README.md)。
- 此处不测渲染顺序、屏幕显示时间、原生分配或网络隔离。完整交付按[工作表](../../../../specs/012-game/work.md)分别复核。
