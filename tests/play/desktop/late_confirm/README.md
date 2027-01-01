# PLROUND-02 · 星潮延迟确认与查账

覆盖[跨版本最小反例](../../../../specs/012-game/contracts/recovery.md)的 Windows x64 进程隔离回归。
**仅限测试。** [正式帧循环](../../../../hosts/windows/application/FrameLoop.cs)第一次成功展示就调用
`boot.Confirm`。正常玩家窗口不能把 B 的首次确认拖到 25 秒胜利并领取之后。
这里使用[独立 CPU 帧循环](Joint.cs)，步长 10 ms，向游戏报告 CPU 命令已受理，始终不调用
`Confirm`。不启动玩家窗口、不使用 GPU，也不生成健康回执。

与[规则回归](../fall_rules/README.md)分工。这里不编译业务源码。复用[签名与暂存驱动](../../flow/driver/update.py)
校验同一安装的 A、独立签发的 B、SDK、信任公钥、宿主及文件摘要。在每个新进程中从该安装加载
`Nova.Desktop.dll`，调用其中的 [BusinessBoot.Open / Create](../../../../hosts/windows/application/boot/BusinessBoot.cs)。
[BusinessStore](../../../../hosts/windows/application/boot/BusinessStore.cs) 自行选择并装载真实
`Project.Game`。测试只提交指针边沿，不写入水晶数、请求、进度、金额或版本日志。

## 每档位六个切点，两条路线，每案四个进程

每个切点都用全新存档分别打到 8 颗和 6 颗胜利。B 首次进入第 2 代时保持未确认。
测试进程使用 Windows 文件共享允许读取、阻止替换。父进程在自有子进程停住时复制实际文件，
验明未提交的临时副本与正式记录，再强停该子进程并复查落盘字节。所有期望字节仅用于比较。

| 切点 | 强停时看见的 B 记录 | A 连回原账本后，首次输入之前 |
| --- | --- | --- |
| `before` | 仅展示 CLAIM，未按下，三份记录都为空，无临时副本 | 未领 |
| `credential` | 领取后首次凭据替换受阻，待确认请求只在凭据临时副本中 | 未领，不能使用未提交的请求 |
| `delivery` | 凭据已写，首次账本替换受阻，收件只在账本临时副本中 | 原账本无收件，撤回待确认凭据 |
| `received` | 正式账本已有 pending，余额 0。第二次替换受阻，裁决留在临时副本中 | 以 B 原号及原门槛 8 结算，补齐凭据与进度 |
| `progress` | 正式账本已裁决，凭据待确认，原进度仍空，进度临时副本含裁决 | 按原号补记，禁止重新入账 |
| `complete` | 进度、凭据、账本均已落盘，无临时副本。8 颗显示 OWNED 及 12 颗星，6 颗显示 DENIED | 同一裁决保持不变 |

`received` 由只读线程观察首次账本替换后长度增长，再取得新账本的禁删读句柄。
这里的裁决**尚未提交**，已在内存算出并写出临时副本。若没赶上第二次替换，
测试直接失败，保留现场。不会用重建的 pending 记录替代真实强停。

| 阶段 | 现场与检查 |
| --- | --- |
| `hold` | 正式发行工具将 B 暂存为第 1 代。B 首启为第 2 代、带尝试号。胜局到达指定切点，四种替换受阻时按钮均为 CHECK。 |
| `offline` | 临时移开本档的账本文件，模拟本地查账不可用。冷启由选择器报告 `unconfirmed`，第 3 代隔离 B，实际进入 A。以 6 颗胜利，重复点击仍显示 CHECK，无星光，不得新建账本。 |
| `recover` | 归还原账本后再启动 A。游戏开始后、首个输入前记录三份文件摘要，按上表核对。已领的 B 请求不能再发。无收件或有旧拒绝时，余额仍为 0，A 的 6 颗须用新号领取一枚并绘制 12 颗星。 |
| `repeat` | 再冷启 A，以 6 颗胜利并连续点击。两档均为 OWNED，无新星光，历史不变，余额仍为 1。 |

按各进程实际完成的操作保存按钮按下前、松开后和重复点击后的原始绘制指令，可独立解析胜利面板、水晶、按钮和星光。
此测试不覆盖文件系统断电、旧对象的异步迟到回调、
正式窗口首帧、GPU 呈现或其他目标端。账本是项目的本地模拟结算。

## 运行与只读复核

在仓库根使用 Python 3.11+、.NET SDK 10.0.405 和 .NET Runtime 10.0.16。
从集成负责人独立取得交付清单 `public.json` 的 SHA-256。原安装、候选和既有证据保持只读。
输出目录须在仓外且尚不存在，保留失败现场，重跑另取名称。以下为本次复验的 PowerShell 示例。

~~~powershell
$batch = 'E:/NovaP0-34c66/b02'
$publicPin = 'f78aea6e472c606176dfa732733866358b19b3703c1d3fb22a93d565a49eba74'
if ((Get-FileHash "$batch/public.json").Hash -ne $publicPin) { throw 'public pin' }
$tools = Get-Content -Raw "$batch/public.json" | ConvertFrom-Json
if ((Get-FileHash "$batch/matrix.json").Hash -ne $tools.matrixPin) { throw 'matrix pin' }
if ((Get-FileHash $tools.receipt).Hash -ne $tools.receiptPin) { throw 'receipt pin' }
$matrix = Get-Content -Raw "$batch/matrix.json" | ConvertFrom-Json
foreach ($profileName in 'preview', 'pack') {
    $row = $matrix.Starfall.$profileName
    python -I -B -S -X utf8 tests/play/desktop/late_confirm/joint.py `
        --app $row.app --candidate $row.candidate --dotnet $tools.dotnet --issuer $tools.issuer `
        --trust $tools.trust --sdk-pin $tools.sdkPin --a-pin $row.aManifestPin --b-pin $row.manifestPin `
        --out "E:/NovaP0-LateConfirm/recheck-$profileName"
    if ($LASTEXITCODE) { throw "failed $profileName" }
}
~~~

2027-01-01 的 A01/B02 批次，两档共 24 案、96 次子进程启动、24 次强停。
两档逐案比对的 130 组原始绘制命令一致，24 份账本最终各增加一枚。Windows 在 pack 的不同用例
复用了一个已退出进程的 PID，两个进程的起止时间无重叠。父进程通过创建时持有的进程句柄强停。

| 批次 | 每档位覆盖 | 每档位[内存反例](test_joint.py) |
| --- | --- | --- |
| A01/B02 · v2 | 六处强停 × 两条路线，12 案全部通过 | 20 个均被识别 |
| A01/B01 · v1 | 仅 `progress`，旧版两条路线仍可复核 | 11 个均被识别 |

两批星潮的业务程序集、清单摘要相同，各自签名不同。v2 保留每案独立的 B 三件原件，
不可用 B01 的签名替换。`report.json` 固定了输入、测试宿主源码和二进制、逐步现场的摘要。
下列命令使用独立记录的摘要，[只读复核](joint.py)也检查留存的 B 签名和日志顺序，无需运行游戏。

~~~powershell
$pins = @{
    preview02 = '21fad0ca645f180fc97a4c6fb0db9b9214f9a543289eda4f5249793eb6805e03'
    pack02 = '411e4307e271adc44391915805e284a34826b4fe480a17e72a696505d8107869'
    preview01 = '412ac881ebc34401595d50c65a6cf03a5edd66a1b5e771ed5849eb812f1afd5c'
    pack01 = 'e41edbe8f84d69b590b6d659dbacca5cd8fd652a9c1fe85baba6caed9310617f'
}
foreach ($runName in $pins.Keys) {
    foreach ($driver in 'joint.py', 'test_joint.py') {
        python -I -B -S -X utf8 "tests/play/desktop/late_confirm/$driver" `
            --out "E:/NovaP0-LateConfirm/$runName" --verify $pins[$runName]
        if ($LASTEXITCODE) { throw "failed $driver $runName" }
    }
}
~~~
