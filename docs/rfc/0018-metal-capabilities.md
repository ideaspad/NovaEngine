# RFC-0018 Metal 设备能力、基础绘制与可选增强

状态：In Review

2026-12-19 · N03 / 领域 07、08 · 提案人 `1b9ccc6c-dc41-4529-8793-f562f02ac905`。由 RHI、Shader、iOS 和 VFX 维护人按同一[验收矩阵](../engineering/RENDERING_ACCEPTANCE.md#ios-metal-兼容性)复核。部署下限已由 [ADR-0031](../adr/0031-ios-metal-baseline.md) 决定。依 [开发分包](../../specs/metal-plan.md)先做基线收敛和能力核实，增强功能按各自证据决定是否默认启用。

## 1. 基线与反例

在 `fc1ccd4`，[MetalCaps](../../engine/rendering/rhi/backends/metal/metal_device.mm#L34) 预填保守上限并设置 `isLiveHardwareReport`。[Open](../../engine/rendering/rhi/backends/metal/metal_device.mm#L223) 才检查设备、Apple3 和单采样。[纹理入口](../../engine/rendering/rhi/backends/metal/metal_device.mm#L319) 只接收二维单层单采样，拒绝 Storage。硬件即使报告支持 4 倍采样，当前后端仍须拒绝创建 4 倍采样纹理。只把能力表改成 4 会让预检与创建结果分裂。

另一个反例是[能力表](../../engine/rendering/rhi/backends/metal/metal_device.mm#L53)声明异步读回，但[现有 Readback](../../engine/rendering/rhi/backends/metal/metal_device.mm#L1206) 会等待命令完成。先沿正式消费者找出是否存在另一条非阻塞提交、轮询与取消路径。只有同步读回证据时不得对该用途宣称异步可用。

## 2. 一次判定的四层信息

沿用 [RHI §2.2](../rhi.md)、[原生设计 §5–6](0014-native-graphics.md) 和 [ADR-0025](../adr/0025-architecture-consistency.md)。Metal 后端持有原生设备与查询数据，公共 RHI 发布可用能力，RenderCore 和 VFX 按各自的内容请求使用，不再猜测机型。

| 信息 | 生产者与依据 | 消费规则 |
| --- | --- | --- |
| 设备支持 | iOS 壳传入平台与表面，Metal 读取系统 API 可用性、`supportsFamily:`、逐项查询及 Apple 功能表 | 保留查询值、按家族保证的下限、未查询、查询失败和不支持的区别。缺 API 时不发消息给不可用入口 |
| 后端实现 | RHI 核对资源创建、绑定、编码器、同步、提交、销毁与恢复的实际实现 | 固定槽位、内部容量、格式替代和编译裁剪均记为实现约束。单个限制值注明来源，真实设备标记不能代表每个字段均为硬件查询值 |
| 引擎允许 | 构建档、已验组合、设备限制规则与本代离线库共同约束 | 可选开关只缩小集合。按系统、GPU 家族与复现输入记录禁用原因、复测和移除条件。开发档强制请求仍须过全部前提 |
| 实际执行 | RHI 给出设备代次内可用集合，消费者结合内容要求、资源用途与管线创建结果选择 | 记录选中路径、缺项与首次失败阶段。创建成功前不发布可用管线。设备重建重新协商，旧回调、旧缓存与旧令牌不能作用于新代 |

布尔能力取交集，普通上限取各方有效上限的最小值，对齐同时满足所有约束，采样数按集合求交。某项未知时仅可使用有明确依据的保守能力。基础要求或内容硬依赖缺失时返回具体错误。可选项只能在提交前选择经验证的等价路径，已提交的失败帧不得换路径重放。

沿用 [DeviceCaps](../../engine/rendering/rhi/device/device.hpp)、[Limits 和 GraphicsCapabilityReport](../../engine/rendering/rhi/device/rhi_types.hpp) 与格式查询。首选后端私有证据加现有公共字段。若需改变公共字段含义或布局，先列生产者、调用点、ABI 与迁移，交公共头唯一写者串行处理。同步重建 Null、Vulkan、GLES3、D3D12、WebGL2、Metal 及消费者。不得引入第二套公共设备接口或把 Apple 枚举透传给游戏。与 [RFC-0017](0017-android-vulkan-capabilities.md) 共享信息语义，路径选择各归后端。

## 3. Metal 查询、资源与着色器

- **查询**　[Apple 能力检测指南](https://developer.apple.com/documentation/metal/detecting-gpu-features-and-metal-software-versions)与[功能表](https://developer.apple.com/metal/Metal-Feature-Set-Tables.pdf)给出家族保证和格式用途。按需核对缓冲区长度、纹理维度与层数、分阶段绑定槽、线程组大小和内存、可读写纹理等级、Argument Buffer 等级与采样数。无直接查询项时保留表版本和适用家族。管线还须核对自身线程组限制。
- **格式**　至少覆盖 R8、RG8、RGBA8、BGRA8、对应 sRGB 颜色、R32F、RGBA16F、深度及深度模板。分别核对采样、线性过滤、混合、附件、读写、复制、MSAA 与 resolve。沿用逻辑 RGBA8 到 BGRA8 drawable 的专用管线和 D24S8 到 Depth32Float_Stencil8 的内部替代。不得由格式映射推断可采样、可复制或可混合。读回从允许复制的离屏纹理进行。
- **离线库**　Slang 经 SPIR-V、SPIRV-Cross、MSL 到真机 metallib，再进入本代 NVSH v2。基线包所有必需阶段可在 15.0 加载。仅当指令、类型或资源映射变化时生成增强变体。当前锁内版本一致性继续严格执行。若增强需要更高 MSL 或部署目标，先设计独立可选库的选择、校验、拒绝与整套重建，禁止把高版本库混进基础预热。
- **缓存与寿命**　管线身份包含阶段及入口、库与布局、绑定映射、实际附件格式、采样数和固定状态。表面变化重核格式与尺寸，设备重建重新建库和管线。保留命令完成与首次实际显示两项证据，沿用[现有完成协议](../../engine/rendering/rhi/backends/metal/metal_contract.hpp)处理回调乱序、跳帧和旧代返回。

## 4. 增强功能逐项验收

| 功能 | 依赖与真实消费 | 未满足时的处理 |
| --- | --- | --- |
| Compute 粒子 | P18 编译计算入口与存储绑定，创建 Kernel 管线，编码调度、写后读、压紧并由顶点阶段消费。P19 检查出生序列和稳定画序 | 可用直接实例绘制时保留 Compute。P24 按完整效果组选择解析、计算或 CPU，遵守强制策略 |
| 单条间接绘制 | 单独检查参数布局、偏移、范围、写后读同步和最终像素。保留直接实例对照 | 仅关闭未验证的间接方式，不能虚报已支持多条间接或整个 Tier 2 |
| Memoryless | RenderCore 证明附件在同一物理通道内结束寿命，不需加载旧值或保留原附件，必要的 resolve 写入独立持久目标 | 跨通道采样、复制、读回、保留的深度模板或用途不明时分配普通附件 |
| Texture Array | 同规格层、视图范围、上传、采样索引、反射及批处理均支持。验证首尾层与越界 | 有等价资产和着色器才可改用单层或图集，保持透明画序 |
| MSAA | 核对[设备采样数](https://developer.apple.com/documentation/metal/mtldevice/supportstexturesamplecount(_:))、格式、颜色与深度一致性、管线和 resolve | 可选质量档可用单采样。硬性指定的采样数不支持时明确拒绝 |
| Argument Buffers | 区分 [Tier 1 / 2](https://developer.apple.com/documentation/metal/improving-cpu-performance-by-using-argument-buffers)，验证槽位、资源驻留与在途更新。测 CPU 绑定成本 | 继续逐槽绑定。禁止仅据 GPU 家族宣称 Bindless |

## 5. 评审与退出

固定保守子集的维护成本最低，但无法解释高端设备的未用能力。按 Metal 大版本切整档会把相互独立的增强绑定。首选单后端、基础路径加有限组合，按真实消费者逐项验证。Metal 3、Metal 4 的新接口同样执行上述流程，当前不增加第二个后端、Mesh Shader 或光追工作包。

在各项默认启用前，用相同设备、制品、负载、分辨率、输入和温度范围交替对照。先验画面、顺序、恢复和资源上限，再比较 CPU/GPU 时间、呈现分位、带宽、内存、温升与功耗。按[既有预算](../engineering/PERFORMANCE_BUDGET.md)判定，缺计数器标未测。无稳定收益或出现回归时保留基础实现并记录原因。涉及公共 API、包格式或兼容承诺的结论另记 ADR，由集成负责人整套重建或撤回。首轮评审点为 N03 基线复测与 P18 直接绘制交回，结果写回 [N03 台账](../../specs/metal-plan.md)。
