# PLLOOP-04 双游戏四路测量

[验收契约](../../../../specs/012-game/contracts/loop.md)要求两款游戏各自保持相同的输入和画序。这里重放[批次驱动](../batch/README.md)从星潮、星港原始游戏捕获的精灵指令。计时覆盖 CPU 在准备、校验、转换、同步提交和计算摘要时经过的时间。游戏逻辑、输入采集、GPU 上传、读回和呈现均在计时范围外。每个进程只运行一种路径。

| 路径 | 每帧 n 条精灵指令的实际工作 | 托管至原生调用 |
| --- | --- | --- |
| native | 原生 World 暂存并提交 n 次变换，从快照还原顺序 | 0 |
| managed | C# World 更新，n 个组件生成指令 | 1 |
| mixed | C# World 更新，向上取整的 n/2 个组件生成指令，其余行按原序复制 | 1 |
| direct | 按值构造原生直绘指令，无实体池 | 0 |

每次跨界覆盖整个批次，回执在原生函数内累计转换 n 行，写回 4 + 40 × n 字节。跨界次数、转换行数、写回字节和活跃组件数分别核对。两个原生进程也在内部转换值。跨界字节不含 GPU 上传量。组件池按整段峰值预留，活跃数按当帧实际求值行数记录。

## 复测

在项目根的 PowerShell 运行，使用 Python 3.11+、Windows x64 和 .NET 10.0.16。以下为本机路径。新采集使用全新仓外目录，`--batch` 指向由同版 SDK、游戏脚本和捕获器生成的批次。重建批次需 MSVC 工具链。

```powershell
$loop = 'tests/play/loop'
$tool = "$loop/measurement"
$dotnet = 'C:/NovaRFFlowRun/private/dotnet.exe'
$sdk = 'E:/NovaPlaySdk1dc/验收 01/NovaSDK'
$typesdk = 'E:/NovaS2-1dc/ProjectSDK3'
$work = Join-Path $env:TEMP ([guid]::NewGuid().ToString())
$batch = "$work/batch"
python -I -B -S -X utf8 "$loop/batch/run.py" --sdk $sdk --typesdk $typesdk --dotnet $dotnet --out $batch
python -I -B -S -X utf8 "$tool/run.py" --batch $batch --dotnet $dotnet --out "$work/report" --rounds 3
python -I -B -S -X utf8 "$loop/batch/measure_heap.py" --sdk $sdk --frames $batch --out "$work/heap"
python -I -B -S -X utf8 -m unittest discover -s $tool -p 'test_*.py' -v
```

首条命令也可用已验证的批次目录代替，本轮使用 `E:/NovaS3-typesdk/full`。先保存采集命令返回的 `pin`，离线重算时从独立记录取得该值。新采集会获得不同的摘要。下例重读冻结记录，负例只改动仓外副本。

```powershell
$tool = 'tests/play/loop/measurement'
$report = 'E:/NovaS3-Typemetric/report'
$pin = '765c1ea28f629f73d188feab707d26ff5990891d7159b82c61894a9d9e528a67'
$gpu = 'E:/NovaS3-PackTrim/gpu/summary.json'
$gpuPin = 'b4e09361f0aec5d43f3ac4079e3fd25d124c5acb70a5466ce2efc487ac5b7b5e'
$faults = Join-Path $env:TEMP ([guid]::NewGuid().ToString())
python -I -B -S -X utf8 "$tool/run.py" --verify $report --pin $pin
python -I -B -S -X utf8 "$tool/run.py" --verify $report --pin $pin --inflight $gpu --inflight-pin $gpuPin
python -I -B -S -X utf8 "$tool/faults.py" --report $report --pin $pin --out $faults
```

`plan.json` 固定环境、工具、捕获、依赖和轮转次序。每个 `raw/<游戏>/<路径>/<轮次>` 留有原始指令 `frames.bin`、逐帧 `stats.csv` 和进程参数、退出码及峰值 `process.json`。离线入口重读这些文件和 `inputs`，重新计算 `summary.json`。有外部摘要时先核对它。省去两个在途参数只复核 CPU 数据，返回 `gpu: null`。两参数同时提供时，另核对[设备验收](../inflight/README.md)的原始日志、帧号、输入、逐路指令和逐帧 RGBA 摘要。离线命令不启动设备。

## 本机观测

2027-01-01，Windows 10 19045 x64，32 个逻辑处理器，Python 3.15.3。共享开发机有其他并发任务。星潮 960×540 共 14,177 行，星港 540×900 共 7,509 行。捕获逻辑步长 16,666,667 ns，重放连续执行。每组串行运行三轮独立进程，每轮 240 帧，含预热 16 帧。5,760 帧的指令与各自输入按原始位模式逐字节相同，另核对逐帧 FNV-1a 64 位摘要。

每组汇总第 17 至 240 帧的 672 个处理时间和 669 个相邻启动间隔。间隔按同进程两次启帧时间之差计算，减去前帧处理时间可得帧外间隙。P99 取排序后第 `ceil(0.99 × 样本数)` 项。下表耗时单位为微秒，峰值为进程整个生命期内的工作集和提交量，单位为 MiB，分别取三轮最大值。进程峰值包含运行库、预热和结果写出。

| 游戏 | 路径 | 处理 P99 | 启帧间隔 P99 | 帧外间隙 P99 | 工作集峰值 | 提交量峰值 |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| 星潮 | native | 18.9 | 19.0 | 0.1 | 6.43 | 3.74 |
| 星潮 | managed | 23.2 | 23.3 | 0.3 | 25.54 | 12.07 |
| 星潮 | mixed | 10.1 | 10.1 | 0.1 | 25.48 | 12.11 |
| 星潮 | direct | 9.3 | 9.3 | 0.1 | 7.00 | 3.64 |
| 星港 | native | 14.1 | 14.2 | 0.1 | 5.98 | 3.64 |
| 星港 | managed | 10.2 | 10.2 | 0.1 | 25.21 | 11.80 |
| 星港 | mixed | 7.5 | 7.5 | 0.1 | 25.14 | 11.85 |
| 星港 | direct | 7.4 | 7.5 | 0.1 | 6.55 | 3.61 |

在中文和空格路径下，用重编的四路批次重新执行三轮，指令和工作量计数全部一致。星潮 managed 的处理 P99 从 23.2 μs 变为 13.3 μs，direct 从 9.3 μs 变为 5.8 μs。时间受共享机器负荷等因素影响，上表只列首次采样，不能用作预算或选型排名。第二次报告摘要为 `f44bf05c8068eea25858168e46afd821c6558a875754c1ddd6baf68ac1447dfb`。

星潮的 managed、mixed 各跨界 672 次，转换 40,338 行，写回 1,616,208 B。星港两路各跨界 672 次，转换 21,801 行，写回 874,728 B。混合路径降低了参与更新的组件数，仍要传输同一批指令。

所有 5,352 个启帧间隔中超过 16 ms 和 100 ms 的数量均为零。诊断字段保留最长间隔所在轮次、帧号以及帧内、帧外耗时。托管两路在计时段通过 `GetAllocatedBytesForCurrentThread` 记录到当前线程分配 0 B，GC 暂停增量和收集次数均为零。此处无法推断完整游戏的帧率、停顿或长期分配。

固定缓冲区的占位计数无法观察正式原生 SDK 私有堆，汇总对应项为 `null`。另用[插桩构建](../batch/measure_heap.py)重放相同输入，输出逐字节一致。原生 World 的 HeapAllocator 在后 224 帧每帧均有 5 次成功申请和 5 次释放，星潮每帧请求 30,248 B、峰值 93,104 B，星港分别为 20,552 B、52,304 B。关闭后均归零。该侧测只计成功申请的字节，排除系统和分配器额外开销。原始侧测摘要为 `29eb5d8789667907a1faff5e9f970d1d46ae0347d3c5a8c5aaa42550d6154829`。

## 依赖、设备与反例

- [E8](../../../../reports/architecture-639675f/evidence.md#e8) 仍须区分值类型和存储服务。MSVC 链接映射、头依赖、导入和命令表明 direct 与 Bridge 保留 DrawRecord、DrawRun，均未链接 World 存储。原生 World 路径命中 110 个相关函数。完整图形对照入口命中 24 个，移除 `nova_world.lib` 出现 `LNK2019 SubmitDraws`。源码中 DrawObserved 仍使用 Store，当前链接对照命中的是普通图形 Draw。
- 独立 D3D12 实验中两款游戏四路各 240 帧像素一致。设备完成通知延后 10 帧，第 5 帧转场。星潮在途峰值 16,760 B、72 个租约，星港 4,600 B、86 个租约。各有 118 次完成检查，队满和失效末项整批拒绝，结束时帧、载荷和租约均归零。
- `faults.py` 在保留的输入副本中交换视觉属性相同、标签不同的两行。首差异分别命中星潮 native 第 56 帧 `sprite[37].word[7]` 和星港 direct 预热第 6 帧 `sprite[4].word[7]`。篡改跨界次数命中星潮 mixed 第 17 帧和星港 managed 第 240 帧。帧号从 1 开始，行和字段下标从 0 开始。四次恢复均通过原摘要复核，`faults.json` 与改动的四份样本单独留存。
