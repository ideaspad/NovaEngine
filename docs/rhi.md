# 图形硬件抽象层、着色程序与材质

> [方案评审稿](./design-review.md) · [总纲](./architecture.md) · [二维渲染与通道调度](./renderer-2d.md)
> RHI 提供资源、命令、同步和设备接口。二维通道调度位于 RHI 上层。无头测试和设备验证可单独使用 RHI。

---

## 1. 三层隔离架构与目录边界

**实施依据。** [PRD-005](product/PRD.md) 要求同一输入下布局、画序、像素和销毁语义一致。A08 的决定见 [ADR-0008](adr/0008-rhi.md)，第三方边界按 [ADR-0025](adr/0025-architecture-consistency.md) 执行。本文落实 [RFC-0013](rfc/0013-rendering-architecture.md) 的 G01 设计契约，覆盖 [RFC-0012](rfc/0012-p0-lean-playable-web-core.md) 中相关整改。§10 保留 07、08 编号与验收要求，分工见[渲染整改实施计划](../specs/rendering-plan.md)。未标「现状」的实施要求描述目标行为，实际完成度按源码与验收记录判定。驱动及材质分工参考 [Filament v1.82.0](https://github.com/google/filament/releases/tag/v1.82.0)，保留 Nova 的对象体系和唯一提交队列。

| 层 | Nova 的接口与所有权 | 隔离要求 |
| --- | --- | --- |
| 公共契约 | [IDevice](../engine/rendering/rhi/device/device.hpp)、类型化句柄、资源与管线描述、[CommandEncoder](../engine/rendering/rhi/commands/command_encoder.hpp) | 保留 Nova C++ 调用方式。公共头只暴露基础类型与平台表面契约 |
| 设备公共实现 | [DeviceBase](../engine/rendering/rhi/device/device_base.cpp)、资源表、命令流、状态追踪、屏障和延迟释放 | 设备线程独占提交、缓存发布和回收。渲染图在上层决定物理通道，RHI 校验绑定、范围与执行顺序 |
| 后端 | [Null](../engine/rendering/rhi/backends/null/null_device.cpp)、[WebGL2](../engine/rendering/rhi/backends/webgl2/webgl2_device.cpp)、[Vulkan](../engine/rendering/rhi/backends/vulkan/vulkan_device.cpp)、[GLES3](../engine/platform/gles3/gles3_device.cpp) | 驱动对象、SDK 和原生同步留在后端。材质实例、场景、二维画序和包解析留在上层 |

### 1.1 平台、后端与载荷

[ADR-0024](adr/0024-four-platform-delivery.md) 确立四个正式游戏交付与开发验证目标（当前不支持鸿蒙）。平台、图形 API、Shader 语言、表面方向和能力档分别记录。每个实际组合单独验收。

| 目标 | 运行与图形路径 | 当前边界 |
| --- | --- | --- |
| Web | WASM + WebGL2，ESSL 300，Canvas 或受管 FBO | 已有浏览器运行路径。桌面和移动端使用同一包，分别核对首次绘制、恢复与长稳 |
| Windows | Win32 表面 + Direct3D 12（DX12，Feature Level 12_0+），离线 DXIL（SM 6.0+） | 依 [ADR-0026](adr/0026-native-graphics.md) 与 [RFC-0014](rfc/0014-native-graphics.md) 独立实现 `d3d12` 后端、DXGI Flip Model、`shells/windows_dx12/` 与正式导出（待实施） |
| Android | GLES3 + EGL 使用对应 ESSL，Android Vulkan 1.1 及以上使用 SPIR-V | 既有 `vulkan` 后端专职服务 Android Vulkan；两条路径分别核验表面重挂、前后台和设备重建，正式包及完整游戏仍待验收 |
| iOS | [ADR-0031](adr/0031-ios-metal-baseline.md) 确立 Xcode 27 起，iOS / iPadOS 15.0 起，arm64 Metal 离线库与 NVSH v2 | 后端、原生壳与导出已有[历史开发包实测](../reports/ios-N03-device.md)。本代按 [N03](engineering/RENDERING_ACCEPTANCE.md#ios-metal-兼容性)复测。Safari 属于 Web 路径 |

Null 只提供命令、状态与寿命对照。WebGPU 风格描述显式资源与命令模型。高级特性和其他后端的枚举只作预留。

---

## 2. 句柄、能力分级与设备入口

### 2.1 64 位代际句柄

[Handle](../engine/rendering/rhi/device/handles.hpp) 的低 24 位为索引、中 16 位为槽位代次、高 24 位为设备代次。描述符、录制引用和缓存项均借用完整类型化句柄。句柄不延长资源寿命，设备表逐项验证身份与依赖。停用已耗尽的身份，禁止绕回旧代。设备重建时从 CPU 描述重新解析，禁止把进程内句柄写入制品。

### 2.2 Feature、Limits、FormatCapabilities 与 Tier 0–3 能力分级

以 [DeviceDesc 与 DeviceCaps](../engine/rendering/rhi/device/device.hpp) 和 [Feature、Limits](../engine/rendering/rhi/device/rhi_types.hpp) 为准。创建设备时协商必需与可选项，逐格式检查采样、过滤、附件、混合及采样数。必需能力不足返回字段、请求值和设备值。可选能力只能使用已发布、已验证的降档组合。

- Tier 0 承担二维基础绘制，限制见 §4.3。启动时查询纹理尺寸、各阶段与合计单元、UBO 范围与对齐、顶点属性和附件上限。
- Tier 1 规划 Compute、Storage、PushConstants、动态偏移、时间戳与压缩格式等逐项探测能力。
- Tier 2 规划 Bindless、间接多绘制、独立队列与资源别名。Tier 3 预留网格着色、光线追踪等扩展。档位名称不能代替后端能力查询或用例证据。

**跨后端能力报告。** 公共接口报告当前设备代次内后端能够兑现的能力。设备支持、后端实现、引擎允许和实际选用分别留证。硬件支持某个采样数但后端只创建单采样时，公共报告只允许单采样。未知项保留来源，禁止把未查询解释成硬件不支持。Vulkan 的路径组合见 §7.2.1，Metal 的具体交接见 §7.2.3。

### 2.3 设备入口

运行壳按目标选择具体设备，通过 `IDevice` 获取能力与设备代次，创建、查询和销毁资源。录制后交给 `Submit`，用 `Poll`、`IsComplete` 和 `CollectGarbage` 处理完成与回收。交换链路径由 `AcquireNextImage`、`Present`、`ReconfigureSwapchain` 管理，呈现与设备提交的完成条件分列，见 §7。正常帧禁止逐帧 `WaitIdle`。

### 2.4 G02–G04 的接口交接

按[分包表](../specs/rendering-plan.md)串行合入公共头。下表路径相对 `engine/rendering/rhi/`，公共入口为 [rhi.hpp](../engine/rendering/rhi/rhi.hpp)。字段表示同版进程内的数据语义，沿用现有句柄、令牌、借用区间和错误类型。设备接口不引入图、材质、包解析器或原生 SDK。

| 提供方 | 唯一写入范围及交付 | 下游独立核对 |
| --- | --- | --- |
| G02 | `device/` 中设备代次、整帧预检与预留、提交结果，`binding/` 中 §5.5 的描述及规范键，`sync/` 中候选和已提交的范围状态，`resources/` 中上传区与退役记录 | 用两个封口段核对 §7.3 的全拒绝与成功前缀。旧对象退役后同槽新对象仍可解析 |
| G03 | `commands/` 中操作声明、流及屏障表，Null 和 Vulkan 解释器，另按分包表做 GLES3 单文件协议适配。使用 G02 的设备入口报告首错和实际执行范围 | 按 §6.1 在各设备独立录制同一组输入，分别验证合法流、坏末条、重复屏障和越界附表。Null 不产生像素证据 |
| G04 | WebGL2 解释器、Program、上传、状态与围栏。使用相同流、设备入口和绑定描述 | 先用 §5.4 的固定组合和 §7.3 的双段输入，再由 G07、G08、G13 接真实消费者。分列后端专项和正式帧结果 |

---

## 3. GPU 资源系统（Buffer / Texture / TextureView / Format / Sampler）

- **缓冲区。** 由 [BufferDesc](../engine/rendering/rhi/resources/descriptors.hpp) 声明用途、大小和内存要求。同步 `IDevice::WriteBuffer` 返回后调用方可以释放源字节。延后执行的写入计划须先复制输入或取得有效租约，区分 CPU 源数据和 GPU 目标区间的回收条件。
- **纹理与视图。** `extent.depth` 表示纹理深度，`arrayLayers` 表示数组层数。普通二维纹理的深度为 1。`TextureView` 的子资源范围区分 aspect、Mip 和数组层，支持按设备能力管理图集层和 Bloom 采样链。
- **单一格式元数据表（`FormatInfo`）**：覆盖 `R8 / RG8 / RGBA8[Srgb] / BGRA8[Srgb] / R16F / RG16F / RGBA16F / R32F / R32U / RGB10A2 / RG11B10F / Depth16 / Depth24Plus[Stencil8] / Depth32F / BC1..BC7 / ETC2 / ASTC4x4`，记录 `{ blockWidth, blockHeight, bytesPerBlock, compressed, depth, stencil, srgb }`，统一驱动各后端格式映射与校验。
- **共享与局部更新。** 共享的 `Sampler`、`BindGroupLayout` 等不可变对象按规范描述去重并显式计数。最后持有者释放后按 §7 退役。补齐 `VertexFormat::Unorm8x4`。字形脏矩形沿用 `BufferTextureCopy` 描述区域，由 `CopyBufferToTexture` 上传，禁止同步读回 GPU。区域上传复用现有拷贝命令。

---

## 4. BindGroup 资源绑定与 `WebGL2` 五大兼容红线

### 4.1 不可变 BindGroup 与四组默认频率约定
采用 `BindGroupLayout → BindGroup → PipelineLayout`。四组是按更新频率划分的设计约定。当前 [Runtime2D](../engine/runtime_2d/renderer_2d.cpp) 内置绘制采用组 0 纹理与采样器、组 1 视口 UBO。组号以本代目标反射与管线布局为准，改动后同步重编绑定端和各后端。
- **Group 0 (`Global / Frame`)** 绑定二维相机矩阵、帧时间和全局环境色。
- **Group 1 (`Pass`)** 绑定当前通道的输入纹理、遮罩及通道常量。
- **Group 2 (`Material`)** 绑定材质常量、图集纹理和采样器。
- **Group 3 (`Draw / Object`)** 绑定二维变换和实例常量。支持 `DynamicOffset` 时，偏移按 `minUniformBufferOffsetAlignment` 对齐。

### 4.2 逻辑资源与后端映射

下表列出四平台目标后端的语义映射；Windows D3D12 与 iOS Metal 后端待按 [ADR-0026](adr/0026-native-graphics.md) 实施。

| RHI 概念 | **WebGL2 (Tier 0)** | **Vulkan 1.1 及以上 (Android, Tier 0)** | **D3D12 (Windows, Tier 0/1)** | **Metal (iOS, Tier 0/1)** |
| :--- | :--- | :--- | :--- | :--- |
| `BindGroupLayout` | 扁平逻辑映射（经 `Remap`） | `VkDescriptorSetLayout` | Canonical `ID3D12RootSignature`（`b/t/s, space<group>`） | Argument / Binding 布局 |
| `BindGroup` | 轻量句柄包 | `VkDescriptorSet` | Descriptor Table（`CBV_SRV_UAV` 与 `SAMPLER` 独立堆） | Argument Buffer / Bindings |
| `UniformBuffer` | `glBindBufferRange` | `UNIFORM_BUFFER[_DYNAMIC]` | CBV（`b<binding>, space<group>`） | `MTLBuffer` + offset |
| `SampledTexture` | `glActiveTexture + glBindTexture` | `SAMPLED_IMAGE` | SRV（`t<binding>, space<group>`） | `MTLTexture` |
| `StorageBuffer/Tex` | 不支持（Tier 1 拦截） | `STORAGE_BUFFER / IMAGE` | UAV（Tier 1） | Writable `MTLBuffer/Texture` |
| `Sampler` | `glBindSampler` | `VkSampler` | Sampler Descriptor（`s<binding>, space<group>`，2048 堆上限） | `MTLSamplerState` |

### 4.3 `WebGL2` 五大 Tier 0 兼容红线
1. **无 Compute / SSBO**：Tier 0 严禁使用 `StorageBuffer / StorageTexture / ComputePass`；
2. **`BackendBindingRemap` 扁平化**：GLSL ES 300 无 `set` 语法，离线编译产物附带 `RemapTable`，把 UBO 的 `(group, binding)` 映射为连续绑定点，并将实际使用的 `(texture, sampler, arrayElement)` 组合映射到纹理单元。同一纹理配两种采样器可能占两个单元，须分别检查各阶段和合计上限，Shader 链接时一次性 `glUniformBlockBinding` + `glUniform1i` 绑定；
3. **无原生 `PushConstants`**：按 [RFC-0012](rfc/0012-p0-lean-playable-web-core.md) 收口为 Tier 0 按帧槽独立 UBO/BindGroup 驱动，`UniformBuffer + DynamicOffset` 延后至 Tier 1（待 `BindingLayoutEntry::hasDynamicOffset` 与双后端齐备后再启用）；
4. **统一数学与深度约定**：统一 **NDC Depth `[0, 1]`、屏幕与 UV 原点左上角、显式 `FrontFace`**；WebGL2 离线转译阶段处理 `z -> 2z - w` 重映射，Vulkan 同步配平负高 Viewport 与 `FrontFace`，D3D12 / Metal 采用正高视口与 `[0, 1]` 深度且无需翻转修正；
5. **实例化基址归零**：Tier 0 要求 `baseVertex == 0`、`firstInstance == 0`（支持 `Feature::BaseVertexFirstInst` 时解锁）。

---

### 4.4 一次性完成坐标转换

**所有上层代码只传逻辑坐标。** NDC 的 +Y 向上，深度从近 0 到远 1。视口和裁剪矩形是 [Camera](./camera.md) 换算后的目标像素，原点在左上，右下边界不包含在内。纹理 (0,0) 对应图像左上。RHI 正面按 NDC 逆时针定义。以下用高度 H 的附件和逻辑矩形 (x,y,w,h) 说明。视口和裁剪各用自己的矩形。

| 目标 | 最终顶点处理、视口和裁剪 | 逻辑正面、回读与再次采样 |
| --- | --- | --- |
| Direct3D 12 (DX12) | 保留裁剪空间。正高视口 (x, y, w, h)，裁剪直接用逻辑矩形，`Direct` 与 `OffscreenFbo` 均不翻转 | `FrontCounterClockwise = TRUE`。第 0 行对应逻辑顶部，采样不翻 V |
| Vulkan 1.1 及以上 (Android) | 保留裁剪空间。负高视口 (x, y+h, w, −h)，裁剪直接用逻辑矩形 | `VK_FRONT_FACE_COUNTER_CLOCKWISE`。第 0 行对应逻辑顶部，采样不翻 V |
| WebGL2 默认帧缓冲 | z′ = 2z − w（此处 w 为齐次分量），顶点 Y 不翻。视口和裁剪分别换为 (x, H−y−h, w, h) | `GL_CCW`。从底行读起，回读后反转行序。采集在呈现前完成 |
| WebGL2 纹理 FBO | 同样修正 Z，另将最终裁剪 Y 取负一次。视口和裁剪直接用逻辑矩形 | `GL_CW`。原生底行存放逻辑顶行，首行回读直接使用。作为下一 Pass 输入时不再翻 V |

转换依据见 Direct3D 12 与 Vulkan 的[视口变换](https://docs.vulkan.org/spec/latest/chapters/vertexpostproc.html)及[正面判定](https://docs.vulkan.org/spec/latest/chapters/primsrast.html)，以及 [WebGL2 规范](https://registry.khronos.org/webgl/specs/latest/2.0/)、[ES 绕序](https://docs.gl/es3/glFrontFace)与[回读行序](https://docs.gl/es3/glReadPixels)。WebGL2 离屏与默认目标采用不同顶点变体和正面状态，输出目标类别纳入后端 PipelineKey。通用 Shader 不自行翻转。用窗口坐标的片元代码走统一函数，默认目标按 H−片元中心 Y 转为逻辑坐标，离屏、D3D12 与 Vulkan 直接取 Y。使用屏幕导数的效果另查 Y 方向。

**上传与合成。** CPU 图像统一为顶行在前。外部图源由导入桥一次归一化，记录行距、Alpha 与编码。普通字节上传不再翻转，离屏预览复用相同 UV。FBO 到默认目标用采样绘制合成，若换成原生 Blit，必须另验源和目的矩形方向。逻辑裁剪先与视口求交，空交集不绘制。重新绑定附件或调整尺寸后用新 H 计算。

## 5. `ShaderDomain`、`RenderPipeline` 与两段式离线编译

[正式二维绘制](../engine/runtime_2d/renderer_2d.cpp)直接创建四种内置管线。将它们与[构建器预热表](../tools/project_builder/nova_builder/prewarm.py)的项目变体分列，分别关联源、布局、混合状态、创建时点与首次实际使用。空项目表不能证明内置管线已就绪。[Unity 预热](https://docs.unity3d.com/6000.0/Documentation/Manual/shader-prewarm.html) 的可借鉴点是首次实际使用成本。

按[第三方边界](third-party.md)隔离 Slang、SPIRV-Tools 与 SPIRV-Cross。工具内部可使用 STL，运行时读取版本化反射和目标代码，禁止通过公共头或静态构造把编译器带入游戏壳。缓存键包含输入、编译选项、工具版本、目标档和绑定布局摘要。任一变化导致不匹配时拒绝混用旧产物。

- **着色器域。** [ShaderDomain](../engine/rendering/core/pipeline_cache.hpp) 包含 `Canvas2D`、`PostProcess` 和 `ParticleSimulation`。域参与管线缓存键计算。
- **统一离线编译。** Slang 作为共用前端生成统一反射与布局摘要。Android Vulkan 消费 SPIR-V 1.3，WebGL2 与 Android GLES3 由 SPIRV-Cross 生成 ESSL 300 与组合绑定映射，Windows D3D12 由 Slang/DXC 生成并经 `dxil.dll` 校验离线 DXIL（SM 6.0+），iOS Metal 由 SPIRV-Cross 转 MSL 后预编译离线 Metal 库。GLSL 450 保留为同输入对照。各目标载荷见 §1.1 与 [RFC-0014 §6](rfc/0014-native-graphics.md)。
- **不可变 PSO。** Shader、管线布局、顶点布局、拓扑、剔除与正面、混合、深度模板、附件格式及采样数进入规范描述。视口、裁剪、缓冲区范围和绑定组由命令动态设置。新增动态状态先协商能力。

---

### 5.1 P0-4 如何确定错误来自哪一段

同一份 Slang 源生成 SPIR-V，记录源文件及 include 摘要、入口、宏、编译器版本、矩阵布局和优化开关。按 [Slang 矩阵说明](https://docs.shader-slang.org/en/latest/external/slang/docs/user-guide/a1-01-matrix-layout.html)，代数约定与连续存储维度分别指定。本用例采用 `mul(M, p)`、主机按列写入、编译参数 `-matrix-layout-column-major` 或同义库选项。检查最终访问结果，不能仅凭后端反射里的行列标签判断是否要转置。

按 [SPIRV-Cross 候选提交的转换代码](https://github.com/KhronosGroup/SPIRV-Cross/blob/41c2648c7d1d45b9c97922af2f6ad75e26802c29/spirv_glsl.cpp#L17378-L17385)设 `vertex.fixup_clipspace = true`，仅纹理 FBO 设 `vertex.flip_vert_y = true`。这两个选项只用于 WebGL2 输出。构建清单记录布尔值、输出目标和产物摘要。对实际生成的 ESSL 核查每个最终出口的变换。只传 `--es --version 300` 不足以约定坐标。

| 检查点 | 固定输入与预期 | 发生差异时先查 |
| --- | --- | --- |
| SPIR-V 与反射 | 验证模块合法性。用非对称矩阵、非零数组索引和有填充的 UBO，对照反射偏移、步长、主序和实际上传字节 | 主机结构布局、Shader 参数布局、绑定冲突和优化掉的成员 |
| Vulkan 1.1 及以上 | 直接加载同一 SPIR-V，四角异色、单面三角形、近远两层、半透明边缘分别读回 | 顶点格式、管线布局、视口、绕序、混合和同步 |
| ESSL 300 | 检查输出的阶段接口名、UBO 绑定点、组合采样器表与链接后活跃变量。用同一张纹理绑定最近点和线性两个采样器 | 转译丢失的名称、数组元素、采样器配对、纹理单元超限 |
| WebGL2 实机 | 与 Vulkan 使用相同顶点、统一的逻辑资源与像素断言，离屏目标再采样一次后回读 | 深度重映射或 Y 翻转是否执行两次、采样导数、预乘和读回行序 |

按 [SPIRV-Cross 的资源映射说明](https://github.com/KhronosGroup/SPIRV-Cross#separate-image-samplers-hlslvulkan-for-backends-which-do-not-support-it-glsl)，库模式下显式构建 combined image samplers 并导出映射。CLI 与库模式分别检查结果。将原始资源标识和目标绑定一起保存，不能靠生成变量名的字符串拼接猜测配对。深度转换由一个明确环节负责，投影矩阵与转译选项不得重复修正。

若 Slang 产物失败，固定同一输入数据、布局与后端，另编译语义相同的 GLSL 450 做单变量对照。对照通过只能缩小故障范围。修正后仍须从原 Slang 源重新生成四套 Shader，并在两个后端重测，禁止以手工修改生成物作为最终证据。

### 5.2 直接可复核的 P0-4 输入

1. **矩阵和数组。** UBO 含 `float4x4 M` 和 `float4 tint[2]`，目标字节偏移 0、64、80，矩阵列与 tint 元素步长均为 16，有效载荷 96 B。M 的四行依次为 (2,1,0,3)、(0,3,0,−2)、(0,0,0.5,0.25)、(0,0,0,1)。p 为 (1,2,0.5,1)，结果应为 (7,4,0.5,1)。将计算结果与 tint[1] 的同值哨兵比较，相等输出绿，否则红。tint[0] 填不同值。测试点走独立全屏几何，避免计算结果在裁剪区外。再按设备对齐要求把第二份数据放在非零动态偏移，首份填反例，故意漏设偏移必须变红。
2. **方向与裁剪。** 用 65×37 的 RGBA8 单采样目标，四角分别为左上红、右上绿、左下蓝、右下黄。先无裁剪验证直接绘制、离屏回读、离屏再采样三条路径。另在黑底用白色全屏图元加 (7,3,11,5) 裁剪，应恰好覆盖 x=7…17、y=3…7 共 55 像素。默认 WebGL2 的原生裁剪 y 为 29。再设非零视口并改变目标高度。
3. **绕序。** NDC 三角形 (−0.5,−0.5)、(0.5,−0.5)、(0,0.5) 开启背面剔除，中心样本有色。交换后两点，中心为清屏色。在两类 WebGL2 目标间交替，检查管线缓存没有复用错误的正面状态。
4. **深度。** 两层 w 都为 2，裁剪 z 分别为 0.5 和 1.5。用 LESS 和写深度，清 1，交换提交顺序都应显示近层。另清 0.375，只画近层仍应可见。遗漏 Z 转换时 0.25 会变为窗口深度 0.625，重复转换会让该点被裁剪。单看两层遮挡无法识别前一种错误。
5. **采样与混合。** 同一张 2×1 黑白纹理绑定最近点和线性采样，在 UV (0.375,0.5) 采样，分别预期 0 和 0.25。使用 UNORM、无 mip、关闭抖动和颜色空间转换。再跑 [UI 预乘样例](./ui.md)。纯色与覆盖集合精确匹配，插值和混合按通道允许 1 个 8 位单位误差。

每个适用用例在真实后端跑正例和单一错误注入。若注入转置、双翻转、错误槽位或重复预乘仍通过，先修验收样例。默认帧缓冲受宿主合成影响时独立记录差异，离屏精确测试仍保留。

### 5.3 材质、程序与 PSO 的身份（RFC-0013）

借鉴 Filament v1.82.0 的 [MaterialBuilder](https://github.com/google/filament/blob/v1.82.0/libs/filamat/src/MaterialBuilder.cpp#L556-L587)、[MaterialParser](https://github.com/google/filament/blob/v1.82.0/filament/src/MaterialParser.cpp#L306)、[Program](https://github.com/google/filament/blob/v1.82.0/filament/backend/include/backend/Program.h#L45-L70) 和 [OpenGLProgram](https://github.com/google/filament/blob/v1.82.0/filament/backend/src/opengl/OpenGLProgram.cpp#L156-L264)。构建期生成目标变体和接口信息，运行时将相同描述交给驱动。Nova 的 Shader Pass 定义着色程序和固定状态。[渲染图](renderer-2d.md) 的逻辑 Pass 定义画序与资源读写，一个逻辑 Pass 可以消费多种材质。

| 对象 | 身份、所有者与复用条件 |
| --- | --- |
| 阶段模块 | [ShaderLibrary](../engine/rendering/shader/shader_runtime.hpp) 按 §10 的变体键取得阶段代码，与预热清单 v2 的反射交叉核验，按设备代次创建模块。源、宏、布局、方向、工具选项变化时重新求键 |
| Program | 后端按设备代次、VS/FS 产物、实际输入位置、链接选项、资源映射和目标变体解析。同一 GL 程序可供多条仅固定状态不同的 PSO 引用 |
| 完整图形管线 | 域、Program 身份与 §5 固定状态共同区分。D3D12、Vulkan、Metal 按完整管线创建，GL 的程序复用不得合并两种混合状态 |
| 材质模板与实例 | RenderCore 侧模板声明适用 Pass、参数布局、默认状态和变体。实例提供实际参数与资源。热更时先准备全部必需组合，成功后一次切换 |
| 绑定快照 | 上传前冻结固定材质通道的常量字节、视图、采样器和代际身份。同值快照共享 [materialBindingId](../engine/rendering/renderer_2d/draw_types.hpp)。位置、颜色和普通实例源图由逐对象数据与批次槽表表达，动态分配的槽号和槽表不进入材质身份。同材质 A/B/A 两图在 K=2 时可保序合成一批。快照活跃期间禁止复用其标识 |

**缓存边界。** [RenderCore](../engine/rendering/core/pipeline_cache.cpp)、[RHI](../engine/rendering/rhi/binding/pipeline_cache.cpp) 两个缓存和[设备键计算](../engine/rendering/rhi/binding/pipeline.cpp) 统一使用一套规范化逻辑，完整 PSO 只有一个查询入口。保留域差异，忽略调试标签。128 位键命中后核对完整描述和间接依赖，碰撞时分列。RenderCore 独占材质和完整 PSO，覆盖内置及项目管线。Runtime2D 负责装配与切换，缓存只借用。RHI 持有后端对象，GL Program 按逻辑管线引用计数，最后引用解除且对应 GPU 提交完成后才回收。设备丢失时注销整代。

**混合状态。** WP-07 的 Opaque、Alpha、Premul、Additive、Multiply 由统一材质表记录 RGB 和 Alpha 各自的因子、运算、输入预乘约定与颜色空间。保留 RmlUi 预乘 RGBA8 路径。仅在代码或接口发生变化时生成额外 Shader 变体。现有四条内置 PSO 若满足上述条件，目标为 Quad、Mesh 各一次 GL 链接。以真实链接次数、交替混合像素、释放其中一条后的绘制和换代重建验证。

### 5.4 组合采样器与绑定（RFC-0013）

**现状与反例。** [离线映射](../tools/shader_compiler/nova_shader/compiler.py) 以图像与采样器的组合分配单元。[现有离线用例](../tools/shader_compiler/verify.py) 对同一图像要求两个单元。[WebGL2 预检和执行](../engine/rendering/rhi/backends/webgl2/webgl2_commands.cpp) 均按两个列表的数量和位置配对，会拒绝此输入。删除数量检查仍可能错绑。

| 逻辑组合 | Vulkan / D3D12 独立描述符 | WebGL2 链接后映射 |
| --- | --- | --- |
| 图像 (2,0) + Nearest (2,1) | Vulkan 图像 (2,0)+采样器 (2,1)；D3D12 `t0, space2` + `s1, space2` | 单元 0 绑定图像和 Nearest |
| 图像 (2,0) + Linear (2,2) | Vulkan 同图像+采样器 (2,2)；D3D12 同 `t0, space2` + `s2, space2` | 单元 1 绑定同图像和 Linear |

1. 按[着色器包规格 §3–4](architecture/SHADER_PACKAGE.md)合并 VS/FS。UBO 按组号、绑定号升序，组合按图像组号、图像绑定号、采样器组号、采样器绑定号升序，各自去重后从零编号。阶段局部编号不能直接充当程序级编号。共享块逐项核对类型、大小、偏移和步长。资源数组只接收已展开的独立槽，保留阶段可见性和每阶段名称。
2. 以 [SPIRV-Cross 组合映射](https://github.com/KhronosGroup/SPIRV-Cross#separate-image-samplers-hlslvulkan-for-backends-which-do-not-support-it) 的名称查找链接后的活动项。禁止按字典序猜测。允许有记录的未使用项被优化，缺必需项或反射冲突时拒载。按阶段与合计上限先筛掉能力不足的候选。已经选中的合法档如果链接、创建或实绑验证失败，必须报告失败，不能冒充容量不足。预检与执行读取同一张解析表。程序就绪时一次设置 `glUniformBlockBinding` 与 `glUniform1i`，重新链接必须重建表。
3. 保留 K = 1、2、4、8 槽候选。核算材质额外采样和真实组合成本，选已发布、链接成功且合法的最大档。只有 8 槽程序而设备只剩 4 槽时，报告缺少变体。用反向名称顺序、跨阶段共享 UBO、单图双采样、重复组合、超出单元上限和换代复验像素及诊断。

### 5.5 G02 管线描述与 G04、G07 消费边界

在 [RenderPipelineDesc](../engine/rendering/rhi/binding/pipeline.hpp) 的 `sampleCount` 后追加默认空的只读中立描述引用。描述版本 1 与 NVSH、预热清单分别版本化。G02 提供结构和规范比较，G07 将已核验的两阶段数据转换到该结构。G04 使用同一结构建表、预检和实绑。

| 字段组 | 创建前检查和保留内容 |
| --- | --- |
| 头与程序 | 版本、同版结构字节长度、目标档和方向、阶段标识及产物摘要、映射摘要。拒绝未知版本、长度不足、非空区间缺数据、计数或长度溢出。与实际模块、输入和目标核对 |
| 输入与常量 | 按位置核对 VS 类型、分量、整数解释及归一化，与顶点布局的槽、偏移、步长、步进率相容。常量区间给出所属组和绑定、阶段、字节偏移、大小及布局。以减法校验边界，拒绝冲突 |
| 资源映射 | 按[包规格](architecture/SHADER_PACKAGE.md)的程序映射交付块、组合及适用的 Metal 分阶段绑定。每项含逻辑点、类型、阶段可见性、目标点及各阶段所需名称与可优化标志。校验布局类型、重号、遗漏、上限和摘要。链接后核对实际活跃项，失败不发布 |

创建返回前深复制仍需使用的名称和区间，异步链接与缓存不得保留调用方指针。按字段内容规范化，排除指针、填充及调试名，保留参与链接的名称。离线变体键和程序摘要由[包规格](architecture/SHADER_PACKAGE.md)定义，不含运行设备句柄、GPU 或驱动身份。同一制品换设备时重新验证能力，用新设备代次创建模块和 §5.3 的运行时键。跨会话驱动缓存再核对 GPU、驱动、后端与构建身份。

**省略描述的边界。** 仅允许基础字段已完整表达的程序省略。需要组合映射的程序必须显式提供，禁止从绑定数量或名称推导。基线[内置布局](../engine/runtime_2d/renderer_2d.cpp)可用作 G04 的显式输入。Quad 组 0 的图像 i 配采样器 4+i（i 为 0 至 3），Mesh 组 0 的图像 0 配采样器 1，两者均有组 1 绑定 0 的视口 UBO。调用方按实际变体构造，后端不按内置名称特判。按[分包表](../specs/rendering-plan.md)先验显式样本，再由 G13 对同代调用点启用完整校验，G02、G04 配合复验。

---

## 6. 命令流、自动同步与 `ResourceStateTracker` 算法

### 6.1 紧凑线性 `CommandStream`（Linear Command Arena）
**现状。** [CommandEncoder](../engine/rendering/rhi/commands/command_encoder.cpp) 一次只允许一个活动渲染通道。`RecordBarriers` 当前追加屏障附表，尚缺与执行位置关联的流内操作。字节记录约定见 §10。

**流内屏障。** WP-03 在命令流的实际同步位置写入屏障操作，负载引用当前命令缓冲区内不可变屏障表的起始索引和条目数。录制时一次预留命令及附表容量，任何失败保持已录内容不变。预检检查合法作用域、区间加法溢出、表边界、设备及资源代次。按流内顺序消费指定区间。通道内无法表示的依赖由图执行器拆分物理通道。录制流只供同一进程内同版生产者与消费者使用，禁止持久化或跨版本回放。版本、操作码或负载布局不兼容时在设备写入前拒绝，调用方由原始绘制输入重新录制。

按 [RFC-0013 §07](rfc/0013-rendering-architecture.md) 保留[已有操作码 1–12](../engine/rendering/rhi/commands/command_stream.hpp)。流格式版本和设备代次随封口缓冲保存，记录头仍为 8 B。新操作码 13 仅在通道外合法，`flags=0`，`payloadSize=8`，负载依次为两个 `u32` 表项索引 `first` 和数量 `count`，单条含零填充占 64 B。空输入不发指令。每段从游标 0 开始，要求 `first == 游标`、`first ≤ 表长`、`0 < count ≤ 表长 − first`，然后游标前进 count。流末游标必须等于本段表长。逐用途核对 §6.2 的依赖，禁止执行端再整表重放。

三项表依次由 (0,2)、(2,1) 消费。第二条改为 (1,1)、(3,1)、(2,0) 或删除均在首次设备写入前拒绝。记录首错字节偏移，缺尾项记流末偏移。启用新录制前同批更新公共读写器、验证器、Null、Vulkan、WebGL2 和[已有 GLES3 解释器](../engine/platform/gles3/gles3_device.cpp)，同步测试代理。按分包表登记跨目录适配，禁止让旧解释器静默跳过新操作。

**容量和退役。** 保留 `FinishInto` 容量复用，针对可按字节复制的连续区批量复制。资源表按预算增长并以 `backendId` 直接查找。逻辑槽复用前将旧原生对象和最后提交值移入独立退役记录。同步补齐追踪表注销与整代重置，保留 [Test 21](../engine/runtime_2d/tests/test_runtime_2d.cpp) 的单 Pass 64 纹理拒载边界。

**驱动契约。** 参照 Filament 的 [DriverAPI](https://github.com/google/filament/blob/v1.82.0/filament/backend/include/private/backend/DriverAPI.inc#L496-L566) 和 [CommandStream](https://github.com/google/filament/blob/v1.82.0/filament/backend/include/private/backend/CommandStream.h#L187-L218) 区分同步查询、返回句柄的创建和可延迟执行的命令。共用一份操作声明，记录负载大小、作用域、资源读写和后端执行入口。保留 Nova 的操作码、字节流和 `IDevice::Submit`。依次完成录制、全流预检和执行，Web 单线程保持同一顺序。合并重复解析时仍可定位首个错误的命令位置。若末条命令非法，预检必须在本帧首次设备写入之前拒绝整帧。Null 复用相同的公共校验、用途记录和状态转换。

### 6.2 同步模型与单队列保守算法

```text
enum class ResourceLayout : u8 {
    Undefined, General, ShaderReadOnly, ColorAttachment,
    DepthStencilAttachment, DepthStencilReadOnly, CopySrc, CopyDst, Present
};

struct ResourceState {
    u64            stages = 0; // PipelineStageFlags
    u64            access = 0; // AccessFlags (Vertex/Index/Uniform/Sampled/StorageR/W/ColorRW/DepthRW/TransferRW/Indirect)
    ResourceLayout layout = ResourceLayout::Undefined;
};

// 伪代码。prev.frontier 是最近一次写或尚未被后续写覆盖的读者集合。
// 每个 scope 是一个完整 Raster Pass 或独立 Copy 的不冲突用途集合。
Result<void> ProcessScopeUsage(TrackedSubresource& prev, const ResourceUse& next) {
    if (next.needsOldContents && !prev.contentsValid) return UninitializedRead();
    const bool transition = next.isImage && prev.layout != next.layout;
    const bool hazard = prev.lastWasWrite || (prev.hasReaders && next.writes);
    if (transition || hazard) {
        auto dst = next.scope;
        // 一个写后面可能是不同阶段、不同访问类型的连续读。
        // 在转入纯读时覆盖后续所有读者，包括后续提交。
        if (!next.writes) dst = AllCommandsMemoryRead();
        EmitBeforeScope(next.range, prev.layout, next.layout, prev.frontier, dst);
        prev.frontier = {};
        prev.hasReaders = false;
    }
    if (next.writes) prev.frontier = next.scope;
    else { prev.frontier.Merge(next.scope); prev.hasReaders = true; }
    prev.lastWasWrite = next.writes;
    prev.layout = next.layout;
    prev.contentsValid = ApplyStoreAndCoverage(prev.contentsValid, next);
    return Ok();
}
```

- **追踪粒度**按设备代次、资源代次、aspect/mip/layer 追踪。Buffer 可按整段同步，内容有效性仍按实际写入字节范围检查。全新资源没有可读内容。Clear 或已证明覆盖整块的写入建立有效内容，Load 必须已有内容，Discard 后不可读。局部上传不能使未写区域变有效。Swapchain 的 acquire/present 等外部依赖单独处理。
- **作用域**先合并同一 Pass 的读者。附件 Load、混合和深度测试计入相应读写。该模型拒绝同一纹理在同一 Raster Pass 中兼作采样源和附件，拆成两次 Pass 及独立输出。屏障在 BeginRendering 之前或 EndRendering 之后发出。WebGL2 保留合法性与反馈环校验，按序绑定正确 FBO，不照搬 Vulkan 命令。
- **多读者反例**为 Copy 写 → Fragment 采样 → Vertex 采样 → 再写。只为第一次采样设置目标阶段然后清掉 writer 会遗漏第二次可见性。保守模型的纯读目标采用 Sync2 的 `ALL_COMMANDS / MEMORY_READ`，同布局后续读不另发，最后的写等待累计读者。性能优化须证明覆盖所有目标作用域或保留 writer 对新增读者补依赖。对照 [Khronos 同步规范](https://docs.vulkan.org/spec/latest/chapters/synchronization.html) 和[同步示例](https://docs.vulkan.org/guide/latest/synchronization_examples.html)。
- **提交顺序**以实际队列提交序为准。录制在局部表完成，提交前按全局已提交末态补首次使用依赖。仅成功 Submit 发布新末态和令牌。失败丢弃推测状态，设备丢失则整代作废。Present 与外部导入有独立初态和终态，不能从上一帧指针猜测。
- **通道调度。** [RenderPipeline](../engine/rendering/core/render_pipeline.hpp) 按插槽与注册顺序运行。每个启用的通道通过 `DescribeUses` 声明缓冲区、采样纹理和附件用途，供 RHI 跟踪资源状态。

---

## 7. 内存、延迟销毁、交换链与提交协议

按 [WebGL 恢复语义](https://developer.mozilla.org/en-US/docs/Web/API/HTMLCanvasElement/webglcontextrestored_event)，上下文丢失后旧纹理和缓冲均失效。恢复从当前 CPU 内容重建有效设备对象。缓存命中仍须核对设备代次与资源身份，不能沿用旧绑定。同代资源替换失败时可保留仍有效的原资源。此规则不能用于已丢失的设备。

### 7.1 GPU 内存管理与三态延迟销毁
- **底层分配。** Android Vulkan 由 VMA 管理显存；Windows D3D12 在私有后端采用 D3D12MA（MIT）或自有 `ID3D12Heap` 放置式分配器；其余目标按实际后端记录 CPU 暂存与设备分配。
- **上传预算。** [公共默认值](../engine/rendering/rhi/device/rhi_types.hpp) 为 4 MiB 全环、最多 3 个在途帧。以设备创建参数和后端实际使用量为准。下文容量推导只说明核算方法，不修改预算。
- **三态延迟销毁（`Alive -> Retired -> Destroyed`）**。调用方先解除依赖，再请求销毁。设备立即停止解析已退休句柄，原生对象和描述符槽等待 §10 的完成条件。录制引用表只记录身份，封口后销毁的资源在提交前拒绝。

**G02 退役顺序。** 共享不可变对象规范描述相等时增加所有者计数。非末次释放仅减计数，末次释放先检查活跃依赖并预留[退役记录](../engine/rendering/rhi/resources/deferred_deletion.hpp)，失败保留原计数和句柄。成功后一起移除共享查找、注销该完整句柄的跟踪状态并释放逻辑槽。记录持有对象种类、完整旧句柄、独立原生对象 ID、同代末次提交令牌和入队序号。回收只按旧对象 ID 释放一次，禁止按旧槽索引重新查找。未在途时可立即释放，无法确认完成的情况按 §7.3 隔离。增加第 65 个合法活跃 BindGroup 与单通道第 65 张不同纹理分别验证。

**上传容量推导。** 若每个在途帧都持有独立上传区，则下限是各帧尚未释放的对齐分配量之和，加上尾部回绕损耗。50K 实例每帧 2,400,000 B，三帧同时存活需要 7,200,000 B。8 MiB 的全环只剩 1,188,608 B 给其他同环数据和空洞。独立 UBO、命令区、目标端常驻 Buffer 和 CPU 缓冲单列，不重复计算。

1. 先按已排序的 DrawList 计算各段字节和对齐，用已完成 token 回收前缀。先预留必要几何，再按余额提交可延迟的纹理请求。
2. 物理尾部不足而总空闲足够时，在实例边界分成两段，重绑顶点偏移，保持顺序并统计新增 Draw。**分段不能解决总容量不足**。总量不足时按预算申请独立溢出页，随提交退休。记录新增内存和次数。溢出页也是实际预算的一部分。
3. 多帧持续写满时分别测等待、峰值与提交率。必要资源仍无法取得时报告失败，保留诊断。压力样本出现少画、漏画或未提交帧，不能据此申报满载吞吐。

### 7.2 原生后端基线：Windows Direct3D 12 与 Android Vulkan 1.1 及以上
- **Windows Direct3D 12（DX12，已确立）**：最低 `D3D_FEATURE_LEVEL_12_0` 与 Resource Binding Tier 2+；单 `DIRECT` 队列、每在途帧槽独立 `ID3D12CommandAllocator`、流内屏障在渲染通道外翻译为 D3D12 资源屏障；以 64 位单调 `ID3D12Fence` 追踪提交完成与延迟退役（禁止正常帧逐帧等待空闲）；交换链采用 `IDXGISwapChain4` **DXGI Flip Model**（`DXGI_SWAP_EFFECT_FLIP_DISCARD`，可选 `ALLOW_TEARING`），缩放须先等待引用旧缓冲的围栏完成后释放 RTV 再 `ResizeBuffers`；开发验证档强开 `ID3D12Debug` + GPU-Based Validation（GBV）+ `ID3D12InfoQueue` + DRED（缺 `d3d12sdklayers.dll` 必须初始化失败，且禁止静默回退 WARP 或 Vulkan）。详见 [RFC-0014 §4.1](rfc/0014-native-graphics.md)。

#### 7.2.1 Android Vulkan 设备选择与回收

按 [ADR-0028](adr/0028-android-vulkan11.md) 和 [RFC-0015](rfc/0015-android-vulkan11.md)，同一 Vulkan 制品由一个后端在创建设备时选择执行路径。两条路径共用 RHI、Slang 离线产物和游戏内容。路径名称只用于后端诊断，与 §2.2 的公共能力分级分开。指定 Vulkan 时禁止切换到 GLES3。

| 执行路径 | 选择条件 | 渲染与提交 | 呈现资源回收 |
| --- | --- | --- | --- |
| `classic` | 基础要求满足，增强条件未齐。包含 1.1、1.2 和缺增强能力的高版本设备 | RenderPass 与 Framebuffer、传统屏障、QueueSubmit 和提交围栏 | 重新取得同一图像并等待获取信号后复用呈现等待信号量，旧链延后回收 |
| `enhanced` | 实例与物理设备均达到 1.3，增强扩展和特性齐全 | Dynamic Rendering、Synchronization2、QueueSubmit2 和时间线信号量 | 呈现围栏确认完成后回收 |

**基础要求。** [准入判断](../engine/rendering/rhi/backends/vulkan/vulkan_requirements.hpp)分别检查加载器和物理设备达到 1.1、实例支持 `VK_KHR_surface` 与 `VK_KHR_android_surface`、设备支持 `VK_KHR_swapchain`。在同一物理设备上核对同族图形与呈现队列、当前表面可作颜色附件的 RGBA8 UNORM 与 sRGB 非线性色彩空间组合、D32 深度附件、R8 与 RGBA8 采样和上传、RGBA8 读回与颜色混合。无合格设备则报告缺项。验证档另查验证层、调试与同步验证依赖。

**增强要求。** [初始化](../engine/rendering/rhi/backends/vulkan/vulkan_init.inc)另查实例扩展 `VK_KHR_get_surface_capabilities2`、`VK_EXT_surface_maintenance1` 和设备扩展 `VK_EXT_swapchain_maintenance1`。满足查询前提后检查 `dynamicRendering`、`synchronization2`、`timelineSemaphore` 和 `swapchainMaintenance1`。逐设备独立判定，优先完整增强设备，同档保留枚举顺序。创建逻辑设备时按所选路径启用特性和扩展，核对函数入口，VMA 使用协商版本。创建或装载失败须报告阶段，不得将计划路径记为启动成功。

**交换链寿命。** 当前 [Vulkan 后端](../engine/rendering/rhi/backends/vulkan/vulkan_device.cpp#L24)固定使用 2 个在途帧槽，交换链图像数独立确定。Acquire 二进制信号量随帧槽，在该次等待完成后再用。Present 等待信号量按图像分配。提交围栏或时间线到达只能证明提交完成。最小化、改尺寸、表面过期或丢失、设备丢失分别恢复，按[交换链实现](../engine/rendering/rhi/backends/vulkan/vulkan_swapchain.inc)和 [Khronos WSI 指南](https://docs.vulkan.org/guide/latest/swapchain_semaphore_reuse.html)核对旧链回收。设备重建时重新协商，旧代句柄、回调与完成值失效。

现行路径按 [N01 矩阵](engineering/RENDERING_ACCEPTANCE.md#android-vulkan-版本覆盖)分验。[RFC-0017](rfc/0017-android-vulkan-capabilities.md) 提议分开选择呈现完成机制，尚未改变本节规则。

#### 7.2.2 跨后端故障恢复与内存

| 场景 | 后端处理 | 验收 |
| --- | --- | --- |
| 零尺寸、最小化、帧槽未完成 | 不 Acquire。浏览器只轮询完成状态并让出本次渲染，原生可做有界等待 | 不自旋，不覆写在途 Ring，模拟可独立推进 |
| OutOfDate / Suboptimal / SurfaceLost | 暂停获取，处理已取得图像及信号量，按需重建 surface、swapchain 与尺寸相关 RT | 连续缩放、最小化再恢复，旧视图不再解析 |
| WebGL 上下文丢失 / D3D12 `DEVICE_REMOVED` / Vulkan `DeviceLost` | 停止录制，取消未完成截帧/上传，作废设备代次（D3D12 记录 `GetDeviceRemovedReason()` 及开发档 DRED）。恢复可用后重建管线、占位、常驻资源、图集与几何，再恢复提交。重建失败报告可诊断错误 | 丢失前后玩法指纹不因 GPU 改变，旧设备回调无法覆盖新资源 |
| 上传环、命令区耗尽 | 纹理上传延至下一帧，必要 Draw 数据不足则明确取消本帧并计数。所有分段按完成令牌回收 | 50K × 48 B 仅实例就占 2,400,000 B，2 MiB 单段不足。测满载、回绕和多帧在途 |

#### 7.2.3 iOS Metal 基础路径与能力边界

按 [ADR-0031](adr/0031-ios-metal-baseline.md) 和 [RFC-0014 §5–6](rfc/0014-native-graphics.md)，在同一原生 Metal 后端验证 Apple3、单采样、设备、队列和表面，基础库采用 MSL 2.4。当前 [MetalDevice](../engine/rendering/rhi/backends/metal/metal_device.mm) 主要提供单层二维纹理、直接绘制和离屏读回。分别核对格式用途、管线与绑定，跟踪命令完成和 drawable 实际显示，重建时重新发布能力。

[RFC-0018](rfc/0018-metal-capabilities.md) 规定待评审的查询与增强方案。Compute、单条间接绘制、Memoryless、纹理数组、MSAA 和 Argument Buffers 各自以可执行的消费者为准。一个可选功能缺失不应关闭无关功能。不得由系统版本、Metal 大版本或 GPU 家族推断整档已通过。按 [N03 开发计划](../specs/metal-plan.md)交回。

### 7.3 分段帧与提交协议（RFC-0013）

1. **准备帧槽。** 先轮询、回收，再确认所选槽的同代令牌已完成。按 §7.2 获取表面。Acquire 后每条返回路径由后端完成呈现、释放或受控废弃，禁止等待未提交的令牌。参照 [Filament BufferDescriptor](https://github.com/google/filament/blob/v1.82.0/filament/backend/include/backend/BufferDescriptor.h#L34-L79) 将源数据消费和 GPU 完成分开。命令与写入计划不得引用失效的栈内存。
2. **验证候选。** [Runtime2D](../engine/runtime_2d/renderer_2d.cpp) 的真实上传目前位于图预检后的回调。编译前交给图执行器有序写入计划，明确资源、字节范围或子资源及执行位置。新建 4 KiB 缓冲只计划写前 48 B 时，随后读取前 48 B 合法，读前 96 B 必须拒绝。未执行的候选只供预检，不能通过把整块标记为已写来填补未知内容。
3. **提交。** 全帧通过预检才执行实际写入。每段成功后发布该段末态和完成令牌。后段失败保留已提交前缀并撤回其余候选。可能被驱动改写的范围失效，重新上传或完整清屏后才能读。失败与超时均不得让后来者覆盖在途内存。
4. **呈现。** [Web 宿主](../templates/web/runtime2d_host.js.tmpl) 当前通过 GPU blit 输出。默认帧缓冲的可见写入无法撤回。需要隔离后段失败、后处理或保留中间结果时使用受管目标，完整成功后再呈现。直出模式启用前必须满足失败可见性约束并关闭重复的宿主呈现。每帧只有一个呈现者。

**整帧预检和单段提交的分界。** 现有 [ExecuteSegmentedFrame](../engine/rendering/core/render_pipeline.cpp) 在各段 `Submit` 前分别调用上传回调，[WebGL2](../engine/rendering/rhi/backends/webgl2/webgl2_commands.cpp) 的后端预检在单段 `Submit` 内。仅提前封口全部段仍可能在第一段写入后才发现第二段绑定错误。G02 在设备创建时配对提供同代的非虚预检入口，封装[设备](../engine/rendering/rhi/device/device.hpp)私有上下文和操作函数。代理须转发同一设备的预检和提交。缺入口的正式帧在写入前拒绝，禁止降级成逐段边验边写。

| 调用时点 | 输入、输出与不变量 |
| --- | --- |
| G08 在全段封口及反查后请求预检 | 交帧号、预期设备代次、有序段及每段封口缓冲、命令偏移到逻辑通道的对应关系、有序上传。每次上传带段内序号、目标完整句柄、半开字节区间或子资源矩形、行距、源数据及有效期限。CPU 写在所属段提交前执行，流内拷贝按命令偏移执行 |
| G02 在设备线程预留，G03、G04 等解释端无写入校验 | 从同代已提交状态开始，按顺序在临时状态上验证上传、指令、间接依赖和屏障，前段候选末态作为下段初态。预留所有段的上传区、令牌及在途记录容量。失败撤销预留并返回首错，真实写入数、提交数、已发布令牌数均为零 |
| G08 持预留顺序执行 | 预留仅属本设备、本代、本帧及原封口输入。到完成或取消前禁止插入外部提交、销毁或改写输入。逐段按原序调用 `WriteBuffer` 和 `Submit`，不得替换上传或插入新命令。每段成功发布一次，代次变化立即中止。单独调用 `Submit` 的既有单流消费者仍走相同的单段校验 |
| 完成或取消，G13 接收结果 | 返回成功段数、各成功段令牌、已确认写入和失效区间、首错码及帧号、段号、逻辑通道、命令字节偏移或上传序号、首个相关资源。无对应项明确记缺省。取消释放未执行预留，已提交范围受原令牌保护，确认写入与未触及区分别保留实际状态 |

**双段反例。** 第一段有上传，第二段末条依赖失效，整帧零写入。改为预检通过后第二段执行中失败，只发布第一段令牌，保留未触及区，作废可能被改写的范围。如果原生命令已经发出但建围栏失败，或查询失败导致完成进度未知，冻结受影响的对象、在途区和帧槽。禁止用第一段令牌推断第二段已完成。由后端确认安全完成后才回收，无法确认则停用该代并走受控重建。超时只保留在途状态，下一次事件循环再轮询。

### 7.4 上传与后端状态

**上传契约。** 按 [WebGL2 规范](https://registry.khronos.org/webgl/specs/latest/2.0/) 核对上传路径。WebGL2 的 `WriteBuffer` 避免重复 CPU 环拷贝。[现有传输](../engine/rendering/rhi/backends/webgl2/webgl2_commands.cpp) 的 GPU 缓冲到纹理路径改用 `PIXEL_UNPACK_BUFFER` 和字节偏移，禁止同步读回 WASM 再上传。CPU 指针路径解绑解包缓冲，按行长、起点、像素对齐和真实容量校验。与异步截图的 PACK 路径分开。UI 页保留纹理，仅上传脏矩形，失败保留脏标记，沿用 §3 的区域拷贝入口。

**状态缓存。** VAO 按活跃输入位置、整数或浮点类型、归一化、步长、divisor、缓冲代次及偏移区分。动态偏移缓存须有界。UBO 核对绑定点、缓冲和字节区间。纹理与采样器按单元核对。上传、读回、宿主 blit 和外部 GL 操作结束后恢复或失效受影响状态，设备换代全部清空。保留强制重绑对照，比较像素、重绑次数、CPU 提交耗时和实际显示帧，避免每次绘制执行阻塞式查询。

---

## 8. 二维批处理扩展契约（Bindless / GPU-Driven）

以下为 Tier 2 远期设计，须先评审接口并逐项探测能力。当前 Tier 0 不依赖这些扩展。
- **`IBindlessExtension`（Tier 2）**：`BindlessTable`（`Allocate / Update(延迟版本化复用，禁止覆写在途槽位) / Release` -> `BindlessHandle { index, generation }`）；Vulkan 走 `Descriptor Indexing`，D3D12 走 SM 6.6 大堆，Metal 走 Argument Buffer Tier 2；强制要求调用者声明 `pass.DeclareBindlessUsage({ resource, access, stages })` 以维系自动同步正确性。
- **GPU-Driven（Tier 2）**：`DrawIndexedIndirectArgs`（20B）、`MultiDrawIndexedIndirect` / `MultiDrawIndexedIndirectCount`（不支持时降级为 `instanceCount=0` 固定数组或循环普通 Indirect）。

---

## 9. Validation、二分排错与 Backend Conformance 测试矩阵

- **三档模式**：`Debug`（完整 RHI Validation + Native Validation Layer + Debug Markers）、`Development`（关键校验 + Markers）、`Shipping`（最低必要校验 + DeviceLost 恢复）。
- **`RHIStatistics` & `RHIDebugOptions`**：每帧采集 `drawCalls / dispatchCalls / pipelineSwitches / bindGroupSwitches / barrierCount / uploadBytes / pipelineCacheHits`；提供 `forceFullBarrier`、`dumpPassPlan`、`validateResourceAccess` 一键二分排错。
- **跨后端 Conformance + Golden Image 测试**：Null 验证命令、依赖和生存期，像素与真实 WSI 项记 N/A。WebGL2、Windows D3D12（开 Debug Layer / GBV / DRED）与 Android Vulkan / GLES3 运行共享用例及各自的原生验证，覆盖 **Resource / Buffer / Texture / Render / Compute(Tier1) / Sync(RAW·WAR·WAW) / Subresource / Queue / Lifetime(提交后立即释放) / Swapchain(Resize·最小化) / Stress**，离屏 Readback 图像做精确/容差比对。

**Readback 验收。** 从固定尺寸、非 MSAA 的离屏颜色目标申请异步复制，回调带 frameId、tick、deviceEpoch、尺寸、行距与格式。去除行填充、转 RGBA、统一左上角与颜色编码后比较。先测四角异色、非对称文字、深度遮挡、透明边界、奇数行宽与嵌套裁剪。用例的掩码、逐通道误差和允许超差像素数在运行前登记，留存基准图、实际图与差异图。宿主系统字体另做真机检查，不混入跨后端精确像素基准。

## 10. 导出游戏的工业级验收

按[渲染验收矩阵](engineering/RENDERING_ACCEPTANCE.md)和[工业级验收总表](engineering/PRODUCTION_READINESS.md)关联同源工程、各端制品摘要、设备和输入轨迹。以下目标待正式制品复验。

### 07 RHI（VK-11、VK-12、GL-11、E03、E04）

**现状。** [WebGL2 专测](../engine/rendering/rhi/backends/webgl2/evidence.md)已通过扩展触发上下文丢失并核对重建像素。[原 WIRE-04 的三项问题](engineering/PRODUCTION_READINESS.md)已修复并复核，保留 `clearBufferfv` 对应的呈现目标、丢失期输入隔离和首帧活跃粒子。按 [ADR-0022](adr/0022-showcase-regression.md) 退役的是旧专项。当前同一 Web 制品仍需在桌面和移动浏览器分别复验。

**目标。** 在导出游戏中连续缩放、最小化并注入交换链失效。零面积暂停取图，恢复后仅重建失效链及尺寸相关资源。另在上传和截帧在途时触发设备或上下文丢失，按 §7.2 作废旧代并重建。验证旧回调无效、下一次输入可见、同 tick 玩法指纹与对照一致。重试耗尽须返回诊断并释放资源。

在 D3D12、Vulkan 与 WebGL2 上按 §9 比对同一输入、同一帧的画面，覆盖离屏与最终呈现。保留基准、实际、差异图与验证日志。超出容差、D3D12 Debug Layer/GBV 报错、Vulkan 验证层报错或未预期的 GL 错误均判失败。故障注入与真实驱动重置分列。

按[预算与采样](roadmap.md)预登记各档 GPU 帧时和显存上限，分列稳态与重建期的帧时分位数、上传量、溢出页及延迟释放峰值。超限判失败，估算与实测分列，缺测保留未验。

### 07 实施决定

沿用 [CMD、SYNC](../specs/003-m2/work.md) 和 [WIRE-04](../specs/009-industrial/work.md)。按下表顺序修改现有实现。设备所属线程独占提交、缓存发布与回收，录制者只写自己的编码器。跨线程交接封口后的只读命令，禁止传递指向临时工作区的借用。

| 顺序及源码 | 设备资源依赖及回收条件 |
| --- | --- |
| 1 · [命令流](../engine/rendering/rhi/commands/command_stream.cpp)与[编码器](../engine/rendering/rhi/commands/command_encoder.cpp) | 固定 8 B 头（16 位操作码、16 位标志、32 位负载长度），负载至多 4096 B，记录占用为 8 加负载后向上对齐 64 B，尾部补零。命令字节、用途、引用、屏障分别连续存储。保留已落地的写前预留与容量复用。先验状态、句柄和范围，算齐本条所需的表容量，再追加整条并更新状态。容量不足时允许容量增长，禁止改变已录内容、有效计数或绑定。 |
| 2 · [状态跟踪](../engine/rendering/rhi/sync/tracker.cpp)与[设备表](../engine/rendering/rhi/device/resource_table.hpp) | 编码器在通道外允许拷贝或开始通道，通道内仅允许绑定、绘制和结束。结束清除局部绑定，仅通道外可封口，封口后只读。按 §6.2 合并用途。缓存以资源种类和完整句柄查表，低 24 位索引、中 16 位槽代次、高 24 位设备代次。先验设备，再验槽位存活与代次，耗尽时停用该身份，禁止绕回命中旧代。视图依赖纹理，绑定组依赖布局及所绑定资源，管线依赖布局和模块。缓存命中也逐项校验。 |
| 3 · [公共提交](../engine/rendering/rhi/device/device_base.cpp)与后端 | 将共同检查与令牌发布分开。执行首条原生命令前，校验整条流、所有依赖、初态与令牌容量，预留在途记录。提交成功才发布末态和同代单调令牌。失败不得复用已被驱动写过的目标内容，若已部分执行则将受影响内容标为无效，重新上传或完整清屏后再读。调用方逆依赖序销毁，设备以销毁时最近提交值保守延迟回收，队列按提交顺序释放已完成前缀。 |
| 4 · [WebGL2](../engine/rendering/rhi/backends/webgl2/webgl2_commands.cpp)、[Vulkan](../engine/rendering/rhi/backends/vulkan/vulkan_device.cpp) 与待建 D3D12 | WebGL2 已先执行公共预检、预留围栏记录并做后端无写入校验，发出原生命令后调用 `glFenceSync` 和 `glFlush`，后续 `Poll` 以零超时 `glClientWaitSync` 查询（浏览器同一任务内禁止忙等）。Android Vulkan 用 `vkQueueSubmit2` 提交并轮询时间线。Windows D3D12 用单 `DIRECT` 队列提交并轮询 64 位 `ID3D12Fence::GetCompletedValue()`。各端禁止逐帧等待空闲。 |
| 5 · [Web 宿主](../templates/web/runtime2d_host.js.tmpl)、[设备桥](../templates/web/runtime2d_main.cpp.tmpl)和 [Runtime2D](../engine/runtime_2d/runtime_app.cpp) | 收到丢失事件即停输入、绘制及旧代回调，作废旧围栏并清掉 CPU 侧登记，不在新上下文删除旧对象。保留已完成模拟步、CPU 资源和粒子。按设备、模块与管线、纹理与绑定、UI 与 VFX 的依赖顺序重建，全部成功再发布新代并原步首绘。保留已有 `deviceRebuildPending` 分支，浏览器已恢复而设备创建失败时，每次显式请求只重试一次引擎重建。再次丢失须等待新事件，关停后不重试。仅表面变化时按 §7.2 处理。 |

**成本与验收。** 设 B 为含填充的命令字节，R 为附表总字节。容量内每条写入成本随本条数据量线性增加，`FinishInto` 冻结复制 O(B + R)，峰值同时计录制区与冻结副本。单槽查验 O(1)，提交另计展开后的依赖访问次数。每批一个完成记录，释放 k 批为 O(k)，不得用未完成帧槽缓解满环。分别注入末项引用分配失败、封口后同槽换代、队首围栏超时和恢复时首次创建失败。依次验证原编码器可重试、零原生绘制、在途内容不被覆盖、无需刷新恢复且首击仅结算一次。Android GLES3 单测表面销毁和重挂，Android Vulkan 另测设备重建与整宽分块图集上传，保留已有连续行覆盖检查，缺一行仍拒绝采样。

### 08 Shader（SL-01 至 SL-05、EXPORT-08、P0-4）

**现状。** [离线变体测试](../tests/shader_stress/evidence.md)验证依赖失效，[运行时专项](../tests/shader_runtime/evidence.md)验证模块预热。[内置生成器](../engine/runtime_2d/shaders/compile_shaders.py) 单独将 [Quad](../engine/runtime_2d/shaders/quad2d_inst.slang)、[Mesh](../engine/runtime_2d/shaders/mesh2d_vert.slang) 两份 Slang 源的 VS、FS 编译成静态头。[Runtime2D](../engine/runtime_2d/renderer_2d.cpp) 直接创建四条内置管线，再按内置名称统计命中。[项目构建器](../tools/project_builder/nova_builder/pipeline.py) 生成 v1 模块清单。[WarmupFromManifest](../engine/rendering/shader/shader_runtime.cpp) 取得模块，尚缺从正式导出包经宿主挂载、程序链接到项目 PSO 首次实际绘制的证据。

**目标。** 按[打包 §5](packaging.md)离线编译可达变体，分层限时预热 D3D12 / Vulkan / Metal PSO 和 WebGL2 Program。冷、热缓存均回放全部场景，首用前必需管线就绪，记录预热耗时、命中率和首用长帧。正常路径要求零缺失、零替代。

装包前删去必需变体应阻止导出并定位缺失键。运行时注入残缺包须拒载或按审核策略回退，恢复完整包后再次绘制成功。改动源依赖或布局须拒用旧反射并仅重编受影响项。更换驱动或构建身份须丢弃不匹配的管线缓存，验证重建、再次命中及画面一致。

### 08 实施决定

按 [WIRE-05](../specs/009-industrial/work.md) 分开登记以下来源。每行记录制品摘要、后端、设备代次、实际管线键、创建结果、首次绑定和首次成功绘制帧号。未使用的行标为未触发。验收样本应触发每个必需组合。

| 来源与实际管线 | 模块和布局 | 创建及消费 |
| --- | --- | --- |
| 内置 `Runtime2D.QuadAlpha` | QuadVS + QuadFS，48 B 实例，非预乘 Alpha | [Renderer2D](../engine/runtime_2d/renderer_2d.cpp) 初始化或设备重建时创建，普通四边形绘制使用 |
| 内置 `Runtime2D.QuadPremul` | QuadVS + QuadFS，48 B 实例，预乘 Alpha | 同期独立创建，[UI 绘制](../engine/runtime_2d/runtime_app.cpp)设置为预乘四边形默认管线 |
| 内置 `Runtime2D.MeshAlpha` | MeshVS + MeshFS，20 B 顶点，非预乘 Alpha | 同期独立创建，普通网格使用 |
| 内置 `Runtime2D.MeshPremul` | MeshVS + MeshFS，20 B 顶点，预乘 Alpha | 同期独立创建，UI 网格使用 |
| 项目清单 | 每个绘制组合显式关联顶点、片元两个变体键、布局与固定状态 | 按 bootstrap、scene、optional 分层创建，正式绘制复用同一管线。空表仅表示无项目变体。[专项的五条管线](../tests/wire05_shader_prewarm/wire05_scene.hpp)由测试构造，只计专项。 |

1. **离线生成。** [编译器](../tools/shader_compiler/nova_shader/compiler.py)按[着色器包规格](architecture/SHADER_PACKAGE.md)生成稳定变体键和制品摘要。规范化依赖路径与宏，拒绝同名冲突。反向依赖表只重编受改动影响的项。实际设备身份只参与 §5.5 的运行时缓存。[打包器](../tools/project_builder/nova_builder/prewarm.py)保留当前重复键、非法摘要和缺必需项拒绝逻辑，按可达绘制组合排序去重，禁止按文件顺序猜配阶段。
2. **选取可达组合。** 静态资产、脚本显式请求、内置组合与设备降档路径取并集。运行轨迹用于发现遗漏，不能单独决定裁剪。启动、关卡和可选三层分别核对缺失和迟到。
3. **创建和所有权。** 设备线程按 §5 解析完整描述、查找管线或调用 `CreateRenderPipeline`，核实 GL 链接、绑定或原生 PSO 创建成功。RenderCore 统一持有内置与项目完整 PSO，RHI 管理后端对象，见 §5.3。先撤下缓存，再逆依赖释放绑定、管线、布局及库持有的模块。Android [GLES3 壳](../shells/android/android_gles3_surface.cpp) 的独立 Program 只证明该表面可绘制。
4. **成本与时点。** V 项变体、P 项管线按定长键排序为 O(V log V + P log P)，另计输入字节和依赖遍历。当前管线缓存线性查找，完整预热最坏 O(P²)。在装载阶段建立按键排序的只读索引，查找 O(log P) 加同键核对成本，绘制阶段按已解析槽位取句柄。单列索引、模块、驱动对象和切换时的新旧峰值。首屏前完成 bootstrap，关卡启用前完成对应 scene，optional 仅使用剩余预算。必需项失败不发布半套管线。

**冷暖反例。** 同一包、设备和输入分别记录新上下文空引擎缓存下的首用、同条件提前预热后的首用、同代再次绘制及换代后重建。逐项计时从清单读取、模块编译、管线创建或链接、首次实际 Draw 提交到可见首帧，预热时间计入启动或切关。无法清除驱动缓存时注明。暖首用必需项新增模块与管线均为零，并核对输出像素和尾帧。分别替换同名片元内容、交换直通和预乘状态、改离屏方向、删除末项、模拟驱动换版，验证拒用错误对象、补包后绘制成功及下次命中。桌面与移动浏览器各自对照，Windows、Android 各后端和 iOS 原生结果分列。

### 08 程序描述与预热清单（RFC-0013）

按 [ADR-0030](adr/0030-pre-release-iteration.md)，下一代各目标使用[单一容器格式](architecture/SHADER_PACKAGE.md)，包含图形用途与按能力选用的 Compute 用途。设备接收已核验的中立描述。接口、结构、命令码和缓存键可重设，全体消费者与代理从源同代重编。以下 v2 清单与 NVSH 划分仅记录 G/N 基线，不能据此要求下一代支持原有文件或 ABI。

1. **统一构建。** 内置与项目共用编译请求、反射和摘要规范。允许最小启动集合继续嵌入，其余从包加载。用 48 B 实例和 20 B 网格样本验证组号、入口和目标宏。按反射对 flags 使用整数输入，禁止归一化，验证含高位标记的组合。颜色按约定单独归一化一次。顶点格式、Shader 输入和解释版本同步升级。
2. **按目标选载荷。** 现有 [构建分支](../engine/runtime_2d/CMakeLists.txt) 依 Emscripten 条件选择内置头，而 [GLES3 设备](../engine/platform/gles3/gles3_device.cpp) 归入 WebGL2 能力族。按设备所需语言与表面目标区分浏览器 ESSL、原生 GLES、Android Vulkan SPIR-V、Windows D3D12 DXIL 与 iOS Metal 离线库。禁止把全部原生构建导向 SPIR-V。内置视口 `flipV` 和[项目转译](../tools/shader_compiler/nova_shader/cross.py) 的方向转换逐入口核对，先通过 §5.2 的直接、离屏和再采样对照，再移除重复修正。
3. **分开文件版本。** [NVSH v1](../engine/rendering/shader/shader_artifact.hpp) 保留现有阶段载荷、方向、UBO、组合采样器和布局摘要，并在 N00 为 Windows D3D12 增补 `BackendType::D3D12 = 4` 与 `ShaderPayloadFormat::Dxil = 3`（不含 ESSL 映射表，核对 `DXBC` 头与 4 字节对齐）。对照 [WIRE-05 打包样本](../tests/wire05_shader_prewarm/verify.py) 和 C++ 序列化结果核验正式导出字节。正式导出统一生成 `pso_prewarm.json` v2，显式保存 VS/FS 键对、材质与参数布局、程序级映射及摘要、顶点输入、目标方向、固定状态引用、附件、采样数和加载层级。引用项必须可解析。Web（`web/WebGL2`）、Android（`android/GLES3`、`android/Vulkan`）与 Windows（`windows/D3D12`）继续使用 NVSH v1。iOS Metal 的目标库、入口索引和分阶段绑定按 [RFC-0014](rfc/0014-native-graphics.md) 使用 NVSH v2，不套用 SPIR-V、DXIL 或 ESSL 枚举。
4. **同代重建。** [生成器](../tools/project_builder/nova_builder/prewarm_v2.py)、[包校验器](../tools/project_builder/nova_builder/manifest.py)、[挂载端](../engine/runtime_2d/renderer_shader_v2.inc)、[Web 宿主](../templates/web/runtime2d_host.js.tmpl)、[设备桥](../templates/web/runtime2d_main.cpp.tmpl) 和目标壳同步更新。格式、身份或必需内容不符时拒载，从当前源修复并重导。GPU、驱动、后端、引擎缓存版或构建身份变化时丢弃不匹配的派生缓存。真实身份不可得时禁用跨会话复用。
5. **反射与描述符 ABI。** [FindMountedVariant](../engine/rendering/shader/shader_runtime.hpp) 返回借用的阶段记录。[NVSH v1 的 ShaderVariantArtifact](../engine/rendering/shader/shader_artifact.hpp) 中的顶点属性数量、阶段映射及相关摘要无法独立还原顶点输入或常量块成员布局。按[着色器包规格 §3–4](architecture/SHADER_PACKAGE.md)，G06 产出反射，G12 将输入位置与类型、参数成员偏移、大小、步长、主序及所需名称等写入预热清单 v2。G07 持包租约按显式 VS/FS 键对关联两侧记录，重算并核对反射、布局及映射，缺字段或不一致时拒载。由 G07 按 §5.4–5.5 交中立描述，借用到创建返回。RHI 不解析 NVSH、JSON 或材质实例。句柄和提交令牌须按本代契约核对资源身份、设备代次及完成状态。
6. **预热与恢复。** 分列模块创建、程序链接或原生管线创建、完整 PSO 就绪、首次成功绘制。支持 [KHR_parallel_shader_compile](https://developer.mozilla.org/en-US/docs/Web/API/KHR_parallel_shader_compile) 时跨帧查询完成，之后仍须检查链接结果。缺扩展时在加载阶段分批执行。项目清单、包、管线和索引全部就绪后才发布必需集合。重建时须传播挂载及预热失败，保留同会话重试。用非空项目材质验证末项缺失、映射篡改、首次创建失败和换代后第一次绘制，禁止用内置命中数代替项目首绘。
