# 选择记录的提交结果与健康诊断

[更新恢复契约](../../../../specs/012-game/contracts/recovery.md) · [六个进程中止点](../store_cut/README.md) · [实窗故障恢复](../recovery/README.md) · [Windows 选择器](../../../../hosts/windows/application/boot/BusinessStore.cs) · [健康诊断](../../../../hosts/windows/application/boot/BusinessBoot.cs)

PLROUND-02 的 Windows x64 CPU 验证检查写者收到错误时能否继续选择，以及原安装下次冷读的实际版本。星潮、星港各跑开发档与玩家档，每档八组。每组从新的独立用户目录开始，四个进程依次暂存 B、触发故障、首次冷读、再次冷读。全程保留同一份用户状态。只有暂存进程接收候选目录。两次冷读都调用原安装的 `BusinessBoot.Open`。

## 两种故障来源

本夹具使用同步选择器。带预写的实现中，写入前的故障点放在没有合格草稿时执行的分支内，换名前后的两个故障点仍在共用提交路径上。插桩检查花括号、次序和唯一性。删除插入的调用后必须恢复原字节。普通模式及优化模式的单测都覆盖 LF 与 CRLF。带候选草稿的专门检查另列。

三组直接使用原安装的 `Nova.Desktop.dll`，在私有存储中用 Windows 文件共享控制写入。

| 场景 | 当次选择或错误 | 首次冷读 |
| --- | --- | --- |
| attempt-lock | 允许读选择记录，禁止替换。选择 A 并报告 attempt_write。第 1 代仍在，许可已撤销，尝试与隔离各留一份草稿 | A，第 2 代隔离 B，原因 unconfirmed |
| health-write | B 的确认已提交，诊断临时文件被独占，写入报共享冲突 | B，第 3 代 |
| health-move | B 的确认已提交，正式诊断位置被独占，临时文件已刷盘，替换报拒绝访问 | B，第 3 代 |

另外五组只在仓外编译的同版 `BusinessStore.cs` 副本中插入[故障调用](Outcome.cs)。封存的四份原始构建必须与项目中的存储器、格式和启动源码逐字节一致。测试保留原有写入、换名、重读和异常处理流程。涉及替换后报错的场景用显式抛出的 IOException 模拟该返回结果。

| 场景 | 当次选择或错误 | 首次冷读 |
| --- | --- | --- |
| attempt-before-write | 写临时文件前报错，锁内重读可证明旧代未变。选择 A 并报告 attempt_write，已在第 2 代隔离 B | A，第 2 代 |
| attempt-before-move-locked | 临时文件刷盘后持有独占句柄，换名与锁内重读均失败。当次无选择，第 1 代仍在，许可已经改变 | A，第 2 代隔离 B |
| attempt-after-move | 替换成功后报错，锁内读到第 2 代，报 attempt_unknown。当次无选择 | A，第 3 代隔离 B |
| attempt-after-move-locked | 替换成功后独占新记录并报错，锁内重读失败。当次无选择 | A，第 3 代隔离 B |
| confirm-after-move | 已选择 B，存储器确认换入第 3 代后报错 | B，第 3 代 |

两次冷读所选版本与代次必须一致。需要隔离的首次冷读应报告 unconfirmed，再读时恢复原因应为空。两次都要复核槽内完整三件候选、写入许可、隔离项及草稿，拒绝仅用版本号或是否留存健康文件判定。

仅两组健康诊断场景调用原安装的 `Create`，实例化实际业务，再向 `Confirm` 传入固定试验值 `18446744073709551615`。阻断使用新建的零字节占位文件。写入出错后，同实例再次确认必须报 health_invalid。第一轮冷读解除占用，由新进程以同一试验值写出新的诊断，记录其进程号、第 3 代和空尝试号。不得把第 2 代尝试产生的草稿当作这条记录。此试验不调用游戏 Start、更新或呈现，不产生实窗首帧证据。没有测试实际断电、设备报告不明提交、真实断网或其他平台。

## 复跑与复算

沿用[强停试验的受验输入](../store_cut/README.md)。在项目根用 Windows x64、Python 3.11+、.NET SDK 10.0.405 和 CoreCLR 10.0.16。独立保管交接文件 `$public` 与其 SHA-256 `$pin`。另取封存 A 的四份构建根 `$builds` 与核对过的 `$dotnet`。输出 `$out` 应为尚未创建且已独立预约的仓外目录。不要把试验目录用作正式用户存档。

~~~powershell
$suite = 'tests/play/desktop/commit_outcome'
$inputs = @('--public', $public, '--pin', $pin, '--build-root', $builds)
$run = python -I -B -S -X utf8 "$suite/run.py" @inputs --out $out --dotnet $dotnet
if ($LASTEXITCODE) { throw 'Commit test failed' }
$resultPin = ($run | ConvertFrom-Json).pin
python -I -B -S -X utf8 "$suite/run.py" @inputs --check $out --result-pin $resultPin
if ($LASTEXITCODE) { throw 'Commit recheck failed' }
~~~

复算时另取原始 `$resultPin`，只执行 `--check`。检查器不加载游戏或宿主，会重验四档输入、插入位置、测试文件和各阶段的完整状态。报告保留进程输出与用户目录的文件表摘要，交接时应保留原始资料。

常规离线测试只需以下首条命令。设置两个环境变量后重跑可复核全部原件，并在独立临时副本中检查伪造的返回结果、许可、草稿、模块和诊断是否会被拒绝。

~~~powershell
python -I -B -S -X utf8 -m unittest discover -s $suite -p 'test_*.py' -v
$env:NOVA_COMMIT_OUTCOME_RESULT = $out
$env:NOVA_COMMIT_OUTCOME_PIN = $resultPin
python -I -B -S -X utf8 -m unittest discover -s $suite -p 'test_*.py' -v
~~~
