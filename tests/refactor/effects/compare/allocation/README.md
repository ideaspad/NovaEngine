# RFFX-03 两版托管 SDK 的 CPU 分配对照

本项使用[同一双卡](../README.md)及两次安装的 `runtime/plain`，只衡量调用线程新增的托管字节。A、B 是两套效果实现。对每一套分别比较旧、新托管库。没有设备、窗口或读回，`Present(false)` 必须返回 `NotPresented`，不发布命中布局。不能据此判断常驻内存、帧率或正式设备成本。

## 新测

输入为签收的 p05 与独立新准备目录。保留首次记录的两个 `prepared.json` 摘要。先登记独立仓外目录和 `Windows-CoreCLR`，在项目根用 Python 3.11+、Windows x64 和原机字体执行。示例使用本次 p01。将 `$dotnet` 指向本次独占的仓外 .NET SDK 10.0.405 完整副本中的 `dotnet.exe`，不要直接调用 LocalAppData 中的共享 SDK。将 `$out` 指向副本之外尚不存在的目录。

```powershell
$script = "tests/refactor/effects/compare/allocation/run.py"
$old = "E:/NovaRFFxCompareRun/p05/prepared.json"
$new = "E:/NovaREF-1bc89d64/frames/p01/prepared.json"
$dotnet = "E:/NovaFxAllocation-new/dotnet-10.0.405/dotnet.exe"
$out = "E:/NovaFxAllocation-new/measurement"
python -B -X utf8 $script --old $old --new $new --out $out `
    --old-pin 72a5fc66b3314fe5294f41718f5b1e5811bfecbf41ec2ceaae3f06d8131aa40a `
    --new-pin f42c7f5deacf8a10663a802d8979ff90dc61482904131e61a0c85706b9c0149d `
    --dotnet $dotnet
```

新测成功后，把本次捕获命令打印的 `summary.json` 摘要单独保存为 `$newPin`。复核该批次用 `python -I -B -X utf8 $script --verify $out --pin $newPin`。失败保留现场，另取新目录重跑。

## 离线复核已签收的 r02

以下路径和原始摘要仅适用于 r02。目录内保留两套安装、构建记录、驱动与四次运行文件，实际启动路径见原档的 `commands.jsonl`。离线复核不运行 .NET，也不依赖仓内现有 SDK 内容。

```powershell
$script = "tests/refactor/effects/compare/allocation/run.py"
$saved = "E:/NovaFxAllocation-9e418dcc/r02"
$savedPin = "6823228b9007be62a60eb158507e94c1f652c7765caf2cab1b1a69904a38ae06"
python -I -B -X utf8 $script --verify $saved --pin $savedPin
```

可另行运行纯 Python 反例测试。

```powershell
python -B -X utf8 tests/refactor/effects/compare/allocation/test_allocation.py -v
```

## 对照与复算

- 核对完整 plain 文件、实际消费的游戏、数据包、工作负荷和托管 SDK 来源。两份输入只允许变更 Composition、UI 的实现及对应程序集和重编的原生文件。用原样的 [Workload](../sample/Workload.cs) 和 [Players](../sample/Players.cs) 对旧引用编译一次。新旧进程使用各自安装的五个托管程序集与各自逐字节相同的数据包。固定使用 p05 的四个 CPU 服务，列出重编服务是否同字节，核对本地加载模块。测量进程目录不含图形宿主。
- 每进程连续运行 4,200 步，每步逻辑时间 125 毫秒。沿用旧 CPU 诊断的连续输入，前 1,200 步预热，后 3,000 步采样。与正式计时轮的墙钟时长和预热后重建实例分开。每帧结束计量后才序列化和压缩。禁止将相邻两帧起点之差当作本帧分配。
- `counts.bin` 每步一行小端 `<Q6q`，依次为步号、开始、读完两卡、创建 UiFrame 后、Prepare 后、Build 后、报告未展示后的线程累计分配计数。以同一行相邻计数差求分段，总量取末减首。报告均值以采样步数为分母。
- `frames.gz` 解压后每步三段，各有小端 uint32 字节长度。依次保存有序的 40 字节 PaintQuad 序列、完整布局与字形 JSON、输入与两卡快照及粒子绘制来源 JSON。两版逐帧比较全部字节，分流摘要包含长度。另对全部命令原字节连续求 SHA-256，核对旧 CPU 诊断保留的 `140979cf9990f09c` 前缀对应的完整摘要。没有设置分配预算或自动切换判据。
