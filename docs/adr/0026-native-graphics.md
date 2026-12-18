# ADR-0026 原生图形后端与工具链

状态：Accepted

> [ADR-0030](0030-pre-release-iteration.md) 更新了未发布期规则。下文涉及前代接口或制品的保留与回退要求不再适用。工程从当前源重建，同代切换失败仍保护活动实例。

2026-12-18 起 Android Vulkan 下限由 [ADR-0028](0028-android-vulkan11.md) 修订为 1.1。下文 1.3 保留为原决定与增强路径。

决定依据：2026-12-17 项目负责人明确确立 Windows 原生支持采用 **Direct3D 12（DX12）** 作为正式图形后端（非 Vulkan），与 [ADR-0024](0024-four-platform-delivery.md) 四平台正式交付范围及 [RFC-0014](../rfc/0014-native-graphics.md) 实施基线衔接；Android 维持 GLES3 与 Vulkan 1.3 分档，Web 维持 WASM + WebGL2，iOS 维持 Metal 推荐路线（iOS 后端真机签发与验证单列留证）。本文仅确立架构与工具链选型，不改变 [ADR-0019](0019-production-gates.md) 的成熟度与发布判定，亦不宣称尚未实现的后端或未实测平台已就绪。

## 背景与范围

[ADR-0024](0024-four-platform-delivery.md) 确立 Windows、Android、iOS、Web 的正式游戏交付与开发验证目标，要求明确 Windows 和 iOS 原生图形后端及工具链基线。当前 Windows 原生路径待以 DX12 重建，iOS 仍缺后端与正式运行壳。依据 [ADR-0025](0025-architecture-consistency.md)，四平台实现共享 [RFC-0013](../rfc/0013-rendering-architecture.md) 的画序、通道、命令、资源身份、设备恢复与 Shader 描述，平台 SDK、COM/Vulkan/EGL/Metal 类型均留在私有后端与平台壳内。

## 确立的平台图形后端与工具链路线

- **Windows x64（已确立：Direct3D 12 / DX12，非 Vulkan）**
  - 采用 Win32、MSVC C++20、Windows SDK（`d3d12.h`、`dxgi1_6.h`、`d3d12.lib`、`dxgi.lib`）、**Direct3D 12（Feature Level 12_0+）** 与 **DXGI Flip Model** 交换链。
  - 独立实现 `engine/rendering/rhi/backends/d3d12/`、`shells/windows_dx12/`、`templates/windows/` 与 `engine/ui/win32_glyph.cpp`。
  - 离线着色器经 Slang/DXC 生成并通过 `dxil.dll` 校验 **DXIL（Shader Model 6.0+）**，封装为 **NVSH v1**（包头后端值 `BackendType::D3D12 = 4`、`ShaderPayloadFormat::Dxil = 3`，图形档 `windows/D3D12`，正式 profile `release-2d-windows-static`）。
  - 显存子分配在私有后端边界内采用 D3D12MA 或自有 `ID3D12Heap` 放置式分配器，隔离开发档启用 D3D12 Debug Layer、GPU-Based Validation（GBV）与 DRED。Windows 不采用 Vulkan，亦禁止以 WARP 软件光栅化、Null 或浏览器作为失败静默替代。
- **Android arm64-v8a（保持：GLES3 + Vulkan 1.3 分档）**
  - 保留 NDK、Clang C++20、`ANativeWindow`、GLES3/EGL（`android/GLES3`，NVSH v1、后端值 `2`、`GlslEs300`）与 Vulkan 1.3 + VMA（`android/Vulkan`，NVSH v1、后端值 `3`、`Spirv13`）分档。既有 `engine/rendering/rhi/backends/vulkan/` 专职服务 Android Vulkan，不再承担 Win32 表面。指定后端不支持时明确报错，不静默替换。
- **iOS arm64（推荐实施路线：Metal）**
  - 采用 macOS、Xcode、Apple Clang C++20、私有 Objective-C++ 桥、UIKit 与 Metal（`engine/rendering/rhi/backends/metal/`、`shells/ios/`、`templates/ios/`）。SPIRV-Cross 离线生成 MSL，iPhoneOS 工具链预编译离线 Metal 库，采用独立 **NVSH v2**（`ios/Metal`，后端值 `5`）。MoltenVK 仅作为独立备选，需按相同输入评估可移植性子集、扩展、包体与恢复差异。
- **Web（保持：WASM + WebGL2）**
  - 保持 Emscripten、WASM、WebGL2、ESSL 300（`web/WebGL2`，NVSH v1、后端值 `2`、`GlslEs300`），桌面与移动浏览器使用同一制品分别验证。原生 SDK 与工具链不得成为 Web 基线依赖。

## 迁移、复测与撤回

按 [N00–N04](../../specs/rendering-plan.md) 锁定工具链与目标配置，再由平台维护人分别接入。使用 [RFC-0014 §2–8](../rfc/0014-native-graphics.md) 定义的能力检查、表面与设备恢复、离线包迁移、签发及原子回退。原生壳、图形 SDK 和工具依赖留在各自目标。版本号及摘要来自受控构建机的真实构建记录。

按[验收矩阵](../engineering/RENDERING_ACCEPTANCE.md)以同源工程、各端实际制品验证 P0-4、E03、E04、跨后端画面、提交失败、重建后首次交互、冷启动和长稳。工具链漂移、能力不符、制品不完整或验证失败时停止该目标发布，恢复上一整套匹配制品。无可用旧版时恢复明确拒载。共享格式变更须连同所有受影响消费者复核。

若 iOS 代表设备覆盖或生态约束发生变化，或同负载实测证据表明现有技术路径无法满足预算，按相同输入比较备选及迁移成本并另立评审。本文未自动引入未锁定的第三方二进制、未修改已冻结公共 ABI、亦未记录未执行的验证，不改变 [ADR-0019](0019-production-gates.md) 的发布判断。
