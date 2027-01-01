# PLVIEW-01 · 重叠的双卡标题

[画面与命中契约](../../../../specs/012-game/contracts/view.md) · [E4 原反例](../../../../reports/architecture-639675f/evidence.md#e4) · [试玩皮肤](../../../refactor/consumer/game/Showcase.cs)

《星辉商店》在按钮主体之后统一补画标题。把右按钮移到 x=240 后，左标题可见的笔画落入右按钮命中区。在 (252, 262) 按下并释放，原画面是左字形的 `FFEDC5FF`，实际领取右卡。修复让每个按钮在后一个按钮的底板绘制前完成自己的标题。同一位置随之显示右底板的 `203048FF`。布局、字形、颜色、命中规则和业务都保留。

## 复跑

在 Windows x64 和仓库根使用 Python 3.11+、.NET 10 x64、微软雅黑 UI 以及[原体验包](../../../../reports/architecture-639675f/probes/README.md)的 `StarlightLab.zip`。文件 SHA-256 为 `6c9f63e3dfba1c8c20c7c37f285dee62171234e349d7423f067d81bcce63c4a6`。选新的仓外输出目录。复查已有档只执行最后一行。

~~~powershell
$order = 'tests/play/view/order'
$out = 'E:/NovaS3-s2e1/r03'
python -I -B -S -X utf8 -m unittest discover -s $order -p "test_*.py" -v
python -I -B -S -X utf8 "$order/run.py" build --lab C:/NovaFlowLabPack-d39060c2/lab01/StarlightLab.zip --dotnet C:/NovaRFFlowRun/private/dotnet.exe --out $out
# 以下 capture 用独占 Windows-GPU 时段，只在本次构建的可信目录运行。
python -I -B -S -X utf8 "$order/run.py" capture --run $out
python -I -B -S -X utf8 "$order/check.py" --run $out
~~~

1. [构建](run.py) 从已校验包取出同一份 StarlightCode，在两份隔离副本里加入历史 [View.cs](../../../../reports/architecture-639675f/probes/View.cs) 和 [Order.cs](Order.cs)。候选只替换 `Showcase.cs`。CPU 分别按静止和双侧各 12 颗星光构建绘制列表。将左标题的一段命令移回原位置，全部命令须与原版逐字节一致。保留 `old-cpu`、`new-cpu` 两组 `.quads` 及 `build.json`。
2. 采集时先用原版执行 `View.cs` 的 `Overlap`，保留日志和 `legacy/` 的八张回读帧。候选按四种横坐标各打开两次，左标题依次为「左卡」「原卡」。每次比较正常画序、故意恢复旧画序、重新正常展示。随后对两个可见的全覆盖字形向隐藏窗口发送按下和释放，按 R 重置后重新点两侧。每个输入都核对已展示布局与窗口回执。
3. [离线检查器](check.py) 读取 `artifacts.json`、原始命令、960 × 540 RGBA8、`hits.json`、`draw*.json` 及 `actions.json`。故意恢复旧画序必须报告 `caption_hit_conflict`，给出变化区域及 `assets/panel.json` 的标题 164 和按钮 17 两处来源。修复版只改标题时要求右侧无变化。恢复和 R 重置时均比对完整画面。[单测](test_order.py) 另查缺失点击、错误命中区域、过期版本和重复领取等判定条件。

## 2026-12-31 实测

基线 `1dcaa0d` 加已交付的 S2 工作区，负责人 `s2-e1`。Windows 10 19045 x64、Python 3.15.3、.NET SDK 10.0.405、运行时 10.0.16，D3D12 隐藏窗口，适配器 `10de:24c9`。原版和候选 Release 构建均为 0 错误、0 警告。CPU 八组对照一致。每组仅提前 204 条「原卡」命令，静止总数 9,470，有星光时 9,746。

| 右按钮 x | 旧画序换左标题，全帧 / 右区 | 新画序换左标题，全帧 / 右区 | 保持标题只换画序，左卡 / 原卡 | 两侧实点 x，y 均为 262 |
| ---: | ---: | ---: | ---: | --- |
| 660 | 232 / 0 | 232 / 0 | 0 / 0 | 238、704 |
| 300 | 232 / 0 | 232 / 0 | 0 / 0 | 238、344 |
| 270 | 232 / 0 | 232 / 0 | 12 / 12 | 238、314 |
| 240 | 232 / 191 | 41 / 0 | 303 / 338 | 238、284 |

原版基础合成四档均为 397 / 0。x=240 的冲突区域含端点，x 为 240 到 253，y 为 261 到 278。仅换画序时所有差异都位于右按钮内。x=270 的 12 个差异在两个标题下都存在。每档恢复后点左、右各领一次，重置后重复。请求、领取和星光计数均从 0 到 1、2，重置归零后再到 1、2。两次正常展示后的 UI 版本为 1、2，重置后为 7，最后一次释放后为 11。共 36 条候选输入，60 张候选帧和 8 张历史探针帧。9 项单测通过，普通与 `-O` 离线检查输出一致。

仓外记录在 `E:/NovaS3-s2e1/`。首次 `r01` 的 XML 编码名 `utf8` 被 MSBuild 拒绝，修正为 `utf-8`。第二次 `r02` 验证恢复画序、实点和 R 重置。定版 `r03` 增加 R 后重试及已展示版本。其 `artifacts.json` SHA-256 为 `7f1b668797cca692c1f8ee7981caa4a97b87c75e0a55c9b34e5dda0af339f964`。独立复核人 `s2-e1audit` 复算 109 项摘要、命令、像素和输入，记录在 `E:/NovaS3-e1audit/order-r03-gpu.json`，SHA-256 为 `9ca5b06f6b052300b73c1223c5a191a53404f5f976ddcfe2fcdc11255f81f9b3`。

本项只验证商店隐藏窗口及定向消息，未测真人误点率、可见桌面或移动设备。《星港》两种皮肤和升降动作另按 PLVIEW-02 验收。旧开发包保留作原始输入，使用修复时需从新皮肤源码重编。
