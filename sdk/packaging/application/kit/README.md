# 工程维护者如何制作一份应用 SDK

[正式工程边界](../../../../specs/012-game/contracts/application.md) · [宿主](../../../../hosts/windows/application/README.md) · [随包手册](GUIDE.md) · [构建和签发](../build/README.md) · [接收与反例](../../../../tests/play/flow/kit/README.md)

双档的同版安装单独使用 `application-sdk.json`。原有 Windows 构建工具保留在 `NovaSDK/`，场景与创作工具保留在 `RuntimeSDK/`，各自的清单与 API 不变。外层若写成 `sdk.json` 会违反内层场景工具的祖先目录规则。迁移时从一份新的安装根构建，两档均从该安装取得文件，不套用旧版构建回执。

## 固定输入

以下命令使用 Windows x64 和 Python 3.11+，在仓库根执行。准备外部安装和绝对路径。接收已有组件时，应从交付记录独立取得各项摘要。

| 变量 | 输入 |
| --- | --- |
| `$windows`、`$windowsPin` | [Windows SDK](../../../../docs/engineering/PLAY_SDK.md) 目录与 `sdk.json` 摘要 |
| `$managed`、`$managedPin` | [托管 SDK](../../../../tests/play/loop/install/README.md) 目录与 `runtime-sdk.json` 摘要。必须源自选定的 Windows SDK |
| `$native` | [双档原生安装](../../../../hosts/windows/application/native/README.md) 根。内含 `preview/NovaSurface.dll`、`preview/NovaDirectPreview.dll` 和 `pack/NovaSurface.dll` |
| `$effects` | `engine/vfx/library` 的 Release 安装文件 `bin/NovaEffects.dll` |
| `$dotnet` | .NET 10.0.405 SDK 中的 x64 `dotnet.exe`，同安装下需要 10.0.16 的宿主、框架和许可 |
| `$dest` | 仓外全新目录，不能位于项目、SDK、输入或旧构建内 |

[制作工具](issue.py)按生产构建器的发行清单选用本地 .NET 文件，检查 x64 与原生接口，收集双档组件。先用 `components` 获取待核定的 `componentPin` 和原生文件摘要。用本机自行构建的可信输入时，对照编译产物和安装目录再接受该值。该步骤不会签发业务，也不会把任意收到的文件变成可信输入。

~~~powershell
$kit = 'sdk/packaging/application/kit'
$parts = @('--native', $native, '--effects', $effects, '--dotnet', $dotnet)
python -I -B -S -X utf8 "$kit/issue.py" components @parts
if ($LASTEXITCODE) {throw 'component check failed'}
~~~

用核定的 `$componentPin` 生成安装。工具只从明确列出的项目模板、工具、宿主源码和开发桥取件。新增 `.cs` 需同步宿主清单。项目源码、测试工具、密钥和构建目录均不入包。玩家端收集部署文件时只取该档的 `native/pack/`、许可、私有运行时和本项目的构建产物。

~~~powershell
$inputs = @('--windows', $windows, '--windows-pin', $windowsPin,
            '--runtime', $managed, '--runtime-pin', $managedPin, '--component-pin', $componentPin)
$release = python -I -B -S -X utf8 "$kit/issue.py" issue @parts @inputs --out $dest | ConvertFrom-Json
if ($LASTEXITCODE -or -not $release.ok) {throw 'SDK assembly failed'}
$release | ConvertTo-Json
~~~

`issue.json` 记录安装摘要、文件数和归档摘要，`inputs.json` 记录仓库相对路径、组件和工具版本对应的摘要。再次执行时用全新输出并加 `--inputs-pin $release.inputsPin`，要求输入与上一次相同。归档固定排序、权限和时间，重建后逐项比较两份清单及 ZIP 的字节。若切换了压缩库或生成环境，仍须以实测比较结果为准。重新编译 DLL 后先验其真实摘要。

## 交付与接收

向使用者提供 `NovaApplicationSDK.zip`，另行交接归档摘要 `$zipPin` 与安装清单摘要 `$pin`。使用者按[随包手册](GUIDE.md)操作。独立复核人还可在本仓库用[接收器](install.py)核对原件和目录结构，直接将安装前缀放到全新路径 `$prefix`。该路径无需追加目录名。

~~~powershell
python -I -B -S -X utf8 "$kit/install.py" --archive $zip --archive-pin $zipPin --sdk-pin $pin --out $prefix
if ($LASTEXITCODE) {throw 'SDK installation failed'}
python -I -B -S -X utf8 "$kit/verify.py" --sdk $prefix --sdk-pin $pin
if ($LASTEXITCODE) {throw 'SDK verification failed'}
~~~

[校验器](verify.py)遍历实际目录，检查各级摘要、匹配的语言标识、两档各自的原生文件、运行时、许可与公开清单。执行此处的仓内校验不会加载待检安装内的脚本或 DLL。错误时保留原始输出，按[逐件故障与恢复](../../../../tests/play/flow/kit/README.md)复核。发布资格、两作业务和图形窗口需在实际程序中另验。
