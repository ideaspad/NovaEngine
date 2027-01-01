# PLEDIT-03 的 Python 增量校验

[编辑契约](../../../../specs/012-game/contracts/edit.md) · [开发直读](../../../../specs/011-refactor/contracts/preview.md) · [读取器](../../../../tools/asset_baker/nova_baker/incremental.py)

从仓库根使用 Python 3.11+。把临时目录设为已登记的仓外工作目录，运行以下无窗测试。单元测试使用仓库内的 Halo 声明、PNG 和嵌套模板。两款游戏的实际声明和 C# 对照见[规模测试](../scale/run.py)。

```powershell
python -B -m unittest discover -s tests/play/edit/incremental_python -p "test*.py" -v
```

复验 [E5 原探针](../../../../reports/architecture-639675f/probes/scale.py)时，另选一个尚未创建的仓外输出目录。该探针在内存中调用 `Graph.edit_override`，计数区分单值替换、资产定义解析和身份账解析。它没有读取工程目录，耗时不能代表磁盘刷新或首次显示。

```powershell
python -B -X utf8 reports/architecture-639675f/probes/scale.py --out "$env:TEMP/nova-e5-check"
```

将 `tools/asset_baker` 和 `tools/binding_generator` 放入模块搜索路径。一个预览调用方持有一个会话。传入工程目录和待看的根 GUID，首次检查所有定义，此后保存普通字段时再次调用 `refresh`。省略 GUID 时选取启动和按需分组的全部根。

```python
from nova_baker.incremental import SourceSession

session = SourceSession(project_directory)
before = session.refresh(root_guid)
after = session.refresh(root_guid)
print(session.stats)
session.clear_index()
control = session.refresh(root_guid)
```

会话只读源工程，不落盘。每次尝试替换 `stats`。成功才更新 `graph` 和文件摘要表 `inputs`。失败抛出带 `code`、`file`、`path`、`offset` 和 `chain` 的 `GraphError`。已有图、素材和索引按只读快照使用。清空索引后上次可用视图仍在，下一次刷新从源重新验证。

| 记录 | 计数方式 |
| --- | --- |
| `mode`、`reason` | 标明增量、首次全检、删除索引后的全检，以及成员、引用或基线变化触发的扩检 |
| `inventoryCount` | 每轮核实的工程文件条目数，含清单、身份账、类型声明、源和元数据。保存后复核和重试重复计算 |
| `readFiles`、`readCount`、`bytesRead` | 调用限额读取器的相对路径、调用次数、成功返回的原始字节数。重读重复计入。只查文件属性不计入正文读取 |
| `parsedFiles`、`parsedCount` | 实际尝试解析的结构化 JSON 资产定义。清单、身份账、类型声明和贴图旁文件另行校验 |
| `linkedFiles`、`linkedCount` | 实际重建出边或放置覆盖索引的定义。更新普通模板标量可以保持为零 |

当前预览根的依赖闭包、清单、身份账和声明每次均按内容复核。未选中的文件先核路径、身份、长度和变更时间，时间不可用时读正文。Windows 额外读取 `FILE_BASIC_INFO.ChangeTime`。文件集合、空目录、身份、引用、发射器依赖等变化会扩大校验。全工程目录检查和文件表复制仍随项目规模增长。该会话的校验只服务于预览，正式写入仍须执行独立的版本复核和审批。
