# RFUI-01 布局、绑定与展示回执

对应 [TEST-011-08](../../../specs/011-refactor/contracts/presentation.md)。本目录检查独立安装的候选服务。原 RmlUi、窗口栈和默认 SDK 入口保持原样。Windows 测试使用实际 DirectWrite 和 CoreCLR，展示回执由测试宿主提供。它不能证明屏幕实际显示、操作系统输入或其他平台表现。

## 复验

从项目根运行。需要 Python 3.11+、CMake 3.23+、Ninja、VS 2022 x64 Build Tools 和 Windows SDK。使用新建的仓外绝对路径。完整测试还需 .NET 10、[RFTYPE-03](../../../specs/011-refactor/evidence/TASK-011-02.md) 的 full/types.json 和同目录 Nova.Types.g.cs，按协作规程独占 windows-coreclr。以下为本机输入示例，输出路径每轮更换。

```powershell
$vs = "D:/UnityBuildTools2022"
$dotnet = "$env:LOCALAPPDATA/NovaEngine/dotnet-10.0.405/dotnet.exe"
$types = "E:/NovaRefSelection/run2/full/types.json"
python -B tests/refactor/ui/run.py --out C:/NovaUiChecks/RFUI-01-native --vs-root $vs --native-only
python -B tests/refactor/ui/run.py --out C:/NovaUiChecks/RFUI-01-full --vs-root $vs --dotnet $dotnet --types $types
```

- `inputs.json` 固定本次源码和声明摘要。各级 `commands.jsonl` 和日志保留实际命令、退出状态及负例。检查全过才写总 `summary.json`，仅原生档标为 `nativeOnly`。
- `native/install.json` 列出布局、带桥、带桥和文字三档移位后的文件、导入库及头文件。核对 C ABI 版本、大小、导出，检查错误链接、冲突安装、缺组件与混前缀。布局库独立于文字、World、RHI、VFX 和托管运行时。
- `oracle/events.jsonl` 按 85 条独立预期核对回执、焦点、矩形、来源和命中。该组使用固定字度量，`native/text.json` 另记实际 DirectWrite 的中文回退、显式字体、混排、换行与失败恢复。
- 完整档的 `package/summary.json` 记录离线构建和错误安装样本。外部应用只引用移位后的 Nova.Ui、Nova.Assets、Game.Types 程序集和原生桥，`app/summary.json` 记录输入、实际部署文件、字段投影、动作和拒绝结果。

## 调用边界

用 `find_package(NovaUiLayout CONFIG REQUIRED COMPONENTS Layout)` 和 `Nova::UiLayout` 装入原生实现。构建时可用 `NOVA_UI_TEXT_WIN32` 或 `NOVA_UI_BINDING` 分别启用 `Nova::UiTextWin32` 或 `Nova::UiBinding`，两项默认关闭。C 入口需先检查 ABI 和三个结构大小。自定义文字回调在原生 API 传入，标准 C 桥用带文字档处理非空文本。

1. 每个运行时和显示面由所属线程持有一个 `Service`。传入按 children 顺序先序展开的森林，根的 parent 为 kNone。控件用根 GUID、实例、代次、完整放置链及局部标识寻址。默认样式、主题、局部、实例依次覆盖。诊断掩码表示最终生效层，显式零值可覆盖旧值。
2. `Prepare` 借用输入至调用结束。文字回调期间保持输入不变。服务以两个可复用缓冲区独立存放候选和已展示快照，复制字符串及放置链。单个缓冲区上限 64 MiB，单批最多 65,536 节点，放置链最多 256 项，文本最多 65,536 个 UTF-8 字节。容量不足或投影失败保持已展示结果。
3. 视口和安全区用目标像素，节点偏移、间距、字号和尺寸用逻辑单位。父级约束向下传递，文字与子项的测量结果向上传递，再按横排、竖排或叠放向下排列。排列主轴按子项尺寸推进，对齐和拉伸作用于交叉轴。超出父框的内容仅在开启裁剪时被父框截断，最终受安全区约束。当前每个候选完整重算。
4. 宿主按 `Candidate().rows` 画序处理。变换把局部逻辑坐标映射到目标像素，裁剪已经包含祖先。图片和特效插槽须带宿主提供的非零资源标识。宿主负责实际解析资源，并在 EffectSlot 位置组合特效。默认 Pass 的插槽不截获输入。
5. 将实际展示结果、帧、候选版本、目标与代次、递增提交号交给 `Present`。版本只在准备成功时消耗。每次准备会撤销旧候选。错帧、错目标、错版本和复用的提交号不消费候选。匹配回执消费候选，展示失败保留旧布局与可用焦点。将取证成败与展示成败分开，取证失败只补取证。
6. `HitTest` 对 `Shown()` 逆序检查同一变换与半开裁剪。原生行和文本均为借用，最迟在下次成功展示或服务析构前结束对已展示行的读取。候选借用在下一次准备、回执处理或失效时结束。卸载时先 `Invalidate` 撤销当前绑定，旧命中返回 Block，重新装入时增加绑定代次。
7. C# 从 AssetGraph 读取布局和文字，以类型化参数补充主题、投影与动作。运行时字段按完整放置链校验，`Action<ulong>` 接收当前局部标识。SDK 随成功展示切换可调用的路由。游戏持有领取资格、请求及结果。

关键用例固定右按钮左上角为 (660, 238)。宽 80 时 (760, 270) 未命中，宽改为 120 后，待展示和失败展示时仍未命中。修复并实际接收成功回执后该点命中，(780, 270) 始终位于右边界外。另验缩放、安全区、嵌套裁剪、穿透、禁用、错签名、跨会话旧回执及重绑。指针捕获、输入法和列表复用归 RFUI-02，默认实现对照归 RFUI-03。
