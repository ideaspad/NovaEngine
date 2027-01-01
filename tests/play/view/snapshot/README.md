# PLVIEW-02 · 控件画序与确认展示

[Nova.Ui.cs](../../../../sdk/presentation/ui/Nova.Ui.cs) 为每个视口提供一个 `UiViewport`。游戏声明控件、动作、皮肤与来源，宿主确认实际展示结果。输入只查询最后确认的快照。这里验证 [TEST-012-07](../../../../specs/012-game/contracts/view.md) 的 CPU 路径，展示回执由 [Program.cs](Program.cs) 注入。窗口、GPU 读回、真机命中和游戏受理另行验收。

## 游戏接入

1. 在游戏线程为每个视口创建一个 `UiViewport`。按从后到前的画序提交 `UiControl`，在 `UiOwner` 中保留 World、场景装入实例、局部号、控件代次、业务键和可选的 `FloatSlot` 源地址。列表复用槽位时更换业务键与代次。
2. 调用 `viewport.Prepare(frame, controls)`。同一帧可多次重绘，每次成功准备须使用更高的 `Version`。帧号、绑定与同一目标代次不能回退。若使用原生布局，先以 `session.Prepare` 取得 `layout`，用 `UiControl.FromRow` 构造皮肤，再调用 `viewport.Prepare(frame, controls, session, layout)`。已合成到目标像素的字形色带使用 `targetPixels: true`，避免重复变换和调节透明度。
3. 依次消费候选的 `Commands`。每个控件先画 `Background`、`Content`、`Effect`、`Foreground`，再画下一个控件。同槽保持原序。命令携带目标、混合模式、不透明度及裁剪后的目标矩形 `Pixels` 和归一化纹理矩形 `UV`。宿主须保留这些信息。仅支持全纹理的精灵接口应使用完整纹理或纯色笔刷，避免把整张图拉伸进裁剪区域。
4. 只调用一次 `viewport.Present(candidate, submission, presented)`。提交失败用 `0, false`，提交成功但展示失败用实际提交号和 `false`。非零提交号严格递增，失败也消耗该号。联合路径由视口转交原生会话，游戏无须再次确认布局。仅成功回执发布 `Shown`。失败时保留有效旧布局，已失效的业务绑定须调用 `Invalidate()` 并在恢复时提高 `BindingGeneration`。
5. 指针槽位为 0 至 63。按下调用 `Press(pointer, x, y)`。同步有序事件用 `Release(pointer, x, y)`。异步事件在按下时保留返回的 `Gesture` 票据，释放时传给第四个参数。只在返回值的 `Activated` 为真时执行一次 `Action`，按 `Consumed` 决定是否继续分发。失焦时调用 `Blur()`，中断当前交互用 `CancelCaptures()`。重绑、场景替换、控件禁用、弹层覆盖或目标换代会取消旧按压。

控件与皮肤矩形使用同一本地坐标。当前矩形管线接受正比例缩放、非等比正缩放和平移，拒绝旋转、剪切和翻转。两层裁剪都用目标像素，与安全区和控件范围取交集，左上边界包含、右下边界排除。装饰和特效默认穿透，透明弹层可显式设为 `UiInput.Block`。在 `Shown.HitStack(x, y)` 中按逆序读取命中和被遮挡项，缺少来源或输入声明的区域标记 `Known=false`。命中范围本身不能证明纹理中的某个像素确实可见。

## 复测

从仓库根运行。使用 .NET 10、同一工程的类型制品和新的仓外输出目录。以下 PowerShell 变量分别指向 dotnet 可执行文件、类型工程目录和输出目录。

```powershell
python -I -B -S -X utf8 tests/play/view/snapshot/run.py --dotnet $dotnet --types $types --out $out
```

- `--types` 下的 `bin/` 或 `client/` 须包含配套的 `Nova.Assets.dll`、`Nova.Language.dll`、`Nova.Scene.dll` 和 `Game.Types.dll`。
- 默认通过公开安装脚本使用 SDK 源码。可追加 `--managed $uiAssembly` 指定已构建的 `Nova.Ui.dll`。同目录存在 `presentation.json` 时会核对程序集与资产读取器摘要。
- 预览工程含 `project/types.json` 时，可追加 `--native $uiBridge` 指定 CPU 库 `NovaUiBinding.dll`，验证原生布局与托管视口共同确认、候选混用拒绝、失效及恢复。

输出含 `commands.jsonl`、各步日志、`result.json`。检查 80 到 120 的原始宽度反例、五种设计尺寸、装饰穿透、控件叠放、21,000 个裁剪采样点、拒绝过时票据以及恢复后的下一次操作。保留失败目录，重测选择新目录。
