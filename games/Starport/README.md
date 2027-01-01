# STARPORT 星港

点左侧“中文”或“EN”切换语言。右侧 LAUNCH 或“升空”点火，LAND 或“降落”返回。空中仍可切换语言。两个按钮中心为视口宽的 25% 和 75%，高的 85%。

[工程清单](nova.project.json) 指定竖屏和两套素材。[Starport.csproj](Starport.csproj) 递归编译 `Scripts/` 下的 C# 文件。在 [Scripts/Game.cs](Scripts/Game.cs) 修改交互、布局、升降曲线和喷焰。标题和按钮文字直接使用预绘图片。

## 用独立的 Windows SDK 运行

将 `Starport/` 与 `NovaSDK/` 解压到同一目录。按 `NovaSDK/README.md` 第 1 节核对安装摘要、.NET 10 和 x64 开发者终端。只使用这款游戏时将手册中的 `$games` 设为 `@('Starport')`。无需取得引擎仓库或另一款游戏。以下命令从上述两个目录的共同上级运行。

~~~powershell
$nova = '.\NovaSDK\nova.py'
$project = (Resolve-Path '.\Starport').Path
python -B $nova inspect --project $project
if ($LASTEXITCODE) { throw '工程检查失败' }
$out = Join-Path $PWD ('Starport-dev-' + [guid]::NewGuid().ToString('N'))
$json = python -B $nova build --project $project --profile development --dotnet (Get-Command dotnet.exe).Source --out $out
if ($LASTEXITCODE) { throw ($json -join "`n") }
$build = ($json | ConvertFrom-Json).result
python -B $nova run --package $build.package --pin $build.receipt
~~~

竖屏窗口默认 432 × 720。在 `Scripts/Game.cs:13` 调试入口。要创建工作区、试改业务、调试或导出玩家包，继续按随包手册操作。下文涉及引擎仓库的链接和命令供仓内开发使用。

## 在引擎仓库内准备 Android 内容

[Assets](Assets/) 中的两套 PNG 随仓库提供，构建无需旧 APK。以下命令在 NovaEngine 仓库根目录执行，只准备 Android 开发档的游戏源码和内容。系统临时目录须在仓库外。

```powershell
$run = Join-Path $env:TEMP ("Starport-" + [guid]::NewGuid().ToString('N'))
python -B tools/project_builder/nova_game.py inspect --project games/Starport
if ($LASTEXITCODE) { throw '请检查星港工程清单和源码' }
python -B tools/project_builder/nova_game.py prepare --project games/Starport --target android --profile development --jobs 2 --out $run
if ($LASTEXITCODE) { throw '请检查星港源码和两套素材' }
$game = "$run/game"
$pair = "$run/content/android/development"
$pins = Get-Content -Raw "$pair/pins.json" | ConvertFrom-Json
```

默认组装读取仓库语言源。使用已安装的同版 Android SDK 时，在 `prepare` 命令末尾加上 `--language` 和相应的 `NovaLanguage` 目录。生成的 `Game.Portrait.cs` 标记用于 Android 与 Windows 宿主，与横屏标记互斥。两套内容各有 16 张图，15 号槽为无字备用按钮，用于保持资源版本独立。游戏没有主题切换按钮。

导出 APK 时按 [Android 指南](../../ci/library/android/README.md) 准备工具链、无 Halo 的平台 SDK 与独立签名。用 [nova_platform.py](../../tools/project_builder/nova_platform.py) 导出同版工具包，再用包内构建器。给 `build` 传 `--project $game`、`--language managed`、`--profile development`、`--base "$pair/p" --base-pin $pins.p` 和 `--alternate "$pair/q" --alternate-pin $pins.q`，另按目标补齐工具链和签名参数。仅完成 `prepare` 不能证明 APK 已安装或设备可用。

## 验证操作和喷焰

按[开发指南](../../docs/engineering/LIB_GAMEPLAY.md)第 6 节运行[竖屏回归](../../tests/library/starport/model/run.py)，检查五种画面尺寸、120 Hz 连续发射和重启。实机上依次切中文、升空、空中切回英文、降落、再升空，核对可见标签、点击结果和喷焰。已有记录可用[截图回放](../../tests/library/starport/screens.py)复核。

## 可选的来源校验

旧测试包为 `org.novaengine.p129dockdev` 和 `org.novaengine.p129dockship`。两份自有 Nova 项目包的 9 张图和 21 个字形切片一致。当前代码按原机交互和位置重建，使用新的平滑升降曲线、悬浮与粒子参数，未依赖旧 APK 的托管程序集。旧版游戏区为 1080 × 2200，新版按可用全屏定位。

原测试包不随工程分发。持有原包时，可把原 APK 路径赋给 `$apk`，在同一终端执行以下检查。

```powershell
python -I -B -S tests/library/starport/extract.py --apk $apk --out "$run/original"
if ($LASTEXITCODE) { throw '旧包提取失败' }
python -B samples/library/starport_art.py --art "$run/original/art" --verify
```

[提取工具](../../tests/library/starport/extract.py)只处理公开内容格式。[美术构建脚本](../../samples/library/starport_art.py)在构建时合成标题和按钮，所有字形来自游戏内的 alphabet。运行时无需另载字体。
