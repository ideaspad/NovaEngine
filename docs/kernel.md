# 微内核与基础库（Foundation & Kernel）

> **[ADR-0033](adr/0033-engine-library.md) 后续开发**　[装配与帧](architecture/target/runtime.md)定义目标契约。保留生命周期、任务、作用域和逆序清理。原固定步、回放和业务状态事务只解释旧驱动。游戏决定零至多次推进，内核不代为调度模拟。另见[模块组合](architecture/target/modules.md)。

> [方案评审稿](./design-review.md) · **所属总纲**：[architecture.md](./architecture.md)<br>
> **职责边界**：提供不依赖全局游戏状态的基础库（`Foundation`）和负责模块装配、服务发现、作用域副作用托管与固定阶段调度的控制平面微内核（`Kernel`）。

---

## 1. 设计理念：双平面运行时与 Harness 思想取舍

引擎将低频控制逻辑与高频实时计算明确解耦为两个平面：
- **控制平面（`Kernel`）**：承担“模块如何发现、依赖校验、作用域管理、副作用回收与安全启停”，吸收现代插件化 Harness / Cordis 的组合灵活性；
- **执行平面（各功能模块热路径）**：承担 60fps 帧循环计算，**装配期绑定阶段回调**，帧调度直接遍历已排好的区间，不按实体查服务。

### 1.1 插件化 / Harness 机制取舍矩阵

| 机制 | 是否采用 | 在 NovaEngine 中的精确规则 |
| :--- | :--- | :--- |
| **插件装配** | **采用** | 正式游戏由 `Runtime2DPlugin` 注册阶段回调。其内部服务由 Runtime2D 组合。独立扩展遵循相同的依赖与卸载契约 |
| **Context / Scope 作用域** | **采用** | `EngineApp` 每插件持有一个 `EffectScope`，World 资源由所属运行时管理，禁止全局可变单例 |
| **Effect Tracking（副作用追踪）** | **采用** | 插件在 `Build()` 注册的 Stage 系统、Pass、事件、服务全挂入其 `EffectScope`，退出时 LIFO 逆序自动清理 |
| **Service Registry** | **严格限装配期** | 启动装配期用于模块发现与依赖注入；调用 `LockForRuntime()` 后，在帧循环中调用 `Find()` 返回空指针 |
| **Module Graph（模块依赖 DAG）** | **采用** | 启动期拓扑排序，自动检出重复注册、缺失依赖、循环依赖并返回结构化错误 |
| **低频 Event Bus** | **仅限控制平面** | 仅用于低频控制通知（窗口 Resize、热重载通知、设备丢失）；高频游戏事件走 `SceneWorld::EventQueue` |
| **全异步 Promise 执行模型** | **拒绝** | 破坏帧预算与确定性回放；统一采用确定性固定步长，多核采用显式 JobSystem |
| **进程级 IPC 微内核通信** | **拒绝** | 跨进程序列化吞吐无法支撑 60fps 实时游戏循环 |

---

## 2. `Foundation` 基础库（`engine/foundation/`）

[Godot Core 迁移方案](foundation.md)定义来源、类型映射和差异。[内存方案](memory.md)定义分配域、失效点与失败原子性。分配器和驻留表属于显式实例。

`Foundation` 不依赖 `Kernel` 或任何游戏业务，离线工具（Shader 编译器、绑定生成器、资产烘焙器）和单元测试可单独链接 `nova_foundation`：

| 子模块 | 核心内容与设计约束 |
| :--- | :--- |
| **`Result<T>` / `Error`** | C++20 显式错误返回，热路径采用显式错误。第三方库若依赖捕获，按 [PAL §4.1.2](./platform.md) 校验编译与链接配置，在适配层转换错误 |
| **`Memory`** | 64B 对齐 `LinearArena`（帧临时内存）、固定容量 `PoolAllocator`、`SlabAllocator`、统一内存统计探针（当前/峰值/分配次数/失败次数） |
| **`Containers`** | `SmallVector<T, N>`（避免小集合堆分配）、`FixedBitset`、`FlatHashMap`（开放寻址高缓存命中） |
| **`Math`** | `Vec2 / Vec4 / Mat3 / Rect / RectInt / AABB2D / ColorRGBA8 / ColorF`，以列向量计算 `p′ = M × p`，2D +Y 向下，NDC 深度 `[0,1]` |
| **`Handle64`** | 通用 64-bit 代际句柄基础工具（`[Tag, Generation, Index]` 位打包与检验） |
| **`StringName`** | 实例内可分片的 Intern 字符串 ID（O(1) 指针/整数比较；支持单线程 WASM 无锁编译期退化） |
| **`PRNG`** | 确定性伪随机数生成器（`PCG32` / `Xoroshiro128+`），支持显式 `Seed` 与状态快照 |
| **`Logging`** | 分级日志（`Trace / Debug / Info / Warn / Error / Fatal`）、结构化回调 Sink（可同时输出控制台、文件与 `AI Probe`） |
| **`Hash`** | 确定性 64-bit / 128-bit 稳定哈希（`XXH3` / `FNV1a`），用于 `TypeGUID`、`PipelineKey` 与 Replay 状态指纹 |

---

### 2.1 引擎基础类型契约

按 [ADR-0012](adr/0012-stl-boundary.md) 使用 `nova` 自有数据类型，不得别名化或包装标准容器。类型特征、初始化列表、移动语义和线程原语可用于底层实现。下表列出内核消费者要求，具体类型、迁移进度和可用范围由 [Foundation](foundation.md) 统一定义。[双端实验空壳](../probes/common/evidence.md)和[独立样例](../probes/foundation/evidence.md)仅作对应路径的历史对照。

| 需求 | 所有权与失败语义 |
| --- | --- |
| `FixedArray<T, N>`、`Span<T>`、`StringView` | 固定数组内联持有元素。两种视图只借用指针和长度，文本长度按 UTF-8 字节计。容量为零、空段、偏移越界和失效点分别检验。 |
| `Array<T>`、`Queue<T>`、`String` | 持有存储并记录分配器。显式准备容量，返回失败时保留旧值。批内不增长，写入前验证逻辑上限。移动后源对象可析构。队列另验满载、环绕和先进先出。 |
| `Unique<T>`、`Shared<T>` | 前者仅移动，后者用于明确共享的载荷。记录释放函数、分配域、线程和最终持有者。禁止跨 C ABI 传对象，资源句柄和设备围栏另按所属模块管理。 |
| `Callback<Signature>` | 保存调用入口、上下文和释放责任，注册时确定存储与撤销路径。异步调用持有有效票据，拒绝过期调用，注销等待在途访问结束。禁止调用时分配。 |
| `Optional<T>`、`Choice<...>` | 显式记录是否有值或当前分支，只构造和销毁活动成员。空值与零分开。脚本程序输入的互斥分支与脚本值 `Variant` 分开。 |
| 算法与语言辅助 | 移动与转发允许使用标准语言辅助。最值、排序与查找采用引擎算法并明确稳定性、临时空间和失败行为。 |

验收按需要这些类型的首个消费者执行。用受限分配器注入失败，核对原值、存活对象数、重复释放和下一次有效调用。预留成功后跑到容量边界，断言无额外分配。缺少实际消费者验证的能力保持待验。

---

## 3. `Kernel` 控制平面与固定步调度

**04 实施决定**　沿用 [FIX-03](../specs/009-industrial/work.md) 的逐步提交和首错停止。正式 Web 游戏由一个 `EngineApp` 调度，宿主负责采样与生命周期，内核独占前台限步和丢弃计量，世界所有者负责撤销未提交写入。接口以[内核声明](../engine/kernel/core/kernel.hpp)和[调度实现](../engine/kernel/core/kernel.cpp)为准。下文把当前行为与尚须验证的交付条件分列。

[Godot 计时](https://github.com/godotengine/godot/blob/4.5-stable/main/main_timer_sync.cpp#L379-L429) 与 [Phaser 恢复采样](https://raw.githubusercontent.com/phaserjs/phaser/v3.90.0/src/core/TimeStep.js#L412-L501) 提供区分前台追赶与后台恢复的参考。项目的提交点遵循[场景 §4](scene.md)与[失败恢复契约](architecture/FAILURE_RECOVERY.md)。

### 3.1 核心数据结构与接口

| 所有者 | 持有和借用 | 失效与释放 |
| --- | --- | --- |
| [Runtime2D](../engine/runtime_2d/runtime_app.cpp) | 持有内核、宿主服务实现、输入、场景和脚本状态。向内核注入借用的 `PlatformHostServices`，向插件借出运行时上下文 | 先停生产者和内核，确认无在途借用，再析构插件及其上下文、分配器和宿主 |
| `EngineApp` | 独占插件、依赖计划、作用域、服务表、阶段表、作业池、会话令牌及时间账。插件名和依赖视图由插件保持不变 | 一次停机撤销本次装配。插件对象与图保留至内核析构，可重新初始化。运行期禁止修改装配表 |
| 插件与 `EffectScope` | 服务表借用服务指针，插件保证其寿命。阶段名复制到宿主分配域，回调借用上下文，控制事件载荷只在回调内有效 | 每次注册关联撤销项，按后进先出释放。删除服务时同时核对键和注册代次，旧项不能删除同键新服务 |

**注册事务**　装配线程先验证参数和容量，再预留映射与清理槽，成功后发布。服务拒绝空指针、重复键和运行期写入，运行期查找返回空。阶段和事件注册必须检查返回值。按 [RFC-0012](rfc/0012-p0-lean-playable-web-core.md)，`ServiceRegistry` 改走宿主注入分配器（不再使用私有 `HeapAllocator`），清理上限提至每插件 64 项、阶段与控制事件表提至 256 项，`m_state` 改用原子语义避免 `TryEnter` 跨线程借用竞态。超限返回容量错误，分配失败保留既有绑定和计数，禁止丢弃返回值后继续构建。

### 3.2 `ModuleGraph` 启动装配与逆序销毁算法

1. **注入与建图。** 在 `Idle` 调用 `Inject`、`AddPlugin`。按 UTF-8 非空名称及稳定 ID 拒绝非法名、重名和 ID 冲突。`Initialize` 复核宿主、有限步长（0 到 1 秒，开左闭右）、有限帧上限（0 到 3600 秒，开左闭右）、非零子步上限和令牌余量。
2. **依赖排序。** [图编译器](../engine/kernel/jobs/graph.cpp)按依赖名称构造前置位掩码。每轮从可执行集合选注册最早者。缺依赖报告消费者和缺失名，出现环用深度优先搜索输出实际闭环。图失败时零次调用 `Build`。
3. **装配与发布。** 进入 `Building`，清空步号、余量和丢弃量，记录生命周期代次。按计划逐个 `Build`，校验阶段屏障，启动作业池。稳定插入排序按阶段、固定子阶段、`order` 排列回调指针，同键保留注册序。切出七个连续区间，锁定服务表，进入 `Live`，递增会话代次再开放借用。Runtime2D 还需成功加载首关才可向调用方交付。
4. **失败回退。** 构建失败或取消时只清理当前未完成插件的作用域。屏障或作业池失败时撤销全部已构建插件。按逆拓扑对成功插件依次执行 `Shutdown` 和 `DisposeAll`，清空阶段区间、事件和计数，回到 `Idle`。首关加载失败走正常停机路径。
5. **排空。** `Live → Draining` 关闭新借用与作业提交。异步调用须以原会话 `Token` 成功 `TryEnter`，每次进入配对一次 `Leave`。所有者在借用归零后重试 `Shutdown`，作业池停止后进入 `Disposing`，解锁服务表并逆序撤销。以 `Stopped()` 确认完成。不得在回调里自旋等待，也不得在仍有借用时销毁内核，当前析构路径会终止进程。

**成本边界**　设插件数为 M、依赖声明数为 D、阶段注册数为 S。按名称比较次数计，当前线性解析依赖和扫描式拓扑排序合计 O(M² + MD)，稳定插入排序最坏 O(S²)。每个节点一个 32 位依赖掩码，计划与阶段索引占 O(M + S) 固定槽。每帧执行 K 步，固定阶段和显示阶段分别有 F、V 个回调，调度遍历 O(KF + V + 1)，不计各回调和宿主泵内部成本。控制事件单独线性扫描订阅者。预热后分别测调度器分配次数、回调耗时、等待和作业归并，禁止以调度器无分配推断整帧无分配。

### 3.3 所有权、失败语义与隔离测试

**每帧顺序**　所有者拒绝重入，每帧先泵一次生命周期控制和 IO。每一步按 First → FixedUpdate → PostUpdate 执行。First 冻结输入，固定子阶段依次为 Decision、PrepareCommands、Motion、StructuralCommit、Hierarchy、GatherInputs、Simulate、ApplyResults。只调用已注册项，普通 FixedUpdate 注册归入 Decision。结构提交最多一次，Hierarchy 至 ApplyResults 每项均要求直接前项已注册。`order` 只在同一子阶段生效。成功结束后每显示帧执行一次 Update → Extract → Render → Last，Headless 跳过 Extract 和 Render。失败时可能不执行 Last，临时资源须在退出路径释放。

**前台记账**　[Web 帧循环](../templates/web/runtime2d_host.js.tmpl)把前台相邻采样的完整秒差经[导出入口](../templates/web/runtime2d_main.cpp.tmpl)传给 `AdvanceFrame → Tick`。[PAL 采样](../engine/platform/core/host.cpp)同样保留前台长帧。禁止宿主先裁到 250 ms。非有限增量拒绝，负增量按零处理。内核默认步长 1/60 秒、帧上限 250 ms、最多 4 步。保留每秒 144000000000000 单位的整数累加器，裁剪后的增量四舍五入，步长至少一个单位。检查加法与步号溢出，禁止回绕。

| 输入或分支 | 处理及可观察结果 |
| --- | --- |
| 有效前台增量 d，步长 h，帧上限 L | 先将超出 L 的时间记为丢弃，累加 min(d,L)。仅在整步成功后扣 h。成功达到子步上限后，剩余整步计入丢弃，保留不足一步的余量。按整数精度核对“期初余量 + d = 成功步数 × h + 期末余量 + 本帧新增丢弃” |
| First、FixedUpdate 或 PostUpdate 首错 | 保留帧上限已截去的时间。失败步和后续步均不扣时，不执行子步上限丢弃，允许期末余量含整步。修复后以 `Tick(0)` 消化积压，不再送原帧时间 |
| 暂停、恢复或生命周期代次改变 | 暂停清空余量，不追帧、不增加丢弃。恢复首个实时帧只重置基准，下一帧重新累计。模拟冻结，控制泵及菜单可响应；按 [RFC-0012](rfc/0012-p0-lean-playable-web-core.md) 暴露四时钟域 `FrameTimeView{fixedDt, visualDt, uiUnscaledDt, interpolationAlpha}` 与 `InterpolationAlpha()`，暂停期间 `uiUnscaledDt` 保持受限真实帧长，不再冻结 UI 过渡动画 |
| `StepFixedTicks(n)` | 未暂停时精确请求 n 步，忽略实时子步上限，不借用实时积压。失败后只重试未完成数。暂停时不推进。禁止用精确步进补算仍在实时积压中的步骤 |
| 表现、提交或呈现失败 | 保留已提交模拟与输入位置，单报表现阶段错误。重建设备或表现资源后从已发布快照重绘，不重演玩法 |

**首错和成功前缀**　`AbortFrame` 保留首错，停止后续回调和余下步。内核在回调内暴露尝试步号，固定阶段失败后退回上一步。调用前后的 `CurrentTick` 差表示已提交前缀，现有 `Result<void>` 只传成功或错误。实施时由运行时在同一会话采集调用前后步号、世界、首错阶段、错误码、失败位置与已完成数，附在同一次失败诊断中。禁止从批次长度推算成功数。若回调要求停机，应在提交边界处理，未完成步不可因调度提前关闭而计为成功。

**世界提交**　内核只能回退自己的步号。Runtime2D 应在 PostUpdate 全部成功后一次确认模拟、脚本字段、随机状态、结构、输入消费和事件。任一前置阶段失败，撤销本步候选，恢复脚本宿主和世界及派生状态，禁止重复投递已确认事件。尤其要验证可见性作业在 PostUpdate 报错时已写入的场景与相机状态。脚本回灌失败须隔离该世界并从有效快照或重载恢复。仅记录恢复错误或仅比较步号均不足以通过。

**顿帧/时间缩放与 120 帧耗时分位数（Wave 11 `8b31a6f`）**　在 [kernel.hpp](../engine/kernel/core/kernel.hpp) / [kernel.cpp](../engine/kernel/core/kernel.cpp) 新增零堆分配的 `KernelTimeScaleController` 与 `FrameTimingRing`（`EngineApp` 同步暴露 `SetTimeScale`/`SetMaxHitstopSeconds`/`TriggerHitstop`/`ClearHitstop`/`TimeScaleController`/`FrameTiming`/`FrameTimingStats`/`ResetFrameTiming`）：
- `KernelTimeScaleController` 在 `kTicksPerSecond` 整数域执行 `[0.0, 4.0]` 时间缩放与有界顿帧（`HitstopPolicy::ExtendMax`/`AccumulateClamped`/`Replace`，对 NaN/Inf/负值或越界输入失败关闭且不污染状态）；顿帧期间 `scaledDt` 与 `visualDt` 为 0 而 `uiUnscaledDt` 继续按未缩放帧长推进，到期当帧保持 `scaledDt = 0` 防止补帧突进；
- `FrameTimingRing` 固定缓存最近 **120** 帧 `FrameTimingSample`（`simUs`/`renderUs`/`totalUs`/`fixedStepsExecuted`/`wasHitstop`），通过栈内就地排序以零堆分配精确计算 `FrameTimingSummary`（`p50Us`/`p95Us`/`p99Us`/`maxUs`/`meanUs`，支持 `FrameTimingMetric::Total`/`Sim`/`Render`）；回归见 [harden_kernel.cpp](../tests/harden_kernel/harden_kernel.cpp)（**11,806** 项检查在 MSVC 与 WASM 逐位一致）。

### 3.4 领域 04 工业化验收

按以下次序实施，保留原 KERN、TICK、E05、REC-03 和 FIX-03 的输入与判据。每步留存修订、配置、输入、阶段日志、首个分歧、恢复后的下一次操作及独立复核。下列反例是验收要求，当前覆盖以[交付总表](engineering/PRODUCTION_READINESS.md)为准。

| 顺序与落点 | 最小反例及通过条件 |
| --- | --- |
| 1 · [图与内核](../engine/kernel/core/kernel.cpp) → [内核回归](../tests/harden_kernel/harden_kernel.cpp) | 重名、缺依赖、环带下游、重复结构提交、缺前项，均拒绝发布。在第 k 个插件注册服务、事件、阶段后分别失败，验证清理顺序、服务计数归零及同一实例重启。持令牌停机，最后一次 Leave 后再停，重启拒绝旧令牌 |
| 2 · [内核帧循环](../engine/kernel/core/kernel.cpp) → [Runtime2D 回归](../engine/runtime_2d/tests/test_runtime_2d.cpp) | 步长 10 ms、上限 95 ms、最多 4 步，送入 120 ms 应执行 4 步、丢弃 75 ms、余 5 ms。再送 5 ms 恰好一步。以相同输入按 30、60、120 Hz 分组，逐步比对状态与事件 |
| 3 · [运行时阶段](../engine/runtime_2d/runtime_app.cpp) → [运行时验证](../engine/runtime_2d/verify.py) | REC-03 保留首步脚本错误曾使内核 +3、模拟 +1 的反例。以 10 ms 步长送入 30 ms，分别在第 1、2、3 步失败，内核与模拟增量均应为 0、1、2，余量分别为 30、20、10 ms，无新增丢弃。实时与精确路径分别续跑，比对无故障轨迹、输入顺序和副作用次数。另注入 PostUpdate 失败、恢复失败与渲染失败 |
| 4 · [Web 宿主](../templates/web/runtime2d_host.js.tmpl) → [宿主回归](../tests/web_host/verify.py) | 用调用方工程或临时输入导出，驱动真实 rAF 入口。默认配置前台间隔 5 秒应推进 4 步，新增丢弃大于 4.5 秒。后台等长间隔恢复首帧零推进、零新增丢弃，下一正常帧推进一步。暂停菜单计时、首击与焦点交错另验 |

按 [ADR-0024](adr/0024-four-platform-delivery.md)，Windows、Android、iOS、Web（桌面与移动浏览器同一制品分测）均为正式游戏交付与开发验证目标，SUST-02 在各目标平台及真机连续运行 30 分钟记录尾帧、丢弃、内存和首次差异。按 [ADR-0022](adr/0022-showcase-regression.md) 不恢复退役专项，历史结果不能替代当前制品复测。

## 4. 三张 DAG 与运行模式裁剪

### 4.1 三张依赖图的边界分工
- **`Module Graph`（模块依赖图）**：归属 `Kernel`，负责启动/销毁顺序与服务装配。
- **`CPU Execution Graph`（Stage -> System DAG）**：单线程采用固定 7 Stage + 显式 `order` 顺序执行（单线程 Web 与确定性回放）。原生多核模式使用读写掩码冲突分析与 Work-Stealing `JobSystem`（见 §5）。
- **二维绘制依赖**由[二维渲染器](./renderer-2d.md)管理。绘制按画布顺序与资源读写关系提交，扩展须声明所用资源并遵守既有画序。

### 4.2 按运行模式组合

| 运行模式 | 运行时组合与用途 | 不加载模块（按链接图与运行时验证裁剪） |
| :--- | :--- | :--- |
| **Web 游戏** | WASM + WebGL2，同一制品供桌面与移动浏览器使用。Runtime2D 持有场景、资产、脚本、输入、二维渲染、UI 与需要的特效。程序来源与裁剪按[打包方案](packaging.md)分档验收 | 离线烘焙器、原生图形后端 |
| **Windows / Android / iOS 原生游戏** | 按 [ADR-0024](adr/0024-four-platform-delivery.md) 作为正式交付与开发验证目标，各原生壳按目标后端核对生命周期、输入、渲染、正式导出与多核调度 | Web 宿主和浏览器接口 |
| **Headless 模拟** | `Scene` + `Asset` + `Scripting` + `DaScript` + `Input` + `Probe`，按需加入无显示依赖的扩展 | RHI、渲染、UI、窗口壳 |
| **Headless 布局** | 模拟组合 + `RmlUi` + 度量及空绘制适配器 | 真 GPU 后端、窗口壳，不能截帧 |
| **Null RHI 测试** | 独立 `RHI + Null`，可叠加管线验证命令 | 原生 GPU 后端，不产出像素 |

---

## 5. 多线程 `JobSystem` 的执行契约

任务依赖、跨线程发布、队列耗尽与确定性归并见 [Job System](job-system.md)。Web 正式运行时使用零个 Worker。原生多核模式下，`JobSystem` 遵循以下约束。
- **底层模型**：固定 Worker 线程池（硬件线程数大于 1 时至多创建 `N-1` 个 Worker，返回 0 或 1 时顺序执行）+ 每 Worker 本地 **Work-Stealing Deque**，主线程保留给窗口事件/输入/UI；
- **退化开关**：`Runtime2DApp` 在 Emscripten 下设置 `EngineConfig::workers = 0`，由所有者驱动作业。保持工作批次的输入冻结、屏障和确定性归并，不能以零 Worker 成绩声称并行收益；
- **粒度铁律**：绝不为单个实体创建 Job，最小任务粒度为批量数据块（如每 256 个实体、单个 RenderPass Recording Group 或单次资源异步解码）。
