# 验证指南与 Testing & CI

**PLAY 双游戏验证**　从[验证导航](../../tests/README.md)查定位步骤。`python -B -m unittest discover -s tests/library/gameplay -p "test_*.py"` 校验工程与内容，`python -B scripts/board.py --phase PLAY` 查看交接。按[独立 SDK 指南](PLAY_SDK.md)复建、调试、复测故障和交付，或从[仓库开发指南](LIB_GAMEPLAY.md)分步构建两款游戏，用[工程契约](../../specs/012-game/contracts/dual-project.md)核对迁移前后制品，按[首件操作卡](../../specs/012-game/contracts/first-run.md)独立检查安装与断点。结构化工程和编辑工具见[创作开发包](PLAY_AUTHORING.md)，用[窗口对照](../../tests/play/edit/desktop/README.md)复核源变化和发行内容。仓内 CPU 回归、包校验、玩家实测和[逐端结果](../../specs/012-game/contracts/targets.md)分别记录。

**PLAY 场景、UI 和反馈**　按[运行指南](PLAY_RUNTIME.md)复建同版运行库与 Agent，再按[桌面步骤](../../tests/play/view/desktop/README.md)录制或离线复核。把未提交、已在 GPU 呈现但客户区未更新、已显示三种结果分开。[精选回放](../../tests/play/view/reports/README.md)只收录原始样本的子集。开发工具能证明改值与撤销，追踪游戏结果还要核对[独立业务状态](../../specs/012-game/contracts/recovery.md)。

**PLAY 正式工程与业务结果**　按[应用指南](PLAY_APPLICATION.md)和[本机矩阵](../../tests/play/flow/endtoend/README.md)从独立源包交付两款游戏。开发档比对实际提交、采集和独立证据。玩家档只用零参数进程、窗口、用户档和原始画面取证。另做[受限编辑](../../tests/play/flow/reload/README.md)、[业务事实复验](../../tests/play/session/results/README.md)、[错误安装恢复](../../tests/play/desktop/rejection/README.md)和[封存复算](../../tools/cli/verify/seal/README.md)。

**REF 验证入口**　[重构计划](../../specs/011-refactor/plan.md) · [普通工程与局部改动](../../specs/011-refactor/contracts/agent.md) · [免构建预览](../../specs/011-refactor/contracts/preview.md) · [交互与合成](../../specs/011-refactor/contracts/presentation.md) · [冷启动](../../specs/011-refactor/contracts/updates.md)。`python -B scripts/board.py --phase REF` 检查排期。验收记录按 [TASK-011 工作包](../../specs/011-refactor/tasks.md) 独立存放。

**LIB 验证入口**　[公共契约与首批测试向量](../../specs/010-library/contracts/README.md) · [E10–E14](../roadmap.md) · [分端矩阵](../architecture/target/platforms.md)。保留旧固定步、回放、daScript 与 Nano 的输入和历史记录，迁移时另验应用帧、C# 与同代技术恢复。新路径不得以旧解释器通过或生成 Web 模板代验。

**首次接手**　按[首个消费者](../../specs/010-library/contracts/first-consumer.md)从独立构建入口验证库和安装包，两条负例分别破坏版本前缀与实例寿命。新目标、命令和布局随实现验证后加入本页。当前的根 CTest、Runtime2D 进程内回归和旧终审均不包含该消费者。按[子项](../../specs/010-library/work.md)的正常与反例提交同包证据。

**判读旧用例**　同一输入分别运行旧路径和 LIB 时，先声明各自断言。固定步指纹、脚本槽位、失败步重试属于旧实现或明确选择该模型的项目。LIB 看输入是否只交付一次、已进入应用的帧是否恰好收尾、失败的技术候选是否隔离和下一次操作是否有效。保留工程预算、设备分档、渲染参考图和原始失败。

**领域 26** 负责选定回归范围、执行检查、保存证据并分开判定工程质量与产品放行。Diagnostics 采集数据，AI Probe 观察与控制，Packaging 负责构建和导出。职责见[总纲 §4.3](../architecture.md)与[扩展边界](../architecture/EXTENSIONS.md)。

图形整改按[验收矩阵](RENDERING_ACCEPTANCE.md)准备正常帧、离屏、截图、失败恢复及各平台对照。执行顺序和写集见[分包计划](../../specs/rendering-plan.md)，各套件原命令和完整断言仍有效。

[正式游戏运行链复测](#正式游戏运行链复测)保留 TD-014 至 TD-023。[表现系统复审用例](#表现系统复审用例)补充 TD-024 至 TD-030 和重开的反例。按[派工说明](WORK.md#正式游戏运行链派工)并入原套件，保留原有断言和分母。

按 [ADR-0020](../adr/0020-core-scope.md)、[ADR-0024](../adr/0024-four-platform-delivery.md)（取代 [ADR-0021](../adr/0021-drop-native-windows.md)）和 [ADR-0022 退役记录](../adr/0022-showcase-regression.md)，**Windows、Android、iOS、Web（WASM + WebGL2）均为正式游戏交付与开发验证目标**（当前不支持鸿蒙），原 Showcase 专项保持退役。按 [ADR-0039](../adr/0039-repository-layout.md) 随仓维护星潮和星港，通用 SDK 不自动搭载游戏。当前源码含 Windows D3D12、Android GLES3 与 Vulkan、iOS Metal 和 WebGL2 宿主。构建入口见[分端交付](../adr/0024-four-platform-delivery.md)。Windows 上的生成、静态检查和可移植测试不能替代 Xcode、Metal 或 Safari 的实际运行。产品验证按目标平台分别保存制品和实机证据。

## 当前可运行的检查

从 GameEngine 目录执行，依赖 Python 3.11+ 标准库。两个命令都应退出 0。

```sh
python -B scripts/check_docs.py
python -B -m unittest discover -s scripts -p "test_*.py"
```

脚本检查默认串行。临时设置环境变量 `NOVA_SCRIPT_TEST_WORKERS` 为 2 至 6 时，[登记测试](../../scripts/test_agent_claims.py)与[发布恢复测试](../../scripts/test_publish_recovery.py)各自按用例启动隔离的 Python 子进程，其他模块沿用原顺序。命令、断言和各入口时限保持不变。[分组执行器](../../scripts/script_case_workers.py)逐一核对用例身份、开始、结束、成功和退出码，丢失报告、跳过或退出异常都不能记为通过。登记测试按预计的 CLI 调用数分配独立用例，保持每组发现顺序。权重仅影响分组，不得改变用例或命令数量。仅对独立用例开放分组。需要共享跨用例状态的夹具应保持串行。详细诊断可取消该变量后重跑。

在脚本全目录发现命令使用显式 `test_*.py` 模式且已启用分组时，可额外设置 `NOVA_SCRIPT_TEST_OVERLAP=1` 使两类独立进程组重叠。每类最多仍为设定组数，两组合计峰值至多为该数的两倍。两类外的模块在父进程中按发现顺序运行。未开启、单组、调试或首次失败即停止时保持原路径。复核时记录两个变量和实际负载。

检查分组与命令行工具时运行 `python -B -m unittest discover -s tools/qa_cli -p "test_*.py"`。覆盖真实子进程失去结果、断言失败、清理失败、临时目录隔离和安全搜索路径。

增加工作包或模块章节时按[功能组登记](../../specs/coverage.md)补齐 work.md。检查器同时核对两级依赖、反向阶段、漏项、资源冲突及证据。

在 GameEngine 使用 Python 3.11+ 运行 `python -B scripts/board.py --phase M0` 查看执行条件。加 `--html ../nova-board.html` 导出离线快照，选择独立输出路径。预期退出 0。校验失败退出非零，保留原快照。详见[审查与看板](WORK.md)。

[检查器](../../scripts/check_docs.py) 扫描根目录、docs、specs 的 Markdown。检查行内相对链接文件和索引可达性、ADR 编号和状态、规格包六项、PRD 与实验覆盖、场景与任务映射、依赖存在性及环、认领冲突和证据链接。表格格式见 [模板](../../specs/TEMPLATE.md)。非 Proposed 决策另起一行写 `决定依据：` 后紧接决定出处。Review、Blocked、Done 的证据列需有 Markdown 链接，阻塞可链接交接记录。

[回归测试](../../scripts/test_check_docs.py) 在临时副本中注入坏数据。检查器只校验项目约定的行内链接和简单表格，不联网，不验证锚点、审批真伪、用例执行结果或跨分支实时锁。目录写集覆盖子路径，忽略大小写。实际工作前由集成负责人重查。

## Testing & CI 工业级 15 项能力规范与映射矩阵

按 [ADR-0023](../adr/0023-drop-remote-ci-repro.md)，领域 26 由开发机执行本地自动化验证。按[领域交付总表](PRODUCTION_READINESS.md)与[核心计划](../../specs/009-industrial/plan.md)核对目标，沿用 PRD-007、REG-01/02、C26-01/02、AUD-01。产品条件见[生产验证](PRODUCTION_VALIDATION.md)。

### 26 实施决定

**受影响集合。** 每次改动先在原任务的[证据记录](../templates/EVIDENCE.md)列出变更文件、原编号、受影响的生产者和消费者、验证入口、环境及预计成本。按变更前后两侧的构建依赖、生成关系及运行时装配反向追踪，直到没有新增消费者。删除、重命名和配置默认值变化同样计入。多个命中取并集，按套件、构建档、宿主与输入去重。无法判定边界时扩大到完整工程矩阵并记录原因。此规则供实施者选取追加回归，现有终审器只按层级选集，尚不自动计算依赖闭包。

| 影响范围 | 在既有分层之外需要核对的入口与结果 |
| --- | --- |
| 文档、任务或判据 | 只改文字时先跑上面的两项检查。改注册、分层、校验器或性能判据时，加跑终审与 CI 单测、三层清单及受改判据的真实输入。验证漏项和错误输入会被拒绝 |
| 模块内部实现 | 运行所属模块用例、失败后下一次操作及直接消费路径。触及调度、分配或热路径时加相应压力、消毒与成本对照。没有对应基准时注明未测 |
| 公共头、ABI、依赖锁、生成器、共享构建选项 | 复核全量 WASM CTest、受影响消费者的布局与链接、旧输入拒载和新输入恢复。影响公共构建图时追加本地隔离干净构建及完整工程回归 |
| 跨模块装配、渲染与交付 | 运行 Runtime2D、对应宿主和实际后端。触及构建器或模板时追加交付模式、坏包拒载与上次输出保护。Android 变化另验对应 NDK 编译和真机行为 |

例如，窗口栈改动应追至 UI 输入消耗、Runtime2D 与 Web 宿主，不能只运行窗口栈用例。改动共享分配器时还要查引用它的渲染与资产路径，保留分配失败、旧状态可用、重试成功和峰值变化。

**固定分母。** 下表按[终审注册表](../../tests/final-review/verify.py)的 `tier_plan` 计算，未传额外套件。每层另含 `docs`、`scripts`、`aggregator`、`perf_gate` 四项检查和 `wasm-2d` 一项构建。不能把下层与上层重复相加，或用专项替换必选项。

| 累计层级 | 注册套件 | 实跑计划项 | 用途 |
| --- | ---: | ---: | --- |
| PR | 4 | 9 | `web_host`、`entity_handle_compat`、`abi_compat`、`shader_runtime` |
| Nightly | 35 | 40 | 追加 31 项。GPU、运行时、消毒、故障恢复和长稳分开留证 |
| Release 或 all | 41 | 46 | 再加 `android`、`rhi_gles3`、`vulkan_android`、`device`、`final_device`、`c41_swap` |

根工程六组全开的 **30 项 CTest**、Runtime2D 的 **37 个进程内测试入口、11 个独立 WASM 程序及 Chrome WebGL2 检查**、性能门禁的 **2 组 14 项指标**各有自己的分母。其结果不增加终审计划项数。清单模式只证明选择和分类结果。已移出套件不计入执行数、通过数或跳过数。新增检查须先明确必选层级或批外归因，并复核本表和清单反例。

**Runtime2D 的独立回归。** [开发构建验证](../../engine/runtime_2d/verify.py)在主进程之外按[必跑清单](../../ci/runtime2d_cases.py)再分进程执行 11 个 Node/WASM 程序。覆盖输入回滚、正式帧指标、禁用 Spine、补间和真实属性、初始化预载、世界替换、材质覆盖与注册、目录纹理事务和[离屏绑定组满载回收](../../tests/renderer_transactions/test_offscreen_retire.cpp)。材质注册子进程默认只检查注册表，真实材质包联测另传清单和 NVSH。含官方 Spine 的版本需按供应商要求另建。以上均归入原有 `runtime_2d` 项。

本次运行以开发档实际结束的测试函数为准，逐项输出 `RUNTIME2D_SUITE` 和入口名。正式清单要求脚本桥和 UI 都开启，核验 RUNTIME2D_PROFILE、真实回滚的关卡和分数以及恢复后的分数。无脚本的切关有独立名称，依赖缺失显示 RUNTIME2D_SKIP，孤立成功标记不能代替实际调用。正式配置为 37 个进程内入口，含 `TestC11SafeHudReflow` 的安全区拒绝、捕获、重排和跨比例输入。关闭 UI 时少三个包含真实界面的入口。CI 原有的 28 是历史下限。新报告的 `wasmTests.inProcessCases`、`suites` 和完整日志须一致，重复、换序、遗漏必跑项或只有总数均不通过。

逐项比较执行前后的 JS 和 WASM 摘要、退出码、标准输出终行及失败记录。日志的每个 `RUNTIME2D_CASE` 行都应与 `wasmTests.childPrograms` 的顺序和内容一致。少跑、重复、二进制漂移、终行不符或任一失败均由[干净构建复查](../../ci/verify_clean_build.py)或执行器拒绝。旧批次按原版校验器查阅，新版放行须从当前源码重跑。

**身份与裁决。** 先冻结源树、依赖锁、工具版本、编译参数、输入及种子。`inputs.json` 区分原始文件与路径重定位后的哈希，`plan.json` 固定本批 `revision` 和预期名称。清单快照的摘要不能替代实跑修订。每个结果必须唯一对应计划项，保留命令、退出码、耗时、原始日志摘要和实际断言。验证结束回查源树。跨端复核还需同一制品清单和逐文件 SHA-256、脚本档、输入轨迹、宿主与设备版本。相同 BuildId 或文件名不足以认定制品一致。

- 执行前登记各项超时上限及依据，由执行器监控进程树。当前聚合器 `command()` 默认对单个进程设置 1,800 秒超时，完整子进程树的回收仍需核查。超时、异常退出、必选项跳过、零断言、报告缺失或源树漂移均不能通过工程门。未启动的后续项保留在分母内。环境缺失单列阻塞。复测使用新目录，保留首败及恢复后的首次合法操作。
- 反例须包含 30 项中重复一项并漏掉另一项、Chrome 报 `SKIPPED` 但进程返回 0、把上一批的性能文件混入本批。逐项核对名称、原始报告和来源。两个桌面浏览器结果或 Android 开发壳记录不能补齐移动浏览器证据。核心工程可以单独交接，缺少产品证据时保持产品阻塞。
- **执行成本。** 先做清单和快速单测，再构建并测量。当前终审并行组最多两个工作线程，Release 另有 23 项串行套件。GPU、浏览器、真机及共享性能环境按独占资源排期。按同档上次实测预估各组完成时间和串行耗时，首次执行标未知。回填排队时间、实际墙钟耗时、峰值内存、缓存与归档占用。相互重叠的任务不能直接相加估算墙钟时间。成本超限时拆批定位，晋级仍须完整同批复测。

**落点与顺序。** 先在 `tests/final-review/verify.py` 对齐注册、层级、调度与 `suite_metrics`，在 `test_final_review.py` 加入缺项、错版、超时和跳过反例。随后用 `ci_inventory()` 核对本地 `ci/check_ctest.py`、`ci/verify_clean_build.py`、`ci/perf_regression_gate.py` 和 `SUITES`、`PROFILES`、`GATES` 的分母与覆盖范围。[窗口栈验证器](../../tests/ui_window_stack/verify.py)须逐档核对 WASM、ASan、UBSan 三份输出及一致性，缺任一档必须拒绝。

### 本地自动化验证的三个层级

下表列出各项**目标覆盖**、可用入口和未闭合条件。PR、Nightly 和 Release 是本地选择的回归层级。实跑情况须另查本批计划和原始记录。专项适配器、无头测试与临时合成输入只证明其实际消费路径。

### 15 项能力映射矩阵

| 编号 | 能力项 | 优先级 | ① 仓库已有套件 / 脚本路径 | ② 目标执行分层 | ③ 通过判定与产物要求 | ④ 当前仍存缺口 |
| ---: | --- | :---: | --- | --- | --- | --- |
| 1 | **单元测试** | **P0** | [NovaTests.cmake](../../cmake/NovaTests.cmake) + [check_ctest.py](../../ci/check_ctest.py)（19 单测和 11 纯度探针）；当前范围内的 `tests/harden_*/verify.py`；各模块 `engine/*/verify.py`（含 [runtime_2d](../../engine/runtime_2d/verify.py)）；Python 单测 `scripts/test_*.py`、`tools/*/test_*.py`、`tests/*/test_*.py`、`probes/*/test_*.py` | **PR**：docs/scripts 单测 + Emscripten WASM 30/30 CTest+ Web 交付单测<br>**Nightly**：核心 `harden_*` 与各模块独立 `verify.py`<br>**Release**：全量必过 | 退出码 0；0 failed / 0 skipped；`nova-wasm.xml`经 `check_ctest.py --junit` 核对无缺项/额外项；公共头与纯度探针 0 越界；0 内存泄漏 | Runtime2D 可单独验证。行/分支覆盖率自动统计尚未接入 |
| 2 | **集成测试** | **P0** | [tests/runtime](../../tests/runtime/verify.py)、[e2e_script_ui](../../tests/e2e_script_ui/verify.py)、[e2e_asset_bake](../../tests/e2e_asset_bake/verify.py)、[web_host](../../tests/web_host/verify.py)、[ui_window_stack](../../tests/ui_window_stack/verify.py)、[shader_runtime](../../tests/shader_runtime/verify.py)、[reload_dascript](../../tests/reload_dascript/verify.py)、[bundle](../../tests/bundle/verify.py)、[authoring](../../tests/authoring/verify.py)、[runtime_2d](../../engine/runtime_2d/verify.py) | **PR**：构建器交付单测与 C25-01 发布恢复<br>**Nightly**：`e2e_*`、`runtime_2d`、`ui_window_stack`、`shader_runtime`<br>**Release**：两款游戏分别验证 Web 导出与运行 | 同一 Web 制品通过正式交互与恢复验证，脚本/UI/资产/输入/渲染联动无错；产出 `verification.json`、`build-manifest.json` 与日志哈希 | 自带游戏及专项已退役。两款正式游戏、移动浏览器真机和独立作者盲测仍需单独提供证据 |
| 3 | **跨端一致性测试** | **P0** | [check01_batcher_gpu](../../tests/check01_batcher_gpu/verify.py)；[check02_asset_evict](../../tests/check02_asset_evict/verify.py)、[check03_bundle_peak](../../tests/check03_bundle_peak/verify.py)、[check04_job_gameplay](../../tests/check04_job_gameplay/verify.py)、[soak_2d_lifecycle](../../tests/soak_2d_lifecycle/verify.py)；[runtime_2d](../../engine/runtime_2d/verify.py)（30/60/120/144 Hz 同哈希）；[wasm_budget_2d](../../tests/wasm_budget_2d/verify.py)（AOT vs `.nvprog`） | **PR**：Emscripten WASM 30/30 CTest<br>**Nightly**：WASM Release/ASan/UBSan 确定性指纹 + WebGL2 vs CPU 参考图 + 原生对照（当前 Android NDK；Windows/iOS 待补建）<br>**Release**：Windows、Android、iOS 与 Web（桌面/移动浏览器）四平台按声明的断言分列对照 | 旧回放夹具检查跨刷新率与 `digest` 相等，指定渲染夹具核对独立 CPU 参考图 0 像素差。LIB 核对公开调用、画序、输入和帧回执。产出 `summary.json` 与差异图 | 逐项核对聚合器和实际驱动的构建档。移动真机浏览器、Windows 重建与 iOS 原生自动化跨端一致性流水线尚未补齐 |
| 4 | **内存检测** | **P0** | 分域 `MemoryAccounting` / `PeakTrackingAllocator` 零泄漏断言（贯穿 CTest、[memory_domains](../../tests/memory_domains/verify.py)、[check02_asset_evict](../../tests/check02_asset_evict/verify.py)、[check03_bundle_peak](../../tests/check03_bundle_peak/verify.py)、[soak_2d_lifecycle](../../tests/soak_2d_lifecycle/verify.py)、[runtime_2d](../../engine/runtime_2d/verify.py)）；**Emscripten wasm32 ASan + UBSan + LSan**（含 `sanitizer_probe` 活性自检 LIVE）；[SUST-01 验证入口](../../tests/sust01_container_san/verify.py)（原 `tests/asan_native/` 已按 ADR-0021 删除，历史记录见 [evidence.md](../../tests/sust01_container_san/evidence.md)） | **PR**：分域零泄漏随 CTest 必检<br>**Nightly**：Emscripten WASM Release/ASan/UBSan/LSan 3 档 + Android NDK 复核 + `memory_domains`<br>**Release**：强制 WASM 活性自检 LIVE + 0 泄漏/0 越界报告 | Sanitizer 先通过 7 项负例活性自检（触发越界/UAF/UB/泄漏必须非零退出），正例 0 ASan/UBSan/LSan 报错、`ActiveBytes == 0`、`InvalidDeallocationCount == 0`、`CrossContextDeallocationCount == 0`；保留完整检测日志 | `tests/sust01_container_san` 的 7 项检测负例按当前日志逐项核对，历史通过数与 Android NDK 复核分列 |
| 5 | **图形回归测试** | **P0** | [tests/rhi](../../tests/rhi/verify.py)、[render2d_gpu](../../tests/render2d_gpu/verify.py)、[check01_batcher_gpu](../../tests/check01_batcher_gpu/verify.py)、[probe08_gpu](../../tests/probe08_gpu/verify.py)、[tests/ui](../../tests/ui/verify.py)、[webgl2](../../engine/rendering/rhi/backends/webgl2/verify.py)、[vulkan_android](../../tests/vulkan_android/evidence.md)、[runtime_2d](../../engine/runtime_2d/verify.py)（历史 [ADR-0021](../adr/0021-drop-native-windows.md) 曾删除 Win32 Vulkan 入口，现按 [ADR-0024](../adr/0024-four-platform-delivery.md) 与 [ADR-0026](../adr/0026-native-graphics.md) 待落地 Windows DX12 `tests/rhi_d3d12/` 并新建 iOS Metal 图形回归） | **PR**：离线 Shader 编译/校验 + Null RHI 合批<br>**Nightly**：Chrome WebGL2 离屏截帧 + Android Native 真机（Windows DX12 / iOS Metal 随后端落地纳入）<br>**Release**：四平台实际游戏画面、换图和上下文/设备恢复复核 | WebGL2 `glGetError() == 0`；与 CPU 数学参考图 / 黄金帧像素差达标（或 0 像素差）；D3D12/Vulkan/GLES3/Metal 校验 0 error；设备退出 `live=0 / pending=0`；产物含回读 PNG、差异 JSON 与 `evidence.md` | Windows DX12 图形回归与 iOS Metal 图形后端/回归待落地；多厂商 GPU（移动真机 GPU）黄金参考图版本化托管与容差自动比对基线尚未建立 |
| 6 | **性能基准测试** | **P0** | [wasm_budget_2d](../../tests/wasm_budget_2d/verify.py)（Brotli `q=11, lgwin=22` `<= 1.2 MB` 体积审计）、[check02_asset_evict](../../tests/check02_asset_evict/verify.py)（4,096 LRU µs 基准） | **PR**：轻量包体/复杂度检查<br>**Nightly**：WASM 体积和资源驱逐基准<br>**Release**：固定硬件档采集 P50/P95/P99、包体与驻留并归档 `budget_audit.json` | 同构环境产出原始分布样本（吞吐、CPU/GPU 耗时 P50/P95/P99、Draw Calls、Brotli 包体、内存峰值），诚实区分回调间隔与真实呈现时间戳，按[模块预算](PERFORMANCE_BUDGET.md)判定，研究线与产品阈值分列 | 移动浏览器真机真实呈现时间戳（Present Timestamp）、热降频与多档硬件性能基线缺失（见 `TD-003`、`TD-013`） |
| 7 | **压力测试** | **P1** | `tests/{asset_stress,job_stress,scene_stress,shader_stress,vfx_stress,stress_hot_reload,stress_multiworld,stress_unicode_i18n,stress_wasm_oom}/verify.py`、[check02_asset_evict](../../tests/check02_asset_evict/verify.py)（16 线程满队列 + 4,096 槽）、[check03_bundle_peak](../../tests/check03_bundle_peak/verify.py)（双包同刻峰值）、[check04_job_gameplay](../../tests/check04_job_gameplay/verify.py)（多线程玩法排空） | **PR**：不阻塞常规 PR<br>**Nightly**：独占节点批量跑全部压测套件<br>**Release**：核心高负载项（`check02..04`、`stress_wasm_oom`、`stress_hot_reload`）必过 | 满容量/高并发/多世界/高频热更/OOM 边界下 0 崩溃、0 数据竞争、0 瞬时超调、0 泄漏；超限返回约定错误码且旧态可用；产出峰值与耗时 JSON | CHECK-02 至 04 已在 Nightly 作业中直接调度。其余压力专项需独立运行或适配 `--extra-suite` |
| 8 | **稳定性测试** | **P1** | [soak_2d_lifecycle](../../tests/soak_2d_lifecycle/verify.py)（13 核心静态库，10,000 固定步 + 100 轮重启零增长 + 设备重建恢复，Emscripten WASM Release/UBSan/ASan 三档）、[c41_swap](../../tests/c41_swap/verify.py)（重复换包稳定） | **PR**：不阻塞常规 PR<br>**Nightly**：执行 `soak_2d_lifecycle` 三档<br>**Release**：长稳与重启零增长强制复核 | 长周期步进与 100 轮重开后堆活跃字节/句柄槽/GPU 对象零单调增长，跨档状态指纹一致，0 崩溃/0 挂死；产出内存趋势与摘要 JSON | 小时级（1–24 小时）真实 GPU + 切前后台 + 热降频的桌面/真机自动化长稳跑测（Soak）尚未落地 |
| 9 | **故障注入测试** | **P1** | [verify_fuzz04.py](../../tests/runtime/verify_fuzz04.py)、[check02_asset_evict](../../tests/check02_asset_evict/verify.py)（OOM 注入、哈希翻转、维度溢出、中途取消/换代）、[runtime_2d](../../engine/runtime_2d/verify.py)（`request_next_level + panic` 事务回滚、坏 PNG 拒载保留旧图）、[reload](../../tests/reload/verify.py)、[reload_dascript](../../tests/reload_dascript/verify.py)、[stress_wasm_oom](../../tests/stress_wasm_oom/verify.py)、[probe08_gpu](../../tests/probe08_gpu/verify.py)（坏截帧拒收）、[test_check_docs.py](../../scripts/test_check_docs.py)、[test_ctest_discovery.py](../../scripts/test_ctest_discovery.py) | **PR**：确定性反例与脚本/清单负例单测<br>**Nightly**：Fuzz、OOM、热更/坏图/坏包全量故障注入<br>**Release**：所有必留负例与恢复路径 100% 通过 | 故障必检出并返回结构化错误码（不得静默吞错或将恢复成功记作原操作成功），旧事务按原夹具验回滚。LIB 换图失败保留旧目录和绑定，业务失败保留已发生副作用且不自动重放。Fuzz 保留种子与缩减输入 | 持续化 libFuzzer / AFL++ 语料库托管与百万次级长期原生 Fuzz 流水线尚未接入；驱动级 GPU 设备丢失（`VK_ERROR_DEVICE_LOST` / `webglcontextlost`）真机故障注入覆盖不足 |
| 10 | **兼容性测试** | **P1** | [abi_compat](../../tests/abi_compat/verify.py)（纯 C ABI 与短结构/缺函数负例）、[entity_handle_compat](../../tests/entity_handle_compat/verify.py)、[loc_bidi](../../tests/loc_bidi/verify.py) | **PR**：ABI 与句柄兼容纳入交付/终审单测<br>**Nightly**：桌面与移动浏览器、BiDi/CJK 与主流资源格式兼容<br>**Release**：目标平台与 ABI 兼容全矩阵复核 | C ABI 布局与版本协商 100% 符合契约；Web 壳构建与接口校验通过；不支持能力诚实返回 `Unsupported`；产出兼容报告 JSON | 桌面和移动浏览器的多版本、多 GPU 兼容矩阵尚待实跑 |
| 11 | **自动化构建** | **P0** | [verify_clean_build.py](../../ci/verify_clean_build.py)（仓外副本 SHA-256 冻结、源码回查和可选 Runtime2D 集成）、[nova_build.py](../../tools/project_builder/nova_build.py)、[baseline.lock.json](../../probes/common/baseline.lock.json) | **PR** 文档、脚本单测、WASM 构建、Runtime2D 与交付单测<br>**Nightly / Release** 在仓外新副本运行基础档与集成档 | 仓外隔离构建成功、独立 `EM_CACHE` 零串扰、`source_tree.post_run_clean == true` 且 `post_run_drift == []`；留存 `clean_build_report.json`、`CMakeCache.txt`、`compile_commands.json` | 集成档须单独核对浏览器与 GPU 结果，跳过 Chrome 仅供诊断 |
| 12 | **质量门禁** | **P0** | [check_docs.py](../../scripts/check_docs.py)（文档断链、索引可达性、ADR/SPEC/TASK 追踪、ADR-0012 零 STL 门禁）、`scripts/test_*.py`、[check_ctest.py](../../ci/check_ctest.py)（核对 WASM 全档 30 项、Windows MSVC 默认 16 项发现及 JUnit。移动端另按 [ADR-0024](../adr/0024-four-platform-delivery.md) 验证）、[final-review/verify.py](../../tests/final-review/verify.py)（同修订 `batch_gate` 与产品门禁）、`.clang-format` / `.clang-tidy`、各模块纯度与 `-H`/`.map` 符号审计 | **PR**：文档/STL/CTest/交付模式强制阻断合入<br>**Nightly**：完整门禁复核<br>**Release**：完整终审 + 同制品摘要核对 + 0 `post_run_drift` | 全部门禁退出码 0、0 断链、0 STL 违规、CTest 零缺项零跳过、`batch_gate` 强制同 `revision` 禁止跨批次拼接 | `clang-format` 与 `clang-tidy` 需独立执行并留证；主机清单不能代验移动真机 |
| 13 | **性能回归门禁** | **P1** | [固定性能基线](../../ci/perf_baseline.json)、[性能门禁](../../ci/perf_regression_gate.py)、[final-review/verify.py](../../tests/final-review/verify.py)（`budget_audit.json` / `budget_audit.md`）、[wasm_budget_2d](../../tests/wasm_budget_2d/verify.py)（`<= 1,200,000 B` Brotli 硬红线）、[probes/cost/test_budget.py](../../probes/cost/test_budget.py)、[check02_asset_evict](../../tests/check02_asset_evict/verify.py)（`overshoot == 0`、`scan_passes == 1`、`slot_scans <= 4096` 硬门禁） | **PR**：性能门禁单测与自检<br>**Nightly**：独占硬件基准采样与预算核对<br>**Release**：性能报告 14 项全部达标 | 关键包体、内存超调与算法扫描复杂度硬红线不得退化，超出当前适用的[模块预算](PERFORMANCE_BUDGET.md)即失败并留存 `perf_regression_report.json` | 已有桌面固定基线和相对退化阈值，尚无主干多批滚动基线、自动趋势判定和真机分档对照 |
| 14 | **测试报告** | **P1** | `nova-wasm.xml`（JUnit XML）、`clean_build_report.json`、[final-review/verify.py](../../tests/final-review/verify.py)（`inventory.{json,md}`、`inputs.json`、`plan.json`、`budget_audit.{json,md}`）、[board.py](../../scripts/board.py)（`--html` 离线看板）、各套件 `summary.json` / `evidence.md`、[证据模板](../templates/EVIDENCE.md) | **PR**：成功和失败均归档 JUnit 与阶段日志<br>**Nightly / Release**：汇总全量回归报告、预算报告与制品追踪链 | 报告机器可读，绑定源码树 SHA-256 / `revision`、工具链版本、命令、退出码与日志摘要；严格分列 `Pass`、`Fail`、`Blocked`、`Uncertified`、`NOT_PASSED_MISSING_DEVICE_EVIDENCE` | 跨批次不稳定用例统计与自动失败归因尚待建设，保留各批原始记录 |
| 15 | **真机验证** | **P1** | [Web 验证器](../../tests/web_host/verify.py)、[Android 真机证据](../../tests/android/evidence.md)、[游戏验收](PRODUCTION_VALIDATION.md) | **PR**：验证导出清单和坏包拒载<br>**Nightly**：桌面独占 GPU 浏览器 + Android Native 真机（Redmi K20 Pro `4be26c9c`；Windows/iOS 随宿主落地纳入）<br>**Release**：Windows、Android、iOS 与 Web（桌面/移动真机浏览器）四平台正式制品分别验证 | 核对制品 `BuildId` 与 `SHA-256`，保留设备型号、系统、宿主/浏览器、冷启原值、中文命中、旋转、前后台、上下文/设备恢复与实际呈现记录。四平台独立留证互不替代 | 移动浏览器自动化执行器、Android 正式交付包真机回归、Windows 原生重建与 iOS 物理真机执行器均待补齐 |

### 工业化专项回归入口

以下命令均须在 NovaEngine 根目录使用仓外 `--output` / `--out` 隔离目录执行，并按需设置 `$env:NOVA_TOOLCHAIN_ROOT`。每条命令单独核对退出码与报告，保留先前失败。

```powershell
$run = Join-Path $env:TEMP ("nova-suites-" + [guid]::NewGuid())
# 1. Runtime2D 模块集成，核对 WASM 与 Chrome 两份结果
python -B engine/runtime_2d/verify.py --out "$run/runtime2d"

# 2. M5 CHECK-01..04（WebGL2 GPU 合批回读 / Asset 0 瞬时超调与 4,096 LRU / 双包峰值 / 多线程玩法排空）
python -B tests/check01_batcher_gpu/verify.py --output "$run/check01"
python -B tests/check02_asset_evict/verify.py --output "$run/check02"
python -B tests/check03_bundle_peak/verify.py --output "$run/check03"
python -B tests/check04_job_gameplay/verify.py --output "$run/check04"

# 3. 10,000 步长稳与 100 轮重启零增长（13 核心库 × WASM Release/UBSan/ASan 三档）+ <=1.2 MB WASM 体积门禁 + PROBE-08 GPU 回读 + SUST-01 WASM 消毒探针
python -B tests/soak_2d_lifecycle/verify.py --output "$run/soak"
python -B tests/wasm_budget_2d/verify.py --output "$run/wasm-budget"
python -B tests/probe08_gpu/verify.py --output "$run/probe08"
python -B tests/sust01_container_san/verify.py --output "$run/sust01"

```

Web 默认导出模式为 `runtime-2d`。使用待验工程自己的配置和脚本。旧的静态与完整运行模式只作拒载反例，不能回退到旧模板。`--web-script-profile` 的 `interpreter` 与 `nano-aot` 是同一正式运行模式下的两种脚本交付档，分开记录。

## 本地隔离构建与核心回归

按[本地验证指南](../../ci/README.md)准备工具链、Node、Chrome 和隔离的 `EM_CACHE`，按[交付规程](../operations/DEPLOYMENT.md)保存成功和失败证据。检查本地 [C25-01 发布恢复](../../scripts/test_publish_recovery.py) 的 8 个用例，覆盖中断、回退与目录重叠。终审先审计清单，再跑工程矩阵，另以同批原始样本执行 14 项性能判定。任一工程或性能失败都要留存日志。

终审聚合器测试需要 Python 的 Brotli 模块。本地 Python 3.11.0 使用 Brotli 1.2.0。可先执行 `python -B -c "import brotli; print(brotli.__version__)"` 核对。隔离反例为 `python -B -S -m unittest discover -s tests/final-review -p "test_*.py"`，禁用本机扩展包后，归档反例在导入 brotli 时出错。补齐依赖后去掉 `-S` 完整复跑，不能跳过归档反例。

基础档复制当前源码到仓外，排除构建缓存，执行文档检查、`scripts`、`tools/project_builder`、`tests/final-review`、`ci` 单测和性能门禁自检，再执行 WASM CTest 与 JUnit 校验。核对 `clean_build_report.json` 的 `source_tree.post_run_clean` 和 `post_run_drift`。集成档在新副本中追加 Runtime2D，使用 `--skip-runtime2d-chrome` 只能诊断构建问题，缺少 Chrome 结果时不能通过完整集成验收。

```powershell
$env:NOVA_TOOLCHAIN_ROOT = "<toolchain-root>"
$out = Join-Path $env:TEMP ("nova-clean-build-" + [guid]::NewGuid())
python -B ci/verify_clean_build.py --output "$out/base" --jobs 4
if ($LASTEXITCODE) { throw "Base build failed" }
python -B ci/verify_clean_build.py --with-runtime2d-integration --output "$out/integration" --jobs 4
```

### 性能门禁与产品预算分开判读

[固定基线](../../ci/perf_baseline.json)覆盖两组 Emscripten WASM 模块指标。各组指标以固定基线实际清单为准。录入对照时须保留相同编译参数、场景、种子、轮次、采样方法、主机与驱动信息。硬件或样本口径变化时分档重测，保留旧基线、变化原因与原始失败，按[项目原则](../CONSTITUTION.md)复核预算变更。

| 套件与指标数 | 实际输入 | 主要判据与边界 |
| --- | --- | --- |
| `wasm_budget_2d` · 6 | `summary.json` | AOT 与 `.nvprog` 的 WASM 和首包 Brotli 各 ≤ 1,200,000 B，并查编译器符号。仅适用于被测构建档 |
| `check02_asset_evict` · 8 | `summary.json` | WASM 的驱逐轮次、扫描量、P50、瞬时超调、竞抢超调、无谓分配及泄漏 |

```powershell
python -B -m unittest discover -s ci -p "test_*.py" -v
python -B ci/perf_regression_gate.py --self-test --baseline ci/perf_baseline.json
```

以上两条命令只验证检查器自身。正式测量用 [RFC-0012 §5.2](../rfc/0012-p0-lean-playable-web-core.md) 的同批流程，证据结构见 [CI 指南](../../ci/README.md)。保留同一运行根下 `wasm_budget_2d/`、`check02_asset_evict/`、两份 `summary.json` 和绑定实际修订、批号及两份摘要的 `performance_inputs.json`，或使用同版终审生成的有效批次。单独传两份裸 JSON、重命名套件目录或拼接不同批次均不构成有效输入。输入、版本、缺套件或构建错误不能按性能超线处理。

逐指标核对必填值、有限值、上下界与相对退化容差。缺组、缺必填值、非有限数或超阈值均须失败。产品预算另按[性能预算](PERFORMANCE_BUDGET.md)验证冷启、真实呈现、输入到提交和长稳。

### 离线二维集成复测

[根工程注册表](../../cmake/NovaTests.cmake)仅登记当前实际创建的目标。`BUILD_TESTING` 控制注册，`NOVA_BUILD_*_TESTS` 控制各模块的编译。[独立清单](../../ci/check_ctest.py)按平台与配置核对以下预期值。表内为应执行的数量，实际通过情况以本次 JUnit 为准。

| 配置 | unit | purity | integration | 合计 | 清单参数 |
| --- | ---: | ---: | ---: | ---: | --- |
| Windows x64 MSVC 默认 | 11 | 5 | 0 | 16 | `--target windows --backend D3D12 --default` |
| WASM 默认 | 11 | 5 | 0 | 16 | `--default --wasm` |
| WASM 六组全开（当前已落地根工程 CTest 门禁） | 19 | 11 | 0 | 30 | `--wasm` |

无头核心默认包含 `nova_script_capacity_tests`。旧根工程的扩展组为 `ASSET`、`INPUT`、`AI_PROBE`、`DIAGNOSTICS`、`PACKAGING`、`VFX`，并计入 `nova_schema` 与 `nova_shipping`。Windows 默认档要求 `windows-x64-msvc` 标签与构建目录中的 x64 PE 文件。旧 `--native` 和 `windows-x64-mingw` 仍被拒绝。Android 与 iOS 要用设备执行器，主机清单不能证明移动端通过。见[本地检查命令](../../ci/README.md)。更早的 15、21、32、34、35 项均为历史配置。

在 GameEngine 目录使用 Windows PowerShell，准备 Python 3.11+、CMake 与 CTest 3.22+、Ninja、Emscripten 与 Node。以下脚本演示当前已落地的 Emscripten WASM 30/30 门禁：

```powershell
$out = Join-Path $env:TEMP ("nova-2d-" + [guid]::NewGuid())
$modules = 'ASSET','INPUT','AI_PROBE','DIAGNOSTICS','PACKAGING','VFX'
foreach ($profile in 'wasm-default','wasm-full') {
    $dir = Join-Path $out $profile
    $flags = @('-DCMAKE_BUILD_TYPE=Release','-DBUILD_TESTING=ON')
    $checks = @('--wasm')
    if ($profile.EndsWith('-default')) {
        $checks += '--default'
    } else {
        $flags += '-DNOVA_BUILD_SCRIPT_CAPACITY_TESTS=ON'
        $flags += @($modules | ForEach-Object { "-DNOVA_BUILD_${_}_TESTS=ON" })
    }
    emcmake cmake -S . -B "$dir" -G Ninja @flags
    if ($LASTEXITCODE) { throw "Configure failed for $profile" }
    cmake --build "$dir" --parallel 4
    if ($LASTEXITCODE) { throw "Build failed for $profile" }
    python -B ci/check_ctest.py "$dir" @checks
    if ($LASTEXITCODE) { throw "Discovery failed for $profile" }
    $xml = Join-Path $dir "nova-$profile.xml"
    ctest --test-dir "$dir" --output-on-failure --no-tests=error --output-junit "$xml"
    if ($LASTEXITCODE) { throw "CTest failed for $profile" }
    python -B ci/check_ctest.py "$dir" @checks --junit "$xml"
    if ($LASTEXITCODE) { throw "JUnit check failed for $profile" }
}
```

LIB 的独立安装测试单列发现清单和执行结果。修改根构建档时再同步注册表、预期清单及负例，取得共享写权后合入。清单要求名称、平台、标签、执行命令和构建目录内的目标文件匹配。重复、缺项、额外项、禁用、跳过或失败均拒绝通过。变更固定配置时同步核对[清单反例](../../scripts/test_ctest_discovery.py)。自定义裁剪或附加可选依赖时，按本档应有的目标另列清单。交叉编译需配置运行器，Emscripten 使用 Node。纯度探针运行后仍要核对公共头、依赖、链接图和符号来源。性能基准、GPU 及浏览器测试各自留证。

### 正式游戏运行链复测

以下是[工程欠项](TECH_DEBT.md#正式游戏运行链复核)的复测设计。历史执行结果见 [P25 审计报告](../../tests/presentation/P25_audit_report.md)，原命令及环境见[渲染验收 §1.3](RENDERING_ACCEPTANCE.md)和[表现验收](PRESENTATION_ACCEPTANCE.md)。执行原套件时核对报告确实包含新增输入及断言。先固定本代工程、脚本输入、制品摘要和故障位置，成功对照、单故障、修正后首次有效操作分别留证。

按 [ADR-0030](../adr/0030-pre-release-iteration.md) 同步生产端、消费端、生成器和模板，从源重新生成整套制品。错配样本用本代内容构造。同代候选失败保留活动集合，无有效集合则拒绝启动。前代制品只用来追溯历史。先用显式空目录验证基础行为，再用[完整帧轨迹](../architecture/presentation/frame-walkthrough.md)验证启用表现后的同一不变量。

#### TD-015、TD-014 · 从实际上传追到多段提交

从 [Runtime2D 测试](../../engine/runtime_2d/tests/test_runtime_2d.cpp) 的正式 RenderFrame 进入，关联 [WIRE-03](../../tests/wire03_rendergraph_2d/verify.py)、WIRE-04 和渲染验收 §2.2、§2.3。分开记录图计划、实际设备写入、提交及呈现。故障帧计数从资源准备完成后开始。

1. 对 4 KiB 外部缓冲只写前 48 B，分别消费 48 B、96 B。另跑本帧计划上传相同范围、取消上传和新设备重建。保持布局、绑定和其他输入合法。48 B 有生产者时通过，未覆盖读取在首次设备写入前拒绝。补足后首绘正确。纹理覆盖仅创建、分块缺一行和补齐三种情况。资源注册、容量和旧设备记录都不能证明新内容有效。
2. 让最后一段引用失效资源，再独立构造总上传预算不足。记录设备预检是否真正执行及所见段数、上传区间和预留。可预知失败要求零写、零提交、零呈现且不泄漏预留。合法帧核对每次计划写入与实际写入一一对应，避免回调和自动上传重复执行。保留原 Test 21 容量边界。
3. 预检通过后让首段成功、第二段执行失败。记录成功前缀、未知完成范围和令牌。保留已提交事实，禁止重用仍在途或完成状态未知的范围，不呈现残帧。修正后重录，已确认的玩法事件不重发。

#### TD-017、TD-016 · 双档动作与窗口事务

沿用 [NanoAOT](../../tests/dascript_aot/verify.py)、[脚本 UI](../../tests/e2e_script_ui/verify.py)和[窗口栈](../../tests/ui_window_stack/verify.py)。以下按原固定步版本比较提交前后状态。迁移按 [REC-03](../architecture/FAILURE_RECOVERY.md) 和 [V02](../../specs/010-library/contracts/README.md) 分开断言。17 条输入在开帧前被拒绝时一条也不消费，下一次有效开帧再交付。若已交付后业务失败，记录已交付集合、收尾和停止进度，不自动重发 17 条。

- 由窗口队列送入 0、16、17、32、33 条具有不同序号和中文参数的动作，固定步逐次推进。沿用每步 32 条的运行时上限，33 条按 32 + 1 排空。解释档与 Nano 逐条核对序号、动作 ID、窗口、来源、名称及参数。在 17 条时另注入一次提交前失败，重试只能消费原序列一次，下一步可继续。同步核对宿主暂存、脚本数组及[索引检查](../../templates/web/runtime2d_nano_aot_module.das#L601)。这里测输入事件，V17 的 256/257 条 UI 输出命令另测。
- 先证明单独打开一个合法窗口成功。重置后在同一步连续打开两个同名窗口，观察末项拒绝。另以两个不同窗口通过准备，在后续 PostUpdate 注入失败。两次均检查步号、窗口栈、焦点、遮罩、绑定、输入游标和外部回调与步前一致。如果必须隔离世界，先验证无半成品发布，再按恢复契约重载。修正后重放，一次输入只产生一次有效操作。
- 启用表现时同一步再暂存一个合法效果。按双桥契约（`docs/architecture/presentation/script-bridge.md`）和粒子 V17（`docs/engineering/VFX_ACCEPTANCE.md`）核对失败步无新增播放代次，提交后重绘不重复播放。

#### TD-018 · Web 恢复与第一次操作

保留 [Web 宿主模拟用例](../../tests/web_host/check.cjs#L468)。另在 G16 正式浏览器路径按 REC-13 触发上下文丢失，让资源重建首次失败、随后成功。故障注入与恢复控制分开，记录用户或宿主从交付入口触发重试的方式，禁止只靠测试脚本直接调用恢复函数证明页面可恢复。

记录设备代次、重建次数、已提交步、首帧与输入放行时点。重建失败或首帧背压时不推进、不消费输入。迟到回调无效，重绘已提交画面后第一次点击只结算一次。持续失败另验明确错误及可达的后续处理。若正式路径已满足这些条件，保留实证即可。

#### TD-019、TD-020 · 正式材质与通道

- 从 [WIRE-05](../../tests/wire05_shader_prewarm/verify.py) 进入项目材质方案（`docs/architecture/presentation/material.md`）。分别导出内置对照和非空 `shaderPasses` 项目，后者在相同纹理、混合和几何上使用两个输出可辨的材质。核对产物、布局摘要、实际管线与参数绑定、像素及设备重建后首绘。错布局在激活前拒绝，活动集合仍能绘制。V02 另验 100 个实例独立闪白、中间切换固定遮罩再清除，连续批数为 1、3、1，参数页越界零上传。
- 用 [CHECK-01](../../tests/check01_batcher_gpu/verify.py) 和正式 Renderer2D 比较逐项绘制、关闭合并、开启合并的画序与像素。A 允许直出时清屏、世界与 HUD 一个物理通道。B 保留模糊采样边界，关闭且无其他读者时剔除两次模糊。C 世界截图排除 UI，全帧截图包含 UI，回读不吞呈现。分别报逻辑通道、物理通道、提交数和未合并原因，重跑 TD-014。

#### TD-021、TD-022 · 同输入成本对照

按[性能预算](PERFORMANCE_BUDGET.md)和表现验收的采样口径执行。新增场景固定档三轮，每轮预热 30 秒、采样 120 秒，另做至少 30 分钟长稳。交每轮样本数、P50/P95/P99、最大值和原始曲线。无批准阈值只报告测值。

- [Android Vulkan](../../tests/vulkan_android/verify.py) 在上一提交尚未完成时，分别写入独立空闲缓冲和仍有读者的重叠范围。核对实际等待对象、起止时间、超时、上传字节、CPU 帧尾、GPU 时间与验证层输出。无关资源不应被全局等待拖住，在途数据不得覆盖。设备不支持的计时项记未测。
- [UI](../../tests/ui/verify.py) 轮换小、大、超出既有容量的几何，持续制造缓存未命中并关窗重开。与固定尺寸和相同输入下关闭复用优化的对照分开。记录查找次数、扩容数、保留字节、峰值、帧尾和最终活跃槽数。检查当帧已绘制或持有 GPU 缓冲的槽位没有提前复用。启用 P20 时另验 V16 画序、命中与首次点击。

#### TD-023 · 同版交付复核

G16、N00–N04 沿用[四端矩阵 §3、§4](RENDERING_ACCEPTANCE.md)。同一冻结源码和项目输入，分别列 WebGL2、Android GLES3、Android Vulkan、Windows D3D12、iOS Metal 的目标制品与证据。P23 基础和 P24 增强分列，P25 在隔离快照独立复跑。不得用诊断包注入、模拟输入或开发签名替代发行制品的相应验收。

每条交接记录填写欠项、原包、源码及工作区差异、输入与产物摘要、脚本档、后端和设备、实际命令、首错、恢复后操作、原始证据路径、未测项与复核人。按[完成标准](DEFINITION_OF_DONE.md)分列已实现、正式入口已消费、同制品已验证的范围。没有证据的项保持开放，产品放行另判。

### 表现系统复审用例

以下用例针对 `fc1ccd4` 复审。先用当前源码核对能否复现，保留首次差异、可排除风险的对照或阻塞原因。每组独立注入故障，避免前一个错误覆盖后一个。TD-019、020、025 及 TD-030 的实绘步骤见[正式项目消费与复核](PRESENTATION_ACCEPTANCE.md#正式项目消费与复核)。

#### 启动和提交回执

- [目录事务](../../engine/runtime_2d/tests/test_catalog_texture_transaction.cpp)从启动回调挂载，首次脚本重置可使用资源。另用未挂载、回调拒绝、初始化中请求关停、失败后同对象重试检查清理。以两个真实项目材质和两张纹理调用[材质用例](../../engine/runtime_2d/tests/test_material_transaction.cpp)时，将预热清单和 WebGL2 的 NVSH 文件按顺序作为两个参数传给测试程序。先篡改清单摘要、遗漏清单和重复命名，再拒绝第二张纹理上传。检查旧材质、旧图、槽、版本、设备资源数量，重放同一批输入并绘制。
- [角色首绘](../../tests/presentation/integration/test_runtime_spine_app.cpp)核对首次重置已创建的 Spine 角色。无模拟步时重复绘制，世界角色网格不能混入 UI 计数。仅固定步新建且还没有视觉采样的预览槽不画也不产生命中。失效实例仍须拒绝。开启官方运行库的探针独立构建。
- [界面回归](../../engine/runtime_2d/tests/test_initial_project_textures.cpp)在重开前先改写可见字段，重开后零步重绘，验证当帧已显示初始值。同时核对布局次数、文档版本和主提交令牌。具有 129 个真实嵌入视图的反例应在主图提交前报告容量错误。移除超限窗口后可以继续。
- [多视口回归](../../tests/presentation/td030_offscreen_blur/test_td030_offscreen_blur.cpp)在第二个目标的上传、主图分段、整批发布处分别注错。最后一种故障发生在硬件提交后，应验证上次内容、命中与已公布帧号保持，再检查旧资源的实际完成令牌。D3D12 小图单独读回，不把设备实际接受的工作记作零。

#### TD-024、028、029 · 在播换包、实例与时钟

1. **计划租约。** 同一 GUID 烘焙两份可区分的计划 A、B。播放 A 后先挂载损坏的 B，验证仍可续播和新播 A。再成功切到 B，旧实例继续使用 A，新实例使用 B。分别通过显式空目录和零记录目录清空，检查新请求明确失败，无旧资产误命中。在播实例按原计划推进、抽取、退出，最后读者离开后存储才释放。用原生内存检测和版本、租约、释放次数互证。入口见[目录装载](../../engine/runtime_2d/runtime_app_ui_assets.cpp)和[CPU 特效实例](../../engine/vfx/vfx_cpu_runtime.cpp)。
2. **身份与回收。** 连续两步都把播放放在第一条，取得不同的已提交实例引用。只停发第二个并观察余尾，再释放它。第一个仍继续发射。复用槽后重放已失效的停止与释放请求，新实例不受影响。固定并发上限反复创建、排空，记录活动数、总槽数和保留字节，核对相同负载下能复用已退役槽。
3. **UI 时间。** 选用同种子、持续超过一秒的 UI 特效，分别以 30、60、120 FPS 输入等长的一秒，使用一致时间基准与末端余量。对照 60 Hz 的模拟步、出生数和存活状态。插入世界暂停、零时间重绘和额外视口，UI 按自身时钟前进，重绘和重复抽取不额外推进。宿主遮挡单测。

#### TD-015、016 · 跨模块失败

- **复制传播。** 在原 4 KiB 用例中插入一次真实 Buffer 复制。源仅写前 48 B，复制 48 B 是正例。另用未初始化的独立目标请求复制 96 B，预检必须识别缺失的源范围，目标不得获得虚假的 96 B 有效标记。补写后重录成功。再覆盖同一命令流中先写后复制和先复制后写，区分使用时点。TD-014 的中途上传失败另在第二次实际设备写入处注错，区分已写、失败和未触及范围。
- **同名窗口。** 先成功打开 A，同一步关闭 A 并用非空但不存在的 RML 路径重开 A，另暂存一条合法效果。准备阶段拒绝，核对原窗口身份、焦点、遮罩、输入、步号、回调及播放代次。另在提交处注入不可恢复错误，按 [ADR-0018](../adr/0018-failure-recovery.md) 隔离受影响世界，禁止继续发布候选可见性或派发后续表现。修正后首次操作仅生效一次。

#### TD-026、027 · 双桥和回执

- **逐操作断言。** 用[脚本双桥](../architecture/presentation/script-bridge.md)的同一份操作声明逐项记录实际分派、输入、预期结果和观察点。至少对照材质参数设置与清除、Tween 暂停与定位、UI 绑定与解绑。比较组件值和可见输出。未支持须显式失败，不能计为功能通过。批校验末项失败时前缀无副作用。实例初始化或追加失败时不得写入虚假的成功回执。
- **跨轮消费。** 解释档和 Nano 执行同一脚本，提交后的可读轮查询并确认。核对状态、错误、操作序号、结果引用及代次。分多轮积累未确认回执，按基线 64 槽分别查第 1、32、33、64 条。第 65 条在表现接纳前显式拒绝，旧回执仍可查，权威步可继续。确认一条后再接纳一次，旧票据不能确认新请求。改变容量时同步测新边界。此处与 V17 单步效果命令限额分测。

### 交付程序与终审

先验证构建器和交付验证器能区分模板、编译产物及实际执行记录。以下单测无需启动交付程序。

```powershell
python -B -m unittest discover -s tools/project_builder -p "test_delivery.py" -v
python -B -m unittest discover -s tests/export -p "test_delivery_modes.py" -v
python -B -m unittest discover -s tests/web_host -p "test_delivery.py" -v
python -B -m unittest discover -s tests/final-review -p "test_final_review.py" -v
```

再从项目根目录独立验证通用宿主。将 `NOVA_CHROME` 设为本机 Chrome 可执行文件路径，保留命令输出与制品摘要。

```powershell
$env:NOVA_CHROME = "C:/Program Files/Google/Chrome/Application/chrome.exe"
python -B tests/web_host/verify.py --compiled --chrome "$env:NOVA_CHROME" --output (Join-Path $env:TEMP ("nova-host-" + [guid]::NewGuid()))
```

[Web 验证器](../../tests/web_host/verify.py)使用构建工具合成的 `WebHostProbe`，无需外部项目。`--package` 仅接受同一探针的已编译包，不接受游戏包。模板和生命周期检查只证明宿主路径，软件 WebGL2 结果不能作为硬件或真机证据。正式游戏验收另见[生产验证](PRODUCTION_VALIDATION.md)。

[M5 验收](../../specs/006-m5/plan.md)另收 GAME、CHECK 与设备记录。Web 验收附设备、浏览器版本、制品摘要、旋转及切前后台的同局输入，PROBE-08 附输入、DOM、设备代次和实际 GPU 帧。两项均需核对原始记录，不能从本地矩阵退出码推断。

### 终审注册表、批次和返回码

[终审器源码](../../tests/final-review/verify.py)按 `--tier` 选择累计范围，按 `--gate-mode` 决定返回条件。每次从 `tier_plan` 和 `ledger.suite_inventory` 核对本批计划、已执行数及未入批原因。当前 Release 清单有核心 8、平台 8、专项 6、工业化专项 19，共 41 个注册套件。本轮清单另有 78 个批次外入口，按 `covered_by_parent_suite=17`、`device_or_external_blocked=12`、`legacy_or_manual_probe=49`、`uncategorized=0` 分类。追加套件时重新计算。历史[终审记录](../../tests/final-review/evidence.md)只代表对应修订。

Release 的 Android 专项要求 `ANDROID_NDK_HOME` 指向 NDK 根目录，`NOVA_VMA_INCLUDE` 指向含 `vk_mem_alloc.h` 的锁定 VMA 目录。两档各编译 API 29 的 arm64-v8a 和 armeabi-v7a 探针。Vulkan 的 PAL 静态库必须委托给同一设备实例，最终动态库再核对交换链、呈现和按需加载入口。第二种 ABI 只用于兼容性测试，原生游戏仍交付 arm64-v8a。

导出回归独立核对七份测试签名模板，包含 Windows D3D12、Android 两档和辅助目标。许可清单再计入一份故意缺失许可的反例，合计八项。验证模板不会批准正式发行。原生候选的输入校验与构建方法见[打包说明](../packaging.md)。

- 按 `ci_tier` 与当前选集区分工程门禁、根构建和验证器。CTest 项、性能指标另计。
- 核对未入批原因，包含由上层用例覆盖、外部依赖阻塞、历史或手动运行。对移出范围的记录保留原编号和原因，禁止以父项通过推断子项已实跑。
- 新增入口必须注册或有可核对的归因。检查 `uncategorized` 为零，漏归类时阻止工程通过。

**清单检查。** 只读取当前源树，既不执行套件也不读取机器上的历史归档。目录须位于 GameEngine 的父目录外，每批独立且为空。检查三层计划和清单模式不能批准产品的反例。

```powershell
$review = Join-Path $env:TEMP ("nova-inventory-" + [guid]::NewGuid())
foreach ($tier in 'pr','nightly','release') {
    python -B tests/final-review/verify.py --tier $tier --gate-mode engineering --inventory-only --output "$review/$tier"
    if ($LASTEXITCODE) { throw "Inventory failed for $tier" }
}
python -B tests/final-review/verify.py --tier release --gate-mode release --inventory-only --output "$review/blocked"
if ($LASTEXITCODE -ne 2) { throw "Unexpected inventory verdict" }
$verdict = Get-Content -Raw -Encoding UTF8 "$review/blocked/inventory.json" -ErrorAction Stop | ConvertFrom-Json
if ($verdict.engineering_regression_gate -ne 'not_run' -or $verdict.product_release_gate -ne 'blocked') {
    throw "Inventory verdict does not match the expected fields"
}
```

**工程实跑。** 在仓外新目录冻结输入，用源文件清单与内容摘要核对批次身份。独占 GPU、浏览器与性能环境，Release 包含 C41 回归。2026-12-15 的 5 份仓外 M0/M1 历史归档仅供追溯，按 `historical_only` 分项记录实际核验结果。缺失或不匹配时在 `budget_audit.json` 和 `budget_audit.md` 保留原因，不代替本批测试，也不阻断本批工程判定。发行候选在另一个新目录以 `--gate-mode release` 执行。

```powershell
$batch = Join-Path 'C:/AA/.temp/NovaEngine' ("review-" + [guid]::NewGuid())
python -B tests/final-review/verify.py --tier release --gate-mode engineering --output "$batch"
if ($LASTEXITCODE) { throw "Engineering regression failed" }
python -B tests/final-review/verify.py --verify-archive "$batch"
if ($LASTEXITCODE) { throw "Archive verification failed" }
```

| 执行情况 | 工程字段 `engineering_regression_gate` | 产品字段 `product_release_gate` | 工程模式返回 | 发行模式返回 |
| --- | --- | --- | ---: | ---: |
| 仅审计清单且校验成功 | `not_run` | `blocked` | 0 | 2 |
| 工程门禁失败 | `fail` | `fail` | 1 | 1 |
| 实跑工程通过，产品仍阻塞 | `pass` | `blocked` | 0 | 2 |
| 目标条件，实跑工程通过且产品获准 | `pass` | `approved` | 0 | 0 |

**独立回读。** 将 `$batch` 指向完整实跑归档，以 `--verify-archive` 校验 `verify_evidence` 与 `batch_gate`。按报告中的路径留存原始文件，包含 `rhi/artifacts/diff_report.json`、`fuzz04/wasm/recovery.log`、`rhi_gles3` 与 `vulkan_android` 探针、`wasm-2d` 的四份 `.a`。缺件、摘要改变或跨批次拼接均须失败。回读成功仅证明归档通过工程证据校验。

清单模式读 `inventory.{json,md}`。实跑核对 `inputs.json`、`plan.json`、`budget_audit.{json,md}`、JUnit、原始日志与 `frozen_changes`。返回码语义以有效报告为前提，参数错误或进程异常也可能非零退出。无报告、修订不一致、选择范围不足、源码漂移或缺少同制品证据时不得晋级。

**当前产品放行仍阻塞。** 本地 `ledger()` 生成 `unreviewed` 记录，尚未接入独立批准输入。表中 `approved` 是判定条件。按 [ADR-0024](../adr/0024-four-platform-delivery.md)，产品放行须按目标平台（Windows、Android、iOS、Web 桌面及移动浏览器）逐项核对同一版本正式制品摘要、实测预算、真机/目标机验证、BLIND-03 独立作者盲测及独立发布审批记录（当前终审器代码仍以 Web 桌面/移动矩阵为主，Windows/Android/iOS 正式矩阵待随代码实施同步扩展）。复核 `gates.release_blockers`，工程成绩不得自动回填产品结论。缺证、摘要不匹配或未接入可信证据时均不得发布。

## 自有代码和第三方依赖的 STL 检查

[ADR-0012](../adr/0012-stl-boundary.md) 的源文本检查在 `check_docs.py` 中执行。只跳过根目录 `third_party/<包名>/` 中的上游代码。自有源文件、头、常用模板和受管文档中的 C/C++ 代码块直接引入受禁头、使用受禁类型或整体导入标准库时给出行号并退出非零。自有桥接和迁移实现放在受检目录，补丁应用后的新增代码同样按自有规范审查。根目录以外同名目录不享受豁免。外置生成物与第三方补丁差异单独核对。

允许类型特征、初始化列表、移动/转发和线程原语。检查器按禁用项匹配，未命中不等于正式批准。文本检查无法推断别名、宏展开、实际传递头或二进制归属。按[第三方接入规则](../third-party.md)补查编译参数、依赖文件、导出表及混合链接图。[基础库隔离实验](../../probes/foundation/evidence.md)分别验证自有公共头、容量及队列用例和私有 RmlUi 头。

基础隔离实验可在启用 Emscripten 的 x64 MSVC 开发环境执行 `python -B probes/foundation/verify.py --output <新仓外目录> --native-compiler cl --godot <固定上游目录> --rml-include <固定版本的Include目录>`。默认优先选择 g++。保留上游 SHA-256，纯 CRLF 文本在字节摘要不符时仅尝试还原为 LF，并同时输出两个摘要。混合换行、其他内容差异和缺少依赖证据均失败。自有头与私有桥分别生成依赖，原生与 Web 各保留两档链接图。缺少上游或 RmlUi 时必须保留对应跳过状态。

历史 M0 的纯自有空壳使用本机 MinGW GCC 15.1.0 和 Emscripten 3.1.41，编译加 `-nostdinc++`，链接加 `-nostdlib++`。驱动检查两端链接图及 Windows 导入，发现标准库归档、动态库或已知符号时失败。仅在此空壳实验使用这一整图拒绝规则。Foundation 的类型特征与原子操作需要正常的标准库头搜索。混合目标单列允许的第三方来源和增量，预编译库核对构建来源、调用约定和导入符号。

以下 PowerShell 反例只验证空壳的额外隔离选项，在 GameEngine 执行。编译应因缺少禁用头退出非零，依赖清单命令应退出 0，只有 C 兼容头与编译器基础头。

```powershell
$bad = Join-Path $env:TEMP ("nova-" + [guid]::NewGuid() + ".cpp")
Set-Content -Encoding ascii -LiteralPath $bad -Value '#include <vector>'
em++ -std=c++20 -nostdinc++ -fsyntax-only $bad
if ($LASTEXITCODE -eq 0) { throw "Unexpected acceptance of a forbidden header" }
em++ -std=c++20 -nostdinc++ -M probes/common/shell.cpp
if ($LASTEXITCODE) { throw "Dependency inspection failed" }
```

## C++ 格式与静态检查

在 GameEngine 目录按[编码规范](CPP_STYLE.md)检查手写代码。以下是 Windows PowerShell 下的 M0 示例。使用 clang-format 和 clang-tidy 18.1.8，两个程序与 Emscripten 均需在 PATH，WASM 命令假定使用 emsdk 默认的 `cache/sysroot`。每条工具命令预期退出 0。只读检查不改文件。

```powershell
clang-format --dry-run --Werror probes/common/shell.cpp
$sysroot = Join-Path (Split-Path (Get-Command em++).Source) 'cache/sysroot'
clang-tidy probes/common/shell.cpp --warnings-as-errors=* -- --target=wasm32-unknown-emscripten "--sysroot=$sysroot" -std=c++20 -fno-exceptions -fno-rtti -nostdinc++
```

[格式配置](../../.clang-format)和[静态检查配置](../../.clang-tidy)从源文件向上查找。复核配置时，在临时副本把带花括号的提前返回改成单行无括号形式，分别用 `--style=file:.clang-format` 和 `--config-file=.clang-tidy` 指定项目配置，预期两条检查均非零。检查不替代真实编译、链接和回放。其他目标使用各自的宏、包含路径和编译选项。

## M0 共用空壳 TEST-001-00

[历史驱动](../../probes/common/run.py)曾将宿主动态库和 WASM 成对回放，原命令要求已退出的原生目标，不纳入现行构建或回归。保留[实测记录](../../probes/common/evidence.md)、[输入日志](../../probes/common/input.json)、[回放协议](../../probes/common/replay.py)、[共用契约](../../specs/001-m0/contracts/README.md)和[依赖锁](../../probes/common/baseline.lock.json)供追溯。现行核心复测按上文 WASM 全开配置和 Runtime2D 入口执行。依赖变更另建基线，按修订核对原始输入、补丁、编译选项与缓存。

## 实现后的测试策略

| 层级 | 入口与目标 | 必须保留的负例 |
| --- | --- | --- |
| 编译和架构 | 依赖锁、公共头独立包含、目标直接依赖与三组链接图 | 故意加入禁用依赖，确认检查能发现 |
| 单元和契约 | 句柄池、阶段、输入、序列化、C99 Mock、装配与卸载 | 复用代次、短结构、缺函数、满队列、失败清理 |
| 组合和回放 | 纯模拟、布局壳、真实 GPU 分开。对照[二维回放及组合实验](../roadmap.md) | 首个坏 tick、过期回调、迁移末项失败、真后端差异 |
| 安全与鲁棒 | WASM ASan、UBSan、LSan 先自检，运行随机操作和损坏输入 | 保存种子、原始和缩减后的输入，修复后同条件复跑 |
| 真机与性能 | [NFR](../architecture/NFR.md) 与[验证标准 §4](../roadmap.md) 的逐目标样本 | 后台、低内存、冷启最慢次、启动失败、热降频和宿主终止 |
| 发布与恢复 | 发行包内容、来源与回退 | 包损坏、资源替换失败、配额不足，回退后再次启动和输入 |

每次运行预登记 [证据](../templates/EVIDENCE.md)。未执行记未测，环境缺失记阻塞，结果偏离记失败，必要证据齐全且断言满足才记通过。多种结果分行记录。修改工程入口脚本时，用[工程脚本检查](../packaging.md)加载项目配置指定的实际文件。固定 QA 夹具流程可从 [nova_qa](../../tools/qa_cli/nova_qa.py) 和[独立验证驱动](../../tests/authoring/verify.py)进入，按[专项记录](../../tests/authoring/evidence.md)区分夹具、真实运行时与未覆盖条件。

## 会话重建、纹理转交与表现帧复测

- 用 [Scene](../../engine/scene/tests/scene_tests.cpp)、[Runtime2D 输入事务](../../engine/runtime_2d/tests/test_input_transaction.cpp)、[帧采样](../../tests/diagnostics/test_frame_probe.cpp) 与 [GPU 读回](../../tests/diagnostics/test_diagnostics.cpp)分别复现同址重建、复用会话号、并行实例和同帧重用编号。拒绝旧请求后核对原状态及当前请求只生效一次。按在途数和本次用过的编号分别测满。零时长与缺测各自验证。
- [Null 图形后端](../../engine/rendering/rhi/tests/test_null.cpp)先预检，再于回收队列满时转交图像。重复预检、上传声明与提交均不得写入或发号。另查旧视图归还、设备丢失和有效命令。
- [Web 宿主](../../tests/web_host/verify.py)使用 `--compiled --chrome <Chrome 路径> --output <仓外新目录>`。检查生命周期、输入、输入法、表面、身份与关闭。另用 `--async-levels` 验证脚本关卡表与读取。真实项目单列脚本两档的网络故障、恢复和切关。核对模拟步、内核时钟和世界代次。
- Windows 开启 `NOVA_BUILD_LIVE_PROPERTY_D3D12`。分别在两个空目录运行 `nova_runtime_property_d3d12.exe <pso_prewarm.json> <shaders.nvsh> <buildId> --dump-rgba`，第二次追加 `--with-project-emitter`。分别以 UTF-8 保存标准输出为 `run.log` 并检查退出码。每档 263 张 640×384 RGBA 占 258,539,520 字节。用 `python -B tests/presentation/integration/verify_property_frames.py <默认目录> <发射器目录>` 复算画面、368 个时刻的时钟、粒子活动与暂停重画。发射器在视口外，可见特效另查 [VFX 实际绘制](../../tests/presentation/runtime_vfx/test_live_vfx.cpp)。

## 项目 PNG 图集复测

- 运行 `python -B -m unittest discover -s tools/project_builder -p "test_native_runtime.py"`，再对 `test_runtime2d_builder.py` 运行 `-k project_atlas -k full_png_decode`。用 [Web 宿主](../../tests/web_host/verify.py) 复测静态与解释模板、输入释放及异常分支。原生开启 Runtime2D 测试，执行 `ctest --test-dir <构建目录> --no-tests=error --output-on-failure -R nova_initial_project_texture_tests`，核对 4096 项、未知索引、回调重入、换图和重建设备。
- 按 [C08 测试](../../tests/project_shader_recovery/README.md#项目图集读回)运行 `--atlas-null`、`--atlas`。前者检查提交和版本，后者需要实际 D3D12，逐帧核对主视口和离屏图的颜色。用未改动项目重导时还须按实际纹理、索引、采样器和显式 UV 分开核对图片及绘制数据。

## 骨骼挂点、热重载与 iOS 归档

1. 分别从 [P03](../../tests/presentation/P03/CMakeLists.txt) 和 [P16](../../tests/presentation/P16/CMakeLists.txt) 建立独立构建目录，设置 `-DNOVA_ENABLE_SPINE=ON`，不指定厂商目录。执行 `p03_spine_tests` 和 `nova_p16_spine_tests`，同时运行两个公共头检查。参考实现覆盖 32 次拒绝、满表重试、失效代次、冻结与停发、单页到双页换代，以及异步结果的资源身份检查。
2. 启用获批的官方实现，在含 UI、Runtime2D 与表现集成用例的构建中执行 `ctest --test-dir <构建目录> --no-tests=error -V -R runtime_spine`。先查真实骨架的歧义键，再看版号 1、2、1 对应三个比例和三组页纹理的读回。另行执行 `nova_runtime_spine_app_tests <catalog.npac> <payloads.nbl>`，传入含武器和特效的项目。第 14 个请求使用不存在的骨骼，必须拒绝且不返回句柄，先前插层和单个特效保持有效。此处为 NullDevice 应用回归，硬件另查。
3. 用 `python -B -m unittest discover -s shells/ios -p test_export_ios.py` 复核两种配置、切换缓存和源码变动。对 `tools/project_builder` 同样运行 `test_toolchain_lock.py` 和 `test_web_spine.py`。按 [N03 归档指南](../../shells/ios/README.md#官方骨架扩展)在受控 Mac 另验实装和签发。

## Web 编辑操作回归

用 [Web 输入法用例](../../tests/web_host/ime.cjs) 对实际导出的宿主执行单发、成对和不可取消的编辑事件，并保留换窗、失焦、依赖不可用和错误代次的反例。用 [UI 原生用例](../../tests/ui/test_ui.cpp) 的 FONT-06 验证 `A`、回车、数字键盘回车和输入法提交 `B` 最终仅含两个换行。输入法组合期间和快捷键不要再插入换行。浏览器在单行和多行控件中各核对选区、光标、物理键、软键盘编辑事件、关闭与同名重开。手工输入法、自动化键盘事件和合成 DOM 事件分开记录。
