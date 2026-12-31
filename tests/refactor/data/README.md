# RFDATA · 结构化源、引用与 V05 副本迁移

[数据模型](../../../specs/011-refactor/data-model.md) · [派工表](../../../specs/011-refactor/work.md) · [声明目录](../types/selection.md)

## 验证

在仓库根使用 Python 3.11+。用 RFTYPE-03 已生成的完整 Windows 样本，选择新的仓外临时目录。下例目录与[上游命令](../types/selection.md)相同，运行前按实际位置调整。

```powershell
$env:NOVA_REF_TYPES = 'E:/NovaRefSelectionExample/full/types.json'
$env:TEMP = $env:TMP = (New-Item -ItemType Directory -Path 'C:/NovaRefDataExample').FullName
python -B -m unittest discover -s tests/refactor/data -p 'test*.py' -v
```

测试固定完整目录的 SHA-256 为 `78940a00adbb5d51a612ef85c7b8e723a7eb34e3a7e66eb3cdc6e0f830c77ab8`，改声明时须单独对照更新。未指定环境变量时跳过需要该目录的联合用例。提供了失配文件时直接失败。

- [词法测试](test_source_json.py)覆盖 UTF-8、多字节区间、重复键、非法数字、嵌套界限和只替换一个值。工程工具按 [source_json.py](../../../tools/asset_baker/nova_baker/source_json.py) 的字节、深度、节点数和索引空间上限拒绝超限输入。
- [结构测试](test_structured_asset.py)核对资产内编号、顺序、父级、纹理引用、默认值和字段权限。将右卡宽度从 80 改为 120，比较目标字节前后两个片段，调序后仍按 17 号编辑。注入非法候选、磁盘替换失败和保留时间戳的并发修改，检查当前文件后重新加载并重试。

## RFDATA-01 单文件

[读取器](../../../tools/asset_baker/nova_baker/structured_asset.py) 接收受限字节及调用方以已有契约摘要和版本打开的 `Catalog`。调用 `read_asset(raw, catalog)` 即可读取一个文件。无构建进程、目录扫描或托管运行时依赖。索引和源数据作为只读快照使用，每次成功编辑返回新的快照。

| 结果 | 含义 |
| --- | --- |
| `entries[localId]` | 资产内有序遍历的节点、组件与发射器。记录类别、直接父级和本次源路径 |
| `document.spans[path]`、`document.key_spans[path]` | 原 UTF-8 字节的半开区间。路径由解码后的字段名和数组下标构成，只对本次快照有效 |
| `fields[componentId][stableId]` | 查询声明值、原字段名、运行精度和显式赋值状态。共享 Data 根的组件键为 `None` |
| `references` | 待解析的目标种类与本次引用路径。用 `asset.at(path)` 读出结构值 |
| `SourceError` | 机器码、源路径及零起算字节偏移。缺字段时偏移落在最近的现有父项 |

首版支持 Scene、Prefab、UI 的 `children`，UI 挂点的 `layout`、`text`、`action`、`effect`，VFX 发射器的 `count`、`lifetimeMs`、`capacity`、`seed` 与可选纹理和依赖，以及 `type: Data` 配合 `dataType` 和 `fields` 的共享配置。完整 UI 控件与特效模块由表现任务扩展。当前仅检查覆盖的结构与值类别。跨文件目标、覆盖优先级、强依赖环及退役号由 RFDATA-02 验证。

对单个现有字段，`replace_value(asset, catalog, "17", ("layout", "width"), b"120")` 返回重新校验的候选。单写者持有文件写权时可调用 `save_value(path, expected, catalog, local_id, member, raw_value)`，以整份原始字节复核并原子替换。不得将此入口用作多写者锁、跨文件验证或运行实例更新。自动改写按[提案与影响检查](../../../specs/011-refactor/contracts/agent.md)另行验证。

原 V05、已发布 SDK 和运行时不引入该包。回退时停用新的独立消费者，恢复对应的源数据副本及声明，保留本次失败材料。

## RFDATA-02 跨文件引用和覆盖

[双卡样本](card_fixture.py)用 `make_project(root, types)` 创建独立工程。`sources, metadata, history = snapshots(root)` 返回以工程相对路径为键的结构化源、纹理声明与身份账原文。[图读取器](../../../tools/asset_baker/nova_baker/structured_graph.py)的 `build_graph(sources, metadata, history, catalog, namespace="game")` 逐项解析身份与切片，拒绝悬空引用、退役号和强依赖环。`targets` 记录每次引用，`dependencies` 对同一来源的相同目标去重。

`graph.resolve(SCENE_GUID, ("17", "4"), "9", "11", "opacity")` 读取右卡当前值、来源和继承层。向同一地址调用 `edit_override`，末参数传入 JSON 字节设置覆盖，传入 `None` 清除本层覆盖。保存前仍需检查磁盘上的来源版本，并验证图。

## RFDATA-03 仅在显式迁移时比对 V05

依照上面的环境配置，选择尚不存在的仓外目录。以下命令保留两份旧工程、NBL1、错配声明、成功副本、旧入口重读结果、`summary.json` 和 `files.json`。

```powershell
python -B tests/refactor/data/test_v05_conversion.py --out C:/NovaRefDataExample/migration
```

1. [旧消费者](v05_source.py)在 Windows 目标上冻结原 V05 样本和带 Halo 的变体。范围限单份 `assets.ids.json`、已打入 NBL1 的 Prefab、纹理及其选定输入。只复制旧规划器选中的文件。
2. [转换器](../../../tools/asset_baker/nova_baker/v05_conversion.py)按旧声明的类型 GUID、提供方和字段号映射为可读名称。它将 `nodes` 按原顺序写成 `children`，保留节点的 `image` 纹理引用与 `prefab` 放置，保留显式数值原文。只有实际声明的组件需要调用方为每个旧文件、节点号、组件序号（从零开始）提供新编号。样本在两个不同资产各登记一次 11 号。旧调用方如何适配 `image` 不决定源中是否存在 Halo。
3. [回归入口](test_v05_conversion.py)把目标纹理字段号 1 换成 77，确认停止并定位到旧文件、字段和字节偏移。恢复原目录后，同一目标可重试。发布前独立比对身份事件、重定向、切片、依赖、显式与默认值和按放置展开的数量。再次核对源快照后才将临时目录改名为目标目录。调用方独占输出位置，已有目录和原工程内部路径均拒绝。

结果是可由新读取器检查的数据副本。旧工具继续使用原工程。普通编辑和冷加载不会调用旧 Builder、迁移或补号。实例统计按依赖图展开，[旧原生程序的实际加载](run_v05_native.py)另验。
