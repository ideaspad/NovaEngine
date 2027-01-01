# 托管场景与可选表现库

在 Windows x64 使用 Python 3.11+、.NET SDK 10.0.405 和 .NET 10.0.16。整目录解压至空目录，保留原有 SDK 和工程。所有输出放到安装与工程之外的新目录。以下 PowerShell 示例从安装根目录运行。

## 检查安装，打开一份工程

先向交付方核对 `runtime-sdk.json` 的 SHA-256。已知安装摘要后，可在原仓库用 `sdk/packaging/runtime/install.py --verify <目录> --pin <摘要>` 离线核验安装。随包命令在可信安装上执行。

~~~powershell
$pin = (Read-Host '交付方提供的 runtime-sdk.json SHA-256').Trim().ToLowerInvariant()
$net = (Get-Command dotnet.exe).Source
$project = (Resolve-Path (Read-Host '带 nova.project.json 的工程')).Path
$key = Read-Host '带命名空间的场景键'
function Invoke-NovaRuntimeTool {
    $result = python -I -B -S -X utf8 @args
    if ($LASTEXITCODE) { throw ($result -join [Environment]::NewLine) }
    $result | ConvertFrom-Json
}
$sdk = Invoke-NovaRuntimeTool ./runtime.py --runtime-pin $pin doctor
$work = Invoke-NovaRuntimeTool ./Authoring/nova.py --install-pin $sdk.installPin open --project $project --dotnet $net --out ../Preview
Invoke-NovaRuntimeTool ./Authoring/nova.py --install-pin $sdk.installPin read --session $work.session --pin $work.pin --key $key --dotnet $net
~~~

`Authoring/` 可整体单独移动，编辑和导出见其 README。它的摘要是 `$sdk.installPin`。托管场景可直接引用 `Authoring/ProjectSDK/Nova.Language.dll` 和 `Nova.Scene.dll`。选择从源构建时导入 `share/NovaScene/Nova.Scene.props` 并引用同版语言库。一个应用只保留一份场景类型定义。

## 给当前会话编译表现库

~~~powershell
$libs = Invoke-NovaRuntimeTool ./runtime.py --runtime-pin $pin presentation --session $work.session --pin $work.pin --dotnet $net --out ../PreviewLibraries
Invoke-NovaRuntimeTool ./runtime.py --runtime-pin $pin check --session $work.session --pin $work.pin --libraries ../PreviewLibraries --libraries-pin $libs.librariesPin
~~~

每组表现库绑定这份会话的 `Nova.Assets.dll`、类型目录和构建档位。应用使用会话 `client/` 中的同一组类型及场景程序集。把表现库目录单独保留，向应用添加所需 DLL 引用。向封存的 `client/` 添加文件会使会话校验失败。修改 C# 后重新打开，重新编译配套库。导出后为发行会话单独构建。

~~~powershell
$packed = Invoke-NovaRuntimeTool ./Authoring/nova.py --install-pin $sdk.installPin export --project $work.project --dotnet $net --out ../Packed
$ship = Invoke-NovaRuntimeTool ./runtime.py --runtime-pin $pin presentation --session $packed.session --pin $packed.pin --dotnet $net --out ../PackedLibraries
Invoke-NovaRuntimeTool ./runtime.py --runtime-pin $pin check --session $packed.session --pin $packed.pin --libraries ../PackedLibraries --libraries-pin $ship.librariesPin
~~~

## 引用与部署

| 托管库 | 同版托管依赖 | 可选源码包 | 调用相应原生操作时另需 |
| --- | --- | --- | --- |
| Nova.Ui | Nova.Assets | NovaUi 与 NovaUiControls 两份 props 导入同一程序集 | NovaUiBinding.dll，控件操作需要 NOVA_UI_CONTROLS |
| Nova.Effects | Nova.Assets | NovaEffects | NovaEffects.dll |
| Nova.Composition | Nova.Ui 与 Nova.Effects | NovaComposition | 光栅化字形需要 NovaGlyphs.dll 及对应字体 |

源码包均在 `share/`。安装只含托管场景、创作工具和可选表现源码。表现库命令离线编译三个托管程序集，原生桥、字体、窗口、绘制宿主及游戏资源由应用配套部署。场景检查程序可独立读包，不提供游戏窗口。
