# LIB 怎样领任务和交证

[工作包](../tasks.md) · [执行子项](../work.md) · [候选范围](../../coverage.md) · [协作规程](../../../docs/engineering/COLLABORATION.md) · [首个消费者](first-consumer.md)

## 三种记录各管什么

| 先看什么 | 可以得出什么结论 |
| --- | --- |
| `python -B scripts/board.py --phase LIB` | 从文档计算前置、任务状态、范围和环境是否受占用。可准备表示可以核实输入。看板不签发写权 |
| `python -B scripts/agent_claims.py list --legacy` | 查看本地预约和旧渲染台账，另查 [M0–M5 与共用包](../../../docs/TASKS.md) 的 Active、Blocked、Review 行。再查[手工表现台账](../../presentation-work.md#派工与写入范围)及[写者交接](../../presentation-plan.md#写者交接)。本地无冲突不能证明共用文件可写 |
| Git 差异和工作区 | `git rev-parse HEAD` 只给提交。查看 `git status --short --untracked-files=all -- .`、`git diff -- .` 和 `git diff --cached -- .`。新规格、未跟踪文件或生成器可能尚未提交，逐件确认基线和交接来源 |

在包含 `AGENTS.md`、`engine/`、`scripts/`、`specs/` 的 NovaEngine 根运行命令。使用 Python 3.11+。旧文档中的 GameEngine 指这个项目根。若另一份工作副本缺少 LIB 表或看板不识别 LIB，先取得同版文档和工具，不能据旧历史任务重新开工。

## 先排除手工登记的重叠

基线 `92fec07` 的 P23、P24 仍记 Active，P25 为只读验证。表现台账的目录与星号是上界，须展开到实际文件。P23 → P24 的根 `CMakeLists.txt`、`cmake/NovaTests.cmake`、共用模块注册、平台模板与最终制品另有指定写者。旧批次释放本地预约不等于这些文件已交给 LIB。重新核对当日状态、实际差异与逐件交接记录。

01 直接使用独立的 `cmake/library/` 和 `engine/library/`，避开这些文件。后续涉及 Builder、旧壳、模板、旧 Runtime2D 或终审时先查精确文件和制品。新文件不得挪用旧登记的独占目录。只有上界重叠时列明双方实际写集，原文件有主或归属不明时暂停该文件的接线，保留可独立构建的库和测试。没有正式入口的证据，不能关闭要求正式集成的项目。

## 以 LBBASE-01 演练一次

1. 确认已获对应开发任务，检查任务 **TASK-010-01** 和子项 **LBBASE-01**。核对 FR-010-01、TEST-010-01、E10 与领域 22。发现别人已有未交回的修改，保留原件，确认来源与交接范围。当前是文档审查时无需启动开发任务。
2. 集成负责人先预约共享表和本包证据文件，负责串行维护它们。核实环境后将父包与首项从 Planned 改为 Ready。写入候选范围若有变化，同步调整 tasks、coverage 和分端表并复核依赖。包级范围在文档中保留，不要另用工具锁住整棵目录再让子项重领。
3. 每位写者用自己的稳定标识和具体文件执行 check、claim。示例演示同一位开发者认领实现与消费者，文件尚未创建也可以预约。独立构建入口与安装规则由集成负责人另单登记。若一人兼任，仍按职责分单。共享表与代码使用不同任务号，便于分别交接。

```powershell
# 仅演示。独立写者无既有标识时生成一次，保存并在后续命令中复用。
$writer = python -B scripts/agent_claims.py new-id
$files = @('--path','engine/library/public/nova/runtime.hpp',
           '--path','engine/library/src/runtime.cpp',
           '--path','tests/library/embed/CMakeLists.txt',
           '--path','tests/library/embed/main.cpp')
python -B scripts/agent_claims.py check @files
if ($LASTEXITCODE -ne 0) { throw '检查失败，保留原有文件和登记' }
python -B scripts/agent_claims.py claim LBBASE-01 --owner $writer @files --note '已核对父包和文件，首个消费者'
if ($LASTEXITCODE -ne 0) { throw '未取得写权' }
```

4. 预约成功后，由集成负责人将父包置 Active，子项置 Active，填写各自负责人，保存相互一致的表后运行文档检查。子项不能在父包仅 Ready 时进入 Active。收到登记确认后在精确范围内写入。仅 check 成功或仅更新任务表都不够。
5. 子项交回实际差异和原始证据，集成者更新证据链接和 Review，写者将预约转为 review。独立复核通过后，子项置 Done，确认接收后由原持有人 release。父包仍 Active，LBBASE-02 此时可准备。全部子项、包级场景和复核通过后父包才可关闭，随后解锁下游。
6. 失败时记录首错、仍占范围、下一次真实操作和恢复条件。缺环境但尚未认领时保持 Planned，交回排期缺口。已认领且受阻的子项置 Blocked 并链接证据，使用 block 保留预约。07 和 13 的其他端只要未占用同一设备或写集可继续。整包受阻时父包才置 Blocked。父包处于 Blocked 或 Review 时不能保留 Active 子项。恢复用 resume 并由集成者复查状态。

**07 与 13 逐端交接**　自 2026-12-27 起按项目负责人决定执行下表。13 共同前置为 06、10、12，分端前置见[执行子项](../work.md)。07 中已独立复核的端可以交给 13，其他端未通过不影响该端排期。07、13 两包的整体验收另行核对，13 的 Done 需要 07 整包通过。14 不得在两包关闭前开始。

| 13 目标 | 07 需要已通过 | 13 接收方 |
| --- | --- | --- |
| Windows | LBPORT-01 | LBSHIP-01 |
| iOS | LBPORT-03 | LBSHIP-02 |
| 桌面浏览器 | LBPORT-05 | LBSHIP-03 |
| Android | LBPORT-04 | LBSHIP-04 |
| 移动浏览器 | LBPORT-02 | LBSHIP-05，另查 LBSHIP-03 同版制品 |

Web 在 07 冻结传输样本，在 13 冻结正式游戏。每阶段桌面和手机运行分别记录，目标制品摘要须相同。仅桌面通过不解除手机端阻塞。Android Chrome 与 iOS Safari 在 13 分开列证，保留每一端的缺测。更新制品须复跑该阶段受影响的各端。

**共享表清单**　以首包为例，集成者登记 `specs/010-library/tasks.md`、`specs/010-library/work.md` 和 `specs/010-library/evidence/TASK-010-01.md`。仅调整范围时再登记 `specs/coverage.md`。不要使用他人的标识。全局交接、变更日志或领域表尚由其他任务持有时，保留其写权，在本包证据中记下待同步项。该情况不阻止范围独立的实现与复核。

## 一包一份验收记录

在 `specs/010-library/evidence/TASK-010-NN.md` 按[证据模板](../../../docs/templates/EVIDENCE.md)保存索引、原始记录链接及[交接内容](../../../docs/templates/HANDOFF.md)。运行目录、安装产物和缓存保留在仓外隔离位置。在 tasks.md 与 work.md 的证据列添加 Markdown 链接，文字可用“本包证据”，目的地按表所在目录填写 `evidence/TASK-010-01.md`。新文件与首次引用同批加入。Review、Blocked 记录未决事实。只有实际通过后补入下表的通过结论。

```text
| 复核对象 | 用例 | 源码基线 | 制品标识 | 运行号 | 独立复核人 | 结论 |
| --- | --- | --- | --- | --- | --- | --- |
| LBBASE-01 | TEST-010-01 | - | - | - | - | 待复核 |
| LBBASE-02 | TEST-010-01 | - | - | - | - | 待复核 |
| TASK-010-01 | TEST-010-01 | - | - | - | - | 待复核 |
```

子项和父包分别填写。源码基线包含实际提交与未提交差异摘要。制品可以是可执行文件、可复用夹具或验证器的版本和摘要。运行号指向正文中的实际输入、输出与命令。复核人使用自己的标识。跨端任务在正文逐目标列出实测、缺测和失败。变更影响复核结果时，旧记录留在历史段，当前表每个对象只保留一行。

`check_docs.py` 对标为 Done 的 LIB 项检查本包证据链接、对象、TEST、摘要字段是否填报、复核人是否有别于该行负责人以及“通过”结论。它不能核实身份或证明实测发生。独立复核人还需核对制品、原始记录和复跑结果。旧 CORE 报告只能作对照。失败调查可交回报告，不能据此把未满足的 LIB 场景置为 Done。
