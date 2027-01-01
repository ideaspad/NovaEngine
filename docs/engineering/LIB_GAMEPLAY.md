# 用星潮和星港开发 C# 游戏

**已拿到 NovaSDK 安装物时**，打开[随包手册](../../sdk/packaging/GUIDE.md)，可在仓外单独开发、设断点、导出。制作安装物与离线交接见[独立 SDK 指南](PLAY_SDK.md)。

以下从仓库根开始，适合要查看每个中间产物的开发者。从[两款可运行的工程](../../games/README.md)中选一款。第 1 至 3 节用同一套 Windows SDK 编译和启动游戏，第 4 节在星潮的工程副本上写自己的玩法。游戏逻辑写在 C#，平台工具负责构建原生窗口、D3D12 和随包的 CoreCLR。

- [Starfall 星潮](../../games/Starfall/README.md)是横屏游戏。点 LAUNCH 起飞，点左右半边换道。首颗水晶在左，之后每波换边。飞船自动射击，初始有一面护盾和三条命。避开陨石和无人机，坚持 25 秒并收集八颗水晶中的至少六颗即可获胜。右上角可以暂停，结算后点 PLAY AGAIN 重玩。
- [STARPORT 星港](../../games/Starport/README.md)按竖屏布局绘制。点左侧按钮切换中英文，点右侧按钮升空，再点一次降落。试着在空中切换语言，核对按钮标签和喷焰。

仅需一套启动资源的项目可从 [Circuit 单包示例](../../samples/library/Circuit/README.md)开始。它共用同一 SDK，无需备用版本和预览图。

## 1. 准备 Windows 开发环境

打开已加载 MSVC x64 工具的 PowerShell，进入 NovaEngine 仓库根目录，以下命令在同一窗口按顺序执行。准备 Python 3.11+、CMake 3.24+、Ninja、Windows SDK（含 DXC）和 .NET 10 x64 SDK。运行游戏需要支持 D3D12 的显卡和桌面会话。更多环境要求见 [Windows 集成作业](../../ci/library/windows/README.md)。

以下示例使用 .NET SDK 10.0.405 随附的运行时 10.0.16。用 `dotnet --list-runtimes` 检查版本。若使用另一补丁，请将下文路径中的 `10.0.16` 改为该安装中实际匹配的版本，确认 `$hostfxr` 内有 `hostfxr.h` 和 `coreclr_delegates.h`。保证系统临时目录位于仓库外。

```powershell
$ErrorActionPreference = 'Stop'
$env:DOTNET_GENERATE_ASPNET_CERTIFICATE = 'false'
$run = Join-Path ([IO.Path]::GetTempPath()) ("NovaGame-" + [guid]::NewGuid().ToString('N'))
$dotnet = (Get-Command dotnet.exe).Source
$net = Split-Path $dotnet
$hostfxr = "$net/packs/Microsoft.NETCore.App.Host.win-x64/10.0.16/runtimes/win-x64/native"
New-Item -ItemType Directory -Path $run | Out-Null
$sdkInfo = python -B tools/project_builder/build_desktop_sdk.py --target windows --out "$run/windows" --hostfxr $hostfxr --jobs 4
if ($LASTEXITCODE) { throw "SDK 构建失败，查看 $run/windows/logs" }
$sdkPin = ($sdkInfo | ConvertFrom-Json).sdk
$sdk = "$run/windows/sdk"
```

[桌面 SDK 构建器](../../tools/project_builder/build_desktop_sdk.py)默认不含示例模块 NovaHalo。兼容入口 [tests/library/platform/build_desktop_sdk.py](../../tests/library/platform/build_desktop_sdk.py) 则需要显式加 `--no-halo` 才有同样效果。保留 `$run/windows/sdk.json`、`commands.jsonl`、`logs/` 和 `$sdkInfo`。升级 SDK 时重新导出工具包、准备游戏并重编，避免混用旧的桥接代码和绑定。

首次构建时，用 [nova_platform.py](../../tools/project_builder/nova_platform.py) 把 SDK 和平台模板导出为独立工具包。同一 SDK 可在两款游戏间复用这套工具包及其 `kit` 摘要。

```powershell
$kit = "$run/kit"
$export = python -B tools/project_builder/nova_platform.py export --target windows --sdk $sdk --sdk-pin $sdkPin --out $kit
if ($LASTEXITCODE) { throw '平台工具包导出失败' }
$kitPin = ($export | ConvertFrom-Json).kit
$driver = "$kit/nova_platform.py"
$language = "$kit/sdk/language/share/NovaLanguage"
```

## 2. 选工程、检查源码、准备内容

先选一个含 `nova.project.json` 的工程目录。换成 `games/Starport` 即可构建星港。也可以把整个目录复制到仓外，令 `$project` 指向副本的绝对路径，仍在引擎仓库根目录执行工具。

```powershell
$project = 'games/Starfall'
```

**修改脚本或 PNG 后，要生成新包就重新运行下面的代码块。** [nova_game.py](../../tools/project_builder/nova_game.py) 先用 `inspect` 列出入口和业务源码。中间的 `dotnet build` 用于提前发现 C# 错误，只编译类库，可以单独运行。`prepare` 按指定平台和档位生成平台工具需要的输入。

```powershell
$attempt = Join-Path $run ("try-" + [guid]::NewGuid().ToString('N'))
$check = python -B tools/project_builder/nova_game.py inspect --project $project
if ($LASTEXITCODE) { throw "工程检查失败 $check" }
$info = ($check | ConvertFrom-Json).result
$info.entry
$info.sources
$csproj = Join-Path $project $info.project
& $dotnet build $csproj -c Release --artifacts-path "$attempt/artifacts" "-p:NovaLanguageDir=$language"
if ($LASTEXITCODE) { throw '请检查工程源码和 NovaLanguageDir' }
$out = "$attempt/ready"
$ready = python -B tools/project_builder/nova_game.py prepare --project $project --target windows --profile shipping --kit $kit --kit-pin $kitPin --jobs 2 --out $out
if ($LASTEXITCODE) { throw "游戏准备失败 $ready" }
$prepared = ($ready | ConvertFrom-Json).result
if ($prepared.kitPin -ne $kitPin -or $prepared.sdkPin -ne $sdkPin) { throw '请从同一 SDK 重新导出和准备游戏' }
$game = Join-Path $out $prepared.game
$pair = Join-Path $out $prepared.content
$pins = $prepared.pins
```

| 目录或变量 | 用途 |
| --- | --- |
| `$project/Scripts/` | 在这里改游戏逻辑。`.csproj` 与 `prepare` 都收集这个目录及子目录的 C# 文件。星潮的制图程序在 `Assets/` 下，不参加游戏编译。 |
| `$project/Assets/` | 两套 PNG 素材。`nova.project.json` 指定入口、方向和纹理顺序。 |
| `$language` | 同版 SDK 提供的 `NovaLanguage` 目录，含 `Nova.Language.g.cs`、游戏、UI、VFX、`Nova.Spatial.cs` 和原生桥。用 IDE 打开 `.csproj` 前可将环境变量 `NovaLanguageDir` 指向此绝对路径，`ArtifactsPath` 指向仓外编译目录。 |
| `$game` | 本轮生成的源码、原生桥 `project.cpp` 和纹理表 `project.h`，供第 3 节编译。这里的文件随构建重新生成，改动请保存在 `$project`。 |
| `$pair` | 本轮的 `content/windows/shipping/`。`$pins.p` 和 `$pins.q` 分别对应其中的两套内容。 |

`inspect`、`prepare` 成功时在标准输出返回单行 JSON。`result.entry`、`result.sources`、`result.project` 相对工程根，`result.game` 与 `result.content` 相对 `--out`。失败退出码为 2，先看 `error.code` 与 `error.reason`。遇到 `output_exists` 或 `output_overlap` 时，换用仓库、工程和 SDK 之外的全新输出目录。`prepare --kit` 与 `--kit-pin` 成对指定。本例的 `build --kit-pin` 使用准备结果里的同一个摘要。单独准备素材时可改用 `prepare --language` 指定语言源目录，这种方式不绑定平台工具包。下一节的 `build --language managed` 选择托管游戏。两条命令的 `--project` 也分两步，`prepare` 读取工程根 `$project`，`build` 读取本轮生成的 `$game`。

## 3. 编译、验包、启动

**每次完成第 2 节后运行这个编译块。** 它将生成新的包目录，编译托管游戏，再按本次构建返回的回执摘要校验。

```powershell
$package = Join-Path $run ("package-" + [guid]::NewGuid().ToString('N'))
$buildArgs = @(
    'build', '--kit-pin', $prepared.kitPin, '--profile', 'shipping', '--language', 'managed',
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

先复制整份星潮工程。即使上一轮选了星港，本节也可以继续使用同一套 SDK 和工具包。

```powershell
$project = Join-Path $run ("TapShip-" + [guid]::NewGuid().ToString('N'))
Copy-Item -LiteralPath games/Starfall -Destination $project -Recurse
```

在 `$project/Scripts/` 下新建 `TapShip.cs`，粘贴下面这个类。在同目录 `Game.cs` 的 `Game.Enter` 中将 `static () => new Board()` 改为 `static () => new TapShip()`，保留入口签名。沿用当前 `$project`，从第 2 节的 `$attempt` 开始重新准备，再按第 3 节编译、验包并启动。现在直接出现一艘飞船，点击左右半边会换道，点击处会出现星光。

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

## 5. 从两款游戏中复用需要的部分

### 让对象跨帧移动

[飞船绘制](../../games/Starfall/Scripts/Flight.cs) 将规则层的中心坐标转换成屏幕左上角和宽高。[GameObject2D](../../sdk/csharp/Nova.Game.cs) 的 `ObjectId` 标识对象，`Tag` 标记绘制命令，`Texture` 选择图片。对象身份在构造时固定，标记和图片可在后续帧改变。保持同一个非零 ID，每帧提交一次，换图和调整绘制顺序都能保留 [World 中的实体](../../templates/library/shared/world_objects.hpp)。

设置 `Visible = false` 或漏画一帧，提交时会移除对应的 World 实体。C# 字段仍在，下次绘制会重新创建实体。要像 Starfall 一样暂停，继续画原来的对象，仅暂停推进[模拟](../../games/Starfall/Scripts/Simulation.cs)。光晕、阴影和背景可以直接调用 `frame.Draw`，默认的 `objectId = 0` 只绘制本帧。一个对象的多个装饰层不要重复使用同一个非零 ID。

### 选图与换主题

`project.h` 中的 `NOVA_GAME_TEXTURES` 是资源键表。用从零开始的槽号选图。Starfall 的 0 是白色像素，1 是飞船，2 是水晶，5 是星光，6 是天空。颜色格式为 `0xRRGGBBAA`。`Draw` 使用目标像素，`Transform` 则把单位正方形按两行仿射矩阵变换，可参考 `Flight.Quad` 绕中心旋转的写法。

两套主题 `p` 和 `q` 共用相同的键和槽号。要试换图，可在一次点击事件中设置 `frame.ContentVersion ^= 1`，通过 `frame.ActiveContentVersion` 确认哪一套已生效。换主题可能跨帧完成。要换成自己的图片，替换 `$project/Assets/p/` 和 `$project/Assets/q/` 中对应的 PNG，保留文件名。修改纹理清单时检查 `nova.project.json` 的 `textures.slots` 和游戏使用的槽号，保持已有资源键和顺序稳定。按第 2、3 节重新准备和编译。旧流程仍可给[星潮内容脚本](../../samples/library/cook_starfall.py)传 `--art` 和含 `p/`、`q/` 的目录。

### 让按钮先处理点击

[Hud.Action](../../games/Starfall/Scripts/Hud.cs) 按绘制顺序将按钮交给 [UiContext.Update](../../sdk/csharp/Nova.UI.cs)。先调用一次，再让玩法跳过 `Consumed(i)` 为真的输入。保持按钮 ID 非零且唯一。按下与松开落在同一最上层按钮时，`Clicked(id)` 才会触发。禁用按钮仍会挡住下层输入。控件外观由游戏绘制。Starfall 使用 960 × 540 设计坐标，命中和绘制共用同一个 `Viewport` 缩放和偏移。

在[星港的 `Port.Update`](../../games/Starport/Scripts/Game.cs) 中，`left` 和 `right` 同时用于命中测试和绘制。`chinese` 决定标题和语言按钮的预绘图片，`chinese` 与 `launched` 共同选择 11 至 14 号槽的升降按钮。调整布局时在不同长宽比下同时检查点击和显示。

### 控制粒子数和绘制开销

[VfxPool](../../sdk/csharp/Nova.Vfx.cs) 在 CPU 上维护定长粒子池。`Burst` 返回实际生成数，池满时保留已有粒子。`Update` 接受秒数，`Draw` 只绘制。暂停期间避免重复消费上次模拟留下的事件。Starfall 的 `Flight` 为粒子预留 24 个位置，并给界面单独留出空间。星港的 `VfxEmitter` 按经过的时间连续喷射，最多同时保留 48 个粒子，绘制位置跟随火箭喷口。

每帧最多 128 条精灵命令，所有对象、背景、粒子和 UI 共用这个上限。用 `frame.RemainingSprites` 检查余量，给粒子传 `budget`，为随后绘制的界面留位。本页两款游戏的 v1 清单固定声明 16 个纹理槽，[原生桥](../../sdk/csharp/Nova.Game.cpp) 会按实际表长检查。精灵超限、重复对象 ID 和越界纹理都会导致提交失败。

## 6. 改规则或换平台

[星潮规则测试](../../tests/library/starfall/model/run.py)检查换道、计分和胜负。[星港回归](../../tests/library/starport/model/run.py)检查五种尺寸、120 Hz 喷焰和重启。两者读取仓库里的工程，修改第 4 节的仓外副本不会影响结果。这里的 `--dotnet` 接受安装目录，平台编译使用可执行文件路径。复跑时请换用新的输出目录。

```powershell
python -B tests/library/starfall/model/run.py --dotnet $net --out "$run/model"
if ($LASTEXITCODE) { throw '星潮规则测试失败' }
python -B tests/library/starport/model/run.py --dotnet $net --out "$run/port-model"
if ($LASTEXITCODE) { throw '星港回归失败' }
```

要一并检查原生桥、World 对象、纹理租约和两款游戏的绘制命令，可运行 [Windows CPU 集成测试](../../ci/library/verify_game.py)。默认包含两款游戏。它不会启动图形设备，真实显示效果仍要开窗口验证。

```powershell
python -B ci/library/verify_game.py --dotnet $net --out "$run/game-checks"
```

移植到 [Web](../../ci/library/web/README.md)、[Android](../../ci/library/android/README.md) 或 [iOS](../../ci/library/ios/README.md) 时，为目标准备不含 Halo 的 SDK，先导出对应目标的平台工具包，再按目标和档位准备游戏，采用该平台的运行与验收步骤。见[星港 Android 准备示例](../../games/Starport/README.md#从现有-png-构建)。Windows 的结果只覆盖 Windows。两款游戏使用托管入口 `Desktop.Game.Enter`，原生游戏需要另备原生入口。平台工程的文件要求见[外部工程说明](../../tests/library/platform/README.md)。
