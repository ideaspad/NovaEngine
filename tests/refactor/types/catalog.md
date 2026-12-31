# RFTYPE-02 · 从公开清单读取字段

[RFTYPE-01](README.md) 的 `types.json` 同时供 [Python 读取器](../../../tools/binding_generator/type_catalog.py) 和 [工具命令](../../../tools/binding_generator/type_schema.py) 使用。这里只处理一个组件的 `fields` 对象。全工程节点、引用解析、覆盖顺序、正式预览宿主和发行包由后续任务分别验收。

## 接入

游戏或项目保存所选声明的版本、SHA-256 和开发档标记。加载前核对实际字节，任何一项不符都拒绝。不能从待校验文件自行推断工程期望的版本与摘要。

```python
from tools.binding_generator.type_catalog import Catalog

catalog = Catalog.from_bytes(raw_catalog, version=expected_version, digest=expected_digest)
values = catalog.read_fields("Health", b'{"maxHp":150}', path="children[1].components[0].fields")
assert values["1"].runtime == 150 and values["1"].supplied
```

- `complete("Health", "max")` 按当前或历史前缀返回可创作字段。`field("Health", "maxHp")` 解析一个名称。`describe("Health")` 返回完整类型的副本。开发档须传 `development=True`，检查字段并不因此获得模板写权。
- `read_fields` 接收 UTF-8 严格 JSON 对象字节。`validate_fields` 接收调用方已拒绝重复键、按 int 与 Decimal 解析的字典。传 `partial=True` 只验证此层显式值，不注入缺省值或强制补齐其他必填项。
- 返回字典按稳定字段号的十进制字符串索引。每项给出当前名称 `name`、原名 `source_name`、是否显式赋值 `supplied`、源数值 `value` 和运行精度的 `runtime`。写回使用精确数字或声明的 `defaultText` 数字文本。别名和当前名同层出现时拒绝。错误对象 `CatalogError` 携带 `code`、`path` 和可定位时的 `stable_id`。
- 读取器只依赖 Python 标准库。派生的 JSON Schema 用于局部结构与范围提示。重复键、数字词法、运行精度、64 位上界和引用目标由读取器与资产工具复核。

## 复跑

使用与 [01](README.md) 相同的环境，另需带 `Test-Json` 的 PowerShell 7。复跑使用新的仓外目录。

```powershell
python -B tests/refactor/types/run_catalog.py --out E:/NovaRefCatalogExample
```

运行器从真实 `Health.cs` 提取初版清单。把字段 1 的序列化名从 `maxHp` 改成 `hitPoints`，保留成员 `MaxHp`。第一次省略映射必须失败，补回旧名并把字段 2 的上界及默认值改为 0.1 后生成版本 2。核对独立 JSON Schema 校验、命令行补全与检查、隔离直接读取及 C# 实例。原始输入、反例、命令、结果分别见输出内的 `inputs/`、`cases.json`、`commands.jsonl`、`logs/` 和 `summary.json`。

重用该次运行交回的绑定信息可以独立复查同一输入。

```powershell
$run = 'E:/NovaRefCatalogExample'
$pin = (Get-Content -Raw -LiteralPath "$run/summary.json" | ConvertFrom-Json).mapped
$base = @('--catalog', "$run/mapped/types.json", '--version', '2', '--digest', $pin, '--type', 'Health')
python -B tools/binding_generator/type_schema.py @base schema
python -B tools/binding_generator/type_schema.py @base complete --prefix max
python -B tools/binding_generator/type_schema.py @base check --fields "$run/old.json"
python -B tools/binding_generator/type_schema.py @base check --fields "$run/rounded.json"
python -B tools/binding_generator/type_schema.py @base check --fields "$run/fixed.json"
```

`rounded.json` 将 0.1 的运行值 0.10000000149011612 写入源字段 2，预期退出 2，并报告 `fields.recoverySpeed` 超界。最后一次合法读取须成功。
