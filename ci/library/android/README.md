# Android 双后端集成作业（LBSHIP-04）

对应 [LBSHIP-04](../../../specs/010-library/work.md)。前置为 `LBPORT-04`（07 Android 托管样本实机签收）及 06、10、12。

## 离线交叉编译与验包

使用 Android NDK r28c（`arm64-v8a`、`android-29`）、VMA 3.0.1、Android SDK Build Tools 36.0.0、JDK 21 及 .NET 10 Android CoreCLR 工作负载，在仓外独立目录执行：

1. 使用 [build_sdk.py](../../../tests/library/platform/android/build_sdk.py) 编译安装 Android arm64 公开 SDK（含 `graphics/gles3/{dev,ship}` 与 `graphics/vulkan/{dev,ship}`）。
2. 使用 `tools/project_builder/nova_platform.py export --target android` 导出可移位工具包，再以 `--backend gles3` 与 `--backend vulkan` 分别构建 `native`（无 VM）与 `managed`（CoreCLR）的 `development` 与 `shipping` APK。
3. 使用 [verify_apk.py](../../../tests/library/platform/android/verify_apk.py) 核验 APK 签名、`minSdkVersion=29`、`AArch64` ELF 依赖隔离、符号导出、内嵌 `p/`/`q/` 资产摘要与发行隔离。

## 物理真机验收边界

离线构包通过仅证明交叉编译、链接隔离与签名完整。关闭 `LBSHIP-04` 必须在独占预约的物理 ARM64 真机上分别验证 GLES3 与同一 Vulkan 包（1.1 基础档与 1.3 增强档能力协商，禁止静默切 GLES），覆盖触摸与取消、切后台、方向旋转、Surface 销毁重建与退出清理，并经独立复核。
