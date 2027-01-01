# Windows 业务选择记录的六个强停点

[业务更新](../../../../tools/cli/verify/round/README.md) · [恢复条件](../../../../specs/012-game/contracts/recovery.md) · [随包 A 的安装验收](../../../../tools/cli/verify/seal/README.md) · [Windows 存储器](../../../../hosts/windows/application/boot/BusinessStore.cs)

PLROUND-02 的这项 CPU 验收使用两款游戏的开发档、玩家档与各自独立签发的 B。测试涉及四组实际安装和候选。每次只强停驱动刚启动、已到达指定位置的测试子进程，全程不启动游戏，不改原安装，也不使用签发私件。

## 如何复跑

在项目根用 Windows x64、Python 3.11+、.NET SDK 10.0.405 和 CoreCLR 10.0.16 执行。先预约独立仓外输出。输入取自已验收的同一批次。

- `$public` 为交接的 `public.json`，`$pin` 为独立保存的原始 SHA-256。命令读取同级 `matrix.json`，核对原始收据、SDK、公钥、安装目录和 B 的清单、签名与模块。交接文件只提供数据，命令不使用它指定的可执行文件。
- `$builds` 为随包 A 的四档构建根。每个游戏各有一份 `游戏名-preview` 与 `游戏名-pack`，保留 `build.json` 及 `work/host/boot/`。四份构建记录必须与封存收据对应。两份存储器原件须逐字节匹配当前源树。
- `$dotnet` 为单独核对的 dotnet.exe。`$out` 是尚未创建的独立仓外目录。每个强停点均使用独立的空用户目录，保留全部记录和进程错误输出。

~~~powershell
$suite = 'tests/play/desktop/store_cut'
$inputs = @('--public', $public, '--pin', $pin, '--build-root', $builds)
$run = python -I -B -S -X utf8 "$suite/run.py" @inputs --out $out --dotnet $dotnet
if ($LASTEXITCODE) { throw 'store run failed' }
$resultPin = ($run | ConvertFrom-Json).pin
python -I -B -S -X utf8 "$suite/run.py" @inputs --check $out --result-pin $resultPin
if ($LASTEXITCODE) { throw 'store recheck failed' }
~~~

## 信号、强停和重读

在仓外复制原版 `BusinessFormat.cs` 和 `BusinessStore.cs`。只在后者唯一一处选择记录的 `File.Move` 前、后各加一个[同步信号](Probe.cs)。启动后使用原始验签、暂存与选择逻辑。进程达到指定点就输出进程号、阶段、代次和槽位并阻塞，此时还持有写锁。驱动保存该时刻的记录并终止该进程，再核对落盘内容和写入许可。强停前临时文件已刷盘。若信号错误、提前退出或超时，整次验证失败。

随后两个独立子进程直接加载已验安装中的原版 `Nova.Desktop.dll`，调用其中未修改的 `BusinessStore.Select`。这两个命令都不接收外部候选路径。只在下表的就绪提交后场景中，第一个新进程对新尝试直接调用存储器的 `Confirm`，以检查后续选择是否保持。没有生成游戏健康记录。所有子进程均检查没有加载 `Game.Business`。

| 强停点 | 强停后选择记录 | 首次冷读 | 再次冷读 |
| --- | --- | --- | --- |
| ready 前 | 无，保留已刷盘的临时文件 | A | A |
| ready 后 | 第 1 代，B 就绪 | B，第 2 代尝试，CPU 确认至第 3 代 | B |
| attempt 前 | 仍为第 1 代，写入许可已换成尝试号 | A，第 2 代隔离 B | A |
| attempt 后 | 第 2 代，B 已尝试 | A，第 3 代隔离 B | A |
| confirm 前 | 仍为第 2 代，确认临时文件不能替代正式提交 | A，第 3 代隔离 B | A |
| confirm 后 | 第 3 代，B 已确认 | B | B |

强停发生在尝试记录替换之前时，原进程已经退出，恢复进程不再持有原写者的许可。这与[同一写者收到确定的写入错误](../../risks/windows/README.md)分别验收。此处只测试进程中止、持久记录和下次选择。未测断电、文件系统在掉电时的持久性、首帧、玩家输入和断开物理网络。

## 在另一份副本中复核

从交接方另取 `result.json` 摘要，使用同版的输入和代码执行 `--check`。检查器按三次提交的先后顺序独立推导临时文件、选择记录、许可字节、拒绝原因、隔离表和两次实际选择，复核三件候选与每组完整文件表。回读不运行任何受测程序集。

~~~powershell
$env:NOVA_STORE_CUT_RESULT = $out
$env:NOVA_STORE_CUT_PIN = $resultPin
python -I -B -S -X utf8 -m unittest discover -s $suite -p "test_*.py" -v
~~~

不设置环境变量时运行三个纯逻辑测试。提供上述原始记录后增加五个测试，在临时副本中改变信号、退出码、许可或临时文件、版本选择、游戏身份和模块内容，验证错误会被拒绝，并复算全部原件。
