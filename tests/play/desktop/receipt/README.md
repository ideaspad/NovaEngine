# PLROUND-02 · B02 收件侧复验

验收人在同一父目录放置解开的复验工具、原始五包目录 `release01` 和独立交接单 `release01.json`。先从交接人另取工具 ZIP 的 SHA-256，在解压前用 `Get-FileHash -Algorithm SHA256 -LiteralPath <文件>` 比对。交接单固定为 `24c14968a2b8a55a85d7fb2e0085394daf816ad85aa7d9b709ea0e4a5d0418f6`。工具 ZIP 只带脚本、判图基准和随包原版 GUIDE.md。不携带游戏包、旧证据、开发工具链或签发材料。

**手动入口**　按原工具 ZIP 中的 GUIDE.md 执行。给玩家的首批只有工具和所选 A，摘要另交。看到 A 首帧后再给同款 B 和摘要。不要把验收人的五包目录整个发给玩家。手工验收须另行记录实际操作，不能用来补入自动采集轮次。

**自动入口**　使用本地普通短路径，避开源码、系统应用数据和同步目录。需 x64 Python 3.11+。安装需要可信 x64 dotnet.exe，含 Microsoft.NETCore.App 10.0.16，另需 Windows x64、D3D12 和 x64 Visual C++ 运行库。下列命令在解开的复验工具根目录逐段运行。verify 只读核对五包，prepare 使用独立新目录，检查重复安装和未暂存时的拒绝，二者均不开窗。

~~~powershell
$parent = Split-Path (Get-Location).Path -Parent
$tool = '.\tests\play\desktop\receipt\receipt.py'
$inputs = @('--release', (Join-Path $parent 'release01'), '--pins', (Join-Path $parent 'release01.json'))
python -I -B -S -X utf8 $tool verify @inputs
if ($LASTEXITCODE) { throw '复查工具和原包摘要' }
$net = (Get-Command dotnet.exe -CommandType Application).Source
& $net --list-runtimes
& $net --info
# 如默认安装不合要求，将 $net 换成符合要求的完整路径。
python -I -B -S -X utf8 $tool prepare @inputs --dotnet $net --out (Join-Path $parent 'check01')
if ($LASTEXITCODE) { throw '请保留检查目录' }
~~~

**仅在获准独占桌面和 GPU 后运行 live。** 预留两分钟，不要移动鼠标、操作键盘、遮挡窗口或锁屏。使用另一个不存在的输出目录。星潮需 960×540 客户区，星港使用 1080×1800 的整数缩放。脚本只向本轮玩家窗口发送点击和关闭消息。干扰或失败后保留原目录，检查本轮窗口是否已关闭，换新路径重测。

~~~powershell
$work = Join-Path $parent 'run01'
python -I -B -S -X utf8 $tool live @inputs --dotnet $net --out $work --exclusive-desktop
if ($LASTEXITCODE) { throw '保留目录复查失败步骤' }
~~~

每款先安装 A，首帧后才从交接源复制同款 B，执行 check 和 stage，原 A 继续操作。关闭 A 后移走收件区的 B 压缩包，再冷启两次。每款三次均核对 213 件安装物、首帧健康、选择代次和画面。星潮在 B 首局飞完八波后以六颗胜利，领取显示 DENIED，账本门槛八颗且余额为零。星港 A 落地可再飞，两轮 B 均需看到 SWITCH 并完成换语才能升空。

**离线复算**　实跑正常退出后，请单独保管控制台的 reviewPin。将完整 evidence 目录和同级 review.json 交给另一位验收人，连同五包、独立交接单和复验工具一起复算。验收人在独立渠道取得先前保管的摘要，不能改用待验目录临时算出的值。只读，不调用 dotnet、不启动玩家。人工记录电脑身份和网络隔离方式。程序不会切断网络，重放不能证明异机或断网。

~~~powershell
$reviewPin = '<独立交接的 review.json 的 SHA-256>'
python -I -B -S -O -X utf8 $tool replay @inputs --evidence (Join-Path $work 'evidence') --review (Join-Path $work 'review.json') --review-pin $reviewPin
if ($LASTEXITCODE) { throw '证据不完整或判据未通过' }
~~~

成功轮次的 review.json 给出每款 A、B、B 的进程、运行代次 0、2、3 和画面判定，共六窗、25 次点击、24 张 P6。replay 的 windowsLaunched 应为 0。原始日志、健康记录、选择记录、画面和移走的 B 保存在 evidence 中。外传前由交接人检查现场信息并独立传递摘要。

复验工具将帧和输入时钟按同一计时源逐一核对。命令目录与安装目录必须同批。新采集记录核对所有原始文件和重新计算的结论。仅兼容已封存的本机首轮旧报告，旧报告 SHA-256 为 `9f3e2b0dc569bcca8d529956d3b1582899e0c44456bec9006954faee37db49c0`，按独立记录核对两作共 81 份原始文件和每次进程、输入与画面数量，再重算实际视觉结论。复验器不据此判定硬件独立性。

**录制和复算使用相同判据。** 首轮先完成冷启检查再绑定窗口。当前工具先绑定窗口再做冷启检查。两者均须在聚焦和采集前完成检查。复算核对非零窗口句柄、客户区、按下和抬起的位置、消息返回值与画面。每款游戏的现场断网和独立机器声明均须保持未验证。

输入与像素采样使用同一单调计时器。每次按下保持 60 毫秒，按原操作卡允许 5 毫秒的提前误差。星潮从松开 LAUNCH 起每 3 秒换道，25.6 秒后采集胜局画面。拒领后仍须看到六晶胜局，账本余额保持零。星港升空、落稳、再飞、切换和解锁按各自等待时间复核。系统时钟可能在局中校正，复算不以整局 UTC 时长替代采样间隔。首轮附带的账本和高度标注也须符合原始画面及存档。

在源码仓库根运行同目录的 test_receipt.py 做离线单测。用 bundle.py 代替 receipt.py，传入上述 --release、--pins 和仓外新 --out 文件名（.zip），可重新生成工具包。测试和制包脚本只在源码仓库使用。
