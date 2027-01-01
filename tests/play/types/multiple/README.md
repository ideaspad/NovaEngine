# PLTYPE-03 · 同一节点重复挂载组件

[运行时规则](../../../../sdk/scene/Nova.Scene.cs) · [声明提取](../../../../tools/binding_generator/managed/ExportDeclarations.cs) · [类型构建](../../../../tools/binding_generator/project_types.py) · [完整复测](run.py)

`GameObject.AddComponent<T>()` 按具体类判断重复，只接受直接标在该类上的 `Nova.Gameplay.AllowMultipleAttribute`。构建从同一次 Roslyn 语义绑定取得这个事实，在已解析的资产图中按资产、节点与具体类检查。新建工作目录内的临时记录随构建清理。独立提取命令的标准输出和公开类型表保持原格式。

给星潮 `Assets/ship.json` 的 9 号节点增加第二个同类型组件，局部号取 12，同时在身份记录追加该预制体的 `addLocal`。未直接标注允许重复时，构建应在编译项目程序集之前返回 `duplicate_component_type`。位置应是该文件的 `/children/0/components/1/type`，偏移按本次 UTF-8 输入计算。星港用自己的类型和预制体检验同一规则。两个不同节点或同一预制体的两次放置可以各有一份组件。

## 复跑

在仓库根指定带工具的项目类型 SDK、对应安装摘要、.NET SDK 10.0.405 的可执行文件和全新的仓外目录。

~~~powershell
python -I -B -S -X utf8 -W error tests/play/types/multiple/test_multiple.py -v
python -I -B -S -X utf8 -W error tests/play/types/multiple/run.py --sdk $sdk --sdk-pin $sdkPin --dotnet $dotnet --out $out
~~~

可追加 `--extractor $dotnet11` 验证 .NET 11 提取与 .NET 10 编译的组合。追加 `--baseline $previous` 可逐件对比既有的 `pack-Starfall`、`pack-Starport`、`preview-Starfall`、`preview-Starport`。更新安装版本会改变 `build.json`，其余文件均应相同。

`cases.json` 记录 12 次真实构建。四个拒绝用例覆盖两款重复挂载、仅标记父类和项目自定义的同名属性。其余八项覆盖两作两档原工程、直接标记、属性别名、不同节点和命名空间下的同名类。每次调用只构建和运行一次提取器，接受后才编译项目。独立兼容性检查复用已编译的提取器，核对去掉临时输出参数后的标准输出，并验证无场景库引用的独立声明仍可提取。测试不启动游戏。
