# RFEDIT-02 只预览右剑的局部覆盖

[预先登记的画面对照](../../../specs/011-refactor/evidence/TASK-011-11.md) · [放置链与覆盖规则](../../../specs/011-refactor/data-model.md) · [定位原帧](README.md)

原工程 A 保持打开。项目只允许在 Scene 的 17 号放置上追加一项覆盖，指向相对放置 `["4"]`、节点 `"9"`、组件 `"11"` 的 `opacity`，从继承的 1 改成 0.5。B 使用独立目录和另一个进程。A、左剑、声明、共享模板及图片都保持原样。两个预览各自只打开和关闭一次，无点击、领奖或应用更新重试。

## 离线复验

从项目根使用 Python 3.11+。以下脚本读取双进程实录并校验设备记录构建时使用的提案工具摘要。请让每个输出参数指向不同的仓外新目录。`$pin` 取采集时独立保存的根 `summary.json` 的 SHA-256。

```powershell
$pair = "C:/NovaRefStudy1bc89d64/pair02"
$pin = "8ce0b44e92c217f503d5bf04b0f544327ea4596484e7381c575000ee3e711b31"
python -B -X utf8 tests/refactor/edits/run_proposal.py --pair $pair --pin $pin --out $checks
$env:NOVA_REF_PAIR_ROOT = $pair
$env:NOVA_REF_PAIR_PIN = $pin
python -B tests/refactor/edits/test_compare_preview.py -v
```

初版实录保留在 `C:/NovaRFEdit02Live/r01`，其 `summary.json` 的 SHA-256 为 `74dc7d53d3a1a728f5cb4ba9dfedd9b8690e459bee2f9e02565a73af63187572`。开发工具 `placement_intent.py` 和 `preview_override.py` 更新后，初版记录的 `preview_override.py` 源码摘要与当前版本不符。上例使用更新后重新采集的双序记录。连续调值见[已有覆盖与非整数输入的追加验证](../../../specs/011-refactor/evidence/TASK-011-11.md#已有覆盖与非整数输入的追加验证)。

[复验入口](run_proposal.py)对正常、重排两种顺序分别执行以下检查，结果保存在 `summary.json` 与两组子目录。

- [比较原帧](compare_preview.py)核对进程、时间、实际绘制与设备图像。960 × 540 下变化限于 `[668,692) × [246,270)`，共 576 个像素。红通道须从 255 变到 176，允许量化相差一级。区外逐字节一致。命中仍为 UI/17，图像贡献追到 Scene/17。
- 逐个核对 11 件源输入。只允许 `assets/scene.json` 有一次插入。移除插入字节必须还原原文。解析后只允许 17 号放置增加目标覆盖。兄弟节点重排后索引会从 1 变到 0，仍要按稳定身份选择。
- [拒绝测试](test_proposal.py)用实录的私有内存副本检查超范围写入、坏引用、运行遮蔽、重复实例、伪造读集、会话过期及预览途中断开。替身只用于复现失败和核对恢复，设备结论来自双进程记录。每组保存 `comparison.json` 和 `rejections.json`。最后核对两种顺序下 A、B 的 `project` 与 `work` 共八棵目录的路径、文件摘要和修改时间。

## Windows 实测

实测和下面的直接调用都要先按[协作规程](../../../docs/engineering/COLLABORATION.md)登记 Windows-CoreCLR、Windows-D3D12、`device:gpu-10de-24c9` 和 `device:gpu-01`。使用与 [RFLOAD-02](../load/windows/README.md) 匹配的预编译宿主、构建报告摘要和 RFTYPE-03 完整声明。重新构建时应使用该次保存的报告摘要。

```powershell
$build = "C:/NovaLoad03QA/build02a"
$buildPin = "839349551f9aa38b60d70c4859bbddf9400eadd3c0703690970cd84b0df5de6c"
$types = "E:/NovaRefSelection/run2/full/types.json"
python -B -X utf8 tests/refactor/edits/preview_pair.py --build $build --pin $buildPin --types $types --out $freshPair
```

[双进程采集](preview_pair.py)先在 A 仍打开时尝试一个过期请求。检查 `stale.json` 应见拒绝且尚未启动 B。随后使用有效请求进行一次隔离预览。脚本分别记录 `normal` 和 `reordered`，把新输出目录及脚本打印的摘要传给离线入口。实测只验证私有开发窗口中的单视口读回。

## 在开发进程中调用

以下示例在仓库根执行，`build`、`types` 为前述路径，`build_pin` 为固定摘要，`destination` 为仓外新目录。调用方须使用可信项目提供的预览上下文和批准范围。归档的查询结果不能充当仍在运行的实例。

```python
from pathlib import Path
import sys

sys.path[:0] = ["tests/refactor/edits", "tools/qa_cli"]
from preview_pair import display
from preview_override import prepare_request, propose

with display(Path(build), build_pin, Path(types), Path(destination)) as live:
    proof = live.observe()
    rule = live.policy
    request = prepare_request(
        live, proof, point=(680, 258), address=rule["target"], value=0.5
    )
    report = propose(live, proof, request, live.preview)
    live.recheck(proof)
    print(report["request"]["readSet"], report["edit"], report["comparison"])
```

[提案接口](../../../tools/qa_cli/preview_override.py)在候选生成前、进入预览前、B 运行期间和关闭后复核 A。报告的 `request.readSet` 给出全部源文件摘要，`edit` 给出唯一写入路径、原字节区间、插入文本和前后值。成功时 `status=previewed` 且 `writesAuthorized=false`。若检查失败则抛出 `ValueError`，应重新定位和校验。提案与最终提交分开执行。
