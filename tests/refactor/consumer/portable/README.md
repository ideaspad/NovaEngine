# 星辉商店 · 可编辑的 Windows 试玩包

在 Windows x64 上选一个包，完整解压到新目录，打开 `StarlightShop`，双击 **Play.cmd**。两版都需要支持 D3D12 的显卡和微软雅黑 UI 字体。启动器不会联网安装软件。试玩无需 SDK 或仓库。

| 文件 | 适用场景 | 制作时另存的展开目录 |
| --- | --- | --- |
| `StarlightShop-offline-win-x64.zip` | 自带 .NET 10.0.16 x64，只使用随附的运行时 | `offline/StarlightShop` |
| `StarlightShop.zip` | 已安装 .NET 10 x64，或已准备本机运行时目录 | `slim/StarlightShop` |

精简版会检查 `Microsoft.NETCore.App 10.0.x`。若需手动指定，在当前命令行把 `STARLIGHT_DOTNET10` 设为含 `dotnet.exe` 的目录，再运行 `Play.cmd`。打开包里的 `试玩说明.txt` 即可查看该版本的操作。

**先确认手里的程序版本。** 旧包 b02 可以完成 F5 练习。要在同一窗口按 F6 重开工程，请将明确支持 F6 的新版试玩包完整解压到新目录。精简或离线只决定运行时从哪里加载。

- **F5** 只更新右卡在场景中的透明度覆盖，保留本局领取进度。
- **F6** 重读同一工程，成功后回到可领取模式，进度归零。F5 或 F6 失败都会保留原局。修复文件、保存，再按同一个键。
- **R** 只重置当前模式下的进度，不读取新文件。

## 在副本上试一次重载

1. 复制整个 `StarlightShop` 到新位置，启动副本。按 **2**，点击右卡的宝石。只有右卡显示重试。按 **3** 开启领取，按 **R** 重置，再领取左卡。
2. 用文本编辑器打开副本的 `project/assets/scene.json`，找到 `localId` 为 `"17"` 的右卡。保留原字段，添加下面的 `overrides`。以 UTF-8 保存，回游戏按 **F5**。右侧剑、辉光和宝石变淡，左卡仍已领取。
3. 暂时把 `node` 改为 `"99"`，保存后按 **F5**。重读失败时保留上一次可用画面。改回 `"9"`，保存再按 **F5**。只练这一步时，删除整条 `overrides` 和前面的逗号，保存再按 **F5** 恢复默认值。继续下一节就保留 0.5。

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

## 新版练习 · 改成“星尘”奖励

接着在副本的 `project/assets` 编辑。除特别说明外，每次修改后都以 UTF-8 保存，回游戏按 **F6**。同一份游戏可以一直开着。下面的编号都是文件里 `localId` 的值。

| 文件 | 改动和验证 |
| --- | --- |
| 场景 `scene.json` | 保留右卡的 0.5，按 F6 后左卡又能领，右剑仍然半透明。错误节点 `"99"` 也会被 F6 拒绝，改回 `"9"` 再试 |
| 模板 `sword.json` | 在节点 9 的 Sprite 11 中把 `"fields": {}` 改为 `"fields": { "opacity": 0.75 }`。左剑变淡，右剑仍用 0.5。把数字写成 `true` 会失败，恢复 0.75 后再试 |
| 界面 `panel.json` | 把 Text 174 的 `text` 改为 `"星尘"`。清成 `""` 会失败，填回“星尘”再试。接着把 Button 17 自己的 `layout.width` 从 80 改到 120，子面板 172 不动。点加宽的部分领取右卡 |
| 特效 `stars.json` | 把 `emitters[0].count` 从 12 改成 `-1`，重开失败，右卡仍已领，左卡还能领。改成 6 并重开，计数回到 0/2。领取“星尘”会发射 6 粒星光 |

最后把右卡场景覆盖改成 0.3，保存后按 **F5**。右剑和宝石更淡，领取进度、新按钮和星光设置仍在。把原目录里这四份文件复制回副本，再按一次 **F6**。两剑恢复原亮度，右按钮显示“右卡”、宽 80，领取时又会发射 12 粒。详见[随包练习](guide.txt)和[逐帧验证](../reopen/README.md)。

## 从已核对的构建重做两版

RFFLOW-02-KIT 使用[原构建流程](../README.md)产生的 `build.json` 和完整的 `play/`。把两项放在同一目录，用制作时另存的清单 SHA-256 核对输入。请使用已登记的仓外路径，输出子目录必须尚未存在。

- **复现旧包**　下面保留 b02 示例和原摘要。将 `$build` 指向这份构建，脚本自动选用[原版 F5 说明](guide-f5.txt)，无需手动替换文件。
- **制作支持 F6 的新包**　从[开发副本重开四类 JSON](../../../../specs/011-refactor/evidence/TASK-011-14.md#开发副本重开四类-json)取得同一轮的构建目录和清单摘要，一起替换 `$build` 和 `$pin`，再为 `$work` 选新位置。脚本自动选用[新版 F5 与 F6 说明](guide.txt)。

在仓库根用 PowerShell 和 Python 3.11+ 运行。制作及这两项检查仅使用 Python 标准库，无需启动游戏、.NET 或显卡。

```powershell
$build = 'C:/NovaCounterExample/b02'
$work = 'C:/NovaCounterExample/kits'
$pin = 'a8d24f79d6534f964c3a6a3c4f07cffab0ec02edba00bcbafec57002b86aa403'
$kit = 'tests/refactor/consumer/portable'
python -B -X utf8 "$kit/portable.py" --build $build --pin $pin --out "$work/out"
python -B -X utf8 -m unittest discover -s $kit -p test_portable.py -v
python -B -X utf8 "$kit/test_portable.py" --build $build --pin $pin --out "$work/check"
```

制作命令打印 `out/summary.json` 的 SHA-256。清单列出两份 ZIP 的字节数、摘要和逐文件摘要。可用 `Get-FileHash "$work/out/*.zip" -Algorithm SHA256` 对照。测试在 `check` 下使用独立副本篡改并恢复输入，验证错误拒绝，以及中文和空格路径下重建的 ZIP、展开目录与清单一致。ZIP 固定排序和时间。逐字节复现时，请使用同一份构建和对应的说明、启动器，保持 Python 和 zlib 版本一致。

### 如何匹配随包说明

[制作脚本](portable.py)先核对指定摘要的 `build.json` 和 `play/` 内的文件，再检查三项标记。前两项是清单 `inputs` 中是否分别列有游戏源码 `Reopen.cs`、`ReopenExercise.cs`，第三项是开发版 `play/app/Counter.dll` 内是否含 UTF-16LE 编码的 `--exercise-assets`。三项都缺时使用旧版说明，三项齐全时使用新版说明。其余六种组合均拒绝打包。遇到这种情况，请取回同一次构建的清单与完整目录。

精简包和离线包都将选中的文件写为 `StarlightShop/试玩说明.txt`。匹配说明只检查文件，F6 的实际效果见[逐帧验证](../reopen/README.md)。

脚本复用 [run.py](../run.py) 的清单与目录检查，限定原始双卡工程和运行时清单。两版都保留开发应用和源工程，使用本目录的启动器。离线版另含 `runtime/LICENSE.txt`、`runtime/ThirdPartyNotices.txt` 及对应运行时。更换运行时或初始工程需重新核对清单。内部交接只取所需的 ZIP 与摘要，保留含本机路径的构建清单和测试目录在本地。

需要隐藏窗口回放时，在解压目录执行 `.\Play.cmd --out "全新仓外目录"`。这一步实际使用 Windows 窗口、.NET 和显卡，按[协作规程](../../../../docs/engineering/COLLABORATION.md)另行登记调度。离线制作检查只核验文件。
