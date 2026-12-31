# 星辉商店 · Windows 双卡游戏与隔离复验

打开准备产物中的 **play/Play.cmd**，点击左右卡片里的宝石按钮领取奖励。按下后移出再松手会取消。游戏从相邻的 project 目录读取 JSON、PNG、切片描述和类型声明。整份 play 目录可复制到另一位置，里面已有运行时，试玩无需编译器和仓库。

若拿到的是 **StarlightShop.zip 精简试玩包**，先解压到新目录，双击 StarlightShop 下的 Play.cmd。精简包使用已安装的 Windows x64 .NET 10 运行时，无需 SDK。找不到本机运行时时，按随包的《试玩说明》指定包含 dotnet.exe 的目录。精简包保留相同的游戏和可编辑工程。

**想接着玩就按 F5，想让整个工程的修改生效就按 F6。** F6 需要支持“重开工程”的新版开发试玩包。旧版 b02 仍可完成下面的 F5 练习。要使用 F6，请将新版完整解压到新目录，单独更新说明或工程文件不会给旧程序增加按键。

| 操作 | 效果 |
| --- | --- |
| 1、2、3 | 分别切换到禁用、请求失败、可领取。切换时重置本局 |
| R | 只重置本局进度和星光，保留当前模式，不读磁盘上的修改 |
| F5 | 只刷新场景中右卡的透明度覆盖，保留领取进度 |
| F6 | 在当前窗口重新打开同一工程。成功后两卡都可领取，计数回到 0/2 |
| Esc | 退出 |

F5 或 F6 读到无效数据时，游戏提示失败，沿用上次可用的画面和进度。修好文件后保存，再按刚才的键。切换时若正按着按钮，请松手后重新点击。

## 试改右边的剑

先把 play **完整复制到另一个目录**再试玩，保留原始构建清单对应的输入。两张卡片使用同一份武器模板。实验要改的是右侧这一份放置，模板不用改。

1. 运行副本的 Play.cmd。打开副本的 `project/assets/scene.json`，找 `localId` 为 `"17"` 的对象。
2. 先领左卡。给右卡添加下面的 overrides 属性，保留 prefab、名称和其余字段。以 UTF-8 保存，回游戏按 F5。右剑、辉光和宝石变淡，左剑保持原样，左卡仍显示“已领取”。
3. 把 node 暂改为不存在的 `"99"`，保存后按 F5 查看失败提示。恢复为 `"9"`，保存再按 F5。只练 F5 时，删除整条 overrides 属性及前面的逗号，保存并按 F5 恢复默认值。接着做下一节时保留 0.5。

```json
{
  "localId": "17",
  "name": "RightCard",
  "prefab": { "key": "ui/card" },
  "overrides": [
    { "placements": ["4"], "node": "9", "component": "11", "field": "opacity", "value": 0.5 }
  ]
}
```

## 把右卡改成“星尘”奖励

用含 F6 的新版，继续编辑同一份副本的 `project/assets`。每次改完一处都先以 UTF-8 保存，回到游戏按 **F6**。全程只需文本编辑器和游戏，不用关窗口或重新构建。保留未编辑的原目录，最后用它恢复。

1. **场景 Scene**　保留上一步 `scene.json` 的 0.5，按 F6。右剑仍是半透明，刚领过的左卡又能领了。把 `node` 改成 `"99"` 会重开失败。改回 `"9"`，保存后再按 F6。
2. **模板 Prefab**　在 `sword.json` 的节点 `"9"` 找到 `localId` 为 `"11"` 的 Sprite。把 `"fields": {}` 改为 `"fields": { "opacity": 0.75 }`。左剑变淡，右剑仍用场景里的 0.5。若把 0.75 写成 `true`，重开会失败。改回数字再试。
3. **界面 UI**　在 `panel.json` 找到 `"174"` 的 Text，把 `"text": "右卡"` 改为 `"text": "星尘"`。按钮上的字会变，上方的“朝霞之刃”不变。把文字清成 `""` 会失败，恢复“星尘”再试。接着找到右侧 Button `"17"`，把它自己的 `layout.width` 从 80 改成 120。别改子面板 `"172"`。重开后点按钮右侧新加的部分，确认也能领取，观察原来的 12 粒星光。
4. **特效 VFX**　在 `stars.json` 将 `emitters[0].count` 从 12 暂改成 `-1`。重开失败后右卡仍是已领取，左卡还可以按原规则领取。再将 `count` 改成 6，保存按 F6。新局从 0/2 开始，点击“星尘”后发射 6 粒，半秒后消失。
5. **再试 F5**　把 `scene.json` 里右卡的 0.5 改成 0.3。保存后这次按 **F5**。右剑和宝石进一步变淡，已领取状态、左剑的 0.75、新按钮和特效设置保留。
6. **恢复**　从未编辑的原目录取回这四份 JSON，覆盖副本中对应的文件，一起按 F6 载入。两把剑恢复原亮度，右按钮回到“右卡”和宽 80，计数为 0/2。再领一次会发射 12 粒星光。

[四类数据的重开验证](reopen/README.md)列出同一练习的逐帧检查、命中点和失败记录。

## 游戏工程与验证入口

[Counter.csproj](game/Counter.csproj) 只引用安装后搬迁的八个 C# 程序集。[Program.cs](game/Program.cs) 连接场景、UI、特效和窗口，源码版与包版使用同一份游戏和投影逻辑。[01 画面与改写](contract.md)用无装饰图逐像素核对，再对比 A、B 两次试玩。[02 交互与补采](interaction.md)保留这组回归，继续在带装饰的试玩画面上验证跨版本输入和领奖。

## 从仓库准备外部工程

在 Windows x64 项目根执行。准备 Python 3.11+、MSVC v143、Windows SDK、CMake、Ninja、DXC、.NET SDK 10 和 11。10 用于游戏，11 只在首次导出类型时使用。画面依赖 D3D12、DirectWrite 和 Microsoft YaHei UI。按[协作规程](../../../docs/engineering/COLLABORATION.md)为本轮使用新仓外目录和私有 SDK、缓存。正式设备运行前协调 Windows-CoreCLR、Windows-D3D12 和实际显卡。单独执行离线 verify 无需窗口或设备。

以下 PowerShell 示例用私有工具副本和一个新目录。已有完整声明时，直接把 `$types` 指向同目录有 Nova.Types.g.cs 的 types.json，跳过声明导出。

```powershell
$work = "E:/NovaCounterExample"
$dotnet = "$work/sdk10/dotnet.exe"
$exporter = "$work/sdk11/dotnet.exe"
$vs = "D:/UnityBuildTools2022"
$runner = "tests/refactor/consumer/run.py"
python -B -X utf8 tests/refactor/prepare_cards.py --out "$work/types" --dotnet $exporter
if ($LASTEXITCODE) { throw "类型导出失败" }
$types = "$work/types/full/types.json"
python -B -X utf8 $runner prepare --dotnet $dotnet --types $types --vs-root $vs --out "$work/build"
if ($LASTEXITCODE) { throw "外部游戏构建失败" }
$buildPin = (Get-FileHash -LiteralPath "$work/build/build.json" -Algorithm SHA256).Hash.ToLowerInvariant()
```

保留当次准备命令输出的 pin。确认它与 `$buildPin` 一致。准备好的 `build/play` 就是可复制的完整游戏。也可以在 play 目录运行 `.\runtime\dotnet.exe .\app\Counter.dll --play --input .\project`。

## 采集与离线复核

在已安排的设备时段采集。capture 只写本轮的新测试副本，使用独立隐藏窗口。它先用普通顺序和重排顺序验证画面选择及改写，再将正常顺序已经重读确认的 B 交给打包步骤。交付目录 `record/delivery` 只含应用、运行时、数据包和图形包。包版采集程序按固定配置运行，未编入试玩与现场编辑入口。

```powershell
python -B -X utf8 $runner capture --build "$work/build" --pin $buildPin --out "$work/record"
if ($LASTEXITCODE) { throw "采集失败，请保留现场目录" }
$recordPin = (Get-FileHash -LiteralPath "$work/record/summary.json" -Algorithm SHA256).Hash.ToLowerInvariant()
python -B -X utf8 $runner verify --record "$work/record" --pin $recordPin --out "$work/results"
if ($LASTEXITCODE) { throw "离线复核失败" }
```

若已经取得设备时段，也可将三步合并。该命令使用新的父目录，依次输出 build、record、results。

```powershell
python -B -X utf8 $runner all --dotnet $dotnet --types $types --vs-root $vs --out "$work/combined"
```

复验已有档案时，用采集方交付且独立保存的 pin。完整复制 record 即可，不需要原 build。不要从待验档案重新生成 pin。每次复验都换一个尚不存在的结果目录。

- `normal` 和 `reordered` 各含八张主进程原图，另有 preview 与 restart。旧提案、坏引用、过期覆盖、遮挡和恢复情况见 edit.json 及各帧的 fault。每次保存都核对硬盘源字节和运行中的实例。
- `pack/evidence` 是包版首次启动的图像和实际提交回执。`play/evidence` 与 `play-b/evidence` 分别记录原始 A 和已改 B 的隐藏试玩，每组 14 条窗口输入、10 幅带装饰的图像。定向消息只发给应用创建的窗口。
- [来源检查](../acceptance/source.py)和[画面检查](../acceptance/visual.py)分别输出 source.json 与 visual.json，汇总见 results.json。原图为左上原点的 960×540 RGBA8，每个文件 2,073,600 字节。取点反查只支持不透明单纹素切片，报告不外推到任意透明纹理。
- 失败保留各阶段的 failure.json 和有关进程的 stderr.log。再次采集使用新目录。对本机画面、窗口定向输入和交付样例的检查，不能代替物理鼠标、用户实际看到屏幕、其他平台或发行模板的验收。

## 在一次游戏中重载、领奖和补采

使用上面准备的新版 build 和采集时段。若要同时检查 01 和 02，直接执行下列命令即可。驱动会先把完整的 01 结果保存在 session/regression，另建一份工程副本给开发版 `--exercise`。驱动负责三次保存握手，游戏只读工程。采集全程无需手动改文件或操作窗口。

```powershell
$interaction = "tests/refactor/consumer/interact.py"
python -B -X utf8 $interaction capture --build "$work/build" --pin $buildPin --out "$work/session"
if ($LASTEXITCODE) { throw "交互采集失败，请保留现场目录" }
$sessionPin = (Get-FileHash -LiteralPath "$work/session/summary.json" -Algorithm SHA256).Hash.ToLowerInvariant()
python -B -X utf8 $interaction verify --record "$work/session" --pin $sessionPin --out "$work/checked"
if ($LASTEXITCODE) { throw "交互复核失败" }
```

完整复制 session 并使用采集时另存的 `$sessionPin` 即可在新目录离线复核。结果见 checked/results.json。session/exercise/evidence 下的 interaction.json 和原始图像可逐帧对照[交互约定](interaction.md)。

1. 在 A 上按住右侧宝石，驱动写入已验收的 B，按 F5 后松开不能领取。坏引用须显示失败并保留 B，修复后继续使用同一对卡片。
2. 重开后分别测试禁用、请求失败、请求成功。只有成功响应触发一次奖励和十二颗星。旧请求和重复响应不得再次生效。
3. 先观察第二视口，再故意把主视口读回缓冲缩短一个字节。保留失败回执，补采时只重画。核对星光的出现、字形保护和到期回收。
