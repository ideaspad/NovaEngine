# RFSCENE-02 · 跨归属卸载与异步装入

沿用[房间工程](../README.md)和 [TEST-011-07](../../../../specs/011-refactor/spec.md)，在独立游戏程序集里验证场景的回收边界。涉及的 API 位于 `Nova.Gameplay`。卸载与异步装入只需基础场景包。共享资源池随可选的 NovaSceneAssets 提供。

## 玩家跟随马车

`world.Create` 创建的玩家属于 World。即使把玩家挂到某个房间的马车座位上，`player.Scene` 仍然为 `null`。玩家的激活状态随父级改变，回收归属保持不变。

- `cart.Destroy()` 只沿同归属子树回收。遇到玩家就断开父子关系，玩家下方挂着的房间包裹继续跟随玩家。
- `world.Scenes.UnloadScene(room)` 按场景实例回收全部归属对象，包括玩家下方的包裹及挂在另一辆马车上的包裹。第二次卸载同一实例无效果。另一 World 的实例会被拒绝。
- 两种操作都把幸存分支的根移到世界根，原世界矩阵直接作为新局部矩阵，保留剪切、反射和奇异变换。原对象和组件身份不变。失效对象立即退出查询，`OnDestroy` 在帧末执行。[Ownership.cs](Ownership.cs) 让玩家再次上车，通过第一步输入验证更新次数和后代位姿。

## 异步交接

从 World 所属线程的结构安全点发起装入。下例中的 `read` 返回已准备的定义，`giveBack` 归还这次读取占用的资源。超时由游戏的 `CancellationTokenSource` 控制。

```csharp
Task<Scene> Open(World world, Func<CancellationToken, Task<SceneDefinition>> read,
                 Action<SceneDefinition> giveBack, CancellationToken token) =>
    world.Scenes.LoadSceneAsync(read, cancellationToken: token, release: giveBack);
```

`read` 在调用线程启动，应尽快返回任务。每帧继续调用 `world.EndFrame()`，暂停模拟时也要调用。即使定义立即可用，只有帧末才会在所属线程构造、复核并发布。不要在该线程阻塞等待结果。提供方、取消和归还回调不得重入 World 写操作。归还可能发生在其他线程，具有线程亲和性的资源需由提供方调度。

- 预先取消的请求不会启动读取。新的异步 `Single` 请求立即取消上一个待提交的主场景请求。同步替换仅在提交成功后取消旧请求。卸载当前主场景也取消待替换请求，`Additive` 请求独立。关闭 World 取消全部未提交请求。
- 每次装入都分配新实例，重开同一 GUID 不会接管旧请求。提交前取消或验证失败会丢弃候选。发布后激活异常经任务报告为 `LifecycleException`，已发布的新主场景仍可查。每份成功取得的定义向已指定的 `release` 归还一次，包括取消后或 World 关闭后才到的定义。释放和取消回调抛出的异常保存在 `world.Scenes.CleanupFailures`。
- [AsyncFaults.cs](AsyncFaults.cs) 控制迟到顺序、装入期间取消、超时后重试和回调重入。调用者的取消回调即使排在 SDK 前面且仍被阻塞，提交前也会复核令牌。

## 共享资源

[Readers.cs](Readers.cs) 从真实工程解码灯的 PNG 并检查切片像素。游戏为同一提供方创建 `SceneAssetPool<T>`，用完整资源键（含切片）、内容版和非零挂载代次构造 `SceneAssetKey`。同内容重新挂载也要更新代次。相同键的主场景、附加场景和预览可以共用一次读取。

`pool.LoadAsync(scene, key)` 返回随该实例取消的租约。需要跨卸载继续读取时，在移交工作前通过 `Retain()` 取得独立读者，结束后自行 `Dispose()`。最后一个读者退出后才归还底层资源。最后一个等待者退出时取消底层读取，迟到结果单独归还。旧实例的取消回调立即为新主场景请求同键时，所有等待者均已取消的读取不能被复用。可用 `pool.ThrowIfFaulted()` 取出并清空无等待者时的迟到错误。这里检查的是 CPU 图片读者，未验证 GPU 在途资源。

## Windows 复跑

沿用[房间工程的构建前提](../README.md#安装和复测)。使用全新仓外目录，.NET 11 导出声明，.NET 10 构建和运行游戏。

```powershell
$dotnet="$env:LOCALAPPDATA/NovaEngine/dotnet-10.0.405/dotnet.exe"
python -B tests/refactor/instances/lifetime/run.py --out C:/NovaSceneExample/lifetime --dotnet $dotnet --exporter-dotnet "C:/Program Files/dotnet/dotnet.exe"
```

[构建器](build.py) 搬迁五个公开 DLL，临时取走场景 DLL 验证编译拒绝，再恢复并构建独立应用。运行时仅部署六个 DLL 和两份运行配置。正常两版工程只改一张 PNG。反例把蓝版图换成红版图，应因缺少第二内容版失败。最后以原程序和原工程重试。保留 `package/build.json`、每轮命令和标准输出、错误以及 `summary.json` 供核对。
