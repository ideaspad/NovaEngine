# 星港换肤、按钮命中和恢复

[PLVIEW-02 / TEST-012-07](../../../../specs/012-game/contracts/view.md) 的 CPU 回放。游戏使用[原始飞行脚本](../../../../games/Starport/Scripts/Game.cs)、原 PNG 和[创作工程](../../../../games/authoring/Starport/nova.project.json)。宿主提交与展示回执在本测试里模拟。可见窗口、GPU 读回、真实设备输入另行取证。

## 复跑

在 Windows x64 仓库根执行，使用 Python 3.11+、.NET SDK 10.0.405 和运行时 10.0.16。先按[双工程安装复验](../../loop/install/README.md)准备可信候选，核对星港两档的会话与表现库回执。运行库摘要只覆盖公共安装，测试还会执行候选的游戏组件。输出和事务目录都用仓外新路径。事务目录放在支持 USN 和 TxF 的 NTFS 卷上，只存一份小型工程副本。

~~~powershell
$net = 'C:/NovaRFFlowRun/private/dotnet.exe'
$kit = 'E:/NovaS3-typefactory/candidate2'
$pin = '5ad950ba3d03babfce2c8819ff511aacfbd8ef32e761b7bb18e6d6e41c95d8bd'
$out = 'E:/NovaS3-Recheck/星港按钮'
$tx = 'C:/NovaS3-Recheck/星港按钮事务'
python -I -B -S -X utf8 tests/play/view/starport/run.py --dotnet $net --candidate $kit --runtime-pin $pin --out $out --transaction $tx
python -I -B -S -X utf8 tests/play/view/starport/verify.py $out
~~~

[驱动](run.py)先核验安装、会话、创作工程和程序集，复用[编辑操作](../../edit/port/operate.py)在副本上依次取得共享、拆分、加宽、撤销四份状态。预览读工程，打包档的应用只收到 DLL、运行配置和四份交付目录。初始交付逐文件核对原包，撤销后两档的资产版本都应回到拆分后的值。按钮由实际组件的状态选择。

## 窗口接入与点位

[stage.py](stage.py) 的 `stage(destination, ui_source=False)` 将原作飞行逻辑、[按钮取值](../../edit/portplay/Buttons.cs)、[游戏适配](PortView.cs)和[尾焰](../plume/Plume.cs)写入独立构建目录。搭配同档 `client/` 七份托管 DLL 与 `presentation/<档位>-Starport/Nova.Ui.dll`，打包档定义 `NOVA_PACK_ONLY`。转换位置有唯一性检查。游戏和 SDK 安装保留原样。

一个视口创建一份 `Desktop.Port`，设好 `WorldId`、`Target`，调用 `Stage(Buttons.Read(directory, pin, buildId))`。预览的后两项传空值。每帧调用 `Update(ref frame)`，按 GameFrame 原序提交绘制，保存本帧 `Candidate` 并调用 `Present(ticket, submission, presented)`。提交失败传 0 和 false。实际提交号按视口递增。失焦调用 `CancelCaptures()`，暂停和恢复调用 `Suspend()` 与 `Resume()`，结束由 GameHost 调用 `Stop(Session)`。重开创建新实例。每个候选只回执一次。

[routes.py](routes.py) 生成 `events.json` 和 `recovery-events.json`。选同一 session 的完整序列，按视口内整数坐标按下和释放。下表的三个字形点依次触发英文升空、左侧切中文、中文降落。同一行共用纵坐标。默认和自定义皮肤使用相同点位。

| 视口 | y | 中文地面新增区域 x | 新右界外首个整数 x | 原位三个 x | 重叠三个 x |
| --- | ---: | ---: | ---: | --- | --- |
| 1080 × 1800 | 1530 | 1010 | 1020 | 769 / 229 / 863 | 439 / 229 / 533 |
| 1080 × 2400 | 2040 | 1010 | 1020 | 769 / 229 / 863 | 439 / 229 / 533 |
| 720 × 1600 | 1360 | 673 | 680 | 513 / 153 / 575 | 293 / 153 / 355 |
| 768 × 1024 | 870 | 690 | 696 | 553 / 169 / 606 | 288 / 169 / 342 |
| 393 × 853 | 725 | 368 | 372 | 280 / 83 / 314 | 160 / 83 / 194 |

- `resize-source` 检查中文地面按钮从 378 加宽到 420。提交或展示失败仍使用旧布局。英文、空中、下降、独立放置与撤销后保持 378。1080 × 1800 另测半开边界 599、600、1019、1020。实际落地依据高度判定。
- `normal-good` 与 `overlap-good` 固定时刻，左标题在纹理 09、10 间切换再还原，随后点字形。自定义皮肤按控件依次绘制底板、内容、亮边、前景，横纵裁剪分别生效。只在 `-bad` 对照里将左标题推迟到画序尾部。原位不相交，重叠错序应报告冲突区域和双方来源。
- `held` 和 `recover-*` 检查失焦、丢失捕获、换绑、重开、禁用、恢复。旧按压释放不能启动火箭，新按压只升空一次。完成升空后原扩边已为空白，重复释放无动作，控件内的重复释放被拦截。
- `cold-fail-submit` 和 `cold-fail-present` 分别让最初两帧提交或展示失败。首次装入的绑定可供重试，展示确认前不接收点击。跨过首次展示的旧按压不会触发动作，再次按下释放可升空。

## 核对结果

`summary.json` 包含原始记录摘要、两档各 1110 帧主回放与 520 帧恢复回放的统计、40 组标题对照和 12 项错误记录拒绝原因。两档逐帧核对绘制、命中与业务状态。预览文件名、封包 GUID 路径和内容版本按各自来源复算。`verify.py` 从磁盘重读原始记录，用脚本重新生成预期并比对摘要。

[Replay.cs](Replay.cs) 记录每次事件的视口、实例、版本、提交号、绑定、命中栈和动作。`stack` 取自输入前最后展示的几何快照，失效后仍可用于诊断。`inputVersion=0` 时没有可操作的展示版。只有有效展示版上同一次按压的释放回执激活后才执行业务。左键的来源为原游戏脚本与 09、10 号贴图，结构化来源标记为未知。右键对应组件字段 `width`。

本适配接收按时间顺序交付的 [GameFrame 指针事件](../../../../sdk/csharp/Nova.Game.cs)。跨帧按下和释放可以相隔很久。事件只有指针号，没有手势代次。外部异步队列若允许旧释放晚于同号新按压到达，需要在进入 GameFrame 前按原始按压票据过滤。直接使用 [UiViewport](../../../../sdk/presentation/ui/Nova.Ui.cs) 的异步宿主可以在释放时传回 Press 产生的 Gesture。

[像素核对](pixels.py)解码 p、q 两套原图，在像素中心做最近邻取样。1080 宽时左标题共 4397 个变化点，正确重叠时右按钮盖住其中 1530 个，错序时这 1530 个点出现在右按钮范围。实际窗口采样和显示结果以图形验收记录为准。
