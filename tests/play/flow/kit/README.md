# 独立收到一份 Windows 应用 SDK

[正式工程边界](../../../../specs/012-game/contracts/application.md) · [SDK 制作与清单](../../../../sdk/packaging/application/kit/README.md) · [随包手册](../../../../sdk/packaging/application/kit/GUIDE.md)

从仓库根执行。用 Python 3.11 或更高版本。测试输出统一放入仓外本任务的目录，接收者只需要 ZIP 和交付方另给的两个 SHA-256。校验器在本仓库中受信，先用它核对制品，之后才执行安装内的脚本。

~~~powershell
$check = 'tests/play/flow/kit'
$work = 'E:/NovaApplicationCheck-' + [guid]::NewGuid().ToString('N')
New-Item -ItemType Directory -Path "$work/tmp" | Out-Null
$env:TEMP = $env:TMP = $env:TMPDIR = "$work/tmp"
python -I -B -S -X utf8 "$check/test_application_kit.py" -v
if ($LASTEXITCODE) {throw 'kit tests failed'}
python -I -B -S -X utf8 "$check/receive.py" --archive $zip --archive-pin $zipPin --sdk-pin $pin --out "$work/receive"
if ($LASTEXITCODE) {throw 'receipt failed'}
~~~

[单元测试](test_application_kit.py)只用小型合成清单和临时文件，检查来源缺失、两档混用、重复 JSON 成员、重名路径、安装冲突和可重复打包。它们不证明真实 SDK 能编译和运行游戏。

[接收器](receive.py)把已核实的归档解压进新的中文目录，逐件比对清单和 ZIP，分别运行外层校验、Windows 工具和场景工具的 `doctor`。重复写入已有目录必须拒绝。随后在另一副本移走签发器、开发图形库、运行时、许可，改动工程声明，互换绘制组件，并向玩家组件目录加预览库。每项必须报出原始文件名，恢复后重新清点，再验证初始副本和档案字节均未改变。首次失败输出和恢复输出以各自的 JSON 保存在接收目录中，`report.json` 记录命令结果及其摘要。

这组复验不占用图形设备，不授予签发能力。两款正式工程的 A 安装、实际业务帧、开发会话结果和异机复验另行验收。
