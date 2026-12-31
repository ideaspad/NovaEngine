# RFUI-02 控件状态、输入与列表复用

对应 [TEST-011-08](../../../../specs/011-refactor/contracts/presentation.md) 和 [RFUI-01](../README.md)。候选以 `NOVA_UI_CONTROLS` 启用，可独立选装 `NOVA_UI_IME_WIN32`。两项默认关闭。原布局库的 C 接口保持九个导出，启用控件的桥增加批处理和状态查询两个导出。C# 扩展和布局编入同一程序集，共用会话、当前路由和原生状态。

## 重跑

在仓外为本轮准备私有 .NET 10.0.405 SDK，使用 RFTYPE-03 full 声明。环境还需 Windows x64、Python 3.11+、CMake 3.23+、Ninja、VS 2022、Windows SDK、中文字体及可用的 IMM32 中文输入法。旧窗口栈按其原有目标用 Emscripten 3.1.56 和 Node 复测。默认读取本机的 .NET Web SDK 工具链，可用 `--toolchain` 指向 Emscripten.cmake。

```powershell
$work = "C:/NovaUiControls1d01"
$dotnet = "$work/dotnet/dotnet.exe"
$types = "E:/NovaRefSelection/run2/full/types.json"
$rml = "C:/NovaRefLead1bc89d64/rmlui-58c75153"
python -B tests/refactor/ui/controls/run.py --out "$work/RFUI-02-r02" --vs-root D:/UnityBuildTools2022 --dotnet $dotnet --types $types --rmlui $rml
```

以上为本机输入示例。复测时改用已登记的新仓外路径。在私有窗口和托管应用阶段分别登记 windows-imm32 和 windows-coreclr。仅复核原生与旧适配器时可以 `--native-only` 代替 `--dotnet` 及 `--types`，仍包含 Windows 私有窗口、原生布局和旧窗口栈。

## 事件时序

原生调用方先创建一个 `Service`，再用它构造同线程的 `Controls`。通过 `Controls` 准备、确认、命中、调焦和撤销，直接从原服务读取 `Shown()`、`Candidate()`、`Focused()`。旧状态在展示失败时保留。服务不保存第二份可写布局。准备期输入仍作用于已展示控件，交接时保留期间刚提交的文本和图片回执。

- **按压与捕获**　按序投递 0 到 63 的指针编号和目标像素。按下时捕获可用的控件代次，释放复核目标、可见范围、代次和启用状态。程序切焦点或键盘导航取消旧控件的捕获，两个独立指针各自跟踪按压。控制器只返回动作，不执行游戏逻辑。
- **失焦**　`Blur` 撤销候选、组合和捕获。普通重绘不能自行请求键盘。显式聚焦、有效新按下或键盘导航可恢复。无后续按下时，迟到的旧释放被吞掉。旧释放丢失时，同一编号下一次按下开始新手势。宿主须先按输入代次过滤乱序跨代释放。
- **模态**　最后一个 Layer 限制焦点和命中。Tab 与反向导航在该层循环。Esc 先撤销当前组合，再次按下才请求弹层动作。弹层由应用在成功展示时移除。移除中层只修正返回路径，顶层保留焦点。关窗或换绑时先调用 `Invalidate`，随后提高绑定代次。
- **文字**　`Keyboard()` 提供控件代次相关的令牌和目标像素区域。预编辑与已提交文本分开读取，提交、取消及焦点变动会撤销旧令牌。当前编辑支持尾部追加和按 UTF-8 码点退格，未覆盖整套字素簇选区编辑。
- **滚动和复用**　Scroll 和 List 自动裁剪。先调用 `ScrollTo`，再准备可见窗口，展示成功才改变 `Offset` 与命中。偏移使用逻辑单位，由宿主按完整内容范围约束。直接纵排滚动项须有明确高度，动态高度的内容可放在叠放容器中的子列。List 的直接子项以非零 `payload` 给出当前业务行键。相同控件换行产生新代次，A → B → A 也不得重用第一张 A 的图片回执。图片加载失败传入零资源，重试须重新请求票据。
- **托管批处理**　`UiSession.Process` 按序处理输入。单项失败单独报告，后续项目仍有独立结果。游戏回调若撤销当前路由，同批余下动作随之失效，禁止为恢复单条失败而重放整批。

## 核验范围

- `inputs.json` 与 `commands.jsonl` 记录输入、执行命令和日志摘要。各环节全部通过才产生汇总 `summary.json`。
- `native/install.json` 和 `cases/events.jsonl` 覆盖旧组件、三个新配置的移位消费、禁用选项、错误链接、旧 C 二进制和控件事件。检查焦点转移、丢失抬手、候选作废、嵌套弹层、列表换行及图片迟到。
- `ime/summary.json` 区分私有 HWND、HIMC 实测和定向注入。以 IMM32 写入并完成“你好”，核对实际提交字节与候选位置，单记系统可读的预编辑字节数。非空预编辑与回声检查也走 UTF-16 注入。软键盘仅验证请求、区域与失焦撤销，未验证键盘面板实际出屏或人工键入。
- `prior/summary.json` 完整复跑所选档位的 RFUI-01。完整档另用 `app/summary.json` 核验私有 .NET SDK 生成的扩展程序集、旧桥不支持可选入口时的报告、实际动作和原程序集字节。
- `reference/summary.json` 复跑锁定 RmlUi 的 Windows 适配器和 Node 下的 wasm32 窗口栈。结果只代表相应接口和输入路径。展示回执来自测试宿主，不代表物理显示、设备预算或默认切换结论。
