# 在同一窗口核对画布像素和点击

[PLVIEW · TEST-012-07](../../../../specs/012-game/contracts/view.md) 的 Windows x64 验收桥使用 [S2 原生宿主](../../edit/desktop/native/live_direct.cpp) 的资源挂载、纹理槽与直绘。每次运行选定一份画布、一份内容和一个可见客户区。切换画布尺寸时退出本次运行，保留原始证据，再开新实例。

## 编译与离线检查

在仓库根的 x64 MSVC 开发者 PowerShell 中提供 CMake、Ninja、Python 3.11+、.NET SDK 10.0.405。把 `$s1` 指向含 `native-sdk` 的 S1 安装，`$bin` 指向已核对的游戏构建中含 `Nova.Language.dll` 的目录，`$dotnet` 指向 `dotnet.exe`，`$out` 指向仓外新目录。

~~~powershell
python -I -B -S -X utf8 tests/play/view/surface/check.py --sdk $s1 --type-bin $bin --dotnet $dotnet --out $out
~~~

命令构建 `native/LiveDirect.dll`，检查 C++ 行解码、托管回执布局、未打开时的 DLL 调用、十组坐标映射和投影。检查没有打开窗口或启动设备。输入摘要和 DLL 摘要随结果输出，编译日志在 `native.log` 和 `managed.log`。生产安装物不包含这个验收器。

## 接入上层宿主

- 一起编译 [Surface.cs](host/Surface.cs)、[Viewport.cs](host/Viewport.cs) 和 [S2 的 P/Invoke 声明](../../edit/desktop/host/Surface.Native.cs)，引用同版 `Nova.Language.dll`。在宿主输出目录放本次构建的 `LiveDirect.dll`。S2 的 `Surface.cs` 和同名 DLL 保持在各自目录。
- 在创建线程执行 `new Live.Surface(width, height, title, art, compatibility, artPin, firstGuid, divisor, phaseX, phaseY)`。最后三个整数默认 0。首次呈现前等待 `Focused`。只消费 `Pump()` 返回的 `Edge[]`，失焦、遮挡、Esc 或关闭时停测并保存已有证据。线程 DPI 设置随 `Dispose()` 恢复。
- 每帧 `Draw(rows, pixels)` 接受 1 至 65,536 条连续记录，`pixels` 是 `Width * Height * 4` 字节的顶端起行 RGBA8。每条 10 个 uint，前六项为两行仿射矩阵的浮点位模式，后四项为 `0xRRGGBBAA`、标签、纹理槽 0 至 15、对象编号。传入时去掉 GameFrame 头。GameFrame 自身仍限 128 条。拼入额外 UI 时使用独立缓冲，按既定画序把文字的每一条水平色带转换为原作 0 号白色纹理槽上的矩形。长流先分段解码，再整帧提交一次。
- 对照 `Receipt` 的 `Frame`、`Device`、`Epoch`、`Completion`、`Records`、`DrawCalls` 和 `Submitted`、`Readback`、`Presented`。三项状态分别描述原生提交、全尺寸读回和 DXGI 呈现。缩放时，调用还须成功将选取的像素写入前台窗口才会返回。独立的桌面证据由上层在 `Handle` 的可见且无遮挡客户区采集。失败时不得用补画重放业务或发布新命中表。

## 分开保存画布和显示

默认选择能放入工作区且同时整除宽高的最小正整数 `Divisor`。指定正数可为受限位置选择更小的客户区。禁止拉伸、裁剪和高宽不等比缩放。在 2560 × 1390 的可用工作区，默认结果如下。

| GPU 画布 | 可见客户区 | Divisor | 显示方式 |
| --- | --- | ---: | --- |
| 960 × 540、432 × 720、393 × 853、768 × 1024 | 与画布相同 | 1 | D3D12 直接呈现至可见窗口 |
| 1080 × 1800 | 540 × 900 | 2 | 全尺寸 D3D12 隐藏窗口读回，另在可见窗口显示抽样 |
| 1080 × 2400 | 540 × 1200 | 2 | 同上，指定 3 时为 360 × 800 |
| 720 × 1600 | 360 × 800 | 2 | 同上 |

记录画布 `Width`、`Height`、显示 `ClientWidth`、`ClientHeight`、`Scaled`、`Divisor`、`PhaseX`、`PhaseY`。在每帧保存全尺寸 RGBA 和独立桌面截图。桌面点 `(x, y)` 对应画布点 `(x * Divisor + PhaseX, y * Divisor + PhaseY)`，显示与输入共用该映射。每个偏移量须在 `[0, Divisor)`。逐点比较桌面 RGB 与该点的原始读回值。超屏画布的桌面证据只覆盖选中的像素，不能作为全尺寸实屏记录。

例如 1080 × 1800 默认映射把客户区两点 (505, 765)、(510, 765) 分别送往 (1010, 1530)、(1020, 1530)。720 × 1600 分两轮取值，横向偏移 1 时 (336, 680) 送往 (673, 1360)，偏移 0 时 (340, 680) 送往 (680, 1360)。保留每次原始按下、释放的客户区位置与实际收到的画布坐标。越界松开保持越界。
