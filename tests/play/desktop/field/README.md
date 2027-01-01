# Windows 双游戏现场交接

仅供独立验收人使用。每个任务单独转运。先核对外层归档 SHA-256，再解压到空的本地短路径。不要把验收人目录整体交给玩家。

- First 使用与开发机不同的 Windows x64 电脑，不能带项目代码、Nova SDK、调试器和开发缓存。需要 x64 Python 3.11+、VC++ x64 运行库、D3D12 12_0 和无遮挡的 960 × 720 桌面。先只带 First 包。
- Round 使用支持 D3D12 的 Windows x64、VC++ x64 运行库、x64 Python 3.11+ 和含 Microsoft.NETCore.App 10.0.16 的可信 x64 dotnet.exe。此包使用原 A01/B02，不能混入其他候选。验收人保管完整五包，玩家先收到 A，首帧后再收到同款 B。
- 在本地现场使用，不要切断共享或远程机器网络。先物理断开有线、无线等数据连接，核实全程隔离。运行期间不要移动键鼠、遮挡窗口或锁屏。每次输出到新目录，保留首次失败和重试。
- 填写 SITE.md。脚本仅记非环回接口总数和连接数。每个验收子进程前后及运行期间约每半秒采样，间隙内变化无法判定。若隔离的虚拟接口仍显示为 Up，自动工具会拒收，请按内包手册人工取证。

## 操作

本机使用 PowerShell 7 测试。若系统策略不允许执行本地脚本，请直接解开内层 ZIP，按原工具的 README.md 或 START.md 运行 Python 命令，单独留存现场记录，无需更改执行策略。

在解出的目录打开 PowerShell，使用本包对应的一行。示例路径请换成实际路径。首次不加开关只做原件及故障恢复检查，不会开窗或切断网络。First 预检后阅读输出目录中的 S1/Nova-Offline-S1/README.md，按该说明手动试玩两作后关闭。Round 请阅读 input/START.md。

~~~powershell
.\record.ps1 -Task First -OutputDirectory D:\firstCheck
.\record.ps1 -Task Round -OutputDirectory D:\roundCheck -Dotnet (Get-Command dotnet.exe -CommandType Application).Source
~~~

确认真实现场条件后，执行对应的一行，保持物理断网直到两款复验结束。现场程序会从原归档新建副本，执行原游戏判据并回读。

~~~powershell
.\record.ps1 -Task First -OutputDirectory D:\firstLive -Live -ExclusiveDesktop
.\record.ps1 -Task Round -OutputDirectory D:\roundLive -Dotnet (Get-Command dotnet.exe -CommandType Application).Source -Live -ExclusiveDesktop
~~~

完整回传当次输出目录、填写后的 SITE.md、人工试玩记录及所有失败目录。单独交付控制台打印的 summary.json 摘要和其中的 receiptSha256。First 回读使用 run/offline.json，Round 使用 run/review.json。验收人在独立副本按原工具手册分别执行 field.py review 或 receipt.py replay。收件方核对原始事件和时间连续性。

只有 live 为 true、两款原判据和回读均通过且独立验收人确认了物理隔离及适用的异机条件，才可申请原任务签收。工具始终将现场判断保留为 pending。

## 集成

record.ps1 旁分别放 PLFIRST-03.zip 或 PLROUND-02-reviewer.zip。脚本固定两份独立验过的输入摘要，改用其他批次须先复核输入和版本。两条路径互相独立。
