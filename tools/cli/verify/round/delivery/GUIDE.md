# 先玩一局 A，再给同一份游戏更新业务

本次验收使用 Windows x64、D3D12 和 x64 Visual C++ 运行库。玩家档自带游戏运行时。独立验收工具还需 Python 3.11+ 与含 Microsoft.NETCore.App 10.0.16 的 x64 dotnet。工具只用本地文件，不需要游戏源码、调试器、引擎 SDK 或签发私件。

## 1　选一款游戏

从交接人独立取得工具 ZIP、所选 A 压缩包和封存收据的 SHA-256。先用 `Get-FileHash -Algorithm SHA256 -LiteralPath <文件>` 比对收到的 ZIP，确认一致后解压工具。把所选 A 的原 ZIP 放在工具目录旁边，保留文件名。暂时不需要 B。

在含 `receive.py` 的目录打开 PowerShell。以下示例选星潮。改用星港时将 `Starfall` 改成 `Starport`，使用另一个空闲路径。摘要请填小写十六进制。若默认 dotnet 未列出所需运行时，请将 `$dotnet` 改为带有该运行时的可信 x64 dotnet.exe 完整路径。工作目录只填一个尚不存在的新目录，放在工具、源码和系统本地应用数据目录以外。其父目录须已存在。请保留游戏、收据和现场数据，勿手动覆盖安装里的文件。

~~~powershell
$game = 'Starfall'
$receipt = '<独立取得的封存收据 SHA-256>'
$dotnet = (Get-Command dotnet.exe -CommandType Application).Source
& $dotnet --list-runtimes
$work = Join-Path (Get-Location).Path "..\$game-01"
$common = @('--workspace', $work, '--game', $game, '--receipt-pin', $receipt, '--dotnet', $dotnet)
python -I -B -S -X utf8 .\receive.py install @common --archive "..\$game-pack-win-x64.zip"
if ($LASTEXITCODE) { throw '请保留现场并复查安装' }
python -I -B -S -X utf8 .\receive.py play @common
if ($LASTEXITCODE) { throw '请复查游戏窗口和首次展示记录' }
~~~

看到 `running` 为 `A` 后试玩。验收工具以零参数启动原 EXE，只为这个进程指定工作目录中的独立存档。直接双击 EXE 会改用日常存档，不计本次验收。每个工作目录对应一次独立验收。如果暂存前已经关闭游戏，重新运行最后的 `play` 命令，保持 A 窗口打开。不要同时开启多个实例。

## 2　只接收所选游戏的 B

向交接人领取对应的 B 压缩包和独立的 ZIP、B 清单两份 SHA-256。先核对 ZIP 摘要，再将 B 的 ZIP 放在工具目录旁。保留 A 窗口，以下命令应先得到 `verifiedCandidate`，再得到 `selected` 为 `ready`。

~~~powershell
$b = '<独立取得的 B 清单 SHA-256>'
$update = @('--candidate', "..\$game-B.zip", '--manifest-pin', $b)
python -I -B -S -X utf8 .\receive.py check @common @update
if ($LASTEXITCODE) { throw '请复查游戏名、档位、批次和两份摘要' }
python -I -B -S -X utf8 .\receive.py stage @common @update
if ($LASTEXITCODE) { throw '暂存未确认，保留原目录' }
~~~

当前游戏仍按 A 运行。请再做一次真实操作，然后完整关闭游戏。可移走 B 的 ZIP，保留工具、工作目录和独立摘要。不要把 B 解压进原安装。工具在本机核对首帧回执，只证明对应进程已确认展示，具体玩法仍需亲手验证。

## 3　冷启验收

~~~powershell
python -I -B -S -X utf8 .\receive.py play @common --manifest-pin $b
if ($LASTEXITCODE) { throw '请保留回执并检查恢复状态' }
python -I -B -S -X utf8 .\receive.py check @common --manifest-pin $b
~~~

`installed` 仍为 `A`。期望 `running` 为 `B`、`selected` 为 `confirmed`。关掉游戏，再执行上面的播放命令复查，首次确认时的运行代数为 2，下一次冷启为 3。不要在同一目录重复暂存。

| 游戏 | 按 A 实玩 | 按 B 复验 |
| --- | --- | --- |
| 星潮 | 点 LAUNCH 后按八波换道。从第 0 秒起每 3 秒点一次游戏区对应半边。左右左右左右右左可得 6 颗。存活到第 25 秒后可领徽章 | 胜利仍需 6 颗。未领档 6 或 7 颗点领取会被拒绝，8 颗可领。8 颗路线为左右左右左右左右。已在 A 领取的档案不会再次到账 |
| 星港 | 点画面右侧按钮升空，再点它降落，等火箭真正停稳，再点可直接起飞 | 首次停稳后点右侧按钮会出现切换语言提示。点左侧按钮完成换语，等新文字显示，再点右侧按钮起飞。空中和下降时切换语言不会解锁起飞，第二次降落后可直接起飞 |

若要验证未领档的门槛，在第 1 步换一个新目录，并在 A 中暂不领取。遇到失败时记录命令、错误、首次异常操作和原始目录，使用全新路径重试。工具不会清档、改网络设置或撤销已有更新，物理断网和独立电脑由现场另行记录。
