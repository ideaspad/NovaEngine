# 从 Starfall 做第一个 C# 游戏

这篇指南带你在 Windows 上编译并运行横屏游戏 [Starfall 星潮](../../samples/library/Starfall/Game.cs)，再把它改成一个点击换道、触发星光的小游戏。两次构建共用同一套 SDK 和图片。游戏逻辑写在 C#，平台工具负责构建原生窗口、D3D12 和随包的 CoreCLR。

**怎么玩**　点 LAUNCH，飞船默认在左航道。点击屏幕左右半边切换航道，飞船自动射击。第一颗水晶在左，之后每波换边。避开陨石和无人机，初始有一面护盾和三条命。坚持 25 秒并收集八颗水晶中的至少六颗就能获胜。右上角可以暂停，结算后点 PLAY AGAIN 重玩。

仅需一套启动资源的项目可从 [Circuit 单包示例](../../samples/library/Circuit/README.md)开始。两者共用 SDK，Circuit 无需备用版本和预览图。

## 1. 准备 Windows 开发环境

打开已加载 MSVC x64 工具的 PowerShell，进入 NovaEngine 仓库根目录，以下命令在同一窗口按顺序执行。准备 Python 3.11+、CMake 3.24+、Ninja、Windows SDK（含 DXC）和 .NET 10 x64 SDK。运行游戏需要支持 D3D12 的显卡和桌面会话。更多环境要求见 [Windows 集成作业](../../ci/library/windows/README.md)。

以下示例使用 .NET SDK 10.0.405 随附的运行时 10.0.16。用 `dotnet --list-runtimes` 检查版本。若使用另一补丁，请将下文路径中的 `10.0.16` 改为该安装中实际匹配的版本，确认 `$hostfxr` 内有 `hostfxr.h` 和 `coreclr_delegates.h`。保证系统临时目录位于仓库外。

```powershell
$ErrorActionPreference = 'Stop'
$env:DOTNET_GENERATE_ASPNET_CERTIFICATE = 'false'
$run = Join-Path ([IO.Path]::GetTempPath()) ("Starfall-" + [guid]::NewGuid().ToString('N'))
$dotnet = (Get-Command dotnet.exe).Source
$net = Split-Path $dotnet
$hostfxr = "$net/packs/Microsoft.NETCore.App.Host.win-x64/10.0.16/runtimes/win-x64/native"
New-Item -ItemType Directory -Path $run | Out-Null
$sdkInfo = python -B tests/library/platform/build_desktop_sdk.py --target windows --no-halo --out "$run/windows" --hostfxr $hostfxr --jobs 4
if ($LASTEXITCODE) { throw "SDK 构建失败，查看 $run/windows/logs" }
$sdkPin = ($sdkInfo | ConvertFrom-Json).sdk
$sdk = "$run/windows/sdk"
```

[桌面 SDK 构建器](../../tests/library/platform/build_desktop_sdk.py) 的 `--no-halo` 会跳过示例模块 NovaHalo，并以 `NOVA_LANGUAGE_HALO=OFF` 生成语言绑定。省略开关会生成带旧样本支持的 SDK。每次启动新一轮构建都用新目录，保留 `$run/windows/sdk.json` 和 `$sdkInfo`。升级 SDK 时重新组装游戏、导出工具包并重编，避免混用旧的桥接代码和绑定。

## 2. 把图片和源码准备好

[内容脚本](../../samples/library/cook_starfall.py) 把 `samples/library/StarfallArt/` 中的两套 PNG 转为 Windows 发行档可加载的资源。[组装脚本](../../tests/library/starfall/assemble.py) 把游戏、SDK 和纹理表复制到仓外。后续直接编辑 `$game` 中的副本。

```powershell
$content = "$run/content"
$pair = "$content/windows/shipping"
$game = "$run/game"
python -B samples/library/cook_starfall.py --target windows --profile shipping --out $content
if ($LASTEXITCODE) { throw '请检查两套 PNG 和内容生成日志' }
$pins = Get-Content -Raw "$pair/pins.json" | ConvertFrom-Json
python -B tests/library/starfall/assemble.py --header "$content/project.h" --language "$sdk/language/share/NovaLanguage" --out $game
if ($LASTEXITCODE) { throw '游戏源码组装失败' }
```

在 `$game` 中，`Game.cs` 是入口，`Simulation.cs` 管规则，`Flight.cs` 管场上对象与特效，`Hud.cs` 管界面。SDK 提供 `Nova.Game.cs`、`Nova.UI.cs`、`Nova.Vfx.cs` 和复制为 `project.cpp` 的原生桥。生成的 `project.h` 定义纹理顺序。把图片、构建输出和临时文件放在这个源码目录之外。

## 3. 编译、验包、启动

先把 SDK 和平台模板导出为独立工具包。输出的 `kit` 摘要用于下面每次编译。

```powershell
$kit = "$run/kit"
$export = python -B tools/project_builder/nova_platform.py export --target windows --sdk $sdk --sdk-pin $sdkPin --out $kit
if ($LASTEXITCODE) { throw '平台工具包导出失败' }
$kitPin = ($export | ConvertFrom-Json).kit
$driver = "$kit/nova_platform.py"
```

**修改 C# 后从这个代码块重新执行。** 它将生成新的包目录，编译托管游戏，再按本次构建返回的回执摘要校验。

```powershell
$package = Join-Path $run ("package-" + [guid]::NewGuid().ToString('N'))
$buildArgs = @(
    'build', '--kit-pin', $kitPin, '--profile', 'shipping', '--language', 'managed',
    '--project', $game, '--base', "$pair/p", '--base-pin', $pins.p,
    '--alternate', "$pair/q", '--alternate-pin', $pins.q,
    '--dotnet', $dotnet, '--out', $package, '--jobs', '4'
)
$built = python -B $driver @buildArgs
if ($LASTEXITCODE) { throw "编译失败，请检查 $package/work" }
$receipt = ($built | ConvertFrom-Json).receipt
python -B $driver verify --package $package --pin $receipt
if ($LASTEXITCODE) { throw '制品校验失败' }
$package
```

启动游戏并按开头的玩法试一局。

```powershell
& "$package/app/NovaGame.exe"
```

部署时复制整个 `app/`，包含可执行文件、`Game.dll`、运行时和内容。留存包外的 `receipt.json`、`$receipt` 和 `work/` 构建记录供复核。验包能发现文件变化，窗口、输入、暂停和胜负仍要运行游戏确认。这里的 `shipping` 指编译档位，发布条件见[平台验收](../../specs/010-library/evidence/TASK-010-13.md)。

## 4. 写自己的游戏

在 `$game` 新建 `TapShip.cs`，粘贴下面这个类。在同目录 `Game.cs` 的 `Game.Enter` 中将 `static () => new Board()` 改为 `static () => new TapShip()`，保留入口签名。按第 3 节重新编译并启动。现在直接出现一艘飞船，点击左右半边会换道，点击处会出现星光。

```csharp
using Nova.Gameplay;

namespace Desktop;

internal sealed class TapShip : Game2D
{
    private readonly GameObject2D ship = new(1, texture: 1) { Width = 64, Height = 64 };
    private readonly VfxPool sparks = new(24);
    private bool right;

    public override void Update(ref GameFrame frame)
    {
        sparks.Update((float)(frame.ElapsedNs * 1e-9));
        for (int i = 0; i < frame.EdgeCount; i++)
        {
            Edge edge = frame.ReadEdge(i);
            if (edge.Kind != EdgeKind.Capture || !edge.HasPosition) continue;
            right = edge.X >= frame.Width * 0.5f;
            sparks.Burst(edge.X, edge.Y, 8, new VfxStyle(Texture: 5));
        }

        frame.Draw(100, 0, 0, frame.Width, frame.Height, texture: 6);
        ship.X = frame.Width * (right ? 0.75f : 0.25f) - 32;
        ship.Y = frame.Height * 0.5f - 32;
        ship.Draw(ref frame);
        sparks.Draw(ref frame, firstTag: 200);
    }
}
```

每次启动时，`GameHost.Bind` 注册的工厂为运行实例创建一个游戏对象。把需要保留的状态放在该对象的字段中。`GameFrame` 只在本次 `Update` 内有效。首帧的时间差可以为零。常规帧至少画一张精灵，主动退出可以调用 `frame.RequestStop()` 并检查返回状态。

## 5. 从样本中复用需要的部分

### 让对象跨帧移动

[飞船绘制](../../samples/library/Starfall/Flight.cs) 将规则层的中心坐标转换成屏幕左上角和宽高。[GameObject2D](../../sdk/csharp/Nova.Game.cs) 的 `ObjectId` 标识对象，`Tag` 标记绘制命令，`Texture` 选择图片。对象身份在构造时固定，标记和图片可在后续帧改变。保持同一个非零 ID，每帧提交一次，换图和调整绘制顺序都能保留 [World 中的实体](../../templates/library/shared/world_objects.hpp)。

设置 `Visible = false` 或漏画一帧，提交时会移除对应的 World 实体。C# 字段仍在，下次绘制会重新创建实体。要像 Starfall 一样暂停，继续画原来的对象，仅暂停推进[模拟](../../samples/library/Starfall/Simulation.cs)。光晕、阴影和背景可以直接调用 `frame.Draw`，默认的 `objectId = 0` 只绘制本帧。一个对象的多个装饰层不要重复使用同一个非零 ID。

### 选图与换主题

`project.h` 中的 `NOVA_GAME_TEXTURES` 是资源键表。用从零开始的槽号选图。Starfall 的 0 是白色像素，1 是飞船，2 是水晶，5 是星光，6 是天空。颜色格式为 `0xRRGGBBAA`。`Draw` 使用目标像素，`Transform` 则把单位正方形按两行仿射矩阵变换，可参考 `Flight.Quad` 绕中心旋转的写法。

两套主题 `p` 和 `q` 共用相同的键和槽号。要试换图，可在一次点击事件中设置 `frame.ContentVersion ^= 1`，通过 `frame.ActiveContentVersion` 确认哪一套已生效。换主题可能跨帧完成。要换成自己的图片，把两套 PNG 复制到仓外目录的 `p/` 和 `q/`，保留文件名，再给内容脚本传 `--art` 和该目录。改变图片清单时同步调整脚本中的 `TEXTURES` 和游戏的槽号，重新生成两套内容、纹理表和制品。

### 让按钮先处理点击

[Hud.Action](../../samples/library/Starfall/Hud.cs) 按绘制顺序将按钮交给 [UiContext.Update](../../sdk/csharp/Nova.UI.cs)。先调用一次，再让玩法跳过 `Consumed(i)` 为真的输入。保持按钮 ID 非零且唯一。按下与松开落在同一最上层按钮时，`Clicked(id)` 才会触发。禁用按钮仍会挡住下层输入。控件外观由游戏绘制。Starfall 使用 960 × 540 设计坐标，命中和绘制共用同一个 `Viewport` 缩放和偏移。

### 控制粒子数和绘制开销

[VfxPool](../../sdk/csharp/Nova.Vfx.cs) 在 CPU 上维护定长粒子池。`Burst` 返回实际生成数，池满时保留已有粒子。`Update` 接受秒数，`Draw` 只绘制。暂停期间避免重复消费上次模拟留下的事件。Starfall 的 `Flight` 为粒子预留 24 个位置，并给界面单独留出空间。

每帧最多 128 条精灵命令，所有对象、背景、粒子和 UI 共用这个上限。用 `frame.RemainingSprites` 检查余量，给粒子传 `budget`，为随后绘制的界面留位。项目最多声明 16 个纹理槽，[原生桥](../../sdk/csharp/Nova.Game.cpp) 会按实际表长检查。精灵超限、重复对象 ID 和越界纹理都会导致提交失败。

## 6. 改规则或换平台

想先了解胜负判定时，可用仓库版本的 `Simulation.cs` 运行 [CPU 规则测试](../../tests/library/starfall/model/run.py)。该测试读取仓库样本，修改仓外副本不会影响结果。命令中的 `--dotnet` 接受安装目录，和平台编译所用的可执行文件路径有区别。

```powershell
python -B tests/library/starfall/model/run.py --dotnet $net --out "$run/model"
```

成功时最后一行是 `Starfall CPU rules passed`。要一并检查原生桥、World 对象、纹理租约、飞行画面和 HUD 的命令，可运行 [Windows CPU 集成测试](../../ci/library/verify_game.py)。它不会启动图形设备，不能验证真实显示效果。

```powershell
python -B ci/library/verify_game.py --dotnet $net --out "$run/game-checks"
```

要移植到 [Web](../../ci/library/web/README.md)、[Android](../../ci/library/android/README.md) 或 [iOS](../../ci/library/ios/README.md)，先为该目标构建带 `--no-halo` 的 SDK，按目标和档位重新生成内容并导出平台工具包，使用对应平台的运行与验收步骤。Windows 上的结果只覆盖 Windows。Starfall 的 `Desktop.Game.Enter` 是托管入口，原生游戏需要另备原生入口。平台工程的文件要求见[外部工程说明](../../tests/library/platform/README.md)。
