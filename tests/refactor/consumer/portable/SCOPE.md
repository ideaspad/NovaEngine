# 星辉商店首帧变化范围

右卡 `17/4` 的 `Sprite.opacity` 同时影响剑、辉光和按钮上的宝石。用 [scope.py](scope.py) 核对两次试玩的首帧。**先按项目约定选定范围**，再查看结果。

| 必选参数 | 应发生变化的区域 |
| --- | --- |
| `--scope sword` | 右剑及辉光，宝石须不变 |
| `--scope sword-and-gem` | 右剑及辉光、按钮宝石，两区都要有变化 |

画面为 960 × 540 RGBA8，原点在左上角。剑区为 `[640,760) × [136,236)`，宝石区为 `[664,696) × [254,286)`。任一通道不同就计为一个像素。每个指定区域至少要变化一个像素，其他像素全部保持。

## 离线复查

准备两次独立运行 [Play.cmd --out](README.md) 得到的原始目录，以及各自的 `play.json` SHA-256。摘要请取自采集时另存的记录。用待验目录现算的摘要覆盖原值，会失去发现清单变动的依据。

在仓库根执行以下 PowerShell 示例。把路径换成两份录制所在的目录，`$beforePin` 和 `$afterPin` 分别填入独立留存的 64 位十六进制摘要。

```powershell
$before = 'C:/NovaShopReview/原样'
$after = 'C:/NovaShopReview/改动'
$beforePin = Read-Host '原样录制的 play.json SHA-256'
$afterPin = Read-Host '改动录制的 play.json SHA-256'
$check = 'tests/refactor/consumer/portable/scope.py'
python -B -X utf8 $check --before $before $beforePin --after $after $afterPin --scope sword
$LASTEXITCODE
```

使用 Python 3.11+ 标准库。命令只读每份目录中固定的 `play.json` 与 `initial.rgba`，不会启动游戏、写回工程或采集画面。标准输出为一个 JSON 对象。

| 退出码 | 含义 |
| --- | --- |
| 0 | 每个指定区域都变了，范围以外没有变化 |
| 1 | 有越界变化，或至少一个指定区域没变 |
| 2 | 参数错误、摘要不符、证据缺失或相互矛盾。查看 `error` |

例如，原版试玩将右卡透明度由 1 调为 0.3，实录首帧的 `changedPixels` 为 5,781。`byRegion` 分别给出剑区 5,397 和宝石区 384。若只允许剑变化，`outsideChanges` 为 384，`firstOutside` 为 `[677,258]`，退出 1。预先约定两区联动时，同一对画面越界为 0，退出 0。独立录制的原样图和恢复图完全相同时，两种范围都退出 1，`missing` 列出未变化的目标。这些像素计数只描述该批录制。

## 证据边界

检查器核对当前试玩格式的 14 项输入和 10 帧顺序，要求两个不同会话、同一组设备与首帧提交信息、成功呈现与读回，并核对首帧字节长度及 SHA-256。首帧须尚未交互或发奖。左卡 `16/4` 保持初始声明，右卡 `17/4 → 9 → 11` 可使用默认值或右侧实例的覆盖。其他工程排列和其他显示布局不在此约定内。

该结果只说明录制中声明的初始状态与像素范围。它无法证明实际写入过哪些文件、文件身份、像素所代表的对象或后续帧的表现，也不授予写入权限。完整游戏复验见[交互契约](../interaction.md)。

无设备合成测试使用人工指定的边缘像素、错误回执和变更后的清单，单独复查[区域比较](../../../../tools/qa_cli/preview_regions.py)的调用结果。

```powershell
python -B -X utf8 tests/refactor/consumer/portable/test_scope.py -v
```
