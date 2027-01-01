# 用同一份 Windows SDK 独立开发、调试和交付游戏

[游戏工程](../../games/README.md) · [随包手册](../../sdk/packaging/GUIDE.md) · [首件操作卡](../../specs/012-game/contracts/first-run.md) · [原作基线](../../specs/012-game/evidence/TASK-012-01.md) · [安装记录](../../specs/012-game/evidence/TASK-012-02.md) · [首件进度](../../specs/012-game/evidence/TASK-012-04.md)

**本机覆盖**　[原作、试改与故障复验](../../specs/012-game/evidence/TASK-012-04.md)已跑到恢复件的真实点击和画面，保留异机离线复验。这里说明完整玩家包的开发与交付。制作可编辑的 C# 声明工程或场景核验包，见[创作工具指南](PLAY_AUTHORING.md)。

**游戏开发者只需一份 NovaSDK 和自己的工程。** 在已准备外部工具的 Windows x64 电脑，把两个目录并排解压，从 SDK 的 `README.md` 开始。引擎团队制作安装物时才需要本仓库。S1 适用于 Windows x64、D3D12 和 C#。其他平台、项目类型生成和内容编辑按[实施计划](../../specs/012-game/plan.md)分开验证。

## 1. 游戏团队怎样接手

按[随包手册](../../sdk/packaging/GUIDE.md)准备 x64 开发者 PowerShell、MSVC、Windows SDK 含 DXC、CMake、Ninja、Python 3.11+、.NET SDK 10.0.405。调试另用 netcoredbg 3.2.0-1092。全程只调用解压目录中的 `nova.py`。先从提供方取得安装清单摘要，单独复核接到的 ZIP。

~~~powershell
$nova = (Resolve-Path -LiteralPath './NovaSDK/nova.py').Path
$pin = (Read-Host 'sdk.json 的 SHA-256').Trim().ToLowerInvariant()
python -B $nova doctor --pin $pin
if ($LASTEXITCODE) { throw '请核对安装版本和缺件' }
$project = (Resolve-Path -LiteralPath './Starfall').Path
python -B $nova inspect --project $project
if ($LASTEXITCODE) { throw '请检查工程根、清单和源码' }
~~~

星港单独改用 `./Starport`。只有一款时在手册中把 `$games` 设为只含该工程名的数组。试改源码包的目录带 `-Trial`，已含新增脚本，按它的 README 选择目录和第 10 行断点，跳过创建试改的循环。每个输出用仓外新目录，保留原工程和上一次可用包。

| 接手动作 | 安装命令 | 应核对的结果 |
| --- | --- | --- |
| 检查版本或从空目录起步 | `doctor`、`new`、`inspect` | 同版安装和一个工程根。应用名、方向、入口及递归的 C# 源文件可查 |
| 用 IDE 或 Agent 开发 | `workspace`、`build --profile development` | 工作区、MSBuild、实际编译包含同一组业务源。编辑工程里的 `Scripts/`，保留开发输出和 PDB |
| 核对真实断点和输入 | `verify`、`debug`、`run` | 看 `debug.json` 的命中行与栈顶。调试自动继续、关闭。随后另开试玩窗口。路径含非 ASCII 字符时，准备一个已存在、可写的 ASCII 临时目录 |
| 独立交付 | `build --profile shipping`、`verify`、`export`、`verify` | 交付每款的 `app/`、`licenses/`、`receipt.json`，把构建回执摘要另交给复核者 |

`doctor --pin` 使用 `sdk.json` 的摘要。`verify`、`debug`、`run` 和 `export` 的 `--pin` 使用本次 `build` 返回的 `result.receipt`。同一源码在不同目录重建可能产生不同的符号、链接时间和回执，保留每轮自己的输出。命令失败先保留 JSON 的 `stage` 和 `error`，再按原始错误修复。不要用上一次的 DLL 或回执补齐。

## 2. 引擎团队怎样出一份安装物

在仓库根执行。使用第 1 节的环境，确认 `dotnet --version` 为 10.0.405，含运行时 10.0.16 和对应的 Windows x64 host pack。系统临时目录须在仓外。先构建桌面库，再导出平台构建工具，最后由[打包器](../../sdk/packaging/package_windows.py)收齐可搬迁的安装目录。整套流程每版 SDK 执行一次。

~~~powershell
$ErrorActionPreference = 'Stop'
$dotnet = (Get-Command dotnet.exe).Source
$hostfxr = Join-Path (Split-Path $dotnet) 'packs/Microsoft.NETCore.App.Host.win-x64/10.0.16/runtimes/win-x64/native'
$r = Join-Path ([IO.Path]::GetTempPath()) ('S1-' + [guid]::NewGuid().ToString('N').Substring(0,8))
New-Item -ItemType Directory -Path $r | Out-Null
$raw = python -B tools/project_builder/build_desktop_sdk.py --target windows --hostfxr $hostfxr --jobs 4 --out "$r/desktop"
if ($LASTEXITCODE) { throw '检查桌面库的 logs 和 commands.jsonl' }
$desktop = $raw | ConvertFrom-Json
$raw = python -I -B -S -X utf8 tools/project_builder/nova_platform.py export --target windows --sdk "$r/desktop/sdk" --sdk-pin $desktop.sdk --out "$r/kit"
if ($LASTEXITCODE) { throw $raw }
$platform = $raw | ConvertFrom-Json
$sdk = "$r/NovaSDK"
$raw = python -I -B -S -X utf8 sdk/packaging/package_windows.py --kit "$r/kit" --kit-pin $platform.kit --out $sdk --jobs 3
if ($LASTEXITCODE) { throw $raw }
$pin = ($raw | ConvertFrom-Json).result.installPin
python -I -B -S -X utf8 "$sdk/nova.py" doctor --pin $pin
if ($LASTEXITCODE) { throw '安装校验未通过' }
$r
$pin
~~~

- 分别打包 `NovaSDK/` 和所需游戏目录，各自保留顶层目录。不要把平台构建中间件、游戏、验收工具或调试器混装。把安装清单摘要与 ZIP 摘要分别发给接收者。
- 输出目录及临时目录的父级避免放置 `sdk.json`、`kit.json`、`receipt.json`、`nova.project.json`。这些文件标识受保护的输入。重定向命令日志可用 `platform-output.json` 等其他文件名。
- 同版 SDK 也提供[原生应用入口](../../sdk/packaging/native/README.md)。只消费 Runtime、Resources、Direct 的 C++ 应用自行管理循环。仅原生路径可以移除托管运行时。

## 3. 在仓外分开重做两款开发流程

以下是维护人员的回归命令，沿用第 2 节的变量。独立接收者只按随包手册操作。自动化回归用 [trial.py](../../tests/play/first/trial.py) 生成严格只改两处业务源的副本。不要将额外改过 README 的打包副本传给严格差异检查。

~~~powershell
foreach ($name in 'Starfall','Starport') {
    Copy-Item -LiteralPath "games/$name" -Destination "$r/$name" -Recurse
    python -I -B -S -X utf8 tests/play/first/trial.py --project "$r/$name" --out "$r/$name-Trial"
    if ($LASTEXITCODE) { throw "$name 试改失败" }
    python -I -B -S -X utf8 tests/play/first/receive.py --sdk $sdk --sdk-pin $pin --project "$r/$name" --trial "$r/$name-Trial" --dotnet $dotnet --out "$r/$name-check"
    if ($LASTEXITCODE) { throw "$name 接收失败，保留 run.json 和分步输出" }
}
~~~

[接收器](../../tests/play/first/receive.py)按单项目执行，从独立工作区到开发构建、试改、移走文件产生 CS0103、恢复、发行、导出和复验。默认不启动游戏。需要实测时另取新输出目录，加 `--debugger` 与 netcoredbg 的完整路径，会打开三次调试窗口。查原作第 13 行、试改和恢复版第 10 行。保留 `run.json`、每步的退出码与原始输出。仓内全量测试如下。

~~~powershell
$env:NovaLanguageDir = "$sdk/kit/sdk/language/share/NovaLanguage"
foreach ($dir in 'kit','kit/native','first','acceptance','acceptance/origins','acceptance/starfall','acceptance/starport') {
    python -I -B -S -X utf8 -m unittest discover -s "tests/play/$dir" -p "test_*.py"
    if ($LASTEXITCODE) { throw $dir }
}
~~~

[安装故障复测](../../tests/play/kit/check_failures.py)中的 `--dev` 是第一款的开发包，`--ship` 是第二款的发行包。以下从两份接收报告取值，两个方向各测一次。最后一条[原生检查](../../tests/play/kit/native/run.py)可在已登记 GPU 的实测时段加 `--gpu`，分别核对完整、独立和恢复安装的帧。

~~~powershell
foreach ($a in 'Starfall','Starport') {
    $b = if ($a -eq 'Starfall') { 'Starport' } else { 'Starfall' }
    $dev = (Get-Content "$r/$a-check/run.json" -Raw -Encoding utf8 | ConvertFrom-Json).packages.original
    $ship = (Get-Content "$r/$b-check/run.json" -Raw -Encoding utf8 | ConvertFrom-Json).packages.shipping
    python -I -B -S -X utf8 tests/play/kit/check_failures.py --sdk $sdk --first "$r/$a-check/原作" --second "$r/$b-check/试改" --dotnet $dotnet --out "$r/$a-negative" --dev $dev.package --pin $dev.receipt --ship $ship.package --ship-pin $ship.receipt
    if ($LASTEXITCODE) { throw "$a 故障复测失败" }
}
python -I -B -S -X utf8 tests/play/kit/native/run.py --sdk $sdk --out "$r/native-check"
if ($LASTEXITCODE) { throw '原生消费失败' }
~~~

## 4. 分别核对原作、改版与离线交付

1. **冻结输入。** 独立核对[来源与授权](../../tests/play/acceptance/origins/README.md)、[星潮八波](../../tests/play/acceptance/starfall/README.md)与[星港五种尺寸](../../tests/play/acceptance/starport/README.md)。实测时留出未锁屏且无遮挡的 Windows 桌面，按协作流程独占使用。真实输入与画面分开存证。
2. **实际窗口。** 对每作的原作开发包与试改开发包分别调用 [play.py](../../tests/play/acceptance/play.py)，给 `--game Starfall` 或 `--game Starport`、`--package`、对应 `--pin`、`--variant original` 或 `--variant changed` 和新 `--out`。这是会控制本次游戏窗口的实测。星潮看标题珊瑚橙和暂停金色，星港看提升量改至屏高 18% 和落稳后残焰消散。完整路线按[玩法判据](../../specs/012-game/contracts/game.md)。
3. **只读复查。** 用 `python -I -B -S -X utf8 tests/play/acceptance/play.py --recheck <本轮目录>` 核对已有记录。用 [frames.py](../../tests/play/acceptance/frames.py) 的 `--run <本轮目录>` 核对原始画面，增加 `--reference <同款原作目录>` 比较保持不变的区域。保留首个失败和完整重测，真实操作与 CPU 绘制命令分别报告。
4. **异机。** S1 的 `Nova-Offline-S1.zip` 内有自带运行时的两份玩家包、许可、回执与独立复验说明。只试玩可单独解压对应玩家包，整目录保留并打开 `app/NovaGame.exe`。需 Windows x64、D3D12 功能级别至少 12_0 及匹配的 Visual C++ x64 运行库。自动化才用 Python 3.11+。运行 `python -I -B -S -X utf8 ./verify.py` 核对完整性、故障和恢复。加 `--play` 才会实际启动恢复后的两个玩家包并核对输入与画面。现场记录主机、网络、系统与显卡，脚本不切换网络。

新制品可从两份接收报告重新取值。下列命令只检验文件。在隔离机上复跑时，按 `first/offline.py`、`acceptance/{play,desktop,frames,evidence}.py` 摆放验收器。依次使用[操作记录](../../tests/play/acceptance/play.py)、[窗口控制](../../tests/play/acceptance/desktop.py)、[画面检查](../../tests/play/acceptance/frames.py)和[共用核验脚本](../../tests/library/platform/windows/evidence.py)。另取两份完整玩家包和正确的回执摘要，无需复制 SDK 或开发包。实机复验另设新目录并加 `--play`。

~~~powershell
$fall = (Get-Content "$r/Starfall-check/run.json" -Raw -Encoding utf8 | ConvertFrom-Json).packages.player
$port = (Get-Content "$r/Starport-check/run.json" -Raw -Encoding utf8 | ConvertFrom-Json).packages.player
python -I -B -S -X utf8 tests/play/first/offline.py --starfall $fall.package --starfall-pin $fall.receipt --starport $port.package --starport-pin $port.receipt --variant changed --out "$r/offline"
if ($LASTEXITCODE) { throw '请保留 offline.json 核查故障目录' }
~~~

[文件检查器](../../tests/play/first/offline.py)在副本操作，完整包保留。报告中的同机、交互和网络状态须分别核对，不能用文件成功或仅出现窗口推断交互通过。

用[制包工具](../../tests/play/first/bundle.py)将两份已导出的试改玩家包交给另一台机器，收件人按[复验说明](../../tests/play/first/OFFLINE.md)操作。命令会核对两个回执、安装来源与文件清单，生成包含两组独立程序和检查器的新 ZIP。将返回的 `result.sha256` 另行保存。压缩包中的 `verify.py` 已填入本轮两款回执。

~~~powershell
$raw = python -I -B -S -X utf8 tests/play/first/bundle.py --starfall $fall.package --starfall-pin $fall.receipt --starport $port.package --starport-pin $port.receipt --out "$r/transfer"
if ($LASTEXITCODE) { throw $raw }
($raw | ConvertFrom-Json).result
~~~

`verify.py --play` 检查每款自身的实机结果。要额外比较改版前后不应变化的区域，另保留原作记录，按第 3 步执行 `--reference`。本次随交付清单另存 `original/Nova-S1-Reference.zip`，含两份原作开发档的原始帧、输入、日志与对照方法。
