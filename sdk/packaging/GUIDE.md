# Nova SDK · 用 C# 在 Windows 上开发和交付游戏

用同一份 SDK 分别打开《星潮》和《星港》，在原作入口停一次，再给每款游戏加一份能改变画面的 C# 脚本。最后会得到两个可以分别复制到离线电脑的玩家包。只拿到一款游戏时，把下文的 `$games` 改成仅含它的数组即可。

从空白工程开始见第 2 节。要用 C++ 自己驱动窗口和循环，另开终端按[原生接入说明](native/README.md)操作。

## 1. 解压和校验

在本地新建一个可写目录，把 SDK 压缩包和单独取得的游戏工程包解压到这里。打开该目录，应能并排看见以下三项。游戏不内置在 SDK 中。

~~~text
NovaSDK/     nova.py、sdk.json、本说明、kit/、tools/、native/ 等
Starfall/    nova.project.json、Starfall.csproj、Scripts/、Assets/
Starport/    nova.project.json、Starport.csproj、Scripts/、Assets/
~~~

- **开发机**使用 Windows x64，安装 MSVC x64 C++ 工具、Windows SDK 含 DXC、CMake、Ninja、Python 3.11 或更高版本和 .NET x64 SDK 10.0.405。可采用 MSVC 14.52、Windows SDK 10.0.26100.0、CMake 4.5.2、Ninja 1.13.2。保留 .NET 安装自带的 Microsoft.NETCore.App 10.0.16 和 hostfxr。
- **调试**另从 [Samsung 官方发布页](https://github.com/Samsung/netcoredbg/releases/tag/3.2.0-1092)取得 netcoredbg 3.2.0-1092 的 Windows x64 包，完整解压。将其可执行文件所在目录加入本次终端的 PATH，或直接把下文的 `$debugger` 设为 `netcoredbg.exe` 的绝对路径。
- **运行和试玩**需要 Windows x64 桌面、支持 Direct3D 12 功能级别 12_0 的显卡和驱动、与构建工具匹配的 Microsoft Visual C++ x64 运行库。玩家机只需这些运行条件和完整玩家包。

打开已加载 **x64 MSVC** 环境的开发者 PowerShell，进入上述三个目录的公共父目录。以下各节在同一终端按顺序执行。先从 SDK 提供方取得这版 `sdk.json` 的 SHA-256。它与压缩包摘要、游戏构建回执各有用途。

~~~powershell
$ErrorActionPreference = 'Stop'
$env:DOTNET_NOLOGO = '1'
$root = (Get-Location).Path
$sdk = Join-Path $root 'NovaSDK'
$nova = Join-Path $sdk 'nova.py'
$games = @('Starfall', 'Starport')
$sdkPin = (Read-Host '粘贴提供方给出的 sdk.json SHA-256').Trim().ToLowerInvariant()
if ((Get-FileHash -Algorithm SHA256 -LiteralPath "$sdk/sdk.json").Hash -ne $sdkPin) {
    throw '请核对 SDK 版本及摘要，重新解压到空目录'
}
python -B $nova doctor --pin $sdkPin
if ($LASTEXITCODE) { throw '请按 doctor 报告检查安装文件' }
~~~

确认 `ok` 为 `true`。再检查外部工具。若 `dotnet --version` 选中了别的 SDK，改用独立安装的 10.0.405 的 `dotnet.exe`。

~~~powershell
Get-Command cl.exe,link.exe,dumpbin.exe,cmake.exe,ninja.exe,dxc.exe
python --version
$dotnet = (Get-Command dotnet.exe).Source
$debugger = (Get-Command netcoredbg.exe).Source
& $dotnet --version
& $dotnet --list-runtimes
~~~

## 2. 为这一轮准备独立目录

每次 `--out` 都给一个尚不存在的目录，放在 SDK、工程和工具之外。临时文件和输出位置的各级父目录都不能含 `sdk.json`、`kit.json`、`receipt.json` 或 `nova.project.json`。

SDK、工程、调试器和输出路径都可含中文与空格。调试器或应用路径含非 ASCII 字符时，`debug` 会临时复制并核对文件。此时请让 `TEMP`、`TMP` 或 `TMPDIR` 至少有一个指向已存在、可写的纯 ASCII 目录，也可以让 `debug --out` 的直接父目录满足这个条件。

下面两个函数只在本次终端生效。`Invoke-NovaSdk` 运行 `python -B $nova`，失败时显示原始错误，成功时直接返回 JSON 的 `result`。例如 `$build.receipt` 就是 `result.receipt`。

~~~powershell
$work = Join-Path $root ("游戏 工作 " + [guid]::NewGuid().ToString('N').Substring(0,8))
New-Item -ItemType Directory -Path $work | Out-Null
$work
function New-NovaOutputPath([string]$label) {
    Join-Path $work ($label + '-' + [guid]::NewGuid().ToString('N').Substring(0,8))
}
function Invoke-NovaSdk {
    $json = python -B $nova @args
    if ($LASTEXITCODE) { throw ($json -join "`n") }
    ($json | ConvertFrom-Json).result
}
~~~

**可选**　想写自己的游戏时，用 `new` 创建独立工程。`MyGame` 是工程名，可以换成自己的英文名。定义下一节的函数后，运行 `Invoke-NovaPreview $new 'Scripts/Game.cs:13'`，点击画面切换配色，再从 `Scripts/Game.cs` 开始修改。体验两款原作可直接跳到第 3 节。

~~~powershell
$new = New-NovaOutputPath 'MyGame'
Invoke-NovaSdk new --name MyGame --out $new
Invoke-NovaSdk inspect --project $new
~~~

## 3. 命中原作入口断点，试玩第一局

下列函数接受一个工程目录和一个相对工程根的断点。它依次列出输入，生成独立的 VS Code 工作区，构建开发包，核对回执，命中一次断点，再启动供你操作的窗口。先执行这段定义。

~~~powershell
function Invoke-NovaPreview([string]$project, [string]$point) {
    $info = Invoke-NovaSdk inspect --project $project
    $info | Format-List namespace,project,orientation,entry
    $info.sources
    $ideDir = New-NovaOutputPath 'ide'
    $ide = Invoke-NovaSdk workspace --project $project --out $ideDir --dotnet $dotnet --debugger $debugger
    $ide.workspace
    $ide.languageDir
    $items = & $dotnet msbuild $ide.csproj -nologo -getItem:Compile -getProperty:NovaLanguageDir
    if ($LASTEXITCODE) { throw ($items -join "`n") }
    (($items -join "`n") | ConvertFrom-Json).Items.Compile.FullPath

    $out = New-NovaOutputPath 'dev'
    $build = Invoke-NovaSdk build --project $project --profile development --out $out --dotnet $dotnet --jobs 2
    $package = $build.package
    $pin = $build.receipt
    Invoke-NovaSdk verify --package $package --pin $pin | Format-List package,profile,receipt
    $trace = New-NovaOutputPath 'debug'
    $hit = Invoke-NovaSdk debug --project $project --package $package --pin $pin `
        --debugger $debugger --breakpoint $point --out $trace
    $hit | Format-List source,line,reason,continued,exitCode
    "$trace/debug.json"
    Invoke-NovaSdk run --package $package --pin $pin
}
~~~

复制两款原作，逐款运行。`debug` 命中 `Scripts/Game.cs` 第 13 行的 `GameHost.Bind` 后会自动继续并关闭调试窗口。查看 `debug.json` 中的 `reason = breakpoint`、`breakpoint.verified = true` 和 `stackTrace[0]` 的源码位置。随后 `run` 打开的窗口才用于试玩。**玩完关闭窗口，命令才会返回并处理下一款。**

~~~powershell
$originals = @{}
foreach ($name in $games) {
    $project = New-NovaOutputPath "$name 原作"
    Copy-Item -LiteralPath "$root/$name" -Destination $project -Recurse
    $originals[$name] = $project
    Invoke-NovaPreview $project 'Scripts/Game.cs:13'
}
~~~

| 工程 | 操作和观察 |
| --- | --- |
| 《星潮》Starfall，横屏 | 记下标题面板下方的薄荷色横线和两侧星光。点 LAUNCH，飞船自动射击。点左右半屏换道，点右上角暂停，再继续。暂停页强调色应为金色。每 3 秒一波，从左开始左右交替共 8 波，存活 25 秒且至少收集 6 颗水晶就赢。结算后点 PLAY AGAIN，确认恢复护盾、三条命和零水晶。 |
| 《星港》Starport，竖屏 | 点左侧按钮切换中文，点右侧“升空”。火箭中心从距画面顶端约 51% 升至约 31%，保持悬浮并持续喷焰。空中切回英文，点 LAND。右键先变为 LAUNCH，等火箭真正回到地面、残余粒子消散后再升空。 |

**在 IDE 里核对。** 从同一开发者终端启动 VS Code，打开输出的 `.code-workspace`，编辑 `Scripts` 下的工程源文件。在“运行任务”中用 `Nova: Inspect`、`Nova: Check C#`、`Nova: Build development` 和 `Nova: Debug breakpoint`。构建时输入新输出路径，调试时输入同次构建的 `package`、`receipt` 和断点。工作区生成时 `--debugger` 可省略，调试任务会再询问路径。对照函数打印的 MSBuild 编译列表，语言目录应指向本安装的 `kit/sdk/language/share/NovaLanguage`。

## 4. 新增一份实际执行的 C# 文件

只在新副本上试改。两款都新增 `Scripts/Features/TrialChange.cs`，第 10 行是返回语句。`Scripts/**/*.cs` 已由工程递归收集，无需修改 `.csproj`。下面的函数把表中一处调用和新增文件一起写到副本，原作仍可随时运行。

| 副本 | 唯一修改的原有调用 | 预期变化 |
| --- | --- | --- |
| Starfall | `Scripts/Hud.cs` 第 36 行，仅将 `Screen.Title` 分支中的 `Mint` 换成 `TrialChange.TitleAccent()` | 标题横线和星光变为珊瑚橙 `0xff7a45ffu`，暂停仍是金色 |
| Starport | `Scripts/Game.cs` 第 46 行，将 `h * .2f * lift` 换成 `h * TrialChange.LiftRatio() * lift` | 完全升空的提升量从屏高的 20% 变为 18%，中心约在 33% 处。地面仍约 51%，上下悬浮保留 |

~~~powershell
function New-NovaTrial([string]$name) {
    $project = New-NovaOutputPath "$name 试改"
    Copy-Item -LiteralPath $originals[$name] -Destination $project -Recurse
    if ($name -eq 'Starfall') {
        $caller = "$project/Scripts/Hud.cs"
        $before = 'Screen.Title   => (7u, 8u, Mint),'
        $after = 'Screen.Title   => (7u, 8u, TrialChange.TitleAccent()),'
        $method = 'uint TitleAccent()'
        $value = '0xff7a45ffu'
    } else {
        $caller = "$project/Scripts/Game.cs"
        $before = 'h * .2f * lift'
        $after = 'h * TrialChange.LiftRatio() * lift'
        $method = 'float LiftRatio()'
        $value = '.18f'
    }
    $source = [IO.File]::ReadAllText($caller)
    if ($source.IndexOf($before) -lt 0 -or $source.IndexOf($before) -ne $source.LastIndexOf($before)) {
        throw "请对照原作检查 $caller"
    }
    $body = @"
using System.Runtime.CompilerServices;

namespace Desktop;

internal static class TrialChange
{
    [MethodImpl(MethodImplOptions.NoInlining)]
    internal static $method
    {
        return $value;
    }
}
"@
    $eol = [regex]::Match($source, '\r?\n').Value
    $utf8 = [Text.UTF8Encoding]::new($false)
    $folder = "$project/Scripts/Features"
    New-Item -ItemType Directory -Path $folder | Out-Null
    [IO.File]::WriteAllText("$folder/TrialChange.cs", ($body -replace '\r?\n', $eol) + $eol, $utf8)
    [IO.File]::WriteAllText($caller, $source.Replace($before, $after), $utf8)
    $project
}
~~~

执行下面一段。每款会打开两次试玩窗口。第一次先核对变更，关闭后保留调用，临时把新增文件移出工程。这个构建应退出 2 并报告 `CS0103`，指出调用处找不到 `TrialChange`。星潮可能还会连带报 `CS8131`。`finally` 会把文件移回去。随后用全新目录重建，再命中同一断点并复验画面。

~~~powershell
$trials = @{}
$point = 'Scripts/Features/TrialChange.cs:10'
foreach ($name in $games) {
    $project = New-NovaTrial $name
    $trials[$name] = $project
    Invoke-NovaPreview $project $point
    $file = "$project/Scripts/Features/TrialChange.cs"
    $backup = New-NovaOutputPath 'TrialChange-backup'
    $failed = New-NovaOutputPath 'missing'
    Move-Item -LiteralPath $file -Destination $backup
    try {
        $failure = python -B $nova build --project $project --profile development --out $failed --dotnet $dotnet
        $status = $LASTEXITCODE
        $failure
        if ($status -ne 2 -or $failure -notmatch 'CS0103') { throw "请检查 $failed 的编译错误" }
    } finally {
        Move-Item -LiteralPath $backup -Destination $file
    }
    Invoke-NovaPreview $project $point
}
~~~

检查 `inspect`、工作区和开发包 `src/project/Features/TrialChange.cs` 是否都包含新文件。只在工程源里改代码。以后改动后，执行 `Invoke-NovaPreview $trials['Starfall'] $point` 或换成 `Starport`，即可重新编译、调试和试玩。

## 5. 重新构建并分别交付

沿用同一份 SDK 和刚刚修复的工程，重新构建 `shipping`。每一次构建都有自己的 `receipt.json` 和 SHA-256。导出及复验都用该次构建返回的 `receipt`，不要在两款游戏或开发档和玩家档之间互换。

~~~powershell
python -B $nova doctor --pin $sdkPin
if ($LASTEXITCODE) { throw '请先恢复本次开发使用的 SDK' }
$players = @{}
foreach ($name in $games) {
    $project = $trials[$name]
    $out = New-NovaOutputPath "$name shipping"
    $build = Invoke-NovaSdk build --project $project --profile shipping --out $out --dotnet $dotnet --jobs 2
    $package = $build.package
    $pin = $build.receipt
    Invoke-NovaSdk verify --package $package --pin $pin
    $dest = New-NovaOutputPath "$name 玩家包"
    Invoke-NovaSdk export --package $package --pin $pin --out $dest
    $players[$name] = Invoke-NovaSdk verify --package $dest --pin $pin
    $players[$name] | Format-List package,profile,receipt
}
~~~

用 VS Code 时，依次选 `Nova: Build shipping` 和 `Nova: Export player`，输入本次 shipping 包目录、回执摘要和新导出路径。

只交付各自的 `$dest` 整个目录，顶层仅有 `app/`、`receipt.json` 和 `licenses/`。保留 `licenses/` 中的 `THIRD_PARTY_NOTICES.md` 和 `LICENSE-Godot.txt`。按游戏分别记录输出的 `package` 和 `receipt`，把摘要另行交给复核者。开发包、调试符号、工程源码与构建缓存都留在开发机。

在一台没有 SDK、源码、开发缓存和调试器的离线电脑上，分别进入每个玩家包根目录。核对该游戏的回执摘要后双击 `app/NovaGame.exe`，或在 PowerShell 执行下列命令。再次检查第 3 节的操作和第 4 节的两项画面变化。游戏自带所需的 .NET 运行时。

~~~powershell
$expected = (Read-Host '粘贴这个玩家包的 receipt 摘要').Trim()
if ((Get-FileHash -LiteralPath './receipt.json' -Algorithm SHA256).Hash -ne $expected) {
    throw '回执不匹配，请核对游戏与交付版本'
}
& './app/NovaGame.exe'
~~~

这里的文件摘要只核对回执本身。要复核整包文件，在开发机使用 `verify --package` 指向收到的包根目录，`--pin` 仍取原始构建回执摘要。若文件损坏或缺少 `app/Game.dll`，重新取得该游戏的完整包，不从另一款游戏补件。

## 6. 排错、搬迁和卸载

- 命令失败时保留 `stage`、`error.code` 和 `error.reason`。先查报告中的缺件、工程路径或编译位置。修改后换新输出目录。`--project` 指向含 `nova.project.json` 的单个工程根，`--package` 指向同时含 `receipt.json` 和 `app/` 的目录。
- 若断点未命中，检查工程、开发包和回执是否出自同一轮，行号是否为可执行语句。保留开发构建的整个输出目录，包括 `build.json`、`package/src/` 和 `package/app/Game.pdb`。改源后要重建。
- 更换安装位置时，整份移动 SDK，再用原来的 `sdk.json` 摘要运行 `doctor`。SDK、工程或工具移动后，重新生成工作区和开发包。
- 卸载时关闭游戏、调试和 IDE，移除单独解压的 `NovaSDK` 目录。保留自己的工程、玩家包和摘要。`$work` 中也有可编辑的试改副本，备份后再按需清理旧输出。单独安装的工具由各自的安装方式管理。
