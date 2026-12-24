# 内存所有权、容量与失败恢复

[Foundation](foundation.md) 定义类型，[Kernel](kernel.md) 提供装配上下文，[场景](scene.md) 决定发布点；当前进展与阻塞见[当前交接](HANDOFF.md)与[工程欠项](engineering/TECH_DEBT.md)。[性能预算](engineering/PERFORMANCE_BUDGET.md)区分核心回归与外部制品验收。下表按资源寿命划分责任，实际记账域和实施顺序见 §4。

## 1. 分配域

| 分配域 | 所有者与可用存储 | 可以回收的条件 |
| --- | --- | --- |
| 引擎实例 | 装配方注入基础分配函数和上下文。长期元数据、驻留字符串表和模块登记使用独立域 | 插件停止接收调用，在途任务和全部子域已释放 |
| World | 实体、组件池、脚本宿主状态与结构命令。固定槽用 Pool，多种小块用 Slab，稀疏页按需开辟 | 销毁代次先失效。已发布快照有自己的所有权，最后读者退出后释放对应页 |
| Frame | 64 B 对齐的线性 Arena，用于当帧提取和排序临时数据 | Last 阶段完成当帧 CPU 读取。跨 tick 事件、异步结果与 GPU 在途数据不得依赖该区域 |
| Job | 每个活动任务借用独立临时范围，任务可被其他 Worker 执行 | 结果已转交独立缓冲区，任务结束并析构局部对象。暂停或迁移任务不能借用线程栈 |
| 资产与脚本 | 由版本化载荷持有。候选与当前版本分域，第三方实例经创建方释放 | 成功交换后等待旧读者退出，失败只释放候选。切换期间统计双份常驻及迁移临时峰值 |
| GPU 与显示资源 | 上传 Ring、设备本地分配、字形页与设备扩展资源分别计账 | 相关提交围栏完成、设备代次匹配、读者和设备回调退出。CPU 引用归零不代表设备已完成 |

基础库接收分配函数、上下文、大小和对齐。系统内存入口由宿主注入，基础库不导入上层服务。设备分配和第三方分配无法接入钩子时单列来源和未知量。每个所有者同时定义析构顺序和实际释放线程。

## 2. 容量检查与提交

1. 校验逻辑数量上限。若请求新增 n 项，先验证已有数量不大于上限，再比较 n 与剩余数量。对齐必须是非零二次幂。空区间不解引用。零字节在 Arena 内校验对齐后不推进游标，Slab 拒绝该请求，DomainBoundAllocator 至少为 1 B 取整后预留并按原请求归还。
2. 校验取整、元素乘法、元数据和对齐填充。运算在目标位宽内检查，避免先溢出再比较。范围不足时返回状态，不改游标与调用方输出。超出支持对齐的请求显式拒绝。
3. 扩容时先准备候选块及反向索引，复制可恢复的元素。任意一步失败，逆序析构已构造项并保留旧数据。不能回滚的移动只能在全部检查完成后执行。
4. 所有者一次提交新指针、容量、索引和代次。旧借用在替换时失效。发布期间无法安全换存储时延后到结构提交点。热循环禁止隐式扩容。
5. 失败诊断至少保留域、请求字节、对齐和错误码，使用预分配记录。记录失败不得递归分配或将半成品暴露给调用方。

**例子。** 一块容量 256 B 的 Arena 已用 193 B。若基地址对齐 64 B，接下来申请 1 B 并要求 64 B 对齐，下一合法偏移为 256，拒绝后游标仍为 193。改为对齐 1 B 并申请 63 B 可恰好填满。另在 wasm32 验证 2³¹ 个 4 B 元素，取整合法而字节数溢出。

## 3. 跨端与预算

按域记录活跃量、峰值与分配失败次数。记账路径失败时标明哪些域及时间段仍然可信。[Unity Web 内存模型](https://docs.unity3d.com/6000.0/Documentation/Manual/webgl-memory.html) 说明堆容量和对象占用不能互换。线性内存容量与已跟踪活跃量之差还包括空闲空间和分配器开销。缺少单独计数的第三方驻留量标为未知。

WASM 内存增长后宿主按当前 buffer 重建视图，回调返回时重验范围和代次。单次调用期间若可能重入并触发扩容，同样废弃旧视图。固定容量、允许增长与拒绝分配三个场景分别检查恢复。第三方可能直接终止的分配路径单列能力缺口。

同一分配只归属一个叶子域。分别报告请求、已保留、活跃、峰值、失败次数和在途待释放字节。父域聚合子域，禁止把已计入父域的区块再次相加。各域独立峰值不能相加代替全程同一时点的峰值。宿主驻留、WASM 堆、GPU 与扩展内存分别记录，空场景与运行峰值仍按[预算判读](roadmap.md)在同一产物上核验。

[域分配器](../engine/foundation/accounting/domain_bound_allocator.hpp)的当前保留量等于活跃块的对齐容量加在途待释放容量，峰值取这一和在各时点的最大值。保留量不含分配器头部和额外对齐开销，与账本活跃峰值、进程驻留分别报告。将 64 B 延迟回收后再申请 64 B，当前活跃为 64 B，保留峰值应为 128 B。排空后当前量可归零，历史峰值仍保留。见[回归输入](../tests/memory_domains/evidence.md)。

反例覆盖第 k 次分配失败、满槽重试、世界复用、GPU 延迟三帧、热更双份载荷、异步读者未退、析构线程错误。核对首次失败位置、旧状态、在途计数以及恢复后第一次操作。

## 4. 领域 02 工业化验收

### 02 实施决定

**现状与目标**　[Runtime2D](../engine/runtime_2d/runtime_app.cpp) 已接入 [TrackedMemorySession](../engine/foundation/accounting/tracked_memory_session.hpp) 落地分域记账、失败锁存与可信样本冻结（按 [RFC-0012](rfc/0012-p0-lean-playable-web-core.md) 补录进公共伞头 `foundation.hpp`，[DomainBoundAllocator](../engine/foundation/accounting/domain_bound_allocator.hpp) 退为独立测试路径，不再作为生产默认包装）。以下保留分配路径与故障验收要求。

**分配路径与布局**　保留宿主注入的 [AllocatorContext](../engine/foundation/memory/allocator.hpp) 和实例私有账本。`runtime2d_root` 只汇总。`runtime2d` 负责实例、场景、输入和特效，`render2d` 负责渲染器与批次 CPU 存储，`ui2d` 负责 UI 和字形适配器，`jobs2d` 负责任务批次。按实际出资的分配器记一次，跨模块借用不转账。实例本体由父分配器创建，绑定后补记一次，退出时先排空子对象再注销本体，最后由原父上下文释放。初始化失败仅逆序撤销已成功的步骤。

| 存储 | 实施选择与成本 |
| --- | --- |
| 正式路径 | Runtime2D 各域通过 `AllocateOwned` 和 `ReleaseOwned` 配对转发，保留父上下文和对齐，无额外逐块头。申请量按原大小记，保留量和活跃量按父请求大小记，最小为一个重试链节点，含下一块地址、原大小、对齐和域。宿主分配器内部开销单列未知。裸 `Allocate` 和 `Release` 保留原大小与调用方重试语义，禁止跨组混用。[DomainBoundAllocator](../engine/foundation/accounting/domain_bound_allocator.hpp) 仍只在独立测试中使用。 |
| 帧与任务 | [LinearArena](../engine/foundation/memory/linear_arena.hpp) 在装配时按容量预留，按标记回退，析构先于复位。任务输出移交后才归还临时区。预热后容量不足显式拒绝本次操作，仅在下一个安全准备点按 §2 扩容。 |
| 固定槽与小块 | [PagedPool](../engine/foundation/memory/paged_pool.hpp) 加页保留已有地址，槽代次回绕时隔离。[Slab](../engine/foundation/memory/slab_allocator.hpp) 复用 16、32、64、128、256 B 五档，每页 32 块，空页留至分配器析构。父账本只计整页，槽利用率另报。先量化页内浪费和扫描成本再调整布局。 |

**记账与并发**　沿用 [MemoryAccounting](../engine/foundation/accounting/memory_accounting.hpp) 的 32 个域和 16 条预分配失败明细。分配与回收均先检查全局及叶子到根的整条链，再统一写入。每次事件的成本随域深度线性增长，当前两层。明细满后保留首错、累计丢弃数，禁止递归分配。单线程 Web 由所属线程串行访问。并发路径用同一实例锁保护更新、失效标记与一致快照，锁外调用父分配器、诊断和设备回调。父上下文不支持并发时由所属线程预分配任务区。仅在工作线程静止时借用 `MemoryLedger()`，不得跨关闭保存指针。峰值按记账提交顺序计算，宿主在途分配另测。

| 故障点 | 处理与可复核结果 |
| --- | --- |
| 创建域失败、父分配失败或新块登记失败 | 创建域失败则终止装配。父分配失败记录请求。新块登记被拒则按原上下文释放未交付块，返回失败，旧对象与旧账保持原值。撤销释放失败时保留归属和首错，停止该实例继续分配，禁止报告清理完成。 |
| 正式路径父释放失败或成功后扣账失败 | 析构后把合法原块的所有权移交会话。父拒绝时保留原账，使用块内已结束生命周期的存储链接待重试项，暂停接收新申请。工作线程退出后，所有者排空重试链，物理归还成功才扣账，禁止重复析构。最后成员析构期的拒绝由外层持有至原父接受，重试入口为 `DrainRetainedMemory`。扣账失败锁存首个失效事件、域与时间，受影响域、祖先和全局从该点到实例关闭均标为不可用于验收。 |
| 延迟释放与复用 | 由资源所有者等待末位读者与对应设备代次的围栏。支持延迟记账的域按 `MarkDeferredFree`、`CompleteDeferredFree` 转移和扣减，失败不改变块状态。普通转发路径在实际归还前保持活跃，在途量仅作明细，禁止重复相加。 |

**可拒绝归还的宿主边界（MEM-06 / STAT-02）**

`Unique`、`Shared`、`Array` 和 `String` 在析构、替换或回滚时会结束对象的生命周期。交给它们的上下文必须接管每次合法归还。默认 `HeapAllocator` 满足此约定。可能对合法块返回 false 的裸父分配器只能用于调用方自行保留指针、检查结果并重试的接口，或先经下述宿主适配。把这类父分配器直接交给容器，析构后会丢失重试所需的地址。自定义删除器同样承担接管责任。

显式包含 [host_owned_allocator.hpp](../engine/foundation/accounting/host_owned_allocator.hpp)，由宿主持有不可搬迁的 `HostOwnedAllocator<N>` 实例，构造时传入父上下文。先构造父，再构造适配器，最后构造所有消费者。通过 `Context()` 给容器、可能跨越运行时关闭的观察结果或宿主服务提供同一上下文。见[可执行的宿主接入用例](../tests/memory_domains/test_tracked_session.cpp)中的 `HostOwnerLifecycle`。Runtime2D 四域已经配对使用 `AllocateOwned` 和 `ReleaseOwned`，已有保证的默认堆无须再套一层。若把适配器作为运行时父，宿主必须另查外层保留量，内外账本存在覆盖，不得相加。

- N 是该实例可同时交付或正在交付的块数，包含容器扩容期间同时存活的新旧块。实例内预留地址、原大小与对齐，申请和归还最多扫描 N 个槽，满载拒绝新申请，不触碰旧块。释放时只接受同一实例仍存活、地址和参数均匹配的块。调用方必须串行使用同一块，归还后不得再用原指针，尤其不能用地址判断跨代身份。
- 适配器沿用会话最小保留量及原块内链。合法交回后，即使父拒绝，重试责任也已转交，原槽可释放。此时 `CopySnapshot` 中 retained 非零，activeBytes 保留原账，新分配暂停。父必须保留拒绝块的有效存储。父允许并发时可由不同工作线程交回不同块。先排空工作线程，再由单一宿主调用 `DrainRetained()`，失败保留实例与父，恢复后再试。每次排空遇拒绝立即返回，不能在析构中循环尝试。
- 终止接入时先停止新工作，销毁所有消费者，包括最后一份共享引用与脱离运行时的观察结果。调用 `Close()` 后不再接受分配，未交回的合法块仍可归还。只有 `Close()` 成功才可销毁适配器和父。失败时由仍存活的宿主保留二者，在未交回块释放或父恢复后再次关闭。永久拒绝时报告未完成，不得宣称释放成功。

这项适配增加独立头和宿主实例的固定存储，无额外全局队列，保持现有容器、`AllocatorContext`、正式域和游戏接口的布局。选用它的宿主按自身并发峰值选择 N 并重建。内存预算要包含适配器本体和微小块最小保留量。适配器内有独立账本，宜放在稳定宿主成员或保证归还的宿主堆上。WASM 的 64 KiB 栈上避免叠放多个账本和快照。未选择的分配路径行为不变。

**尺寸分桶归因、分域驻留报告与显式宿主收缩策略（Wave 9 `50c8cf0`）**

- 在 [memory_residency.hpp](../engine/foundation/accounting/memory_residency.hpp) 落地固定容量零分配的 `AllocationSizeHistogram`（8 档二次幂尺寸分桶 `<=64B`、`<=256B`、`<=1KB`、`<=4KB`、`<=16KB`、`<=64KB`、`<=256KB`、`>256KB`，所有算术检查先于状态修改，高水位在释放后保留直至显式 `Reset()`）与 `MemoryDomainResidencyReport`（支持最多 32 个域的父域汇总，按同一时点真峰值记录 `globalPeakHighWatermarkBytes` 而非各域独立峰值求和，避免在 WASM 64 KiB 栈上叠放）。
- 在 [host_memory_trim.hpp](../engine/foundation/accounting/host_memory_trim.hpp) 落地显式宿主内存归还策略 `IReclaimableMemoryPool` 与 `HostMemoryTrimCoordinator`（最多注册 32 个带代际句柄 `TrimPoolHandle` 的池）：`TrimReclaimableMemory(targetBytes)` / `TrimAllReclaimableMemory()` 按优先级降序（同级按注册序 FIFO）收缩并在达到目标字节后即停；对标记固定或存在在途引用（`SetPoolPinned` / `BeginPoolInFlight` / `IsPinnedOrInFlight`）的池严格跳过而不调用 `TrimBytes()`；当宿主拒绝归还时返回 `MemoryPoolTrimStatus::RefusedHostReturn` 并将重试次数诚实记入 `MemoryTrimResult`、协调器与关联的 `MemoryDomainResidencyReport`。
- 在 [tracked_memory_session.hpp](../engine/foundation/accounting/tracked_memory_session.hpp) 增补 `RefusedFreeRetryCount()`（全局及按域汇总），完整单元测试覆盖见 [test_accounting.cpp](../engine/foundation/tests/test_accounting.cpp)。**诚实边界**：上述组件提供引擎侧零分配驻留归因与显式收缩契约，不替代操作系统物理 RSS、WASM 线性堆驻留与多平台真实长稳实测。

**实施顺序与验收**

按 [RFC-0019](rfc/0019-runtime-transactions.md) 重建所有 Runtime2D 消费方。旧版调用方不得和新版库混用。公开内存报告保留原字段偏移，尾部增加 `globalTrusted` 和 `invalidDomains`。失效项仅显示最后可信样本，故障捕获同时传递可信位。详细失效时间、原始计数和最后可信值通过 `CopyMemorySnapshot` 获取。宿主应在销毁运行时前显式关闭并核对 `HasRetainedMemory`，若父持续拒绝则保留实例和父上下文，恢复后再排空。不得将未完成归还计为零泄漏。

1. 按 [MEM-01 至 07、STAT-01 至 03](../specs/002-m1/work.md) 先固定布局、容量与统计不变量。在[内存域测试](../tests/memory_domains/verify.py)覆盖 §2 边界、双 64 B 延迟释放、祖先溢出及第 17 条失败记录。核对所有祖先和全局未发生部分更新，明细满后仍可正常分配和归还。
2. 在 [Runtime2D](../engine/runtime_2d/runtime_app.cpp) 收口装配、转发和退出错误分支，保持 [RuntimeMemoryReport](../engine/runtime_2d/runtime2d_types.hpp) 布局。按[集成测试](../engine/runtime_2d/verify.py)逐点注入父拒绝、登记拒绝及释放后扣账失败，核对父回调次数、失效范围与可恢复情况下的首次重试。结合 [CHECK-03](../tests/check03_bundle_peak/verify.py) 与[生命周期回归](../tests/soak_2d_lifecycle/verify.py)验证双包、离屏扩容失败保留旧内容、同预算重试及排空。历史 [54 处注入](../tests/check03_bundle_peak/evidence.md) 仅作原批次对照。
3. [BUD-02](../specs/009-industrial/work.md) 在固定步与帧边界复制 CPU 计数，按会话、步、帧与单调时间关联[诊断](diagnostics.md)、渲染器追踪字节和宿主样本。对照[专项验证](../tests/bud02_memory_attribution/verify.py)拒绝第三方缺测填零或用容量差代替。相同负载分列预热、稳态、满载失败和重试的分配次数、峰值、锁等待和采样开销，比较诊断开关前后结果。稳态记账与快照复制不得引入堆分配。
4. [领域 02](engineering/PRODUCTION_READINESS.md) 的整局验收依赖外部调用方提供同一 Web 制品。桌面和移动浏览器分别采加载前基线、空场景稳定 30 秒、整局重开、换包和上下文恢复，记录排空后驻留趋势、可测空闲量和最大连续空闲块。宿主终止计失败，缺制品或可靠驻留数据记未测。旧 D1 的 40,000,000 B 和 220,000,000 B 仅保留为原研究参考，现行判定遵循[性能预算](engineering/PERFORMANCE_BUDGET.md)。
