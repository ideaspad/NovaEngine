# 星辉商店体验包

先在一个小项目里试清楚三件事。改资源需要跑哪些步骤，改玩法是谁的责任，一次改动怎样才算完成。三项可以单独做。只有第二项需要编译。

| 想试什么 | 从解压后的 StarlightLab 进入 | 需要的环境 |
| --- | --- | --- |
| 立即玩一次，改按钮与星光 | 双击 `StarlightShop/Play.cmd`，照[上手说明](Start.txt)第一节复制四份 JSON，按 F6 | Windows x64、D3D12、微软雅黑 UI，运行时已附带 |
| 把领奖顺序改成先左后右 | 打开 `StarlightCode/README.md`，照[随包教程](../sourcekit/GUIDE.md)改两行 C#，在此工程执行 `dotnet run -c Release` | 上述环境加 .NET 10 x64 SDK |
| 给人或 Agent 一条可核对的要求 | 在包根用 [Review.py](Review.py) 检查样本，或按[上手说明](Start.txt)第四节新录两次 | 读已有录制只需 Python 3.11+ 标准库。新录制还需要试玩环境 |

使用全新解压的副本，保留原 ZIP。两个工程各有 `project/assets`。改了试玩版不会自动改到 C# 版。普通 JSON 保存后无需运行打包器。F5 只刷新右卡的场景透明度，保留进度。F6 接受新工程后重新开局，重读失败可继续原局。R 只重置当前局。玩家端更新另见[重启选择与回退](../../../../specs/011-refactor/contracts/updates.md)。

## 先约定范围，再验收

**任务甲**　把右卡图标透明度从 1 调为 0.5，剑和宝石一起变化，左卡不变。

**任务乙**　把右剑调淡，宝石也要保持原样。

在包根运行以下命令，检查的是同一对已知样本。两个命令的区别只有事先选择的目标。

```powershell
python -I -B Review.py --example --scope sword-and-gem
python -I -B Review.py --example --scope sword
```

| 退出码 | 含义 | 下一步 |
| --- | --- | --- |
| 0 | 任务甲符合。右剑和辉光变了 5,397 个像素，宝石变了 384 个，其余 0 个 | 保留两份记录和检查结果 |
| 1 | 任务乙不符合。宝石的 384 个像素都在允许范围外，第一个为 `[677,258]` | 这条字段覆盖会影响两处。保持原要求，重新选择改动位置或报告当前做不到 |
| 2 | 参数或录制无法核对，包括没有指定范围、材料不全、不是这套练习的画面 | 核对参数、工程副本和两次录制，不能报告成功 |

**为什么位置找对了，任务乙仍然失败？** 观察 `01-scene/scene.json`。这里写的是右卡 `17` 下的放置 `4`、节点 `9`、组件 `11` 的 `opacity`，左卡走的是 `16/4`。[Cards.cs](../game/Cards.cs)把该字段读进视图。[Showcase.cs](../game/Showcase.cs)把视图透明度交给剑的绘制函数。[Panel.cs](../game/Panel.cs)又把同一字段绑定到右按钮图像 `171`。改值前只查有几条覆盖，发现不了这第二处用途。对应源码也都在包里的 `StarlightCode`。

这次对照专门保留了这个反例。按现有绑定，只改这条 JSON 无法满足任务乙。若项目决定拆开两个图像的透明度，改动后的游戏需要重新定义预期图像和回归用例。旧样本不能验收新的游戏版本。

## 用新录制验收

用另一份全新副本，先选好目标。执行第一组命令后，**只**把 `StarlightAssets/01-scene/scene.json` 复制到 `StarlightShop/project/assets/`，再执行第二组命令。录制成功后才取各自的摘要。保存这两个值以便复核。A 和 B 必须是两个尚不存在的输出目录。

```powershell
.\StarlightShop\Play.cmd --out .\A
if ($LASTEXITCODE -ne 0) { throw "A failed" }
$a = (Get-FileHash -LiteralPath .\A\play.json -Algorithm SHA256).Hash
```

```powershell
.\StarlightShop\Play.cmd --out .\B
if ($LASTEXITCODE -ne 0) { throw "B failed" }
$b = (Get-FileHash -LiteralPath .\B\play.json -Algorithm SHA256).Hash
python -I -B Review.py --before .\A $a --after .\B $b --scope sword-and-gem
```

命令写出一行 JSON。看 `input` 区分 `sample` 与 `capture`。检查器不运行游戏、不修改工程、不代选目标。它要求两份新的会话标识，拒绝直接搬用样本。每边核对 14 条输入、10 帧的状态与图像、提交和读回顺序。显卡型号可与样本不同，两次新录制的设备信息必须一致。比较范围的数字只取初始画面，坐标原点在左上角。用 `00-original/scene.json` 可恢复这一步。

检查器针对这套 Windows b03 练习逐字节核对图像。字体或图形环境造成的差异也可能使核对失败。样本不代表手头项目实测，工程编辑的权限和是否真的执行过录制也不能由文件本身证明。随附的范围检查只判断已约定的两个区域。其它玩法、改法和设备另定验收。更一般的两份首帧比较见[画面与范围](../portable/SCOPE.md)。

## 为这次开发交付制包

游戏团队拿到 ZIP 后不需要此步骤。以下命令在仓库根执行，使用已验收的同版[离线试玩](../portable/README.md)、[C# 工程](../sourcekit/README.md)与两份独立录制。可将输入移到新路径，保持清单和内容不变。输出选择仓外新目录。

```powershell
python -B -X utf8 tests/refactor/consumer/lab/package.py `
    --kit C:/NovaRefLead1bc89d64/StarlightReady --kit-pin 1226ccd00d73668eb8de7be30da507de2a9f2a8869e30814d5e43ebb9ad2bc84 `
    --code C:/NovaRefLead1bc89d64/SourceReady --code-pin 89289eae992e26e3f2d7ddbdd766e9d1b1beddec07fd4e10706d75fce725f988 `
    --record C:/NovaRefLead1bc89d64/source02 --record-pin 6d821be76c521d254cf47bf1850f6ecd39421a6af5147931ffdf48797a3b4f31 `
    --out C:/NovaLabNew
```

[打包脚本](package.py)校验三份固定输入、两套工程的 13 个依赖和 11 个项目文件，再生成七组 JSON。ZIP 共 323 件，含试玩 223 件、C# 工程 45 件、JSON 28 件、两份样本 22 件、说明及检查代码 5 件。展开目录和 ZIP 同版。外置 `summary.json` 给出 ZIP 和逐件 SHA-256。请从可信交接取得包摘要。同一工具环境复建时 ZIP 一致。更换压缩库后压缩字节可能不同，核对解压内容请使用逐件清单。只携带这次开发练习需要的内容，无需连接仓库或服务。

复查可运行 `python -B tests/refactor/check.py --group lab-guards --out C:/NovaLabGuards`，再按[实施计划](../../../../specs/011-refactor/plan.md#独立-c-工程的业务复验)提供 `--replay code` 复查公开样本和损坏输入。新录制及其限制见[交付记录](../../../../specs/011-refactor/evidence/TASK-011-14.md#从同一份练习检查两种意图)。
