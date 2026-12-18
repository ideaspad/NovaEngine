# RFC-0014 原生图形后端、工具链与正式制品

状态：定稿（文档实施基线）

> [ADR-0030](../adr/0030-pre-release-iteration.md) 修订交付版本要求。§6 的 NVSH v1 与 v2 为原生分目标设计，记录各自载荷与校验。在 [P02/P08](../../specs/presentation-work.md) 切换[统一目标容器](../architecture/SHADER_PACKAGE.md)时保留平台语义，整批重生成，不保留前代读取器。

2026-12-17　适用于 [ADR-0024](../adr/0024-four-platform-delivery.md) 的四平台交付范围（Windows、Android、iOS、Web；当前不支持鸿蒙）。依项目负责人 2026-12-17 明确架构决定与已接受的 [ADR-0026](../adr/0026-native-graphics.md)，本文确立 **Windows 原生图形后端采用 Direct3D 12（DX12，非 Vulkan）** 的完整实施规范，同时保留 Android（GLES3 + Vulkan 1.1 及以上）、iOS（Metal 推荐路线）实施要求和 Web 回归边界。源码实施、设备验收与发布分别记录，文档定稿未改变任何平台的当前可用状态或 `product_release_gate = BLOCKED` 结论。

[RFC-0013 渲染架构](0013-rendering-architecture.md) · [N00–N04 分包](../../specs/rendering-plan.md) · [验收矩阵](../engineering/RENDERING_ACCEPTANCE.md) · [平台](../platform.md) · [打包](../packaging.md) · [第三方边界](../third-party.md)

## 1. 路线与选择依据

沿用 [PRD-004、PRD-005、PRD-007](../product/PRD.md)。比较各方案时使用相同二维输入、画序、绑定、设备恢复和打包条件。逐端核算后端、离线编译、工具链、部署与调试成本。下表记录工程决策与取舍，未以推测的性能或包体作为结论。

| 目标 | 实施路线 | 收益、代价与替代条件 |
| --- | --- | --- |
| Windows x64（已确立） | Win32、MSVC C++20、Windows SDK、**Direct3D 12（DX12，Feature Level 12_0+）**、DXGI Flip Model、D3D12MA / `ID3D12Heap`、离线 **DXIL（SM 6.0+）** | 原生契合 Windows 驱动、DXGI 呈现与官方诊断体系（D3D12 Debug Layer、GPU-Based Validation、DRED、PIX），不依赖用户机安装 Vulkan 驱动或加载器。代价是独立维护 D3D12 后端、DXIL 离线链路、canonical 根签名、描述符堆、资源屏障与 `DXGI_ERROR_DEVICE_REMOVED` 恢复路径。Windows 不采用 Vulkan，禁止静默降级为 WARP 软件光栅化 |
| iOS arm64（推荐） | macOS、Xcode、Apple Clang C++20、Objective-C++ 私有桥、UIKit、Metal、离线 Metal 库 | 直接表达 drawable、附件动作、命令完成和平台诊断，代价是新增 Metal 后端、离线库格式与映射验证。MoltenVK 可复用 Vulkan 翻译层，但会引入可移植性子集、SPIR-V 转换和版本兼容成本。须逐项验证现有扩展、格式、表面与预热要求，不能假定现 Vulkan 代码可直接运行。见 [MoltenVK 官方说明](https://github.com/KhronosGroup/MoltenVK#readme) |
| Android arm64-v8a | NDK、Clang C++20、ANativeWindow、GLES3/EGL 与 Vulkan 1.1 及以上 + VMA 分档 | 保留较广的 GLES3 覆盖与原生 Vulkan 1.1 及以上路径。既有 [Vulkan 后端](../../engine/rendering/rhi/backends/vulkan/vulkan_device.cpp#L384) 专职服务 Android Vulkan。设备能力、制品、启动和恢复结果分列。指定后端不支持时报告具体缺项 |
| Web | Emscripten、WASM、WebGL2、ESSL 300 | 保留现有交付路径及浏览器回归。桌面、移动使用相同制品。原生扩展与图形 SDK 不得变成 Web 基线依赖 |

当前仓库尚无 `engine/rendering/rhi/backends/d3d12/` 与 `shells/windows_dx12/`，Windows 模板和导出待重建；iOS 仍缺运行壳、Metal 后端及真机导出；[Vulkan 初始化](../../engine/rendering/rhi/backends/vulkan/vulkan_device.cpp#L384) 保持专职 Android 表面；Android 开发壳和库构建不覆盖正式游戏包。历史实测和删除记录按原环境保留。

## 2. N00 工具链与目标锁定

### 2.1 正式构建请求

下表定义实施后的合法组合，区分大小写。以 `target/backendType` 为图形档 ID，`profile` 单独选择脚本和裁剪策略。[构建器现状](../../tools/project_builder/nova_builder/profiles.py)仍拒绝 Windows，Android 只映射 Vulkan。[命令行](../../tools/project_builder/nova_build.py)尚无下述后端参数。不得在现有环境照此宣称成功导出。

| 图形档 ID | 目标 ABI | 正式 profile | NVSH 版本、包头后端值、阶段载荷 |
| --- | --- | --- | --- |
| `web/WebGL2` | wasm32 | `release-2d-web-static` 或 `release-2d-web-source` | v1、`2`（`WebGL2`）、`GlslEs300`（`2`） |
| `android/GLES3` | arm64-v8a | `release-2d-mobile` | v1、`2`（`WebGL2` 族编码）、`GlslEs300`（`2`） |
| `android/Vulkan` | arm64-v8a | `release-2d-mobile` | v1、`3`（`Vulkan`）、`Spirv13`（`1`） |
| `windows/D3D12` | x64 | `release-2d-windows-static`（新增，静态 AOT，裁除同移动档并只链接 `rhi_d3d12` 后端） | v1、`4`（`D3D12`）、`Dxil`（`3`，SM 6.0+ 已签校验 DXIL） |
| `ios/Metal` | arm64 真机 | `release-2d-mobile` | v2、`5`（`Metal`）、§6.1 离线库 |

- 正式导出沿用 `--target`、`--profile`，新增 `--backend` 对应斜线右侧。Android 必填，其他目标未填时只取本表唯一后端（Windows 唯一后端为 `D3D12`，传 `Vulkan` 等非本表值必须拒绝）。未知组合、与工程显式声明冲突或设备不支持时拒绝，不替换后端。Android 两档各自构建、签发并验证一套 APK、AAB 与从该 AAB 生成的安装包。每套只携带本档驱动接入与载荷。Web 两种 profile 各自产一套，每套由桌面和移动浏览器共用。
- [v1 读写器](../../engine/rendering/shader/shader_artifact.cpp#L226)与 [GLES3 设备](../../engine/platform/gles3/gles3_device.cpp#L550)沿用 WebGL2 能力族的数值 2。它只表示当前 ESSL 编码族。Android GLES3 使用原生 EGL 和独立目标反射，禁止链接浏览器后端。正式 v1 每个阶段与包头取同一数值（`2`/`3`/`4`），拒绝 `Auto`。`windows/D3D12` 使用 `BackendType::D3D12 = 4` 与 `ShaderPayloadFormat::Dxil = 3`，复用 NVSH v1 头/表/整包 SHA-256 帧结构，且不写 ESSL 映射表。构建器、装载器和设备核对完整图形档、实际后端、ABI、阶段方向与摘要。即使 v1 数值相同，跨档文件也不能替换。清单路径和字段见 [Shader 包契约](../architecture/SHADER_PACKAGE.md)。

### 2.2 工具链锁与变更

1. **输入锁。** 构建器对每个目标解析唯一工具链记录。记录源码快照、依赖及补丁摘要、主机系统与架构、目标三元组、最低运行系统、SDK 与组件构建号、编译器和链接器的完整版本、构建生成器、语言标准、运行库、配置、优化与调试选项。可执行文件和离线依赖记录来源与 SHA-256，系统 SDK 记录发行构建号及所用组件清单摘要。宿主绝对路径只用于定位。锁文件、构建参数和目标档的规范摘要进入 BuildId 输入。
2. **分端字段。** Windows 记录 MSVC 工具集、Windows SDK（`d3d12.h`、`dxgi1_6.h`、`d3d12.lib`、`dxgi.lib`）、D3D12 Debug Layer / Agility SDK（若采用）、D3D12MA（或自研堆分配器修订）以及离线 DXIL 工具链（Slang、DXC、`dxil.dll` 校验器精确修订与摘要）。iOS 记录 macOS、Xcode build、Apple Clang、iPhoneOS SDK、部署目标、Metal 工具链和 MSL 语言档，模拟器单列。Android 记录 JDK、Gradle、AGP、SDK、NDK、构建工具、Vulkan headers/loader/验证层、VMA、ABI 与 min/target API。Web 保留 Emscripten、Node 和现有链接参数。四端共同记录 Slang 的精确修订与选项，非 DX12 目标记录 SPIRV-Tools、SPIRV-Cross 修订与摘要。设备系统、GPU、驱动和浏览器实测版本单列。
3. **约束。** 首份锁取自对应受控构建机的实装清单，经目标维护人与复核人核对后作为只读构建输入。缺项、摘要漂移、错误架构或 SDK、目标与签发档冲突均在生成制品前拒绝，列期望与实值。禁止以环境默认版本、最新版本或模板样本补空。本文指定技术代际和目标，不虚填尚未采集的补丁号、最低 OS 或已测设备。
4. **升级。** 工具或 SDK 变化创建新锁，隔离缓存目录，重生成受影响的 Shader、AOT、绑定和目标包。若公共格式或 ABI 改变，重编全部消费者并复查四端。保留原始诊断和输入用于追溯。失败修正后整套重建。签发记录只存公开身份、配置指纹和验证结果，私钥与凭据由构建环境提供。

根构建仅对显式选中的目标导入相应 SDK。纯模拟、Web、Android NDK 配置不得探测或链接无关的 MSVC、Win32、Direct3D 12、Xcode 或 Metal 组件；Windows DX12 配置亦不得要求安装 Vulkan SDK 或 VMA。保持 [ADR-0012](../adr/0012-stl-boundary.md) 的自有 C++ 与供应商边界。按 [ADR-0025](../adr/0025-architecture-consistency.md) 将平台类型（`HWND`、`ID3D12*`、`IDXGI*`、`Vk*`、`EGL*`、`MTL*`、`UIKit`）留在私有桥和后端。

构建输入按 `<target>/<backendType>/<profile>/<ABI>/<配置>` 唯一索引。相同键匹配零条或多条均拒绝。每条锁独立保存为只读 JSON，禁止重复键，工具与组件按唯一逻辑名索引，保留命令参数数组顺序。绝对路径以锁内逻辑名替代，运行时间、私钥及设备实测不写入锁。写端用[构建器规范 JSON 编码](../../tools/project_builder/nova_builder/manifest.py#L57)生成无 BOM、无尾换行的文件。读端先用原始文件 SHA-256 核对外部批准摘要，再解析并校验规范重编码与原字节一致，调用工具前核对实装清单。锁摘要与图形档纳入[打包输入](../packaging.md)，不以含 buildId 的预热清单或签名结果反算 buildId。

受控机缺失时仅可准备校验器、固定样本和明确拒绝路径。记录缺失工具或目标及复测环境，阻塞该档真实构建。缺签发条件时单列已构建产物与签发阻塞，缺设备时单列制品与真机阻塞。其他已具备条件的档继续。验证层和内存检测使用独立开发配置与锁，正式制品不得混入该配置的依赖。

## 3. 四端共享的执行契约

| 边界 | 输入、输出和失败行为 |
| --- | --- |
| PAL 与壳 | 主线程管理窗口、图层、输入、字体和显示回调。以表面代次、物理像素尺寸、缩放、安全区与方向构成一致快照。设备线程只在有效租约内访问原生表面。单线程目标保持相同阶段。表面替换先停止旧代取图，再交还旧表面 |
| 图与设备 | 使用 [RFC-0013](0013-rendering-architecture.md) 的保序逻辑通道、合并结果、附件动作、资源版本与流内屏障。后端执行一条有序图形队列，禁止二次排序。沿用 [IDevice](../../engine/rendering/rhi/device/device.hpp)、64 位句柄、提交令牌与 [ISurface](../../engine/rendering/rhi/device/surface.hpp)。原生表面由平台工厂私有注入，不向公共头暴露 HWND、D3D12、DXGI、UIKit、Metal 或 Vulkan 类型 |
| 设备能力 | 逐设备查询格式采样、过滤、渲染、混合、用途、采样数、顶点属性、槽数、UBO 大小和对齐。基础路径为单采样 RGBA8 离屏、实例与索引网格、UBO、纹理与独立采样器、裁剪、混合。需要模板的内容另验模板附件。无合法变体或必需能力时在首次写入前失败，记录目标、字段、请求值、设备值 |
| 输出 | 逻辑 UV 与像素原点在左上，NDC 深度为 0 到 1，正面按逻辑逆时针。每种目标只做一次方向变换。表面首选 BGRA8 或 RGBA8，记录实际格式、颜色空间、Alpha 和转换责任。对不匹配的表面经明确的最终合成转换，无法无损表达所需语义时拒用。采样、截图或后处理需要中间图像时强制离屏。每帧只有一个呈现者 |
| 提交与释放 | 预检整段、预留容量、再执行。成功段发布末态与同代令牌。驱动部分执行失败时隔离可能写过的范围。CPU 上传源、逻辑最后使用、GPU 完成及呈现释放分别跟踪。轮转槽按完成值回收，禁止正常帧逐帧等待空闲。旧代回调只做本代清理，不能推进新代完成值 |

零面积、最小化、后台或暂时无 drawable 时不取图或暂停本次呈现，保持已提交模拟状态。表面失效只重建表面及尺寸相关对象。设备丢失按 [故障恢复契约](../architecture/FAILURE_RECOVERY.md) 停止旧代输入与提交、隔离回调，依次重建设备、程序与管线、资源与绑定、UI 与 VFX，准备成功后整代发布。恢复首绘核对同 tick，再验证首次真实输入。重建失败仍可按既有预算重试，耗尽时返回诊断并释放候选。

## 4. N02 Windows（Direct3D 12）与 N01 Android Vulkan 实施边界

### 4.1 N02 Windows x64（Direct3D 12 / DX12）

- **构建与宿主。** 用 [MSVC 的 C++20 模式](https://learn.microsoft.com/en-us/cpp/build/reference/std-specify-language-standard-version)与 Windows SDK（`10.0.22621+`，`d3d12.h`、`dxgi1_6.h`、`d3d12.lib`、`dxgi.lib`）构建 x64 目标，同一进程内统一运行库与 ABI（`cmake/NovaFoundation.cmake` 为 MSVC 提供等价 `/O2 /W4 /WX /EHs-c- /GR-` 选项映射，不混用 GCC 标志）。新建 `engine/rendering/rhi/backends/d3d12/`、`shells/windows_dx12/`、`templates/windows/`、`engine/ui/win32_glyph.cpp`、`tests/rhi_d3d12/` 与 `tests/asan_native/`。壳内负责 Win32 消息循环、`QueryPerformanceCounter` 单调时钟、键鼠与 IME、Per-Monitor V2 DPI 与客户区物理像素转换、DirectWrite/GDI 平台字形桥及 `HWND` 私有表面注入。禁止整树恢复历史 `shells/windows_vulkan/`。
- **适配器、设备与验证门槛。** 经 `IDXGIFactory6::EnumAdapterByGpuPreference` 枚举硬件适配器，逐适配器核验最低 `D3D_FEATURE_LEVEL_12_0`、Resource Binding Tier 2+、`DXGI_SWAP_EFFECT_FLIP_DISCARD`、渲染目标格式（`DXGI_FORMAT_R8G8B8A8_UNORM` / `DXGI_FORMAT_B8G8R8A8_UNORM`）及深度格式（`DXGI_FORMAT_D32_FLOAT`，需模板时另验 `DXGI_FORMAT_D24_UNORM_S8_UINT`）。缺硬件适配或能力不足时明确拒绝并列出期望与实值，**禁止**静默回退到 WARP 软件适配器、Vulkan 或 Null（WARP 仅允许在隔离无头 CI 中通过显式测试开关单独标注，不代表硬件通过）。隔离开发验证档须在创建设备前启用 `ID3D12Debug` + GPU-Based Validation（GBV）+ `ID3D12InfoQueue` / DXGI 调试层，并启用 DRED（Device Removed Extended Data）；若验证档请求开启但缺少 `d3d12sdklayers.dll`，初始化必须失败，禁止无校验静默通过。
- **根签名、描述符与着色器绑定。** 按 `PipelineLayout` / `materialLayout` 确定性生成 canonical `ID3D12RootSignature`，禁止运行期按名称猜测槽位。逻辑 `(group, binding, kind)`（`group ∈ [0, 3]`）严格映射到 HLSL 寄存器空间 `space<group>`：`UniformBuffer` → `b<binding>, space<group>`，`SampledTexture` → `t<binding>, space<group>`，`Sampler` → `s<binding>, space<group>`。私有后端分离管理着色器可见 `CBV_SRV_UAV` 堆与 `SAMPLER` 堆（遵守 D3D12 2048 采样器堆上限，直接配合 `DeviceBase::CreateSampler` 引用计数去重），非着色器可见 RTV/DSV 堆按对象生命周期管理。顶点输入语义与 `location 0..15` 一一对齐，`Unorm8x4` 映射 `DXGI_FORMAT_R8G8B8A8_UNORM`，`Uint32` 映射 `DXGI_FORMAT_R32_UINT`（禁止转浮点）。
- **方向、执行与同步。** DX12 采用正高 `D3D12_VIEWPORT`、左上逻辑 `D3D12_RECT` 裁剪、0 到 1 深度与 `FrontCounterClockwise = TRUE`（匹配逻辑逆时针正面），`Direct` 与 `OffscreenFbo` 均不套用 WebGL 翻转修正。单 `D3D12_COMMAND_LIST_TYPE_DIRECT` 命令队列；每个在途帧槽持有独立 `ID3D12CommandAllocator`，所有流内屏障在渲染通道外翻译为 D3D12 资源屏障（Transition / UAV Barrier 或 Enhanced Barriers，严格对齐 RHI 资源布局与访问掩码）。以 64 位单调 `ID3D12Fence` 追踪提交完成值，通过 `GetCompletedValue()` / `SetEventOnCompletion` 回收上传环、命令分配器与延迟退役对象，禁止正常帧逐帧等待空闲。GPU 内存子分配在私有后端通过 D3D12MA（MIT）或自有 `ID3D12Heap` + `CreatePlacedResource` 实施，与 RHI 资源身份及围栏退役边界清晰解耦。
- **交换链与设备丢失恢复。** 采用 `IDXGISwapChain4` **DXGI Flip Model**（`DXGI_SWAP_EFFECT_FLIP_DISCARD`，按支持度可选 `DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING`），后台缓冲数独立于帧槽。最小化或零面积客户区时暂停取图与呈现；窗口尺寸变化须先等待引用旧后台缓冲的围栏完成后释放全部 RTV 引用，再执行 `ResizeBuffers` 并递增表面代次。`Present` 或提交返回 `DXGI_ERROR_DEVICE_REMOVED` / `DXGI_ERROR_DEVICE_RESET` 时立即停止旧代提交、记录 `ID3D12Device::GetDeviceRemovedReason()`（开发档导出 DRED 诊断），并按 §3 走整代设备恢复与首绘复核。
- **导出。** 构建器按 `windows/D3D12` + `release-2d-windows-static` 生成独立 x64 可执行程序、允许分发的运行库、静态脚本产物、NVSH v1 DXIL 包、内容包、清单与许可，PDB 调试符号独立归档。检查 PE 导入表、安装条件、启动目录与加载路径，在无开发 SDK 的目标机启动；按签发档签名并验证后计算最终包摘要。原生 CTest、内存检测与 D3D12 Debug Layer/GBV 在隔离开发档执行，正式包不得混入调试层、PIX 或 DRED 依赖。

### 4.2 N01 Android Vulkan 实例与设备门槛（专职 Android）

既有 `engine/rendering/rhi/backends/vulkan/` 专职服务 `android/Vulkan`（不再承担 Win32 表面）：

按 [RFC-0015](0015-android-vulkan11.md)，以下三条描述 1.3 增强路径。1.1 基础路径使用传统渲染通道、屏障和围栏，独立检查必要能力。

- **实例门槛。** 对齐[实例初始化](../../engine/rendering/rhi/backends/vulkan/vulkan_device.cpp#L386)。必需 `VK_KHR_surface`、`VK_KHR_android_surface`、`VK_KHR_get_surface_capabilities2`、`VK_EXT_surface_maintenance1`。验证档另需 `VK_EXT_debug_utils` 和 `VK_LAYER_KHRONOS_validation`，启用同步校验，禁止缺层后按无校验通过。
- **设备门槛。** 与[物理设备筛选](../../engine/rendering/rhi/backends/vulkan/vulkan_device.cpp#L461)对齐。核验增强路径的 API 1.3、dynamicRendering、synchronization2、timelineSemaphore、同族 graphics 与 present、`VK_KHR_swapchain`、`VK_EXT_swapchain_maintenance1` 及 swapchainMaintenance1 特性、D32_SFLOAT 最优平铺深度附件支持。模板另选受支持的深度模板格式。逐设备保留缺项及覆盖统计，仅在同一物理设备满足全部条件时创建设备。分别去掉一项实例扩展、设备特性及验证层，断言对应初始化阶段拒绝且不提交。
- **执行与呈现。** SPIR-V 与显式描述符布局创建管线；按附件动作开始动态渲染，采用负高视口和逻辑裁剪，屏障在渲染范围之外翻译为 Sync2；图形提交用时间线信号量跟踪；交换链图像数独立于帧槽，呈现等待信号量按图像管理，呈现围栏确认旧交换链可回收（见 [Khronos 呈现同步指南](https://docs.vulkan.org/guide/latest/swapchain_semaphore_reuse.html)）。私有 `engine/platform/vulkan_android/` 负责向共用 `VulkanDevice` 注入 `ANativeWindow` / `VkSurfaceKHR`，禁止另起一套孤立的 Vulkan 1.1 实例。

## 5. N03 iOS 实施边界

- **宿主。** 在 `shells/ios/` 和 `templates/ios/` 装配 UIKit、CAMetalLayer、CADisplayLink、CoreText、触控与 IME、静态插件注册、App Bundle 资源及前后台事件。主线程提交方向、安全区和 drawable 像素尺寸的一致快照。私有 Objective-C++ 桥持有平台对象，按帧限制临时对象寿命。渲染准备完成后再调用 [nextDrawable](https://developer.apple.com/documentation/quartzcore/cametallayer/nextdrawable())，返回空时放弃本次取图，不循环阻塞。
- **后端。** 在 `engine/rendering/rhi/backends/metal/` 私有实现设备、单队列、命令缓冲、渲染及拷贝编码器。每个合并后的物理通道建立附件描述，映射 Load、Clear、Store、Discard。先用受跟踪资源和同队列有序编码，拷贝或采样依赖处结束前一编码器。拒绝同一附件反馈。按实际纹理用途分配持久对象，暂存上传与读回按令牌管理。只有无需保留的临时附件才有资格使用设备支持的瞬态存储优化。
- **方向与资源。** Metal 采用正高视口、左上裁剪、0 到 1 深度，顶点不套用 WebGL 修正。显式设置绕序，以单面三角形回读核对。按阶段绑定 buffer、texture、sampler，顶点流与常量缓冲的槽位不得碰撞。按管线描述建立 Metal 渲染管线和深度模板状态。需要回读时从可复制的离屏纹理经 blit 写入对齐缓冲，等待完成再去除行填充和规范化颜色。
- **完成与失败。** 提交前登记呈现和 [命令完成回调](https://developer.apple.com/documentation/metal/mtlcommandbuffer/addcompletedhandler(_:))。回调只回传代次、提交号、状态和错误，设备线程检查后按连续成功前缀推进。错误令牌不能伪装为成功，受影响范围隔离并按 §3 恢复。CPU 提交、GPU 完成与屏幕实际显示分开采样。
- **导出。** 以 iPhoneOS SDK 构建 arm64 真机工程，静态链接引擎、脚本 AOT 和扩展，禁止在发布包嵌入 JIT、前端、Probe 与离线编译器。校验 Bundle ID、Team、部署目标、签发档、授权项、隐私声明和依赖签名。按 [Xcode 归档与分发流程](https://developer.apple.com/documentation/xcode/distributing-your-app-for-beta-testing-and-releases)生成 Archive、匹配分发方式的已签名 IPA，独立保存 dSYM、导出记录与验证结果。以可安装的对应签名制品在真机验收，模拟器、Safari 和工程模板仅单列。

## 6. Shader 与包迁移

1. **共用输入。** 内置和项目变体共用 Slang 源码、反射与布局摘要。Android Vulkan 读 SPIR-V 1.3（经 `spirv-val` 校验）；WebGL2 与 Android GLES3 分别使用各目标方向和绑定映射的 ESSL 300；**Windows D3D12** 由 Slang 直接产出或经 Slang → HLSL SM 6.0 → **DXC** 离线编译为 **DXIL（Shader Model 6.0+）** 并经 `dxil.dll` 签校验证，明确映射逻辑 `(group, binding)` 到 `space<group>` 寄存器并核对入口名、常量缓冲布局、矩阵主序与顶点语义；iOS 由 [SPIRV-Cross](https://github.com/KhronosGroup/SPIRV-Cross#readme) 离线生成 MSL，按阶段显式映射组、绑定、数组元素到 Metal 索引，用锁定的 iPhoneOS 工具链[预编译 Metal 库](https://developer.apple.com/documentation/metal/building-a-shader-library-by-precompiling-source-files)，归档中间产物摘要。发布包只带所需目标载荷和元数据。
2. **目标格式。** [现有阶段格式](../../engine/rendering/shader/shader_artifact.hpp#L28) 当前仅实现 `Spirv13 = 1` 与 `GlslEs300 = 2`，N00 接入 DX12 时新增 **`ShaderPayloadFormat::Dxil = 3`** 并在 `shader_artifact.cpp` 启用 `BackendType::D3D12 = 4` → `ShaderPayloadFormat::Dxil = 3` 校验（核对 `DXBC` 容器头 `0x43425844`、最小头长与 4 字节对齐，且不写 ESSL 映射表）。Web（`web/WebGL2`）、Android（`android/GLES3`、`android/Vulkan`）与 Windows（`windows/D3D12`）统一采用 **NVSH v1**，平台目标档、实际后端及表面方向须与清单联合校验。仅 `ios/Metal` 使用独立 **NVSH v2**（后端值 `5`，复用 v1 魔数/版本/总长上限与整包校验前缀，新增 Metal 库表、阶段入口与资源映射表）。库按摘要去重，先检查索引和区间边界，整数溢出、重名冲突、指向模拟器库、目标错配、槽冲突或摘要不符均在挂载前拒绝。禁止将 Metal 库伪装为 v1 阶段载荷。
3. **运行时。** ShaderLibrary 持有目标包租约并解析版本。私有后端按目标载荷创建原生着色器（D3D12 消费已验证 DXIL 字节码与 canonical 根签名，Vulkan 消费 SPIR-V，GLES3/WebGL2 消费 ESSL，Metal 按库摘要及设备代次复用库并解析入口）。RHI 只接收中立描述与目标载荷。沿用 [RHI §10](../rhi.md) 的 `pso_prewarm.json` v2 和描述符迁移，清单版本独立于 NVSH。分别记录模块、程序、完整管线和首次真实绘制。缺失必需管线时保留上一可用集合，禁止运行时偷偷改用源码编译。
4. **交接。** 原生增量由 N00 串行交给原写者。G07 先交 NVSH v1 `Dxil`/`D3D12` 扩展与 NVSH v2 Metal 读端、正反样本与拒载结果，G06 再交 DXIL 与 Metal 离线产物并与读端逐字节对照，G12 接入构建器与校验器，G13 复核实际装载与旧租约。变更 C++ 结构时同版重编所有消费者。工具、产物、壳和清单按本代一起重建。用本代向量构造错配、区间溢出与未启用后端反例。

### 6.1 NVSH v2 线格式（仅 ios/Metal）

以[现有 v1](../../engine/rendering/shader/shader_artifact.hpp#L16)的魔数、版本位置、总长上限和整包校验为共用前缀规则。先按 §2.1 确定期望版本，读取并核对前 8 字节后再分派。版本不符拒绝，禁止尝试另一版本。下表偏移从各自记录起点按字节计数，数值缺省为小端无符号 32 位，`u8`、`u16` 分别占 1、2 字节。所有文件区间使用文件起点绝对偏移和字节长度，表索引从 0 起按记录计。禁止内存结构转储。

| 记录 | 偏移及字段 |
| --- | --- |
| 包头 88 B | 0 原始字节 `NVSH`，4 版本 u16=2，6 保留 u16=0，8 头长=88，12 后端 u8=5，13 平台 u8=1（iPhoneOS），14 ABI u8=1（arm64），15 保留 u8=0，16 文件总长，20 阶段数，24 阶段表偏移，28 库数，32 库表偏移，36 映射数，40 映射表偏移，44 名称区偏移，48 名称区长度，52 载荷区偏移，56 整包内部 SHA-256（32 B） |
| 阶段 128 B | 0 variantKey，32 layoutSha256，64 reflectionSha256（各 32 B），96 stage u8（1 vertex、2 fragment），97 outputOrientation u8（0 Direct、1 OffscreenFbo），98 保留 u16=0，100 库索引，104 entryPoint 偏移，108 名称长度，112 首映射索引，116 映射数，120–127 全零 |
| 库 48 B | 0 payloadSha256（32 B），32 库偏移，36 库长度，40 最低 iOS 版本，44 MSL 版本。两版本从高到低依次编码 major、minor、patch，位宽依次为 16、8、8，缺 patch 按 0，主版本非零，须与目标锁一致 |
| 映射 20 B | 0 group，4 binding，8 element=0，12 kind（1 buffer、2 texture、3 sampler），16 index |

**规范顺序与上限。** 总长不超过 64 MiB，阶段数 1–4096，库数 1 至阶段数，映射总数 0–16384。头后按表中顺序紧排三个表，空表偏移仍取前一区末端。阶段按 variantKey 原始字节严格升序，库按 payloadSha256 原始字节严格升序。相同库字节只存一份，摘要相同而字节不同拒绝。每个库至少被一个阶段引用。映射表按阶段连续拼接，首索引等于前面所有阶段的映射数之和，空区间也遵守此规则。

**名称与载荷。** 名称区紧跟映射表，按阶段顺序逐项写入目标入口的非空 UTF-8 字节，禁止 NUL，不共享区间。同库同名仅允许引用相同阶段类型和相同布局、反射与绑定。名称区后补零至 8 字节边界，依库表顺序写入非空的离线库字节，每个库的起点均向上对齐到 8 字节，中间补零。末库末端等于文件总长，长度不计填充。先按上限检查数量，再以至少 64 位无符号算术检查乘加及所有区间。拒绝未定义值、空洞、别名、非零填充、尾随数据和任意越界。

**摘要与映射。** 摘要及键均为原始 32 字节，与[预热清单](../architecture/SHADER_PACKAGE.md)小写十六进制解码结果逐字节一致。内部整包摘要为将 56–87 字节视为零后计算的全文件 SHA-256，外层文件摘要覆盖填入内部摘要后的实际文件。payloadSha256 只覆盖对应库字节。按 variantKey 唯一定位阶段，联查库摘要、入口、布局、反射、映射和方向，片元方向恒为 Direct。方向标识区分目标，Metal 两种目标均不施加 GL 修正。

每个阶段按 `(group,binding,element)` 严格升序生成与反射 `metalBindings` 同序的映射。暂不接受未展开资源数组。每阶段、每 kind 独立连续分配 index，顶点阶段 buffer 从 2 起，0、1 留给顶点流，其余均从 0 起。不跨阶段延用计数，不在设备端重排。生成 MSL、反射、创建管线和实际绑定使用同一映射。超目标能力、重复槽位或阶段类型不符时拒绝。

**交接样本。** 取两个按键升序的阶段 vertex、fragment，共用一个库，入口 `vsMain`、`fsMain`，顶点仅有一个映射 `[0,0,0,buffer,2]`，片元无映射。阶段表、库表、映射表、名称区、首库的偏移应依次为 88、344、392、412、424。片元首映射索引为 1，数量为 0。G07 使用固定字节验证布局，G06 另交同结构的真实库，N03 复核函数与绘制。每次只改一处并重算无关摘要，分别注入模拟器标识、越界索引、顶点 buffer 0、重复键、名称截断和错误库摘要。结构或清单错配在挂载前拒绝，库内函数或阶段不符在发布候选前拒绝。均不得替换有效库或创建错误管线。

## 7. N01 Android、Web 回归与 N04 验收

G16 归档该轮 Web 复核后，N00 按[分包表](../../specs/rendering-plan.md)接管共享入口，之前只读盘点。N00 负责共享构建、目标注册、PAL 与 §6 的交接。其间 `engine/rendering/rhi/backends/vulkan/` 保持由 G03 维护并专职服务 Android Vulkan；N01、N02、N03 依赖 N00、G07、G13，只写各自登记的专属范围。N02 独占新增 Direct3D 12 后端（`engine/rendering/rhi/backends/d3d12/`）、`shells/windows_dx12/`、`templates/windows/`、`engine/ui/win32_glyph.cpp` 与原生测试，不修改 Vulkan 目录。N03 独占新增 Metal 后端，离线编译与装载沿用 §6。共享文件需返工时交还原写者，重编消费者，重跑受影响的 Web、NDK 与原生用例。N04 在 G16 与三条原生路径汇合后按相同源码、内容、输入和各自目标制品复核。若归档后源码或锁已变化，按最终基线重新取证，禁止沿用旧版通过记录。

| 路径 | 必交制品与反例 |
| --- | --- |
| N01 Android | 从同源工程构建已签名 APK、AAB 及与 AAB 对应的可安装包，分别核验签名与内容。GLES3/EGL 和 Vulkan 在物理设备单列。覆盖表面销毁重挂、旋转、输入法、字体、后台恢复、分块上传、失败与重试。核对强制指定不支持的后端时明确拒绝 |
| N02 Windows（D3D12） | 可独立运行的 `windows/D3D12` x64 游戏包（`release-2d-windows-static`）。复测 DPI 切换、最小化、零面积、窗口替换、DXGI Flip Model `ResizeBuffers`、在途退出与 `DXGI_ERROR_DEVICE_REMOVED`/`RESET` 恢复，保留 D3D12 Debug Layer、GBV、DRED 及内存报告；断言缺调试层时不静默跳过且不回退 WARP/Vulkan |
| N03 iOS | 已签名原生制品与真机日志。覆盖旋转、安全区、无 drawable、前后台、内存压力、库错版、命令错误、恢复首绘与首次触控，保留 Metal 验证与资源峰值 |
| G15、G16 Web | 沿用 WASM 根构建、现有 CTest 发现与回归、目标导出、预算及设备丢失用例。桌面和移动浏览器运行同一包，检查上传、呈现方向、跨事件循环完成和恢复。不得随入原生库或额外编译器 |

依[验收矩阵 §2–5](../engineering/RENDERING_ACCEPTANCE.md)保留 P0-4、E03、E04、WIRE-03 至 06 的原始范围。每端以正式消费者核对非对称矩阵、四角异色、预乘透明边、嵌套裁剪、同纹理双采样器、整数 flags、离屏再采样与最终呈现。保留逐项与合批、合并开关、强制重绑的同输入对照。坏末条命令须零设备写入，后段失败仅发布成功前缀。对比销毁后迟到回调、重建失败后重试和下一次输入的副作用次数。

按[产品规程](../engineering/PRODUCTION_VALIDATION.md)与[性能预算](../engineering/PERFORMANCE_BUDGET.md)保留 20 次独立冷启和至少 30 分钟长稳记录，区分实际显示间隔、CPU 提交、GPU 执行、驻留与峰值。关联运行号、锁摘要、包与清单、设备与驱动、原始日志、基准图与差异图、退出码及复核人。缺运行记未测，缺构建、签发或真机记阻塞。禁止跨平台或跨版本拼接通过。

## 8. 拒载与回退

构建或签发失败时保留失败日志与候选摘要，禁止发布半套目录。新目标首次接入失败时恢复该目标的明确拒载，其余目标保持原入口。已有正式制品的目标回退到上一组同锁、同壳、同内容的完整制品，按[原子导出与复核规程](../operations/DEPLOYMENT.md)核对恢复后读回。公共契约失败时一并撤回受影响的生产端与消费端，重跑涉及的基线。Windows 端 Vulkan、WARP 软件光栅化、MoltenVK、Null 和浏览器均不作为失败后的静默替代。按 [ADR-0019](../adr/0019-production-gates.md) 分列任务结果、成熟度与发布结论。
