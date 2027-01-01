# Windows 双游戏窗口验收

[S3 入口](../../../../docs/engineering/PLAY_RUNTIME.md) · [循环](../../../../specs/012-game/evidence/TASK-012-06.md) · [表现](../../../../specs/012-game/evidence/TASK-012-07.md) · [开发会话](../../../../specs/012-game/evidence/TASK-012-09.md)

从仓库根执行。使用同一 SDK 的两个独立工程、预览与导出两档。对照 [S1 的原图和发布目录](../../../../specs/012-game/evidence/TASK-012-04.md)及 S2 的声明。引擎与通用命令行不引用游戏。游戏输入和验收约束放在这里。新建会话只写隔离副本，不改 games 下的工程。

## 准备可核对的输入

- 本批使用 Windows 10 x64、Python 3.15.3、.NET SDK 10.0.405、运行时 10.0.16、MSVC x64 14.52、Windows SDK 10.0.26100、CMake 4.5、Ninja。在 x64 开发者 PowerShell 里运行。Python 脚本要求 3.11 或更高版本。验证离线查看器还要 Node。
- 先按[安装复验](../../loop/install/README.md)取得矩阵目录。也可在核对[本批归档](../../../../docs/engineering/PLAY_RUNTIME.md)后拆开两份 ZIP，分别指向带有 RuntimeSDK、四个会话及 presentation 的目录和独立 CLI。原图、运行时、许可取自同批原始安装物。用[同版工具](../../session/cli/VERIFY.md)验证安装身份。更换安装物需要新的可信摘要。
- [构建程序](build.py)核对实际清单、场景库、项目库、表现库及原生文件。下例的原生文件由本次本地受控编译产生。从他人接收 DLL 时，先与发送方提供的摘要逐项比较。构建清单摘要随输入而变，不能套用其他构建的值。
- 输出路径必须在仓外。窗口操作前独占 Windows-GPU，保留无遮挡的桌面，按[协作约定](../../../../docs/engineering/COLLABORATION.md)办理交接。工程事务工作目录选持有相应文件系统能力的本地 NTFS 卷。以下使用本机 C 盘。一次运行使用一对新目录，失败后保留原目录以便复核。

~~~powershell
$ErrorActionPreference = 'Stop'
$v = 'tests/play/view/desktop'
$w = 'E:/NovaPlaySdk1dc'
$sdk = "$w/验收 01/NovaSDK"
$originals = @("$w/验收 01/Starfall shipping/package", "$w/验收 01/Starport shipping/package")
$net = 'C:/NovaRFFlowRun/private/dotnet.exe'
$matrix = 'E:/NovaS3-typefactory-check/candidate3'
$agent = 'E:/NovaS3-1dc/AgentSDK/nova_agent.py'
$agentPin = 'a15b4caef09438afc0066dd06f680f01aec59aba113466ab872ef20579e943c6'
$runtimePin = '1b56593744b2e8614df142df46db39344d2356c8002552a0dc9ebc96d70f2f42'
$id = [guid]::NewGuid().ToString('N')
$run = "E:/NovaReplay-$id"
$tx = "C:/NovaReplay-$id"
New-Item -ItemType Directory -Path "$run/tmp", $tx | Out-Null
$env:TEMP = "$run/tmp"
$env:TMP = $env:TEMP
$env:TMPDIR = $env:TEMP
python -I -B -S -X utf8 $agent --install-pin $agentPin doctor
if ($LASTEXITCODE) {throw 'agent'}
~~~

## 编译 D3D12 窗口和游戏适配

~~~powershell
$cm = @('-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release')
cmake -S tests/play/view/surface/native -B "$run/surface" @cm "-DNovaSdkRoot=$sdk"
if ($LASTEXITCODE) {throw 'surface configure'}
cmake --build "$run/surface"
if ($LASTEXITCODE) {throw 'surface build'}
foreach ($name in 'effects','ui','glyphs') {
    $project = @{effects='engine/vfx/library'; ui='engine/ui/library'; glyphs='engine/rendering/glyphs'}[$name]
    $options = @()
    if ($name -eq 'ui') {
        $options = @('-DNOVA_UI_BINDING=ON','-DNOVA_UI_CONTROLS=ON','-DNOVA_UI_TEXT_WIN32=ON')
    }
    cmake -S $project -B "$run/build-$name" @cm @options
    if ($LASTEXITCODE) {throw $project}
    cmake --build "$run/build-$name" --parallel 4
    if ($LASTEXITCODE) {throw $project}
    cmake --install "$run/build-$name" --prefix "$run/$name"
    if ($LASTEXITCODE) {throw $project}
}
$native = @("$run/surface/LiveDirect.dll", "$run/effects/bin/NovaEffects.dll", "$run/ui/bin/NovaUiBinding.dll", "$run/glyphs/bin/NovaGlyphs.dll")
$pins = @($native | ForEach-Object { (Get-FileHash -LiteralPath $_ -Algorithm SHA256).Hash.ToLowerInvariant() })
$pins

$built = python -I -B -S -X utf8 "$v/build.py" --matrix $matrix --runtime-pin $runtimePin --dotnet $net --originals @originals --native @native --native-pins @pins --out "$run/host" | ConvertFrom-Json
if ($LASTEXITCODE -or -not $built.ok) { throw 'host build' }
$built | ConvertTo-Json
~~~

[原生窗口](../surface/README.md)负责 Win32、D3D12、像素读回及输入。程序按项目分别装入，出错立即停止该用例。重编译的 PE 文件可能有不同时间戳和路径。留存本次四份摘要和 build.json。

## 逐一实跑与离线复核

~~~powershell
$common = @('--build', "$run/host", '--build-pin', $built.pin)
python -I -B -S -X utf8 "$v/suite.py" record @common --matrix $matrix --agent $agent --agent-pin $agentPin --dotnet $net --out "$run/data" --work "$tx/session"
if ($LASTEXITCODE) {throw 'record'}
python -I -B -S -X utf8 "$v/suite.py" review @common --runs "$run/data" --cold "$run/data" --review "$run/verified.json"
if ($LASTEXITCODE) {throw 'review'}
~~~

[批量入口](suite.py)在开窗前检查 Agent 与创作工具版本。每次只向本次启动的窗口发送定向消息。被遮挡、用户输入或窗口归属变化都会使采集无效。不要强夺焦点。等待桌面空闲后换一对新路径复跑。逐例调试用 [accept.py](accept.py)，查看参数时使用 `python -I -B -S -X utf8 "$v/accept.py" --help`。

| 用例 | 输入和观察 | 核对 |
| --- | --- | --- |
| source 两作 | 选择放置，按许可改源，再撤销 | 当前实例的来源、输入、原图与反向操作 |
| flight 两档 | 机库、错误转场、失败、重玩、暂停、获胜、回库、再次出发 | [驱动](flight_case.py)按帧核对步数、实例和迟到回调 |
| port 预览与 order 两档 | 五档尺寸下切换语言、起降、修改宽度、拒绝及延迟展示 | [可见版本](port_cases.py)与[源事务](ui_case.py)，宽度变化只影响中文地面 |
| cold 两档 | 有意拒绝首帧、隐藏首次提交 | 未确认展示前没有可点击的新版本 |
| plume 两档 | 每档 240 帧，120 Hz | 旧粒子衰减，持续发射两侧均有效，重绘不重复推进 |
| text、list | 多行中文、重复尾键、复用和滚动 | [行、焦点和命中](controls.py)落在正确的业务键上 |

结果目录里每例有 result.json，客户端目录有 observed.json 和采样原件。离线检查目录、文件摘要、闭合的进程、按键边沿与坐标映射、提交和展示、读回和画面对照。核对旧批次时通过 `--pin` 传入既有汇总摘要，避免把已经改过的证据再次登记为初验。下例不会开窗或改动原件。

~~~powershell
$r = 'E:/NovaS3-1dc'
python -I -B -S -X utf8 "$v/suite.py" review --build "$r/host08" --build-pin 70eab37d73fef44dc29a2a5123d5ddcdefcabb12bb04d1df793259878a3e3832 --runs "$r/full06" --cold "$r/cold02" --review "$r/desktop-review.json" --pin 6a0e404b850760cf0b2da3881dbc7e9b5f1e252a06c92f8b1e58bcbb9425ffcf
if ($LASTEXITCODE) {throw 'archived run'}
~~~

复核当前交接批次时直接指向以下目录。校验包括实际装入目录中程序与贴图的字节、input.json 参数、replies.jsonl 的逐条回执、启动和结束状态、完整的冷启动顺序与每个必需采样。初次记录才省略 `--pin`，须写到新的仓外汇总。空摘要、错误格式和重复指定摘要均会终止。

~~~powershell
$batch = 'E:/NovaS3-1dc/LiveRun-10'
python -I -B -S -X utf8 "$v/suite.py" review --build "$batch/host" --build-pin 7c7218da52ff0d2ac0d34a779e2fb59efa8c56916ca36bc4c41ff1462c1ae2a9 --runs "$batch/data" --cold "$batch/data" --review "$batch/verified.json" --pin 018bf39d5162d303e772b9ff78bbe49845011cf8be418a8c94de434a12b20aae
if ($LASTEXITCODE) {throw 'sealed window evidence'}
~~~

## 查看画面和验证试玩包

[查看器](../reports/README.md)从主用例抽取 208 组帧，包含失败和保留旧图，首帧冷启动另由批量入口核对。页面可离线打开。目录不存在时先执行上面的 record。

~~~powershell
$report = 'tests/play/view/reports'
python -I -B -S -X utf8 "$report/show.py" --roots "$run/data" --out "$run/Showcase.html"
if ($LASTEXITCODE) {throw 'page'}
python -I -B -S -X utf8 "$report/test_show.py" --roots "$run/data" --report "$run/Showcase.html"
if ($LASTEXITCODE) {throw 'pixels'}
node "$report/check_viewer.cjs" "$run/Showcase.html"
if ($LASTEXITCODE) {throw 'page interaction'}
~~~

[导出](variants.py)在新副本按受限流程调整 18 号飞船与中文地面按钮。按原 SDK 导出后独立读回。成功后[组包](bundle.py)，从归档解压，直接启动两款程序。[验证](trial_check.py)核对打包清单、实装私有运行时、实时绘制和受控按键回放。

~~~powershell
$variants = python -I -B -S -X utf8 "$v/variants.py" @common --dotnet $net --matrix $matrix --out "$run/edited" --work "$tx/edited" | ConvertFrom-Json
if ($LASTEXITCODE -or -not $variants.ok) {throw 'variants'}
$trials = python -I -B -S -X utf8 "$v/bundle.py" @common --variants "$run/edited" --variants-pin $variants.pin --licenses "$sdk/licenses" --originals @originals --out "$run/trials" | ConvertFrom-Json
if ($LASTEXITCODE -or -not $trials.pin) {throw 'trials'}
python -I -B -S -X utf8 "$v/trial_check.py" --trials "$run/trials" --pin $trials.pin --out "$run/check"
if ($LASTEXITCODE) {throw 'check'}
~~~

要按双击打开的路径验证，另在空闲的独占桌面使用[无参数实测](trial_live.py)。它依次启动两个前台窗口，不切换其他应用，不要求系统键鼠注入。用定向消息操作本次进程，按实际时钟等待，仅读窗口可见区域。用户操作、窗口遮挡、失焦、被系统拒绝前台或错过时间点会中断本轮。两次联跑约需 40 秒。游戏结束时以 WM_CLOSE 正常关闭。此项与上面的逐帧指令回放分开记数。

~~~powershell
python -I -B -S -X utf8 "$v/trial_live.py" --trials "$run/trials" --pin $trials.pin --out "$run/realtime"
if ($LASTEXITCODE) {throw 'real-time client'}
~~~

按住左键后退出另用[退出测试](trial_exits.py)。每款依次验证 Esc、系统实际最小化、取消模式、捕获变化和失焦。其余事件都使用本次窗口的定向消息。正常中断应为退出码 0。另用一次重复按下作为负例，确认退出码 2 和明确的拒绝原因。

~~~powershell
python -I -B -S -X utf8 "$v/trial_exits.py" --trials "$run/trials" --pin $trials.pin --out "$run/exits"
if ($LASTEXITCODE) {throw 'exit and cancel'}
~~~

试玩程序可在解压目录直接双击，操作见包内「试玩说明.txt」。它们保留测试控制入口。星潮的成功事件用于测试星光，独立[模拟结算](../../settlement/README.md)只在测试目录运行。不能用开发包替代正式游戏 A、后制 B、异机复验或正式发行。

## 重建独立查询示例

只想试用时直接按[压缩包内说明](EXAMPLE.md)操作。生产此示例需先按上面步骤以同一套输入完成 host、edited、trials。还需取得与本次构建相同的两个原始 ZIP。核对[交付表](../../../../docs/engineering/PLAY_RUNTIME.md)中的 SHA-256，并检查新副本各自的 changes.json。只应变化场景与身份表。以下沿用本轮压缩包和已核对的源改动，build、variants、trials 的摘要来自本次执行结果。

~~~powershell
$managedZip = 'E:/NovaS3-typefactory-check/NovaManaged-S3-candidate3.zip'
$managedSha = '75d154778c171d7c36aa259245136c568a015349cf5832a5ff0c3bdbd7083cd6'
$agentZip = 'E:/NovaS3-1dc/AgentRelease/NovaAgent.zip'
$agentSha = 'fec48d860be9577c7e890f00676944afaca435e4417e12df197d4e5b7f1a3967'
$sourceDigests = @('2d3ee9daa93b7311a50fcec8c10076d01506477878cbc9416ce42253c1cfb52d',
                   '198440c80554265a66b5b9066ceb687822cbc70b9aa3801fdaa9172327434ff6')
$inputArgs = @('--matrix', $managedZip, '--matrix-pin', $managedSha, '--agent', $agentZip, '--agent-pin', $agentSha,
               '--variants', "$run/edited", '--variants-pin', $variants.pin, '--work', "$tx/edited",
               '--trials', "$run/trials", '--trials-pin', $trials.pin, '--dotnet', $net, '--out', "$run/Inspect")
$example = python -I -B -S -X utf8 "$v/make_example.py" @common @inputArgs --changes-pins @sourceDigests | ConvertFrom-Json
if ($LASTEXITCODE -or -not $example.manifest) {throw 'inspect example'}
$archive = Join-Path "$run/Inspect" $example.archive.file
if ((Get-FileHash -LiteralPath $archive).Hash -ne $example.archive.pin) {throw 'wrong ZIP'}
Expand-Archive -LiteralPath $archive -DestinationPath "$run/接收"
$inspect = "$run/接收/Nova-S3-Inspect/inspect_scene.py"
python -I -B -S -X utf8 $inspect Starfall --out "$tx/read-fall" --pin $example.manifest
if ($LASTEXITCODE) {throw 'read'}
python -I -B -S -X utf8 $inspect Starport --show --out "$tx/view-port" --pin $example.manifest
if ($LASTEXITCODE) {throw 'view'}
~~~

[组包器](make_example.py)从原归档选取运行库和两份预览会话，保留完整接收版 Agent。逐个比对场景、私有运行时、已编译预览、贴图包和命中遮罩的来源。包内验收驱动仅服务此开发示例。原始建包机回执、授权、编辑历史以及验收图片均不入包。

[只读查询](inspect_scene.py)从原始 16 号继承值开始，再对照试玩副本中新建的 18 号。按[说明](EXAMPLE.md)提供外部场景即可复查同一个 18 号的另一个值。每份输入都开启独立会话，原包与工作副本分别核对。屏幕、读回、输入点和像素中心查询必须对应同一帧及同一观测。运行时来源查被选实例。星港的宽度 1、2、3 是逻辑点与像素中心不等价的实测边界。图文页由[本地生成器](../reports/scene_card.py)写到本次输出目录。

复查私有运行时时，用新解压的目录和新输出路径。只在本次 PowerShell 会话设置 `DOTNET_HOST_TRACE=1` 和指向新日志的 `DOTNET_HOST_TRACEFILE`。在每份输入的记录中核对 hostfxr.dll、hostpolicy.dll 和 coreclr.dll 的实际载入路径，再与 sample.json 核对各文件摘要。[实机示例证据](../../../../specs/012-game/evidence/TASK-012-09.md)区分通常采集和启用跟踪后的复测。

## 游戏团队交接包

[组包脚本](handoff.py)只接收核对过的两作试玩、当次示例和离线回看页，以及五份独立查询的结果目录。前两份用[示例](EXAMPLE.md)中的速度 120、宽度 400。另在不同副本里将星港宽度分别改成 1、2、3。对每次调用保留 result.json 和它在终端返回的 pin。入口和所有链接都相对当前目录。只包入已发布的三个 ZIP、回看页、五组图文、入口与校验信息，排除绝对路径的内部会话记录和写入授权。

以下复用本轮已核对的输入，将输出换成新的仓外目录即可。全量重跑时，新的会话摘要也必须随本次的实际输出更新。

~~~powershell
$batch='E:/NovaS3-1dc/LiveRun-10'
$scenes='C:/NovaS3-1dc/LiveRun-10'
$v='tests/play/view/desktop'
$sources=@("$scenes/Inspect02/Starfall","$scenes/Inspect02/Starport","$scenes/Edge02/Starport-1","$scenes/Edge02/Starport-2","$scenes/Edge02/Starport-3")
$pins=@('8449661e970576e83b2a61837a68f4d3de4a18a58c739513c91d9d8bec3f1487',
        '62572e72d327a984872025cdcfe27befa95b17af0620325e4ec8feb4794afe3a',
        '44e3c0da146b34293be57491c5542bad3a11b884a011888da3bafd49acf46770',
        'be149321925196845815b2b882adc71f310a8afb667d9c921e88ae360042ba91',
        'bcb6ee650b1442c592a8ffbb15932a61aecb4edb1565d7278b26631a20cc803c')
$inputs=@('--trials', "$batch/trials", '--trials-pin', '6cc880c9967bbd40482a197f331215385e201509896c3350c67b8dd185e6c9fd',
          '--example', "$batch/Inspect02/Nova-S3-Inspect.zip", '--example-pin', '3b42490e3b26e2374caf7a2b0882dd5eea24edd95b26cb958d302ee11dc50c75',
          '--showcase', "$batch/Showcase.html", '--showcase-pin', '60c8a4bc2fafef0c01c1a19410a9599dbe53a3f488f055987c3d9ed1a10d8500')
$out=Join-Path 'E:/' ('Nova-Delivery-' + [guid]::NewGuid().ToString('N'))
python -I -B -S -X utf8 "$v/handoff.py" @inputs --cards @sources --card-pins @pins --out $out
if($LASTEXITCODE){throw 'handoff'}
~~~

完整解压后打开 `Start.html`。`handoff.json` 给出文件列表、试玩档、工具入口、来源和像素查询。工具自行创建新会话。报告里的历史点和帧不能作为新操作的授权。复验本轮[已交出的成品](../../../../docs/engineering/PLAY_RUNTIME.md)时先按发送方的摘要核对总 ZIP，再在已解压的 `Nova-S3-Windows` 下检查原件。

~~~powershell
Get-Content -LiteralPath ./SHA256SUMS.txt | ForEach-Object {
    $want, $file = $_ -split '  ',2
    if ((Get-FileHash -LiteralPath $file).Hash -ne $want) {throw $file}
}
~~~
