# Job System 调度与确定性提交

这里的确定性限定在已声明的任务合并顺序与工程夹具。LIB 约束结果归属、取消、同步、额度和安全回收。模拟步数及玩法轨迹由游戏负责。无应用帧时按[生命周期泵](architecture/target/runtime.md#生命周期泵与无帧进度)推进技术完成，保留旧测试的输入和原始结论。

本方案细化 [Kernel §5](kernel.md)。[场景 §4](scene.md) 定义七个 Stage 与提交点。CPU 任务图按阶段组织工作，二维绘制顺序和资源使用由[二维渲染器](renderer-2d.md)独立安排。

## 1. 依赖与执行

**现状与收敛（[RFC-0012](rfc/0012-p0-lean-playable-web-core.md)）**　[任务图](../engine/kernel/jobs/graph.hpp) 每图最多 32 个节点，[作业池](../engine/kernel/jobs/jobs.cpp) 一次接收一张图，队列共用一把池锁。`CancellationRequested()` 无锁读取，`Wait()` 保留原始 `error.position`。[Runtime2D](../engine/runtime_2d/runtime_app.cpp) 在 Emscripten 下设置零工作线程，逐块内联执行。视锥裁剪等不需要事实排序的派生计算使用 `ParallelForRange`，省去 `Fact` 数组与排序。按 [ADR-0024](adr/0024-four-platform-delivery.md)，Windows、Android、iOS 原生多核目标均保留原生池与确定性对照，各平台独立验收。

### 03 实施决定

沿用 [WIRE-02](../specs/009-industrial/work.md)、[CHECK-04](../specs/006-m5/work.md) 和既有接口。按[作业依赖与消费点](https://docs.unity3d.com/6000.0/Documentation/Manual/job-system-job-dependencies.html)安排屏障。以下为实现及复核要求，现有接入证据见 §4。

| 落点 | 执行决定 |
| --- | --- |
| [图编译](../engine/kernel/jobs/graph.cpp) | 每张图限同一 Stage、同一屏障。检查重名、重复稳定 ID、缺失依赖、跨屏障及环，拒绝整图并保留出错节点或依赖链。先满足显式边，再从就绪集按稳定系统 ID 选点，模块图保留注册顺序。沿所得拓扑序给组件和外部资源的读写、写写冲突补边，读读可并行。 |
| [任务数据](../engine/kernel/jobs/jobs.hpp) | 保留定长 `Plan`，每节点一个 32 位前置掩码，另列拓扑序、剩余依赖数、错误和完成顺序。队列只存节点下标。输入按源序冻结在连续数组，`Chunk` 记录起点与长度，各块独占候选输出区间。上下文引用的列在排空前只读，跨写入点必须先复制或持有不可变快照。 |
| Web 内联与原生默认 | Web 固定零工作线程。原生壳（Windows/Android/iOS）支持显式配置单线程对照与多线程池。内联模式在队列 0 先进先出，`Pump` 的预算单位是节点，`Wait` 排完当前图。只允许非权威工作跨帧保留游标。固定步在首次读取结果前整批提交，禁止在半个 tick 公开中间状态，遵守[时钟与暂停](scene.md)。 |
| 原生多核（Windows/Android/iOS） | 启用原生池并按目标平台记录实际工作线程数（当前已有 Android NDK 专项，Windows 与 iOS 随 [ADR-0024](adr/0024-four-platform-delivery.md) 落地补测）。上限为请求数、8、可用硬件线程数减一中的最小值，硬件线程数未知或小于 2 时退回内联。每个工作线程使用 32 槽定长双端队列。根节点入队列 0，后继入解锁它的工作线程队列。本地从尾部取，空闲者轮询其他队列从头部窃取。保留一把池锁保护领取、就绪数、在途数和撤销状态，在锁外调用任务和释放回调。 |
| 唤醒与同步 | 工作线程在同一把池锁下循环检查停机或可领取条件。提交时按新增就绪数与休眠线程数的较小值逐个唤醒，完成时为当前线程保留一项就绪工作，停机广播。写完候选结果并结束释放回调后，在池锁内递减后继依赖，仅最后一个生产者入队后继。剩余数归零后通知等待者，所有者在同一把锁下复查。禁止在工作线程、持锁区或 `NoWaitScope` 内等待业务屏障。 |

**粒度和成本**　输入量为 N，块长为 G，块数为 ⌈N/G⌉。空输入由消费者直接发布空结果。普通批处理沿用默认 256 项一块。[正式变换与可见性](../engine/runtime_2d/runtime_app_sim.cpp)按冻结的存活实体数执行两阶段 `ParallelForRange`（先并行计算 `ActorTransformCandidate` 世界变换与包围盒，再并行执行可见性剔除），默认 `transformChunkSize = 64`、`visibilityChunkSize = 64`，按配置固定分块。零工作线程逐块内联，原生多线程每波最多 32 块。需要事实排序的独立变换用 `ParallelForWaves`，整批预留，逐波排空，最后一次发布。不可拆的依赖图超限直接拒绝。

**C03/C22 显式工作线程策略、宿主清单接线与累计计量（Wave 1 `c4d0721` + Wave 2 `4fe6c12`）**　[jobs.hpp](../engine/kernel/jobs/jobs.hpp) 新增 `WorkerPolicy`（`Auto = -1`、`InlineZero = 0`、显式 `1..kMaxWorkers(8)`）、`IsValidWorkerPolicy` / `HardwareConcurrency` / `ResolveWorkerCount`、`JobSystem::Reconfigure(allocator, policy)`（在作业回调、`NoWaitScope`、活跃批次中或策略越界时拒绝并保留原池与会话），以及 `Metrics::waves` 与跨批次累计 `CumulativeMetrics` / `JobSystem::TotalMetrics()`。[runtime_app.hpp](../engine/runtime_2d/runtime_app.hpp) 与 [runtime_app.cpp](../engine/runtime_2d/runtime_app.cpp) 提供纯 Foundation ABI 的 `WorkerThreadPolicy`、`WorkerThreadConfig`、`ResolvedWorkerThreadConfig`（`InspectWorkerThreadPolicy` / `ResolveWorkerThreadPolicy`）与 `RuntimeJobDiagnostics`。Wave 2（`4fe6c12`）进一步将清单 `runtime.workerThreads` 接通至 Windows/Native 与 Web 宿主启动路径：[windows_worker_config.hpp](../shells/windows_dx12/windows_worker_config.hpp)、[windows_manifest_wiring.hpp](../shells/windows_dx12/windows_manifest_wiring.hpp) / `windows_manifest_wiring.cpp`、[windows_startup.hpp](../shells/windows_dx12/windows_startup.hpp)（`LoadWindowsManifestWorkerConfig` / `InitializeWindowsRuntimeWithWorkers`）、[windows_host.cpp](../shells/windows_dx12/windows_host.cpp)、[native_package.cpp.tmpl](../templates/native/native_package.cpp.tmpl) 与 [runtime2d_main.cpp.tmpl](../templates/web/runtime2d_main.cpp.tmpl) 在启动前校验并应用 `runtime.workerThreads`（非法值失败关闭，Emscripten/WASM 统一钳位至 0 线程内联，原生多核按 `min(requested, hardware_concurrency - 1, 8)` 解析并写入启动诊断）。

**C03-1220 计量与恢复**　原生池任一工作线程创建失败时，通知已启动线程退出，全部回收后降级为零线程，`Workers()` 报告实际并发度。所有者可在 `Stop` 后重新 `Start`。池存储分配失败仍返回错误。平台线程句柄只在私有实现出现。普通图和 `Batch` 仍按图计量。`ParallelForRange` 的 `Last()` 汇总本次所有波实际领取、归还、窃取和队列峰值，失败也保留已执行数。`completion` 只含前 32 次完成，读取上限为 `min(returned, kMaxNodes)`。睡眠与唤醒沿用池生命周期累计值。修正前双线程执行 65 个块时只报告末波 1 个，修正后快照计数按 65 个消费。公共布局与调用方式保持不变，按 [RFC-0019](rfc/0019-runtime-transactions.md) 重建库与消费方，复测 32、33、64、65 块及部分线程启动失败后的重试。

每波 V 个节点、W 个工作线程。保留前置掩码和完成时线性扫描，调度扫描合计 O(V²)，单次查找可领取任务 O(max(1,W))。图编译另有显式依赖按名称查找成本，E 个引用最多比较 O(EV) 次名称。全批冻结和复制 O(N)，事实原地堆排 O(N log N)，暂存 O(N)，分波只限制队列容量。先测量准备、抢锁、空唤醒、等待、归并和实际消费，再决定是否有依据改变布局。

## 2. 失败、取消和结果归并

派发前容量不足则整批拒绝。任何块失败后停止新领取，未领取任务按取消结算。每个已领取节点恰好执行一次释放回调（若登记），按已执行的失败节点中最小输入序号报告错误，跨波加全局起点。禁止自动重放副作用。输出缓冲过小或屏障被拒时保持批次，所有者修正后可重试提交结果或取消。

单批取消用 `CancelAndDrain`，停止领取、等待已领取任务归还、清空队列后允许下一批。卸载先 `Close` 禁止新提交，再排空、唤醒退出并由 `Stop` 回收线程和池。释放顺序为任务及回调退出、批次借用结束、释放上下文与快照、卸载模块。跨帧资源按[内存域](memory.md)持有。旧批次的 `Finish` 和 `Cancel` 必须同时匹配当前上下文和私有批次回调，失配只断开旧引用。所有者发布前再用当前 session、完整 WorldKey、请求序号和数据版本核对票据，过期结果全部丢弃。

数值保留输入下标，事实独立按 `(tick, phase, producerOrder, sourceKey, ordinal)` 排序，同键重复则两列均不发布。生产者序号取稳定系统顺序，源键取冻结的实体身份，序号取该源内事件序。禁止用块号、线程号或完成时刻参与事实键、随机流和归约顺序。世界所有者独占最终写回。

## 3. 可复核的反例

| 输入和扰动 | 通过条件 |
| --- | --- |
| 513 项切成 256、256、1，完成顺序为 2、0、1 | 与内联执行、反向完成和另一切块大小逐项比较。每项恰好一次，严格档状态字节和事实序完全一致 |
| 两个 Worker 同时领取唯一任务 | 任务体、释放动作与依赖递减各一次。空队列不忙等 |
| 依赖 A → B → A，或 B 要写 A 仍在借用的列 | 环在装配时报错，冲突写串行，无半注册系统 |
| 33 个独立块，末波失败或事实键与首波重复 | 单图拒绝，分波路径两列哨兵不变，重试只发布一次 |
| 所有者排空后以同一批次地址提交普通作业，再调用旧批次完成或取消 | 旧调用返回取消，新作业仍由新票据排空一次，旧输出不变 |
| 多生产者同时解锁最后一个后继，或等待者遇到空唤醒 | 后继看见全部写入且恰好运行一次，空唤醒重新等待，停机无滞留 |
| 中间块失败，另一个块晚于卸载请求返回 | 无半批提交，外部副作用为零，最终在途计数为零，旧世界不被修改 |
| 后台暂停跨过多个零步帧后恢复 | UI 控制泵继续工作，权威输入无重复。旧回放夹具核对不同线程数下首个恢复 tick。LIB 核对未交付输入和恢复后的应用帧 |

每个反例记录输入、票据、领取与归还数、首个错误、输出指纹和下一次成功操作。故障保留原始轨迹。

## 4. 正式游戏验收（领域 03 · CHECK-04）

**现状**　[调度专项](../tests/check04_job_gameplay/evidence.md)记录独立模拟的 60 步跨端一致性与取消排空结果。[Runtime2D](../engine/runtime_2d/runtime_app_sim.cpp) 在固定步依次执行并行变换（`ActorTransformCandidate`）与 `ExecuteVisibilityPass`，计算候选可见性并核销世界票据；Wave 1/2 新增 [runtime2d_mt_parity.cpp](../tests/job_stress/runtime2d_mt_parity.cpp)、[manifest_worker_wiring.cpp](../tests/job_stress/manifest_worker_wiring.cpp) 与扩展后的 [job_stress.cpp](../tests/job_stress/job_stress.cpp) 验证多档工作线程策略、`Reconfigure`、`runtime.workerThreads` 清单宿主接线及两阶段并行结果的逐位一致性。正式交付游戏消费多线程结果与移动真机热降频长稳仍按下列条件分别核实，仅对照派发计数或独立校验和不能完成 [CHECK-04](../specs/006-m5/work.md)。

**实施顺序与验收**　按[工业级验收方案](engineering/PRODUCTION_READINESS.md)逐步交接，前一步反例保留在后续回归中。

1. 先在 [job_stress](../tests/job_stress/job_stress.cpp) 固定 §3 反例，再在 `graph.cpp`、`jobs.cpp` 复核依赖、唤醒及排空。用 WASM 验内联，用 Android 专项验实际 0、1、多工作线程。记录队列峰值、窃取、休眠、唤醒、等待、分配次数和峰值字节。线程数不足的档位标未测。
2. 在 `runtime_app.cpp` 先固定事实键和快照寿命，再调整粒度与批次复用。在 [Runtime2D 回归](../engine/runtime_2d/tests/test_runtime_2d.cpp) 对照同一可见集、提交顺序和绘制量，保留旧粒度回归。权威路径冻结角色状态与玩家输入，分块计算现有规则的候选位置，由所有者核对票据后发布，记录下一步实际读取的位置。慢块期间切关复用世界槽位，迟到结果不得修改新世界或重复计分。
3. 在 [CHECK-04](../tests/check04_job_gameplay/evidence.md) 对照直接串行、内联和 Android 工作者的逐步状态与事件。按[性能规程](engineering/PERFORMANCE_BUDGET.md)为桌面和移动浏览器分别回放同一外部 Web 制品，执行 SUST-02 至少 30 分钟，覆盖切关、暂停恢复和热降频。报告端到端 P50、P95、P99、最大值及首个分歧。无外部制品时保留模块证据，整局待验。零工作线程只报告串行开销。
