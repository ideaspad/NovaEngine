# RFSCENE-01 · 场景装入和房间实例

按 [TEST-011-07](../../../specs/011-refactor/spec.md) 验证 [RFC-0021](../../../docs/rfc/0021-csharp-game-api.md#场景与对象归属)。源工程使用已导出的门和开关声明。默认加载只替换当前 World 的主场景，附加场景、常驻对象和另一 World 的预览继续运行。

## 从游戏使用

```csharp
var loader = new PreviewLoader(projectDirectory);
var snapshot = loader.Prepare();
void Verify() => loader.Verify(snapshot);
var level = SceneAssets.Scene(snapshot.Graph, sceneGuid, Bindings.Configure, Bindings.Bind, Verify);
var room = SceneAssets.Prefab(snapshot.Graph, roomGuid, Bindings.Configure, Bindings.Bind, Verify);
var main = world.Scenes.LoadScene(level);
var extra = world.Scenes.LoadScene(level, LoadSceneMode.Additive);
var copy = extra.Instantiate(room);
```

上例使用 `Nova.Assets`、`Nova.Gameplay` 以及[应用自己的绑定](Bindings.cs)。`Scene.InstanceId` 在所属 World 内唯一。`GameObject.Scene` 表示回收归属，`null` 表示 World 常驻。换父只改变空间关系。`Source` 保存根资产、放置点链、当前模板和节点的稳定 ID。显示名称、同级顺序和 JSON 路径都不参与身份比较。重复实例化共享定义，每次另建引用表。

装载器提供的 `AssetGraph` 已检查身份、引用、声明与覆盖。[适配器](../../../sdk/scene/assets/Nova.SceneAssets.cs)保留每个放置点节点，先接模板的根，再接放置点显式写出的子节点。默认最多展开 65536 个节点及 1024 层模板放置，调用方可指定限额。对象 P 上挂接的普通子节点不会把 P 的 ID 加入模板地址。

- 在所属线程的结构安全点调用 `LoadScene`。框架先准备私有层级，应用依次挂接全部组件、回填本次实例内部引用。同步初始化函数接收本次全部根。单根 `Instantiate` 的初始化接收一个对象，多根使用 `InstantiateAll`。最后才复核资产版本，源文件变化使旧候选失效。
- 构造、回填、初始化或复核失败令本批对象失效，不发出激活、清理或成功回调。原场景仍可运行。初始化只应配置候选。用户在其他系统写入的业务状态无法自动撤销。
- 成功时旧主场景对象退出查询，整批新对象可查后才执行回调。发布后错误由 `LifecycleException.Failures` 记录，游戏可从 `world.Scenes.Main` 查询当前主场景。不要重放已经生效的操作。即使模拟暂停，也要调用 `world.EndFrame()` 排空旧对象的销毁。
- 开关按声明的 `targetChannel` 在当前门组实例寻找唯一同频道的门，再用该节点完整身份回填组件引用。这里验证的是游戏显式绑定。声明系统尚未提供通用对象引用字段。

## 安装和复测

[基础场景包](../scene/README.md)仍可单独使用。要从结构化资产创建对象，另行安装 NovaAssets 和 NovaSceneAssets。使用 [Rooms.csproj](Rooms.csproj) 的显式导入分别构建六个程序集。安装器和构建参数见 [build.py](build.py)。示例采用 .NET 11 导出游戏声明，.NET 10 编译并启动游戏。Windows 仓外构建依赖 CMake、VS C++ 工具链和 Python 3.11+。

```powershell
$dotnet="$env:LOCALAPPDATA/NovaEngine/dotnet-10.0.405/dotnet.exe"
python -B tests/refactor/instances/run.py --out C:/NovaSceneExample/instances --dotnet $dotnet --exporter-dotnet "C:/Program Files/dotnet/dotnet.exe"
```

用新目录复跑。脚本只构建一次，随后仅部署游戏 DLL、依赖 DLL 和运行配置。运行时目录不含编译工具、项目代码或源文件缓存。分别加载正常和调序工程，检查两份房间的开关与门。再分别注入门目标错误和节点覆盖错误，保存被拒的文件，只修复对应文件，以同一游戏程序冷启复测。

`package/build.json` 记录安装、编译、生成物与缺依赖反例。`summary.json` 记录每次运行的输入摘要、命令、状态和诊断。[生命周期测试](Failures.cs)另在同一进程内对主场景替换、附加装入和模板实例化注入错误，验证原集合继续运行和重试。本项只验证托管装入与实例化。异步请求取消、共享资源归还、独立卸载和运行参数遮蔽另行验收。
