# PLVALUE-01 外部试点预登记

[TEST-012-16](../../../../../specs/012-game/spec.md) · [试点契约](../../../../../specs/012-game/contracts/pilot.md) · [正式对照](../../../../refactor/acceptance/trials/protocol.md) · [产品比较](../../../../../reports/architecture-639675f/validation.md#people)

**当前阻塞。** 在 `96b4899` 没有找到绑定发行目标、设备及渠道的真实外部团队。[登记样例](registration.json)有 23 项未定，`external` 表示要收集的资料种类。公开双游戏换人改版、[历史作品](../../../../../docs/HANDOFF.md)、借用设备与[候选渠道](../../../../../specs/011-refactor/evidence/TASK-011-13.md)均不计入本轮。PLVALUE-02 和 03 还须等 TASK-012-13。

## 填写仓外副本

- 用代号填写团队、项目与独立复核方，简述发版目标、陌生原创玩法及用户指定的硬条件。仅在外部作者未参与实现、项目从空目录原创且未公开练习时，分别将 `independent_external_author` 和 `unseen_original` 置为布尔值 `true`。`independence_ref` 指向独立性依据。
- 每个目标单列设备、地区、渠道和 `target_ref`。写明成熟替代方案及每个方案可用的相同工时，允许小数。`agreement_ref` 指向发版目标、交付条件、同等项目工具与内容、工时、质量及渠道标准的共同约定。引用用可查的记录号，不填私人身份、账号、隐藏题面或答案。
- 按开始、首交、两项不同改版、复核的顺序填 `YYYY-MM-DD`，可同日。缺件保留“未定”。复核方逐件核实原件、角色、同名和别名、重复目标、共用依据与排期。程序只检查结构和已知冲突，不验证来源真实性。

## 执行和留证

在仓库根用 Python 3.11+ 运行。将示例输出路径换成新的仓外私有目录。

```powershell
$reg = 'tests/play/pilot/setup/registration'
python -B "$reg/register.py" check "$reg/registration.json"
python -B "$reg/register.py" freeze "$reg/registration.json" --out E:/Pilot/01
Get-FileHash -Algorithm SHA256 -LiteralPath E:/Pilot/01/report.json
python -B -m unittest discover -s $reg -p "test_*.py"
```

前两条按现有样例均退出 2。`freeze` 即使遇到缺件或坏 JSON，也会把输入原字节保存为 `input.json`，把摘要、缺项、协议和计划分母保存为 `report.json`。封存时另向独立复核方交报告摘要和收件时间。补件使用新输入和新目录，加上 `--previous E:/Pilot/01 --previous-sha256 <独立留存的旧报告摘要>`。程序重算上一份记录，复核方逐代对照另存的摘要。缺失种类的坏输入沿用原链种类。原件和失败均保留。

| 退出码 | 状态 | 处理 |
| --- | --- | --- |
| 2 | `blocked` | 按 `issues` 补件。不接受结果、得分、通过标志或改写分母 |
| 1 | `error` | 核对读写、旧档种类和摘要，保留残件，换新目录 |
| 0 | `pending_independent_review` | 外部资料结构齐备，须独立核实后再决定是否登记 |
| 0 | `synthetic_only` | 仅测试工具。合成资料用 `synthetic` 种类，团队、项目及两项主依据加 `synthetic/` 前缀，单独留档 |

## 冻结口径

按报告中固定版本的试点契约和正式对照执行。新玩法、UI 交互、保留状态改规则共 12 题，每题 5 轮，每轮基础和增强工具各一次，计划 60 对、120 次。准备失败、超时、无效配对均保留。真人、旧试验、公开接手和外部作品另报。完成与正确拒绝分列。

成本从发题计至独立复核或中止，保留全部尝试、介入、重试和等待。无独立成功时只报零成功与总开销。首交、两次改版、工具、培训、移植、设备、复核、延误及机会成本各计一次，另列三年维护工时的低、中、高估算。此工具不打分，不签发验收或发布结论。
