# Windows 环境快照

[PLPORT-01](../../../../../specs/012-game/contracts/targets.md) 在同一台目标机分别核对两款游戏的实际后端、输入与恢复。[计时约定](../../../../../specs/012-game/data-model.md#cost)要求在测量前登记显示、设备与缓存条件。本工具只记录采样时的操作系统环境，可在每轮开始前和结束后各取一份，另行登记游戏版本、窗口、负载与缓存。

在项目根用 Windows 10 或更新的 x64 Python 3.11+ 运行。需要系统自带的 Windows PowerShell 和已运行的 WMI。用全新仓外目录，单独保存终端打印的 reportPin。

~~~powershell
$tool = 'tests/play/targets/windows/environment'
$out = Join-Path $env:TEMP ('nova-env-' + [guid]::NewGuid())
python -I -B -S -X utf8 "$tool/snapshot.py" capture --out $out
~~~

将独立取得的 reportPin 作为下列命令的 $pin。复核先检查 report.json 的 SHA-256，再从 raw.json 重算报告，逐字节比较。摘要只能核对交接前后一致性，不能认证发送者或证明样本属于某个游戏进程。复核和单测均不采集设备。

~~~powershell
python -I -B -S -O -X utf8 "$tool/snapshot.py" verify --out $out --pin $pin
python -I -B -S -X utf8 -m unittest discover -s $tool -v
~~~

## 如何判读

- raw.json 只保存 UTC 采集区间、选定的操作系统和硬件字段、主屏设置、远程会话标记、供电与 XInput 调用结果。没有账号、主机名、序列号、设备实例路径或按键状态。工具不创窗、不创图形设备，不改变系统设置或服务。
- Win32_VideoController 列举系统报告的适配器与驱动，可包含虚拟设备。实际 D3D12 适配器、特征级别、DXGI 交换链、是否发生回退都须从同次游戏运行另验。远程会话标记为假也不能证明物理显示或独占前台。
- EnumDisplaySettingsW 的主屏模式以像素、标称整数 Hz 记录。0 或 1 表示无有效频率。GetScaleFactorForMonitor 的缩放百分比按 96 DPI 换算估值，GetDpiForSystem 在未感知 DPI 的采集进程里可能返回 96。游戏窗口实际 DPI、跨屏切换和呈现间隔另测。参见[显示计时](../../../desktop/display_timing/README.md)。
- GetSystemPowerStatus 的 ACLineStatus 为 1 表示外接电源，0 表示离线。未知项为 null。未测温度、功耗与热降频。
- XInput 1.4 只调用 XInputGetCapabilities，限定 GAMEPAD。四槽依次记录返回码，0 表示当时可用，1167 表示未连接，其他错误或接口缺失记为未知。即使检测到手柄，仍需用真实手柄在游戏内核对操作、失焦和恢复。其他输入协议未检查。
