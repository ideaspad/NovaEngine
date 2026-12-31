# RFEDIT-03 只向一次性测试副本提交右剑覆盖

[验收范围](../../../specs/011-refactor/evidence/TASK-011-11.md) · [原帧与隔离预览](proposal.md) · [提交与查询接口](../../../tools/qa_cli/merge_override.py)

A 和 B 是独立的预览目录。P 是另建的仓外可牺牲工程，起始字节与 A 一致。获批后只允许替换 P 的 `assets/scene.json`，给放置链 17/4、节点 9、组件 11 的 `opacity` 从继承值 1 增加一条 0.5 覆盖。P 与日志目录必须在同一卷，彼此独立。每次复测都使用新的输出目录。请保留旧日志和失败现场。

当前试验限定在 Windows 本地 NTFS，要求能读取文件更新序列号（USN），并能在持锁期间执行事务替换（TxF）。环境不支持时只读查看[定位结果](README.md)或导出预览差异。脚本不会申请提升权限、改系统配置或先解锁再覆盖。微软建议开发者考虑替代技术，未来的 Windows 可能不再提供 TxF。[微软对 CreateFileTransactedW 的说明](https://learn.microsoft.com/en-us/windows/win32/api/winbase/nf-winbase-createfiletransactedw)

跨平台产品接入仍需单独评审。一个可评估的方案是由唯一的受控写入者按版本排队，在同卷暂存并复核读集后提交。无法排除外部写入者时保留只读差异供集成者复核。本试验未验证这种方案。

## 不占用设备的磁盘与恢复测试

从仓库根使用 Python 3.11+。先按[协作规程](../../../docs/engineering/COLLABORATION.md)登记外部输出目录。以下 `$checks` 指向尚不存在的新目录。输入摘要取自独立保存的 RFEDIT-02 双序预览记录。

```powershell
$pair = "C:/NovaRefStudy1bc89d64/pair02"
$pin = "8ce0b44e92c217f503d5bf04b0f544327ea4596484e7381c575000ee3e711b31"
python -B -X utf8 tests/refactor/edits/run_merge.py --pair $pair --pin $pin --out $checks
```

开发工具 `placement_intent.py` 和 `preview_override.py` 更新后，初版实录中的 `preview_override.py` 源码摘要无法通过当前检查。上例使用重新采集的双序记录。初版 `C:/NovaRFEdit02Live/r01/summary.json` 的 SHA-256 为 `74dc7d53d3a1a728f5cb4ba9dfedd9b8690e459bee2f9e02565a73af63187572`。连续调值时如何重新预览和审批，见[已有覆盖与非整数输入的追加验证](../../../specs/011-refactor/evidence/TASK-011-11.md#已有覆盖与非整数输入的追加验证)。

[入口](run_merge.py)先校验两组录制的来源、提交、图像和源字节，再为每个用例建立新 P 和日志。归档帧只给测试替身提供固定输入，审批者也限定于测试。真实磁盘写入、竞争和子进程退出由[故障用例](test_merge.py)执行。现场存活与最终设备画面另用下节命令核验。

- 在审批期间由另一个进程替换同值文件、就地重写同样内容并恢复时间、删除声明字段、移动依赖引用、移除依赖、半写或新增文件。冲突后比较并发者留下的文件身份、时间及字节。另一组在初次版本检查后、正式加锁前替换依赖。
- 暂停在意向写入后，另一个进程尝试以读写方式打开 11 个文件，替换场景及暂存文件。另测此时新增文件、空目录和原预览失效。重新提交已成功的同一操作只应取回原回执。
- 分别在保存意向、完成磁盘替换、写入结果后让提交进程直接退出。由新进程查询，并核对查询前后 P 与日志内容。另一个进程即便写出与 B 相同的字节，也不能据此确认原操作成功。
- 输出根有 `inputs.json` 和成功时的 `summary.json`。正常与重排分别见 `normal`、`reordered` 的 `results.json`、`evidence.json`。检查失败时保留原输入和 `failure.json`。换用 `python -B -O -X utf8` 可在另一个新目录重复同组测试。

## 实际窗口、审批与从磁盘重载

先预约 Windows-CoreCLR、Windows-D3D12、`device:gpu-10de-24c9` 与 `device:gpu-01`。使用和 [RFLOAD-02](../load/windows/README.md) 匹配的构建、构建时保存的摘要和完整声明。令 `$fresh` 指向另一个仓外新目录。

```powershell
$build = "C:/NovaLoad03QA/build02a"
$buildPin = "839349551f9aa38b60d70c4859bbddf9400eadd3c0703690970cd84b0df5de6c"
$types = "E:/NovaRefSelection/run2/full/types.json"
$run = python -B -X utf8 tests/refactor/edits/merge_live.py --build $build --pin $buildPin --types $types --out $fresh | ConvertFrom-Json
python -B tests/refactor/edits/verify_merge.py $fresh --pin $run.pin
$env:NOVA_REF_MERGE_ROOT = $fresh
$env:NOVA_REF_MERGE_PIN = $run.pin
python -B tests/refactor/edits/test_verify_merge.py -v
```

[现场脚本](merge_live.py)在 A 运行期间预览 B，独立复核批准范围后才向 `p/work` 写入。第三个进程直接从该目录重新加载。重排组先在审批期间改变 P 的兄弟顺序，保留被拒旧请求的 `reordered/conflict`，重新定位、预览并审批。使用[独立验证器](verify_merge.py)核对审批顺序、磁盘版本、A/B/P 画面和贡献。预期仅右剑的 576 像素改变，P 应与 B 一致。

## 在项目开发工具内调用

以下函数需要上节的构建路径、摘要、声明文件和设备。参数 `out` 为仓外新目录，`reviewer` 是可信项目方提供的独立审批函数。它核对 P 的真实身份、读集版本、原帧、目标、旧值、唯一字节差异和预览，再返回明确的审批人名称。拒绝时返回 `None`。具体校验可参考[现场脚本的审批流程](merge_live.py)。操作编号与审批摘要用于关联数据，审批人的身份和权限由调用方验证。预览、目录登记或任意字符串都不能替代项目审批。

```python
from pathlib import Path
import shutil
import sys

sys.path[:0] = ["tests/refactor/edits", "tools/qa_cli"]
from preview_pair import display
from preview_override import prepare_request
from merge_override import approval, register_test_copy, stage


def run_test_copy(build, build_pin, types, out, reviewer):
    root = Path(out).resolve()
    with display(Path(build), build_pin, Path(types), root) as live:
        project, journal = root / "p", root / "journal"
        shutil.copytree(live.project, project)
        journal.mkdir()
        register_test_copy(project, journal)
        proof = live.observe()
        request = prepare_request(
            live, proof, point=(680, 258), address=live.policy["target"], value=0.5
        )

        def approve(review):
            actor = reviewer(project, review)
            if actor is None:
                raise ValueError("approval declined")
            return approval(review, actor=actor)

        with stage(project, journal, live, proof, request, live.preview) as pending:
            (root / "operation.txt").write_text(pending.review["operation"], encoding="ascii")
            return pending.apply(approve=approve)
```

`pending.review` 给出 `proposal`、`versions`、`writeSet` 和 `operation`。审批绑定整份审查记录。提交前和锁内会再次检查 P 与 A，写后重读 P。拒绝后丢弃旧提案。已提交的操作在有效上下文内再次调用 `apply` 只查询。退出上下文后请按原操作号查询。

## 进程退出后查询

保留原工程、原日志和操作编号。以下命令查询磁盘测试中替换已完成、结果尚未写入的那次提交。窗口实测则把路径改为对应的 `p/work`、`journal`，编号取同组 `review.json`。

```powershell
$case = Join-Path $checks "normal/exit-replaced"
$operation = (Get-Content -Raw -LiteralPath "$case/review.json" | ConvertFrom-Json).operation
python -B tools/qa_cli/merge_override.py --project "$case/project" --journal "$case/journal" --operation $operation
```

CLI 只提供查询。退出码 0 表示查询完成，仍须检查 `state`。退出码 2 表示无法验证该查询。Python 可调用 `merge_override.query(project, journal, operation)`。

| 状态 | 解释与后续处理 |
| --- | --- |
| `committed` | 原操作已提交。核对历史回执与当前磁盘，后来的编辑必须保留。 |
| `not_committed` | 发现意向，磁盘仍与原读集一致。如仍需编辑，重新定位、预览和审批。 |
| `unknown` | 提交可能仍在进行，或已有其他修改、证据不完整。只查询和复核，不重发。 |
| `missing` | 在这份日志中未找到操作。复核工程、日志与编号，不据此自动执行。 |

本组只覆盖本地进程中断和指定并发时点。未测试断电、网络文件系统或外部程序恶意篡改日志。
