# iOS 托管传输探针离线校验器（LBPORT-03）

对应 [LBPORT-03](../../../../specs/010-library/work.md)，遵循 [ADR-0031](../../../../docs/adr/0031-ios-metal-baseline.md) 与 [iOS Mac 交接手册](../../../../ci/library/ios/README.md)。共用跨端 `V04` 传输契约 [Transport.cs](../../../../probes/library_managed/shared/Transport.cs)、[nova_transport.cpp](../../../../probes/library_managed/shared/nova_transport.cpp) 与 [vectors.h](../../embed/contract/vectors.h)。

> **状态边界（`HOST CONTRACT ONLY / MAC-HANDOFF-REQUIRED`）**。工程与回执校验输出 `PASSED_OFFLINE_ONLY`。Windows 实跑输出 `PASSED_HOST_ONLY`。两者都保留 `macHandoffRequired=true`，签名和真机复核仍待完成。

## 离线自检

运行单元测试、负例篡改与还原验证。有 PowerShell 7 时，测试还会提取主树 [Program.cs](../../../../probes/library_managed/ios/Program.cs) 的实际 C# 回调，通过 Cdecl 函数指针依次派发错误序号和有效序号。缺少 `pwsh` 时此项跳过。该测试不加载 UIKit 或 iOS 原生库。

```powershell
python -B tests/library/managed/ios/test_probe.py -v
```

## Windows x64 生命周期实跑

在已配置 MSVC x64 和 Windows SDK 的开发者终端使用 Python 3.11+ 与 .NET 10 SDK。宿主项目跟随当前 SDK 主版本，复测基线时先用 `dotnet --version` 确认选中 10.x。每轮使用新的仓外输出目录。

```powershell
$run = Join-Path $env:TEMP ("nova-lb03-" + [guid]::NewGuid())
python -B tests/library/managed/ios/run_host.py --run $run
```

[run_host.py](run_host.py) 编译真实运行时、V04 与传输 DLL。[宿主项目](host/HostProbe.csproj) 单独定义 `NOVA_LB03_HOST`，由 [HostProbe.cs](host/HostProbe.cs) 驱动探针的共享生命周期，覆盖重复事件、正常恢复、占满 64 个实例后释放重试、未恢复即终止。每个进程退出前重新分配全部 64 个实例。查看 `commands.jsonl`、各场景日志和 `report.json` 中的摘要。宿主日志使用 `HOST` 前缀，脚本逐份确认设备回执校验器会拒绝它们。

## 探针源码与真机回执校验

使用 [check_probe.py](check_probe.py) 离线校验 `probes/library_managed/ios/` 工程契约。旧版 `nova.library.managed.ios.probe.v1` 回执仍可单独检查，仅覆盖一条 V04 和声明的生命周期字段。

```powershell
python -B tests/library/managed/ios/check_probe.py --probe-dir probes/library_managed/ios --json
python -B tests/library/managed/ios/check_probe.py --probe-dir probes/library_managed/ios --receipt <receipt.json> --pin <sha256> --out <report.json>
```

校验器强制执行以下门禁：

- **NativeAOT 静态基线**：`TargetFramework=net10.0-ios`、`RuntimeIdentifier=ios-arm64`（拒载 Simulator）、`SupportedOSPlatformVersion=15.0`、`PublishAot=true`、`UseInterpreter=false`、`PublishTrimmed=true`、`NativeReference` 仅允许 `Kind=Static`（零 `.dylib`/动态框架/动态代码生成）。
- **物理真机准入**：拒绝 Simulator、非 `arm64`、iOS `< 15.0`、Xcode `< 27.0` 及 `Apple2` 设备（如 `iPad5,1` / iPad mini 4）。
- **V04 64 位传输对等与旧回调拦截**：核对 `vectors=22`、`pointerBits=64`、`batchBytes=48`、`resultBytes=12`、`staleCallbacks=0`、`callbacks=1`、新旧实例代次分离及暂停恢复后 `staleCallbacksDelivered=0`。
- **路径与解析安全**：`.resolve()` 前执行符号链接/NTFS 重解析点检查、拒绝 Windows 盘符相对路径与 JSON 重复键/`NaN`/`Infinity`，`--out` 独占写入不覆盖既有文件。

## 从单次设备日志生成 v2 回执

按[真机采集步骤](../../../../probes/library_managed/ios/README.md)重新构建探针。将同一进程的完整控制台输出保存为仓外 UTF-8 文件 `device.log`，上限 16 MiB。允许时间戳前缀和其他系统消息。所有 `NOVA_LB03` 行必须属于同一应用 ID 和 PID，按序出现以下九条记录。

1. `create` 报告 .NET 10.0、Arm64 和 64 位指针。
2. 首轮 `V04 OK` 后为 `ready` 和对应的 `paused`。
3. 场景实际进入后台后，单独记录 `scene background`。只有失焦的旧八行记录不能证明这一步，须重新采集。v2 回执的字段保持不变，原始日志摘要覆盖这一行。
4. 恢复后的 `V04 OK` 和 `resumed` 记录第二轮向量与回调计数。
5. 在前台三指长按 1.5 秒。第二次 `paused` 对应恢复令牌，最后是 `destroyed`。任一 `FAIL`、缺行或多轮混录均须保留原始输入并另开一次采集。

在仓外 `metadata.json` 中只填 `build` 和 `device` 两个对象。字段来自同次签名构建和设备清单，须独立复核来源。下列占位值需替换。原始日志、元数据和回执含设备信息，仅在受控仓外目录保存。

```json
{
  "build": {
    "applicationId": "<实际签名包名>",
    "targetFramework": "net10.0-ios", "runtimeIdentifier": "ios-arm64",
    "supportedOSPlatformVersion": "15.0", "xcodeVersion": "<主.次版本>",
    "publishAot": true, "publishTrimmed": true, "useInterpreter": false, "staticOnly": true
  },
  "device": {
    "platform": "<iOS 或 iPadOS>", "architecture": "arm64", "osVersion": "<系统版本>",
    "modelIdentifier": "<型号标识>", "gpuFamily": "<Apple 家族>", "udid": "<实际设备标识>",
    "isPhysical": true, "isSimulator": false
  }
}
```

从仓库根执行以下命令，将 `$run` 设为采集目录。首次输出的 `receipt.receiptSha256` 由复核者从独立交接记录取得，作为第二次调用的 `$pin`。两次均只写入新文件。

```powershell
$check = 'tests/library/managed/ios/check_probe.py'
python -B $check --metadata "$run/metadata.json" --device-log "$run/device.log" --emit-receipt "$run/receipt.json" --json
python -B $check --receipt "$run/receipt.json" --pin $pin --device-log "$run/device.log" --out "$run/review.json" --json
```

`nova.library.managed.ios.probe.v2` 将首轮写入 `transport`，恢复轮写入 `capture.resumedTransport`，并保存进程号和原始日志字节的 SHA-256。两轮各自开关两个实例，控制器另开两个实例，六个令牌必须互异。复核时重新解析日志并逐字段比对。旧日志缺少实测重放次数，无法生成 v2。离线一致性检查不证明签名、设备真实性或实际执行。
