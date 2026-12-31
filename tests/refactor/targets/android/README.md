# RFPORT-02-PREP · Android 冷启动离线复核

[TASK-011-13](../../../../specs/011-refactor/tasks.md) · [冷启动契约](../../../../specs/011-refactor/contracts/updates.md) · [隔离宿主](../../../../probes/refactor/targets/android/MainActivity.cs)

这是 TEST-011-13 的构建与回放准备。三个脚本都不启动 ADB，不安装应用，也不使用正式签名。保留 APK 中可调试的 Activity，供后续在独占测试设备上向应用私有目录写入候选。本次产物禁止发行。Android CoreCLR 会提示实验性运行时 XA1040。设备、分发资格和性能仍须另验。

## 离线签包

Windows x64、Python 3.11+、.NET SDK 10.0.405、Android 工作负载 36.1.2、JDK 21、Android SDK API 36 与 Build Tools 36.0.0、NDK r28c。选用包含 Android 工作负载的 `dotnet.exe`。本机默认的 .NET 11 不含这套工作负载。运行前分别提供本机路径和一个不存在的仓外目录 `$run`。

本地 NuGet 源 `$feed` 含 36.1.2 版的 Microsoft.Android.Ref.36、Microsoft.Android.Runtime.36.android、Microsoft.Android.Runtime.CoreCLR.36.android-arm64，以及 10.0.16 版的 Microsoft.NET.ILLink.Tasks、Microsoft.NETCore.App.Crossgen2.win-x64、Microsoft.NETCore.App.Runtime.android-arm64。脚本把输出、NuGet 写入、临时调试签名和 CLI 缓存放在本次运行目录。密钥留在本机，不随证据分发。

```powershell
$dir = 'tests/refactor/targets/android'
python -B "$dir/build.py" --out $run --dotnet $dotnet --sdk $sdk --java $java --ndk $ndk --feed $feed
```

保留首读的 `build.json` SHA-256，复核时从交接方独立取得 `$pin`。构建从 RFBOOT 复制绑定契约、签发器、验签器、选择记录和业务帧实现，按 Android 目标生成 SDK。固定 Host、Binding、积分与 A 均是 APK 的资产，加载时按原字节写入私有只读文件，供验签器核对程序集路径。应用开启部分裁剪并显式保留动态宿主的系统依赖，独立业务 DLL 和宿主资产不经裁剪。构建后核对 v3 单签名、16 KiB ZIP 布局、ARM64 CoreCLR、包名、启动入口、API 和无 INTERNET 权限。

签包后才向独立目录复制已有的 B 夹具、编译并签发。B 引用固定的 Binding 和独立的 Eligibility。Missing 保留签名及依赖，但没有约定入口，用来覆盖丢入口的错误路径。B2 复用 B 的规则字节，更换清单版本并重新签名。发布方的临时业务签名密钥仅在生成进程中存在。构建次序与各项摘要见 `events.jsonl`。

## 离线复核与 Windows 实跑

```powershell
python -B "$dir/device.py" --run $run --pin $pin
$env:RFPORT02_BUILD = $run
$env:RFPORT02_PIN = $pin
$env:RFPORT02_DOTNET = $dotnet
$env:RFPORT02_SCRATCH = $freshWindowsDirectory
python -B "$dir/test_android.py" -v
```

选择另一个尚不存在的仓外路径作为 `$freshWindowsDirectory`。设备脚本仅复核已有材料，返回 `MATCHED_OFFLINE_ONLY`。复核范围包含构建记录、六项固定资产、候选、输入顺序、APK 与 CoreCLR 摘要。构建阶段已用 Android 工具验签，此处通过独立摘要绑定该结果。未提供环境变量时，单测只检查回执判定器，跳过两个制品用例。

完整测试对同一 Host、Binding、规则和内容使用另签的 Windows 目标清单。九个真实 Windows 进程产生十九条回执，覆盖缺依赖、入口缺失、A 中暂存 B、确认记录替换前中止、重启回 A、同一失败候选隔离、修订版 B2 生效及无收件目录再次启动。Windows 的 pause 与 resume 是直接调用，不能代表 Android 生命周期。记录写在 `windows.json`，保持 `deviceExecution=not_run`。

## 后续真机交接

真机项另按 [工作表](../../../../specs/011-refactor/work.md) 与 [移动设备交接](../../../library/managed/android/DEVICE_REPLAY.md) 协调。仅限获准、已解锁并独占预约的 xaga（22041216C）。安装前核对随机包名空闲，安装后记录包摘要与 UID。仅对本次安装的临时包操作，回收时重新核准身份。保留原有网络和其他应用状态。

1. 以 `org.novaengine.rfport02.MainActivity` 启动，Intent 的 `run` 是每次冷启动独有的 24 位小写十六进制随机串。按 [回放器](device.py) 的 `SEQUENCE` 读取 `files/<run>.<step>.json`。同次暂停和恢复必须维持进程与随机串。不要复用一次启动的旧回执。
2. 在 A 活跃时仅向本次应用私有目录 `files/inbox` 暂存签发材料。依次测缺失 Eligibility 的 B、Missing、B、隔离后的 B、B2。使用系统桌面 Intent 触发暂停，再返回本应用观察恢复。每次暂存后仍应执行 A。
3. Missing 的入口加载应失败。首次完整 B 启动指定布尔参数 `hold=true`，等待 `cut` 回执后在确认提交前终止本包，核对下一次冷启动恢复 A。B2 首次成功后再完整重启。无网络权限与物理断网分列。各轮另保留 PID、APK 核验、系统及清理记录。
4. 采集端另存 JSON，包含 `buildPin`、`apk`、`device`、`model`、`abi` 和有序 `events`。回放时另传 `--trace <文件> --trace-pin <独立摘要>`。通过只表示时序与制品匹配，设备真实性、进程终止和实际清理仍需原始采集证据。
