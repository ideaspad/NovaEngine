# 星潮玩家包八颗草稿的实窗慢写诊断

PLROUND-03 使用独立的仓外诊断版复现[飞行预写](../badge_early/README.md)中一次私有强刷前的延迟。测试版只用于本机。保持原 SDK、游戏、签名工具、公开校验器与发行物不变，不升级已有安装。诊断版的身份、存档、计时和报告均独立。停用时退出该次进程，继续使用原发行物。诊断私件留在实验机，不提交或移交。

仅在 A 与 B 的工作副本中给八颗草稿的第一份待定凭据加标记。在原有写入完成、真实强刷尚未开始的间隙，工作线程等待至少 3,800 ms。保留原强刷、锁内重算、逐文件比对、复用、发布和复读。核验实际阻塞范围内的帧、同一请求的账目和首次可见反馈。人工睡眠无法代替真实设备故障或整盘拥塞。结果与发行版、普通帧计数版分开记录。

## 构建与核对

从仓库根运行，使用 Windows x64、Python 3.11+ 与本批 .NET SDK。`$public` 为公开交接单，旁边须有原始 authors.json 和 matrix.json。`$release` 为该批 CPU 交叉复核的 bc 记录。`$original` 与 `$update` 分别为带 work/game 的星潮玩家 A 构建与签发后 B 更新目录。`$sdk` 是同批应用 SDK。五个输入摘要均须独立取得。为 `$probe` 分配全新仓外目录。

~~~powershell
$test = 'tests/play/desktop/badge_slow_window'
$build = @('--public', $public, '--public-pin', $publicPin, '--release', $release, '--release-pin', $releasePin,
           '--original', $original, '--build-pin', $buildPin, '--update', $update, '--update-pin', $updatePin,
           '--sdk', $sdk, '--sdk-pin', $sdkPin, '--dotnet', $dotnet, '--out', $probe)
python -I -B -S -X utf8 -m unittest discover -s $test -p 'test_*.py' -v
python -I -B -S -X utf8 "$test/build.py" @build
~~~

保管输出的 diagnostic.json 摘要 `$probePin`。复核时在构建命令末尾加 `--verify $probePin`。该命令核对源文件、工具、独立签发身份和安装物，无须私钥。构建沿用[帧探针](../performance/README.md)的 v2 宿主计数和原 SDK 的完整复制与校验过程。[延迟观察器](Delay.cs)追加到两份仓外 BadgeAccount.cs 末尾，编译文件清单保持不变。A、B 共用本次新建的本地试验身份。

## 串行实窗与复核

独占预约 Windows 前台与 GPU，使用独立的 960×540 客户区。把 `$oracle` 设为冻结操作卡目录，`$out` 为独立的新仓外目录。仅此命令启动游戏。原[配对驱动](../performance/pair.py)按顺序为 a8、b8 分别开新档，原[实战判据](../fall_pack/README.md)核验八波、点击、账目、首次可见已领、反馈与重开。保管末行 reportPin 为 `$pairPin`。保留失败输出，复测另开目录。

~~~powershell
$pair = @('--probe', $probe, '--probe-pin', $probePin, '--oracle', $oracle, '--out', $out)
python -I -B -S -X utf8 tests/play/desktop/performance/pair.py live @pair --dotnet $dotnet --exclusive-desktop
~~~

把 `$summary` 设为另一仓外新文件。在每个进程独立的 tmp 目录保管 badge-delay.json 和 frame-meter.json。以下命令先调用原配对回放和逐帧复算，再核对延迟记录及其进程、起始时间、QPC 频率和请求号。首条命令保存两份延迟日志摘要和独立汇总，末行 pin 用作 `$summaryPin`。复验不操作窗口。

~~~powershell
$review = @('--report-pin', $pairPin, '--summary', $summary)
python -I -B -S -X utf8 "$test/check.py" @pair @review
python -I -B -S -X utf8 "$test/check.py" @pair @review --verify $summaryPin
~~~

- 每进程仅允许一次八颗草稿阻塞。在原始 QPC 时钟上，阻塞不少于 3,800 ms，准备完成早于领取松开消息发出。核对采用同一私有临时路径、完成五次发布，最终请求与原有三份存档复算相符。时间戳驻留内存，退出时统一写出，缺记录即不通过。
- `framesPerQuarter` 按开始时刻将完整落在阻塞期间的帧分成四个等长时间段，每段须有完整帧。`completeFrames` 采用原逐帧统计，首尾未覆盖部分分别列出。`actualFlushNs` 为人工等待结束到原强刷返回后的观察间隔，含调用开销。`overlap300ms` 复用原松开后 300 ms 相交帧数据。
- `ownedAfterSeconds` 取原连续像素采样首次看到 OWNED 的时刻，仍须在 750 ms 内。截图离散取样和宿主帧间隔均不能推断物理显示器的首次出光。诊断没有修改操作卡、业务门槛或签发规则。
