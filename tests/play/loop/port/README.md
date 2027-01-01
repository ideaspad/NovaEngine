# 星港双会话回放

[PLLOOP-02](../../../../specs/012-game/contracts/loop.md) 用同一套操作核对[原版工程](../../../../games/Starport/Starport.csproj)和接入[按钮皮肤](../../view/starport/PortView.cs)、[喷焰计数](../../view/plume/Plume.cs)后的预览版与交付版。运行 Windows x64 CPU 测试，无窗口。测试宿主提供指针边沿和展示回执，未使用设备输入、GPU 或业务更新 B。

## 复跑

从仓库根执行。需要 Python 3.11+、Visual Studio 2026 的 x64 C++ 工具链、CMake 4.5 和 .NET SDK 10.0.405（含 10.0.16 x64 运行时和宿主头）。使用可信的 S1 和 [S3 运行包](../../../../sdk/packaging/runtime/GUIDE.md)，输出填仓外新目录。

~~~powershell
$sdk = (Resolve-Path '../NovaSDK').Path
$bundle = (Resolve-Path '../candidate2').Path
$net = (Get-Command dotnet.exe).Source
$out = Join-Path (Split-Path $PWD.Path) ('PortLoop-' + [guid]::NewGuid().ToString('N'))
python -I -B -S -X utf8 tests/play/loop/port/run.py --sdk $sdk --dotnet $net --candidate $bundle --out $out
if ($LASTEXITCODE) { throw "检查 $out 的日志和首个差异" }
Get-Content -LiteralPath "$out/result.json" -Raw | ConvertFrom-Json
~~~

`--sdk` 指向含 `sdk.json` 的原安装。只跑原版时省略 `--candidate`。S3 目录中需要 `RuntimeSDK/`、两个会话 `preview-Starport/` 和 `pack-Starport/`，以及 `presentation/` 下的两个同名目录。保留每个会话及表现库旁边由生成命令返回的同名 JSON 回执。驱动核对安装摘要并调用安装版 `runtime.py check`，再核对实际引用的 DLL。切换到新安装时用 `--sdk-pin` 和 `--runtime-pin` 传入另行确认的摘要。可用 `--cmake` 指向指定程序。可选 `--types` 接受 S2 星港预览构建根，额外复验接入当前 UI 源码的过渡版本。

## 证据怎么读

- `base/` 用未改的游戏脚本和工程文件，在仓外副本中追加[驱动](Driver.cs)，从原版 `Game.Enter` 启动。预览和交付复用[适配步骤](../../view/starport/stage.py)，通过 `GameHost.Bind` 为每次启动创建独立 `Port`。两档直接引用各自的 `SceneClient.dll` 和 `Nova.Ui.dll`。预览核对项目的 JSON 读集，交付读 `delivery/` 并核对工厂和目录摘要。按钮取自加载时的组件快照。此处用注册号区分 UI 的归属，场景常驻和卸载由其他用例验收。
- [CPU 宿主](host.cpp)验证语言布局并转交同一帧的输入与绘制缓冲。两局在同一线程交错执行，另起两个进程分别单跑甲乙。每种视口都让甲单独飞行、空中切语言、按住降落后失焦。挂起八秒后先拒绝一次展示，确认新画面后交还旧释放。原版由宿主扣除挂起时间，集成版首帧收到完整间隔，由游戏恢复逻辑阻止补算。
- 对比换字、实际降至地面、下一帧立即再次起飞和余焰消退。乙保留自己的按压贯穿甲的重开。重用甲的槽位后投递旧帧、错代次、错注册号、旧请求及迟到停止。SDK 报 `Stale` 时，输入和绘制调用均应为零。集成版另给新实例投递旧展示回执。
- `events.json` 是输入表。各档 `trace.jsonl` 每行保留原请求、回执、调用次数、每精灵十个字的绘制命令和可用的控件与喷焰观测。`only-1.jsonl`、`only-2.jsonl` 是单独进程对照，只对进程内分配的实例号做一一映射。跨档对比全部绘制命令，两个集成档还对比除已独立核对的内容版本外的所有观测。
- [判据和故障反例](cases.py)独立计算高度、粒子出生和寿命。首个升空步故意给两秒间隔，游戏只取 125 毫秒。此后进入 120 Hz，预热后 120 帧逐帧检查喷嘴下方左右可见粒子。大步起始时记录容量丢弃，纯 120 Hz 用[独立喷焰回归](../../view/plume/README.md)核对。顶层 `result.json` 列出输入和代码摘要、单跑与交错记录、逐档结果和首个反例定位。
