# Android 托管运行时来源复核

适用 SPEC-010 的 LBSHIP-04、FR-010-13 和 TEST-010-13。用 [verify.py](verify.py) 对照 .NET 10、Android 36.1 工作负载和 Windows 上构建的 ARM64 托管包。GLES3 与 Vulkan 各有开发和发行两档，每档用自己的应用回执、成包与中间产物单独检查。

## 输入与命令

在仓库根运行 Python 3.11 或更高版本。先由独立复核人冻结应用回执和来源清单的 SHA-256，使用 64 位小写十六进制字符串。保留原始文件。以下变量均指向本地材料。

| 变量 | 内容 |
| --- | --- |
| `$package`、`$receiptPin` | 含 `receipt.json`、`app/NovaGame.apk`、`work/managed-app/obj/` 的目录和该回执摘要 |
| `$sources`、`$sourcesPin` | 下节的 UTF-8 JSON 清单与独立冻结的文件摘要 |
| `$dotnetRoot` | 本批 dotnet 根，含 `sdk-manifests`、`packs`、两份 Android 工作负载原始 NuGet 包与对应展开件 |
| `$packageCache` | 本批 NuGet 缓存，含 `microsoft.netcore.app.runtime.android-arm64` 的归档与展开件 |

```powershell
python -B tests/library/platform/android/runtime_provenance/verify.py `
  --package $package --pin $receiptPin `
  --sources $sources $sourcesPin `
  --dotnet-root $dotnetRoot --package-cache $packageCache
```

工具仅静态读取指定文件，向标准输出写一份 JSON。它不启动 .NET、读取签名密钥、加载包内代码或操作设备。保留报告、执行参数、输入摘要和退出码。测试入口如下。

```powershell
python -B -m unittest discover -s tests/library/platform/android/runtime_provenance -p "test_*.py"
```

## 独立来源清单

每项均必填，键名区分大小写。除 `packages` 是对象外，各值均为字符串。版本如表中已测组合。摘要取文件原始字节的 SHA-256。用构建前清单和已独立核准的上游材料提供期望值，不用待验 APK、其工作目录或现场重新计算的回执为自身背书。

| 键 | 含义与取值 |
| --- | --- |
| `schema` | `nova.platform.android.runtime_sources.v1` |
| `dotnetSdk`、`manifestBand` | 构建 SDK 版本与 Android 清单所在功能带，本批为 `10.0.403` 和 `10.0.100` |
| `androidVersion`、`runtimeVersion` | Android 工作负载和 CoreCLR 运行包版本，本批为 `36.1.2` 与 `10.0.14` |
| `androidCommit`、`dotnetCommit` | 已核准的 `dotnet/android` 和 `dotnet/dotnet` 对应提交，各 40 位小写十六进制字符 |
| `manifestSha256` | 对应功能带及工作负载版本下 `microsoft.net.sdk.android` 的 `WorkloadManifest.json` 摘要 |
| `packages` | 三个完整包 ID 到各自整个 `.nupkg` 摘要的映射，见下表 |
| `readyToRunSha256` | 独立同版基线中 `Mono.Android.Runtime.dll` 完成 ReadyToRun 后的文件摘要。本批 R2R 和 shrunk 相同，如变换方式改变须重新评审 |

| 包 ID | 验证路径 |
| --- | --- |
| `Microsoft.Android.Runtime.CoreCLR.36.android-arm64` | `libnet-android.release.so` 直接对应 APK 内的 `libmonodroid.so`。两种应用档位均按原工程使用 Release 构建 |
| `Microsoft.NETCore.App.Runtime.android-arm64` | 归档和展开的 `libcoreclr.so` 直接对应 APK 同名文件 |
| `Microsoft.Android.Runtime.36.android` | 实现程序集对应 `linked` 中的原始 DLL，另查 `R2R`、`R2R/shrunk` 和 [程序集存储检查器](../check_assembly_store.py) 展开的同名 DLL |

工具核对清单、NuGet 包 ID、版本、仓库提交、RuntimeList 与安装件，读取 `project.assets.json` 的框架与版本约束。它不会根据其中的路径定位其他文件。中间件按 `obj/Release/net10.0-android/android-arm64/` 定位。来源资料缺失或出现同名歧义、版本或摘要不符时保留失败记录，取得正确材料后另跑。

## 判定范围

退出 0 和 `MATCHED` 只说明上述字节与元数据匹配。输入核对失败返回 1 和 `REJECTED`，命令行参数错误返回 2。检查不改变 BuildId 规则，无法证明编译过程中的因果关系、发布者身份、强名称或 APK 签名有效性。来源匹配时程序集扫描仍可能报告 `FAILED`。不把相同路径的重复观测相加，继续分别执行[应用验包与发行隔离](../README.md)、真机交互和独立复核。
