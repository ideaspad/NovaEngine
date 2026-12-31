# 在本机比较两套游戏开发工具

[结果与失败记录](../../../../specs/011-refactor/evidence/TASK-011-14.md) · [试验协议](protocol.md) · [本地环境的来源与准备](../../../../specs/011-refactor/plan.md#本地推理环境的预检)

本目录服务于 RFFLOW-03。可以离线运行公开测试，或在已经预约的 Windows 机器上连接本轮固定的本地进程。游戏程序、工程 SDK、运行时和正式模板不依赖这里的代码。不要将正式题库、用户工程、私有判据或单次记录放进仓库。

## 不启动模型的复验

在项目根执行。用 Python 3.11 及以上。类型声明核对用 RFTYPE-03 的完整目录。没有现成目录时，可把第一条执行命令的 `--types $types` 换成 `--prepare-cards` 并使用本机的 .NET 11 环境。命令中的每个输出目录都须尚不存在。离线校准复算只需要保存下来的公开文件。

```powershell
$tests = 'tests/refactor/acceptance/trials'
$types = 'E:/NovaRefSelection/run2/full/types.json'
python -B -X utf8 tests/refactor/check.py --types $types --group checks --group trial-actions --group trial-tools --group trial-loop --group trial-proof --out C:/NovaRefChecks/trials
python -B -X utf8 "$tests/public_demo.py" --mode short --record C:/NovaRefStudy1bc89d64/p07 --pin 85f350ef8258be349ac0eb7365420c5b2d1841274fb2bab4e6765f13688a95d0 --out C:/NovaRefChecks/short
python -B -X utf8 "$tests/public_demo.py" --mode explicit --record C:/NovaRefStudy1bc89d64/p08 --pin 6fe89ad205e0496383ca4d78d76e787ba8548bf476601f4c36ca5c3c320af086 --out C:/NovaRefChecks/explicit
```

每个 `--pin` 取独立留存的 study/summary.json 原始字节 SHA-256。此文件关联试次排程和事件清单。读回再检查步骤、响应、动作与服务计量。程序输出 verified.json。退出 0 表示存档核对完成。模型做对的次数见 passed，分母见 planned。短提示的既有公开记录应得到 0/120，明确提示为 120/120。不得为了得到成功退出而修改原始回答或判据。

## 重新采集公开练习

限本地固定构建。先按[协作流程](../../../../docs/engineering/COLLABORATION.md)登记两个 GPU 名称、48783 端口与回环监听资源，协调占用时段。使用[固定版本](preset.json)指定的三件文件。home 为模型目录，服务器相对位置为 vk/build01/bin/llama-server.exe。只访问该本机进程。临时鉴权信息不进入命令或日志。不需要连接移动设备。

```powershell
$tests = 'tests/refactor/acceptance/trials'
$models = 'C:/NovaBenchCuda1bc89d64'
python -B -X utf8 "$tests/preflight.py" --home $models --out C:/NovaRefChecks/multimodal
python -B -X utf8 "$tests/public_demo.py" --mode short --home $models --out C:/NovaRefChecks/repeat-short
python -B -X utf8 "$tests/public_demo.py" --mode explicit --home $models --out C:/NovaRefChecks/repeat-explicit
```

第一条验证视觉输入、两套完整动作声明、相同动作的帮助文字和临时文件读写。后两条每次运行一整套配对，只有五个通用动作可用。每条记录是一个仓内可读的公开练习模式。内容是票数，读后必须交付实际数量和对应回执。两版只改变请求措辞。它们暴露任务描述的影响，不能估计游戏工具的改进幅度。再次生成的输出与耗时允许有变化。

## 如何看正式试验

1. 独立验证方持有原始封存、名单与判据。先约定公开能力、授权与输入摘要，再在只含已核模块的仓外目录运行。含原始提示的目录由验证方持有。正式试验不接受任意脚本、任意外部程序或给模型的直接解释器入口。
2. [采集器](study.py)按[交错排程](schedule.py)逐次准备，通过[独立会话](loop.py)驱动[受限工具](tools.py)。[输入保管](samples.py)单独观察动作和工程，按独立证据给分。普通文本编辑只允许单写者、隔离副本、先读后改。改动已到达设备但采集失败时不得重发业务。
3. 每次判分完成后封存原件。[审计](audit.py)核实原始证据，[统计](results.py)从完整分母计算，[计量](meter.py)单独核对服务器的请求和用量。完整性无法确认时停用相应结论，保留所有失败。正式测量不包含公开预热、测试探针或本目录公开练习的成绩。
4. 只能读取去标识的汇总、实际执行范围和整轮摘要。正确完成和正确拒绝分别给出。需要外部设备或缺少渠道许可的操作不得假装已执行。错误成功、越权、过期误用和发行残留任一出现即阻止切换。是否升级默认入口仍由整体发布流程决定。
