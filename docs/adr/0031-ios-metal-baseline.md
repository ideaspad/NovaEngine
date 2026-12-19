# ADR-0031 iOS Metal 的 Xcode 27 与系统部署下限

状态：Accepted

决定依据：2026-12-19 项目负责人明确“xcode 27最低要求也是我们的要求”，确认按讨论方案交接开发。采用 [Apple Xcode 27 支持矩阵](https://developer.apple.com/xcode/system-requirements)的部署下限，补充 [ADR-0026](0026-native-graphics.md) 的 iOS 条款。对应 [PRD-005](../product/PRD.md)、[FR-005-10](../../specs/005-m4/spec.md) 与 [N03](../../specs/metal-plan.md)。

## 决定

| 边界 | 要求 |
| --- | --- |
| 构建 | Xcode 27 起。按 [Xcode 27 发行说明](https://developer.apple.com/documentation/xcode-release-notes/xcode-27-release-notes)使用 Apple Silicon Mac、macOS Tahoe 26.6 起。具体工具版本按批次锁定，后续版本另核其宿主要求 |
| 安装运行 | iPhoneOS arm64，最低 iOS 15.0 / iPadOS 15.0。引擎基线包按 15.0 构建。低于下限的配置拒绝，较高部署目标的包只能证明其覆盖范围 |
| 调试 | Xcode 27 连接调试及模拟器从 iOS 17 起。15、16 设备通过兼容的签名分发与设备端记录验收，保留无法采集的指标。调试工具限制不抬高安装下限 |
| 图形 | 沿用原生 Metal 单后端、当前 Apple3 功能集合准入与单采样二维路径。沿用已构建的 MSL 2.4 基础库和 NVSH v2。Apple3 与 MSL 2.4 是项目选择，与 Xcode 的系统要求分开核验 |

系统版本、GPU 和可加载的着色器库分别决定能否运行。例见 [Apple 设备表](https://developer.apple.com/library/archive/documentation/DeviceInformation/Reference/iOSDeviceCompatibility/HardwareGPUInformation/HardwareGPUInformation.html)与 [GPU 功能表](https://developer.apple.com/metal/Metal-Feature-Set-Tables.pdf)。iPad mini 4 属 A8 系列，能安装 [iPadOS 15](https://support.apple.com/en-am/103235)，却不具备 Apple3 能力。保留明确拒绝和覆盖缺口，不能宣称所有可安装该系统的机型均受支持。若需覆盖 Apple2，另评估基础绘制契约与真实设备证据。

## 影响和复核

旧壳的 13.0 检查只反映接口可用性。采用 17.0 调试下限会排除 15、16 用户。按 15.0 部署可保留这两代系统，但要另备低版本实机验证。Xcode 或 SDK 升级不得自动提高部署下限。保留 GLES3 与 Vulkan 的 Android 边界，iOS 不增加 OpenGL ES 或自动切换 MoltenVK。

按 [打包规格](../packaging.md)统一工具链锁、编译、预热、壳、签名制品和运行时检查，按 [ADR-0030](0030-pre-release-iteration.md)从源整套重建。用 [N03 矩阵](../engineering/RENDERING_ACCEPTANCE.md#ios-metal-兼容性)验收。基线变更、低端覆盖损失或新工具链无法继续生成 15.0 包时，记录失败输入、备选和复测结果后重审。恢复时退回满足本决定的同版工具链与整套产物。

[RFC-0018](../rfc/0018-metal-capabilities.md) 的可选增强和公共接口调整单独评审。此决定不授予真机验收或发行通过状态。
