# Windows 双游戏同批更新验收

仅限内部复核。核对独立交接的 kit.zip 和 release.json 摘要后，将 kit 解压目录、release 和 release.json 放在同一父目录。向玩家先分发本作 A 和工具，A 首帧后再交同款 B，参见工具包内 GUIDE.md。不能混用其他批次的工具、安装或证据。

## 独立复核

在解压的 kit 目录运行。需要 Windows x64、Python 3.11+ x64、D3D12、VC++ x64 运行库和 Microsoft.NETCore.App 10.0.16 x64。将 $net 换成含该运行时的可信 dotnet.exe。使用仓外短路径和全新的输出目录。

~~~powershell
$parent = Split-Path (Get-Location).Path -Parent
$net = (Get-Command dotnet.exe -CommandType Application).Source
& $net --list-runtimes
$source = @('--release', "$parent/release", '--pins', "$parent/release.json")
$tool = './tests/play/desktop/receipt/receipt.py'
$measure = './tests/play/desktop/metrics/measure.py'
python -I -B -S -X utf8 $tool verify @source
if ($LASTEXITCODE) { throw '输入未通过' }
python -I -B -S -X utf8 $tool prepare @source --dotnet $net --out "$parent/check01"
if ($LASTEXITCODE) { throw '安装未通过' }
~~~

仅在独占桌面和 GPU 后执行。保持窗口无遮挡，不操作键鼠。每款先在 A 运行时接受并暂存同款 B，关闭 A、移走 B 压缩包再冷启两次。保管控制台的 reviewPin 和 metricsPin。失败保留现场，换新目录重试。

~~~powershell
$run = "$parent/run01"
$counters = "$parent/counters01"
python -I -B -S -X utf8 $measure live @source --metrics $counters --dotnet $net --out $run --exclusive-desktop
if ($LASTEXITCODE) { throw '保留首次失败' }
~~~

复核人凭独立收到的摘要、原始目录及同批工具复算，不从待验目录现算摘要替代。

~~~powershell
$reviewPin = '<独立收到的收据摘要>'
$metricsPin = '<独立收到的计数摘要>'
python -I -B -S -O -X utf8 $tool replay @source --evidence "$run/evidence" --review "$run/review.json" --review-pin $reviewPin
if ($LASTEXITCODE) { throw '收据复核失败' }
python -I -B -S -O -X utf8 $measure verify --metrics $counters --out $run --report-pin $metricsPin
if ($LASTEXITCODE) { throw '进程计数复核失败' }
~~~

只统计对应进程的工作集、提交峰值与 CPU 时间。三次启动的工作负载不同。未测实际显示间隔、GC 和完整分配。工具不切断网络，不确认异机和物理断网。

## 仓内制包

在仓库根执行 python -I -B -S -X utf8 tests/play/desktop/paired_delivery/pair.py --help。传入 --sealed 和封存 --receipt-pin。--installs 按档位和游戏名组织，--projects 和 --overlays 分别按游戏名。--issuer 仅含四份公开编译产物，--issuer-pin 为规范文件表摘要。--dotnet 指可信 x64 运行时。--out 指仓外新目录。重复四次 --update，依次填游戏名、档位、含 candidate 和 update.json 的目录及独立交接的 update.json 摘要。

四档原件和更新通过后，工具重制两套五件包，执行 18 组离线检查。只在独立导出的复验器副本中固定新交接单摘要，原工具仍只认旧批次。只交付 kit.zip、release 和 release.json。矩阵、重制目录及签发材料留在构建机。
