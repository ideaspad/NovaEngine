# RFSCENE-03 · 只刷新定义，按需重建预览

[房间示例](../README.md) 的开关控制同一放置链下的门。游戏和预览各持有一个 World。玩家打开第一扇门后保存模板，运行中的门仍保留原速度、开度和开关引用。新建实例采用新字段，只有显式重建才会替换预览中的主场景。

## 游戏侧步骤

在预览 World 的创建线程和结构安全点调用。下例沿用 [Refresh.cs](Refresh.cs) 的 `Pair`、`Bindings`、`loader` 和 `preview`。

```csharp
var after = loader.Prepare(before, Pair);
var candidate = preview.Prepare(after.Graph, after.Digest, () => loader.Verify(after));
preview.Publish(candidate);
var fresh = game.Scenes.LoadScene(preview.Definition!, LoadSceneMode.Additive);
var rebuilt = preview.Rebuild();
```

1. 用 `new ScenePreview(view, Pair, Bindings.Configure, Bindings.Bind)` 绑定专用预览 World 和主场景 GUID。初次可用 `Rebuild(candidate)` 一次提交定义和实例。每张候选票据只供该预览使用一次，后发请求使旧票据失效，源字节恢复到同一摘要也不会恢复旧票据。
2. `Publish` 复核本次读集并切换后续使用的定义。此时 `Revision` 表示可供新建的版本，`AppliedRevision` 仍是视图版本。图、版本和复核函数必须来自同一快照。示例仅由开发侧写入三份预置的 Gate 字节，场景 SDK 没有回写工程的接口。
3. `Rebuild()` 用已发布的定义再做一次校验和替换。主实例和 `MainGeneration` 一起定位重建目标。代次为最近一次成功提交的主实例号，初值为 0，卸载不清零，附加装入不改变它。因此从空场景出发，装入再卸空也会使原请求失效。读取代次要求 World 存活、在所属线程且处于结构安全点。
4. 构造、回填或复核失败时旧实例保持可用。发布后激活错误通过 `LifecycleException` 报告，`Instance` 与 `AppliedRevision` 反映已生效的版本，不重放开门动作。旧实例的取消和迟到结果按[卸载约定](../lifetime/README.md)处理。

## 解释被遮蔽的速度

[Arguments.cs](Arguments.cs) 按完整放置链选中一扇门。配置时调用 `node.Evaluate(catalog, doorId, "speed", arguments, "RoomGame.CreateDoor")`，再将结果的 `Runtime` 写入本次候选组件。参数是这个组件的稀疏 JSON 对象。应用决定哪些实例接收参数。原有 `Resolve` 读取资产生效值，适合无需解释全链的实例。

| 由低到高 | 来源定位 | 示例速度 |
| --- | --- | --- |
| 声明 `default` | `catalog:<摘要>` 中按类型 GUID 和稳定字段号定位的虚拟路径 | 1 |
| 模板 `field` | Gate 节点 9 的 Door 字段 | 改后 3 |
| 内层 `placement` | Room 放置 4 | 仅 shadow 组 2.5 |
| 外层 `placement` | Pair 的第二份房间 | 2 |
| 调用 `argument` | 调用来源和 `/speed` | 仅选中实例 4 |

`SceneValue` 保存 `Source`、组件 ID、字段类型及 `Layers`，每层保留类型 GUID、稳定字段号、GUID 链和放置链。`Asset` 是调用前生效的资产值，`Current` 是包含调用参数的最终值，`IsMasked` 指示调用值已覆盖资产层。即使两者数值相同仍能区分来源。遇到遮蔽时应说明调用来源，不应通过修改共享模板来改变当前实例。

先用同版 `FieldCatalog` 验证整个参数对象，包括别名重复、范围和模板字段权限，再按公开声明表核对 `Create` 权限。运行时进度和开门次数没有声明为模板字段。将 `progress` 作为调用参数会失败。

## 安装与升级

基础 Nova.Scene 增加只读的 `SceneManager.MainGeneration`，仍可独立使用。开发预览由可选 Nova.SceneAssets 提供。升级时按[公开安装项目](../Rooms.csproj)顺序构建 Nova.Language、Nova.Scene、Game.Types、Nova.Assets、Nova.SceneAssets，再构建游戏。本版适配器直接读取 `Nova.Declarations.Catalog.Fields`，因此要显式引用项目的 Game.Types.dll，且与 Nova.Assets 使用同一份声明。请一起更新基础场景程序集和适配器，旧基础包没有预览所需的代次入口。安装清单新增 Nova.Preview.cs。发行构建在资源包与适配器项目都设置 `NovaPackOnly=true`，从适配器排除开发预览入口。

## Windows 复测

沿用[房间工程的工具要求](../README.md#安装和复测)。用 .NET 11 导出游戏声明，.NET 10 构建搬迁后的独立应用，输出到全新仓外目录。

```powershell
$dotnet="$env:LOCALAPPDATA/NovaEngine/dotnet-10.0.405/dotnet.exe"
python -B tests/refactor/instances/reload/run.py --out C:/NovaSceneExample/reload --dotnet $dotnet --exporter-dotnet "C:/Program Files/dotnet/dotnet.exe"
```

[运行脚本](run.py) 只编译一次，保留 `package/build.json`、每轮命令、输出和 `summary.json`。正常、调序和内层遮蔽均在各自的单个进程里重载，另有错误 Gate 数据及恢复对照。[故障组](Rejected.cs) 在进程内验证旧票据、异步冲突和失败恢复。脚本逐轮核对工程和部署目录的最终字节。结果只适用于此托管应用和源工程，不包含图形读回或各平台发行包。
