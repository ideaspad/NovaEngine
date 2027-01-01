# PLTRACE-03 输入与业务后果的前置实验

[开发会话契约](../../../../specs/012-game/contracts/session.md)要求能区分输入、业务变化和反馈。本目录离线检查协议和两款工程的绑定，不启动游戏，不向设备发送输入。**本实验不能签收开发档 A 的实玩、徽章到账或再次升空。**

## 复跑

在仓库根用 Python 3.11+ 执行。第一条只需要源码。第二条经 [nova_agent.py](../../../../tools/qa_cli/nova_agent.py) 查询真实已安装工作区的隔离副本。`$sessions` 下各有 `Starfall/` 与 `Starport/`，每个目录保留配套的 `client/`、`project/` 和 `session.json`。Windows 绑定复验使用支持 USN 的本地 NTFS 卷。`$out` 是仓库和输入目录以外的全新目录。

```powershell
python -I -B -S -X utf8 -m unittest discover -s tests/play/session/outcome -p "test_*.py"
python -I -B -S -X utf8 tests/play/session/outcome/run.py --sessions "$sessions" --out "$out"
```

- 安装版 CLI 可在第二条命令追加 `--cli "$agentSDK/nova_agent.py" --install-pin "$agentPin"`，两个工作区须匹配这份安装。
- 只在同版 S2 会话复验时追加 `--windows "$s2Windows"`。该目录包含两款的验收汇总、`preview-*/capture.json` 和原始 `observed.json`。脚本复核会话、构建、SDK 与采集摘要。星潮检查最后半秒按放置 16、17、18 排列的位移 20、20、40。星港检查 (404, 612) 的按下和释放，以及升空后高度增加。原始文件直接传作 `--events`，不填造缺失的命令历史。两者都应报告 `insufficient / missing_history`。
- 其余每款 9 次查询使用[独立夹具](fixtures.py)构造观察和协议回执。CLI 校验工作区版本、宿主和文件摘要。这只证明给定证据能否支持给定结论。输出 `summary.json` 标注 `syntheticObservations`、`liveBusinessVerified` 和逐项事件来源，同目录保留请求、证据和诊断。执行前后比较所有工作区文件摘要。

## 查一次操作

```powershell
python -I -B -S -X utf8 tools/qa_cli/nova_agent.py trace --project "$sessions/Starfall/project" `
    --observation "$out/Starfall/confirmed-observation.json" --request "$out/Starfall/confirmed-request.json" `
    --events "$out/Starfall/confirmed-events.json"
```

[只读判定器](../../../../tools/qa_cli/agent_outcome.py)接收一个视口、一个命令和一个原序号。`request` 必填 `viewport`、`command`、`seq`，可收紧 `maxBytes` 和 `maxEvents`。事件包默认最多 8 MiB、128 条，条数上限 1,024。条数包含传输记录及每份回执内的事件和事实，字节数按紧凑 UTF-8 JSON 计算，CLI 另限原文件大小。

1. `nova.outcome.events.v1` 的 `rows` 按采集次序存放[协议 2](../../../../engine/bridges/dev_session/CommandHistory.cs)原回执或 `{"event":"disconnect"}`、`{"event":"timeout"}`。记录 `latestSeq`、`faulted`、`supportsCapture`。命令和原状态、原帧须保持一致。历史保留 32 条，断线和超时只能查询同会话原序号，不能据此重发业务命令。
2. 项目将只读 `state.outcome` 和原回执一起冻结。它包含 SDK 与源版本、原序号、命令、视口名称和编号。按下、释放按各自原帧的 `frame`、`submission`、`present` 复核命中。观察还要携带窗口的 `surfaceGeneration` 和可交互绘制项的 `controlGeneration`。两次输入须属于同一捕获、World、装入实例和对象代次。
3. 项目事件 `events` 依次关联按下、释放、动作、决策、业务请求、结果、反馈。事件号递增，项目时钟不倒退，结果不能晚于请求期限。明确拒绝可止于决策。独立只读事实 `facts` 按请求号、主体、度量名及结果事件号关联，核对前后值、目标和版本。反馈记录或游戏自报成功都不能代替该事实。
4. `stages` 分开报告业务变化、反馈事件、提交、读回与展示。首次补图须有控制权、原读回失败、同一当前帧且会话正常。工具仅报告资格，保留 `original` 和单独的 `supplement`，始终返回 `replay=false`。这里核对读回回执，不检查图片内容。

| `status` | 含义 | CLI 退出码 |
|---|---|---:|
| `occurred` | 证据对上同一动作，业务目标达成且反馈证据齐全 | 0 |
| `not_occurred` | 明确执行前取消、游戏拒绝，或权威事实证实该目标未达成。自报成功但事实不符时为 `false_success` | 0 |
| `insufficient` | 证据缺失、过期、存在冲突或超预算，已证实的分阶段结果仍可查 | 3 |

退出码 0 表示已有明确判定。调用方须读取 `status` 判断业务结果。参数或绑定校验出错另报退出码 2。
