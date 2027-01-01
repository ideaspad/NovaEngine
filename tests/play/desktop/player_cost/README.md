# Windows 玩家档配对测量

对应 [PLROUND-03](../../../../specs/012-game/work.md)。保持安装、宿主、业务模块和输入路线不变。开发档编辑计时见 [reload](../../flow/reload/README.md)，诊断宿主另见 [performance](../performance/README.md)。

## 运行

在项目根使用 Windows x64、Python 3.11+ x64。先按[更新路线](../updated_routes/README.md)核实公开交接单、独立摘要和封存原件。按[运行时计数器](../runtime_counters/README.md)复建并核对采集器，按[显示计时](../display_timing/README.md)准备 PresentMon。只观测本次测试启动的进程与窗口。工具使用交接单中的 dotnet 和签发工具校验原件。每款用新的仓外输出目录。

~~~powershell
$tool = 'tests/play/desktop/player_cost'
$shared = @('--public', $public, '--pin', $publicPin, '--oracle', $cards, '--out', $out)
$env:NOVA_TEST_PLAYER_FOCUS = 'restore'
python -I -B -S -X utf8 "$tool/run.py" live Starfall @shared --reader $reader --presentmon $presentmon --exclusive-desktop
if ($LASTEXITCODE) { throw '保留本次失败，换新目录重试' }
~~~

$cards 指向原始操作卡目录，$reader 指向 ReadCounters.dll，$presentmon 指向便携可执行程序。实测前预约 Windows-GPU 与前台，保持键鼠空闲。星港把 Starfall 换成 Starport。另存最后一行输出的 pin 作为 $reportPin。下列复核不启动游戏。

~~~powershell
python -I -B -S -O -X utf8 "$tool/run.py" replay Starfall @shared --report-pin $reportPin
if ($LASTEXITCODE) { throw '未通过原路线及计数核对' }
python -I -B -S -O -X utf8 "$tool/compare.py" --out $out --report-pin $reportPin
python -I -B -S -O -X utf8 -m unittest discover -s $tool
~~~

## 星港可见缩放链

对直接向 540 × 900 客户区呈现的 1080 × 1800 星港玩家包，先按[整数缩放验证](../scaled_player/README.md)取得同批 A 安装的像素证据。独立保管 `build.json` 和 `pixels.json` 的 SHA-256。`$buildDir` 含原始构建及 `app`，`$pixelsDir` 含三组像素原件。使用新的仓外输出目录，`$shared` 改用星港操作卡与该目录。三个步骤都传入同一组证据。

~~~powershell
$visible = @('--visible-build', $buildDir, '--build-pin', $buildPin, '--pixels', $pixelsDir, '--pixels-pin', $pixelsPin)
python -I -B -S -X utf8 "$tool/run.py" live Starport @shared @visible --reader $reader --presentmon $presentmon --exclusive-desktop
if ($LASTEXITCODE) { throw '保留本次失败，换新目录重试' }
# 将本次签收的报告摘要单独保管为 $reportPin
python -I -B -S -O -X utf8 "$tool/run.py" replay Starport @shared @visible --report-pin $reportPin
if ($LASTEXITCODE) { throw '未通过原路线及计数核对' }
python -I -B -S -O -X utf8 "$tool/compare.py" --out $out --report-pin $reportPin @visible
~~~

采集和复验要求构建摘要与公开交接单中星港 pack 的记录一致。三次进程都从同一套 A 安装启动，baseline 和 staged 核对 A 业务，cold 核对已更新的 B 业务。按[显示证据规则](../display_timing/README.md)核对每个窗口的实际加载模块、健康回执、像素、单进程和单交换链。显式采集时关闭合成捕获及客户区轮询。比较命令使用独立确认过的配对报告摘要，再次核对三个窗口，只比较 baseline 和 cold 的相同动作。

证据必须从采集开始绑定。未传四项参数时沿用原采集方式，旧记录不能事后追加可见链证明。星潮和零参数预览不接受该组选项。原件不符、未知显示时间、显示次序异常、动作跨暂停或可用样本不足时，比较报错并保留原始记录，不补帧或改用其他窗口数据。

## 比较范围

- 星潮两次新档八水晶，从按下发射到再次出发。星港 baseline 和 cold 从切换中文到落稳，staged 窗仅作中间更新验证。先核对同一画布、客户区、操作名、操作类型和逻辑坐标，保留整窗原样本。
- 进程 CPU 取运行时计数器就绪后至收尾前的增量，工作集和提交峰值覆盖整个进程。托管分配、回收次数和暂停取包围操作区间的两次累计采样之差，附采样边界偏差。计数包含观测开销。
- 用 QPC 时间筛选区间内相邻样本，列出 P50、P95、P99、最大值和首尾缺口。直显窗口和已核验的星港可见缩放链按系统显示戳裁剪 `osDisplay`，提交与丢帧按调用时刻统计。已知丢帧不生成显示戳，保留前后实际显示之间的完整间隔。旧缩放记录另列合成捕获或客户区变化观测。所有结果都无法证明物理显示时刻。
- [trial.py](trial.py) 仅用于修复后重建的星潮试装包。独立的 JSON 配置含 app、candidate、dotnet、issuer、trust、sdk_pin 六个公开字段，对应 update.Live 的构造输入。原封存收据不适用于此安装。每个新档选 a7、a8、b7 或 b8。

~~~powershell
$trial = @('--config', $config, '--pin', $configPin, '--out', $trialOut, '--oracle', $cards)
python -I -B -S -X utf8 "$tool/trial.py" live a7 @trial --exclusive-desktop
python -I -B -S -O -X utf8 "$tool/trial.py" replay a7 @trial --report-pin $trialPin
~~~
