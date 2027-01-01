# PLLOOP-02　星潮机库的双装入与卸载归属

[场景契约](../../../../specs/012-game/contracts/loop.md)要求同一机库可装入两次。这里用[机库编辑验收](../../edit/hangar/README.md)生成的 `speed-80` 和 `sorted-80`，分别从工程源和发行包读取。两个客户端共用同一份 `Nova.Scene.dll`。验证程序只在 CPU 上运行，图片检查覆盖读取、取消和租约释放，窗口展示与 GPU 在途资源另验。

## 在游戏中使用

旧的 `ProjectScene.Load` 仍然可以直接装入主场景。需要重复装入、附加装入或投递到帧末时，可先用[项目场景接口](../../../../sdk/packaging/authoring/SceneClient/ProjectScene.cs)准备一次定义。

```csharp
var hangar = ProjectScene.Prepare(projectDirectory, "starfall:hangar");
var primary = hangar.Load(world);
var request = world.Scenes.RequestLoadScene(
    _ => Task.FromResult(hangar.Definition), LoadSceneMode.Additive);
world.EndFrame();
var extra = hangar.Resolve(await request.Completion);
```

例子使用立即就绪的候选。跨帧任务由宿主继续推进帧末，完成后回到 World 所在线程取绑定。发行包调用 `Prepare` 时传入内容目录、已核准的目录清单摘要和构建 ID。每次提交前重新核对输入，模板已变更时重新准备。

同一份源地址可能对应两份正在运行的对象。临时回包要核对会话、World、装入实例、对象和组件的身份。绑定描述装入时的来源，实际操作前仍须检查对象存活及当前归属。`Transform.SetParent` 可改变层级激活状态，`MoveGameObjectToScene(item, target)` 只改变指定对象的卸载归属，传入 `null` 可让它常驻到主动销毁或 World 关闭。已卸载、其他定义创建的场景均无法通过 `Resolve`。零节点场景不会触发绑定回调，请调用 `hangar.Load(world, mode)` 直接登记该实例。

## 复跑

在仓库根使用 Python 3.11 以上版本和 .NET 10。`$sdkRun` 指向已核准的两份星潮客户端所在目录，`$round` 指向前述机库验收结果目录，`$out` 为仓外全新目录，`$dotnet` 指向 dotnet.exe。`$roundPin` 取自该轮已交接的 `result.json` 摘要。

```powershell
$preview = Get-Content -Raw -LiteralPath "$sdkRun/preview-Starfall.json" | ConvertFrom-Json
$pack = Get-Content -Raw -LiteralPath "$sdkRun/pack-Starfall.json" | ConvertFrom-Json
python -I -B -S -X utf8 tests/play/loop/ownership/run.py --dotnet $dotnet --build "$sdkRun/preview-Starfall" --preview-pin $preview.pin --pack "$sdkRun/pack-Starfall" --pack-pin $pack.pin --round $round --round-pin $roundPin --out $out
```

上述路径直接引用两份客户端中的七个 DLL，先校验会话清单，再核对复制到测试程序的每个 DLL。另可传入旧版类型构建目录和对应 `build.json` 摘要，由脚本从源码编译场景库。若同时传入 `--scene-bin`，改用该目录内的运行库和同版场景客户端源码。

## 核对结果

`result.json` 记录输入摘要、两档客户端、原序与重排后的对象、身份、值来源和生命周期。`primaryDx` 与 `extraDx` 按放置号 16、17、18 报告，均为 20、20、40。只把附加实例的 18 临时改为 60 后，下一次半秒该放置在两份机库的位移为 40、30。共享写入检查使用记录的两份活动实例，单局永久写回应得到 `shared_instance`。

`lifecycle` 可核对重开前后的装入号、旧订阅移除、迟到回包拒绝、停用与再激活，以及两次读图对应两次释放。其他断言包括跨 World 同号对象、显式转移、暂停时收尾、异步取消、旧组件替换、空场景、候选验证失败及激活后失败恢复。每档的 `command.json`、`run.json`、`build.log`、`stdout.json` 和 `stderr.log` 保留复查线索。
