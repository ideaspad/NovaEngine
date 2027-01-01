# 在正式开发档验证资产改动

[工程入口](../../../../hosts/windows/application/README.md) · [编辑判据](../../../../specs/012-game/contracts/edit.md) · [PLTRACE 开发会话](../../../../specs/012-game/contracts/session.md) · [窗口采集](../driver/README.md)

两作分别使用自己的已安装 Windows x64 开发档。原件只读。下文的 `$app` 指目录，其下有该游戏的 EXE、`application.json`、`business`、`project` 和 `art`。仓外目录均使用本次新路径。执行窗口操作前由集成负责人按项目协作流程预约 Windows-GPU。脚本只对自身启动、可见的游戏窗口发送 Win32 消息。星潮画布和客户区均为 960 × 540。星港使用 1080 × 1800 逻辑画布与 216 × 360 客户区，整倍采样，不移动鼠标。

## 同一个进程中按 F5

从仓库根分别执行。将首条输出的报告 SHA-256 保存在 `$report`，第二条按该摘要离线复核。两次都保留同一输出目录，不再操作游戏。

~~~powershell
$base = 'tests/play/flow/reload'
$report = python -I -B -S -X utf8 "$base/run.py" --app $app --out $out
if ($LASTEXITCODE) { throw '重读验收失败，保留首个差异' }
python -I -B -S -X utf8 "$base/run.py" --out $out --verify $report
~~~

[run.py](run.py) 只改新生成的 `$out/preview`。它从[原件清单](../../acceptance/origins/README.md)核对槽序与主题摘要，取同一游戏的 q 贴图。每次变更记录路径、SHA-256 和随后观察的帧号。开发宿主从窗口接收 F5，测试进程独立复算内容摘要和实际发布的图片清单。每次有效变更发布新会话，失败时保留原命令、原图与布局。实测结束时逐字节核对安装原件和还原后的运行副本。

| 场景 | 操作与核对 |
| --- | --- |
| 两款游戏 | 同一套绘制命令切换 PNG，检查设备读回和客户区。截断的 PNG 不能替代最后成功的画面。另试有效 JSON 配坏图，修正后再按 F5 |
| 星潮 | 替换天空。将 18 号调到第一行，查实际舰体绘制命令与 0.5 秒位移。调为 80 后按 16、17、18 比较，位移为 20、20、40。−1 拒绝，修为 60 后目标位移 30。撤销后恢复继承，模板 60 时均为 30，删除字段时均为 7.5。错误 JSON 配有效 PNG 也须保留原画面 |
| 星潮出发 | 暂时撤走模板，点击出发，保留旧世界和机库。恢复并加载调速版机库后再点击，战斗按 100 Hz 推进 |
| 星港 | 两组图仅备用槽 15 不同。先确认它的原位替换不会误改画面，再临时用本作 q 备用图替换活动槽 11，检查只有右键像素改变。还原后操作双语按钮 |
| 星港起飞 | 中文地面按钮宽度 378 时点 1010 无响应。541 拒绝，420 生效后右边界 1020 仍无响应，1010 起飞一次。英文、左键、空中及下降中保留原布局，落稳后恢复中文地面覆盖。撤销后 1010 无响应。纵坐标均为 1530 |

原始材料在 `window/`，含 `capture.json`、窗口命令、逐帧回包、客户区 P6 和 `output/` 下的 RGBA。摘要检查不替代首次实机运行，也不能推定物理鼠标、玩家档、其他设备或平台。

## 单独验证 Agent 受限改值

[agent.py](agent.py) 需要可用 USN 和事务重命名的本地卷。将 `$copy` 设为该卷的全新仓外目录，`$evidence` 另取一个不重叠的仓外新目录。传入实际安装版的 `nova_agent.py`、安装摘要和独立保管的业务签发清单摘要。命令只给一次性验收副本生成范围有限的测试授权，不得用于真实项目的审批。

~~~powershell
$approvalReport = python -I -B -S -X utf8 "$base/agent.py" --app $app --copy $copy --out $evidence --agent $agent --agent-pin $agentPin --manifest-pin $manifestPin
if ($LASTEXITCODE) { throw '受限修改失败，保留原命令和首次失败现场' }
python -I -B -S -X utf8 "$base/agent.py" --out $evidence --verify $approvalReport
~~~

星潮先手工将 18 号调到第一行。正式批准仅改该实例的 speed，星港仅改中文地面实例的 width。脚本从真实已展示帧选源，分别核对无授权、错误批准与过期原帧的拒绝。只有变更范围、目标、读集、写集和新值与独立预期相符才进入测试提交。提交后按原操作号查回执，确认旧画面尚未被强制重开，显式 F5 后核变化。重新打开同一构建并重新获取授权，按原回执提交字节级逆操作，再次对照 F5 与重开结果。

星港另查同一窗口换代前后的序号 1。旧会话仍可查切换语言的原回执，补拍被拒。新会话只认本次命令，改宽后可查到起飞，撤销宽度后点击未命中应查无此号。

`report.json` 列出操作号、观测和原件摘要。成功后保留 `$evidence/commands`、独立授权、项目与事务回执。离线复核逐文件比对摘要，重算两个源补丁与读集，核对受限命令、刷新、重开和还原结果。为节省 USN 卷空间，仅移除测试副本中与原件逐件摘要一致的冗余 `runtime/` 文件。复测始终从完整原件重新复制。

## 可选计时

在上述任一录制命令末尾加 `--timing`，仍用新目录并独立保管输出的报告摘要。直写版另做一对单文件 JSON 改值与撤销，原有坏图、坏值和恢复实验照常执行。Agent 版仅计两次获批的提交。两路分别从 `Path.write_bytes` 和 `subprocess.run` 调用前计到返回，后者包含 CLI 冷启与退出。原始边界存入 `save-times.json`，`report.json` 绑定其摘要和各次结果。

复核时总会重算已录制的计时。追加同一开关可以查看分段结果。旧档缺少保存边界时显示 `unmeasured`，不会用文件时间或上一个画面推算。

~~~powershell
python -I -B -S -X utf8 "$base/run.py" --out $out --verify $report --timing
python -I -B -S -X utf8 "$base/agent.py" --out $evidence --verify $approvalReport --timing
~~~

[计时复核](edit_timing.py)按 `perf_counter_ns` 核对先后次序。每个游戏各有 `edit` 和 `undo` 两条记录。

| 字段 | 可复核的区间 |
| --- | --- |
| `callDurationNs` | 调用开始至返回。直写按文件、前后摘要和帧号绑定，Agent 按批准操作号绑定 |
| `returnToF5Ns` | 调用返回至发出 F5。包含回读与检查，Agent 还会查回执、验证过期拒绝和确认旧画面。人工等待未单独观测 |
| `f5ToReplyNs` | 发出 F5 至驱动收到含设备提交、读回和显示回执的帧。提交序号用于关联帧 |
| `f5ToScreenNs`、`returnToScreenNs`、`startToScreenNs` | 分别从 F5、调用返回、调用开始计至客户区采样。终点取桌面像素复制并同步后的 `observedNs`，排除 PPM 写盘 |

星潮在重载后的逻辑半秒核对三架飞船的放置、位移和驾驶舱像素平移。星港在重载帧核对中文地面按钮左右边界、绘制和命中区，后续实际点击与升空另验。两作都逐字节比较设备投影和客户区。终点是按此判据确认画面的采样时刻。逻辑步长另记为 `logicalElapsedNs`。物理屏幕显示时刻与人工反应均未测。这是 TASK-012-08 的回归工具，单轮两次采样不能给出性能分布或签收 PLROUND-03。

## CPU 自检

~~~powershell
python -I -B -S -X utf8 -m unittest discover -s tests/play/flow/reload -p 'test_*.py' -v
~~~

[独立判据](reload_case.py)的[负例](test_reload.py)检查错对象、总位移相同却改错船、画面命令与命中分离、跨应用凭据、未批准的扩大修改及其他输入错误。它们不启动窗口。
