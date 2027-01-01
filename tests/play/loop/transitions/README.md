# PLLOOP-01、02 · 在帧内请求场景切换

[帧与场景契约](../../../../specs/012-game/contracts/loop.md) · [场景运行库](../../../../sdk/scene/Nova.Scene.cs) · [转场与恢复](Transitions.cs) · [取消与关闭](Ordering.cs) · [对象归属](Ownership.cs)

## 从行为发起请求

在创建 `World` 的线程上，行为收到一次有效输入后调用 `world.Scenes.RequestLoadScene(loader, cancellationToken: token, release: returnDefinition)`，保留返回的 `SceneLoadRequest`。提供者、取消令牌和归还回调沿用 `LoadSceneAsync` 的签名。老接口仍用于帧边界，在 `Update` 内直接调用仍会报错。

- 允许在 `Update` 或帧边界投递。一次成功的 `Advance` 遍历完所有行为后才在所属线程调用提供者。遍历异常会取消尚未启动的请求。暂停时可以跳过 `Advance`，仍须调用 `EndFrame` 来启动排队请求、发布已就绪的场景和完成销毁。
- 在 `EndFrame` 后查看 `request.Completion.IsCompleted`，未完成就等下一帧。避免在所属线程阻塞等待。记录 `request.Id` 时带上 World 身份，编号在同一 World 内递增。主场景的装入身份看 `Scene.InstanceId` 和 `SceneManager.MainGeneration`。同一份定义重新装入也产生新实例。
- 较新的有效主场景替换可以取消未提交的替换，附加装入独立处理。调用方的取消与提交只会有一方获胜。已返回的非空定义只归还一次。关闭后晚到的结果可能在工作线程归还，归还函数应能跨线程执行，不能更改 World。清理中的异常可查 `SceneManager.CleanupFailures`。

| 完成状态 | 可采取的操作 |
| --- | --- |
| 成功 | 读取 `Completion.Result`，开始下一帧的模拟 |
| 已取消 | 放弃旧请求。提交后取消不会撤回已发布的场景 |
| 失败且 `CommittedScene` 为空 | 查看 `Completion.Exception`，修复定义、绑定或验证错误后用新输入重试 |
| 失败且 `CommittedScene` 非空 | 场景已发布。检查 `LifecycleException.Failures` 的阶段和对象编号，显式恢复或停止。避免重放已经执行的激活副作用 |

在帧边界调用 `world.Scenes.MoveGameObjectToScene(item, target)` 只更改单个对象的卸载归属。传入 `null` 让它常驻至显式销毁或 World 关闭。父子关系、来源、变换和激活状态在转移时保持不变。卸载父对象所在场景时，归属其他场景的子对象会脱离父节点并保留世界变换。脱离停用父节点可能让它重新激活。

## 离线复验

在仓库根使用 Python 3.11+。PowerShell 变量 `$sdk` 指向含 `Nova.Language.dll` 的项目 SDK 根目录，`$dotnet` 指向 .NET SDK 10.0.405 的可执行文件，`$out` 是仓库和 SDK 之外尚不存在的新目录。

~~~powershell
python -I -B -S -X utf8 tests/play/loop/transitions/run.py --sdk $sdk --dotnet $dotnet --out $out --repeat 32
~~~

[脚本](run.py)用当前工作区的场景源码构建独立的 `Nova.Scene.dll`，再由消费程序复跑[原有的异步故障用例](../../../refactor/instances/lifetime/AsyncFaults.cs)、[E3 直接调用反例](../../../../reports/architecture-639675f/probes/Review.cs)对应行为和新增用例。每次运行包含 32 轮取消与完成测试，覆盖提供者返回任务前取消、提交后取消和两个工作线程竞争。默认运行一次。重复运行逐次对比输出，`result.json` 保存实际输入摘要、程序集摘要、重复次数与检查结果。这组 CPU 测试仅覆盖场景运行库，游戏输入、模拟时长、绘制和窗口另验。
