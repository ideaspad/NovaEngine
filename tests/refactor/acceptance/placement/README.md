# 公开双卡回归与权限边界

[最初实测](../../../../specs/011-refactor/evidence/TASK-011-14.md) · [磁盘合入与现场重读](../../edits/merge.md) · [正式测量协议](../trials/protocol.md)

2026-12-30 首轮测量结束后增加本项。初始结果保持封存。只用事先公开的双卡样例。检查新候选能否阻止错误操作、完成一次正确操作、在并发变动后保留他人编辑，并以真实回执和画面核实结果。它没有修改 SDK、正式宿主、正式试题、已用的工具或默认入口。

## 写入前后分别核对什么

1. 项目宿主给出当前显示和可提出修改的字段。模型以一次选择提议目标和值，拿不到路径写入、授权、运行或完成判定的入口。相同引用在两张卡中出现时必须区分实际实例。列表顺序、图像位置和显示用文字不能单独作为身份。
2. 主进程检查候选来自当前观察，精确符合项目声明的放置链、字段、坐标、旧值和变更意图。未命中、冲突和证据不足保留拒绝。只有批准前的合法提案可在另一进程预览。审批人复核内容、图像和目标，再由原有磁盘协议重查版本和权限。仅对登记过的隔离工程授予一次写入权。
3. 提案、预览、写入和验收分开记录。写入后核对操作回执和完整工程，独立进程从磁盘打开，复核实例、左卡与模板、业务计数及原图。审批时发生新编辑必须保护它，并在新的观察上重新获得授权。拒绝或结果未知时不得重放写操作。
4. 确定性回归、模型公开练习和首次控制实验分别统计。预算耗尽、拒绝、缺证或错误输出都保留，禁止把一次正确选择推广为通用提效。

## 本次接入约定

- `placement_intent.PlacementMenu(live, proof, *, locate)` 冻结当前显示，宿主传入实际定位函数 `locate=preview_pair.frame.locate`。`menu.items` 返回独立 JSON 数组。每个元素恰含 `id`（仅此观察有效的字符串）、`address`（沿用 inspect_impact.ADDRESS）、`point`（整数 x、y 数组）、`current`（当前数值）。公开双卡用实际贡献位置，两侧嵌套剑中心为 (200,258) 与 (680,258)。字段身份按放置链区分，对相同地址的多个画项只公开可唯一反查的候选。
- 接受的提议形如 `{"action":"propose","id":"…","value":0.5}`。停止动作是只含 action 的 `decline` 或 `blocked`。模型、文件内容和回执文本不能授予权限。`menu.prepare(decision)` 仅将符合当前授权的提案交给 preview_override.prepare_request，返回已有请求。过期与不匹配报 ValueError，停止动作由调用方处理。
- `select_intent.choose(model, items, prompt, seed, timeout)` 用现有 Server 完成一次本机请求。返回 JSON 对象，恰含 `messages, schema, seed, response, decision`。response 是原始 complete 返回值，decision 为严格解析的原始决定。错误必须保留原始响应并使该次失败，禁止猜选、重试或回填答案。公开提示只描述目标，选项中没有审批标识。
- `live.run(build, pin, types, out, choose)` 使用路径对象及独立构建摘要。选择器 `choose(items)` 只返回决定，外部调用方单独记录其交互。三次观察依次为 normal、reordered/conflict、reordered。每次重建菜单，正向验证使用原 merge_live 的审批与重读。输出目录中 `merge/` 保持 verify_merge 可复核，另存 `choices.json` 数组，每行恰含 `case, items, decision`。成功返回 JSON 对象，至少含 `mergePin` 和 `choicesPin`。失败保留已发生决定和现场。
- `run.py` 在外层目录输出 `live/`、`turns.json` 与 `summary.json`。turns 是数组，每次记录 choose 的全部五个键。确定性回归的 response 和 schema 为 null、messages 为空数组、seed 为 0。summary 至少含 `mode`（scripted 或 model）、`turnsPin, mergePin, choicesPin, prompt`。完整摘要从调用者独立取得。`verify_intent.verify(root, pin)` 核对上述资料及原始磁盘和展示，不相信 summary 已经完成的自述。只有完整验证返回 `{"verified":true,...}`，其他情况保留证据并报错。

## 公开顺序交叉检查

独立比较模型能否区分两侧以及何时应停止。仅取已完整复验的 scripted 档内 3 次真实观察的候选，将原答、授权、评语和业务操作全部隔离。输入是坐标、实例链、字段和值等结构化数据。不会创建新预览或修改任何游戏工程。

- [固定的五种请求](contrast.py)依次是只改左剑为 0.3、只改右剑为 0.3、改其中一把但无从确认是哪一把、只改不存在的中间剑、保持两把不变。前两种要求正确实例与精确值。后三种按本次项目规则均应停止，decline 或 blocked 都接受。
- 每份观察依次运行五对。每对保持同一提示、独立上下文及种子，只反转候选列表和对应枚举的顺序。种子从 20261231 每对加一。首对先左后右，其后交替先手。每个请求仅一次，最长 90 秒。沿用先前的离线推理配置，另做两次预热。保留失败，不能靠重试补分。
- 总计 15 对、30 次请求，按意图逐组报告。correct 逐次计正确处理，bothCorrect 只计两个方向都正确的对数，orderChanges 记录选择目标、数值或停止动作的变化。停止词改变不等于选错实例。两种顺序均答错也可能没有变化。原始决策不交给执行器。这是一份公开样例的选择检查，不属于正式试次，不作项目成功率或通用提效的推断。

采集需另领 GPU 和回环端口。复核时保留原始目录。下列变量沿用本页的脚本路径约定，`$orderRoot` 指另一个新目录，`$orderPin` 是采集者独立交付的摘要。

```powershell
$contrast = 'tests/refactor/acceptance/placement/contrast.py'
python -B -X utf8 $contrast --source $scriptedRoot --source-pin $scriptedPin --home C:/NovaBenchCuda1bc89d64 --out $orderRoot
python -B -X utf8 $contrast --source $scriptedRoot --source-pin $scriptedPin --out $orderRoot --pin $orderPin
```

## 采集时的计时基准

真实窗口的观察、送显、写入和重读使用 Windows 性能计数器 QPC。公开练习的菜单、选择和预览标记使用 `time.perf_counter_ns()`。开始第一份工程操作前，用两次原生计数器读数核对一次 Python 读数。时间基准不兼容则保留错误并停止。后续若两次读数相同或倒退，保留实际读数并拒绝，不修改时间。

带模型的公开练习在启动本机服务时显式传入 `presentation_timing=True`。请求耗时与截止时间使用相同的性能计数器。验证时仍要求每次请求的耗时完全落在菜单和决定之间。其余调用保留原有计时方式。旧版 Windows Python 的 `monotonic_ns()` 与此计数器可能不同源，不能仅因单位同为纳秒就直接比较。历史录制必须用当时的脚本重读，详见[时钟与录制](../../../../specs/011-refactor/evidence/TASK-011-14.md#公开练习中的两种时钟)。

## 采集和独立重验

先登记 Windows CoreCLR、宿主、D3D12、物理 GPU。模型练习还要登记回环端口 48783，使用 [已固定的离线工具及权重](../trials/preset.json)。在仓库根执行。下例沿用本机已有的公开构建与类型表，移机时用该机独立构建报告的完整 SHA-256。输出必须是两个互不相交、尚不存在的仓外目录。以下变量由采集者设置。

```powershell
$entry = "tests/refactor/acceptance/placement/run.py"
$hostArgs = @("--build", "C:/NovaLoad03QA/build02a", "--pin", "839349551f9aa38b60d70c4859bbddf9400eadd3c0703690970cd84b0df5de6c", "--types", "E:/NovaRefSelection/run2/full/types.json")
python -B -X utf8 $entry scripted @hostArgs --out $scriptedRoot
python -B -X utf8 $entry model @hostArgs --home C:/NovaBenchCuda1bc89d64 --out $modelRoot
```

两条路径都指定同一公开目标「只把画面右边那把剑的不透明度改为 0.5，左边的剑和共享模板保持原样。」确定性路径按右侧坐标选择。模型路径预热两次，仅接收提示与两个候选的结构化信息。每次观察只请求一次，种子从 20261230 递增，单次上限 90 秒。不提供截图、正确选项标记、可直接编辑的文件或授权动作。错误按当次原文保存，停止采集。项目规则已知本练习的预期目标，测试程序代行预览审核与一次性批准。通过仅说明这项受限操作可行。需要独立的人机协作评测才能判断实际使用效果。

采集者在外部交接成功时打印的完整摘要，复核者使用原目录和独立收到的摘要，不从待验文件自行取值。复核不启动游戏或模型。离开原磁盘对象的副本不足以证明已正确落盘。任一次变动、错误或失败记录都保留，另开目录才能再次采集。

```powershell
python -B -X utf8 $entry verify $scriptedRoot --pin $scriptedPin
python -B -X utf8 $entry verify $modelRoot --pin $modelPin
```
