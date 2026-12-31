# RFTYPE-03 · 选中模块、契约和裁剪

本项复用 [01 的声明提取](README.md) 与 [02 的字段读取](catalog.md)。新增的 [Sprite](Sprite.cs) 由项目提供。它的 GUID 为 `d100000000000001`，`opacity` 的字段号为 `2`，单位为 ratio，闭区间 0 到 1，默认 1。只公开这一项，`SpriteAudit` 只用于断言构造时点。

[选择工具](../../../tools/binding_generator/selected_types.py) 在项目代码变化时运行。原生依赖闭包由 LIB 游戏目标注册器确定，托管声明按提供方选择。通过重复的 `--module` 指定根模块，`--require` 声明工程引用的类型 GUID。选中内容之外的字段和工厂不会进入输出。原生项目可以只提供 `--native`。引入新公开组件或改动签名时，按同一基线重建声明、访问器、宿主要求和内容。普通数据编辑继续读取已有的 `types.json`。

## 接入顺序

1. 从项目选取原生声明及同一程序集的 C# 显式声明。按 [01](README.md) 提取，给选择工具提供模块、目标、程序集名、版本与历史。它只向新目录发布完整的一组文件。
2. 工程记录导出时打印的 `contract.json` 摘要。声明目录摘要覆盖字段及默认值。独立的类型签名额外包含版本、目标、开发档和原生方法签名。即使字段表相同，方法签名变化也应使 `selected_types.compatible` 拒绝候选组合。调用方分别提供消费端和生产端的预期摘要，再按 LIB 的实际原生绑定规则接入。
3. C# 项目与 `Nova.Types.g.cs`、`Nova.Factories.g.cs` 共同编译，使用 `linker.xml` 保留选中的工厂。固定宿主编译 `Nova.Contract.g.cs` 与 [TypeBinding](../../../engine/reflection/managed/Nova.TypeBinding.cs)。传入宿主已确认来源的程序集和模块名。检查整组类型、签名与工厂后才取得可调用的表。查找反射信息只在此初始化步骤进行，创建时调用缓存的委托。
4. 变更来源可信度、分端业务模块加载、原生库 ABI、目标平台壳及发行构建分别按原有契约验收。这里的校验不代替宿主对文件来源和完整性的判断。该独立样本没有替换默认模板。

## 在 Windows x64 上复跑

[运行器](run_selection.py) 复用 [01 的离线 Roslyn 实验](README.md) 和 VS 环境发现。另需本地 .NET SDK 10.0.405、Microsoft.NETCore.App 10.0.16 及同版 ILLink 离线包。以下使用交接机的安装目录。复跑时更换仓外输出目录，保持工具目录只读。

```powershell
python -B tests/refactor/types/run_selection.py --out E:/NovaRefSelectionExample --dotnet10 E:/NovaLanguageKit30/dotnet/dotnet.exe --linker E:/NovaLanguageKit30/feed/Microsoft.NET.ILLink.Tasks.10.0.16.nupkg
```

核对 `summary.json` 与 `logs/bind.out`。同时保留 `inputs.json`、原始输入、`commands.jsonl` 和两份链接器描述。完整目录在 `full/`，只选 Gameplay 的精简目录在 `compact/`。

- [原生声明用例](test_selection.py) 排除未选模块及仅供导入工具的依赖，保持字段表相同而改变原生方法签名，期望契约拒绝。恢复后重排声明，结果应与初版相同。
- [固定 CLR 宿主](BoundConsumer.cs) 首先使用完整程序集创建 Health 和 Sprite。接着分别省略 Gameplay 提供方、装入上界改变的程序集、装入实际裁掉 Sprite 的程序集。每次拒绝都须在创建前发生，不向调用方提供部分绑定表。
- 两次 ILLink 使用相同的输入 DLL。第一次只删去 Sprite 工厂的保留项，核对 Sprite 缺失且 Health 仍在。恢复完整 XML 重跑后再次实例化两个组件。恢复时 Sprite 默认不透明度为 1。该用例验证 CLR 组件程序集的选择和裁剪，未验证宿主自身受裁剪时的反射保留、移动设备、AOT 或渠道。
