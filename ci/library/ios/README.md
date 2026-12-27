# iOS Metal 集成作业与 Mac 交接手册（LBSHIP-02）

对应 [LBSHIP-02](../../../specs/010-library/work.md)，基线遵循 [ADR-0031](../../../docs/adr/0031-ios-metal-baseline.md) 与[平台交付矩阵](../../../docs/architecture/target/platforms.md)。前置为 `LBPORT-03`（07 iOS 托管样本真机签收）及 06、10、12。

> **状态边界（`MAC-HANDOFF-REQUIRED`）**：Windows 与 Linux 宿主机仅可执行离线契约与包体结构检查；调用 [platform_ios.py](../../../tools/project_builder/nova_builder/platform_ios.py) 在非 Apple Silicon macOS 上会显式失败关闭并输出 `MAC-HANDOFF-REQUIRED`。当前不宣称任何 macOS / Xcode 27 编译通过、签名分发或物理 iPhone / iPad 真机运行结论。

## 受控 Mac 构建前置

按 [ADR-0031](../../../docs/adr/0031-ios-metal-baseline.md) 与 [Mac 交接规范](../../../reports/handoff-mac-device-signing.md) 准备独立仓外目录与受控工具链：

- **宿主机与工具链**：Apple Silicon Mac（`arm64`）、macOS Tahoe 26.6+、Xcode 27+（拒绝 Xcode 26 及更早版本）、`iPhoneOS` 真机 SDK（拒绝 `iPhoneSimulator`）、CMake 3.24+、Ninja、Python 3.11+。
- **目标与图形基线**：单一 `arm64` iPhoneOS 目标三元组 `arm64-apple-ios15.0`，`MinimumOSVersion=15.0`，原生 Metal 单后端（Apple3 功能集合、MSL 2.4；禁止 OpenGL ES 或 MoltenVK）。
- **托管工作负载**：构建 `managed` 变体时另需 `.NET 10` SDK 及 `net10.0-ios` / `ios-arm64` 离线静态 AOT 工作负载；构建 `native`（无 VM）变体不需要 `dotnet`。
- **签名凭据**：签名证书与描述文件仅保留在受控 Mac 钥匙串与仓外配置中，严禁入库或写入日志。

## Mac 端编译、打包与离线验包

在受控 Apple Silicon Mac 的全新仓外目录依次完成（输入布局与通用回执流程见[外部工程说明](../../../tests/library/platform/README.md)）：

1. **安装 iOS arm64 公开 SDK**：使用 `iPhoneOS` SDK 编译安装 `runtime`、`modules`、`ship`（Halo）、`language`（`platform=ios`、`abiVersion=1`、`callConvention=cdecl`）、`world`、`resources` 及 `graphics/metal/{dev,ship}`，并冻结 `sdk.json` 摘要。
2. **构建四组标准变体**：通过 [platform_ios.py](../../../tools/project_builder/nova_builder/platform_ios.py) 分别构建 `development`/`shipping` × `native`（无 VM 静态链接 `libnova_ios_host.a` → `NovaGame.ipa`）与 `managed`（`net10.0-ios` / `ios-arm64` 静态链接 `libnova_ios_host.a` 与同源 `Game.cs` → `NovaGame.ipa`）。
3. **静态合规与发行隔离核验**：对每份 `NovaGame.ipa` 与 `receipt.json` 执行离线验包（`tests/library/platform/ios/verify_ipa.py`）与构建器内置核验，确认：
   - 单切片 64 位 `arm64` Mach-O（`0xFEEDFACF` + `CPU_TYPE_ARM64`）、`LC_BUILD_VERSION` 指向 `PLATFORM_IOS` 且 `minos >= 15.0`；
   - App Store 静态唯一规则：仅链接 `/System/Library/Frameworks/`（含 `Metal`、`UIKit`、`Foundation`、`QuartzCore`）与 `/usr/lib/`，零 `.dylib`、零内嵌 `.framework`、零 `LC_RPATH`、零 `OpenGLES`/`MoltenVK`；
   - `native` 无 VM 包不含 `.dll`/CoreCLR/Mono 产物，`shipping` 包不含 `sources.json`、开发观察符号（`novaInspect`/`NovaTrace`）与本机路径，且内嵌 `p/`、`q/` 资产与二进制内 `buildId`/清单摘要一致。

## 物理真机验收边界

离线构包与 Mach-O/IPA 核验仅证明静态编译、链接隔离与包体完整，不构成真机验收或发行批准。关闭 `LBSHIP-02` 须在独占预约的物理 iPhone / iPad 上按 [N03 验收矩阵](../../../docs/engineering/RENDERING_ACCEPTANCE.md#ios-metal-兼容性) 与 [iOS 运行壳说明](../../../shells/ios/README.md) 分别完成：

- **分代覆盖**：Xcode 27 直接连接调试从 iOS 17 起；iOS 15.x / 16.x 真机须通过兼容的签名分发独立安装并留存设备端记录与缺测项，不得以高版本调试机或模拟器外推低版本覆盖；Apple2 设备（如 iPad mini 4）须明确拒载。
- **实机场景**：验证触摸、触摸取消、屏幕旋转与安全区、电话/系统中断、切后台与恢复后首触、Metal 显示目标重建与退出清理，并经独立复核签收。
