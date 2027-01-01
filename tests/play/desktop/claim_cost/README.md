# 星潮 Windows 玩家领取和起飞的逐帧复核

本工具仅读取已结束的 [soak](../soak/README.md) 星潮玩家 A 或 B 记录。先用原 `replay`
校验报告、全量文件摘要、进程、选择与健康回执、原始像素及监测数据，再把首局发射和领取
两对按下、释放事件与 [v2 详细帧](../performance/README.md) 及
[PresentMon 原始记录](../display_timing/README.md) 对齐。正式包没有帧探针时仅报告外侧数据。
不会启动游戏、申请前台或重新采样。

## 执行

在项目根使用 Python 3.11+。示例复算已有的 91 版 B 诊断，换轮次时使用对应的实测目录和
独立取得的 `report.json` SHA-256。输出须为仓外且不在输入树下的新文件。

~~~powershell
$cards = 'E:/NovaS4-1dc/Delivery/Nova-Desktop-A/cards'
$folder = 'E:/Nova92/warm91'
$reportPin = '736a68b2c490f2351714d97fabf5319cce2527957e8f874b5d55ec6e809dba57'
python -I -B -S -X utf8 tests/play/desktop/claim_cost/check.py `
    --source $folder --pin $reportPin --oracle $cards --out E:/Nova92-claim/replay91.json
python -I -B -S -X utf8 tests/play/desktop/claim_cost/test_cost.py -v
~~~

终端列出释放后 750 ms 内相交帧中最慢的一帧、呈现统计和截图取样偏移。JSON 另保存
300 ms 统计及从按下到截图的完整时间线。下标从 0 开始，CSV 不含表头。

| 数据 | 解释 |
| --- | --- |
| `boot` | 从请求启动到 ready，以及诊断档从 Main、装载、创建业务、启动、建窗到首帧。首帧完成序号与健康回执一致。首帧 `PresentedToEnd` 包含首次确认。 |
| `launch`、`claim` | 分别对应 `r1-8-start` 和 `claim`。零点为该次释放的 SendMessage 返回，`down`、`up` 各自保留发送区间，以及宿主实际接收边沿的帧。负偏移表示事情发生在返回前。 |
| `after300ms`、`after750ms` | 取与窗口有重叠的完整帧，跨界慢帧不裁短。帧工作量为 Start 到 End，`phasePeaks` 各列的峰值可能出现在不同帧。计数器差值从首个相交帧开始到最后一个相交帧结束，含帧间等待。 |
| `pressToObservation.frames.timeline` | 逐帧列出完整工作时间、阶段、GC、分配和相交的呈现调用。Start 到 Update 含输入准备，Update 到 Submit 含游戏更新，Submit 到 Draw 含原生提交、重试及等待，Draw 到 Surface 含窗口处理。原生阶段总时长无法单独分离 GPU 或 I/O 等待。 |
| `presentation`、`presents` | 调用按 QPC 起点落入窗口计数，逐帧仅关联 Submit 到 Draw 内的实际调用，不就近补齐。丢弃的调用没有显示时间。相邻间距保留跨界长停顿，`covered` 表示样本覆盖两端。系统显示时间不能证明该帧出现了哪种按钮。 |

**可见性限制**　[首局脚本](../soak_fall/workload.py)在起飞约 1.2 s 后采集战斗界面，领取约
1.5 s 后采集 OWNED。`observationOffsetNs` 为实际截图观测时间相对释放返回的偏移。
`firstBattleFrameNs`、`firstOwnedNs`、`ownedWithin750ms` 和 `durableWriteNs` 均留空。
热档起初已经 OWNED 的情况单列 `alreadyOwned`。领取或拒绝在 750 ms 内首次可见仍须用
[实窗连续取样](../fall_pack/battle.py)核对。慢盘另看[带刷盘时钟的 CPU 回归](../badge_async/README.md)。
不同进程的两份结果不得拼成一个领取耗时。
