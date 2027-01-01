# 从两份 C# 工程制作创作工具包

[独立 Windows SDK](PLAY_SDK.md) · [游戏团队使用手册](../../sdk/packaging/authoring/GUIDE.md) · [类型验收](../../specs/012-game/evidence/TASK-012-03.md) · [编辑验收](../../specs/012-game/evidence/TASK-012-05.md) · [实机对照](../../tests/play/edit/desktop/README.md)

这条路径回答三个问题。游戏团队怎样定义自己的组件，人和工具怎样只改一个放置，制作人怎样确认改动进了交付内容。先分清交到手上的目录。

| 要做的事 | 拿到的文件 | 实际运行的内容 |
| --- | --- | --- |
| 开发原作、命中业务断点、交付可玩的游戏 | `NovaSDK/` 和所选游戏的完整工程 | [S1 流程](PLAY_SDK.md)编译并运行 `app/NovaGame.exe` |
| 定义组件，给场景新增放置或调参 | `NovaAuthoring/` 和所选游戏的五文件创作工程 | `open` 生成带代码的开发副本，`read` 每次冷启 C# World 并推进半秒 |
| 独立复核编辑结果 | `Starfall-Check/` 或 `Starport-Check/` | 只需 .NET 10 x64 运行时的场景核验程序。自带 4 个项目程序集、2 个框架程序集、客户端、内容和回执 |
| 复查屏幕与输入 | 现场采集的记录或由记录生成的离线 HTML | [Windows 验收器](../../tests/play/edit/desktop/README.md)使用真实 D3D12 测试窗口。完整游戏的入口保持原样 |

两种项目都叫星潮和星港，解压时分目录存放。工具与单个创作工程就能工作，无需取得另一款的工程。`-Check` 中没有源工程、编辑服务、图形窗口或 .NET SDK。完整游戏接入这些内容由 [TASK-012-08](../../specs/012-game/tasks.md) 验收。

## 1　维护者准备开发包

在项目根用 PowerShell 7、Python 3.11+、.NET SDK 10.0.405 x64（运行时 10.0.16）。先按 [S1 指南](PLAY_SDK.md)取得 Windows SDK 和发布者提供的 `sdk.json` 摘要。命令分别询问安装目录、摘要和 `dotnet.exe` 实际位置，输出写到临时目录的新子目录。编辑要用可读 USN 且支持事务重命名的本地 NTFS 工作卷。先确认 `GetTempPath()` 指向这样的卷。

~~~powershell
$s1 = (Resolve-Path -LiteralPath (Read-Host 'Windows SDK 目录')).Path
$sourcePin = (Read-Host 'sdk.json SHA-256').Trim().ToLowerInvariant()
$net = (Resolve-Path -LiteralPath (Read-Host 'dotnet.exe 绝对路径')).Path
$r = Join-Path ([IO.Path]::GetTempPath()) ('Nova-Author-' + [guid]::NewGuid().ToString('N'))
$pr = "$r/ProjectSDK"
$kit = "$r/NovaAuthoring"
$nova = "$kit/nova.py"
function Invoke-NovaProducer {
    $json = python -I -B -S -X utf8 @args
    if ($LASTEXITCODE) { throw ($json -join [Environment]::NewLine) }
    $json | ConvertFrom-Json -AsHashtable
}
$projectSdk = Invoke-NovaProducer tools/binding_generator/project_sdk.py --sdk $s1 --sdk-pin $sourcePin --dotnet $net --out $pr
$projectPin = $projectSdk.installPin
$installation = Invoke-NovaProducer sdk/packaging/authoring/package.py --sdk $pr --sdk-pin $projectPin --out $kit
$kitPin = $installation.installPin
Invoke-NovaProducer $nova --install-pin $kitPin doctor
$r
~~~

[项目 SDK](../../tests/play/types/sdk/README.md)从 S1 的同版语言源准备 `Nova.Language.dll` 和 `Nova.Scene.dll`。维护者用[组装器](../../sdk/packaging/authoring/package.py)加入事务编辑工具、客户端模板及手册。组装时校验工具版本和共用模块，安装后每次命令从该副本读取。先恢复损坏或丢失的文件，再核对原摘要。升级时保存原安装目录及原会话回执，换新目录重新生成。不要混用版号或替换单个 DLL。

## 2　游戏团队的编辑循环

从[星潮](../../games/authoring/Starfall/nova.project.json)或[星港](../../games/authoring/Starport/nova.project.json)所在目录取一份副本。按[随包手册](../../sdk/packaging/authoring/GUIDE.md)执行 `doctor → open → inspect → plan → commit → read → export`。支持对同一份请求先做 `dry-run`。将批准绑定到一次快照和精确差异，持久保存操作号与撤销请求。

| 发生变化 | 执行路径 | 失败和恢复 |
| --- | --- | --- |
| `Types/*.cs` 中的类型、权限、代码 | 在当前工作工程重新执行 `open`。Roslyn 读符号，生成类型表、工厂、赋值与读值，编译配套读取库 | 同节点同一具体类型重复出现时须在类本身显式标记 `[AllowMultiple]`。旧授权失效。修正后在新目录打开 |
| 已有放置、普通字段、状态覆盖 | 校验期望值和版本，预演写集，批准后重读 JSON。常规改值不调用编译器或打包器 | 多个状态共用来源时先拆分。坏值给出文件与路径。旧预览继续运行，修正后显式重读。源 CLI 每次另开进程 |
| 新增、删除、重排、恢复继承 | 需要时一起写入身份账。重排继续用稳定放置号，恢复继承只删覆盖 | 中断先按操作号查结果。确认未提交后才带原操作号重新批准。撤销新增要退役旧编号 |
| 向他人交付 | 从当前工作副本执行 `export`。目标使用发行档，重新验源，生成独立的 `client/`、`delivery/`、`session.json` | 从新位置使用独立回执复核。原始工程和上次通过的交付目录不改动 |

开发会话中，`project/` 归游戏团队，`client/` 和 `session.json` 由工具生成。绑定的 `Types/` 已改变时，查询状态仍可用，新的预演、提交和读取会被拒绝。仅保留声明目录的独立 REF 工程只能保证声明表与资产匹配。它没有对应 C# 源版本的证明。

## 3　复建两种配置与验收输入

这段用于复现四份工程构建和 Windows 验收器的输入。只做日常编辑的团队可略过。每份构建保留原始 `build.json` 和外部摘要。`results.json` 另存四条构建回执，输出路径可变。

~~~powershell
$pub = (New-Item -ItemType Directory "$r/builds").FullName
$tool = "$pr/tools/binding_generator/project_types.py"
$matrix = [ordered]@{}
foreach ($game in 'Starfall','Starport') {
    foreach ($profile in 'preview','pack') {
        $key = "$profile-$game"
        $t = Invoke-NovaProducer $tool --sdk $pr --sdk-pin $projectPin --dotnet $net --profile $profile --project "./games/authoring/$game" --out "$pub/$key"
        $v = Invoke-NovaProducer $tool --verify "$pub/$key" --pin $t.pin
        if ($v.sdkPin -ne $projectPin -or $v.profile -ne $profile -or $v.namespace -ne $game.ToLowerInvariant()) { throw $key }
        $matrix[$key] = $t
    }
}
$matrix | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath "$pub/results.json" -Encoding utf8NoBOM
$matrixPin = (Get-FileHash -LiteralPath "$pub/results.json").Hash.ToLowerInvariant()
$matrixPin
~~~

`build.json` 的摘要标识本次构建。内容包的 `buildId` 取本次 `Game.Factory.dll` 摘要。`contentRevision` 是 `delivery/catalog.json` 摘要。`read --pin` 使用 `session.json` 摘要。它们各有用途，不能互换。

## 4　交付与重复验证

用 `$checks` 指向包含两作接收回执的新目录。每作保留一对 `Starfall/`、`Starfall.json` 和一对 `Starfall-Check/`、`Starfall-Check.json`，星港同理。前者来自 `open`，后者来自以 **当前工作工程** 为输入的 `export`。以下演示对未经编辑的初始工程复建交付。要交编辑后的验收内容，可在打开后按手册预演与提交，再继续导出，或取[窗口复跑](../../tests/play/edit/desktop/README.md)的对应目录和回执。

~~~powershell
$checks = (New-Item -ItemType Directory "$r/checks").FullName
foreach ($game in 'Starfall','Starport') {
    $dev = Invoke-NovaProducer $nova --install-pin $kitPin open --dotnet $net --project "./games/authoring/$game" --out "$checks/$game"
    $dev | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath "$checks/$game.json" -Encoding utf8NoBOM
    $ship = Invoke-NovaProducer $nova --install-pin $kitPin export --dotnet $net --project $dev.project --out "$checks/$game-Check"
    $ship | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath "$checks/$game-Check.json" -Encoding utf8NoBOM
}
$release = Invoke-NovaProducer sdk/packaging/authoring/archive.py --kit $kit --kit-pin $kitPin --sources ./games/authoring --checks $checks --out "$r/delivery"
$release.releasePin
~~~

[归档工具](../../sdk/packaging/authoring/archive.py)校验两份原始声明和两个场景验收包，输出五份独立 ZIP 及 `release.json`。把摘要另交接收者。每个原始工程 ZIP 固定为编辑前的五个文件。需要交接**可继续编辑的改版**时，另交游戏团队保存的当前 `project/` 源树，保留身份账和版本记录。

- [类型负例](../../tests/play/types/negative/README.md)核对拒绝前后 DLL 和工程。用[同型组件检查](../../tests/play/types/multiple/README.md)复验挂载规则。
- [独立接收](../../tests/play/edit/authoring/README.md)从仓外启动，验证移走原工程、工具包和编译器后的消费。另以[窗口验收器](../../tests/play/edit/desktop/README.md)分别留存 GPU 与桌面回执。
- [类型证据](../../specs/012-game/evidence/TASK-012-03.md)和[编辑证据](../../specs/012-game/evidence/TASK-012-05.md)记录本次制品与边界。对比前一版本时保留初始失败和完整复跑，分清源的版本、安装版本及实际运行结果。
