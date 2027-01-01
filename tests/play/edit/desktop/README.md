# 在真实 Windows 窗口核对编辑结果

[编辑契约](../../../../specs/012-game/contracts/edit.md) · [本轮证据](../../../../specs/012-game/evidence/TASK-012-05.md) · [创作工具复建](../../../../docs/engineering/PLAY_AUTHORING.md) · [原作窗口流程](../../../../docs/engineering/PLAY_SDK.md)

[准备程序](prepare.py)把一套安装物编译为两种独立配置。[控制程序](capture.py)只向自己启动且可见的 HWND 发送 Win32 左键消息，时间步由测试指定。[应用](Program.cs)驱动 C# World、业务或预览逻辑与真实的 D3D12 提交、读回和展示。每帧另从桌面捕获可见客户区，记录原始 P6、RGBA、提交回执、绘制命令和输入边。脚本不控制桌面指针，不改其他程序的窗口。实际鼠标、移动端手势、自然帧率和其他机器需分别验证。

- 星潮使用[独立机库](flight/README.md)和原作纹理。960 × 540，按放置身份显示飞船，以真实 `Thruster.Update` 决定位移。没有切入原作战斗。
- 星港使用[原作控制逻辑的隔离副本](../portplay/README.md)，只让右键尺寸和来源接入场景。432 × 720 对应 1080 × 1800，完整按下和释放测试点 (404, 612) 与 (408, 612) 对应设计坐标 (1010, 1530) 和 (1020, 1530)。
- 两档都挂载 S1 原作的已核对纹理包，走 `Nova::Direct`。直读与脱源仅指两份结构化场景。纹理源直读、会话反查、游戏内编辑器和完整玩家流程分别验收。

## 先只读重放

已有原始记录即可执行。把 `$runs` 指向一个留存批次。以下选择最终成功轮次，未完成的目录原地保留。复跑时取各自通过且有 `capture.json` 的目录，优先比对交接给你的 SHA-256。`--out` 必须指向尚不存在的文件。脚本不需要连接游戏进程。

~~~powershell
$test = 'tests/play/edit/desktop'
$runs = (Resolve-Path -LiteralPath (Read-Host '含六份封存记录的目录')).Path
$paths = @()
foreach ($g in 'Starfall','Starport') {
    $attempt = if ($g -eq 'Starport') { '03' } else { '01' }
    $preview = "$runs/preview-$g-$attempt"
    $cold = "$runs/cold-$g-01"
    $pack = "$runs/pack-$g-01"
    python -I -B -S -X utf8 "$test/review.py" --preview $preview --cold $cold --pack $pack
    if ($LASTEXITCODE) { throw "复验失败 $g" }
    $paths += @($preview,$cold,$pack)
}
$html = Join-Path ([IO.Path]::GetTempPath()) ('Nova-' + [guid]::NewGuid().ToString('N') + '.html')
python -I -B -S -X utf8 "$test/report.py" --runs @paths --out $html
if ($LASTEXITCODE) { throw '报告生成失败' }
$html
~~~

[复核](review.py)读取完整清单，检查请求、批准、回执和进程退出，再核对每个可见 RGB 样本。机身位置用 40 × 18 像素不透明区域平移比对，错一像素应失败。按钮改宽只允许指定矩形内部变化。预览中第一次切中文时尚未编辑，冷启后的第一次切中文已带新值。源与包的全帧一致性用同一最终版本重开后比较。每组 `review.py` 可另加 `--out "$runs/$g.json"` 落盘。已保存两份复核结果时，设置环境变量 `NOVA_PLAY_EDIT_CAPTURES` 指向该目录，可在单测中按摘要复放全部记录。

## 从指定安装物重建

按[创作工具指南](../../../../docs/engineering/PLAY_AUTHORING.md)运行第 1、3 节。使用 x64 MSVC 开发者 PowerShell、CMake、Ninja。将 S1 的两份 `original/*-Original-Windows-x64.zip` 解到同一新目录，各有 `Starfall-Original/` 和 `Starport-Original/`。验收固定这次 S1 的原始回执和纹理，不接受改版或临时拼凑的应用树。

~~~powershell
$test = 'tests/play/edit/desktop'
$original = (Resolve-Path -LiteralPath (Read-Host '原作两份玩家目录的上层')).Path
cmake -S "$test/native" -B "$r/native" -G Ninja -DCMAKE_BUILD_TYPE=Release "-DNovaSdkRoot=$s1"
if ($LASTEXITCODE) { throw '原生配置失败' }
cmake --build "$r/native"
if ($LASTEXITCODE) { throw '原生编译失败' }
$native = "$r/native/LiveDirect.dll"
$nativePin = (Get-FileHash -LiteralPath $native).Hash.ToLowerInvariant()
$prepared = @{}
foreach ($g in 'Starfall','Starport') {
    $prepared[$g] = Invoke-NovaProducer "$test/prepare.py" --game $g --original "$original/$g-Original" --native $native --native-pin $nativePin --sdk $pr --sdk-pin $projectPin --builds $pub --builds-pin $matrixPin --dotnet $net --scene-client "$kit/SceneClient/ProjectScene.cs" --out "$r/live/$g"
}
~~~

[原生适配器](native/live_direct.cpp)只从安装目录的 Runtime、Resources 和 Direct 目标链接。按 [C++ 边界](../../../../docs/engineering/CPP_STYLE.md)分别检查自有代码、公开头和最终映射。构建物中两个档位各自持有配套的六个托管库，`build.json` 记录编译源、纹理与制品字节。修改任意一份输入须重新核对回执。

## 实机操作

本段会打开窗口。先按[共享规程](../../../../docs/engineering/COLLABORATION.md)占用本机图形时段，保证桌面无遮挡。只能用两份新开的隔离工程。`--allow-test-edits` 在测试副本中自动批准预定的写入，包括短暂模拟一次非法外部保存，禁止对日常工作目录使用。遮挡、失去焦点、意外输入或 Esc 会终止当前实例。保存失败目录，排除原因后在新目录重新开始，用户中止时停止后续操作。

~~~powershell
$checks = (New-Item -ItemType Directory "$r/window-checks").FullName
$runs = (New-Item -ItemType Directory "$r/windows").FullName
foreach ($g in 'Starfall','Starport') {
    $dev = Invoke-NovaProducer $nova --install-pin $kitPin open --dotnet $net --project "./games/authoring/$g" --out "$checks/$g"
    $dev | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath "$checks/$g.json" -Encoding utf8NoBOM
    $common = @('--kit',$kit,'--kit-pin',$kitPin,'--dotnet',$net,'--build',"$r/live/$g",'--build-pin',$prepared[$g].pin)
    $source = @('--session',$dev.session,'--pin',$dev.pin,'--baseline',"$pub/preview-$g")
    $preview = "$runs/preview-$g-01"
    $cold = "$runs/cold-$g-01"
    $pack = "$runs/pack-$g-01"
    $edit = Invoke-NovaProducer "$test/capture.py" @common @source --out $preview --allow-test-edits
    $ship = Invoke-NovaProducer $nova --install-pin $kitPin export --dotnet $net --project $dev.project --out "$checks/$g-Check"
    $ship | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath "$checks/$g-Check.json" -Encoding utf8NoBOM
    Invoke-NovaProducer "$test/capture.py" @common @source --out $cold --final $preview --final-pin $edit.pin
    Invoke-NovaProducer "$test/capture.py" @common --session $ship.session --pin $ship.pin --out $pack
    Invoke-NovaProducer "$test/review.py" --preview $preview --cold $cold --pack $pack --out "$runs/$g.json"
}
~~~

`preview` 改源，`cold` 只读精确的改后状态，`pack` 只读发行内容。分别留存首个失败、各版命令响应和三个原始回执。目录交给独立复核者时应一并提供 `$prepared`、前后会话、应用输入、原始运行记录及其外部摘要。
