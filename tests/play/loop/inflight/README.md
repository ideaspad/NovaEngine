# PLLOOP-04 直绘批次与 GPU 完成通知

对应 [TEST-012-06](../../../../specs/012-game/spec.md) 和[转场验收](../../../../specs/012-game/contracts/loop.md)。2026-12-31 在 `1dcaa0d` 加 S2 的基础上预登记。仅验证 Windows x64、D3D12、单窗口、单所有者。使用原作贴图和输入捕获，界面到战斗或起飞的切换发生在第 5 帧。托管 World 的异步装入、发布、取消和行为回调另验。

## 试验边界与预登记

S1 的 Direct 回执携带提交值，尚缺公开的完成查询。[公开头](../../../../engine/library/direct/public/nova/direct.hpp) 增加 `Completed`，按原 Runtime、设备、epoch 和提交值复用现有图形查询。原布局、同步 `Draw` 和依赖方向不变。使用新查询时同版重建 Direct 静态库及消费者，原 SDK 只读。可复用的固定队列由此试验的消费者持有，允许其他消费者选择不同预算。

| 项目 | 运行前约定 |
| --- | --- |
| 机器 | Windows 10 19045 x64，RTX 3060 Ti（10de:24c9），D3D12，驱动以当次记录为准。禁止软件适配器 |
| 容量 | 最多 10 帧，各 128 条，每条 40 字节。队列载荷最多 51,200 字节，含票据和元数据的固定存储不超过 96 KiB。每个在途帧独立保留至多 16 个纹理租约，共 160 个。只共享不可变贴图数据，不按每帧复制贴图 |
| 分开计量 | 宿主临时转换数组、单张同步 RGBA8 读回、资源服务常驻数据与图形后端内部缓存另计。星潮 960×540，星港 540×900，单张读回分别占 2,073,600 和 1,944,000 字节。以服务检查器跟踪读者数和载荷峰值 |
| 延迟 | 每款前 10 次真实提交不做同步读回。第 11 次入队须整批失败。第一帧通知最早于第 11 帧结束发布。先收到完成信号的槽位仍须等待发布与最后读者。对已完成的第二帧额外扣住一个 CPU 读者，释放后复验 |
| 失败与恢复 | 在有容量时注入失效末项，记录前后租约、队列和提交状态。坏候选不得部分提交。恢复后提交有效批次，读回与同帧无故障基线逐字节比对，直至释放所有队列租约和源引用。错误代次、未来提交、重复归还不得冒充完成 |
| 画面 | 独立进程按原生、直绘、托管和混合各自的 240 帧输入作图，逐帧核对记录数、读回、呈现和 RGBA8 摘要。容许差异为零，保留首个分歧帧。每进程新建显示与资源，系统文件缓存保留。以 QPC 记录等待，耗时仅属本次验证 |

GPU 实验只延后应用收到完成通知的时间。设备可能在此之前已完成，必须分别记录真实查询和通知发布。CPU 运行仅验证复制、容量、回滚和读者生命周期，不能替代设备证据。

## 复跑

使用仓外全新目录。先用[四路驱动](../batch/run.py)产出 `Starfall`、`Starport` 两个目录，每个含 `input.bin` 及 `native`、`direct`、`managed`、`mixed` 下各自的 `frames.bin`。每个文件有 240 帧，帧号从 1 开始。每帧为小端 uint32 条数及按画序排列的记录。每条依次含六个 float 的位模式、RGBA、标签、纹理槽位和对象号。标签和对象号随批次复制，由游戏解释。绘制时按槽位选择纹理。

在项目根的 x64 Native Tools PowerShell 中运行。PATH 要含 Windows SDK 的 `dxc.exe`、`rc.exe`、CMake 和 Ninja，开发工具要有 `cl.exe`、`link.exe`、`dumpbin.exe`。以下使用本次机器的 S1 根目录与原版游戏交付目录，`$work` 可换成任意新仓外输出。新机器复测先核对适配器和输入。GPU 命令按表中机型检查回执，须取得独占时段。

```powershell
$probe = 'tests/play/loop/inflight'
$sdk = 'E:/NovaPlaySdk1dc/验收 01/NovaSDK'
$games = 'E:/NovaS2-1dc/pristine-01'
$frames = 'E:/NovaS3-typesdk/full'
$work = 'E:/NovaS3-PackTrim-Replay'
New-Item -ItemType Directory -Path $work | Out-Null
$env:TEMP = $env:TMP = $work
python -I -B -S -X utf8 "$probe/build.py" --sdk "$sdk" --out "$work/build"
python -I -B -S -X utf8 "$probe/run.py" cpu --build "$work/build" --frames "$frames" --original "$games" --out "$work/cpu"
python -I -B -S -X utf8 "$probe/run.py" gpu --build "$work/build" --frames "$frames" --original "$games" --out "$work/gpu"
```

[构建脚本](build.py) 将原版 Runtime 和 Resources 的静态包复制到隔离前缀，只重建 Direct。编译独立公共头、核对源依赖、最终链接、MAP 和导入表。消费者仅链接三个 Nova 库，不链接 World、CLR 或脚本运行时。`commands.jsonl` 和 `logs` 保存编译依据。自有代码复查命令如下。

```powershell
python -I -B -S -X utf8 scripts/library/check_lib_stl.py --target engine/library/direct --target tests/play/loop/inflight --target tests/library/resources/project/io.cpp --target tests/library/resources/project/io.hpp --verbose
```

复核历史档时跳过上述构建和运行。使用同一版源文件和交证方提供的摘要，校对汇总、原始事件及输入。`verify` 与 [反例试验](negative.py) 都不创建窗口、不加载 GPU。新实验使用其独立记录的摘要。反例试验另用全新输出目录。

```powershell
$probe = 'tests/play/loop/inflight'
$work = 'E:/NovaS3-PackTrim'
$cpu = '9c7ae443db3cdb1ccbeb1b5c5cb936b6d61fd4451b8197bf70fca721de207e96'
$gpu = 'b4e09361f0aec5d43f3ac4079e3fd25d124c5acb70a5466ce2efc487ac5b7b5e'
python -I -B -S -X utf8 "$probe/run.py" verify --out "$work/cpu" --pin "$cpu"
python -I -B -S -X utf8 "$probe/run.py" verify --out "$work/gpu" --pin "$gpu"
python -I -B -S -X utf8 "$probe/negative.py" --evidence "$work/gpu" --out "$work/negative-review" --pin "$gpu"
```

## 生命周期和故障复核

[固定队列](flight_queue.hpp) 是消费者可复用的 C++20 示例。它在单个 Runtime 的所有者线程上工作。票号由队列内下标和单调序号组成，只在原队列中有效。`Stage` 复制整个批次，逐槽位取得独立读者，失败时释放前缀。`Submit` 以已保留的矩阵、颜色和租约调用 Direct。仅允许一次可选的 CPU 借阅。旧版本允许归还后再借，迟到的重复归还会误清新读者。现在同票再次借阅返回 `Conflict`，重复归还返回 `Stale`。未提交批次可取消，已接纳批次要等真实完成、发布通知和最后读者归还。

[宿主](main.cpp)在 `Stage` 返回后覆盖调用方的全部输入。第 5 帧移除旧场景的 16 个纹理登记，再为新场景重新登记。旧票继续保留原有租约。第 2 帧的 CPU 读者一直持有到第 12 帧通知之后，归还前复核内容摘要。各帧结束后调用 [Direct 查询](../../../../engine/library/direct/direct.cpp)，由 `Pump` 或 `BeginFrame` 推进[设备轮询](../../../../engine/rendering/library/src/graphics.cpp)。[D3D12 后端](../../../../engine/rendering/rhi/backends/d3d12/d3d12_core.inc)在 `Poll` 中读取围栏的 `GetCompletedValue`，查询返回[设备最近观测进度](../../../../engine/rendering/rhi/device/device_base.cpp)。单纯反复查询无法保证进度。只有查询返回 `Ok` 且完成位为真才能发布。

| 事件 | 核验项目 |
| --- | --- |
| `stage`、`borrow`、`scene` | 帧号、记录数、场景代次、状态、票号及读者变化，旧登记移除后仍有独立读者 |
| `frame`、`post`、`invalid` | 宿主返回码和提交确认分列。核对 Runtime、挂载、设备、epoch、提交值、适配器、记录、绘制调用、读回和呈现。空回执、代次不一致、错误 Runtime、设备、epoch 和未来值各用两种输出初值，拒绝时均不得改写 |
| `probe`、`notify`、`returned`、`retire` | 观测帧、原帧、票号、完成值、真实完成位、轮询次数、QPC 增量。依次核对通知、CPU 归还与退役时序，旧代次通知不能充当新代次的确认 |
| `live`、`drain`、`closed` | 逐帧从原始记录重建计数。读者总数等于 16 个登记、队列独立租约和上次成功提交的重画包读者之和。移除登记后分列最后重画包，最终检查 Runtime 释放、显示清理及源引用平衡 |
| `rgba` | 单次同步读回完整 RGBA8 数据的 SHA-256。保留帧号和摘要，首个差异同时记录路径、期望与实得 |

压力档在第 11 帧遇到满队列，返回 `Capacity`。第 12 帧容量已恢复，将末行换成前缀未使用的槽位并传入过期登记，返回 `Stale`。两帧均无提交，读者数在尝试前后不变。第 13 帧的 Direct 提交已成功，宿主故意在回调返回 `Failed`。此时 `FrameReport.submitted` 为假，真实提交值仍有效，队列拒绝重试并等到完成后退役。第 13 至 20 帧的画面逐帧对照无故障读回。

## 2027-01-01 本机结果

Windows 10 19045，GeForce RTX 3060 Ti，驱动 32.0.16.1062。Python 3.15.3，MSVC 19.52.37032，Windows SDK 10.0.26100.0，CMake 4.5.2，Ninja 1.13.2，DXC 1.9.2602.17。Release、C++20、`/W4 /WX`。七个 C++ 文件的 STL 检查通过。组合产物的 `MSVCP140.dll` 互斥量及错误处理引用来自 S1 Runtime 与 Resources。独立 Direct 和消费者对象未引入这些符号。

| 压力档实测 | 星潮 | 星港 |
| --- | ---: | ---: |
| 第 10 帧载荷 / 独立租约 | 15,080 B / 72 | 4,400 B / 86 |
| 在途帧 / 载荷峰值 / 租约峰值 | 10 / 16,760 B / 72 | 10 / 4,600 B / 86 |
| 服务读者观测峰值 / 停机前重画包读者 | 96 / 8 | 111 / 9 |
| 服务载荷峰值 / 已退役载荷观测峰值 | 4,604,064 B / 0 B | 2,068,968 B / 0 B |
| 完成查询 / 未完成 / 完成但暂扣通知 | 118 / 10 / 90 | 118 / 10 / 90 |
| 结束时队列帧 / 载荷 / 独立租约 / 源引用 | 0 / 0 B / 0 / 0 | 0 / 0 B / 0 / 0 |

两款游戏的载荷峰值均出现在第 13 帧，早先的部分批次仍在等待通知。固定队列各占 70,672 B，临时精灵数组为 18,432 B。单张读回缓冲区按最大画面静态预留 2,073,600 B，星港使用其中 1,944,000 B。上述计数不含驱动分配或全部进程内存。另用 CPU 饱和试验达到 10 帧、51,200 B、160 份租约，全部释放。原生、直绘、托管、混合四份输入每款各 240 帧，用同一 Direct 后端独立绘制，共 1,920 张读回同帧摘要相同。另 16 张恢复读回也匹配。每款 22 个事件变造均被拒绝，独立修改第 13 帧画面摘要均定位到该帧。

这里记录的是隐藏窗口的真实提交、完成与读回。应用延后通知十帧，设备可更早完成。相同画面的四路上游求值、跨界次数、分配与 P99 另由[批次对照](../batch/run.py)和[测量驱动](../measurement/run.py)核对。未在此检验可见桌面、跨设备性能、移动端或设备丢失恢复。
