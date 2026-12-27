# Android arm64 双后端正式应用构建与离线验包（LBSHIP-04）

适用范围为 SPEC-010 的 `TASK-010-13`、`LBSHIP-04`、`FR-010-13` 和 `TEST-010-13`。支持在 Windows 宿主机上使用 Android NDK r28c、Android SDK API 36、JDK 21 与 .NET 10 Android CoreCLR 交叉编译完整 `arm64-v8a` 公开 SDK 与 APK：

- **图形后端严格分列**：`gles3`（仅链接 `libGLESv3.so`/`libEGL.so`，不含 `libvulkan.so`）与 `vulkan`（Vulkan 1.1 基础档 / 1.3 增强档同包协商，仅链接 `libvulkan.so`，严禁静默回退至 GLES3）。
- **语言对照严格分列**：`native`（纯 C++ `NativeActivity` APK，零 CoreCLR、零 Mono、零 `.dll`）与 `managed`（.NET 10 `net10.0-android` CoreCLR `MainActivity.cs` 加载同源 `Game.cs`）。
- **档位隔离严格分列**：`development` 与 `shipping`（发行包不含 `sources.json` 与本机源码路径）。

## 离线自检

```powershell
python -B tests/library/platform/android/test_android_platform.py -v
```

## 交叉编译 Android arm64 SDK 与 APK

在独立仓外目录运行 [build_sdk.py](build_sdk.py) 安装 Android arm64 公开 SDK，随后使用 `tools/project_builder/nova_platform.py` 导出并构建目标 APK，再运行 [verify_apk.py](verify_apk.py) 进行签名、ELF、符号与发行隔离离线核验。

> 离线构包与验包仅产出 `PASSED_OFFLINE_ONLY / deviceExecution=not_run`，不可代替物理 ARM64 真机实测与独立复核。
