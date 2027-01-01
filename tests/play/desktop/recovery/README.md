# Windows 双游戏更新中断与回退

[PLROUND-02](../../../../specs/012-game/work.md) · [冷启和恢复](../../../../specs/012-game/contracts/recovery.md) · [封存随包 A](../../../../tools/cli/verify/seal/README.md) · [独立更新构建](../../../../tools/cli/verify/round/README.md)

从已独立核对过的 Windows x64 开发档开始。两款游戏各需一份 A 安装、同一安装对应的 B 和 C 三文件候选目录、配套的 .NET 10.0.16 及预建的 Nova.Issuer.dll。B 是后制游戏业务。另签 C 供中断尝试与确认，C 的逻辑可以复用 B，但要单独编译并保留与 A、B 不同的程序集摘要。驱动只调用 stage，接收独立交接的公钥、SDK 摘要及各业务清单原字节的 SHA-256，全部工作用新建仓外目录。应用安装和传入的业务包保持只读。

## 运行与回读

每款单独填写下列变量。$trust 为签发方的 Base64 SPKI 公钥。$sdkPin 是 SDK 安装清单摘要。$aPin、$bPin、$cPin 依次取自随包 A、独立更新 B、再签 C 的 manifest.json。$check 和 $out 指向不同且未创建的仓外位置。可附带 --other-candidate 和 --other-pin 检验另一款开发档的同版 B 无法暂存到此应用。

~~~powershell
$probe = 'tests/play/desktop/recovery/run.py'
$inputs = @('--app',$app,'--candidate',$candidate,'--candidate-c',$candidateC,
            '--dotnet',$dotnet,'--issuer',$issuer,'--trust',$trust,'--sdk-pin',$sdkPin,
            '--a-pin',$aPin,'--b-pin',$bPin,'--c-pin',$cPin)
python -I -B -S -X utf8 $probe @inputs --preflight --out $check
if ($LASTEXITCODE) { throw 'Recovery preparation failed' }
~~~

预检不启动程序。它独立验签、检查完整安装和错误候选，分别在私有档案写入 B、C，检查原件与落盘内容。实测前先独占预约 Windows-GPU，保持桌面可见、无人操作，预留足够空间同时显示两个应用窗口。失败保留目录，另起目录重试。

~~~powershell
python -I -B -S -X utf8 $probe @inputs --out $out
if ($LASTEXITCODE) { throw 'Recovery trial failed' }
~~~

从成功运行末行独立保管 pin。用同次报告目录与摘要复核，不需启动应用、使用设备或取得签发私件。保留原始录制、就绪与尝试记录、签发的三文件副本和用户档案。请勿分发整个试验目录。若重读预检报告，输出 preflight 为 true，实窗与帧数为零。

~~~powershell
python -I -B -S -X utf8 $probe --out $out --verify $pin
if ($LASTEXITCODE) { throw 'Recovery replay failed' }
python -I -B -S -X utf8 -m unittest discover -s tests/play/desktop/recovery -p 'test_*.py'
~~~

## 如何判定

每行用新的用户目录，先冷启随包 A 并取得本次首帧回执，再由公开入口暂存候选。移开暂存来源，实测在同一安装上进行。记录磁盘上的选择日志、写入许可、各槽内容、未提交临时文件与进程对应的首帧回执。Windows 读句柄阻止选择日志被替换，关闭时自动释放。所有故障只发生在本轮独立副本。

| 目录 | 注入点 | 独立检查 |
| --- | --- | --- |
| rejected | 缺模块、错模块、错签名，恢复正确候选后移开已暂存的模块 | 坏输入不能创建选择日志。启动复核发现模块丢失时在同次启动执行 A，隔离 B |
| denied-attempt | 阻止 B 尝试记录落盘 | 旧代原字节不变，当次 A，写许可已撤销。解除锁后下次冷启隔离 B |
| denied-confirm | B 已进入但确认记录写不进 | 进程退出码 2，留存未提交的确认，不能写成功回执或在原进程补跑。下次冷启执行 A |
| late-confirm | 保持 B 首帧待命，阻止另一进程的隔离写入 | 另一进程撤销写许可并显示 A。解除锁后旧 B 确认仍报 stale_health，随后干净启动执行 A |
| later-confirm | 已确认并重启 B，阻止 C 首帧确认 | C 进程退出，下次冷启仍用 B 并隔离 C |
| later-write | 已确认并重启 B，阻止 C 尝试记录写入 | 当次继续 B，再次冷启隔离 C，拒绝重投 C，此后仍为 B |
| later-missing | 已确认并重启 B，再移开 C 模块 | 当次执行 B 并隔离 C。再移开当前 B 模块，回到 A |

两进程竞争时，星潮的待确认窗口保留 960×540 客户区，另一进程的单帧用同一 960×540 画布按整数间隔 2 采样到 480×270，两窗均须可见。星潮全部实玩按原尺寸显示。星港统一从 1080×1800 画布按间隔 2 采样。回放时按各自采样位置对照设备读回与可见客户区。

每条恢复路径均用[星潮六颗实玩](../fall_play/README.md)或[星港首降与再升空](../port_play/README.md)核对选择的业务逻辑。星潮保留此前拒绝的请求和余额，星港对照落地后的输入、轨迹、换语和喷焰。核验首帧与退出前的进程网络端点均为空。本地移开来源和两次端点观测的结论限于本机独立冷启。物理断网、真实断电、未知提交结果、异机、玩家档和真机平台另验。
