# RFTYPE-01 · 两种声明，同一份字段清单

这个入口单独验证 [TEST-011-02](../../../specs/011-refactor/spec.md) 的声明导出部分。受影响的是项目编译工具和选择新入口的消费者。保持现有 LIB 生成器、SDK、内容包和运行时 ABI 不变。已有项目继续使用原入口。试用方在仓外从同一版源码生成清单和两端绑定，验证通过后成组替换。失败保留上次可用的整组输出和原始输入。

原生声明直接读 [Halo](../../library/metadata/halo.json)，单独使用时无需 .NET。C# 类型在编译期从显式特性和实际成员类型提取。只在改变代码或声明时更新清单。日常改资产直接消费已匹配的清单，无需运行生成器。历史退役号随声明交接。独立开发目录通过显式开关包含检查权限和开发字段，默认导出排除这些信息。

## 复跑

在工程根用 Python 3.11+、本机 .NET 11 SDK 和 C++20 编译器执行。Windows 使用 VS x64 Build Tools 与 Windows SDK。替换示例仓外目录，每次使用新位置。

```powershell
python -B tests/refactor/types/run_types.py --out E:/NovaRefTypesExample
```

运行器冻结输入，离线编译 [Roslyn 提取器](../../../tools/binding_generator/managed/ExportDeclarations.csproj)，以 [Health](Health.cs) 及语义等价的另一份 C# 输入核对提取结果。所有还原源均限于仓外目录。先验证正常清单，再注入同名、同号、类型冲突、退役号复用、错误默认值、不可写属性等反例。恢复输入后验证清单和两端代码逐字节相同，重新编译并执行 [C++ 消费者](consumer.cpp) 和 [C# 消费者](Consumer.cs)。两者各自与固定的字段表比对。查看输出内的 `inputs.json`、`environment.json`、`commands.jsonl`、`logs/` 和 `summary.json`。

## 生产和读取

- [声明特性](../../../engine/reflection/managed/Nova.Declarations.cs) 随 C# 项目编译。单独运行 `dotnet ExportDeclarations.dll [-r:依赖.dll] 源文件.cs ...`，标准输出为 UTF-8 JSON。传入声明所在的编译单元及依赖，不传特性本身的源码。工具按符号识别公开非泛型顶层类型中标注的可读写实例字段及属性，当前支持 int、uint 和 float。属性的构造参数给出稳定身份、序列化名、单位和权限。只提取代码声明，不执行项目构造器。
- [声明导出器](../../../tools/binding_generator/declared_types.py) 的 `--native` 接收 LIB 源声明，保留数值原始精度。`--managed` 接收上一步的 JSON。可分别使用，也可重复传入并合并。首次导出用现有退役记录，后续用 `--history` 传同一类型的 LIB 历史或上一版 REF 清单，历史中同一个类型只能出现一次。缺少历史时只能检查当前声明中的冲突。版本用 `--version` 指定，开发检查需 `--development`。传入的声明集由调用方选择。
- 生成目录包含 `types.json`、`nova_types.hpp`、`Nova.Types.g.cs`。两端嵌入清单原始字节的 SHA-256。原生读取 `nova::declarations::kFields`，托管读取 `Nova.Declarations.Catalog.Fields`。托管实例创建后、应用显式源赋值前可调用 `Catalog.ApplyDefaults`，值类型用 `ref`。它只写有默认值的声明成员。未声明的游戏状态保持不变。
- 数据工具用标准 JSON 读取 `schemaVersion=1`、`version`、`development`、`types[]`。类型使用 `guid` 和 `name`，字段位于 `fields[]`。十进制字符串 `stableId` 与序列化名 `name` 共同描述身份，`member` 记录代码成员。`permissions` 中 `prefab` 表示允许写入模板。资产加载还需校验引用、覆盖层和上下文权限。`minimumText`、`maximumText`、`defaultText` 用 JSON 数字文本，缺省描述用 null。数字先按十进制比较，再转为声明精度。保留 `aliases` 和 `retiredIds` 供迁移，不复用旧号。

以重新导出仓外样本为例。输出目录必须尚不存在。

```powershell
python -B tools/binding_generator/declared_types.py --native tests/library/metadata/halo.json --history tests/library/metadata/history.json --managed E:/NovaRefTypesExample/logs/health.out --out E:/NovaRefTypesExample/second
```

本项只验证公开字段导出。派生 Schema、查询、目标提供者及裁剪分别由 RFTYPE-02、03 复验。项目正式构建配置、平台运行和发行隔离仍有各自的交付入口。
