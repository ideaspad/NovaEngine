# Windows Halo 绘制消费验证

本项目供 TEST-010-06 与 TEST-010-10 的交叉检查。宿主和游戏使用正式安装包，资源读取复用 tests/library/resources/project 的示例文件适配。每次构建在仓外重新安放一套安装包。先编译和验证 CPU 路径，获得独占设备时段后再单独执行 D3D12。

## 复跑

从 NovaEngine 仓库根目录执行 PowerShell。需要 Windows x64、VS 2022 Build Tools、.NET 10 SDK 及对应的 win-x64 host pack、Python 3.11+、CMake 和 Ninja。路径均可替换。$graphics 指向图形测试的同一批已冻结 SDK 与 V05 数据，部分旧批次的安装路径是 windows/sdk。$work 使用新的仓外目录，各生成步骤拒绝复用已有目录。构建最多两路，只运行本次受信的本地游戏。

~~~powershell
$repo = (Get-Location).Path
$source = "$repo/tests/library/language/desktop/render"
$graphics = "F:/NovaRuns/LIB27/graphics10/run-3"
$work = "F:/NovaRuns/LIB27/desktop/run-3"
~~~

第一步构建。prepare 以原有 NovaRuntime 和 shipping NovaHalo 为基础，仅补建和安装配套的 NovaLanguage 与 NovaCoreClr。build 复制项目与输入，校验清单、安装路径、链接图和导入后，生成四个宿主及两个 C# 游戏程序集。这一步不启动任何被测程序。

~~~powershell
python -B "$source/prepare.py" --repo $repo --sdk "$graphics/w/sdk" --work "$work/sdk"
if ($LASTEXITCODE -eq 0) {
    python -B "$source/build.py" --repo $repo --prepared "$work/sdk" --data "$graphics/data" --work "$work/build"
}
~~~

第二步运行 CPU 组。需要 Windows-CoreCLR 时段，仅检查 World 提交的记录、纹理切片和颜色。该组不链接图形 SDK，不创建窗口。

~~~powershell
python -B "$source/exercise.py" --mode cpu --build "$work/build" --work "$work/cpu"
~~~

第三步运行呈现组。需要 Windows-CoreCLR 和独占 D3D12 时段，使用本应用隐藏的 64 × 32 Win32 窗口。要求真实硬件适配器、成功呈现及整幅 RGBA8 回读。

~~~powershell
python -B "$source/exercise.py" --mode d3d --build "$work/build" --work "$work/d3d"
~~~

逐步检查进程退出状态。每条成功的运行命令生成 summary.json，保留尝试记录、PID、原始日志、托管加载跟踪和各项摘要。每个已运行的组都须完成以下离线复验才能计入该组结果。只运行了 CPU 组时仅复验 CPU，D3D12 仍待实测。复验只读文件，不启动被测程序。保留该次的 build 目录、运行目录和相同版本的 exercise.py。

~~~powershell
python -B "$source/replay_receipts.py" --build "$work/build" --work "$work/cpu"
python -B "$source/replay_receipts.py" --build "$work/build" --work "$work/d3d"
~~~

核对每次回放退出码为 0，保留标准输出与运行目录 summary.json 的摘要。回放检查源码、构建与部署文件、逐次参数、进程退出、日志和加载跟踪。托管组要求唯一的 CoreCLR 加载、配置初始化和主程序集路径记录。每代两次绘制必须使用同一资源挂载，四个图形进程的适配器厂商号和设备型号必须一致。回放还在内存中逐项改错并验证拒绝，原件保持不变。离线复验只检查已存在的采集记录，不能补齐缺失的硬件运行。

## 验证内容

- 每组按原生无 VM、托管基线、托管改常量、托管恢复基线的顺序启动四个进程。改动仅为 Game.cs 的 TargetOpacity 由 0.25f 改为 0.50f，三个托管进程的宿主字节相同。原生对照仍消费同一个 Language C ABI。
- 每个进程顺序创建两代 Runtime。第二代重建服务和显示对象、重新注册语言、拒绝前代完成票据，帧号从 1 开始。两代复用同一个窗口，托管组的 CoreCLR 和程序集只加载一次。每代清理时检查语言回调、资源引用、服务和 Runtime 已释放。
- 游戏在帧 1 和 2 设置 Halo、检查 1.5f 被拒绝、提交并读回纹理标识和 opacity。完成队列传递来源帧号和读回的浮点位值。宿主在下一帧收取结果，生成单条 DirectDraw。帧 1 无图形提交，帧 2 和 3 的提交号分别为 1 和 2。图形组还核对 First 返回帧 2、呈现数、队列设备和完成值。CPU 资源挂载的 device 为 0，图形队列有独立的非零设备号。
- 使用 s/windows/v05 的 2 × 2 纹理，GUID c300000000000012、localId 7，取左上角 1 × 1 红色切片。图形组逐字节核对 8192 字节回读。左上 16 × 16 像素的红色通道在帧 2 应为基线 64 或改动后 128，帧 3 应同为 255。其余区域为不透明黑色。每次重开均需再次满足全部检查。
- 达到这些判据只说明该项目在固定资源和三帧输入下能走通消费路径。游戏值到 DirectDraw 的映射属于项目宿主，采用一帧延迟。未覆盖通用托管绘制 API、正式平台输入、窗口重建、设备恢复、资源热换、时延或发布验收。该验证不能单独关闭 TEST-010-13。
