# Windows x64 集成作业

对应 [LBSHIP-01](../../../specs/010-library/work.md)。使用已通过的 LBPORT-01 和 06、10、12 输入。四组作业均从[外部工程说明](../../../tests/library/platform/README.md)的独立安装和内容清单开始。作业产物、临时文件及证据放在仓外，每次使用新目录。

## 编译和验包

在 VS 2022 x64 原生工具命令环境中提供 MSVC、Windows SDK、CMake、Ninja 和 Python 3.11+。记录实际 `cl`、`link`、`dumpbin`、CMake 和 Ninja 解析路径与版本。主机需要 x64 VC 运行库和 D3D12 硬件。托管构建提供 .NET 10 x64 SDK 及相同补丁号的框架和 hostfxr，保留其许可证与第三方声明。原生组不需要 dotnet。

```powershell
$target = 'windows'
$toolArgs = @()
if ($language -eq 'managed') {
    $toolArgs += @('--dotnet', $dotnetExe)
}
```

依次使用 `development`、`shipping`，每档各跑 `native` 和 `managed`。检查工具返回值及签收方单独冻结的摘要。`work/native/packages.txt` 应指向本次 SDK。核对链接映射、DLL 导入和导出，与实跑时的进程模块比较。C# 使用包内 CoreCLR JIT。工程引用的游戏入口需通过 Cdecl 签名编译。运行时须在装载前检查 Game.dll 和两份配置的身份。

## 在交互式桌面验证

在更换机器或目录后复查原始记录时，使用[迁移回读步骤](../../../tests/library/platform/windows/README.md)，同时提供采集时包路径、回执摘要和报告摘要。原始记录保持只读。重新采集使用新目录。

按[运行规程](../../../tests/library/platform/windows/README.md)对四组逐一执行真实窗口和离线重放。每次实跑先独占实际 GPU 和桌面，托管执行另需 Windows-CoreCLR 时段。只给本次启动的窗口投递消息。窗口被遮挡、前台丢失、设备或进程不符时保留现场，重新分配时段。单独做半透明诊断。另用两个托管包在独立目录检查缺失和错配的托管输入。

```powershell
python -B tests/library/platform/windows/check_loader.py --package $package --pin $pin --out $loaderEvidence
if ($LASTEXITCODE -ne 0) { throw '加载失败用例未通过' }
```

分别记录 SDK 调用、批量项、复制、分配、计时、回调结算、输入到可见像素、表面代次与退出清理。部署目录只保留运行文件。开发和发行的观察接口与来源映射分开检查。不得把一次冷进程启动当作系统缓存为空，也不能把窗口缩放当作物理设备更换。独立复验按相同摘要另启进程并留存原始记录。

## 托管异常与恢复

保留标准托管开发包 `$package` 及其 `$pin`。从同一份工程创建一个只在第二帧抛异常的诊断工程。使用同一套安装、内容和工具参数重新编译。以下命令中的各个输出必须是不同的新目录。

```powershell
$exception = 'tests/library/platform/windows/check_exception.py'
python -B $exception prepare --project $game --out $faultProject
if ($LASTEXITCODE -ne 0) { throw '准备异常样本失败' }
$built = python -B $driver build --kit-pin $kitPin --profile development --language managed --project $faultProject --base $a --base-pin $aPin --alternate $b --alternate-pin $bPin --out $fault --jobs 2 @toolArgs
if ($LASTEXITCODE -ne 0) { throw '构建异常样本失败' }
$faultPin = ($built | ConvertFrom-Json).receipt
$diagnostic = @('--package', $package, '--pin', $pin, '--fault', $fault, '--fault-pin', $faultPin, '--out', $evidence)
python -B $exception run @diagnostic
if ($LASTEXITCODE -ne 0) { throw '异常清理验证失败' }
```

封存标准输出、错误输出与 `report.json`，由复核方使用留存的报告摘要执行 `python -B $exception replay @diagnostic --report-pin $reportPin`。核对第一帧成功、第二帧中断、未提交、回调结算、实例释放和预期退出码。另用原标准包执行完整交互验证恢复，保留自己的运行号。
