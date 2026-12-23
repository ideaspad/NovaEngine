# C18-B 脚本粒子后端契约

本文补充 [RFC-0019](../../../../docs/rfc/0019-runtime-transactions.md)、[局部时间](../../../../docs/architecture/presentation/time-events.md) 和 [P19](../../../../docs/architecture/presentation/particle-compute.md)。正式接入点为 Runtime2DApp、PresEffectPlay、NEF1 计划和 LiveVfxBackend。

## 接口与迁移

LiveVfxBackend 末尾新增 supportsTimedTrail，默认 false。LiveVfxDispatch 末尾新增 firstStep、historyCapacity、historyLifetimeSteps、historySpacing、historyWidth、keepTail。旧源码按尾部默认值保留立即发射行为。两结构体大小与对齐可能变化，旧二进制不能混链。需一起重编 Runtime2D、引用公开头的所有目标、平台壳与测试，在所有设备重建入口重新绑定回调。旧回调若没有明示能力只能消费原始突发。勿按 C++ 对象内存传输协议，着色器参数单独编码。

原始立即突发的布局号和摘要保持不变。新单源计划使用独立的布局号 0x54494d01 和布局摘要。旧包没有这个变体时不可由运行时猜测开启。重烘焙才可走新 GPU 路径。调试反射和正式布局互斥，烘焙缓存身份同时区分目标与工具模式。混用旧工具与新请求应返回编译失败。新包提供 CPU 变体，旧环境仅能在显式策略允许时退回 CPU。

Windows D3D12、Android Vulkan 和 iOS Metal 烘焙定时变体。P12 缓存键包含实际命令选项，旧生产缓存重新烘焙。各后端独立声明运行时能力，Metal 仍须在目标机验收。WebGL2、GLES3 基础档继续只交付 CPU。Auto 遇到能力、变体、布局、资产形状或 RT 范围不支持时可选 CPU。ForceGpu 或禁止该退路的资产拒绝播放，回执须失败。已提交绘制出错、资源耗尽或设备丢失时不静默改档。

## 候选发射器和绑定

Runtime2D 加载、换场和设备重绑按同一顺序准备发射器和输出。VfxSystem 新增 PrepareSpawnEmitter、PrepareSpawnEffect、CommitPreparedSpawn 和 DiscardPreparedSpawn。预备成功只提供绑定所需的代次，实例与列缓冲由独立候选持有。绑定或世界切换失败时丢弃候选，保持下个代次、实例 ID、已发布粒子、步号、能力报告和状态指纹。提交时无分配地移入空槽，随后才切换世界或退役旧发射器。

同一系统同一时刻只允许一个候选。预备固定步与候选互斥，冲突调用返回 InvalidState。取消候选和取消固定步互不影响。原有 SpawnEmitter、SpawnEffect 继续立即发布。VfxSystem 私有布局和 Runtime2D 过渡状态变化，所有模块、宿主和测试需要重新编译。资产格式、脚本线格式和已发布句柄的代次约定不变。

## 脚本操作 8

普通固定步中，StageVfxEvent 占 56 字节、一个 VfxPlay 预算，不创建批内局部引用。挂点 UUID 为零时使用世界坐标，非零时按本步场景结构刷新后的世界矩阵转换局部点。只取发射时的位置。暂停、重启、无效挂点、非有限数值、非正数量或缩放均拒绝。

非零 ID 必须命中当前 NPAC 的 NEF1 计划。只接受单节点、一次立即发射、无死亡级联且数量匹配的计划。方向为零、缩放为一、白色着色时走同一表现批次，回执可查询实例。其余参数拒绝，避免替换资产语义。

ID 为零需要显式默认资源或开启 enableCompatibilityEmitter。仅支持活动的单个世界空间 CPU 发射器。新增 VfxSystem::PrepareFixedStepWithBursts，保留原两参入口。候选页完成本步常规发射之后再按调用顺序发射脚本粒子，无独立句柄和表现回执。数量超过剩余容量拒绝整步。方向非零时以其单位向量替换粒子平面速度方向，保留抽样速率。着色按 RGBA 分通道相乘，缩放作用于粒子尺寸。两者持续作用于后续曲线值。首次覆盖为该发射器的候选及活动缓冲分别按粒子容量增加每粒子 8 字节，纳入内存统计。编译时请同步重建 VFX 与 Runtime2D 模块。

## 步进与输出

* 步号为每次播放的绝对局部步，按资产 stepHz、时间域的整数纳秒余量与单次最多四步推进。firstStep 为首发到期步，lifetimeSteps 为源粒子寿命步数。有效区间左闭右开。首次调用或设备重建从步零恢复，后续只消化上次成功页之后到目标步的区间。暂停、重绘不得重复采样。
* 原始立即突发仅支持一个零时刻突发、单 Quad、无曲线和事件。新布局限定单发射器、单粒子、一次发射，输出为延迟 Quad 或 Trail，不接受动态挂点或死亡级联。包含延迟和保尾的重放上界为 4096 步，历史点上界为 256，单张输出 RT 边长上限为 1024。
* historyCapacity 为零时画 Quad，否则仅绘制相邻历史点之间的条带。每步先按 historyLifetimeSteps 淘汰到期点，再按 historySpacing 判定是否采样。容量不足时淘汰最老点。源死亡时 keepTail 关闭即清空，开启则让剩余点自然过期。点不足两个时输出透明。坐标使用设计像素，原点在输出中心，Y 向下。
* 已交付缓冲与候选缓冲分离，计算完成后直接用候选缓冲绘制，绘制成功才交换缓冲。回调校验设备、实例、播放代次和步号。重建时若后端缺对应能力，拒绝使用旧资源。该契约未包含多发射器扫描压缩、反馈级联、间接绘制、异步完成摘要和跨视口共享状态页的 P19 增强部分。

## 停发与释放

PresEffectStopEmission 以最后一次成功发布的步号判断首次发射。尚未出生即停发的单源 GPU 实例立即回收。在途粒子继续运行，已生成的历史按资产的保尾策略到期。停止请求不得重置首次发射时刻，重绑不能恢复已取消的发射。PresEffectRelease 立即退休整个实例。重发旧实例控制时返回 NotFound，错代次返回 StaleLease。

对带历史段的计划，keepTail 须与各段烘焙策略一致。冲突时 CPU 与 GPU 均返回 UnsupportedPlatform，保持播放状态不变。没有历史段时该位不影响在途粒子。未知标志位无效。跨批次使用已发布的实例标识和播放代次，同批次局部引用与已发布标识不能混用。

Windows 专项复现见[脚本粒子回归](../../../../tests/presentation/runtime_vfx/README.md)。
