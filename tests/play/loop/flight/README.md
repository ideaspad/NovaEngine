# 《星潮》从机库到战斗再返回

本目录验证 [PLLOOP-01 和 PLLOOP-02](../../../../specs/012-game/contracts/loop.md) 的星潮部分。保持[原工程](../../../../games/Starfall/README.md)原样，新增的场景切换、返回按钮和验收驱动只在这里组装。机库来自 [S2 的三架飞船工程](../../edit/hangar/run.py)，战斗直接编译原作的 Simulation、Flight、Hud 和 Viewport。原入口 Board 只用作 CPU 对照。

## 一次复跑

在仓库根用 Python 3.11+ 和 .NET 10 执行。将输入目录和摘要替换成同一轮交付件，输出指定未创建的仓外目录。以下是本机第三版候选的 PowerShell 示例。

~~~powershell
python -I -B -S -X utf8 tests/play/loop/flight/run.py --candidate E:/NovaS3-typefactory-check/candidate3 --runtime-pin 1b56593744b2e8614df142df46db39344d2356c8002552a0dc9ebc96d70f2f42 --cases C:/NovaS2-Hangar-SDK3/round1 --cases-pin 39b5eadca352be291713ff0ad7475a41b5f1893fb3f295730858c238ae96d511 --dotnet C:/NovaRFFlowRun/private/dotnet.exe --out E:/NovaS3-Endurance/baseline3
~~~

- `--candidate` 指向含 RuntimeSDK、preview-Starfall/client、pack-Starfall/client 的父目录。`--runtime-pin` 是 RuntimeSDK/runtime-sdk.json 的 SHA-256。加载器从包内 Authoring/SceneClient 读取。预览与发布各自引用同档的六个程序集。
- `--cases` 指向 S2 机库回归输出。`--cases-pin` 是其 result.json 的 SHA-256。读取 sources 和 player 下的 speed-80、sorted-80。发布版使用对应 contentRevision 和实际 Game.Factory.dll 的 SHA-256 作为 buildId。
- [入口脚本](run.py)保存命令、输入摘要、独立路线、各档构建日志与结果。每档 checks.json 含异常原因、请求、双装入和所有路线的结果。commands.jsonl 记录故障、边界及代表性路线逐帧输入、身份、状态、命令摘要。跨档逐行比较时排除各进程独有的会话、线程及已单独核对的内容版本。

CPU 用例没有窗口，FrameAccepted 仅代表本地消费了命令。result.json 的 presented 固定为 false。图片用例从原作 p/ship.png 异步读字节，按所属实例决定能否更新摘要。订阅用例是进程内回调。真实窗口显示、网络到账、账本和异机复验单独取证。

## 接入窗口

按 [Checks.csproj](cpu/Checks.csproj) 的引用组装。只编译本目录顶层 C# 文件、[机库绘制](../../edit/desktop/flight/HangarArt.cs)、星潮的四份原脚本和随包的 ProjectScene.cs。启用 AllowUnsafeBlocks，发布档另定义 NOVA_PACK_ONLY。使用 960 × 540 空目标，绑定原工程 p 主题的 16 个纹理槽。

1. 在同一线程创建 `new Live.FlightLoop(directory, pin, buildId)`。预览档省略后两个参数。用零时长无输入帧调用 Step，成功呈现后调用 FrameAccepted。后续每次 Step 同样在呈现成功后确认。额外视口调用 Redraw，重放每条含 10 个 uint 的绘制命令，不再推进模拟、输入或特效。
2. [FlightRoute](FlightRoute.cs) 的 Click 和 Wait 生成输入。Move.WriteInput 写入至少 17 个 uint，按键为同帧成对的 Capture、Uncapture，指针编号 1。移动时间取 ElapsedMs，转换成纳秒传入 GameFrame。保留 Accepted 返回的戳，延后处理输入时交给 Step 的第二个参数。
3. 进入 Playing 后按顺序消费 `FlightRoute.Play(loop, "LRLRLRLR", pause: true)`。每个 Move 只推进一帧。到 Won 或 Lost 后点击 Return 装入新机库，也可点击 Replay 用原作逻辑重开。Outcome 只报告一局的胜负，Overlay 在绘制末尾调用。回调若要求退出，RequestExit 会让当前帧收尾，丢弃未提交命令并抛出 OperationCanceledException。宿主负责释放 FlightLoop。

| 操作 | 设计坐标 |
| --- | --- |
| Launch 或 Return | 480, 490 |
| Pause | 902, 45 |
| Resume 或 Replay | 480, 366 |
| L 或 R | 336, 446 或 624, 446 |

## 验证边界

- [故障和竞争](cpu/Failures.cs)保留旧入口在 Update 内直接装入的 E3 反例。新路径先登记意图，第二个行为执行后才启动提供者，发布只在 EndFrame。HoldNext 可延迟候选，用 Complete 或 Cancel 传请求号。FaultNext 可取 missing、verify 或 awake。前两者保留机库，最后一种在已提交的 Flight 中停留，需点击 Return 显式恢复。另测交错完成、退出后归还、推进异常和绘制中断。连续 41 次延迟出发时须保留所有未归还候选，全部归还后的帧末将诊断记录缩减至 32 项。
- [场景与输入](cpu/Handoffs.cs)在一个 World 内装入两份同源机库，核对放置 16、17、18 在半秒后分别移动 20、20、40 像素，重排后仍按身份判断。主机库预览在半秒处停止计时。进入战斗后每帧最多取 150 毫秒，换道需 20 步。暂停跳过 Advance，仍执行 EndFrame。返回后旧输入、图片和订阅须全部失效。
- [战斗判据](cpu/Routes.cs)用[独立计划](../../acceptance/starfall/routes.py)检查 256 条稳定路线及首波中途换道。逐帧对照原 Board 的原有命令，结算只多 9 条返回按钮命令。复盘输入使用原作的 PLAY AGAIN，核对新船身份、左道、零水晶、三条命和护盾。

## 连续试玩与资产读取记录

[耐久测试](endurance/verify.py)另读[窗口记录](../../view/desktop/window.py)。指定同时含 flight-Starfall-preview 和 flight-Starfall-pack 的目录，检查两份 client/observed.json 的摘要和呈现回执。相邻观测的时间差包含截图、输入等主机开销。CPU 回放用这些差值模拟不均匀时步，不能据此估算实际帧率。运行该命令无需开窗口。

~~~powershell
python -I -B -S -X utf8 tests/play/loop/flight/endurance/verify.py --observations E:/NovaS3-1dc/full03 --candidate E:/NovaS3-typefactory-check/candidate3 --runtime-pin 1b56593744b2e8614df142df46db39344d2356c8002552a0dc9ebc96d70f2f42 --cases C:/NovaS2-Hangar-SDK3/round1 --cases-pin 39b5eadca352be291713ff0ad7475a41b5f1893fb3f295730858c238ae96d511 --dotnet C:/NovaRFFlowRun/private/dotnet.exe --out E:/NovaS3-Endurance/endurance3
~~~

[同一会话](endurance/Program.cs)默认往返机库 512 次，中途在一个机库停留 82,000 帧。战斗用两个交错指针按住、拖出和松开，覆盖未松开换道时暂停、切回、重玩和返回。另注入零时长和长停顿，检查每帧模拟上限、重复结算及重绘。按档记录 samples.jsonl，强制回收后观察旧场景和任务的弱引用。最近 32 条转场记录可保留 16 轮对象，另给当前调用栈留一轮余量。进程工作集和托管存活字节用于诊断，不能当作固定的内存预算。

[读取测试](endurance/ReadTrace.cs)在仓外副本中校验完整读取和部分失败。预览档首次准备读 5 个文件，连续校验 2,048 次后，读取明细可完整还原为 10,245 条。每轮校验仍会重读文件。[SourceStore](../../../../engine/asset/preview/SourceStore.cs)把相邻相同的文件序列存一次并计次。重复失败 2,048 次也只多一段，交替触发两种不同前缀的失败 64 次会多 64 段。恢复原文件后核对顺序、字节和目录条目，下一次 Prepare 清空上一轮记录。预览档 trace.json 保留各阶段实际结果。

**空间边界**　连续相同的校验只增加次数。若每次读取顺序或失败位置都不同，存储量随各段路径总数增长，没有固定上限。主动查询 Reads 时仍须分配完整历史数组，长会话应按需读取。
