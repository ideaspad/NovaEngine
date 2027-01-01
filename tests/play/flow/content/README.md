# PLRACE 的场景与纹理复核

[内容拼装](../../../../sdk/packaging/application/content/README.md)从同一安装与一个工程生成两档。这里为两款工程各做一次验证，比较同一场景声明和工厂，交叉替换读取器。使用 Python 3.11+、Windows x64 与 .NET SDK 10.0.405。每次选新的仓外目录。以下 PowerShell 示例从仓库根执行。

~~~powershell
$test = 'tests/play/flow/content'
python -I -B -S -X utf8 -m unittest discover -s $test -p 'test_*.py'
$sdk = (Resolve-Path (Read-Host '统一 SDK 根目录')).Path
$sdkPin = (Read-Host '核对过的 application-sdk.json SHA-256').Trim().ToLowerInvariant()
$dotnet = (Resolve-Path (Read-Host '.NET 10 的 dotnet.exe')).Path
$run = Join-Path $env:TEMP ('正式内容 ' + [guid]::NewGuid().ToString('N'))
$kit = python -I -B -S -X utf8 "$sdk/kit/verify.py" --sdk-pin $sdkPin | ConvertFrom-Json
if ($LASTEXITCODE -or !$kit.ok) { throw 'SDK verification failed' }
foreach ($game in 'Starfall', 'Starport') {
    foreach ($profile in 'preview', 'pack') {
        $folder = "$run/matrix/$game-$profile"
        python -I -B -S -X utf8 "$sdk/content/prepare.py" --windows "$sdk/NovaSDK" --windows-pin $kit.sourcePin --runtime "$sdk/RuntimeSDK" --runtime-pin $kit.runtimePin --project "games/$game" --profile $profile --dotnet $dotnet --out $folder
        if ($LASTEXITCODE) { throw "prepare $game $profile" }
    }
}
python -I -B -S -X utf8 "$test/prove.py" --matrix "$run/matrix" --dotnet $dotnet --out "$run/proof" --require-player-library
if ($LASTEXITCODE) { throw 'reader mismatch' }
~~~

复核在新的可丢弃副本里使用游戏交付的十个 DLL。开发档执行原有场景命令。新玩家档把[原命令源码](../../../../sdk/packaging/authoring/SceneClient/Program.cs)单独编成测试入口，只引用实际交付的场景库。测试入口先确认库没有 CLR 入口点和 `Nova.Authoring.Program`，再加载场景。首次读回必须与会话的 `read.json` 完全一致。报告的 `player` 项分别记录交付库、创作命令、独立测试入口与原始读回的摘要。测试入口和构建中间件只在验证目录中生成。

每档检查三次混用。换另一档的 `Nova.Assets.dll` 应报 `reader_profile_mismatch`，换另一档的 `Nova.SceneAssets.dll` 应报 `adapter_profile_mismatch`，换另一游戏同档的场景适配器应报 `adapter_digest_mismatch`。每次都原路恢复，重跑同一输入。

开发副本额外只改放置 18 的 JSON。星潮前三架速度按身份依次为 40、40、80，半秒位移 20、20、40。星港只将中文地面升空宽度从 378 改到 420。还原后值和文件均须恢复。共 32 次启动，各次 JSON、退出码和摘要保存在 proof/。命令只查场景、DLL、源图摘要和交付纹理槽。真实显示、鼠标、游戏结算和发布包的签名由宿主与设备验收另行复核。

## 核对实际构建的交付物

已有四个应用构建目录时，用 `--builds` 加各自的 `build.json` 独立摘要取代 `--matrix`。保留各目录的 app/、ZIP 和 work/content/。复核器先比对制品、原始会话、实际交付的库与内容，再运行相同的场景检查。用例会写自己的副本，不修改玩家的安装。输入路径的顺序任意，摘要须按相同顺序提供。此处 `$folders` 和 `$pins` 均为长度四的数组。

~~~powershell
python -I -B -S -X utf8 "$test/prove.py" --dotnet $dotnet --builds @folders --pins @pins --out "$run/delivery" --require-player-library
~~~

复算历史交付时可省略 `--require-player-library`。仅当玩家档与原会话的 `SceneClient.dll` 摘要相同，才按旧版命令入口复测。旧批次通过场景读取只说明历史结果可复核。新批次必须保留严格检查，不能复用旧批次的证据或签发材料。
