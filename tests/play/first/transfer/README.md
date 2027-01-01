# 星潮与星港 · 第二台 Windows 电脑离线复验

**内部验收用。** 本包原样保留两款试改版玩家程序和原作对照录制。不会安装 SDK、配置网络或下载依赖。解压前由接收者独立核对外层 ZIP 的 SHA-256。以下命令在解压后的 `PLFIRST-03` 目录中执行。请用标准 Python 3.11+ x64，预留 2 GB 空间，路径尽量短。

## 记录现场

选一台没有工程源码、Nova SDK、调试器及开发缓存的独立 Windows x64 电脑。需要 D3D12 功能级别至少 12_0、Microsoft Visual C++ x64 运行库和无遮挡的 960 × 720 桌面。确认已物理断网再开始，勿改变共享办公机网络。另建一份现场记录，以下各项由现场人员与独立复核人核对。

| 项目 | 必须留存的内容 |
| --- | --- |
| 设备和时间 | 测试机代号、与开发机不同的依据、现场人员及独立复核人、运行号、起止时间和时区 |
| 运行条件 | Windows 版本、CPU、GPU、驱动、D3D12 功能级别、屏幕与缩放、运行库、Python 版本 |
| 独立性 | 测试前后断网证据、全程网络状态、无开发依赖的检查结果、人工协助 |
| 每款各一份 | 收据、命令、退出码、首帧和每次操作结果、首次分歧、保留的失败目录、恢复及下一次成功操作 |

## 先查原件

~~~powershell
python -I -B -S -X utf8 .\field.py prepare --out .\S1
if ($LASTEXITCODE) { throw '保留这次输出并检查故障' }
~~~

这一步只解出两份已核对的 ZIP，复算原作操作和画面，检查两款试改包、12 份故障和恢复件。结果在 `S1/files/offline.json`。失败时保留整个输出，新目录再试。请阅读 `S1/Nova-Offline-S1/README.md` 核对具体操作和画面。分别按说明手动试玩并关闭两个程序。

## 再录制两款恢复件

以下命令会依次打开两个玩家窗口、发送游戏操作并采集画面。请在空闲桌面执行，全程保持游戏前台。输出路径每次选新的目录。

~~~powershell
python -I -B -S -X utf8 .\S1\Nova-Offline-S1\verify.py --play --out .\Run01
if ($LASTEXITCODE) { throw '请保留失败目录' }
$pin = (Get-FileHash -LiteralPath .\Run01\offline.json -Algorithm SHA256).Hash.ToLowerInvariant()
$pin
python -I -B -S -X utf8 .\field.py review --run .\Run01 --pin $pin
if ($LASTEXITCODE) { throw '录制与原始对照不符' }
~~~

保留并完整回传同一次运行的 `Run01` 目录、现场记录、控制台输出、失败样本及 `S1/files/offline.json`。单独交接上述摘要。每款都要保留 `恢复 玩家包` 全部文件、`play`、`play.stdout`、`play.stderr`、`input-review.json` 和 `frames.json`。如已生成 `comparison.json` 也要随原件保存。星港保留 `trace.json` 记录的启动、首次呈现观察和第一张取图时刻。历史上首张英文标题有一次像素偏差，需留原图和时序，不放宽判据。现场材料包含本机路径及进程信息，仅供团队内部使用。

## 独立复算

在另一份已核验的交接包目录，用独立收到的摘要替换 `$pin`，以实际的回传目录替换 `.\Run01`，再执行最后一条 `review` 命令。允许整体换盘、改根目录名和使用含空格的路径。录制时的 Windows 路径只作记录间的比对，保留原文。无需运行玩家、使用原始安装路径或重新执行 `prepare`。

回读在临时目录内用冻结原包重做文件检查与 12 个故障，核对两套回传恢复件的完整目录、收据、许可及每个部署文件。随后复核录制命令、隔离目录、模块、两款游戏的先后顺序、点击和画面，另与原作比较稳定区域。文件检查、短路线、跨轮拼接或单款成功均不能代替本次录制。

若回读失败，保留接收目录、命令、摘要和首次报错。传输缺件时从现场留存的同一轮完整原件重新复制到另一空目录，沿用独立交接的原摘要复算。若现场原件本身失败或缺失，保留失败记录，在新目录重新录制两款，另交新摘要。不要把另一轮的文件补进失败目录。

回读始终把机器与断网验证保留为待人工复核。现场人与独立复核人另核对设备及网络证据。无托管运行时的原生入口仍按 PLKIT-03 单独验收。

## 从原始交付目录复建

制包人在仓库根运行下面的命令，指定含 `Nova-Offline-S1.zip` 与 `original/Nova-S1-Reference.zip` 的交付目录。输出为仓外新文件，不覆盖同名归档。

~~~powershell
python -I -B -S -X utf8 tests/play/first/transfer/field.py pack --delivery E:/NovaPlaySdk1dc/delivery --out E:/NovaP0-Offline/PLFIRST-03.zip
~~~
