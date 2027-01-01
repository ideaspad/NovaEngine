# PLVIEW-03 中文段落与点击

一个可点击按钮拥有一段文字。按钮和文字各有一个固定来源编号。改变宽度时，整个段落始终是同一文字节点、同一张 A8 遮罩。运行旧版 E4 用例保留其拆行对照，新版成功条件要求单段落。

## 复跑 Windows x64 CPU 验收

在项目根执行。使用 Python 3.11+、CMake、Ninja、带 Windows SDK 的 MSVC x64、.NET 10 SDK 和已安装的 Microsoft YaHei UI、Segoe UI 字体。本命令在仓外新目录生成所有输出。设置下面的路径为本机已有安装。

~~~powershell
$env:PATH = "E:/NovaCMakeStock30/cmake-4.5.2-windows-x86_64/bin;$env:PATH"
python -I -B -S -X utf8 tests/play/view/text/run.py `
  --dotnet C:/NovaRFFlowRun/private/dotnet.exe `
  --kit C:/NovaFlowLabPack-d39060c2/lab01/StarlightLab/StarlightCode `
  --sdk E:/NovaS2-1dc/types3/preview-Starport `
  --vs-root "C:/Program Files (x86)/Microsoft Visual Studio/18/BuildTools" `
  --out E:/NovaTextCheck01
~~~

旧版工具包提供历史程序集、类型表和效果引用。星港的预览目录提供项目类型、资产读取库和匹配的类型表。脚本在空目录重新编译原生文字和 UI 库，再编译新版 C# 合成代码。已有窗口宿主时，附加 <code>--deployed &lt;目录&gt;</code>，脚本还会复制该目录中的 NovaGlyphs.dll 与 NovaUiBinding.dll，用同一组原生探针和同一 C# 程序比对完整回执。原目录保持只读。

- 读取 report.json 的 native、managed.before、managed.after、managed.mixed 和可选 deployed。输入摘要在 inputs，命令在 commands.jsonl，逐步输出在 logs。保留操作系统、工具链、运行时、字体、控件、行范围、可见区域、覆盖图摘要、点击坐标和相应展示版本。
- 两个历史案例先出现布局成功、合成拒绝的结果。新版核对 100 像素两行、74 像素三行、还原后按字节相等，另验原先 12 字的三行案例。覆盖率逐像素对照裁剪后的全部绘制命令。固定宽度下还比较软换行与 CRLF，测试空行、代理对、回退、缩放、安全区、内边距和拉伸。
- 旧的单行 API 保持原签名和拒绝硬换行的行为。部署多行必须同时更新 NovaGlyphs.dll 与 UI、合成程序集。缺少新导出时报告 GlyphStatus.Version，保留已展示控件和动作。测试用例同时检查混装后的单行恢复、错误行数、容量不足、无效 UTF-8 和缺失字体等失败不发布任何局部结果。
- 输入组合、重复提交、失焦后迟到提交和软键盘目标矩形由控件事件验证。脚本不创建窗口，不调起操作系统输入法或软键盘。CPU 人工展示回执只用于验证动作路由。可见窗口、GPU 回读、真实输入法和移动平台需分别取证。
- 在 managed.after.crossFrame 中检查按下与释放之间的展示回执。动作编号固定且第二帧已展示时，只触发一次第二帧委托。若动作编号改变，已展示的第二帧拒绝这次释放。第二帧展示失败时，两种编号策略都只触发第一帧委托。重复释放不会再次触发。

## 对接窗口

在宿主工程加入 TextCase.cs 和同版 Nova.Ui.props、Nova.Ui.Controls.props、Nova.Composition.props。复用星港预览生成的类型表构造 Nova.Play.TextCase。调用 Prepare 后，按 PaintFrame.Commands 原序逐条提交，所有命令的纹理槽为 0，使用 1×1 白纹理乘以直通 RGBA。不要再将 Glyphs 叠画一次。

窗口持续重绘同一按钮时，调用 <code>Prepare(tick, width, stableAction: true)</code>。每帧注册当前委托，业务动作编号固定为 1000。默认参数值为 false，用于保留 E4 逐帧更换动作编号的对照。

每个候选只报告一次真实展示结果。成功后用 InkPoint 选每行已通过裁剪的像素，以像素中心调用 FocusAndClick。跨帧操作通过 Session.Process 分别传入按下和释放事件，保持同一指针编号。核对 Session.Focused、LastActionTick、Clicks 和窗口回读。线性 UNORM 目标可用 ExpectedRgba 计算底色与遮罩混合，采样坐标相对 GlyphMask.X 和 Y。半开裁剪区外不得出现该控件的贡献或操作。

GlyphMask.Lines 保留完整布局范围，包含被裁剪的行。Start 和 Length 按 UTF-16 代码单元计，Length 包含行尾的 NewlineLength。Top 从段落顶部起算，Baseline 以各行顶部为原点。测量宽度直接来自布局，独立于取整后的位图宽度。
