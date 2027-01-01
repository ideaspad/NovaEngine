# Windows 玩家呈现间隔与客户区观测

对应 PLROUND-03 的本机成本复核。先登记设备和独占桌面，按[计时约定](../../../../specs/012-game/data-model.md#cost)冻结画布、缩放、显示条件、输入路线、进程数、冷暖条件和预算。工具只附加到本次 [player_window.Window](../../flow/player/player_window.py) 启动并确认就绪的玩家进程，不写安装目录，不录制全系统 ETL，也不启用输入跟踪。

使用 [Intel PresentMon 2.6.1](https://github.com/GameTechDev/PresentMon/releases/tag/v2.6.1) x64 的便携控制台程序，无需安装服务。独立核对 Authenticode 状态为 Valid、证书主体为 Intel Corporation，并把 SHA-256 与本版 `809c339627136cb618b1c702a330045614d90bed42a9a4c74f0d817d8142845a` 比对。系统策略或权限不允许创建跟踪会话时保留失败，不请求提权或关闭其他会话。

## 接入已有实玩

默认只接受 `Window` 的 pack 档与 `nova.play.player.v1`。测量[零参数开发档](../../flow/player/README.md)时单独使用 `PreviewWindow`，采集和复验均显式传入 `profile="preview"`，命令行用 `--profile preview`。此时验证 `nova.play.realtime-preview.v1`、健康回执的 preview 档、仅含程序路径的启动参数以及采集档位。两种报告分开保管，旧版无档位的观察记录只按 pack 复核。

[配对驱动](../player_cost/run.py) 已接入两款游戏。先从本轮冻结记录取公开交付配置、配置摘要、对应游戏的验收卡和已构建的计数读取器。按预约串行运行，每轮使用新的仓外目录，换游戏时也要更换卡和目录。下例采用 PowerShell，`$game` 取 `Starfall` 或 `Starport`。

~~~powershell
$driver = 'tests/play/desktop/player_cost/run.py'
python -I -B -S -X utf8 $driver live $game --public $public --pin $publicPin --oracle $oracle --out $out --exclusive-desktop --reader $reader --presentmon $pm
python -I -B -S -O -X utf8 $driver replay $game --public $public --pin $publicPin --oracle $oracle --out $out --report-pin $reportPin
~~~

在仓外已有的验收驱动中，把本目录加入 Python 搜索路径并导入 `DisplayTiming`。保留原路线中每个输入、时限和验收判据。以同一游戏、同一版面、相同动作、相同观测方式为一组，单独记录采集开销。每个进程都分配独立、全新的仓外 `timing_dir`，与玩家工作目录分开。检查驱动自身的原始判据与重放结果后，再引用以下数据。

~~~python
from display_timing import DisplayTiming

observer = None
try:
    with Window(app, work, canvas) as player:
        observer = DisplayTiming(player, timing_dir, presentmon_exe)
        try:
            run_original_route(player)
        finally:
            observer.stop_sampling()
finally:
    if observer is not None:
        result = observer.finish()
~~~

`stop_sampling` 通知窗口采集程序在目标仍然存活时释放资源，PresentMon 继续运行。`finish` 在原窗口正常退出并生成 capture.json 后回收 PresentMon 会话，再重算报告。客户区采样线程退出超时会保留原始样本和调用栈。分别保存每次报告的 pin，不能对同一目录重复执行采集。原玩家发生异常时保留所有失败输入和日志，不能合并到成功分布。对已知的同一批次，用独立保管的摘要复验，无需启动游戏或访问设备。

~~~powershell
$test = 'tests/play/desktop/display_timing'
python -I -B -S -X utf8 -m unittest discover -s $test -v
python -I -B -S -O -X utf8 "$test/display_timing.py" --out $timingDir --capture $captureFile --pin $pin
~~~

## 星港玩家包的可见缩放链

仅在已核验的 Windows x64 D3D12 星港玩家包上启用此项。先用[整数缩放验证](../scaled_player/README.md)对同一套 A 安装运行像素实测，独立保管构建和像素记录的 SHA-256。构建目录含 `build.json` 和 `app`，像素目录含 `pixels.json` 与三组原件。采集和离线复验都需要显式传入这四项。以下路径采用 Python 的 `Path`。

~~~python
visible = dict(build=build_dir, pin=build_pin, out=pixels_dir, pixels_pin=pixels_pin)
observer = DisplayTiming(player, timing_dir, presentmon_exe, visible=visible)
~~~

采集时使用原路线传入 `Window` 的 `expected_business`。A 对应原装业务，B 仍从 A 安装启动，由更新链提供预期的 B 模块和清单摘要。观察记录固定这对摘要和业务版本，外层验收还要对照已核验的发布输入和更新记录。此模式直接观察单 PID 的 PresentMon 输出，不启动额外的客户区采样线程，也不能与 `compositor=True` 混用。两个档位分别准备构建目录、像素原件及独立摘要。

关窗后和离线复算时，`report(timing_dir, capture_file, visible=visible)` 重新读取构建和像素原件，调用 `pixels.replay` 校验全部应用文件、窗口尺寸、三帧像素及错相位负例。再核对健康回执、A 安装、业务版本、进程和各次模块观测中的宿主及 NovaSurface 摘要。用独立保管的显示报告摘要核验本次输出。

~~~powershell
python -I -B -S -O -X utf8 "$test/display_timing.py" --out $timingDir --capture $captureFile --pin $pin --visible-build $buildDir --build-pin $buildPin --pixels $pixelsDir --pixels-pin $pixelsPin
~~~

`visible` 只说明所核验的缩放链身份。单一 PID、单一交换链、有效递增的 QPC、无未知显示戳且至少两帧显示时，才可使用无错误报告中的 `presentMon.osDisplay`。正常丢弃的帧仍单列。显示戳倒序或未知时保留有效的提交分布，禁止跨缺口推算显示间隔。新观察记录缺少独立摘要会被拒绝。旧记录默认沿用原报告口径，即使另有可核验的同构建 A 像素证据，也须将显式重算结果与原报告分开保管。

## 星港零参数预览的可见缩放链

仅适用于启用了应用私有缩放支持、零参数启动时直接向可见窗口呈现的星港预览构建。先用同一套 A 预览安装和[预览像素脚本](../scaled_player/preview_pixels.py)确认 1080 × 1800 画布投影到 540 × 900 客户区时的像素。采集、复算分别使用以下接口，`preview` 中四项均来自该预览批次。

~~~python
preview = dict(build=preview_dir, pin=preview_pin, out=pixels_dir, pixels_pin=pixels_pin)
observer = DisplayTiming(preview_window, timing_dir, presentmon_exe, profile="preview", visible=preview)
# 在 stop_sampling 和 finish 后独立复验
result = report(timing_dir, capture_file, profile="preview", visible=preview)
~~~

~~~powershell
python -I -B -S -O -X utf8 "$test/display_timing.py" --profile preview --out $timingDir --capture $captureFile --pin $pin --visible-build $previewDir --build-pin $previewPin --pixels $pixelsDir --pixels-pin $pixelsPin
~~~

只接受 `PreviewWindow` 的 `nova.play.realtime-preview.v1`、同一进程的预览健康回执与加载记录。除 A 安装、实际 A 或 B 业务、宿主和 NovaSurface 外，还核对 `NovaDirectPreview.dll` 的安装文件、像素记录和本次进程摘要，写入 `visible.directPreviewPin`。预览像素复算使用 `preview_pixels.replay`。必须在采集时就绑定证据，旧预览客户区采样记录不能事后改标。受控 `--session`、自定义采样相位、隐藏交换链和玩家包的像素记录均不纳入此项。显示时戳沿用前述单链和 QPC 判据。

## 单窗口合成时钟

在 Windows 10 1903 或更高版本的 64 位 Python 环境中，用 `DisplayTiming(player, timing_dir, presentmon_exe, compositor=True)` 开启 Windows.Graphics.Capture。此模式需要系统 WinRT 和 D3D11 硬件设备。它可能触发系统捕获边框，需重新确认原有无遮挡与截图判据。两组对比应统一使用相同的采集方式。

采集器在独立 Python 子进程的 STA 主线程上运行消息循环，收到本次玩家的 PID、程序路径、窗口句柄和尺寸后再次核对身份。[CreateForWindow](https://learn.microsoft.com/windows/win32/api/windows.graphics.capture.interop/nf-windows-graphics-capture-interop-igraphicscaptureiteminterop-createforwindow) 只绑定当前玩家的前台窗口。从四帧缓冲池读取各帧的尺寸和 [SystemRelativeTime](https://learn.microsoft.com/uwp/api/windows.graphics.capture.direct3d11captureframe.systemrelativetime)，无需拷贝或保存纹理。原始文件 `compositor.json` 中每个样本分别记录合成器渲染时刻和 Python 收到该帧的时刻，统一换算为 QPC 纳秒。仅计算启动捕获之后、请求关窗之前收到的帧，另记早期帧数和尾部帧数。

实玩开始前等待首帧，最多 25 秒。停止时等待该子进程自行退出，超过 3 秒时仅终止该子进程。若启动失败，保留卡点和错误原因，并在 `observer.json` 写入 `clientFallback`，改采客户区摘要。正常启动时不轮询摘要。两种情况都在启动阶段结束后开启 PresentMon，启动等待不计入相邻帧间隔。合成时钟与回退数据应分列，任一组回退时不能给出合成间隔的两版对比。

报告的 `compositor.composition` 计算合成时间间隔，`arrival` 计算接收时间间隔。缓冲区溢出、静止帧、系统指针和采集线程自身延迟都可能影响样本。合成时刻不保证一一对应游戏提交，更不能推出显示器扫描时刻。采集报错、失焦中断或无有效间隔时，保留原始数据，单列未通过项。

## 读取记录

星港的 `staged` 和 `cold` 有主动最小化步骤。全程分布保留停顿，`suspensionsNs` 列出从最小化开始到恢复并完成前台检查的区间。另列的 `foregroundPresentCall`、`foregroundComposition` 或 `foregroundSampling` 等字段只统计与这些区间无交集的相邻间隔，不把暂停两侧样本拼接在一起。非预期失焦由 `interrupted` 标出。比较两版时还要限定相同动作范围。

- `observer.json` 绑定本次玩家的进程号、窗口、程序和健康摘要、尺寸、计数频率及采集命令。PresentMon 按 PID、独立会话名、v1 指标和 QPC 计数采集，保留丢弃帧。进程未就绪时段、采集初始化和关窗后的尾部不能推算为实玩帧。进程不匹配、多交换链、迟到或倒序等异常需查原 CSV、返回码和错误日志。`presentMonError` 有值时不能使用该次输出判定达标。
- `presentCall` 使用 DXGI Present 调用时刻的相邻差值。[PresentMon 指标](https://github.com/GameTechDev/PresentMon/blob/v2.6.1/README-ConsoleApplication.md)中，v1 的 QPCTime 对应该调用，msUntilDisplayed 是从调用到系统观测到显示的间隔。在单一可见 DXGI 交换链上，`osDisplay` 以该两项之和为时间戳，仅计算已显示帧的相邻间隔。已报告的丢弃帧不产生新时间戳，间隔保留到下一次实际显示，无法判定的显示戳不补值。没有足够数据时返回 null。
- 旧版缩放链使用隐藏 DXGI 窗口，通过 GDI 向可见客户区写图。该路径和未显式核验的缩放档一律保持 `osDisplay` 为 null。默认采样线程在 DwmFlush 后仅对本游戏 HWND 读取客户区并即时计算摘要，不存像素。`sampling` 是相邻取样时间差，`changeObservation` 是先后观测到不同内容的间隔。静止画面、相同画面重复呈现和采样漏帧都会影响该值。中断或错误应单列，不得用它代替真实显示频率。
- 各组按最近秩报告 P50、P95、P99 和最大值，单位毫秒。16.67 和 33.33 ms 只作候选分界。此处未测宿主的逻辑帧起点、显示器扫描和物理出光。即使系统已经观测显示，`physicalDisplay` 也保持 null。Windows 8.1 起 [DwmGetCompositionTimingInfo](https://learn.microsoft.com/windows/win32/api/dwmapi/nf-dwmapi-dwmgetcompositiontiminginfo) 要求 HWND 为 NULL，因此本工具不使用全局桌面合成频率替代玩家成绩。
