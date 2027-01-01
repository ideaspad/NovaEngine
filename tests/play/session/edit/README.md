# PLTRACE-02 从展示帧预演一条字段覆盖

[开发会话契约](../../../../specs/012-game/contracts/session.md) ·
[开发工具入口](../../../../tools/qa_cli/nova_agent.py) ·
[会话写入](../../../../tools/qa_cli/agent_edit.py) ·
[S2 事务与恢复](../../edit/transaction/README.md)

本入口只修改已定位到源场景的单条放置覆盖。项目负责发布当前观察和授权，审批人独立检查具体提案。它不驱动游戏，不自动重开实例，也不授予构建或发布权限。

## 双工程复验

使用 Windows、Python 3.11 或更高版本和已生成 `types.json` 的 S2 预览工程。在仓库根执行下列命令。`$projects` 同时包含 `preview-Starfall/project` 和 `preview-Starport/project`。`$work` 指向已登记且支持 USN 和 TxF 的仓外临时目录。

```powershell
python -I -B -S -X utf8 tests/play/session/edit/run.py --projects $projects --work $work -v
```

[测试](run.py)在私有副本为星潮增加第 18 号飞船放置，为星港拆分中文地面按钮的独立来源。两款各用两份运行实例和受控的展示记录，覆盖 40 → 80 与 378 → 420、恢复继承、逐字节撤销和收到冲突后的停止条件。它执行实际的命令行、源解析和磁盘事务。展示记录来自夹具，不能证明设备展示、命中或业务动作。

## 授权与请求

观察、授权和请求使用各自的 UTF-8 JSON 文件。将观察和授权置于开发会话目录外，使用可读 USN 的本地卷。由项目受信任的调用方独立保管授权文件及其原始字节摘要。在此边界上，摘要用于核对文件，不能证明发放人身份。观察文件中的文字和权限字段不授予写权。

下面是已明确选择星潮第 18 号放置后的一份请求。帧号、提交号、屏幕点和实例标识取自本次 `select`，不能照搬示例值。

```json
{
  "op": "set",
  "selection": {
    "viewport": "primary", "frame": 1, "submission": 101,
    "point": [160, 180], "instance": "A"
  },
  "address": {
    "rootGuid": "c211000000000001", "placements": ["18"],
    "node": "9", "component": "11", "typeGuid": "f211000000000001",
    "stableId": "1", "field": "speed"
  },
  "scope": "source",
  "expected": {"effective": 40, "overrideExists": false},
  "value": 80
}
```

使用 `restore` 时省略 `value` 并指定已有覆盖的期望值。授权文件须且仅含下列字段。

| 字段 | 要求 |
| --- | --- |
| `schema` | `nova.agent.grant.v1` |
| `actor` | 非空审批主体 |
| `project` | 本次工程副本的绝对目录 |
| `observationPin` | 当前观察原始字节的 SHA-256 小写十六进制 |
| `address` | 与请求和选中对象完全一致的源字段地址 |
| `scope` | `instance` 或 `source`，须与请求相同。多个运行实例共享源时拒绝单实例范围 |
| `permissions` | 仅 `["editSource"]` |

## 提交、撤销和中断

```powershell
$tool = "tools/qa_cli/nova_agent.py"
$inputs = @("--project", $project, "--observation", $observation, "--request", $request, "--grant", $grant, "--grant-pin", $grantPin)
python -I -B -S -X utf8 $tool plan @inputs
```

预演在内存验证完整候选。核对 `plan` 中原帧和存活实例、旧值、新值、写入位置、完整版本读集、静态引用和未知动态使用者。需要显式重开预览才能加载新源，重开会丢失未保存的实例进度。获得独立批准后，以审批人确认的 `plan.digest` 作为 `$approval`。保留操作号和预演输出的 `undo`。

```powershell
python -I -B -S -X utf8 $tool commit @inputs --approve $approval
```

提交时重新计算同一提案。落盘前重新读取当前授权和观察，复查选中对象及来源，并保持文件锁直到事务结束。项目必须及时更新当前观察或撤销授权，历史文件本身不能证明宿主此刻仍在运行。若运行值遮蔽、帧过期、范围改变、源或授权被同值换版，须重新定位并审批。成功响应的 `readback` 仅证明磁盘重读。

撤销时将保存的 `undo` 作为新请求。更新其中的 `selection` 指向重新观察的当前帧，保留原操作号、地址、范围与反向字节证明，取得针对新观察的授权，再独立预演和审批。任何后续编辑都会使旧撤销失效。

响应丢失或出现 `readback_failed` 时，只用原操作号查回执。`$statusRequest` 指向仅含 `operation` 的 JSON 对象，其值为原批准摘要。再次提交已登记的操作会返回 `already_submitted`。结果未知时保留日志并停止合入，不能通过重发补证。

```powershell
python -I -B -S -X utf8 $tool status --project $project --request $statusRequest
```
