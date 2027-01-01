# 星港尾焰逐帧复核

[PLVIEW-04 与 TEST-012-07](../../../../specs/012-game/contracts/view.md) · [原游戏](../../../../games/Starport/Scripts/Game.cs) · [共同适配](../starport/stage.py) · [双会话](../../loop/port/cases.py)

## 在同一份 SDK 上核对原作和候选

在仓库根运行，使用 S2 工程 SDK 及其清单指定的 .NET 10。输出选仓外新目录。此命令只跑 CPU。

```powershell
python -I -B -S -X utf8 tests/play/view/plume/run.py --sdk E:/NovaS2-1dc/ProjectSDK3 --dotnet C:/NovaRFFlowRun/private/dotnet.exe --out E:/MyStarportCheck/flight01
```

[运行器](run.py)在仓外编译两份原游戏。对照组只改命名空间。候选由同一份 `stage_plume` 把更新和绘制分开，加入 [Plume.cs](Plume.cs)。两组都走原始按钮、起降、贴图槽、发射参数与同一个 `Nova.Language.dll`。窗口版和双会话版另接入项目按钮。[CPU 驱动](Capture.cs)在测试端构造借用帧，每次 `Update` 后逐字比较常规画面的全部绘制命令，首次分歧保留两组原文。缩小容量和额外视口单独检验。

- `inputs.json` 和 `frames.jsonl` 保留输入、连续十个无符号字一条的命令、原版命令小端 SHA-256 和本局累计状态。原版无对应输入时摘要为空。
- `metrics.jsonl` 记录五档各 240 步的升空轨迹。每 120 步精确累计一秒。后 120 步逐帧计数，透明度至少 64，按粒子中心距中线严格超过 14 个设计像素区分左右，两边各至少 3 颗。容量 48，第二视口可用 128、3、0 个槽时均不能多推进或丢失池内轨迹。
- [独立核验](verify_plume.py)按活跃纳秒计算 92 颗每秒的累计需求，复算每颗的角度、抛物线、尺寸与颜色。挂起七秒不补算，下降停止新发射，分别在最后发射后 439 和 441 毫秒验存活与清空。反向复飞、限容 2、丢弃后再次发射分别留证。
- `spike.jsonl` 单独复现双会话起步时的两秒长帧，原游戏限制为 125 毫秒。该批在 540、548.333333、556.666666 毫秒各丢弃 1 颗。发射用整数纳秒，池年龄累计单精度秒数。名义年龄正好 440 毫秒时，首批 11 颗在此序列中仍占槽、透明度为 0，下一步回收。存活数量与可见数量分别计量。
- `summary.json` 记录 SDK、输入和产物摘要、各档最小左右数量与峰值。记录中的时间是模拟输入，不能用于推断实机帧率。

## 独立核对窗口读回

[inspect_plume.py](inspect_plume.py) 提供 `meter(rows, width, height, steady=True)` 和 `pixels(rgba, rows, width, height, theme="p")`。前者接收每帧的十列命令。升空前和下降时用 `steady=False`。后者接收同帧的原尺寸 RGBA8，按原 PNG 在像素中心点采样并依画序合成，另算去掉所有粒子的结果。只检验两图至少一个 RGB 通道相差 12 的位置，中心火焰和背景不计功。每侧至少 95% 的候选像素与读回各通道误差不超过 5，并沿用[旧窗口检查](../../../library/starport/screens.py)的最小面积门槛。提交、展示、屏幕截图和设备读回由窗口验收分别记录。

接入 [S3 桌面驱动](../desktop/Program.cs)时，`start` 为首条回复，`folder` 是本次运行的输出目录。传入起飞后连续 240 个模拟步的回复，按 120 Hz 给时。建议在第 121、160、200、240 步令 `Sample` 为真。拒绝的步骤也占宿主编号，文件名采用宿主步号。缩放窗口使用原画布尺寸，另按[桌面映射](../surface/README.md)核对实际屏幕。

```python
from inspect_plume import window_frame

width, height = start["logicalWidth"], start["logicalHeight"]
for n, frame in enumerate(flight_replies, 1):
    result = window_frame(folder, frame, width, height, steady=n > 120)
    if n > 120 and frame["sample"]:
        print(n, result["left"], result["right"], result["expected"], result["matched"])
```

若已有 S2 形式的归档，从独立保存的 `capture.json` 取得 `observed.json` 原摘要。下例用旧窗口校准，不能作为本轮五档实际展示的证据。

```powershell
$env:NOVA_PLUME_OBSERVED = "E:/NovaS2-1dc/windows-final/preview-Starport-03/observed.json"
$env:NOVA_PLUME_PIN = "5d387cdf709ece71fac7a7183659f32361dd564ffbdaff6a66d3bc3ad81c63b1"
python -I -B -S -X utf8 tests/play/view/plume/inspect_plume.py --observed $env:NOVA_PLUME_OBSERVED --pin $env:NOVA_PLUME_PIN --frame rising-4 --frame air-language-up --frame land-down
python -I -B -S -X utf8 -m unittest discover -s tests/play/view/plume -p "test_*.py" -v
```

[反例](test_plume.py)覆盖中线堆叠、刚好 14、透明度 63、标签与槽位错配、缺少一侧画面、命令颜色与读回不符。原工程的 p 和 q 两套素材仅槽 15 不同，两套尾焰像素相同，无法据此识别主题。
