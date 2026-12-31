# RFFX-03 · 两套原生特效实现的同机对照

[测量前登记](../../../../specs/011-refactor/evidence/TASK-011-09.md) · [协议](protocol.py) · [双卡合成](../compose/README.md) · [性能判读](../../../../docs/engineering/VFX_ACCEPTANCE.md)

本实验对照 Windows x64、10DE:24C9 上的 960×540 双卡。A 通过[测试桥](legacy/legacy.cpp)调用原有 `nova_vfx_cpu`，保留浮点寿命。B 调用单独安装的 [NovaEffects](../../../../engine/vfx/library/public/nova/effects.h)，逐粒保存整数时间。两者都在 CPU 模拟，D3D12 负责最终合成。计时目标、旧版测试接口和采集程序均不进入正式 SDK。本实验不改默认路径。

## 冻结输入与质量准入

[同一游戏](sample/Game.cs)以去源交付启动，加载首包及按需包，沿用 RFFX-02 的布局、左剑不透明、右剑半透明、中文前景、嵌套裁剪和图像输入。两侧使用相同 [C# 调用代码](sample/Players.cs)与已安装的 Nova.Effects 类型，复用相同的所有权、跨层调用次数和快照分配方式。左右实例独立，左侧始终没有事件。右侧发射器为 `9007199254740992`，种子 42，容量 48，锚点为插槽局部 `(40,20)`。

[逻辑输入](sample/Workload.cs)每次推进 125 毫秒。计时用真实墙钟，逻辑增量独立于帧率。事件在步末出生。五步一轮，后续周期的事件号递增，随机流继续推进。

| 周期内步号 | 输入 | 出生后毫秒 | 请求 / 接收 / 丢弃 | 存活 |
| --- | --- | --- | --- | --- |
| 0 | 新事件 | 0 | 12 / 12 / 0 | 12 |
| 1 | 重放同一事件 | 125 | 0 / 0 / 0 | 12 |
| 2 | 无事件 | 250 | 0 / 0 / 0 | 12 |
| 3 | 无事件 | 375 | 0 / 0 / 0 | 12 |
| 4 | 无事件 | 500 | 0 / 0 / 0 | 0 |

用 [quality.py](quality.py) 先验证首个周期。保存两侧计时目标的真实读回，单独将 B 的请求数改为 8，必须被检出。随后以原始输入在新进程重跑 A，验证画面和发射计数。这项检验覆盖拒绝候选和旧路径重启，不验证进程内热切换。再跑 A 和 B 的普通 Direct，对比启用计时前后的结果。任何一项失败都阻止成本比较。错误输入、失败现场和修复后档案分别保留。故意少发的样本永远不计入性能结论。

另起独立实例，第一步 1 毫秒结束时出生，再细分 500 步，每步 1 毫秒。单列旧版浮点累计导致的过期差异。不能把这个工作量已不同的时刻混入 125 毫秒的配对。

## 计时边界

- [独立开发目标](direct.cmake)在仓外从 Direct 的源码、着色器规则和编译配置派生 `nova_direct_timed`，单独设置 `NOVA_SHIPPING=0` 和 `NOVA_FX_TIMED=1`，加入[查询桥](native/clock.cpp)。测试目标禁用安装，不改变常规 `Nova::Direct` 的 `NOVA_SHIPPING=1`。两套图形宿主都要求在实际适配器完成相同内容的提交与呈现。
- 成本轮不取像素。CPU 用 QPC 区间区分步进、快照、界面合成、绘制调用和轮询。步进与读取还包括原生处理、封送和相应的托管工作，不能直接解释为纯调用开销。相邻帧和绘制返回之间的间隔不能证明真实显示时刻。
- [D3D12 命令录制](../../../../engine/rendering/rhi/backends/d3d12/d3d12_commands.inc)在顶点缓冲复制后，用两个时间戳夹住本次提交的渲染命令。间隔覆盖整帧的绘制，不包含前置上传、查询解析、Present 等待或 CPU 模拟，也不能当作单个发射器的 GPU 时间。
- 按帧、设备、代次和完成号匹配查询。只把 Ready、频率非零、结束大于开始的样本按 `(end - begin) / frequency` 换算为秒。保留原始值和等待轮询数。尾端最多再等待 2 秒。超时、设备不支持、记录过期、设备丢失、无效值、队列溢出分别统计，不能补零、估算或以 CPU 墙钟代替。CPU 和 GPU 区间可能重叠，不能相加。

## 轮次与判读

| 顺序 | 图形目标 | 每次预热 | 每次采样 | 用途 |
| --- | --- | --- | --- | --- |
| AB、BA、AB | timed | 30 秒 | 120 秒 | 三对同机对照 |
| A、B | plain | 30 秒 | 120 秒 | 去掉 GPU 查询和轮内机器监测，观察采集扰动 |
| A、B | timed | 30 秒 | 1,800 秒 | 分别观察长稳、资源与回收趋势 |

正式成本阶段净时长至少 4,860 秒，另外预留启动、首轮对照、收尾和核验时间。试跑按相同顺序，每次仅预热 1 秒、采样 2 秒。试跑只能检查流程和缺口。每次预热结束后重建两个实例，恢复种子、事件和逻辑步号。采样结束要完成当前五步周期。分别保留每轮原值及有效数、缺口、P50、P95、P99 和最大值。

不同轮次的墙钟样本数可能不同，成对比较使用双方共有的完整周期前缀。逐步核对发射、存活、裁剪后工作量和批次。首周期 375 毫秒有 4 条星光矩形共 14 个像素，后续周期随方向采样而变化。不能把首周期的可见数当作常量。保留未配对尾段与全量统计。对照组仍记录 CPU 原值和回执，观测差值包含构建配置与环境变化，不能单独归因给某个 API。

从 `logs/<轮名>/system.jsonl` 查看[机器采样](monitor.py)、现场争用和采集缺口。timed 成本轮在进程启动时和此后每隔 10 秒采集工作集、峰值工作集、私有字节和句柄数，失败保留错误码。按 PID 和 QPC 对齐，区分预热、测量和收尾。plain 只在轮前轮后记录系统状态。两者都保留游戏进程在采样前后及关闭宿主后的快照和逐帧 GC 计数。整机利用率不能归因给单个进程。

设备时间缺失、不同工作量和质量退化分别标明。没有批准预算时仅报告实际原值和适用范围。结果只说明这个双卡样本，不能外推到大规模 GPU 粒子、其他设备或正式交付。

### 托管内存估值与中断记录

首轮正式采集 `full01` 的第五组 `pair3-A` 正常退出，写入 157,460 帧。采样前 [Game.cs](sample/Game.cs) 记录的 `GC.GetTotalMemory(false)` 返回 −427,800 字节，原校验器在 `before` 处拒绝。该组 `evidence.json` 摘要以 `9076c7f8301210e5` 开头。五组共 15 次进程快照中只有这一项为负，原因未确定。保留原记录与错误日志。整次采集中止，不续跑，不将其中任何一组拼入后续结果。

从下一次完整复测起，仅对 `before`、`after`、`final` 的 `managedBytes` 区分原始估值和可用性。负的 Int64 原值留在证据中，按不可用计入每轮 `managedEstimate.missing`，保留时点、QPC、原值和原因。汇总 `managedEstimateComplete` 为 `false` 时须单列 `managedEstimateGaps`。凡起点或终点估值不可用，相关的 `processDelta.managedBytes` 或 `afterDisposeDelta.managedBytes` 记为 `null`。不补零、不取绝对值、不推断内存增减。

原始估值字段缺失、类型错误或超过 Int64 范围仍拒绝。工作集、私有字节、受管堆大小、分配量、GC 和句柄计数继续逐项核验。质量、工作量、CPU、GPU、轮次和时长判据不变。完整复测使用独立归档，从质量轮重新开始。

原机可用以下命令只读复核中断现场。它只检查前五组，无法生成完整的 `summary.json`。

```powershell
python -B tests/refactor/effects/compare/test_metrics.py -v --full01 E:/NovaRFFxCompareRun/full01
```

## 复测

按[协作规程](../../../../docs/engineering/COLLABORATION.md)先登记新的仓外目录。在项目根用 Python 3.11+、.NET SDK 10、MSVC v143、CMake、Ninja、DXC 和 RFTYPE-03 的完整声明准备。使用已登记的 `Windows-CoreCLR`，采集时还需独占 `Windows-D3D12`、`device:gpu-10de-24c9` 和 `device:gpu-01`。正式时段与同机实验错开。下列路径对应本机样例。

```powershell
$dir = "tests/refactor/effects/compare"
$out = "E:/NovaRefFx03/replay"
$dotnet = "$env:LOCALAPPDATA/NovaEngine/dotnet-10.0.405/dotnet.exe"
$types = "E:/NovaRefSelection/run2/full/types.json"
python -B -X utf8 "$dir/run.py" --prepare-only --out "$out/build" --dotnet $dotnet --types $types --vs-root D:/UnityBuildTools2022
$prepared = (Get-FileHash "$out/build/prepared.json").Hash.ToLowerInvariant()
$run = "$out/build/runner/run.py"
python -I -B -X utf8 $run --prepared "$out/build" --pin $prepared --dotnet $dotnet --pilot --out "$out/pilot"
$pilot = (Get-FileHash "$out/pilot/summary.json").Hash.ToLowerInvariant()
python -I -B -X utf8 $run --verify "$out/pilot" --pin $pilot
```

也可在准备阶段用 `--dotnet11` 指定 SDK 11 重新生成声明，替换 `--types`。试跑通过且正式设备时段已安排后使用相同的归档程序和准备摘要。

```powershell
python -I -B -X utf8 $run --prepared "$out/build" --pin $prepared --dotnet $dotnet --formal --out "$out/formal"
$formal = (Get-FileHash "$out/formal/summary.json").Hash.ToLowerInvariant()
python -I -B -X utf8 $run --verify "$out/formal" --pin $formal
```

只在上一命令成功后记录摘要。复核已有档案要使用首次留存的摘要。验证失败时保留输入和原始记录，修复后另建输出目录重跑，不能通过重算摘要替代原证。

## 查证与反例

- `prepared.json` 固定应用和采集工具。普通和计时部署只允许直绘宿主 DLL 不同。`schedule.json` 给出完整顺序，`progress.jsonl` 保留实际开始和结束。中途失败的目录不能用作完成证明。
- `quality/<轮名>/` 保留真实提交和图像，细步轮只记录状态。`runs/<轮名>/evidence.json` 声明 QPC 频率和定长小端字段。`frames.bin` 每条 35 个 uint64，`stamps.bin` 每条 10 个 uint64。普通 Direct 没有时间戳记录。按 [metrics.py](metrics.py) 复核每一帧，再看 `metrics.json` 的全轮、共用前缀和配对差。
- 在试跑归档上复验故意改色、减量、时间异常和配对错误。构建检查另验错误安装配置、试图安装计时目标、计时宿主误链普通档，以及修复后的原始调用。

```powershell
$env:NOVA_FX_COMPARE = "$out/pilot"
python -B -X utf8 -m unittest discover -s $dir -p "test_*.py"
$native = (Get-Content "$out/build/prepared.json" -Raw | ConvertFrom-Json).reports.'native/report.json'
python -B -X utf8 "$dir/test_build.py" --build "$out/build/native" --pin $native --out "$out/check" --vs-root D:/UnityBuildTools2022
```
