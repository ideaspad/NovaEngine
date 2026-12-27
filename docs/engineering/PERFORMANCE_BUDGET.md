# 核心引擎性能回归与完整游戏预算

[验证标准 §4](../roadmap.md) 定义 D1 研究目标，对应 [NFR-01、02](../architecture/NFR.md)。下列规程用于 PRD-007 成本评审。产品发行阈值另行批准。

按 [ADR-0020](../adr/0020-core-scope.md) 与 [ADR-0024](../adr/0024-four-platform-delivery.md)（取代 [ADR-0021](../adr/0021-drop-native-windows.md)），**Windows、Android、iOS、Web（桌面与移动浏览器同一 Web 制品分测）** 四个正式交付与开发验证目标均须分别立基线并独立留证（原小游戏数据及历史已清理前的旧桌面数据保留作历史对照；当前自动化性能门禁已落地 14 项 WASM 指标，Windows/Android/iOS 原生性能基线随对应平台重建与导出落地单列）。按[核心计划](../../specs/009-industrial/plan.md)先核对模块成本，缺少外部正式制品时不填整局成绩。

## 先冻结输入，再定位成本

按 [ADR-0022](../adr/0022-showcase-regression.md) 使用现存核心测试。每次对照保留基线版和候选版的源码摘要、依赖锁、编译与链接参数、工具版本、测试输入哈希、种子、缓存状态及原始输出。固定宿主和设备，独占测量资源，同条件先复跑基线版再跑候选版。改动测试输入时，保留原输入的结果，另列新输入下两版的表现。先核对输出和工作量，再比较耗时，少做工作、丢失状态或画面变化都要先查明原因。

按[测试指南](TESTING.md)运行对应脚本，输出到不同的仓外目录。下表的专项分别核对功能、成本和恢复，只有[固定基线](../../ci/perf_baseline.json)列出的指标参与自动性能判定。

| 主项及现有入口 | 固定输入 | 核对方法与可支持的结论 |
| --- | --- | --- |
| BUD-01 [wasm_budget_2d](../../tests/wasm_budget_2d/verify.py) | 默认优化档的 Nano AOT 与 `.nvprog` 恢复档，使用相同规则起点、固定步、中文 UI 和 VFX | 先比世界校验值与像素回读，单列动态档规则切换。按 `sizes` 和 `linkerMaps` 追查必需文件、脚本库和符号增量。只测核心组合的包体与正确性，完整制品的冷启另测。 |
| BUD-02 [CHECK-02](../../tests/check02_asset_evict/verify.py) | 资源暂存、同步完成、并发换代及固定 LRU 驱逐序列 | 核对重复运行摘要与消毒档一致性。先看暂存超调和无谓分配，再看扫描量和驱逐耗时。门禁取 Node 下 `runs.wasm.metrics`，保留所有重复样本，消毒档耗时另列。 |
| BUD-02 [CHECK-03](../../tests/check03_bundle_peak/verify.py) 与[内存归因](../../tests/bud02_memory_attribution/verify.py) | 固定双包内容、载入与退役顺序、失败点 | 以空场景、旧包、双包并存、旧包退役、退出为观测点，核对失败回退和释放。按同一时刻汇总互斥的 CPU 域，另列暂存、WASM 容量、JS 堆、RHI 追踪量及未知项。不得叠加各域独立峰值，或把已包含在堆中的分配再计入进程总量。 |
| BUD-03 [RHI 命令测试](../../engine/rendering/rhi/tests/test_commands.cpp) 与 [CHECK-01](../../tests/check01_batcher_gpu/verify.py) | 固定附件、管线和复制命令序列，分别注入用途表与引用表扩容失败。WebGL2 另用固定画序、绑定、裁剪及上下文恢复输入 | 在 WASM `nova_rhi_tests` 核对失败时命令流不前进、重试后记录完整。CHECK-01 对照 `report.json` 的 `webgl2.drawSummary`、像素探针及恢复前后图像。两项可查错录、断批和恢复，不能给出实际显示间隔。 |
| SUST-02 [CHECK-04](../../tests/check04_job_gameplay/verify.py) 与[生命周期压测](../../tests/soak_2d_lifecycle/verify.py) | 固定步输入、任务取消与排空次序，锁定 `--seed`、`--s1-ticks`、`--s2-rounds` | 先查轨迹摘要、归还计数和半提交，再比同一重启阶段的活跃字节与资源计数。分别记录预热增长、复用平台期及退出残留。无头长跑不能推断移动设备温升和尾帧。 |

对照[交接记录](../HANDOFF.md)中的上传分块、命令编码与合批复用修复，分开看首次分配、扩容、稳定复用和设备恢复。核对等量输入下的断批原因、绑定切换、上传字节、堆分配和等待。历史零分配只覆盖当时的稳态负载。缺少分配计数或同负载复测时，标为未测。Android Vulkan 的分块上传证据仅归到该后端。

## 完整游戏怎样验收

每行绑定游戏、设备、宿主版本、脚本档、构建选项和全部制品 SHA-256。先用固定输入核对玩法指纹、中文交互、画面和实际绘制量，再测同一导出包。空场景保留相同服务初始化。微型壳和各独立工程分别出表。自带工程已退役，缺少游戏制品时整局指标标为未测。`runtime-2d` 的 `nano-aot` 与 `interpreter` 脚本档各自判定。

验收前登记设备、浏览器及版本、GPU、分辨率、DPR、刷新率、供电、负载和种子。以相同测试输入分别运行桌面与移动档，保留各自样本。未经批准的指标仅报告实测值与相对变化。不得因旧目标不再适用而自动判通过。

| 指标 | Web 实测方法 |
| --- | --- |
| WASM 与首屏 | 固定 Brotli 版本、quality 11、lgwin 22，逐文件汇总所有必需 WASM。另列 HTML、胶水、规则、资产、首屏实际传输量和延迟加载内容。 |
| 本地冷启动 | 文件已在本地、无存活实例。从开始导航到首次输入产生正确可见反馈，记录 20 次独立启动。分列编译缓存空与命中，保留最慢次和失败样本。首访下载另测。 |
| 驻留增量 | 在同一浏览器会话中取加载前基线。分别测空场景稳定 30 秒、完整游戏载入至重开、换包和上下文恢复峰值。进程驻留、WASM 堆容量、GPU 估计分列，无法归因记为 `Unavailable`。 |
| E07 | 固定 UI 和绘制负载，关闭动态减量。分别测呈现间隔、输入到提交的 CPU 耗时、积压和跳帧。回调间隔、提交与 GPU 回读不能替代实际呈现时间戳。 |

建议独立跑三轮，每轮预热 30 秒、采样 120 秒，另做至少 30 分钟长稳。报 P50/P95/P99、最大值、热降频和温升。

LIB 按运行实例及代次、输入序号、应用帧号和实际提交序号关联，内容换版时另记目录及挂载代次。旧夹具或自带模拟的项目再记固定步号。以这些身份关联脚本执行、排队、渲染准备、命令提交、GPU 查询及实际呈现。保留各时间源与时钟域，跨域无法对齐时分别报告。墙钟含等待，不能直接记为脚本 CPU 成本。浏览器回调只能说明调度，GPU 查询只能说明覆盖区间的执行耗时。实际呈现记录须能追溯至目标显示链路，缺戳保留缺口和有效样本数，不能跨缺口补帧或据此宣称帧率达标。

## 模块预算怎样拦截回归

[桌面基线](../../ci/perf_baseline.json) 的 WebGL2 验证使用 Windows x64、RTX 2070、Chrome 158，资产驱逐在 Node 下运行。按[本地验证指南](../../ci/README.md)运行。PR 自检只验判定逻辑，Nightly 和 Release 层级须另用 `--require-all-suites` 核对两组实测文件，共 14 项指标。终审清单或性能单测不能代替同版 14/14 实测。

在引擎根目录按[测试指南](TESTING.md)准备工具链后运行以下 PowerShell 命令。任一采样失败均保留该批日志，禁止用上一批摘要补齐。BUD-04 将门禁报告、两份原始摘要和同条件对照记录一起复核。

```powershell
$run = Join-Path $env:TEMP ("nova-perf-" + [guid]::NewGuid())
python -B tests/wasm_budget_2d/verify.py --output "$run/wasm-budget"
if ($LASTEXITCODE) { throw "wasm_budget_2d failed" }
python -B tests/check02_asset_evict/verify.py --output "$run/check02"
if ($LASTEXITCODE) { throw "CHECK-02 failed" }
python -B ci/perf_regression_gate.py --baseline ci/perf_baseline.json `
  --wasm-budget "$run/wasm-budget/summary.json" --check02 "$run/check02/summary.json" `
  --require-all-suites --report-json "$run/gate.json" --report-md "$run/gate.md"
if ($LASTEXITCODE) { throw "Performance gate failed" }
```

| 专项 | 关键约束 |
| --- | --- |
| wasm_budget_2d | AOT 和动态恢复档各自的 WASM、首包均 ≤ 1,200,000 B，增长 ≤ 10%，禁用的编译器符号为零。首包上限为专项额外约束。 |
| CHECK-02 | WASM 驱逐 4,096 项只扫一轮，扫描 ≤ 4,096 次，超调、无谓分配、泄漏均为零。P50 ≤ 10 ms 且增长 ≤ 50%。 |

[判定脚本](../../ci/perf_regression_gate.py) 同时检查硬限和回归限。设有最小绝对余量时，允许增量取该值与基线乘容忍比例的较大值。缺必测项或非有限值均失败。其余模块按空壳、单模块、完整组合逐档记录包体、耗时和内存差量，避免叠加重叠成本。换设备、工具链或工作负载须另建基线，保留旧样本、失败输入、同条件重测和复核决定。

## 历史结果的适用范围

旧 D1 研究档以必需 WASM ≤ 1,200,000 B、20 次本地冷启每次 < 1,500 ms、空场景与原整局样例的驻留增量分别 < 40,000,000 B、< 220,000,000 B 为参考。原 E07 微信 20K、Native 50K 目标为每轮平均实际呈现 ≥ 60 fps，超过 16.67 ms 和 33.33 ms 的间隔占比候选上限分别为 5% 和 0.1%，输入至最后提交的专项 CPU 每帧 < 8 ms。历史主测候选 Redmi Note 12 Turbo 8 GB、720×1280、60 Hz 与当时的脚本档和宿主绑定。专项门禁仍按各自配置执行，调整时须另立基线并保留原始失败。

[C41 微型壳](../../probes/cost/evidence.md) 的 WASM 为 800,885 B，桌面 Chrome 仅 16/20 次冷启动达线。[旧二维专项](../../tests/wasm_budget_2d/evidence.md) 含已移出的存档。已退役的第二款游戏包复算为 2,003,115 B，超出研究目标 803,115 B，见[工业化审计](AUDIT_20261216.md)。这些数字只适用于各自原包。新版 Web Nano 须按新制品摘要独立复测，移动浏览器真机单列。
