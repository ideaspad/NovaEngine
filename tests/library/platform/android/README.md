# Android arm64 双后端正式应用构建与真机验证（LBSHIP-04）

覆盖 SPEC-010 的 `TASK-010-13`、`LBSHIP-04`、`FR-010-13` 和 `TEST-010-13`。在 Windows 上用 Android NDK r28c、Android SDK API 36、JDK 21 与 .NET 10 Android CoreCLR 交叉编译 `arm64-v8a` 公开 SDK 和八个 APK。

- 图形分为 `gles3` 和 `vulkan`。前者用 `libGLESv3.so` 与 `libEGL.so`，后者用 `libvulkan.so`。Vulkan 准入失败时须明确拒绝，不能改跑 GLES3。
- 语言分为 `native` 和 `managed`。前者使用 C++ `NativeActivity`，不得打包 CoreCLR、Mono 或 `.dll`。后者使用 .NET 10 `net10.0-android` 和 CoreCLR，由 `MainActivity.cs` 加载同源 `Game.cs`。
- 构建分为 `development` 和 `shipping`。发行包须通过来源清单与本地路径隔离检查。上游运行时随包交付，一并检查。

## 离线自检

```powershell
python -B -m unittest discover -s tests/library/platform/android -p "test_*.py"
python -B tests/library/platform/android/run_backend_contracts.py --json
```

## 交叉编译 Android arm64 SDK 与 APK

### 仅有启动资源的工程

用 [single_content_fixture.py](../single_content_fixture.py) 生成单纹理工程。下面的 `$seed` 和 `$nativeProject` 为两个不同的仓外新目录，`$kit` 为用同版构建器导出的 Android 套件。

```powershell
python -B tests/library/platform/single_content_fixture.py --target android --profile development --language "$kit/sdk/language/share/NovaLanguage" --out $seed
New-Item -ItemType Directory $nativeProject
Copy-Item "$seed/project/project.h","$seed/project/project.cpp","tests/library/platform/android/single/native.cpp" $nativeProject
```

两次运行 `$kit/nova_platform.py build` 都传 `--base "$seed/p"` 和 `--base-pin (Get-Content "$seed/argv.txt")[2]`，省略两个备用版本参数。托管使用 `--language managed --project "$seed/project"`，原生使用 `--language native --project $nativeProject`。分别指定独立输出目录、套件摘要、工具链、开发档和后端。原生入口与托管游戏都经同版绘制协议提交一张居中纹理。

用下述验包命令核对 APK 中只有 `assets/p/` 的 `delivery.json`、`catalog.json` 与 `startup.pack` 三个游戏资源文件。常规工程可以为每个版本独立提供 `onDemand.pack`。打包时确定提取清单，缺失清单内的资源会使启动失败。双版本设备矩阵继续要求两套不同的资源，单包离线验证不覆盖换装与真机恢复。

### 标准矩阵

在独立仓外目录运行 [build_sdk.py](build_sdk.py) 安装 Android arm64 公开 SDK，随后使用 `tools/project_builder/nova_platform.py` 导出并构建目标 APK。每个应用单独保留回执、APK、部署归档和构建日志。

从构建清单取得 `$package` 和独立的 `$receiptPin`。前者是包含 `receipt.json` 和 `app/NovaGame.apk` 的目录，后者为该回执首读 SHA-256 的小写十六进制值。`$sdk`、`$ndk`、`$jdk` 分别为 Android SDK、NDK 和 JDK 根目录。

```powershell
python -B tests/library/platform/android/verify_apk.py `
  --package $package --pin $receiptPin `
  --ndk $ndk --android-sdk $sdk --java $jdk
```

[验包工具](verify_apk.py)同时收到 `--ndk` 与 `--android-sdk` 时调用工具链核对签名、包名、启动 Activity、最低 API、自有宿主的动态依赖及导出符号。单传一项或仅传 `--java` 会失败。核对退出码 0、`toolchain.signatureVerified=true` 和对应后端依赖。仅传回执与应用目录时，`toolchain` 为空，不能据 `PASSED_OFFLINE_ONLY` 推定已验签。重复 APK 条目、应用标识与输入不符、P/Q 交付摘要错位均须拒绝。

发行包另跑[原始隔离扫描](../../audit/check_shipping_isolation.py)。将 `$isolationOut` 指向包外新的输出文件。托管发行包还要运行下文的[程序集检查](#托管发行包的程序集检查)。

```powershell
python -B tests/library/audit/check_shipping_isolation.py `
  --target android --input "$package/app/NovaGame.apk" --out $isolationOut --quiet
```

验签只确认当前制品。扫描发现来源映射或本地路径时，保存报告并保留发行阻塞。检查八份构建的总结果时核对 `build-matrix-summary.json`，`android-matrix.json` 仅记录离线包身份，设备证据另行汇总。

> 离线构包与验包仅产出 `PASSED_OFFLINE_ONLY / deviceExecution=not_run`，不可代替物理 ARM64 真机实测与独立复核。

## ARM64 真机回归

安装前分别查询 `ro.kernel.qemu` 与 `ro.boot.qemu`。两次查询均须成功，允许空串或 `0`。报告保留采集器原有的九项设备资料。双启动、连续恢复及补充成本复核都检查设备号、厂商、硬件、机型、系统版本、API 等级、架构、系统指纹与显示尺寸。额外或冲突字段、带空白的设备号、模拟器标记及缺失版本均拒绝。旧报告未记录这两次属性查询的原文，离线检查无法还原当时结果。合成样本仅验证检查器。

本节沿用上面的安装目录、包目录和回执摘要。每个包单独运行并保留一份新的仓外输出目录 `$run`，不覆盖先前结果。只操作已获授权并独占预约的真机。确认目标应用未安装，屏幕已解锁。执行过程中保持设备连接，不在目标应用上进行其他操作。

下面是 Vulkan 1.1 基础档示例。变量 `$adb`、`$port`、`$serial` 指定已核对的 ADB 客户端、服务端口和物理设备。

```powershell
python -B tests/library/platform/android/run_device.py `
  --package $package --pin $receiptPin `
  --adb $adb --adb-port $port --serial $serial `
  --android-sdk $sdk --ndk $ndk --java $jdk `
  --expected-vulkan-tier 1.1 --timeout 50 --retry-confirmed-drop `
  --out "$run/report.json" --logcat-out "$run/raw.log"
```

每个后端都按两种语言、两种构建分别记录。同一个 Vulkan APK 的两档真机实测需绑定完全相同的 APK 与回执摘要。

| 目标 | 运行参数 | 准入条件 |
|---|---|---|
| GLES3 | 省略 `--expected-vulkan-tier` | GLES3 包，日志中无 Vulkan 协商 |
| Vulkan 基础档 | `--expected-vulkan-tier 1.1` | 物理设备 API 为 1.1.x，实际启用 1.1 的 `classic` 路径 |
| Vulkan 增强档 | `--expected-vulkan-tier 1.3` | 物理设备 API 至少为 1.3，实际启用完整的 `enhanced` 路径 |

加载器、实例和物理设备的版本分别核对。用 `auto` 诊断时，1.2 和更高版本设备上的 `classic` 不占用 1.1 真机档。[RFC-0017](../../../../docs/rfc/0017-android-vulkan-capabilities.md) 的 `modern` 仍为实验组合，不满足 1.3 增强档。

1. 首帧为红色 P。点按切换到绿色 Q，再验证活动中的按下与取消。若取消时已回到 P，须在旋转前点回 Q。转屏、切后台丢窗及重建后检查同一挂载和 Q 版本。
2. 在恢复后的窗口里重新点按。核对按下、抬起、游戏回执及稳定红色 P。首次进程释放后须通过对应后端的严格检查。另起进程的红色首帧只能证明冷启动，不能补证前一次触摸。
3. 默认不补发。首轮与恢复后的首次点按可各自用 `--retry-confirmed-drop`。必须在该次时间段内有明确的系统丢弃记录、应用日志没有推进、同一应用的前台窗口与焦点稳定，才允许补发一次。两个时段不能共用同一条丢弃记录。操作系统拒绝权限、命令退出码为零或缺少回执，都不足以触发补发。人工测试用 `--manual-input` 替换此选项，按提示操作。
4. 核对两次正常释放、临时包卸载和方向恢复，保留原始报告与日志的首次摘要。发生错误要保留首错、清理记录和未测项，不串用其他版本或其他轮次的记录。

## Vulkan 启动记录

检查完整的双启动日志，三次打开交换链分别对应初次启动、后台恢复和再次冷启动。每条 `NOVA_VULKAN` 必须与同一进程和线程紧随的 `NOVA_VK_CAPS` 对应。核对队列族、表面尺寸、交换链实际图像数、格式、色域、呈现模式、可用与启用扩展、未查询项、查询失败项和限制位。

下面复核 Vulkan 开发原生基础档。`$rawPin` 取本轮原始日志的独立摘要，`$buildId` 取与 APK 绑定的构建回执。增强档使用 `enhanced`，其余包按实际语言及构建调整。

```powershell
python -B tests/library/platform/android/verify_vulkan_caps.py `
  --log "$run/raw.log" --expected-sha256 $rawPin `
  --expected-policy classic --expected-profile development `
  --expected-language native --expected-build-id $buildId `
  --out "$run/caps.json"
```

## 八个包的十二项实机复核

从独立冻结记录准备 `$matrix` 和 `$matrixPin`（构建矩阵文件及摘要）。`$packages` 中每个对象有 `directory` 和 `receiptPin` 两项，共八个。`$sessions` 中每个对象有 `report`、`reportPin`、`log` 和 `logPin` 四项，每项实测一条。缺测时省略该条。`$matrixOut` 选已有仓外目录里的新文件，不能写在包内。

```powershell
$cli = @('-B', 'tests/library/platform/android/check_device_matrix.py',
         '--matrix', $matrix, $matrixPin)
foreach ($app in $packages) {
    $cli += @('--app', $app.directory, $app.receiptPin)
}
foreach ($runItem in $sessions) {
    $cli += @('--run', $runItem.report, $runItem.reportPin,
              $runItem.log, $runItem.logPin)
}
$cli += @('--require-vulkan-caps', '--require-gles3-context', '--out', $matrixOut)
python @cli
```

退出码 0 表示十二项设备记录均通过，2 表示有效但缺测，1 表示输入或验证失败。保留 `notRunCells`、报告摘要与退出码，交给独立复核人。设备矩阵只验证设备证据。签名、部署内容及发行隔离仍须分别核对。

GLES3 包每次成功打开 EGL 窗口时由 `NovaGraphics` 输出一条 `NOVA_GLES3`。保留 logcat 的 `threadtime` 格式。检查器将 GL_VENDOR、GL_RENDERER、GL_VERSION 的十六进制原文解码到 `gles3Context`，核对进程、线程、窗口尺寸和 `NOVA_ANDROID` 状态中的设备与显示目标代数。GL 驱动字符串与数值型厂商和设备 ID 分列，不把未知的 `0x0` 换成估算值。复核单次完整启动及恢复时使用 `python -B tests/library/platform/android/verify_gles3_log.py --log $firstLaunch --require-gles3-context`。

旧包没有该记录，回放旧日志可省略 `--require-gles3-context`，矩阵相应标记 `contextVerified=false`。存在部分记录时仍核验所有打开和恢复，缺失、错代、软件渲染器或混入 Vulkan 均报错。设备采集仍须独立复核。

成功的 `device_run.v1` 报告和采集记录须对应同版采集器的字段及类型。保留失败报告的原貌，不能将失败诊断混入成功样本。启用丢弃重试检查时，首轮和恢复后都须有独立的判定对象，即使当次未补发也要保留依据。未启用时两处均保留空对象。变更采集格式时同步更新核验器及反例。

[连续五轮恢复复核](repeat/README.md)另行检查单次启动、同进程失窗前后的挂载及像素、恢复触摸和退出。它读取单独的补充报告，不能填入上面的双启动矩阵，不能替代 Vulkan 增强档、长期稳定性或发行验收。

## 托管发行包的程序集检查

[构建矩阵](build_matrix.py)保留发行包的原始隔离扫描，另对每个托管发行包解开程序集存储并核对 CodeView 等路径。压缩条目内的路径可能被原始字节扫描遗漏。两种结果分别报告，同一条路径不重复计数。

```powershell
python -B tests/library/platform/android/check_assembly_store.py --package $package --pin $receiptPin
```

该命令将结构化结果写到标准输出。须核对包摘要、档位与实际发现，保留退出码。错误输入、缺失检查或命中隔离问题均不得登记为发行通过。

## 补充成本与运行时来源

[成本记录复算](cost/README.md)按独立固定的包和实测记录核对冷启、恢复、内存、面板模式与目标图层呈现间隔。两个时间窗分开统计。不同尺寸或显示模式下的样本不可直接推算语言差异或 GPU 帧耗。

[运行时来源核对](runtime_provenance/README.md)面向托管应用。保留工作负载、实际运行库及程序集变换前后各阶段的来源证据。来源一致不能免除签名、路径隔离、实测或对应的独立复核。

## Windows 中文工具与构建路径

传入原始 NDK r28c 根目录即可。Windows 上若目录含非 ASCII 字符，构建器在临时目录建立本轮专用入口，避免 CMake 解析 NDK 链接器路径时崩溃。禁止建立符号链接的主机将完整复制 NDK，须预留相应空间。配置、编译与安装共用该入口，结束或失败后回收临时树。原始 NDK、APK 和用户指定的输出目录保留。

托管包在独立工作目录生成项目、编译和发布。归档保留实际交付文件和 R2R 证据供离线复核。静态验包需分别检查两种后端的签名、ELF、链接图和运行库来源，不能在 GLES3 与 Vulkan 之间互换托管来源清单。详见[发行包复核](../../audit/WEB_PACKAGE_REPLAY.md)。
