# Windows 玩家进程内存峰值与 CPU 时间

这是 [PLROUND-03](../../../../specs/012-game/work.md) 的补充测量。按[收件复验](../receipt/README.md)核对 A01、B02、独立交接单和运行环境。测量前按[计时约定](../../../../specs/012-game/data-model.md#cost)在仓外记下机器、版本、分辨率、负载、样本数和缓存条件。使用 Windows x64、Python x64 3.11+，独占桌面与 GPU。脚本只在显式 live 模式启动两个游戏。无须更改安装、网络或 CLR 配置。

## 在仓库根运行

将 `$parent` 设为存有 `release01` 和 `release01.json` 的仓外目录，`$net` 设为已核对的 x64 dotnet.exe 路径，要求 Microsoft.NETCore.App 10.0.16。选用两个全新同级短目录。先按收件指南做 verify 和 prepare，再独占桌面做下面的测量。保留失败目录，换新路径复测。

~~~powershell
$tool = 'tests/play/desktop/metrics/measure.py'
$inputFiles = @('--release', (Join-Path $parent 'release01'), '--pins', (Join-Path $parent 'release01.json'))
$out = Join-Path $parent 'live01'
$metrics = Join-Path $parent 'met01'
python -I -B -S -X utf8 $tool live @inputFiles --dotnet $net --out $out --metrics $metrics --exclusive-desktop
if ($LASTEXITCODE) { throw '保留本轮记录并检查失败步骤' }
~~~

分别保存控制台的 reviewPin 和 metricsPin，独立交给复核人。先按原收件规则复验画面，再核对六份原始计数与汇总。复核不启动游戏。

~~~powershell
python -I -B -S -O -X utf8 tests/play/desktop/receipt/receipt.py replay @inputFiles --evidence (Join-Path $out 'evidence') --review (Join-Path $out 'review.json') --review-pin $reviewPin
if ($LASTEXITCODE) { throw '收件证据未通过' }
python -I -B -S -O -X utf8 $tool verify --metrics $metrics --out $out --report-pin $metricsPin
if ($LASTEXITCODE) { throw '计数复算未通过' }
~~~

## 计数边界

[measure.py](measure.py) 复用原收件流程。每款游戏各运行 A、B、B 三个进程。窗口就绪后用健康记录中的进程号打开只查询和等待的句柄，核对可执行文件与进程创建时间，同一句柄保留至正常退出。计数单独写入 metrics，原收件记录保留在 out。每份原始记录包含窗口就绪、请求关闭前、进程终止后三组 GetProcessTimes 和 K32GetProcessMemoryInfo 计数。复核将健康记录与进程、代次、事件日志和原始截图计时区间逐项关联。

- `peakWorkingSetBytes` 和 `peakCommitBytes` 取进程退出时的系统最高水位，单位为字节，含启动及退出。`kernelNs`、`userNs` 是进程全部线程累计处理器时间，原始计数单位为 100 纳秒，换算不提高精度。
- `readyToCloseNs` 是窗口就绪至请求关闭前的单调时钟差，含等待、截图和用户操作模拟。`readyToCloseCpuNs` 是这段区间内进程的内核与用户时间增量。阶段 0 包含暂存，星潮阶段 1 包含完整八波。三次运行负载不同，不能将其相减推断更新成本。
- 未测托管或原生分配、GC 停顿、帧间隔、真实呈现间隔及 GPU 内存。该报告不证明断网、独立机器或完整交付验收。

运行 `python -I -B -S -X utf8 -m unittest discover -s tests/play/desktop/metrics -v` 可执行离线反例和 Windows 控制台子进程自测，无需打开游戏。
