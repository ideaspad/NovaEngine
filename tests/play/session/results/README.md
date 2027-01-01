# PLTRACE-03 追踪正式游戏 A 的业务结果

[验收契约](../../../../specs/012-game/contracts/session.md) · [预先冻结的操作卡](../../flow/oracle/README.md) · [窗口采集](../../flow/driver/README.md) · [正式档查询与只读复核](../application/README.md)

这套验收分开做三件事。[采集器](recordings.py)对签发的开发档 A 切实输入按下和释放，保存会话、账本、设备读回和客户区像素。[独立核验](proofs.py)核对磁盘账本以及实际看见的星光、文字、舷窗和轨迹。[只读查询](traces.py)让安装版 Agent 查询原操作，保留原始请求、剪辑和响应。游戏自行报告成功只说明受理，缺少独立依据时要返回证据不足。

## 本机取证

从仓库根执行，使用 Python 3.11+。先按操作卡说明在仓外生成 `expected.json`。从独立交接取得 `$toolPin`、`$fallPin`、`$portPin`，分别对应安装工具的 `agent-sdk.json` 和两款开发档的 `business/manifest.json`。两款游戏应来自同一 SDK。安装到可读取每个文件 USN 的本地卷，`$fall`、`$port` 指向含各自入口程序的目录，`$agent` 指向含 `nova_agent.py` 的目录。`$evidence` 选仓外工作目录。采集需要交接好的 Windows x64 D3D12 桌面，四次开窗串行执行。

~~~powershell
$test = 'tests/play/session/results'
$common = @(
    '--agent', $agent, '--install-pin', $toolPin,
    '--starfall', $fall, '--fall-manifest-pin', $fallPin,
    '--starport', $port, '--port-manifest-pin', $portPin,
    '--oracle', $expected
)
$run = Join-Path $evidence 'capture'
python -I -B -S -X utf8 "$test/run.py" @common --out $run
~~~

`--case fall` 单独运行星潮，`--case port` 单独运行星港。可以省略另一款的路径和清单摘要。每次 `--out` 都用新的仓外目录。启动前后分别确认安装来源，缺签发摘要、文件身份不可用、不同 SDK 或源更改时停止。玩家档没有这些开发控制入口。

| 录制 | 实际操作 | 独立复核 |
| --- | --- | --- |
| badge | 从机库起飞，按 LRLRLRRL 换道，25 秒内收 6 颗，胜利后实点一次领取。断开并丢弃读回，重连查原序号，同一帧补图，再查缓存 | 八个交会点、三份落盘原件和单一请求。星光的 12 个绘制标识与客户区像素均要匹配。计时起点为领取产生星光的帧，125、250、375 毫秒时可见，501 毫秒时消失。补图逐像素等同于实际显示，首次失败继续保留 |
| port | 1080 × 1800 视口中切中文、升空、空中切英文、下降 400 毫秒后切回中文、落稳即再次起飞 | 22 个采样点匹配语言贴图、火箭舷窗、绘制位置和喷焰。下降末段扣除浮动后仍高出 1.68192 像素，再推进 100 毫秒才落地。单凭刚按下降时变动的文案不能断定落地 |
| limits | 393 × 853 视口按住起飞，F5 换代后释放。再完整点击并丢一次语言切换读回。走下一步再补图，继续发出 32 个不同的有效操作 | 确认原按压命中，游戏明确拒绝且没有起飞。新按压恢复起飞。跨帧首次补图过期，第 31 次新操作后旧序号仍可查，第 32 次后被覆盖。之后新请求依然有效 |
| readonly | 仅授予只读权限，丢弃一次语言切换读回，查原序号再请求补图 | 保留原读回失败及宿主拒绝补图的回执，只读查询不会发起控制或重试游戏动作 |

## 结果解释与回放

`recordings/` 保存开发窗口的输入、原帧、查询、补图和磁盘快照。`recorded.json` 是各原件的相对路径和 SHA-256。星潮按获胜、按下、释放、首次查询、补图、反馈结束、关窗七个时点核对账本和两份客户端记录。若需从磁盘在预览与玩家两套 CPU 拷贝查同一原请求，使用[只读账本复查](../../flow/badge/replay.py)，保留原存档。星港 `trajectory.json` 和 `limits.json` 逐帧记录请求、画面摘要、字形、舷窗、轨迹与粒子。

每次有独立事实的查询都带同一会话、请求、动作前后值、目标、起止帧及 `document64`。该字段保存账本原件或已核验轨迹的逐字节副本。验收器先对未剪录制核验磁盘原件、实际展示和事实含义。星港的落地跨度从下降释放帧延续到实际落稳帧，包含下降中换语的一次完整按压。验收器以原会话身份、该跨度内的完整原帧和独立事实生成外置摘要，随后才制作剪辑。CLI 经 `--witness-pin` 单独接收摘要，归档复核从固定报告的 `queries[name].witnessPin` 读取。用待查剪辑自行生成摘要会失去独立性。没有独立事实的查询保留空值，游戏明确拒绝仍可据原回执判断。

仅在 `fixture-*` 副本中模拟账本未增加、原件丢失、编码错误或摘要冲突。原账本和录制始终保留。用已核验的零余额原件和零到账事实单独出具见证时，能够识别游戏报告成功的误报。若保留真实请求的外置摘要，却把原件和内部摘要一起换成领取前的账本，或把降落剪辑与事实的结束帧同时截到按键释放帧，两者均应返回 `insufficient / witness_mismatch`。保留到账事实但省略外置摘要应返回 `insufficient / witness_pin_required`。

`report.json` 保留每条查询的会话、序号、命令、判定以及原请求、剪辑、响应、外置见证的摘要。全量预期 28 条查询，10 条确认、2 条已证未发生、16 条缺证。查询数包含同次操作的不同阶段和反例。星潮两条确认来自同一次到账，星港一次真实拒绝与星潮一次刻意构造的误报分别列账。任何查询都不应触发重发。

~~~powershell
python -I -B -S -X utf8 "$test/test_results.py" -v
python -I -B -S -X utf8 "$test/run.py" @common --verify $run --pin $reportPin --out (Join-Path $evidence 'verified')
~~~

`$reportPin` 使用原取证交接的 `report.json` 摘要。本机 `--verify` 保留安装位置和源文件身份，检查每条请求、剪辑、响应和证据原文，再只读重算，要求整份报告相同。如窗口已全部关闭并写出 `recorded.json`，后续核验中断，可使用 `--recheck $run --pin $recordedPin` 从原始录制重算。复核这次重算报告时，给 `--verify` 另传 `--recordings (Join-Path $run 'recordings')` 指向原件。两种模式均不打开游戏。缺失的帧不会自动生成。只有搬移后的档案时，可用[历史剪辑复算](../application/review.py)核验归档查询。历史复算不授予当前控制权，也不代表异机运行验收。
