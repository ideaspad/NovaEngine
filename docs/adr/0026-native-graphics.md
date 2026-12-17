# ADR-0026 原生图形后端与工具链

状态：Proposed

2026-12-17　[RFC-0014](../rfc/0014-native-graphics.md) 已作为文档实施基线定稿。项目负责人已明确四平台范围（[ADR-0024](0024-four-platform-delivery.md)）和文档定稿要求，尚未明确批准以下具体选型。按[项目原则](../CONSTITUTION.md)保留提议状态。

## 背景与范围

[ADR-0024](0024-four-platform-delivery.md) 确立 Windows、Android、iOS、Web 的正式游戏交付与开发验证目标，要求单独评审 Windows 和 iOS 图形后端及工具链。当前 Windows 原生路径待重建，iOS 仍缺后端与正式运行壳。依据 [ADR-0025](0025-architecture-consistency.md)，平台实现共享 [RFC-0013](../rfc/0013-rendering-architecture.md) 的画序、通道、命令、资源身份、设备恢复与 Shader 描述。

## 推荐方案及代价

- **Windows x64** 采用 Win32、MSVC C++20、Windows SDK、Vulkan 1.3 与 VMA，复用 Android Vulkan 核心及 SPIR-V。逐设备核验必要特性、扩展和表面。D3D12 作为独立备选，代价是新增 DXIL、资源绑定、同步、呈现和验证实现。
- **iOS arm64** 采用 macOS、Xcode、Apple Clang C++20、私有 Objective-C++ 桥和 Metal。SPIRV-Cross 离线生成 MSL，iPhoneOS 工具链生成 Metal 库。直接管理平台表面与命令完成，承担新后端和载荷适配成本。MoltenVK 作为独立备选，需要评估可移植性子集、扩展、转换、包体与恢复差异。
- **Android 与 Web** 保留 Android GLES3 和 Vulkan 分档、Web WASM + WebGL2 同包分测。无支持时报告目标缺项。平台间不静默替代，原生选择不得改变 Web 基线。

## 迁移、复测与撤回

按 [N00–N04](../../specs/rendering-plan.md) 锁定工具链与目标配置，再由平台维护人分别接入。使用 [RFC-0014 §2–8](../rfc/0014-native-graphics.md) 定义的能力检查、表面与设备恢复、离线包迁移、签发及原子回退。原生壳、图形 SDK 和工具依赖留在各自目标。版本号及摘要来自真实构建记录。

按[验收矩阵](../engineering/RENDERING_ACCEPTANCE.md)以同源工程、各端实际制品验证 P0-4、E03、E04、跨后端画面、提交失败、重建后首次交互、冷启动和长稳。工具链漂移、能力不符、制品不完整或验证失败时停止该目标发布，恢复上一整套匹配制品。无可用旧版时恢复明确拒载。共享格式变更须连同所有受影响消费者复核。

若代表设备覆盖不足、驱动缺陷无法规避、平台要求变化或同负载证据显示当前路线无法满足预算，按相同输入比较备选及迁移成本。本文未引入新依赖、批准 ABI 变更或记录未执行的验证，不改变 [ADR-0019](0019-production-gates.md) 的发布判断。
