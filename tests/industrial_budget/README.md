# 工业化预算离线分析

用于 [TASK-009-04](../../specs/009-industrial/work.md) 的 FR-009-04、TEST-009-04。按[路线图 §4.1.1](../../docs/roadmap.md)复算已有样本，定位缺测、超限和不可比较的数据。**BUD-01 至 BUD-04 均为 Planned**。正式重测仍需 TASK-009-02、03 的同版制品和目标设备，BUD-04 还依赖前三项结果。

## 从仓库根目录运行

使用 Python 3.11+。十种 JSON 分析只用标准库。`site` 另需 Brotli，可用 `python -m pip install Brotli` 安装。复测应固定与原测相同的版本。

```powershell
python -B tests/industrial_budget/verify.py --help
python -B -m unittest discover -s tests/industrial_budget -p "test_*.py"
```

命令格式为 `python -B tests/industrial_budget/verify.py <分析名> <输入路径>`。例如用人工构造的单帧检查 CPU 等待区间去重。

```powershell
$sample = Join-Path $env:TEMP 'nova-budget-cpu-example.json'
'{"frames":[{"input_ms":10,"submit_ms":20,"waits":[{"start_ms":12,"end_ms":15},{"start_ms":14,"end_ms":16}]}]}' | Set-Content -Encoding UTF8 $sample
python -B tests/industrial_budget/verify.py cpu $sample
$LASTEXITCODE
```

两段等待合计覆盖 4 ms，故 `times_ms` 为 `[6]`，退出码为 0。把提交时间改成 22 ms 后净耗时恰为 8 ms，退出码为 1。

| 退出码 | 判读 |
|---|---|
| 0 | 分析完成且 `result.passed=true`。无硬阈值的项目只表示输入自洽 |
| 1 | 分析完成但未达标。保留标准输出中的 JSON 和原样本 |
| 2 | 参数、依赖、文件或样本无效。检查标准错误，缺测不可填零 |

正常报告含 `scope=offline_diagnostic`、`analysis` 和 `result`。JSON 模式附 `result.input_sha256`，摘要针对原文件字节。原始样本、设备、构建、负载、采样方法及失败记录需一并归档。

## JSON 输入与判据

每次传入一个 UTF-8 JSON 对象，允许 BOM，禁止重复键。下表数组均非空，明确允许为空的除外。时间为非负有限毫秒数，字节与计数为非负整数，标识为非空且不全为空白的字符串，布尔值用 `true` 或 `false`。百分位按最近秩计算。

### BUD-01 包体与启动

- `package` 接收不重复的文件名数组 `required_wasm` 和 `files`。每项含唯一 `name`、逐文件压缩后的正数 `br_bytes`、布尔 `first_screen`。所有 WASM 须与清单一一对应。输出 `wasm_bytes`、`first_bytes`、`total_bytes`，仅按全部必需 WASM 合计 ≤ 1,200,000 B 判断。
- `startup` 接收恰好 20 条 `runs`。每条含唯一 `id`、`cache`（`cold` 或 `warm`）、`host_ms ≤ input_ms ≤ visible_ms`、布尔 `correct`，且 `local` 和 `fresh` 均须为真。每次宿主进入至首个正确可见反馈均须 < 1,500 ms。输出按序的 `times_ms`、两段耗时、首个最慢记录 `worst_id` 与 `worst_ms`、分缓存统计 `by_cache`。

### BUD-02 驻留与归因

两种输入均含 `samples`，每项的 `t_ms` 严格递增。

- `resident` 另需加载引擎前的 `baseline_bytes`。样本含 `resident_bytes` 与 `phase`。至少一段连续 `empty` 跨度 ≥ 30,000 ms，至少一条 `game`。各阶段驻留减基线后取最大值，可为负。输出 `empty_peak_bytes`、`game_peak_bytes` 及对应首次峰值时间，分别须 < 40,000,000 B、< 220,000,000 B。
- `domains` 每项含 `total_bytes` 及互斥的 `cpu_bytes`、`gpu_bytes`、`third_party_bytes`、`staging_bytes`，四域和不得超过同期总量。输出首次总峰 `peak_bytes`、`peak_time_ms`、该时刻的 `unattributed_bytes` 和各域独立峰值 `domain_peaks_bytes`。各域峰值不能跨时刻相加。

### BUD-03 帧与输入

- `present` 要求 `source` 为 `present`，`timestamps_ms` 至少含两个严格递增的实际呈现时间。按间隔数除以总秒数计算 `fps`，要求 ≥ 60。另报间隔 P50、P95、P99，以及严格超过 16.67 和 33.33 ms 的比例。两项候选线分别为 ≤ 5% 和 ≤ 0.1%，独立报告。浏览器回调间隔不能代替呈现时间。
- `cpu` 的 `frames` 每项含同线程 `input_ms`、`submit_ms` 和 `waits`（可为空数组）。每段 `start_ms ≤ end_ms` 且在该帧内。扣除等待并集后每帧须 < 8 ms，输出 `times_ms`、`max_ms`、`p95_ms` 与从零开始的 `over_limit_indices`。
- `batches` 的 `frames` 每项覆盖单个非空通道，含 `expected`、`drawn`、`steps_due`、`steps_done`、`draw_calls`、`breaks`、`upload_bytes`、`allocations`。预期数量和绘制调用数为正。断批原因到正整数的映射可为空，和须等于调用数减一。逐帧要求绘制量及步数符合预期，汇总调用、断批、上传和分配。
- `latency` 的 `events` 每项含 `session`、整数 `frame`、`stage`、`t_ms`。同一会话同一帧按 `input → submit → present` 各出现一次，时间非降，帧间可交错。按输入顺序报告总耗时、两段耗时、P95 与最大值。

### BUD-04 同版与回归预检

- `identity` 的 `records` 每条含一致的 `device`、`tier`、`build`、`workload`、64 位十六进制 `artifact_sha256`，另含 `session`、`metric`、`unit`、非负数 `value`。同一会话同一指标不得重复，同指标单位固定。返回会话数与指标数，仅核对声明的一致性。
- `compare` 的 `baseline`、`current` 均含一致的 `device`、`tier`、`workload`、`metric`、`unit` 和各自的非负数 `value`。顶层另给非负 `limit`、`tolerance`。仅适用越小越好的指标。当前值须同时 ≤ 上限及 ≤ 基线 × (1 + 容差)。10% 写作 0.1。输出 `absolute_passed`、`relative_passed` 和相对增量 `ratio`。零基线时比例为 `null`，正值判退化。

## 复算预算站点

仅 `site` 需要 `--baseline`。将 `$site` 设为[体积套件](../wasm_budget_2d/verify.py)生成的站点目录。

```powershell
python -B tests/industrial_budget/verify.py site $site --baseline ci/perf_baseline.json
```

目录内 WASM 清单必须恰为根目录的 `nova_budget_2d_aot.wasm` 和 `nova_budget_2d_nvprog.wasm`。每档首屏另计同名 JS、`host_runtime.js`、`host.html`，Tier B 再计 `A.nvprog`。逐文件 Brotli 压缩，quality 11、lgwin 22。报告包含原文件和基线摘要、压缩器版本、两档首屏清单与四项绝对及相对比较结果。

[交接中的 E 旧快照](../../docs/HANDOFF.md)按上述口径用 Brotli 1.2.1 复算，**未通过**。

| 档位 | WASM 压缩字节 | 首屏压缩字节 | 相对基线 +10% |
|---|---:|---:|---|
| Tier A | 389,247 | 415,874 | 两项超限 |
| Tier B | 900,142 | 972,402 | 两项通过 |

四项均低于当时的硬上限。复算只覆盖该快照的文件体积，不执行游戏，也不能证明最新工作区、设备性能或完整 Gate A 达标。本工具不更改[性能基线](../../ci/perf_baseline.json)及产品放行状态。

## WebGL2 关停诊断

[独立驱动](probe_shutdown.py)从原始浏览器验收脚本生成五种变体。只写入仓外新目录或空目录，检测到插入点漂移就停止。默认使用仓内原始驱动，也可用 `--driver` 指定与站点同版的原件。

```powershell
python -B tests/industrial_budget/probe_shutdown.py --prepare-only --output <仓外生成目录>
python -B tests/industrial_budget/probe_shutdown.py --site <可信站点目录> --chrome <Chrome可执行文件> --output <另一仓外新目录>
```

五种变体中，`original` 保留同步绘制对照，`raf` 使用动画帧调度。当前驱动原生按动画帧绘制，生成的同步对照也保留 C10 预热提交检查。`startup` 在首次绘制前关闭，`first` 在首次绘制后、回读前关闭，`delayed` 在末次绘制后等待 500 毫秒关闭。后三种均按动画帧绘制，提前关闭的路径除外。旧版五处同步绘制的驱动仍可通过 `--driver` 复查。

执行前按协作规程预约设备和端口，准备 Node 和 Chrome。输出的 `summary.json` 区分主动提前关闭、驱动断言和工具错误。退出码 0 表示生成成功或诊断干净，1 表示断言失败或有残留，2 表示工具或输入错误。使用 SwiftShader 软件渲染，不能替代硬件门禁。

E 快照双档的连续绘制均触发三槽在途。按动画帧调度可以到达关闭检查。无绘制时剩余资源为 0，首帧后为 1，按动画帧运行并延迟 500 毫秒关闭仍为 1。具体类型尚待分项采样。
