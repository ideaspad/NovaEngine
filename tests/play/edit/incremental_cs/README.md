# PLEDIT-03 · C# 增量预览与旧视图保护

按[编辑契约](../../../../specs/012-game/contracts/edit.md)检查[开发读取器](../../../../engine/bridges/resources/PreviewLoader.cs)。这里用 [RFLOAD 卡片工程](../../../refactor/data/card_fixture.py)覆盖嵌套模板、纹理切片、数据、UI、特效及跨文件错误。双游戏规模和逻辑帧由[对照用例](../scale/README.md)检查。此项只使用本机 CPU，未检查屏幕呈现。

## 复跑

在仓库根执行。使用 Python 3.11+、.NET SDK 10、[RFTYPE-03 完整目录](../../../refactor/types/selection.md)中的 `types.json` 和同目录的 `Nova.Types.g.cs`。输出必须是新的仓外目录。以下路径对应本机。

~~~powershell
python -B -X utf8 tests/play/edit/incremental_cs/run.py --dotnet C:/NovaRFFlowRun/private/dotnet.exe --types E:/NovaRefSelection/run2/full/types.json --out E:/NovaS2-IdxCs/probe-next
~~~

[运行器](run.py)将读取器源码安装到隔离目录，以空 NuGet 源编译一次，再在同一进程内对临时工程执行[全部编辑](Program.cs)。不要把已有工程交给测试程序直接修改。`summary.json` 保存命令、输入摘要、程序集摘要、读集、解码和错误位置。`build.log` 和 `probe.log` 保留编译及执行原始输出。

## 开发期调用

用同一个 `PreviewLoader` 的 `Prepare()` 首次打开。随后把已核验快照和需要重读的根 GUID 交给 `PrepareIncremental(active, rootGuid)`。显式传 `null` 可丢弃索引重新检验。准备好实例后，调用 `Verify(candidate)` 再换入视图。任何一步抛出 `AssetFault` 都保留旧实例。旧版 `Prepare(active, rootGuid)` 继续严格限制读集，身份基线或依赖范围变化时可分别收到 `baseline_changed`、`expanded_scope`。

- `Reads` 和 `BytesRead` 记录文件正文读取及字节数，包括复核与重试。`Decoded` 记录结构化 JSON 定义的解码尝试，含失败的尝试，排除清单、声明、身份账及 PNG 元数据。`Expanded` 表示该请求是否进入整套源的完整读取。
- `InventoryCount` 另计源目录的文件条目与读取的三份基线文件。Windows 以文件基本信息中的变更时间复核未选文件。没有可靠变更时间时，读取正文比较。选中的根及依赖始终读取正文，修改时间相同也会核验。普通改值仍需清点目录、读取身份账、更新快照摘要，不能据解码次数推断总耗时固定。
- 目录成员改变、依赖移动或改向、断引用、声明与身份账变更均需重新核验。错误用例以无索引重开核对错误码、文件、指针、字节偏移与引用链。额外检查被替代的候选、外来快照、核验前新增文件、恢复继承与改回覆盖、组内同义键重复和跨组共享。

本机 .NET 10.0.405 的 35 条记录中，首次读取及复核共读正文 22 次、解码 6 份定义。修改一个覆盖值读 16 次、解码 1 份。再次请求相同内容读 16 次、解码 0 份。上述三步各核对 22 个目录条目及基线文件。更换模板引用后重验整图，原视图的引用和数值保持不变。
