# Windows CoreCLR 离线消费者

图形联调另见[Windows 同源绘制消费者](render/README.md)。其中的 Game.cs 和 native.cpp 由[Web 对照](../web/render/README.md)原样使用，覆盖两代应用和完整回读。

这是 TEST-010-06 的仓外扩展检查，供 TEST-010-13 前置调查使用。仅在 Windows x64 上使用本地 SDK 和 CoreCLR。没有正式窗口、D3D12、真实输入设备、绘制、设备恢复、资源换图、时延或发布结论。它不改变任何任务状态。

## 构建和运行

要求 Windows x64、VS 2022 Build Tools、.NET SDK 10 和对应的 x64 host pack、Python 3.11+、CMake、Ninja。工具链初始化和本地 .NET 检查复用 NovaEngine 仓库里的测试工具。编译消费者只依赖经安装的 SDK。保留仓外新目录，先核对 Windows-CoreCLR 预约。以下命令在 NovaEngine 根目录执行。

~~~powershell
$source = 'tests/library/language/desktop'
$work = 'F:/NovaRuns/LBLANG-02/desktop/run-1'
$repo = (Get-Location).Path
python -B "$source/build_sdk.py" --repo $repo --work "$work/provider"
python -B "$source/build_desktop.py" --repo $repo --prefix "$work/provider/installed" --work "$work/build"
python -B "$source/check_desktop.py" --repo $repo --build "$work/build" --work "$work/check"
python -B "$source/exercise.py" --build "$work/build" --work "$work/exercise"
python -B "$source/replay_receipts.py" --build "$work/build" --work "$work/exercise"
python -B "$source/verify_changes.py" --repo $repo --build "$work/build" --work "$work/changes"
~~~

若脚本放在仓外，将 $source 设为实际脚本目录。每一步检查退出码。各命令保留运行输入、构建清单、受测程序及原始输出。重跑要换新目录。所有 .NET 构建使用本机的 .NET 10 host pack 和无包源 NuGet 配置，关闭编译服务器。构建最多两路。只运行受信且同次构建的游戏程序集。Host 不负责鉴别外部提交的程序集签名。不要用它加载陌生二进制。

## 对照和判据

- Runtime、Halo、Language、CoreClr 在一个干净前缀重建，组装时以另一个位置的安装包配置。原生控制组的前缀排除 CoreClr 适配器，消费相同的 Language C ABI。链接图、导入表、当前进程模块和实际 hostfxr 跟踪分别检查。两种运行都没有链接其他游戏脚本系统或图形库。
- 一个成功进程内依次建立三代应用。输入通过公开的 QueueInput 进入，RouteInput 返回 UI 和游戏各一条独立回执。游戏的指令触发一项服务请求，按 BeginFrame 截点在下一帧通知，游戏通过真实 SDK 读写 Halo。C# 路径调用 Session。这里验证的是异步结果，不提供本帧原始按键 API。
- 第一代观察不透明度百分数 100、25、75。挂起撤销未交付输入、拒绝开帧，恢复后仍要显式取焦点。旧输入代次拒绝，下一帧 elapsedNs 归零。第二代在第 2 帧暂存后注入失败。C# 异常在托管边界转成状态，原生对照返回失败。失败帧仍关闭，拒绝后续开帧。第三代以另一顺序恢复，观察 100、75、25。上代请求不能进入下一代，每代最后一项均取消一次。
- 另验缺四类启动输入，在预期加载阶段拒绝，下一次恢复在新进程执行。改游戏源码的测试只改一项常量，检查两次相关读回改变且宿主原件不变。错版绑定在首次业务调用前拒绝。完整顺序、进程身份、托管运行时、回调、收尾和恢复均有自动断言。
- 原生和托管只读回项目模型字段。没有提交或检查 GPU 像素。时钟使用受控的纳秒时间戳，不能用作性能数据。对照组仍使用生成的 C SDK，尚需在正式平台验证纯原生 C++ 入口、硬件绘制和真实操作事件。
