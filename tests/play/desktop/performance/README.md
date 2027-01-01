# Windows 双游戏诊断帧对照

[PLROUND-03](../../../../specs/012-game/work.md) · [运行口径](../../../../specs/012-game/data-model.md) · [星潮实窗](../fall_pack/README.md) · [星港实窗](../port_pack/README.md)

## 范围

[构建工具](build_probe.py)核对封存的 A 构建、B 更新及 SDK 摘要、两个发行目录的文件清单、双方有效项目源码和本批编译器版本。对照当前仓库的 FrameLoop 与 Surface 后，只在仓外 SDK 副本加入[逐帧计数](FrameMeter.cs)。两个版本的业务模块均按相同的诊断宿主摘要重新编译，使用同一个新建的本地测试签发身份。保留原安装与原签发目录。仓外诊断件只作本机成本分析，私件目录不得外发。

[驱动](pair.py)沿用零参数玩家窗口、输入、冻结操作卡、像素判据、进程健康回执、业务选择日志和账户复算。星港运行 baseline、staged、cold 三窗，取首尾两窗从 zh-down 到 settled，涵盖落稳前共同操作。staged 的最小化、更新和恢复独立记录。星潮用两个新档运行 a8 和 b8，从 launch-down 到 retry，包含八波、结算、领取、反馈和再开。两版均需操作名称、动作、逻辑坐标、画布及客户区尺寸逐项相等。任一判据失败时保留试验目录，另选新目录重试。

## 运行与复查

在仓库根使用 Windows x64、D3D12、Python 3.11+ 和本批 .NET SDK。每款游戏分别设置变量。原始 `$original` 含 build.json、app 和 work/game，`$update` 含 update.json、candidate 和 work/game。`$sdk` 是同批 NovaApplicationSDK。三个输入摘要来自独立交接。`$dotnet` 指向 dotnet.exe，`$oracle` 指向冻结的 cards 目录。`$probe`、`$out` 为不同的仓外新目录，`$summary` 为另一个仓外新文件。生成命令打印的摘要交给下一步骤。签发工具生成的本地身份只适用于诊断件。

~~~powershell
$case = 'tests/play/desktop/performance'
python -I -B -S -X utf8 -m unittest discover -s $case -v
python -I -B -S -X utf8 "$case/build_probe.py" --original $original --build-pin $buildPin --update $update --update-pin $updatePin --sdk $sdk --sdk-pin $sdkPin --dotnet $dotnet --out $probe
~~~

登记独占 Windows 前台和 GPU 后，将上一步的 diagnostic.json 摘要设为 `$probePin`。采集时保持桌面空闲。

~~~powershell
python -I -B -S -X utf8 "$case/pair.py" live --probe $probe --probe-pin $probePin --out $out --oracle $oracle --dotnet $dotnet --exclusive-desktop
~~~

将采集输出的 reportPin 设为 `$pairPin`。以下步骤均离线复算，先复核 pair.json、操作序列、画面、签发与全部逐帧文件，再读计数。将首次报告的 SHA-256 交给复核人作为 `$summaryPin`。

~~~powershell
python -I -B -S -X utf8 "$case/summarize.py" --probe $probe --probe-pin $probePin --out $out --oracle $oracle --report-pin $pairPin --save $summary
python -I -B -S -X utf8 "$case/summarize.py" --probe $probe --probe-pin $probePin --out $out --oracle $oracle --report-pin $pairPin --check $summaryPin
~~~

## 判读

- 在统计命令追加 `--observe-actions` 可单列松开起飞、降落或领取后 300 ms 相交帧中最长一帧的总耗时和提交前耗时，并关联星潮首次显示 OWNED 的采样时间。起点偏移为负时，该帧在发送消息返回时已开始。此对时只描述时间重叠，无法定位具体 I/O 或驱动调用。该选项不会改变原摘要。
- 每个玩家进程结束时才写出独立的 tmp/frame-meter.json。最多记录 8,192 个成功帧，超限或换线程即失败。进程号、精确启动时间、首帧完成序号、时钟边界、顺序和累计计数均需通过校验。
- QPC 记录消息泵与限速后的帧起点 Start、调用 Submit 前、最后一次成功 ViewDraw 返回 Draw、完整提交返回 Surface、业务 Presented 与首次确认后的 End。Draw 含原生绘制提交、读回和 Present 路径。Surface 另含必要的投影和客户区绘制。遮挡重试保留在耗时内。这些时间戳均无法证明 DWM 合成或屏幕实际扫描时刻。
- [统计工具](summarize.py)分列全程 whole 和同负载 matched。后者只取从首次操作开始到终点画面采样之间的完整帧。N 帧有 N−1 个相邻间隔和 N 个工作时长。单位为纳秒，按升序第 ⌈N × p⌉ 个样本取 P50、P95、P99，另列最大值。全程保留启动、停顿、等待和最小化引起的长间隔。
- 分配统计为全托管进程和帧线程累计分配字节。GC 暂停为运行时报告的累计暂停增量，按代列出回收次数。逐帧差值含帧间等待，首帧从计数器初始化后起算，匹配片段从前一完成帧的计数起算。峰值工作集和分页内存取自写出 JSON 前的进程峰值，含启动与固定记录缓冲。没有扣除计数操作、实窗取样的开销。原生分配、显存、实体呈现及正式包外侧计数须另测。

## 第二版分段计数

构建时追加 `--detailed`。v2 在仓外副本另改 Launcher，保持零参数入口和原业务代码。默认构建继续提取 v1 源码，校验上版源摘要并可复算上版记录。每个 v2 进程预留 32,768 帧和 32,768 个指针事件，支持 120 Hz 连续 3 分钟。未提供环形覆盖，超出会拒收。峰值内存包含约 24 MB 的记录缓冲和运行时开销，不能直接与 v1 或正式包相比。

- 原始 `startup` 和 `samples` 为一维数组。按 `startupStages` 或“帧序号、sampleStages”顺序分组，每组依 `sampleFields` 顺序读取。时间为 QPC，CPU 为 GetThreadTimes 与 GetProcessTimes 的内核加用户时间（单位 100 ns，实际变化粒度较粗）。另列 QueryThreadCycleTime 的线程周期，不按固定主频换算时间。CPU 样本为零不代表线程没有工作。采集顺序为 QPC、CPU、周期和 CLR 计数器，分段包含计数开销。线程间并发会使进程 CPU 超过墙钟。
- 启动覆盖 Main 首个测点、缓冲初始化、准备安装验证、完成验证、创建业务、业务启动、窗口构造及 Play。主程序进入 Main 之前的 CLR 等开销只能通过外侧发起启动至首帧 Surface 的总墙钟观察。首帧 Surface、业务 Presented 与启动确认分别保留。明细中 `StartToUpdate` 包括计时和输入准备，`UpdateToSubmit` 含实际 Update，`SubmitToDraw` 包含遮挡重试，`DrawToSurface` 包含可能的缩放、绘制与窗口校验，`SurfaceToPresented` 含业务回调，首帧的 `PresentedToEnd` 含健康确认。
- `edges` 在宿主打包输入时记录，核对原实窗 down/up 顺序与逻辑坐标。FrameIndex 从 0 开始，关联成功帧的游戏时钟 ClockNs、推进量 ElapsedNs、原生帧号、完成号、设备、批次和调用数。Attempts 为原生绘制返回次数。上版 `--observe-actions` 以发送消息返回为准。v2 的 `detail.inputFrames` 以实际收到输入的帧为准，另给出从此帧开始 300 ms 内所有帧起点对应的工作时长分布。只包含一帧时，不推算相邻帧间隔。短窗口需同时看样本数、最大值和分段。
- 持有外部签收摘要且已核实实窗与玩法的驱动可通过 `runpy.run_path("tests/play/desktop/performance/summarize.py")["evaluate_detailed"]` 取得函数，调用 `evaluate_detailed(meter, trace, warmup=30, duration=120)`，默认从 trace.ready 预热，可传 `origin` 指定更晚的 QPC 秒数。结束前留出至少一帧，让最后完成时间覆盖终点。报告 `plateau` 只取边界内整帧，列出计数、阶段和最长帧。采样期不足直接拒收。计数器本身无法证明玩法正确。

## 失败样本

单个 v2 实窗失败时保留捕获目录，在 `$run` 下独立取得 capture.json 与 tmp/frame-meter.json 的摘要。以下命令复核失败窗口启动、进程和帧计数。已有健康回执时同时复核版本及业务摘要。启动早于回执失败时只列实际存在的阶段，不补全缺失数据。保留的输入前缀可用于定位中断。报告始终为 `accepted=false`，既不替代成对运行，也不作成功样本。

~~~powershell
python -I -B -S -X utf8 "$case/summarize.py" --probe $probe --probe-pin $probePin --out $run --failed-capture-pin $capturePin --failed-meter-pin $meterPin --save $failure
python -I -B -S -X utf8 "$case/summarize.py" --probe $probe --probe-pin $probePin --out $run --failed-capture-pin $capturePin --failed-meter-pin $meterPin --check $failurePin
~~~

宿主只在有序退出时落盘。强停、断电、进程崩溃等造成原始文件缺失时保留现场，无法据此重建帧。
