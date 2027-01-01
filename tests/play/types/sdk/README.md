# 项目类型 SDK 的复建与交接

维护者从同版 Windows 安装物制作 [PLTYPE-02、03](../../../../specs/012-game/work.md) 的独立开发包。接收者拿到完整开发包和一份结构化项目后，可单独生成项目声明、绑定、工厂、匹配的读取库和内容包。双游戏的窗口、交互和完整玩家程序另验。

## 制作

在仓库根使用 Python 3.11+ 和 .NET SDK 10.0.405。先按 [S1 制作指南](../../../../docs/engineering/PLAY_SDK.md) 准备 NovaSDK。从提供者单独取得 S1 的 sdk.json 摘要。每次指定仓外新目录。

~~~powershell
$s1 = (Resolve-Path -LiteralPath '../NovaSDK').Path
$net = (Get-Command dotnet.exe).Source
$sourcePin = (Read-Host 'S1 sdk.json SHA-256').Trim().ToLowerInvariant()
$work = Join-Path ([IO.Path]::GetTempPath()) ('PLTYPE-' + [guid]::NewGuid().ToString('N'))
$sdk = Join-Path $work '项目 SDK'
$raw = python -I -B -S -X utf8 tools/binding_generator/project_sdk.py --sdk $s1 --sdk-pin $sourcePin --dotnet $net --out $sdk
if ($LASTEXITCODE) { throw '核对 S1 清单、语言源与本机 SDK 版本' }
$pin = ($raw | ConvertFrom-Json).installPin
$pin
~~~

[构建器](../../../../tools/binding_generator/project_sdk.py) 核对 S1 的完整清单，分别比对四份语言模板、两份按相同构建标识生成的源码、ABI 与清单。编译只取 S1 的六份语言源码与同版可选场景包。按安装边界收齐资源、场景适配、声明提取器和生成工具，在隔离临时目录编译，核对输入后一次发布。S1 保持原样。

把整个项目 SDK 目录交给接收者，另交 `project-sdk.json` 的 SHA-256，即命令返回的 `installPin`。省略 `--sdk-pin` 时仍检查清单和源码一致性，无法核实提供者指定的安装版本。维护者也能加 `--libraries-only` 省去生成器，此模式要搭配仓内命令使用。

## 独立使用

将[星潮](../../../../games/authoring/Starfall/nova.project.json)或[星港](../../../../games/authoring/Starport/nova.project.json)所在的项目目录整体复制到开发包外。以下命令在接收者的工作目录运行，示例项目名为 Starfall。项目的 Types、Assets 和身份记录随项目提供。其余项目可用相同目录约定。

~~~powershell
$sdk = (Resolve-Path -LiteralPath './项目 SDK').Path
$pin = (Read-Host 'project-sdk.json SHA-256').Trim().ToLowerInvariant()
$net = (Get-Command dotnet.exe).Source
$tool = Join-Path $sdk 'tools/binding_generator/project_types.py'
$build = Join-Path ([IO.Path]::GetTempPath()) ('PLTYPE-' + [guid]::NewGuid().ToString('N'))
$raw = python -I -B -S -X utf8 $tool --sdk $sdk --sdk-pin $pin --dotnet $net --project ./Starfall --profile preview --out $build
if ($LASTEXITCODE) { throw $raw }
$receipt = ($raw | ConvertFrom-Json).pin
python -I -B -S -X utf8 $tool --verify $build --pin $receipt
if ($LASTEXITCODE) { throw '请核对构建回执及输出文件' }
~~~

每次构建换新输出目录。两档分别使用自己的构建回执，SDK 摘要与构建回执摘要不能互换。保留上次通过校验的目录，缺件时从同一版本重新取完整包。

## 生成 Windows 内容包

在同一个工作目录再构建 pack 档。随包工具核验这一构建的回执、所用 SDK、声明与业务工厂，读取回执覆盖的工程快照。不能拿 preview 构建或单独换过 DLL 的目录生成交付件。

~~~powershell
$pack = Join-Path ([IO.Path]::GetTempPath()) ('PLTYPE-pack-' + [guid]::NewGuid().ToString('N'))
$bundle = "$pack-bundle"
$raw = python -I -B -S -X utf8 $tool --sdk $sdk --sdk-pin $pin --dotnet $net --project ./Starfall --profile pack --out $pack
if ($LASTEXITCODE) { throw $raw }
$buildPin = ($raw | ConvertFrom-Json).pin
python -I -B -S -X utf8 "$sdk/tools/binding_generator/project_sdk.py" --delivery $pack --pin $buildPin --sdk-pin $pin --out $bundle
if ($LASTEXITCODE) { throw '核对 pack 回执、项目 SDK 和内容输入' }
~~~

命令使用 [REF 交付工具](../../../../tools/asset_baker/nova_baker/ref_delivery.py)，目标为 `windows`，ABI 为 1。`buildId` 取这个构建的 `Game.Factory.dll` 摘要，声明摘要取 `types.json`。给读取器传 `delivery/` 目录、`contentRevision` 和 `buildId`。只有非空组写出对应的 `.pack`。`receipt.json`、`sources.json` 留在外层复验，完整玩家程序另行组装。

## 复验

在仓库根运行以下命令，沿用制作时的 S1 和 .NET 路径。系统临时目录在仓外。

~~~powershell
python -I -B -S -X utf8 -m unittest discover -s tests/play/types/sdk -p 'test_*.py' -v
python -I -B -S -X utf8 tests/play/types/sdk/run.py --sdk $s1 --dotnet $net --out (Join-Path $work '两次重建')
~~~

[单元测试](test_project_sdk.py) 用替身隔离编译步骤，检查错版、硬链接、文件缺失、内容改写、写入范围和失败恢复。[实测](run.py) 使用真实编译器，比较不同路径的两次完整安装，搬迁后移除并恢复资源包入口，用随包命令为两作分别构建和核验 preview 与 pack。内容交付另查预览档、错回执、混入其他工厂和恢复，再回查两套 SDK 和原始项目。

实测另复制一份星潮工程，检查非法分组键能否定位到 `nova.project.json` 的 `groups.startup[0]`。改成先加载飞船、再按需加载机库后，核对两组成员和各自包摘要。输出保留 `commands.jsonl`、逐步日志和 `summary.json`。实测目录中故意放入无法解析的上级构建配置，用于检出隐式继承。
