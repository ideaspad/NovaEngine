# 星港客户区的系统输出更新时间

PLROUND-03 的补充观测。按[计时契约](../../../../specs/012-game/data-model.md#cost)先登记设备、版本、画布、输入和独占前台时段。Windows x64、Python 3.11+ 和 DXGI 1.2，借用同一条[玩家路线](../../flow/player/player_window.py)。采集器不启动玩家，不改宿主、服务或系统设置。

## 指标和边界

- [AcquireNextFrame](https://learn.microsoft.com/windows/win32/api/dxgi1_2/nf-dxgi1_2-idxgioutputduplication-acquirenextframe) 返回所选显示输出的帧元数据和 GPU 资源句柄。对资源只调用 Release，既不映射也不拷贝纹理，不读取任何像素、鼠标坐标或形状。仅在内存中对[更新矩形](https://learn.microsoft.com/windows/win32/api/dxgi1_2/nf-dxgi1_2-idxgioutputduplication-getframedirtyrects)做归属判断，不记录区域外的坐标、画面或时间序列。
- [LastPresentTime](https://learn.microsoft.com/windows/win32/api/dxgi1_2/ns-dxgi1_2-dxgi_outdupl_frame_info) 是系统对桌面图像最后一次更新记录的 QPC 值。DXGI 不在此字段提供窗口身份。星港缩放路径的 [ViewBlit](../../../../hosts/windows/application/native/surface.cpp) 写满客户区，因此只接受完整匹配一个客户区的脏矩形。窗口必须属于本次玩家，始终在前台、位置与尺寸不变，采集前后均无遮挡并位于单个未旋转输出内。
- `outputUpdate` 表示按区域归属的系统输出更新间隔。它无法确认每次提交一定刷新了可见内容、像素一定变化或显示器实际上发光。需要直接交换链的系统显示指标时，另行使用[单 PID PresentMon](../display_timing/README.md)核对可见链。不得将隐藏链、全局合成频率或此处的区域归属推成逐窗硬件扫描时间。

## 使用

默认只接受零参数 `Window` 的 pack 档。单独测量零参数开发档时使用 `PreviewWindow`，在 `OutputTiming` 与 `report` 上都显式传入 `profile="preview"`，命令行用 `--profile preview`。按[玩家约定](../../flow/player/README.md)验证对应的记录格式、健康回执和启动参数。开发档与玩家发行档分列。

把本目录加入 Python 搜索路径后，在已核对的实玩驱动中调用。为每个玩家进程单独指定全新的仓外目录。原路线、时限和验收断言保持不变。观测会额外创建 D3D11 设备，原路线开始前最多等待首样本 1.5 秒。两版比较应使用相同观测方式。

~~~python
from output_timing import OutputTiming

probe = None
try:
    with Window(app, work, canvas) as player:
        probe = OutputTiming(player, timing_dir)
        try:
            run_original_route(player)
        finally:
            probe.stop_sampling()
finally:
    if probe is not None:
        result = probe.finish()
~~~

先复核原实玩报告。保管 `result["pin"]`，在 Windows 仓库根目录可执行以下纯 CPU 自测与离线复核。

~~~powershell
$test = 'tests/play/desktop/output_timing'
python -I -B -S -X utf8 -m unittest discover -s $test -v
python -I -B -S -O -X utf8 "$test/output_timing.py" --out $timingDir --capture $captureFile --pin $pin
~~~

## 复核

`output.json` 绑定玩家 PID、HWND、程序和健康摘要、时钟频率及区域。每个有效样本依次记录连续片段号、获取前的纳秒时刻、原始 QPC 计数、获取后的纳秒时刻。时间戳必须落在该次获取边界内。原始窗口已就绪，且尚未请求关闭。合并、累计多帧、移动、保护内容、边界跨越、局部更新和时间过早等情况单列计数并切断相邻间隔。只有指针发生变化、或完全在客户区之外的更新不充当游戏帧。主动最小化和恢复期间暂停采样，恢复后开始新片段。

`report.json` 的 `measured` 汇总整个观测时段，`matched` 只覆盖两版共用的 zh-down 到 settled。逐项检查 `samples`、`intervals`、`excludedPairs`、`headMs`、`tailMs` 及 `observedMs` 相对 `spanMs` 的覆盖。缺失间隔不插值，不拼接不连续样本。分位数采用最近秩。发生错误、失焦或遮挡、无有效间隔、覆盖不足时，原始数据只能用于诊断，不能给出完整实玩达标结论。
