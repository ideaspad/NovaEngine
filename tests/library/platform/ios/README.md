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

## C++ 宿主契约与 iOS 托管绑定

使用 Python 3.11+、C++20 编译器和 .NET 10 SDK。在 Windows 可直接使用已配置 `cl.exe`、`INCLUDE` 和 `LIB` 的 x64 开发者终端。准备两个本地 NuGet 原包，分别将路径赋给 `$netPack`（Microsoft.NETCore.App.Ref 10.0.16）和 `$iosPack`（Microsoft.iOS.Ref.net10.0_27.0 27.0.10722）。

```powershell
python -B tests/library/platform/ios/run_ios_host_contracts.py --json
python -B tests/library/platform/ios/run_metal_contracts.py --json
$run = Join-Path $env:TEMP ("nova-ios-refs-" + [guid]::NewGuid())
python -B tests/library/platform/ios/check_managed_refs.py --run $run --net-pack $netPack --ios-pack $iosPack
```

[check_managed_refs.py](check_managed_refs.py) 只解出引用程序集，现场生成语言绑定，并用 Roslyn 将警告视为错误。先在仓外副本中还原错误的生命周期重写，要求触发 CS0115，再分别编译探针及开发、发行入口。`report.json` 记录 SDK 版本、原包和输出摘要。生成绑定所用构建标识仅供类型检查。以上流程未执行 iOS 工作负载、原生链接、Metal 着色器编译、签名或设备测试。

## 生成和复核独立源码包

在仓库根从当前源码生成 [handoff_source.py](handoff_source.py) 交接包。接收方使用自己信任的校验器和独立收到的 `archiveSha256`，在执行包内任何脚本前验包。`$archive` 和 `$extract` 均为仓外新路径，父目录须已存在。

```powershell
python -B tests/library/platform/ios/handoff_source.py pack --out $archive
python -B tests/library/platform/ios/handoff_source.py verify --archive $archive --pin $archiveSha256 --extract $extract
```

保留原 v1 的 `handoff.json` 和 51 件清单，`sources.json` 另列补充源码、宿主测试及工具。校验器核对固定文件集合、摘要和 ZIP 元数据，重建一致后才交付解包目录。包内未附工具链、签名材料或设备回执。更新源码后重新生成并传递新摘要。

## 离线自检

```powershell
python -B tests/library/platform/ios/test_ios_platform.py -v
```

对已由 macOS / Xcode 27+ 产出的 `.ipa` 或 `.app` 包执行离线核验：

```powershell
python -B tests/library/platform/ios/verify_ipa.py --package <package-dir> --pin <receipt-sha256>
```

> 离线验包仅产出 `PASSED_OFFLINE_ONLY / deviceExecution=not_run`，不可代替 macOS + Xcode 27+ 真实编译签名与物理 iPhone/iPad（含 iOS 15.x 基线及 iOS 17+ 调试机）实机验收。

## 复核后台恢复后的首次触摸

在第一次启动中先等当前装扮稳定，切到后台再回前台，完成一次按下与抬起，等颜色切换后再做其他操作。保留两次启动及退出清理的完整 `NOVA_IOS`、`NOVA_METAL` 日志。只发生失焦、仅有恢复前的点击、首触失败后重试成功均不能通过。检查器核对输入代数、按下和抬起各自的 Game 回执、目标装扮、最终版本和像素颜色。允许按下后跨多帧才抬起。

用独立交付的回执、日志和设备记录 SHA-256 复核。按原始 UTF-8 文件字节校验，转换换行符会改变摘要。下列 `$report` 须为新路径，`$device` 为配套的单台设备元数据 JSON 路径。

```powershell
python -B tests/library/platform/ios/run_device.py --package $package --pin $receiptPin --logs $log --log-pin $logPin --device-json $device --device-pin $devicePin --udid $udid --out $report
python -B tests/library/platform/ios/test_run_device.py -v
```

报告中的 `launches[0].firstResumeTouch` 记录代数、两条输入序号、稳定帧和版本。`logSha256` 和 `deviceSha256` 分别对应两份文件。旧命令省略独立摘要时，对应的 `logPinVerified` 或 `devicePinVerified` 为 false。日志复核仅返回 `PASSED_LOG_VERIFY_ONLY`。单元测试使用合成日志和模拟 devicectl，设备来源和签名仍需独立核验。

## 场景切换和结束采集

托管和原生入口均由 `UIWindowSceneDelegate` 接收场景事件。窗口和显示层随场景管理。首次成功读取像素后检查 `NOVA_METAL` 的实际系统、设备和 Apple GPU 家族。回放需要每次启动各有能力记录。检查 [多机矩阵](DEVICE_MATRIX.md) 时使用独立传入的测量与设备信息。

1. 使用与回执一致的签名包。在已预约的 iOS 17+ 直连机上，先确认没有相同 Bundle ID 的应用。脚本拒绝覆盖已有安装。指定独立的原始日志和报告新路径，在两次启动中分别等到正常退出记录。
2. 第一次启动先完成触摸切换、触摸取消、旋转和安全区检查。触发系统音频中断并恢复。中断标记与布尔值必须一致，中断期间暂停、失焦且无按住的输入。收到先前挂起引发的延迟通知时不得重复挂起。
3. 确认装扮稳定，再实际进后台。回前台观察旧层丢失、新设备与显示目标代数都递增、首次有效点击的两条 Game 回执及像素切换。典型标志顺序为 `16 → 18 → 30 → 11`，允许前台状态重复。后续独立的设备丢失不能补证首次换层。每次都在新层上完成首次点击，按矩阵要求做满五轮。
4. 开发档可在前台三指长按 1.5 秒结束样例会话。发行档不编入该手势，验证同一操作后仍可呈现和响应触摸。通过正常场景断开或系统终止通知收集释放记录。强制结束进程不保证收到通知，未收到 `release` 必须保留缺证。两档均检查 `release` 的帧号与 `gameFrames` 一致，未回退且资源已释放。第二次启动完成呈现后同样结束。脚本确认清理本次安装并再次检查设备上的应用清单。

```powershell
python -B tests/library/platform/ios/run_device.py --package $package --pin $receiptSha256 --udid $udid --console-timeout 900 --log-out $log --device-out $device --out $report --failure-log-out $failure
```

所有输出均须位于包外，使用互不嵌套的新文件路径。`--device-out` 只导出匹配 UDID 的单条 devicectl 记录，含设备标识，请按实机证据保管。采集、单机重放和多机矩阵共用同一检查，核对系统版本到补丁号，已知 GPU 家族须与 Metal 一致。缺少 GPU 字段时仍须从每次启动的 Metal 记录取证。

直连采集可选 `--failure-log-out`。将 `$failure` 设为仓外已存在的真实目录下的新 JSON 文件路径，路径各级都不能经过软链接或重解析点。安装开始后若安装、启动、日志检查或卸载失败，该文件以 `diagnosticOnly=true` 记录操作阶段、可用的退出码或超时标记，以及每次启动末尾至多 64 条事件摘要。摘要仅含限定的事件名、状态码和帧号。设备标识、命令参数和原始控制台文本均不写入该文件。成功、安装前拒绝或离线回放不会生成该文件。诊断文件不能传给 `--logs` 或充当验收证据。

控制台超时、签名错误、日志不完整或卸载失败时保留失败证据。iOS 15.x 与 16.x 仍需兼容签名分发和独立采集。合成日志、Windows 上的真实引用编译、Clang 的 arm64 测试声明及模拟设备命令均不计入设备覆盖。
