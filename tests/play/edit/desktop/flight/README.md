# 星潮机库的可见预览

[GameView](GameView.cs) 在新的 World 中调用[场景客户端](../../../../../sdk/packaging/authoring/SceneClient/ProjectScene.cs)，从真正的 `Starfall.Thruster` 读速度和位置。调用方只在收到完整的提交、呈现、读回回执后执行 `Accept()`。加载失败保留旧图。主动放弃候选可调用 `Discard()`。每次加载独立记录起点，半秒用 `ElapsedNs = 500000000`，暂停和重读用零。预览不改变正式战斗时钟。

[检修跑道](HangarArt.cs) 使用[原作纹理表](../../../../../games/Starfall/nova.project.json)的 0、1、2、5、6 槽。三条跑道编号、灯色和船身色跟随放置，纵向顺序跟随 `children`。画面为 960 × 540，三行中心从上到下为 126、270、414，横向中心为 `320 + 实际位移`。船体命令的标签为 2000 加放置号，暗影单独绘制。每帧上限 128 条。

## 核对读回

同一次加载先静止，再前进半秒，最后用零时长重绘。比较同一身份在不同帧的驾驶舱，整数中心时取半开区域 `[x-18,x+22) × [y-9,y+9)`。原图的这 720 个像素都不透明。可以把正确水平位移的比对和左右各错一像素的结果一起保留。默认速度 15 产生半像素位置，单独核对实际坐标与采样。只改第三架的速度时，前两条跑道应保持原画面。

## 仅验证 CPU 绘制命令

[CheckFrames](cpu/CheckFrames.cs) 可独立复验 14 种机库状态、单像素位移、暂停重绘、放弃候选和非法速度重开。测试只复制[宿主工程文件](../Live.csproj)，入口为检查程序，全程无窗口。它没有任何屏幕回执。

从仓库根运行。用 `$cases` 指定[机库编辑测试](../../hangar/README.md)的输出目录，`$pin` 指定该轮核准的 `result.json` SHA-256 小写值。用 `$builds` 指定同一 SDK 的 `preview-Starfall`、`pack-Starfall` 所在目录，`$dotnet` 指向 .NET 10，`$out` 指向仓外全新绝对路径。

```powershell
$base = 'tests/play/edit/desktop'
New-Item -ItemType Directory -Path "$out/feed" | Out-Null
foreach ($mode in 'preview', 'pack') {
    $src = "$out/$mode/src"
    New-Item -ItemType Directory -Path $src | Out-Null
    Copy-Item -LiteralPath "$base/Live.csproj", "$base/flight/GameView.cs", "$base/flight/HangarArt.cs", "$base/flight/cpu/CheckFrames.cs", "sdk/packaging/authoring/SceneClient/ProjectScene.cs" -Destination $src
    & $dotnet build "$src/Live.csproj" -c Release --disable-build-servers --artifacts-path "$out/$mode/build" --output "$out/$mode/app" -m:1 -p:UseSharedCompilation=false -p:Game=Starfall "-p:Profile=$mode" "-p:TypeBin=$builds/$mode-Starfall/bin" --source "$out/feed"
    if ($LASTEXITCODE -ne 0) { throw "Build failed for $mode" }
    & $dotnet "$out/$mode/app/Live.dll" $cases $pin | Set-Content -Encoding utf8 -LiteralPath "$out/$mode/checks.json"
    if ($LASTEXITCODE -ne 0) { throw "Frame checks failed for $mode" }
}
$hashes = Get-FileHash -Algorithm SHA256 -LiteralPath "$out/preview/checks.json", "$out/pack/checks.json"
if ($hashes[0].Hash -ne $hashes[1].Hash) { throw 'Drawing commands differ' }
```
