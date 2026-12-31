# RFLOAD-01　从预编译宿主直接打开源工程

[TEST-011-04](../../../specs/011-refactor/spec.md) · [预览契约](../../../specs/011-refactor/contracts/preview.md) · [共享输入](../data/card_fixture.py)

## 运行

使用 Windows x64、Python 3.11+ 和 .NET SDK 10，按[协作规程](../../../docs/engineering/COLLABORATION.md)登记 Windows-CoreCLR 与新的仓外输出目录。以下输入分别来自 [RFBASE-01](../../../specs/011-refactor/evidence/TASK-011-01.md) 的 a07 SDK 和 [RFTYPE-03](../types/selection.md) 的完整声明。其他机器使用自己的同版目录。保留 SDK 上一级的 `sdk.json` 以及类型目录的 `Nova.Types.g.cs`。

```powershell
$dotnet = "$env:LOCALAPPDATA/NovaEngine/dotnet-10.0.405/dotnet.exe"
$sdk = "E:/NovaRFGame-RFBASE-01/a07/windows/sdk"
$pin = "6dadc5dace0c758f4a94ab627c34290456558be7cbb801aec2ecd15ae3f031f4"
$types = "E:/NovaRefSelection/run2/full/types.json"
python -B -X utf8 tests/refactor/load/run.py --out E:/NovaLoadCheck01 --dotnet $dotnet --sdk $sdk --sdk-pin $pin --types $types
python -B -m unittest discover -s tests/refactor/load -p "test_load.py" -v
```

[准备脚本](prepare.py)在 `compile/` 隔离编译一次，记录命令、工具、输入和产物摘要。随后[运行器](run.py)在 `deployment/` 中仅放入 .NET 10 运行时、三件宿主文件和未打包的工程。运行时搜索路径指向本次部署，无 SDK、Builder、包或导入缓存。启动后只向同一进程发送命令，普通源字段变化不编译。验收时同时保留 `inputs/` 原工程、`compile/prepare.json`、`session.jsonl`、`stderr.log` 和 `summary.json`。

## 核对回执

1. [Host](Host.cs) 用标准输入逐行接收 `{"op":"open"}` 和 `{"op":"tap","x":760,"y":270}`。前者显式重开工程，后者在两个托管帧中分别按下、释放。CPU 模式不接入窗口。成功握手后核对进程号和请求序号。Windows Job 在首次请求前开始跟踪，直到结束累计只有一个进程。
2. [PreviewLoader](../../../engine/bridges/resources/PreviewLoader.cs) 持有只读源快照。[工程源](../../../engine/asset/preview/SourceStore.cs)读取 11 份输入，按声明、身份和[引用图](../../../engine/asset/preview/AssetGraph.cs)校验。准备示例实例后重读复核，成功才替换当前游戏。读取清单来自源适配器，文件摘要由外部程序独立计算。快照摘要按相对路径的 ordinal 顺序逐项追加 UTF-8 路径、零字节和数据 SHA-256 原始字节，再求 SHA-256。
3. [CardGame](CardGame.cs) 以两份不同的根分别求解控件和剑。UI 右卡从模板继承 1，Scene 的右剑为 0.5。两者都经过放置点 17、4，目标节点 9、组件 11 和字段 2，归属由项目显式绑定。控件提交标签为 16、17，剑为 1016、1017。槽 0 对应源图切片 7。核对位置链、默认值、数值、中文、纹理、声明及 `GameFrame` 命令。当前读取特效发射量，未执行粒子模拟。
4. 13 次请求含 6 次打开和 7 次点击。首次和运行中均故意引用不存在的切片 8，检查源位置、字节偏移、依赖链及旧实例可用性。右卡宽度从 80 改为 120，命中横坐标 760，右边界 780 仍不命中。修改特效数量时文件大小和时间戳不变，新的数量仍须被读取。
5. 逐次检查工程未被宿主改写，运行后核对整个部署树，只有测试者明确保存的两个源文件发生变化。单测覆盖损坏回执，不能代替运行宿主。此处证据限显式重开与托管输入、绘制命令。往返耗时包含管道和序列化。局部预览切换、设备画面与首个正确呈现帧由 RFLOAD-02 验证，发行包对照由 RFLOAD-03 验证。
