# RFSDK-01、02 · 托管对象、组件与层级

按 [TEST-011-06](../../../specs/011-refactor/spec.md) 验证 [托管对象生命期](../../../docs/architecture/target/scene.md#托管对象的生命期)。项目选择独立安装的 C# 源码包，在普通 SDK 项目中显式导入。保留原有 Game2D、GameFrame 和直接批次接口，原生 ABI、默认模板和发布入口均不变。未接入场景的项目不依赖这个包。迁移时在工程副本复跑原有断言，未通过则保留原工程。

每个 `SceneGame2D` 实例持有自己的 `DefaultWorld`。它是可选的 `Game2D` 派生类，沿用 `Update(ref GameFrame)`。游戏决定每帧调用 `Advance(dt)` 零次、一次或多次。即使暂停或发生异常也要调用 `EndFrame()` 清理已接受的销毁。宿主调用 `Stop` 时，框架先调用项目的 `OnStop`，即使回调抛错仍会释放默认 World。项目另行创建的 World 由项目负责释放。

## 安装与复测

在 Windows 项目根使用 Python 3.11+、.NET SDK 10、CMake 与 Visual Studio C++ 工具链，输出指向仓外新路径。两项测试各自安装并搬迁场景包。默认另行安装并搬迁原生与语言 SDK。可追加 `--dotnet` 和指定 SDK 的 dotnet 路径，或用 `--language` 指向仓外已安装的 `share/NovaLanguage` 复测消费端。

```powershell
python -B tests/refactor/scene/run.py --out C:/NovaSceneExample/life
python -B tests/refactor/scene/test_install.py --out C:/NovaSceneExample/install
python -B sdk/scene/install.py --prefix C:/NovaSceneExample/sdk
```

普通项目将 `NovaSceneDir` 设为安装目录内的 `share/NovaScene`，`NovaLanguageDir` 指向同版语言包的 `share/NovaLanguage`。下列片段放到 `Project` 节点内。已经由项目引用的文件不重复引入。保持 SDK 在应用源树外。已有 RFSDK-01 项目升级至 02 时，需同时提供游戏入口与空间类型，重新安装场景包并重编项目。移除最后一行导入并移除场景用法后，游戏仍可直接使用基础 SDK。

```xml
<PropertyGroup>
  <AllowUnsafeBlocks>true</AllowUnsafeBlocks>
</PropertyGroup>
<ItemGroup>
  <Compile Include="$(NovaLanguageDir)/Nova.Language.cs" />
  <Compile Include="$(NovaLanguageDir)/Nova.Language.g.cs" />
  <Compile Include="$(NovaLanguageDir)/Nova.Game.cs" />
  <Compile Include="$(NovaLanguageDir)/Nova.Spatial.cs" />
</ItemGroup>
<Import Project="$(NovaSceneDir)/Nova.Scene.props" />
```

引入 `Nova.Gameplay` 后，假设游戏已定义派生自 `Behaviour` 的 `Hero`，并通过方法参数 `bool paused` 传入暂停状态。下面的例子在正常帧推进一次，在暂停帧跳过 `Advance`，两种情况下都请求销毁角色。

```csharp
using var world = new World();
var actor = world.Create("hero", obj => obj.AddComponent<Hero>());
try
{
    if (!paused)
        world.Advance(0.016f);
    actor.Destroy();
}
finally
{
    world.EndFrame();
}
```

暂停时要跳过整个模拟步。`world.Advance(0)` 仍会对处于有效启用状态的组件调用 `Update(0)`。把 `world.EndFrame()` 放在 `finally` 中，暂停或回调抛错时也能清理已经接受的销毁请求。

## 失败与可见性

- 在应用线程执行。配置函数只能操作私有候选。配置失败不发布、无生命周期回调，保留原异常。组件构造器不允许回写 World。组件号在所属对象内唯一，对象号在所属 World 内唯一。
- `SetActive` 和 `Enabled` 改变有效启用状态时派发相应回调。当前回调内请求的后续回调排到返回之后。新增组件从下一模拟步参与更新。销毁立即退出查询，禁止旧引用再写框架状态。帧末排空追加的销毁请求，重复请求不重复通知。
- `LifecycleException.Failures` 按发生顺序记录阶段、对象号、组件号与原始异常。复用同一异常或禁止访问异常数据字典不影响定位。业务步遇错后终止，应用决定恢复时间。清理阶段继续处理同批及后续回收，异常不导致业务回放。
- `Transform` 复用 `Affine2D` 表示完整的局部和世界仿射矩阵。层级失活时子对象的 `ActiveSelf` 保持，实际活动状态跟随上级。跨 World、形成环或需要对奇异父矩阵求逆时，抛出 `InvalidOperationException`。
- 声明 `[AllowMultiple]` 可挂载多个同型组件，单值查询多匹配时报出候选编号。`Component.Destroy()` 仅移除自身，同型兄弟仍然有效。`GameObject.Destroy()` 移除该对象及其同归属子树。
- 查看输出目录的 `summary.json`、`commands.jsonl` 和 `callbacks.log`。安装测试有独立摘要，覆盖缺件、重装拒绝、搬迁和恢复。此处未证明原生调用、显示结果或场景卸载。

## 换父与数值精度

`SetParent(parent)` 默认保留整棵子树的世界变换。即使父矩阵可逆，单精度局部矩阵也可能无法表达目标。提交前按新层级重算世界矩阵，逐节点核对两个基向量、平移和行列式符号（含零）。若溢出、超差或符号改变，抛出 `OverflowException`，原父子关系及所有局部和世界矩阵保持不变。明确需要保留局部变换时可用 `SetParent(parent, false)`，此时世界变换随新父级改变。

取 `ε = 8 × 2⁻²³`。对目标基向量 `(x, y)`，每个分量的绝对误差不超过 `ε × max(|x|, |y|)`。对目标平移分量 `v`，基本容差为 `ε × max(1, |v|)`。

父级位于屏幕中心并旋转时，逆算出的局部坐标舍入到单精度，原本位于世界原点的对象可能出现微小偏移。换父或直接写入 `Position` 时，再按父级世界矩阵估计局部平移的舍入误差。对每个世界坐标轴，用对应行两个系数的绝对值分别乘以局部坐标的半个浮点间距，再相加。估计值上限为 `1/4096`，与基本容差取较大值。

换父节点在某轴的实际平移偏差不超过 `1/4096` 时，后代可在该轴扣除这一次偏差。扣除前后至少一种结果须符合基本容差。偏差超过上限的轴不扣除，容差也不随层级累加。
