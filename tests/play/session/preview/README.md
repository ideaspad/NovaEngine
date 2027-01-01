# 双工程从画面选取到源文件撤销

[开发会话契约](../../../../specs/012-game/contracts/session.md) ·
[安装输入](../../loop/install/README.md) · [会话 CLI](../cli/README.md) ·
[写入与授权](../edit/README.md)

[run.py](run.py) 在每款游戏独立的托管进程里加载真实场景，运行游戏组件并将绘制命令合成到离屏缓冲。宿主在画面换入后给出 CPU 回执。开发者的选取和 Agent 的查询各自计算同一坐标，比较来源、实例、声明层和运行值。整个过程不打开窗口。D3D12 展示、系统输入和随包玩法需要单独取证。

## 从同一安装复跑两款游戏

在仓库根使用 Windows x64、Python 3.11+、.NET SDK 10 和本地已核对的安装。`$kit` 包含 `RuntimeSDK/Authoring`、`preview-Starfall` 和 `preview-Starport`。每份预览保留 `session.json`、`client` 与 `project`。命令会执行安装中的游戏代码，先按交接记录核对运行库、两个预览会话及 Agent 安装摘要。`--projects` 与 `--out` 都用已登记的仓外新目录。前者要求支持逐文件 USN 与事务重命名的本地 NTFS 卷。

~~~powershell
$kit = 'E:/NovaS3-typefactory/candidate2'
$net = 'C:/NovaRFFlowRun/private/dotnet.exe'
$agent = 'E:/NovaS3-editcli/AgentSDK/nova_agent.py'
$pin = 'c7edd33401489d6deb9647e6ce59e0bba34c3966b140ba8ce5ce4a08fe0b97ae'
$inputs = @('--sessions', $kit, '--dotnet', $net, '--agent', $agent, '--agent-pin', $pin)
python -I -B -S -X utf8 tests/play/session/preview/run.py @inputs --projects C:/NovaS3-Recheck/isolated --out E:/NovaS3-Recheck/preview
~~~

省略 `--agent` 和 `--agent-pin` 可对照仓内 CLI。场景准备使用安装中的 EditSDK。测试夹具、机库画面源码、PNG 和解码器来自本仓。两份工程分别复制，缓存、编译和事务输出均留在仓外。初始步骤为星潮添加第 18 号放置并移至首位，为星港把中文地面状态拆成 18 号放置。后续撤销回到这个起点。

| 检查 | 星潮 | 星港 |
| --- | --- | --- |
| 显示与选取 | 960 × 540 的第一行，初始点 (340,126)，改后 (360,126) | 432 × 720 的中文地面按钮，中心固定 (324,612) |
| 半秒后的读取 | 按 16、17、18 比较，位移从 20、20、20 变为 20、20、40，只有 18 的速度从 40 变为 80 | 只有状态 1 的宽度从 378 变为 420，状态 0 和 2 均保留 378 |
| 边界点 | 绕中心旋转后的透明角保留命中记录，拒绝选取 | (404,612) 仅在加宽时可选，对应原设计点 (1010,1530) |
| 撤销 | 恢复模板速度，工程字节和画面摘要回到起点 | 恢复模板宽度，保持中文地面分支独立 |

**星港透明边缘回归。** 点击沿输入坐标取样，离屏绘制沿像素中心取样。测试比较同一输入点在 C# 选取和 CLI 中的结果。原绘制矩阵来自 float32，例中的平移量 248.39999389648438 若写成 248.4，再由 CLI 以双精度读取，会让 (250,590) 从不透明纹素 (4,21) 移至透明纹素 (3,20)。采集器将坐标和矩阵元素先无损提升至双精度，再输出 JSON。保留以下真实贴图反例。

| 宽度 | 输入坐标 | 同一点的期望 |
| --- | --- | --- |
| 378 | (250,590)、(398,590) | 前者命中纹素 (4,21)，后者被透明覆盖拒绝 |
| 420 | (240,592)、(241,592) | 分别命中纹素 (0,26) 和 (2,26) |
| 两者 | (324.1,612.1) | 以宿主实际接收的单精度坐标传给 CLI，均命中纹素 (189,76) |

## 同一宿主的三个阶段

[drive.py](drive.py) 的 `prepare` 返回独立副本的 `project` 路径。`exercise` 顺序请求 `initial`、`edited`、`undone` 三次回调。测试只为这些副本创建受限授权，逐份检查写集、旧值、修改层、重载损失和精确差异后批准。每次提交后按操作号查回执。原观察、原审批、过期实例和把共享源当作单局编辑都应失败。

~~~python
tools = dict(agent=agent_path, agent_pin=agent_pin)
p = drive.prepare(game, kit / ("preview-" + game), copies_root / game, output / game, **tools)
report = drive.exercise(game, p, output / game, render, copies=2, **tools)
~~~

`game` 取 `Starfall` 或 `Starport`。回调 `render(discovery, copies, label)` 的宿主在三次调用间始终拥有同一个 `World` 与 [SourcePreview](SourcePreview.cs)。按下列顺序驱动。

1. 用 `Reload(discovery, copies)` 接收带有贴图透明度的工程发现结果，核对已装入内容。每次显式重开主场景和附加副本，丢弃二者尚未保存的进度。只显示主场景，两个实例都进入影响检查。
2. 构造经过 500000000 纳秒的 `GameFrame`，调用 `Step(ref frame)`。使用实际提交的每条十个 uint 的绘制记录，跳过三个头字。收到提交和展示结果后调用 `Present(frameNumber, submission, submitted, presented, rows)`。每次后续确认的帧号、提交号都要递增。
3. 用 `drive.pick_point(game, label, width, height)` 找到本轮点位。窗口测试按真实输入取点，额外输入帧使用零模拟时间。最后一次确认展示后调用 `Select(x, y)`。回调返回同帧的 `{"view": Step结果, "observation": Present结果, "selection": Select结果}`。

[CpuHost.cs](CpuHost.cs) 另测首次提交尚未展示，以及已有画面后下一次展示失败。[采集器](../../../../engine/bridges/dev_session/PresentedSource.cs) 只在确认时更新选取依据。CPU 演示使用最近点纹理采样。宿主身份记录为 `cpu`，不会证明生产包中的动作已发生。窗口验证使用独立的 `device` 回执。最小预览只选择字段，按钮点击引起实际起飞属于玩法验收。

## 查看证据

`--out/report.json` 汇总各次操作、来源版本与 CPU 画面摘要。每款的 `exercise` 下保留三次 `*-capture.json`，`frame-checks` 留存未展示、重试和边界选取检查。每次 CLI 调用均记录参数、请求、响应和退出码。`--projects` 的 `*-observations` 目录保留授权、原始观察及取证文件，和工程副本分开。再次运行请换新目录，避免把上一次的授权或操作当作当前结果。
