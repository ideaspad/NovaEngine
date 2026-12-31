# Android 托管传输探针的离线检查

适用于 SPEC-010 的 TASK-010-07、LBPORT-04、TEST-010-07。检查对象是 [run_android.py](run_android.py) 构建的 CoreCLR Debug APK 和同次构建的中间文件。正式应用的双后端矩阵另见 [TASK-010-13 Android 验收](../../platform/android/README.md)。

## 准备构建产物

在仓库根使用 Windows x64、Python 3.11+。已有构建时，保留整个运行目录，直接从下一节复核。重新构建时使用已配置好的本地环境和全新的仓外目录。以下变量都由调用方提供。

| 变量 | 用途 |
| --- | --- |
| `$run` | 本次构建的独立工作目录 |
| `$sdk`、`$ndk` | 含 API 36 和 Build Tools 36.0.0 的 Android SDK、NDK r28c 根目录 |
| `$java`、`$dotnet` | JDK 21 根目录、已安装 Android 工作负载的 .NET 10 SDK 的 dotnet.exe |
| `$feed`、`$cache` | 已备齐 NuGet 包的本地源、本次独立包缓存 |

在独立的 PowerShell 进程内执行。构建使用临时调试签名，保留本地密钥，不随报告分发。若出现 XA1040，记录 Android CoreCLR 处于实验阶段的提示。

```powershell
$env:RestoreSources = $feed
$env:NUGET_PACKAGES = $cache
$env:NuGetAudit = 'false'
python -B tests/library/managed/android/run_android.py --run $run build `
  --sdk $sdk --ndk $ndk --java $java --dotnet $dotnet
Get-FileHash -Algorithm SHA256 (Join-Path $run 'build.json')
```

单独留存并核准构建时的 `build.json` 原始字节 SHA-256。复核时用该独立记录的小写十六进制值作为 `$pin`，避免用待验目录自行生成期望值。

## 复核签名和内容

[check_probe_apk.py](check_probe_apk.py) 只读取指定产物，调用本地 JDK、Android Build Tools 和 NDK。检查过程中不下载依赖、不读取签名密钥、不载入 APK 中的代码、不调用 ADB。用仓外路径保存标准输出 JSON 和退出码。

```powershell
$check = 'tests/library/managed/android/check_probe_apk.py'
$tools = Join-Path $sdk 'build-tools/36.0.0'
python -I -B -S $check --run $run --pin $pin --build-tools $tools --ndk $ndk --java $java
```

检查器先核对回执、包名、固定的 Debug 输出路径、APK 大小与摘要、机外及包内的 `libnova_transport.so`。随后复核以下项目。

* 使用 `apksigner.jar` 验证单个 v3 调试签名，记录证书摘要。用 `aapt2` 核对启动 Activity、调试标记、API 29 至 36 及 arm64-v8a。
* 使用 `zipalign -c -P 16 4` 检查 APK 布局，另核每个原生库的 AArch64 ELF 和 PT_LOAD 段 16 KiB 对齐。用 `llvm-readelf` 和 `llvm-nm` 核对传输库的 SONAME、动态依赖及六个导出。
* 从程序集存储 ELF 的 `payload` 节读取 ARM64 XABA v3 的索引、占位槽、未压缩 DLL 和便携式 PDB。逐件与 `android/obj/Debug/net10.0-android/android-arm64/android/assets/arm64-v8a` 比较，并与编译器产出的 `NovaAndroid.dll` 和 PDB 交叉核验。发行档的压缩存储规则不适用于此 Debug 包。

如需验证运行时来源，同时给出三个本地 NuGet 原包和独立核准的原包 SHA-256。按顺序分别为 `Microsoft.NETCore.App.Runtime.android-arm64`、`Microsoft.Android.Runtime.CoreCLR.36.android-arm64` 和 `Microsoft.Android.Runtime.36.android`。比较对象是 `libcoreclr.so`、重命名为 `libmonodroid.so` 的 `libnet-android.debug.so`、以及 `Mono.Android.Runtime.dll`。

```powershell
python -I -B -S $check --run $run --pin $pin --build-tools $tools --ndk $ndk --java $java `
  --runtime $coreClrPackage $coreClrPin `
  --runtime $androidCoreClrPackage $androidCoreClrPin `
  --runtime $androidPackage $androidPin
python -B -m unittest discover -v -s tests/library/managed/android -p 'test_*.py'
```

未提供原包时 `runtimeArchivePins` 为 `null`，未验证上游字节。退出码 0 表示 `PASSED_OFFLINE_ONLY`，1 表示检查失败，2 表示命令行用法错误。调试签名通过不证明发布者身份。所有离线结果均保持 `deviceExecution=not_run`。暂停恢复、同一进程中的两代实例、陈旧回调拒绝和卸载仍须经独占真机与独立复核。
