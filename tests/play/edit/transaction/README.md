# PLEDIT-01 与 PLEDIT-02 的跨文件事务测试

[编辑契约](../../../../specs/012-game/contracts/edit.md) ·
[事务实现](../../../../tools/asset_baker/nova_baker/edit_transaction.py) ·
[测试入口](test_transaction.py)

从仓库根运行。使用 Python 3.11 或更高版本。将当前进程的 `TEMP`、`TMP`、`TMPDIR` 指到已认领的仓外临时目录。该目录需位于支持事务文件操作且可读文件变更序号的 Windows 本地 NTFS 卷。非 Windows 或无法读取 USN 的环境会跳过实测，不能据此计为通过。

```powershell
python -I -B -S -X utf8 -m unittest discover -s tests/play/edit/transaction -p "test_*.py" -v
```

测试在独立目录生成最小 REF 工程。场景包含放置 16 与 17。增加 18 时同时修改场景和身份账，撤销时追加退役记录，重新放置使用 19。通过子进程在意向落盘后、两次事务移动各自完成后、系统提交后、结果回执落盘后分别强制退出。父进程重新读取工程和日志，判定两件文件是否同时生效。

## 审批和恢复

调用方负责字段许可、隔离工程范围和运行实例的授权。事务层拒绝工程与当前工具所在的仓库或安装目录互相包含。每次审批绑定工程路径、各文件身份及版本、操作、复核要求和精确写集。需要现场复核的请求必须在提交时提供实时检查。源文件改回相同字节也须重新查询。

通过 `nova.py open` 生成的开发会话还要核对 `session.json`、生成声明用的 `project/Types` 完整目录树和 `project/types.json`。项目声明的资产读集仍保存在 `Snapshot.files`。会话及代码版本单列在 `Snapshot.versions["binding"]`，参与审批和撤销校验。事务锁定已有文件与目录，提交前重新枚举源码，防止得到批准后撤掉字段许可或新增同名类型。

- 源码增删、改名、内容变化或开发会话缺件会报 `rebuild_required`。声明表摘要不匹配会报 `catalog_digest_mismatch`。恢复成原字节后，旧批准仍会过期。
- 名为 `project` 的目录在同级出现 `session.json` 或残留 `client` 时按开发会话核验。两者均不存在的独立 REF 副本保留原有操作方式，无法继承已绑定会话的批准。无法仅凭这份副本证明它与某次 C# 构建对应。
- 历史结果按单独的操作号查询。后续源码变化不会阻止读取完整回执。如果中断后只能确认资产已经一起替换，且原来的代码版本已失效，查询返回 `committed`、`recovered=true` 和 `after=null`，不能凭此恢复旧写权。

日志目录 `.nova-edit-<操作号>` 与工程目录同级。保留工程及日志，先用 `query(root, operation)` 只读查询。查询不会修复、补交或撤销。

| 查询结果 | 允许的后续操作 |
| --- | --- |
| `missing` | 未找到日志，先核对工程路径与操作号。 |
| `not_committed` | 已确认回滚。用当前快照重新生成相同提案，调用 `retry(proposal, operation)` 并单独批准新摘要。旧批准不能用于新尝试。 |
| `committed` 且 `recovered=false` | 按回执复核当前版本。另一个进程可通过 `resume` 传入原始变更文件字节，再按业务规则生成撤销提案并独立审批。需要现场复核的操作只允许在相应授权范围内撤销。 |
| `committed` 且 `recovered=true` | 只能确认事务移动已生效。缺少提交后的精确版本回执，禁止旧提案重发及自动撤销。重新查询当前工程并显式提议删除或修改。 |
| `unknown` | 保留冲突路径和日志，停止合入与发布，单独核查。 |

本组只验证隔离工程源文件和恢复协议。画面、命中、业务状态、打包与异机结果由各自验收任务提供。
