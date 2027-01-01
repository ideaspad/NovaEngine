# 星潮 pack 首次出击分段诊断

使用第 96 批已核对的 A、B 与同版 Windows SDK。只在仓外诊断副本中追加 QPC 时间点，复用 [v2 帧计数器](../performance/README.md) 和[独立身份的双版本编译流程](../badge_slow_window/build.py)。保留原场景装载、二次读取、来源校验、发布、绘制与提交。新增记录器在帧内只记时间戳和首次提交号，在进程退出时写入 `play/tmp/launch-clock.json`。实测使用诊断件，不能代替封存件成绩。

## 生成独立诊断件

从仓库根运行。事先预约新的仓外输出目录、隔离 TEMP 和 .NET 缓存。使用 Windows x64、Python 3.11+、SDK 10.0.405 和运行时 10.0.16。本地生成的诊断身份只供该测试使用，勿发布其私有材料。

```powershell
$suite = 'tests/play/desktop/launch_phases'
$base = 'E:/Nova96-build'
$dotnet = 'C:/NovaRFFlowRun/private/dotnet.exe'
$probe = 'E:/Nova96-launch/build01'
$common = @(
  '--public', "$base/public.json", '--public-pin', '20f54d37215a243343da848f455608098573588259fb6b33e4d7103a1947c3fe',
  '--release', 'E:/Nova96-cpu/bc96.json', '--release-pin', '43fda3ff5df3b2b1f1e252da9b0c573c7502b3c90ac6a0dfa024d864761fb134',
  '--sdk', "$base/kit02/NovaApplicationSDK", '--sdk-pin', 'ac88936886b100e64b17ce924cbe128e48787cda78a5ca88ada7d93844ee4a0f',
  '--original', "$base/build01/Starfall-pack", '--build-pin', 'dad9c9bd7f552d2fc779311995799ddc11ba8faae85a381e0ea5a5006fce315c',
  '--update', "$base/issued/Starfall-pack", '--update-pin', 'c2f09cd4eaedace898ebc72f42703dba204e7b560fa87233e646128ccba9d868',
  '--dotnet', $dotnet, '--out', $probe
)
python -I -B -S -X utf8 "$suite/build.py" @common
python -I -B -S -X utf8 "$suite/build.py" @common --verify $probePin
python -I -B -S -X utf8 -m unittest discover -s $suite -p 'test_*.py' -v
```

`$probePin` 是首次命令返回的 diagnostic.json SHA-256。构建复核会调用独立身份的校验工具，不启动窗口。每份诊断源码由原输入加上唯一锚点插入形成。A、B 的 StarfallGame.cs 必须相同。

## 单次运行与只读复算

独占前台后运行 live。每次选择 A 或 B，指定新的独立输出。B 使用新存档，先暂存第 1 代，首次 B 进程直接出击，核验第 2 代健康回执、尝试号和第 3 代已确认记录。A 无更新暂存。两者皆为零参数玩家窗口，必须满足未缩放 960×540、前台和原始像素检查。

```powershell
$version = 'A'
$out = "E:/Nova96/launch-$version-01"
$argsRun = @('--probe', $probe, '--probe-pin', $probePin, '--out', $out, '--version', $version)
python -I -B -S -X utf8 "$suite/run.py" live @argsRun --dotnet $dotnet --exclusive-desktop
python -I -B -S -X utf8 "$suite/run.py" replay @argsRun --report-pin $reportPin
```

`$reportPin` 取自 live 返回的 reportPin。replay 不调用 .NET，不启动游戏。沿用[冷启短程](../boot_times/route.py)的出击和前两波操作。若连续 20 次找不到入战，或错过入战动作截止时间，保留失败并停止发送操作，额外采集 10 张间隔至少约 200 毫秒的诊断画面。迟到观察和完整复算均不能把失败变成通过，报告仍返回 `ok=false` 和退出码 2。其他异常、缺少原始帧、输入或退出记录时直接报错，保留现场另取新目录。

## 读数

- `detail.frame.stamps` 为出击所在更新帧的 18 个原始 QPC 时间点。按 PID、进程出生 UTC、频率、松开边沿所在帧及实际提交号绑定。首个 Mission.Draw 必须位于该帧的 Update 到 Submit 内，Presented 回调必须落在 Surface 和 Presented 采样之间。
- `detail.frame.segmentsNs` 按起点命名，终点为紧随其后的标记，截止 updated。相邻片段可相加。`spansNs` 的 update、endFrame、verify、readHangar 和 missionDraw 有包含关系。readHangar 包括读取、反序列化、校验和可能的等待，无法单独分离硬盘和 JIT。
- `detail.launch.phases` 包含原生提交、重试、等待、CPU 和 GC 计数。`timelineNs` 分开列出发送区间、相邻帧空隙、提交与首次进程观测耗时。相对发送返回的偏移可以为负值。仅凭 CPU 时间不能判定是哪块磁盘或 GPU 造成阻塞。
- `samples` 逐张记录入战像素判定与文件摘要，`detail.visible` 为首张符合原像素条件的观察或 null。应用提交、原生返回、画面首次采样是不同事件。采样不能证明精确上屏时刻。
