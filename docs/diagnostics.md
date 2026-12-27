# 调试可视化、性能剖析与崩溃诊断规范（Diagnostics & Profiling）

> **[ADR-0033](adr/0033-engine-library.md) 后续开发**　[观察与追溯](architecture/target/devtools.md)定义目标契约。诊断样本按实例、应用帧、代码、内容和设备关联。旧 tick 只在游戏提供时附加。精度、开销、缺测与日志脱敏继续按下文验收。

> [方案评审稿](./design-review.md) · **所属总纲**：[architecture.md](./architecture.md) · **底层 RHI 统计**：[rhi.md](./rhi.md) · **AI 诊断协同**：[ai-probe.md](./ai-probe.md)<br>
> **范围**　按 [ADR-0020](adr/0020-core-scope.md) 和 [ADR-0024](adr/0024-four-platform-delivery.md)，覆盖 Windows、Android、iOS 与 Web（桌面与移动浏览器同一 Web 制品分测）四平台正式交付与开发验证。基础 API 只依赖 Foundation，PAL 提供单调时钟，宿主负责采样与持久化，Renderer/UI 适配器负责可视化。领域 23 的实施顺序见 §6。

---

## 1. 构建档策略与统一指标契约（`engine/diagnostics/`）

| 构建档 | DebugDraw / CPU·GPU Trace | 日志 / 断言 / 崩溃采集 |
| :--- | :--- | :--- |
| **Debug** | 全开，支持本地捕获与完整验证 | 详细日志、符号、全部断言 |
| **Development** | 按 Profile 采样、内置 HUD、受权 Probe | 限流结构化日志、崩溃报告 |
| **Shipping** | **编译期宏彻底移除** DebugDraw 与重型 trace（保留低成本基础计数） | 脱敏错误日志 + 合规启用的崩溃处理 |

> **零开销边界声明**：“零开销”仅对编译期禁用的宏调用承诺（不求值参数、不分配命令、CI 检查二进制无 backend 符号，**不以运行时 `if` 冒充编译剔除**）；保留的基础计数与 crash handler 仍有可测成本，需对照开关差值。

以 [diag_profile.hpp](../engine/diagnostics/diag_profile.hpp) 和 [telemetry.hpp](../engine/diagnostics/telemetry.hpp) 为准。`DiagnosticsServer` 最多注册 32 项指标，其中直方图最多 8 项，标签基数上限 64。检查注册与写入的错误码。`CaptureSnapshot` 写入调用方提供的定长数组，另取截断数量。线程间合并分桶后再计算分位数，禁止平均各线程 p95。日志单独走 `StructuredLogger`。

- **防高基数爆炸**：Metric 注册时固定标签基数上限，**严禁将玩家 ID、URL、动态文件路径或任意字符串作为 Metric Label**。

---

## 2. Debug Draw（2D 调试可视化契约）

[DebugDrawCollector](../engine/diagnostics/debug_draw.hpp) 初始化时一次分配。默认上限为 10,000 条线、2,048 个矩形、1,024 个圆与 1,024 个标记。世界或屏幕空间命令携带世界、层和剩余秒数。世界销毁时清理对应命令，超额时丢弃新提交的图元并记录帧内与累计数量。提交时不扩容，不阻塞仿真。

---

## 3. CPU / GPU Profiler、内置 HUD 与内存追踪

### 3.1 CPU / GPU Profiling 约束
- **CPU Zone**　每个采样线程独占一个 `CpuProfiler`。异步任务使用 `correlationId`，拒绝跨线程闭合 Scope。Tracy 仅作参考。
- **GPU Timestamp（Tier 1+）**：经 RHI `QuerySet` 记录，**延迟 N 帧读取（严禁为 Profiler 调用 `WaitIdle`）**；显式处理 timestamp period、wrap、disjoint 与 DeviceLost；**并发多队列耗时绝不可直接相加为总 GPU 帧时间**；不支持 Query 的后端（如部分 WebGL2）标注 `Unavailable`，**绝不用 CPU Submit 时间冒充 GPU 耗时**；
- **Web 开发档 HUD 目标**：以**帧时间（ms）为主而非仅看 FPS**，提供 1–5s 滚动窗口 p50/p95/p99 曲线、各 Stage 耗时条、DrawCalls / `BatchBreaks` / `UploadBytes`、纹理上传、脚本堆、固定步数与内存分项；支持导出 JSON / Chrome Trace，加载画面与后台切换单独标注防污染玩法基线。

### 3.2 按 `MemoryTag` 追踪与 Soft/Hard 主动内存回收

使用 [memory_pressure.hpp](../engine/diagnostics/memory_pressure.hpp) 的 `MemoryTagStats`，分列 `liveBytes`、`pendingFenceBytes` 和 `highWaterBytes`。历史枚举不扩大交付范围。

- **统计口径防混加**：严格区分 `CPU allocated`、`CPU committed`、`WASM linear memory capacity / used`、`JS heap`、`GPU allocation estimate`、`OS RSS / PSS` 与 `asset resident bytes`，**不同口径存在重叠，严禁直接相加**；仅对同一时刻样本求总峰值，不得把各模块历史峰值相加；第三方库无法挂钩分配器时如实标明 `estimate / unknown`；
- **Soft / Hard 主动回收防 OOM**：由 `FeatureProfile` 设置软/硬预算阈值；触及 **Soft 阈值** 时主线程按优先级调用各模块注册的 `ReclaimCallback`（清理冷缓存、冷字形页、低优先 LOD，**严禁在 allocator 内部递归触发回收**）；触及 **Hard 阈值** 时拒绝非关键新加载并保留错误/恢复界面，不强删 pinned 资源；
- **Web 驻留增量**按[整局预算](engineering/PERFORMANCE_BUDGET.md) 记录。每次保留同一指标、采集工具版本、统计范围、采样间隔和时间序列。令装载前基线为 B，窗口增量峰值为 `max(R(t) − B)`。跨进程、切后台后计量对象变化或取不到基线时，该段不能和前段相减。记录独立绝对值和缺口，同时观察空宿主自然波动。短时间双份资源并存另记分配事件，不能将稀疏采样的最高点表述成真实峰值上界。
- **回收顺序测试**。在语言切换、换包和 GPU 在途时注入压力，记录每项请求释放字节、当下真正收回字节和等待围栏字节。新旧快照都被引用时拒绝超预算的发布，旧画面须仍可交互。不得按“已请求释放”提前授予同一份容量。
- **泄漏回归口径**：通过“反复进出场景 / 取消异步水合 / 设备丢失重建 / 连续热重载”前后的常驻差值与未释放对象数区分缓存与真实泄漏。

---

## 4. 断言分级、日志脱敏与跨平台崩溃诊断

参照 [Unity Web 诊断](https://docs.unity3d.com/6000.0/Documentation/Manual/webgl-debugging.html)，将问题定位所需的符号映射与对应构建关联，保持脱敏。同一游戏的不同构建、同一构建的不同启动须分别可识别。

| 断言级别 | Debug | Development | Shipping |
| :--- | :---: | :---: | :---: |
| `NOVA_DEBUG_ASSERT`（如禁查 `ServiceRegistry`） | 中断并打印栈 | 移除 | 移除 |
| `NOVA_ASSERT`（逻辑不变式） | 中断并打印栈 | 诊断回调 + 栈 | 脱敏日志或受控降级 |
| `NOVA_VERIFY`（带副作用关键校验） | 保留表达式并中断 | 保留并记录 | 保留并返回 `ErrorCode` |

- **日志隐私红线**：结构化日志自带重复限流；**严禁记录认证 token、密码、支付凭据、玩家聊天原文与含个人信息的完整本地路径**；错误码与面向用户的本地化文案严格分离；
- **失败现场**　信号或异常回调仅写预分配的固定内存区，禁止分配、抢锁、调用脚本或阻塞式 I/O。私有符号与 SourceMap 仅离线留档。Android 开发壳用系统报告对照原生崩溃与 ANR，Web 归因按 §6 执行。

---

## 5. 开销目标与测试门禁
- **参考预算（待实测）**：Development 开启基础 HUD + CPU 采样时 CPU p95 增量 ≤ 1 ms、诊断自身内存 ≤ 8 MiB（诊断模块单独打 `MemoryTag`）；
- **测试矩阵**：单测环形队列溢出、Histogram 合并、Tag 分配/释放配平、日志脱敏规则；集成 GPU disjoint/DeviceLost、WASM 内存增长、浏览器内存压力与受控异常重载；CI 校验 Shipping 禁用 DebugDraw 后二进制无残留符号；10K Debug Lines 压测。

## 6. 领域 23 的正式游戏验收

**现状**　[Runtime2D](../engine/runtime_2d/runtime_app.cpp) 在正式启动时验证构建与会话身份，按单调时钟限流，单列呈现帧、模拟步和世界。世界回滚失败时先锁存现场再写日志。首错中的 `memoryTrusted=false` 表示当前全局记账不可采信，保留的历史高水位不能当作当前峰值。Web 宿主管理跨重启记录。既有 [DIAG-01 至 DIAG-06](../tests/diagnostics/evidence.md) 覆盖 10K 线开销与模拟延迟读回，[SUST-04](../tests/sust04_crash_diag/evidence.md) 的 WASM 重启试验使用 Node 文件系统。各平台实际验证程度以[交付总表](engineering/PRODUCTION_READINESS.md)为准。

### C23 的开发档帧记录

[运行时接口](../engine/runtime_2d/runtime_app.hpp)与[帧采样器](../engine/diagnostics/telemetry.hpp)仅在 `NOVA_DIAG_ENABLE_HEAVY_TRACE` 开启时提供相应开发能力。按 [RFC-0019](rfc/0019-runtime-transactions.md) 重建引擎、调用方与工具。每个实例在运行线程使用自己的采样器，`DevFrameProfiler()` 返回的借用指针仅在当前初始化到关闭之间有效。运行时关闭后仍需保留的观察结果用 `InspectDevSceneJson()` 复制到宿主提供的分配器，调用方须保证分配器的寿命。

- `AdvanceFrame` 进入内核后按尝试序号记录传入的帧间隔、内核耗时、固定模拟、提取、渲染调用和提交步数。同帧多次模拟合计耗时。跳过的阶段、无有效单调时钟和倒退时钟报告缺测。呈现帧号仅在实际产生新输出时有效，直接调用 `RenderFrame` 或 `StepFixedTicks` 不会产生完整内核帧记录。
- 同一引擎映像内，独立采样器与各运行时实例共享单调递增的 64 位尝试号。宿主保存完整的原始帧身份。并行实例可能导致尝试号不连续，不能按差值推算呈现次数或采样数量。尝试号耗尽时停止记录新帧，保留最后记录及已提交的读回，并拒绝新查询。跨引擎映像或卸载模块之前，宿主须排空或取消待回调的查询。
- 每次尝试最多成功登记 64 个不同的 GPU 查询号，同时在途上限为 64。查询号仍在途或本次尝试已用过时，重复登记返回 `AlreadyExists`，跨队列也一样。超出任一容量返回 `OutOfCapacity`，拒绝不会占用查询槽。原查询结束后才可在后续尝试中复用其编号，设备丢失会取消在途查询。
- 运行线程在有硬件查询的成功呈现后记录 `Latest()` 返回的身份，并用 `SubmitGpuPass` 登记查询号、固定 Pass 名与队列号。异步结果到达后以原身份调用 `CompleteGpuPass`。设备丢失时清理在途查询，换代后的同号查询拒绝旧读回。未接入的后端显示 `UnsupportedBackend`。调用方不得以 CPU 耗时、截图等待时间或没有帧号的硬件计数替代。
- [Windows 开发壳](../shells/windows_dx12/windows_frame_timing.hpp) 以最后提交的令牌登记 `D3D12.Direct`。在后续呈现时检查[原命令槽的围栏](../engine/rendering/rhi/backends/d3d12/d3d12_timestamps.inc)，槽已复用则标记 `Dropped`。时间范围为该命令列表内的 `Record`，不计前置上传、额外命令列表、重绘和显示等待。独立[硬件用例](../tests/rhi_d3d12/test_d3d12.cpp)检查回读、过期、丢设备和换代。
- 开启 `EnableDevObservation` 后，Probe 从实际世界读取实体与时钟。检查 `entitiesComplete` 后再使用实体列表。`diagnostics.metrics.cpuFrame` 标明最近的内核帧，`gpuSubmission` 标明最新完成的 GPU Pass 所属原帧，两者可能分属不同世界。单个 `gpu.pass_ms` 不可用作整帧 GPU 时间。
- [运行时集成用例](../tests/diagnostics/test_frame_probe.cpp)使用 NullDevice、可控时钟与合成延迟查询，覆盖真实运行时到 Probe 的数据传递。硬件计时、设备长稳、正式 Web 重启与发行成本需要按下列条件另验。
- **Wave 3 四子系统结构化遥测快照（`3130eaf`）**：在既有 [telemetry.hpp](../engine/diagnostics/telemetry.hpp) / [telemetry.cpp](../engine/diagnostics/telemetry.cpp)（保持 `engine/diagnostics/` 精确 **7 个公共头**不变，不新增公共头）内定义四类固定大小零堆分配 POD 快照结构（`JobPoolTelemetry`、`UiSubsystemTelemetry`、`VfxSubsystemTelemetry`、`ScriptHotReloadTelemetry`），并在 `NOVA_DIAG_ENABLE_HEAVY_TRACE` 下提供单调序号戳记的零分配 `TelemetryCollector`（`UpdateJobs` / `UpdateUi` / `UpdateVfx` / `UpdateScripting`、`CaptureSnapshot` 返回 `SubsystemTelemetrySnapshot`、`ClearSubsystem` / `Reset` 与确定性 `ExportJson`）。`NOVA_DIAG_SHIPPING` / `NOVA_SHIPPING` 下 `TelemetryCollector` 及其导出实现严格编译剔除，纯 POD 类型零发射符号；回归覆盖 [test_diagnostics.cpp](../tests/diagnostics/test_diagnostics.cpp)、[purity_probe.cpp](../tests/diagnostics/purity_probe.cpp) 与 [tests/diagnostics/verify.py](../tests/diagnostics/verify.py)。
- **Wave 4 Runtime2D 实时子系统遥测接线（`37bf4e5`）**：在 [runtime_app.hpp](../engine/runtime_2d/runtime_app.hpp)、[runtime_app.cpp](../engine/runtime_2d/runtime_app.cpp) 与 [runtime_app_render.cpp](../engine/runtime_2d/runtime_app_render.cpp) 落地非拥有式 `AttachTelemetryCollector` / `QueryTelemetryCollector` / `PublishSubsystemTelemetry`，在固定步与渲染帧完成时将实时作业池、UI 主题、VFX 实例与脚本热重载指标写入 C23 `TelemetryCollector`，并经 C24 `LocalProbe::InspectSceneJson()` 输出；Shipping 档（`NOVA_SHIPPING` / `NOVA_DIAG_SHIPPING`）严格编译剔除且零发射符号，回归见 [test_runtime_telemetry.cpp](../engine/runtime_2d/tests/test_runtime_telemetry.cpp)。
- **Wave 10 内存驻留直方图与宿主收缩遥测（`7b9bf47`）**：在既有 [telemetry.hpp](../engine/diagnostics/telemetry.hpp)、[telemetry.cpp](../engine/diagnostics/telemetry.cpp) 与 [memory_pressure.cpp](../engine/diagnostics/memory_pressure.cpp) 增补零分配 POD `MemoryResidencyTelemetry`（8 档 `sizeHistogram[8]`、`totalActiveBytes`、`globalPeakBytes`、`liveAllocCount`、`refusedFreeRetries`、`lastTrimReclaimedBytes`、`lastTrimSkippedPinnedPools`）、`SubsystemTelemetryMask::MemoryResidency`、`TelemetryCollector::UpdateMemoryResidency`（宏 `NOVA_TELEMETRY_UPDATE_MEMORY_RESIDENCY`）及非拥有式压力收缩桥接（`MemoryPressureTrimBridge`、`BuildMemoryResidencyTelemetry`、`PublishMemoryResidencyTelemetry`、`HostTrimReclaimCallback`、`RegisterHostTrimCallback`、`EvaluatePressureAndPublishResidency`）。严格保持 `engine/diagnostics/` 精确 **7 个公共头**不变，在 `NOVA_DIAG_SHIPPING` / `NOVA_SHIPPING` 下全部桥接与采集实现编译期剔除且 **0 泄漏符号**（不含物理 OS RSS 自动采样）；回归覆盖 [test_diagnostics.cpp](../tests/diagnostics/test_diagnostics.cpp)、[purity_probe.cpp](../tests/diagnostics/purity_probe.cpp) 与 [tests/diagnostics/verify.py](../tests/diagnostics/verify.py)。
- **Wave 12 帧时分位数与合批/着色器卡顿遥测（`30f3c5c`）**：在既有 [telemetry.hpp](../engine/diagnostics/telemetry.hpp) 与 [telemetry.cpp](../engine/diagnostics/telemetry.cpp) 增补零分配 POD `FrameTimingTelemetry`（`p50Us`、`p95Us`、`p99Us`、`maxUs`、`meanUs`、`sampleCount`、`hitstopActive`、`timeScaleMilli`）与 `RenderBatchShaderTelemetry`（`totalBatches`、`mergedDrawCalls`、`breaksByTexture`、`breaksByPipeline`、`breaksByBlend`、`breaksByScissorClip`、`psoCacheHits`、`psoPrewarmHits`、`psoColdCompiles`、`psoMaxColdCompileUs`），扩展 `SubsystemTelemetryMask::FrameTiming` / `RenderBatchShader`、`TelemetryCollector::UpdateFrameTiming` / `UpdateRenderBatchShader` 及编译期宏 `NOVA_TELEMETRY_UPDATE_FRAME_TIMING` / `NOVA_TELEMETRY_UPDATE_RENDER_BATCH_SHADER`。严格保持 `engine/diagnostics/` 精确 **7 个公共头**不变，在 `NOVA_DIAG_SHIPPING` / `NOVA_SHIPPING` 下全部采集与 JSON 导出实现编译期剔除且 **0 泄漏符号**；回归覆盖 [test_diagnostics.cpp](../tests/diagnostics/test_diagnostics.cpp)、[purity_probe.cpp](../tests/diagnostics/purity_probe.cpp) 与 [tests/diagnostics/verify.py](../tests/diagnostics/verify.py)。

### 23 实施决定

沿用 [SUST-04](../specs/009-industrial/work.md) 和 DIAG-01 至 DIAG-06。以下为接入顺序和复核条件。涉及 Web 壳与运行时边界的字段需同步生成、编译和验收，先记录接口兼容影响，避免单侧更改调用约定。

1. **从清单传递构建身份。** [导出器](../tools/project_builder/nova_builder/pipeline.py) 已生成 `build-manifest.json`。[Web 宿主](../templates/web/runtime2d_host.js.tmpl) 在 `bootWebHost` 核对模板、清单、bootstrap 与实际 WASM 等必需文件摘要，通过后将清单的 `buildId` 经 [nova_r2d_init](../templates/web/runtime2d_main.cpp.tmpl) 和 [ProjectConfig](../engine/runtime_2d/runtime2d_types.hpp) 传到 `Runtime2DApp::Initialize`。初始化时复制到会话自有存储，禁止保留临时 JS 传入的指针。缺失、含 NUL、超过 63 字节或与模板不一致时在开始游戏前报错，不截断或回退到游戏名。离线按清单 SHA-256、WASM SHA-256 与构建号匹配符号，避免同名游戏或相同构建号混淆。
2. **每次启动只开一次会话。** 宿主为正式实例分配非零、与同源存量记录不冲突的 64 位会话号，跨 JS/WASM 用两个 32 位值无损传递。以游戏、原制品摘要和会话号为键，隔离并行标签页。先确认旧会话已结束或失去持有者，不能把仍活动的页面计为中断。每次新启动重置日志和首错，调用一次 `BeginSession`。切关、重开一局、暂停恢复、热更和 WebGL 上下文重建沿用当前会话。构建探针不得写正式记录。诊断元数据不得改变玩法指纹或回放结果。
3. **有界记录和采样。** 按 [log_crash.hpp](../engine/diagnostics/log_crash.hpp) 保留 32 条日志和 32 个限流槽。满环覆盖最旧记录，分别报告覆盖数、抑制总数和下一条同键输出携带的抑制数。按级别、分类、错误码和稳定模板分组，默认每 1,000 ms 最多发 3 条。用单调毫秒计时，独立记录实际帧号、模拟步和世界。跨线程读日志用 `CopyRecordAt`。开发档每帧记帧间隔与计数，启用详细采样时逐帧记录模拟、渲染准备与提交，每帧末归并数据。CPU 事件环 64 项，满时丢新并计数。GPU 最多 64 个在途查询，完成环 64 项，延迟回读并按提交帧归属。采样关闭、缺测、查询丢失和设备失效均要保留原因，禁止补零或强制同步。
4. **先锁存首错，再处理普通日志。** 在可确认的致命失败点独立调用 [FailureCaptureBuffer::CaptureSignalSafe](../engine/diagnostics/log_crash.cpp)，不受日志配额影响。保留构建号、错误码、帧、步、世界和内存高水位。后续失败仅累加次数。消息缓冲 512 字节，摘要 1,536 字节，均含终止符。分类、字段名、模板、构建号只允许预定义值或已校验标识，消息和字段值先脱敏再截断。JS 错误与未处理拒绝只保留允许的错误码及脱敏摘要，禁止持久化原始堆栈和任意对象。可恢复脚本错误、设备丢失和后台挂起不能直接标为崩溃。
5. **重启只归因一次。** Web 宿主在诊断获准时用本地 IndexedDB 事务保存活动标记。异常回调外再提交首错与标记。WASM 已不可调用时仅保留宿主可验证的异常证据。正常退出在清理成功后调用 `EndSessionCleanly` 并删除对应活动标记，不能覆盖已确认崩溃。重启时校验版本、长度、身份和校验和。完整记录按 `ClassifyResidualMarker` 分类，确认崩溃优先于清理，系统内存终止须有显式证据。仅有残留归未知中断，损坏记录单列且不采信内容。按原键在同一事务写入去重结果并删除已消费的标记和首错，事务中断后重试。存储不可用时退回内存并标注跨次归因缺测，不阻塞游戏或伪报恢复成功。
6. **检查发行成本。** [诊断构建](../engine/diagnostics/CMakeLists.txt) 默认 `DEVELOPMENT`。让 [Web 构建模板](../templates/web/runtime2d_CMakeLists.txt.tmpl) 在创建目标前显式映射两个 Web 发行档到 `NOVA_DIAG_PROFILE_MODE=SHIPPING`，核对编译定义、链接图和实际 WASM。按[性能预算](engineering/PERFORMANCE_BUDGET.md)分设备对照同输入和绘制量，分开测开发档开关、发行保留项与完全裁除对照。§5 仅为开发档参考目标。计入诊断缓冲、宿主副本、持久化耗时和丢样数量，缺设备或外部游戏制品时保留未测。

**验收反例**　先跑[诊断单测](../tests/diagnostics/test_diagnostics.cpp)，再用同一导出包在桌面和移动浏览器复验。让同模板 Warn 达到配额后触发 Fatal，首次致命错误必须可见。暂停超过窗口、连续写第 33 条日志、在首错后触发二次失败，分别核对限流、覆盖和首错不变。向消息、字段及宿主异常中注入测试用敏感文本，逐项检查日志、摘要和本地记录。替换清单、并行启动两页、换版本后重启、重启清理中断、禁用存储均须保留结果。下列三组记录须关联制品摘要和原始样本。

1. 换关时按会话、世界和提交帧关联 CPU 任务、资源上传、分域内存与 GPU 各 Pass。延迟读回归入原帧，设备重建后旧样本标为不可用。暂停期间日志限流仍用单调时钟。
2. 对照正常退出、受控崩溃和强制终止。重启后按构建与会话关联脱敏首错和宿主报告，仅有残留标记时归为未知中断。确认可重新开局，二次重启不重复报告。
3. 开发档切换 HUD 与采样核对 §5。检查发行包剔除调试绘制与重型跟踪，另用同配置对照构建量出保留计数、日志与崩溃采集的 CPU p95 增量、内存峰值和包体差值，核对玩法回放一致。

*参考项目*：[Tracy Profiler](https://github.com/wolfpld/tracy)
