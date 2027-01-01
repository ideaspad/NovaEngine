# 星潮本地领取夹具

[状态契约](../../../../specs/012-game/contracts/recovery.md)中的 PLSTATE-01 和 PLSTATE-02 用这份[客户端与模拟账本](StarfallClaims.cs)核对虚构账户。
[基础用例](Tests.cs)直接构造战果。原版模拟算出的战果和独立星光判据见[飞行用例](../flight/README.md)，跨进程恢复见[强停用例](../faults/README.md)。
门槛只用于本地测试。夹具不连接外部服务，不改游戏、安装物或玩家存档，不验证业务版本交付。

## 复跑

在仓库根的 PowerShell 7 中指定 .NET 10 SDK 和自有仓外新目录。再次运行换新目录。示例使用无包源配置。

~~~powershell
$dotnet = 'C:/NovaRFFlowRun/private/dotnet.exe'
$out = 'E:/NovaStateCheck/starfall01'
if (Test-Path -LiteralPath $out) { throw 'Use a fresh directory' }
New-Item -ItemType Directory -Path "$out/tmp", "$out/home", "$out/packages" | Out-Null
$env:TEMP = $env:TMP = $env:TMPDIR = "$out/tmp"
$env:DOTNET_CLI_HOME = "$out/home"
$env:DOTNET_CLI_TELEMETRY_OPTOUT = '1'
$env:DOTNET_CLI_WORKLOAD_UPDATE_NOTIFY_DISABLE = '1'
$env:DOTNET_GENERATE_ASPNET_CERTIFICATE = 'false'
$env:DOTNET_ADD_GLOBAL_TOOLS_TO_PATH = 'false'
$env:NUGET_PACKAGES = "$out/packages"
$env:NUGET_HTTP_CACHE_PATH = "$out/nugethttp"
$env:NUGET_PLUGINS_CACHE_PATH = "$out/nugetplug"
Set-Content -LiteralPath "$out/NuGet.Config" -Encoding utf8NoBOM -Value '<configuration><packageSources><clear /></packageSources></configuration>'
& $dotnet build tests/play/settlement/starfall/Claims.Tests.csproj --configfile "$out/NuGet.Config" --artifacts-path "$out/artifacts" -c Release --disable-build-servers -m:1 -p:UseSharedCompilation=false
if ($LASTEXITCODE) { throw 'Build failed' }
& $dotnet "$out/artifacts/bin/Claims.Tests/release/Claims.Tests.dll" "$out/cases"
if ($LASTEXITCODE) { throw 'Settlement checks failed' }
~~~

通过时输出 `{"ok":true,"boundaries":8,"sequences":5}`。独立新档覆盖 5、6、7、8 颗与两种门槛。另五组覆盖重复申请、丢失回包、进度回退与损坏保护、凭据单独退回空档、凭据单独退回旧拒绝。

## 核对原件

每个根目录只对应一个应用、玩家、活动组合。新建时调用一次 `Initialize()`。重开复用原目录与身份。非空目录拒绝重新初始化。

| 路径 | 内容与作用 |
| --- | --- |
| `client/credential.json` | 申请前写入请求号、战果、门槛和待核对状态。进度保存后才确认凭据 |
| `client/progress.json` | 可回退的进度副本。已确认凭据可独立证明已领 |
| `ledger/ledger.json` | 单独的模拟收件箱。请求依次存入 `data.requests`，结算结果与 `data.balance` 同次落盘 |

三份 JSON 使用 `version=1`，含 `kind`、`app`、`player`、`activity`、`data`、`checksum`。校验值取同一文档的 `checksum` 留空后用 System.Text.Json 驼峰命名序列化的 UTF-8 字节，算 SHA-256 小写十六进制。它用于发现意外损坏。损坏、缺件或身份不符时拒绝使用，保留原件。

- `Claim` 只在胜利后提交新申请。拒绝保留资格，相同已决请求返回原裁决，同号异参拒绝。待核对期间不能再发。已领后换号、改门槛均不增发。
- `Read()` 与 `Recover(false)` 只读客户端。进度已领但凭据回退为空或旧拒绝时，显示进度对应请求待核对。原凭据仍待核对时保留原号。`Replay` 只接受当前待核对请求且须对应账本最新已决结果，迟到的旧拒绝不能覆盖新进度。
- `Recover(true)` 持写锁查账并发出 `query` 事件。已收件则按原请求和原门槛补齐结算，已结算则补存并确认。本地同步收件箱能确定未收件时发出 `not-sent`，恢复已有历史或空状态，等待下一次显式操作。网络超时没有这种保证。
- `Audit()` 独立读账本。`Requests` 为已收请求数，`Settled` 包括拒绝，`Balance` 只取 0 或 1。客户端的 `Sent` 说明本次提交了请求，`Stars` 是首次确认的反馈信号。余额以账本为准。

每次修改独占空锁文件 `.writer`。在同目录写临时文件、刷盘后替换单份记录。按 `credential`、`send`、`settle`、`save`、`confirm` 五个阶段分别发出 `before-` 和 `after-` 事件。强停验证覆盖本地进程在这些边界退出，未验证断电、跨机器并发或真实网络投递。
