# PLROUND-02　两作四档的业务候选交叉复核

[更新和恢复](../../../../specs/012-game/contracts/recovery.md) · [业务入口](../../../../hosts/windows/application/boot/README.md) · [随包 A 的错误输入](../rejection/README.md)

复核对象是同一 SDK 和试验签发者签发的四套 A、之后分别制作的四份 B。运行器调用原 `Nova.Issuer.dll` 的 `verify` 和 `stage`，仅向仓外新副本暂存。无需私钥。请选择已复核的 Windows x64 .NET SDK 10.0.405 及运行时 10.0.16，保留首次失败目录和独立的 SHA-256。

## 输入与运行

在仓外建立 UTF-8 JSON，顶层恰有 `Starfall` 和 `Starport`。各自包括 `preview` 和 `pack` 两项。四项结构相同。以下展示其中一项的值。

~~~json
{
  "app": "<独立安装 A，含游戏 EXE>",
  "aManifestPin": "<A 的 business/manifest.json 摘要>",
  "candidate": "<对应的 B 三件套目录>",
  "manifestPin": "<B 的 manifest.json 摘要>",
  "save": "<本游戏本档 A 实玩后含 business/health-00.json 的存档根>"
}
~~~

路径用绝对路径。A 的摘要来自[封存交接](../../../../specs/012-game/evidence/TASK-012-12.md)，B 的摘要取自独立构建收据。`$sdkPin` 和 `$trust` 分别是同批 SDK 的清单摘要和独立交接的 Base64 SPKI 公钥。不要将签发材料放在任何输入或报告目录。

实测提供四份 `save`。只读基线须尚未暂存任何更新，健康记录匹配 A。星潮还要有领取成功的凭据、进度与余额为 1 的本地模拟账本。省略 `save` 时仅用标记文件验证隔离，不能声称已覆盖旧档，结果中的 `historicalSaves` 会少一份。

~~~powershell
$tool = 'tests/play/desktop/cross/run.py'
python -I -B -S -X utf8 $tool --matrix $matrix --dotnet $dotnet --issuer $issuer --sdk-pin $sdkPin --trust $trust --out $new
python -I -B -S -X utf8 $tool --out $new --verify $reportPin
python -B -m unittest discover -s tests/play/desktop/cross -p "test_*.py"
~~~

收到 `pin` 后独立保存为 `$reportPin`。第二条命令从仓外输出目录复算，无需访问原安装或运行游戏。第三条命令仅检验非可执行夹具。

## 检查与边界

- 每个目标分别交换另三份完整候选，调换对方的模块与签名，移除模块，截断清单，交换或移走 `Game.Factory.dll`，并尝试把随包 A 当作更新。十组都要求退出码 2 和对应的确切原因。每次失败后比对四份存档，再对同一份目标存档暂存正确 B。核对第 1 代选择记录、许可号、落盘三件套、旧记录与另外三份原档。每组使用独立副本。
- [尝试回执夹具](Attempts.cs) 直接编译同版选择器，另取四份暂存成功的副本。每档保存第 2 代选择，将其他三档的实际尝试逐个交给该档确认，再保留本档的代次和尝试号只换其他档的业务映像。两种情况均须拒绝为 `stale_health`，且选择记录和许可逐字节不变。没有有效帧，始终不确认本档。重新打开选择器应隔离未确认 B，恢复 A，并拒绝本档迟到的确认。复查第 3 代记录、隔离项、撤销许可和保存内容。
- 原始进程与拒绝后状态保存在 `runs`，独立回执检查使用 `pending` 和 `confirm`。报告绑定原件、候选、进程输出和档案摘要。CPU 复核不启动游戏，也不证明玩家操作、真实帧、恢复后的业务结果或设备断网。
