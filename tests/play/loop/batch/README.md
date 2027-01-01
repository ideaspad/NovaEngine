# PLLOOP-04　双游戏四路批次对照

[帧与批次契约](../../../../specs/012-game/contracts/loop.md) · [原生对照](../../../../specs/011-refactor/evidence/TASK-011-05.md) · [组件对照](../../../../specs/011-refactor/evidence/TASK-011-06.md) · [设备读回](../inflight/README.md) · [性能测量](../measurement/run.py)

星潮和星港各用原作 `Scripts` 与 S1 安装的语言源生成两次相同输入。每次从新进程开始，固定步长 16,666,667 ns，共 240 帧。星潮采集 960×540，星港采集 540×900。每次点击的帧号与坐标、实编源码摘要、采集程序集和每帧行数保存在各自的 `capture.json`。游戏逻辑和输入处理发生在采集阶段。四路比较的范围从相同的绘制输入开始，到有序批次和校验值交付为止。

| 路径 | 每帧如何生成实际输出 | 常驻实体池容量，星潮 / 星港 |
| --- | --- | --- |
| native | 独立 C++ 进程向 S1 World 提交本地矩阵，按实体引用从快照取世界矩阵，用应用保存的标签、纹理槽、颜色和对象标识恢复画序 | 74 / 50 |
| direct | 独立 C++ 进程生成 Direct 精灵和身份信息，无逐个实体与托管运行时 | 0 / 0 |
| managed | S2 Scene 组件在 Update 写入本地矩阵，用实际 WorldMatrix 和组件字段生成批次，同步调用一次测试桥 | 74 / 50 |
| mixed | 从零开始的偶数行走托管组件，奇数行直接写入同一批次，按原画序一次提交 | 37 / 25 |

显式选择原生 World 时只有原生端求值。其他三路均未创建原生 World。测试桥的输入和输出由调用方持有，借用至返回，容量不足或末项失效时整批拒绝。负测检查目标和回执未变，再提交有效批次。CPU 驱动只构造命令，实际纹理租约、D3D12 提交和 RGBA8 读回由同一[独立消费者](../inflight/main.cpp)逐路完成。设备压力试验另查延迟通知、跨场景保留和退役。

## 在仓库根复跑

本机使用 Windows x64、Python 3.15.3、MSVC 14.52.37025、Windows Kit 10.0.26100.0 与 .NET SDK 10.0.405。下例中的输出均取新的仓外目录。可通过 `--vcvars` 指定其他 `vcvars64.bat`。两个安装目录只读，脚本核对文件清单并检查 S2 引用的 S1 安装摘要。

```powershell
$probe = "tests/play/loop/batch"
$sdk = "E:/NovaPlaySdk1dc/验收 01/NovaSDK"
$types = "E:/NovaS2-1dc/ProjectSDK3"
$dotnet = "C:/NovaRFFlowRun/private/dotnet.exe"
$out = "E:/PlayBatch/复验 01"
python -I -B -S -X utf8 "$probe/run.py" --sdk "$sdk" --typesdk "$types" --dotnet "$dotnet" --out "$out"
```

这条命令完成 CPU 构建、采集、四路回放、依赖检查及反例。它会打印两份输入摘要和新的 `summary.json` 摘要。图形实测按[设备读回说明](../inflight/README.md)使用同一个 `$out` 作为 `--frames`。独立测量也从同一目录读取二进制与采集文件。

```powershell
python -I -B -S -X utf8 "$probe/test_batch.py" -v
python -I -B -S -X utf8 "$probe/measure_heap.py" --sdk "$sdk" --frames "$out" --out "E:/PlayBatch/堆复验 01"
python -I -B -S -X utf8 tests/play/loop/measurement/run.py --batch "$out" --dotnet "$dotnet" --out "E:/PlayBatch/计时 01"
```

离线复核可只用 `--verify` 检查内部一致性。下例额外比对已记录的两个摘要，调用设备侧的离线核验器，并逐游戏、逐路、逐帧关联输入、批次与读回。它不创建窗口或提交 GPU 工作。复建后换成本次打印的摘要，时间戳和运行采样会变。

```powershell
python -I -B -S -X utf8 tests/play/loop/batch/run.py --verify E:/NovaS3-typesdk/full --pin 9f5f3a860a6eade6217f496243dc4063a8671ed40a2da76b4f8c87aa7621c03e --gpu E:/NovaS3-PackTrim/gpu --gpu-pin b4e09361f0aec5d43f3ac4079e3fd25d124c5acb70a5466ce2efc487ac5b7b5e
```

## 本机证据

| 项目 | 星潮 | 星港 |
| --- | --- | --- |
| 每路行数与逐帧范围 | 14,177，8 至 74 | 7,509，8 至 50 |
| 四路同帧画序、十字段位型与读回 | 240 帧相同，225 张不同图 | 240 帧相同，222 张不同图 |
| 交换可见字段完全相同的相邻精灵 | 第 56 帧第 37 行，标签 2800 变 2801 | 第 6 帧第 4 行，标签 101 变 102 |
| 第 240 帧末行的纹理槽改成 16 | 四路拒绝，未发布 | 四路拒绝，未发布 |
| 独立源码侧测，预热后每帧申请总量 | 5 次共 30,248 B，等量归还 | 5 次共 20,552 B，等量归还 |
| 同一侧测，帧内存活请求字节峰值 | 93,104 B | 52,304 B |

每款游戏的 `input.bin` 与各路 `frames.bin` 均由 240 个小端帧包直接连接。每帧先写一个 32 位无符号行数，范围为 1 至 128。每行依次为六个单精度位型 `m00,m01,x,m10,m11,y` 和四个 32 位字 `rgba,tag,texture,objectId`。零对象标识允许重复。比较帧号从 1 开始、行号从 0 开始，按位核对每个字段。反例保留在 `challenges`，错序报告记录第一个不同字段，画面相同也能发现标签互换。

`stats.csv` 包含全部 240 帧，预热前 16 帧，统计后 224 帧。热段从求值准备开始，到 CPU 提交与 FNV-1a 64 位校验完成，校验覆盖行数和全部行。QPC 与 Stopwatch 均换算为纳秒。读盘、写盘、进程启动、设备提交和读回在该计时段外。桥内每次成功接收计一次跨界，转换数按实际行计，复制字节按规范包长度计，含 4 字节行数。两个原生进程无需跨托管边界。实体列只计当帧参与输出的实体，整池遍历或快照仍可能处理更多常驻对象。

托管分配按当前线程计，GC 停顿取进程累计差，收集次数按代相加。原生两列的零值只说明适配层使用静态缓冲和定长栈数组，未覆盖已安装 SDK 私有堆。`measure_heap.py` 另在仓外复制 Foundation 头和测试驱动，给成功申请与释放点加入计数，用仓内 World 源、S1 公共头及 Runtime 重编独立单线程进程。两次侧测的 `heap.csv` 逐字节一致，全部输出与原输入相同，关闭时存活请求字节为零。这里统计申请尺寸，排除分配器附加开销、其他堆、进程峰值和显存。性能分位数及进程峰值由[独立测量](../measurement/run.py)报告。

## E8 链接证据

`dependencies.json` 和 `bin` 中的编译依赖、最终链接参数、MAP、导入表及对象文件可检查实际闭包。Direct 与 Bridge 强制保留已装 Direct 的 Draw 符号，复用 [REFCORE-01 审核](../../../refactor/native/link_audit.py)。两者均使用 DrawRecord 和 DrawRun 值类型，未链接 World 存储。native 则实际使用 WorldService、StageTransform 和快照接口。单独的 observe 控制组保留 graphics::Draw 的完整观察入口，去掉 nova_world.lib 后由 SubmitDraws 触发 LNK2019，恢复该库后链接成功。这项试验保留了 [E8](../../../../reports/architecture-639675f/evidence.md#e8) 的边界。
