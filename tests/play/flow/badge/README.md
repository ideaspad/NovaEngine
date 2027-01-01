# 星潮活动徽章

本轮将 [PLSTATE 客户端和本地模拟账本](../../settlement/starfall/README.md) 的持久化约定接到[正式胜局](../../../../games/Starfall/Application/Badge/BadgePanel.cs)。按[接入契约](../../../../specs/012-game/contracts/application.md)保持星潮的八波、25 秒与胜负条件。公开 SDK 不包含领奖资格。原作没有活动记录，新工程在存档中独立建档，无须移动原作文件。

## 玩家操作

通过[正常换道](../../../../specs/012-game/contracts/game.md)收集至少 6 颗水晶并获胜。等待胜利面板显示，再点击 PLAY AGAIN 右侧金色的 CLAIM。按钮中心在 960 × 540 的 (757, 366)，矩形为左闭右开、上闭下开的 (652, 330) 到 (862, 402)。首个有效回执使按钮变为 OWNED。已领后重开或重进游戏仍保持该状态。失焦、拖出、只按不放、旧局遗留的松开均不会提交。

首个到账事件从面板的金星 (712, 171) 发出 12 颗星光，使用独立于已停止战斗的表现时间。零步长等待首次正步长。出生时精灵重叠，约 125 毫秒后分离，500 毫秒后消散。绘图标签为 3500 至 3511。上方的水晶槽和额外奖励星沿用原版，不能证明到账。待核对时显示 CHECK，此操作只重读原始记录。拒绝时显示 DENIED，允许通过新的合格胜局再试。

实时时钟曾将原子入账的磁盘耗时计入下一步，慢写入时玩家可能看不见星光扩散。现在由[桌面入口](../../../../hosts/windows/application/Entry.cs)提供首次展示后的有效时间。第一帧星光成功显示后，仅紧跟的一个间隔从显示完成开始计时，之后的长帧仍正常消耗寿命。未传时钟的接收方和受控步进继续按传入步长运行。战斗时钟和落盘次序不变，两档都需要重建。

## 本地记录

以宿主传给项目的 SaveRoot 为起点。仅处理本机虚构玩家的单项活动，不发放真实权益。凭据、可回退进度和账本沿用版本 1 的 JSON 结构。三者均绑定 starfall、local、flight。读取时按同一顺序将 checksum 置空、用 UTF-8 紧凑序列化并核对小写 SHA-256，用于检出文件损坏。后续版本保留已作出的裁决和原申请的资格条件，重开不会套用当前规则重判旧请求。

| 路径 | 作用 |
| --- | --- |
| `badge/client/credential.json` | 请求前持久化原战果与请求号，确认结果后更新 |
| `badge/client/progress.json` | 已确认的本地显示状态，晚于账本，早于最终凭据 |
| `badge/ledger/ledger.json` | 按请求号登记接收和裁决。余额与已入账请求在同一次文件替换中发布 |

只有首次实际新增可触发领取星光。重复读取原回执、复核账本、重新绘制或重新启动均不增发。客户端回退时以有效账本复原。账本缺失、损坏、与既有凭据冲突或在写入期间不可独占时不得重置。恢复原件后核对原请求。通过普通文件操作只能验证本机进程退出与重开，不推断断电或远程服务语义。

## 两档 CPU 复跑

在仓库根目录执行。沿用[表现库的安装输入](../../view/feedback/README.md)，指定匹配的候选和安装摘要，输出必须是仓外新目录。运行需要 Python 3.11 以上、Windows x64、.NET SDK 10.0.405 和原生粒子库。

~~~powershell
$check = "E:/NovaS4-Badge/receiver01"
$dotnet = "C:/NovaRFFlowRun/private/dotnet.exe"
python -I -B -S -X utf8 tests/play/flow/badge/run.py `
    --candidate E:/NovaS3-typefactory-check/candidate3 `
    --runtime-pin 1b56593744b2e8614df142df46db39344d2356c8002552a0dc9ebc96d70f2f42 `
    --native E:/NovaS3-FxRun/native/bin/NovaEffects.dll --dotnet $dotnet --out $check
if ($LASTEXITCODE) { throw "Badge check failed" }
python -B -m unittest discover -s tests/play/flow/badge -p "test_*.py"
~~~

[驱动](run.py)核验 SDK 和库的安装记录，在独立目录编译开发与玩家两个分支。[CPU 用例](TestBadge.cs)运行原战斗模拟、结果 HUD、[正式账本](../../../../games/Starfall/Application/Badge/BadgeAccount.cs)、[星光](../../../../games/Starfall/Application/Badge/BadgeStars.cs)和[按钮](../../../../games/Starfall/Application/Badge/BadgeArtwork.cs)。按航道推进 5 至 8 颗，每档记录 130 帧。前 81 帧覆盖未展示、拖出、失焦、旧按压、重复回执、锁竞争和正确恢复。后 49 帧验证首次显示后的有效时长。比较两档的全部绘制命令。窗口输入、玩家程序、实际显示和 Agent 联机追踪另验。

| 记录中的对照帧 | 预期 |
| --- | --- |
| 84、88、92 | 受控 500、501 毫秒和真实可见 500 毫秒都应归零 |
| 96、108、127 | 受控 0 毫秒、写入耗掉全部 500 毫秒、零步领取后首次实际发射，首次显示后的间隔都为零，12 颗星仍在原位 |
| 102、114、120 | 受控 125 毫秒、500 毫秒中只有 125 毫秒可见、宿主间隔大于模拟步长时按模拟步长 125 毫秒，三份绘制指令逐字相同 |
| 115、116、117 | 之后的长帧真实推进，累计 499 毫秒仍在，500 与 501 毫秒均归零 |

[恢复复核](faults.py)从每档的空档与已领原件生成 20 份独立文件组合，覆盖请求前后、结算前后、存档前后、客户端回退、账本错配、损坏和缺件。其中 11 组必须停在待核对，保存原件并补回正确输入后再读。每组启动独立进程连续查两次原回执，保留在本档的 `recovery.json`。这是对不同持久化状态的重建检查。强停实验另见[PLSTATE 的记录](../../settlement/faults/README.md)。

## 核对实机业务回执

从真实操作记录取得 SaveRoot 和 Decision.Request，从上一节取得 `$check` 和运行时输出的 `pin`。下例用 CPU 六颗样本演示命令。核对实机时传入独立保留的游戏档与原请求号，不能从可疑的账本生成预期。

~~~powershell
$save = "$check/preview/cases/six"
$request = (Get-Content -Raw "$save/badge/client/credential.json" | ConvertFrom-Json).data.requestId
$pin = (Get-FileHash "$check/summary.json").Hash.ToLowerInvariant()
python -I -B -S -X utf8 tests/play/flow/badge/replay.py `
    --save $save --request $request --check $check --pin $pin `
    --dotnet $dotnet --out E:/NovaS4-Badge/lookup01
~~~

[只读核验器](replay.py)先独立复算三份文档和原号的关系，再复制到两个仓外子目录，各用对应档位的 C# 账本类重读两次。只有原件未变、两份副本字节未变且四次查询均返回原号、余额 1、仅一份申请、无新增时才交付 `replay.json`。该程序不驱动游戏，不能单独证明原来点击的控件或星光展示。
