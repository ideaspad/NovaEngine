# PLLOOP-03　反复取场景成员

按[场景遍历契约](../../../../specs/012-game/contracts/loop.md)复测 [E3 的两种写法](../../../../reports/architecture-639675f/evidence.md#e3)，另测调用方复用列表。三种写法都要按对象 ID 求和。

## 游戏代码怎么选

偶尔查询或需要保留多份成员快照时，把 [`scene.Objects`](../../../../sdk/scene/Nova.Scene.cs) 读到局部变量，再遍历这份结果。每次读取都会新建一份有序的成员快照。在循环条件和下标处各读一次会产生 `2n + 1` 份。

反复查询时给每个独立的遍历者保留一个列表，在 World 所在线程上调用 [`GetObjects`](../../../../sdk/scene/Nova.Transform.cs)。

```csharp
private readonly List<GameObject> members = new(128);

void VisitScene(Scene scene, Action<GameObject> visit)
{
    scene.GetObjects(members);
    foreach (GameObject member in members)
        if (member.IsAlive && member.Scene == scene)
            visit(member);
}
```

每次填充先清空列表，再写入归属该场景的存活对象，包含停用对象，按 ID 升序排列。换父不会转移归属。卸载后的场景得到空列表。遍历期间有增删时，下次填充才反映成员变化。两种 API 保留的是对象引用，访问前要复核存活和归属。遍历途中再次填充同一列表会使旧枚举器失效，嵌套调用请使用另一份列表。

## 复测

从仓库根运行。将 `--baseline` 指向上版 `project_types.py` 的输出目录，包含 `build.json` 和 `bin/`。输出使用仓外新目录。

```powershell
python -I -B -S -X utf8 tests/play/loop/enumeration/run.py `
  --baseline E:/NovaS2-1dc/types3/preview-Starfall `
  --dotnet C:/NovaRFFlowRun/private/dotnet.exe `
  --out E:/NovaS3-IdxCs/replay
```

[运行器](run.py)默认安装当前场景源码包，沿用基线的 `Nova.Language.dll` 编译单独的场景库。可加 `--candidate <新版项目构建目录>` 改测已构建的库。两版读取的 DLL 都会对照各自清单校验。运行顺序为旧库与旧消费者、新库与新消费者、新库与未重编的旧消费者。查看 `commands.json`、各目录的 `run.log` 和汇总的 `summary.json`。

[测量程序](Program.cs)在每个规模下用新 World 顺序创建对象，各策略先预热一次，再记录五次当前线程分配字节和耗时，逐次检查 ID 和及调用次数。下表为 Windows x64、.NET SDK 10.0.405、运行时 10.0.16、Release、关闭分层编译时的实测字节数。三个遍历列为中位数。预留是首次创建列表，扩容是多转入一个成员后再次填充，各单独测一次。

| 对象数 | ID 和 | 一份快照 | 循环重复取快照 | 复用已有容量 | 首次预留 | 扩容 |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 128 | 8,256 | 2,216 | 569,512 | 0 | 1,080 | 2,072 |
| 512 | 131,328 | 8,408 | 8,618,200 | 0 | 4,152 | 8,216 |
| 1,024 | 524,800 | 16,624 | 34,062,576 | 0 | 8,248 | 16,408 |

容量足够时三组共十五次填充均未测到新增线程分配。每次填充仍扫描 World 并对成员排序。此处只测遍历，不能由此推断游戏帧时。

另验等量删补后的 ID 顺序、旧对象和变换写入失败、跨场景与常驻对象的归属转移、树形销毁、装入失败的私有候选、附加场景卸载和同名场景替换。空参数或跨线程查询应在修改目标列表前失败。
