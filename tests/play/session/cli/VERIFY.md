# PLTRACE-01、02 的本机复验

[团队命令手册](README.md) · [会话契约](../../../../specs/012-game/contracts/session.md) · [独立安装器](../../../../tools/qa_cli/install_agent.py) · [托管离屏预览](../preview/run.py)

## 生成独立组件

在仓库根运行 PowerShell。准备 Python 3.11+ 和已验证的 Authoring 安装。$authoring 指向 RuntimeSDK/Authoring 或兼容的独立 Authoring 根，$authoringPin 使用独立交付记录的 authoring.json SHA-256。$sdk 是仓外全新目录。安装器只读输入，核对上游清单、输入版本和编辑器依赖，组装同一版本的本地工具。签发后保留返回的 installPin。

~~~powershell
$issued = python -I -B -S -X utf8 tools/qa_cli/install_agent.py --authoring $authoring --authoring-pin $authoringPin --out $sdk | ConvertFrom-Json
if (-not $issued.ok) { throw $issued.error.message }
python -I -B -S -X utf8 tools/qa_cli/install_agent.py --verify $sdk --pin $issued.installPin --authoring-pin $authoringPin
~~~

## 两作复验与可搬移交付

$sessions 是含 RuntimeSDK、preview-Starfall、preview-Starport 的同版交付目录。$release 和 $captures 是仓外全新目录。$work 是分配给本次验收的本地 NTFS 目录，$projects 是同卷另一全新目录。该卷须支持按文件读取 USN 与事务重命名。$dotnet 指向 .NET 10 的 dotnet.exe。

~~~powershell
$bundle = python -I -B -S -X utf8 tests/play/session/cli/install.py --sessions $sessions --authoring-pin $authoringPin --out $release | ConvertFrom-Json
if (-not $bundle.ok) { throw '安装验收未通过' }
$entry = Join-Path $release '搬移 01/NovaAgent/nova_agent.py'
python -I -B -S -X utf8 tests/play/session/cli/run.py --work $work --agent $entry --agent-pin $bundle.installPin
python -I -B -S -X utf8 tests/play/session/preview/run.py --sessions $sessions --dotnet $dotnet --out $captures --projects $projects --agent $entry --agent-pin $bundle.installPin
~~~

- [安装检查](install.py) 在同一输入上构建两次，逐文件比较后压缩、解压并搬移。确认两个工程身份独立，拒绝错误摘要、工作区错版、重复发布、缺件、修改和额外文件。验收目录保留各反例及 summary.json。**交付 NovaAgent.zip**，将包摘要 sha256 和安装摘要 installPin 独立交给使用方。
- [命令检查](run.py) 使用小型独立工程和合成观测。核对只读、双装入、遮挡、版本失效、授权撤回、精确审批、查询、继承与撤销。去掉 --agent 和 --agent-pin 可对照仓内入口。
- 托管预览以安装版编辑器准备起点，再以安装版 Agent CLI 对同一展示帧查询、选取、预演、审批、重读和重新授权撤销。核对 report.json 中的值、代次与 CPU 像素摘要。两作撤销后的内容和初始画面应各自恢复，源版本随事务更新。

这些操作只在本机离线副本运行。窗口输入、真实展示、业务结果、玩家包隔离及异机交付仍需各自验收。合成事件只用于校验判据。
