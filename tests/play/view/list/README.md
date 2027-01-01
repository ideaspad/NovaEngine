# PLVIEW-03 · 四槽列表与跨屏焦点

[ListCase.cs](ListCase.cs) 用星港预览工程的字段声明加载一份内存 UI 资产。列表共 4,096 个业务项，只有 4 个按钮和前后两个占位节点。每次可见 2 项。按[呈现契约](../../../../specs/012-game/contracts/view.md)保留 [E4 重复尾键反例](../../../../reports/architecture-639675f/evidence.md#e4)。

## 游戏接入

1. 将 [ListCase.cs](ListCase.cs) 编入宿主，引用同一会话的 `Game.Types`、`Nova.Language`、`Nova.Scene`、`Nova.Assets` 和 `Nova.Ui`。把 `NovaUiBinding.dll` 放在应用目录。用 `new Nova.Play.View.ListCase(File.ReadAllBytes(typesPath))` 构造实例，退出时调用 `Dispose()`。先展示第 0、1 项，再请求滚动。
2. 每帧调用 `Input(ref frame)` 处理有序指针边沿。把手柄或方向键的上、下分别映射到 `Move(-1)`、`Move(1)`，确认映射到 `Activate()`。失焦时调用 `Blur()`。同一次点击只走一条输入路径。需要注入单个指针事件时可直接调用 `Press`、`Release`。
3. 调用 `Draw(ref frame)` 输出实际精灵。每份成功准备的候选只传一次 `Present(serial, ok)`，使用宿主真实结果。提交失败传 `0, false`，展示失败传本次非零提交号与 `false`。非零提交号严格递增。成功回执先联合发布布局与画面，再按业务键聚焦。失败保留上一版的 `Layout`、`Display`、`Top` 和 `Focused`。
4. 在 432 × 720 画布上调用 `Jump(4093)`，成功展示后再依次向下两次，每次等待展示。末屏的 4094 和 4095 分别在 (216, 292) 与 (216, 380)。列表范围为 `[32,400) × [248,424)`。画布变化时两轴同乘 `min(width/432, height/720)`。左侧金色条代表焦点。以 `Hit(x, y)`、`LastActivated` 和 `Activations` 交叉核对可见项和动作次数。

复用到自己的等高列表时，在数据改变后重建 [UiListIndex](../../../../sdk/presentation/ui/Nova.Ui.Controls.cs)。按数据顺序传入唯一非零的 64 位键。`Locate`、`Move` 返回下一窗口，按 `First` 和 `Count` 重绑槽，按 `Top` 设置滚动位置，将相同业务键写入行的 `Payload` 与控件的 `Owner.Key`。确认展示后才调用 `UiSession.FocusListItem(listLocalId, key)`。它只解析已展示列表的直接子项，裁出视口的行不能获得焦点。旧控件可继续用原有接口，原生 ABI 保持不变。

## CPU 复验

从仓库根在 Windows x64 上运行。使用 Python 3.11+、.NET SDK 10.0.405 和同一份已验收的星港预览会话、呈现库。下面的 PowerShell 例子使用本机候选目录。将 `$out` 指向新的仓外目录。

```powershell
$dotnet = 'C:/NovaRFFlowRun/private/dotnet.exe'
$candidate = 'E:/NovaS3-typefactory/candidate2'
$types = "$candidate/preview-Starport"
$managed = "$candidate/presentation/preview-Starport/Nova.Ui.dll"
$native = 'E:/NovaS3-editalias/ui/bin/NovaUiBinding.dll'
$out = 'E:/NovaListRepeat'
python -I -B -S -X utf8 tests/play/view/list/run.py --dotnet $dotnet --types $types --managed $managed --native $native --out $out
```

去掉 `--managed $managed` 并更换输出目录，复验仓库中的 UI 源码。源码模式也接受含 `build.json` 的星港预览类型工程。交付模式检查 `session.json`、`project/types.json`、`presentation.json` 与实际程序集的关联。两种模式都会校验应用目录里的库，分别保留 `commands.jsonl`、编译日志、逐步记录 `report.json` 和输入摘要 `result.json`。

如需重建原生桥，下列命令使用 CMake 4.5.2、VS 18 2026 Build Tools、MSVC 19.52 和 Windows SDK 10.0.26100.0。将上方 `$native` 改为新安装路径。

```powershell
$base = 'E:/NovaListNativeRepeat'
cmake -S engine/ui/library -B "$base/build" -G "Visual Studio 18 2026" -A x64 -DNOVA_UI_BINDING=ON -DNOVA_UI_CONTROLS=ON -DNOVA_UI_TEXT_WIN32=ON "-DCMAKE_INSTALL_PREFIX=$base/ui"
cmake --build "$base/build" --config Release --target install --parallel 2
$native = "$base/ui/bin/NovaUiBinding.dll"
```

## 读报告

- `duplicate-tail` 将尾占位键改成第 4095 项的键。候选以 `InvalidTree` 拒绝，首屏仍可点击。修复后占位键与业务键分开。提交或展示失败不会发布候选，重放回执被拒绝。
- `rebound` 中旧按压的释放没有动作，迟到图片返回 `Stale`。新图片完成后出现绿色标记。回到原键时，第一代图片仍然过期。这里验证票据、状态和标记命令，不涉及 GPU 纹理上传。
- `offscreen-move-rejected` 的焦点保持在 4093，重试后依次到达 4094 和 4095。`next-4095` 的 47 条命令分属槽 5 和 6，业务键分别为 `f100000000000fff` 和 `f100000000001000`。确认 4095、分别点击两行后累计共 4 次动作，包含第一屏的点击。重复释放不会增加次数。
- [Program.cs](Program.cs) 再完整往返，含两端停留共 8,192 帧。每帧核对可见项、布局与绘制版本、焦点、裁剪和写入 `GameFrame` 的精灵。测试使用原生布局与输入服务，展示回执由程序注入。实体手柄、可见窗口、GPU 读回与移动真机需要各自的实测记录。
