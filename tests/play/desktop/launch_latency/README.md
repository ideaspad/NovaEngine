# 星潮首次入战的托管编译成本

[任务](../../../../specs/012-game/work.md) · [原作冻结记录](../../acceptance/origins/README.md) · [业务 B 预热](../../../../games/updates/Starfall/B/Application/Game/FlightStartup.cs) · [CPU 对照](measure.py)

原作的 Board 和正式应用的 Mission 都会在第一次入战调用 Flight、Simulation 和 Hud。机库与标题没有执行完整的战斗绘制。在支持动态编译的 CoreCLR 上，业务 B 初始化模块时先编译这三个类型直接定义的方法。预热不创建游戏实例，不执行玩法，不提交绘制命令，不修改 150 ms 的单帧推进上限。首次启动增加的成本和入战节省的成本分别记录。程序集首次加载之外，运行时仍可重新优化方法。

## 独立原作的验证方式

在仓库根用 Python 3.11+、.NET SDK 10.0.405 和 10.0.16 运行时执行。选择未使用的仓外目录。

~~~powershell
$dotnet = (Get-Command dotnet.exe -CommandType Application).Source
$run = Join-Path $env:TEMP ("flight-" + [guid]::NewGuid())
python -I -B -S -X utf8 tests/play/desktop/launch_latency/measure.py --dotnet $dotnet --out $run --pairs 16
~~~

两个构建都使用原作脚本、同版 SDK 生成的本地 ABI 夹具和同一组输入。第二个构建额外包含 FlightStartup.cs。每对各启动两个新进程，逐对交换顺序，不清操作系统文件缓存。samples.jsonl 保留每次原始结果，report.json 记录对应文件摘要、两套编译输入、命令摘要、中位数与最慢次。

- processToTitleNs 从发起子进程到收到标题按下后的就绪标记，含运行时启动、模块初始化和管道传输。没有开窗。
- launchNs 只计松开 LAUNCH 所在的一次 Board.Update。launchJitNs 与 launchMethods 是该次调用前后当前线程的 JIT 计数差。此处不计宿主提交、显卡和显示延迟。
- 第一次战斗绘制必须保留 55 条命令。原故障从松开 LAUNCH 到下一帧相隔 358.1404 ms。将这个间隔与 150 ms 分别交给独立实例，要求命令完全相同。随后按 100 Hz 走完第 2500 步，验证八颗水晶获胜，逐个进程比较整段命令流的 SHA-256。
- 需要复测原作的实窗版本时，在独立导出的工程副本中将 FlightStartup.cs 放入 Scripts 再正常构建。此副本需单独核对输入，不能替代旧 S1 或原版记录。完整 B 按[更新手册](../../../../tools/cli/verify/round/README.md)打包，保留原 A。

首次异常的 WIN_SAMPLE 包含宿主、绘制和读回。CPU 对照只能量化可提前编译的开销，无法推断所有长帧的阻塞位置。仍需独立实窗复验首次战斗、下一帧时间和操作对应的实际逻辑步。

## 正式应用的验证方式

正式应用在机库接受松开手势，通过 World 切换场景，在提交前重读机库、核对版本后才交给 Mission。新版 A 的 [MissionStartup](../../../../games/Starfall/Application/Game/MissionStartup.cs) 提前编译 Game、Mission、Viewport、Body、GameObject2D 与 VfxPool。B 继承这个文件，另加独立原作可用的 FlightStartup，两个入口准备的类型互不重复。仅编译方法，不运行场景请求，保留实际提交点的内容检查。预热限于当前进程，不保存方法或资产缓存。

使用相同 SDK 和内容的星潮应用副本。pack 和 preview 分别测试，每次选择同一配置的模块。从待比较模块的独立构建记录取得各自 Game.Business.dll 的小写 SHA-256。下例中 `$app` 指向含 application.json 的副本目录，`$before`、`$after` 分别指向待测的 DLL，`$beforePin`、`$afterPin` 为对应摘要。

~~~powershell
$run = Join-Path $env:TEMP ("mission-" + [guid]::NewGuid())
python -I -B -S -X utf8 tests/play/desktop/launch_latency/application.py --dotnet $dotnet --app $app --out $run --rounds 16 --module before $before $beforePin --module after $after $afterPin
~~~

- 可传多组 `--module`，每轮轮换起始顺序。评估单个文件的影响时，分别在 A 和 B 的独立副本中构建含或不含 MissionStartup.cs 的同源模块，保留其余文件与编译参数。需要控制混合架构的核心调度时，加 `--cpu 8` 等本机可用逻辑处理器编号，仅固定每次诊断子进程。默认保留系统调度，两组结果分开记录。
- 每次从独立存档直接创建 Project.Game，传入应用原有的内容摘要和构建号。在 960 × 540 机库的 (480, 490) 按下、松开，再推进历史异常间隔。要求机库和飞机标签正确、首次战斗 55 条绘制命令，两帧命令分别在全部进程间一致。
- 计时结束后，各模块另开一次进程，在输出目录内单独复制内容。机库按下后独占打开该副本的 startup.pack 或预览工程的 nova.project.json，松开时必须仍在机库。释放占用并重新点击后必须正常入战，命令摘要须与未注入故障时一致。此组写入 recovery，独立于耗时统计。
- processToHangarNs 包含启动子进程和管道传输。createNs 从加载业务程序集计到对象创建完成。firstShownNs 从同一时点计到首次机库 Update 并调用 Presented 完成。first、press、launch 和 next 各自只计 Update，记录耗时、当前线程即时编译时间、方法数和托管分配。所有采样完成后再独立执行一次 ProjectScene.Prepare 得到 readNs 和 readBytes，不能直接从 launch 中扣除。
- 该检查绕开产品选版、确认和原生显示，仅比较业务层 CPU 行为。不会产生安装或呈现凭据。所有原始样本、输入摘要与中位数和最大值保留在输出目录。
