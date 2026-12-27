# iOS arm64 + Metal 离线验包与回归测试（LBSHIP-02）

适用范围为 SPEC-010 的 `TASK-010-13`、`LBSHIP-02`、`FR-010-13` 与 [ADR-0031](../../../../docs/adr/0031-ios-metal-baseline.md)（iPhoneOS `arm64`、`MinimumOSVersion=15.0`、Metal 单后端、Apple3 / MSL 2.4、Xcode 27+ 构建）。

本目录提供不依赖 macOS、Xcode 或物理 iPhone/iPad 的纯 Python 3.11+ 离线验包器与合成负向/恢复测试：

- **回执钉住与严格解析**：校验 `receipt.json` SHA-256 摘要，拒绝重复 JSON 键、非有限数值、非 `ios`/`metal` 目标或非法字段。
- **Mach-O 64 位 `arm64` 核验**：检查单切片小端 Mach-O 魔数 `0xfeedfacf`、`CPU_TYPE_ARM64`、`MH_EXECUTE` 与 `LC_BUILD_VERSION`（`PLATFORM_IOS=2`、`minos=15.0`），拒绝 Fat/Universal、模拟器（`PLATFORM_IOSSIMULATOR=7`）及仅含旧版 `LC_VERSION_MIN_IPHONEOS` 的二进制。
- **Info.plist 核验**：支持 XML 与二进制 plist，要求 `MinimumOSVersion=15.0`、`CFBundlePackageType=APPL`、`LSRequiresIPhoneOS=true`、`UIRequiredDeviceCapabilities` 同时包含 `arm64` 与 `metal`，拒绝未展开占位符与模拟器平台标记。
- **App Store 静态链接合规**：拒绝包内 `.dylib`、嵌入 `.framework` / `Frameworks/` 目录、非系统动态库加载命令（`@rpath`/`@executable_path`/`@loader_path`）、OpenGLES/MoltenVK 链接、源码/原始 `.metal` 残留及 JIT 权限声明。
- **语言与档位隔离**：
  - `native`（无 VM）：拒绝 `.dll`、`.aotdata`、CoreCLR/Mono 文件及二进制标记。
  - `managed`（静态链接 `.NET 10` iOS）：强制保留静态链接规则并核验托管入口/运行时存在证据。
  - `shipping`（发行隔离）：拒绝 `sources.json`、`.dSYM`/调试符号、本机源码路径泄露、`get-task-allow` 与开发观测钩子残留。
- **内嵌内容摘要**：核验 `.ipa` 或 `.app` 内 `p/` 与 `q/` 的 `delivery.json`、`catalog.json`、`startup.pack`、`onDemand.pack`（含 `NPK1` 包头）及编入可执行文件的 `buildId` 与双目录摘要。

## 离线自检

```powershell
python -B tests/library/platform/ios/test_ios_platform.py -v
```

对已由 macOS / Xcode 27+ 产出的 `.ipa` 或 `.app` 包执行离线核验：

```powershell
python -B tests/library/platform/ios/verify_ipa.py --package <package-dir> --pin <receipt-sha256>
```

> 离线验包仅产出 `PASSED_OFFLINE_ONLY / deviceExecution=not_run`，不可代替 macOS + Xcode 27+ 真实编译签名与物理 iPhone/iPad（含 iOS 15.x 基线及 iOS 17+ 调试机）实机验收。
