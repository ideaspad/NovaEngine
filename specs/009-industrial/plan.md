# SPEC-009 各里程碑共用的质量要求

[验收场景](spec.md) · [任务](tasks.md) · [子项](work.md) · [证据模型](data-model.md) · [边界](contracts/README.md) · [取舍](research.md)

按[当前实施顺序](../implementation.md)分批交付。[工作包](tasks.md)维护角色与写入范围，[子项](work.md)维护前置、交付物和证据。各组按相同尾号关联 FR-009、TEST-009 和 TASK-009。原批次记录保留，退役后的覆盖按 [ADR-0022](../../docs/adr/0022-showcase-regression.md)复核。

## TASK-009-08 至 11 交接与认领

**实施边界**　以[子项表](work.md)的交付和反例两列确定本轮工作量。模块文档说明这些路径的实现方法及上下游契约。只加固已有核心能力并接通已存在的实现。模块文档中的其他候选接口、扩展能力与远期目标不自动进入本轮。原验收主项只用于追溯，若其场景依赖已移出的内容，单独登记外部缺证。

**首次分派**　先开 08。C01、C02、C03、C04、C05、C07、C08、C11、C12、C19、C22、C23 各领 -01。C26-01 虽无前置，尚有范围冲突。其余按子项实际依赖放行。每次分派重查实时看板。

| 工作包 | 允许写入的分组 | 本轮核对到的原占用与交接 |
| --- | --- | --- |
| 08 | C01–C23，跳过 C17 | 私有实现和共享装配。C20、C22 只读 Web 模板，提交所需的输入与反例给 C25 |
| 09 | C24 | [TASK-005-02](../005-m4/tasks.md) 占用开发观察目录 |
| 10 | C25 | [TASK-005-10](../005-m4/tasks.md) 占用构建器、导出与模板，含 EXPORT-04、REL-04。C25 接管表列的六个模板，按 C22-01 冻结的输入交付可配套启用的模板，C22-03 再联验 |
| 11 | C26 | [TASK-006-03](../006-m5/tasks.md) 占用终审目录。释放后即可先做 C26-01 |

交接时由原负责人交回差异、现有证据与剩余工作，协调人核实原包和子项均已释放交叉路径，或与原负责人共同明确拆分到互斥范围并同步父子表。保留原状态与历史结论，禁止为解锁而代签 Done。等待时仅做只读核查。

1. 集成负责人先核对实际占用，记录源码根目录、文件清单、内容摘要、已有差异和范围。按[协作流程](../../docs/engineering/COLLABORATION.md)登记[父包](tasks.md)的一位协调人，仅由其合并看板、交接和证据索引。父包状态与实际开工同步。
2. 从[最早批次](../implementation.md)选出前置已交回且范围空闲的行，在[子项表](work.md)登记负责人、状态和证据入口。每名实施者只领一行，由协调人核对[覆盖表](../coverage.md)同名组的目录、独占资源和未提交差异。已有改动先与原负责人核对。已移除的验证路径、示例与 Showcase 不在写入范围内。
3. 上游交给下游明确的调用入口、有效期、错误与重试行为、对应版本及失败输入。下游先回放最小反例。上游拒收或证据与版本不符时保留阻塞并继续其他独立子项。需要改变公共 API、ABI、依赖方向或预算时，先回到变更评审。
4. 逐项按[完成标准](../../docs/engineering/DEFINITION_OF_DONE.md)核对[证据记录](../../docs/templates/EVIDENCE.md)。C26-02 由未承担被审实现的复核人执行。子项交付、领域成熟度和产品放行分别判断。

### 发给实施者的任务说明

> 认领协调人分配的一个 C 子项。先读 AGENTS.md、当前交接、该行链接的模块实施决定、覆盖表同名组和依赖证据。核对源码与已有修复，记录首个未满足条件。只在本组范围内实施，保留并发改动。交回基线、变化文件、正例、原始反例、恢复后的首次操作、成本变化与未覆盖项。不要复建示例或新增功能。跨组调用点只交契约与失败输入，由对应组接线。已满足目标则交同版复核记录，无需制造代码差异。

### 需要双方验收的交接

- C19 把稳定字段标识、类型与版本交给 C15、C20、C21。C12 的资源身份与发布代次供 C13、C18、C25 使用。C13 → C15 → C16 逐级保留旧语言、旧树及焦点，最终由 C22-03 验证整批切换。
- C22-01 固定入口选择。C03、C04、C06 分别交回归并、时钟和结构提交边界，C22-02 将其并入同一模拟步。C23 交回诊断字段与丢弃行为，C24 消费只读记录。
- C25-01 接收 C20 的静态宿主字段与 C23 的构建身份定义后落实构建校验，按本代契约同步重建读写端，交 C22-03 同版启用。涉及构建器的改动仍由 C25 负责人处理，候选失败时继续使用同代有效活动集合，无有效集合则拒启。C08 的变体清单由 C25 验证，C22-04 复核实际帧命中。C07、C09、C10 的设备、通道与批次证据在此汇合。
- C22-05 检查联合启动、恢复与再启动。C26-01 先校准判定程序，C26-02 对同一制品重跑，不得用专项通过覆盖组合失败。

### 每组的首个验证入口

在 GameEngine 下执行 `python -B <脚本> <目录前参数> <仓外独占输出目录>`。先检查该脚本的帮助与工具依赖，隔离缓存、输出和独占环境。这里只列首个入口，验收还须覆盖子项指定的失败与恢复行为。若现有验证缺少断言，由实施者在所属范围补齐并保留原始失败输入。

| 分工 | 关联验收项 | 脚本 | 目录前参数 |
| --- | --- | --- | --- |
| C01 基础容器 | SUST-01 | [`tests/harden_containers/verify.py`](../../tests/harden_containers/verify.py) | `--output` |
| C02 分配域 | BUD-02 | [`tests/memory_domains/verify.py`](../../tests/memory_domains/verify.py) | `--output` |
| C03 调度与归并 | WIRE-02 | [`tests/job_stress/verify.py`](../../tests/job_stress/verify.py) | `--output` |
| C04 固定步内核 | FIX-03 | [`tests/harden_kernel/verify.py`](../../tests/harden_kernel/verify.py) | `--output` |
| C05 宿主服务 | FIX-06 | [`tests/harden_pal/verify.py`](../../tests/harden_pal/verify.py) | `--output` |
| C06 实体与结构提交 | FIX-01 | [`tests/scene_stress/verify.py`](../../tests/scene_stress/verify.py) | `--output` |
| C07 设备与编码 | WIRE-04 | [`tests/harden_rhi_null/verify.py`](../../tests/harden_rhi_null/verify.py) | `--output` |
| C08 变体与预热 | WIRE-05 | [`tests/wire05_shader_prewarm/verify.py`](../../tests/wire05_shader_prewarm/verify.py) | `--output` |
| C09 通道编译 | WIRE-03 | [`tests/wire03_rendergraph_2d/verify.py`](../../tests/wire03_rendergraph_2d/verify.py) | `--output` |
| C10 保序编批 | BUD-03 | [`engine/rendering/renderer_2d/verify.py`](../../engine/rendering/renderer_2d/verify.py) | `--output` |
| C11 视口与相机 | WIRE-06 | [`tests/harden_camera2d/verify.py`](../../tests/harden_camera2d/verify.py) | `--output` |
| C12 资产与上传 | DATA-01 | [`tests/data01_cook_runtime/verify.py`](../../tests/data01_cook_runtime/verify.py) | `--output` |
| C13 语言快照 | DATA-02 | [`engine/localization/verify.py`](../../engine/localization/verify.py) | `--output` |
| C14 事件与动作 | FIX-05 | [`tests/harden_input/verify.py`](../../tests/harden_input/verify.py) | `--output` |
| C15 界面桥接 | DATA-03 | [`tests/ui/verify.py`](../../tests/ui/verify.py) | `--output` |
| C16 窗口交互 | DATA-04 | [`tests/ui_window_stack/verify.py`](../../tests/ui_window_stack/verify.py) | `--output` |
| C18 特效池 | DATA-06 | [`tests/vfx2d/verify.py`](../../tests/vfx2d/verify.py) | `--output` |
| C19 元数据 | WIRE-07 | [`tests/wire07_generated_bindings/verify.py`](../../tests/wire07_generated_bindings/verify.py) | `--output` |
| C20 脚本上下文 | FIX-02 | [`tests/reload_dascript/verify.py`](../../tests/reload_dascript/verify.py) | `--output` |
| C21 扩展宿主 | SUST-03 | [`tests/sust03_compat_migration/verify.py`](../../tests/sust03_compat_migration/verify.py) | `--output` |
| C22 运行时集成 | WIRE-01 | [`engine/runtime_2d/verify.py`](../../engine/runtime_2d/verify.py) | `--out` |
| C23 结构化诊断 | SUST-04 | [`tests/sust04_crash_diag/verify.py`](../../tests/sust04_crash_diag/verify.py) | `--output` |
| C24 开发观察 | PILOT-03 | [`tests/harden_ai_probe/verify.py`](../../tests/harden_ai_probe/verify.py) | `--output` |
| C25 离线导出 | C25-01 | [`tests/export/verify.py`](../../tests/export/verify.py) | `--output` |
| C26 工程门禁 | C26-01、C26-02 | [`tests/final-review/verify.py`](../../tests/final-review/verify.py) | `--tier release --gate-mode engineering --inventory-only --output` |

- C01 另按 [SUST-01](../../tests/sust01_container_san/verify.py) 复核检测档与活性自检。C07 的 Null 结果只证明接口行为。C09、C10 的正式消费由 C22-04 验收。C20 另核[静态档](../../tests/dascript_aot/verify.py)，C22-03 另核[通用宿主](../../tests/web_host/verify.py)。
- C25-01 另跑 `python -B -m unittest discover -s scripts -p "test_publish_recovery.py"`，覆盖原子恢复与目录重叠拒绝。
- C26 表内命令仅清点输入。C26-01 另跑 `python -B -m unittest discover -s tests/final-review -p "test_*.py"`，复核窗口栈 WASM 三档和错档拒绝。C26-02 去掉 `--inventory-only` 做同版工程复核，独立回读当批归档，单列产品缺证项。
- 协调人每次合并认领记录后执行 `python scripts/check_docs.py`、`python -B -m unittest discover -s scripts -p "test_*.py"` 和 `python -B scripts/board.py --phase IB`。核对退出码、上游、范围和占用后再给下一项放行。

## 如何选用

在[里程碑计划](../implementation.md)中确定本次要交付的结果后，根据改动选择下表适用的要求。IA–IE、IG 保留原任务编号及证据位置，作为 M0–M5 各次交付的复核依据。实际前置关系取工作包和子项登记的并集，历史范围变化按[迁移规划](../retired-0020.md)处理。只在[25 领域交付总表](../../docs/engineering/PRODUCTION_READINESS.md)汇总领域结论。

| 要求与原任务组 | 何时适用 | 本次交付须提供的证据 |
| --- | --- | --- |
| IA · FIX | 改变固定步、世界替换、输入或错误处理 | FIX-01 至 06 对应的失败输入、原回归、重试后的状态和副作用次数 |
| IB · WIRE | 改变运行壳、模块装配或正式调用路径 | 由实际入口追到玩法结果、提交帧及恢复后的输入，专项适配器的结果单列 |
| IC · DATA | 改变项目内容、资产依赖、UI、本地化或 VFX | 修改配置后的可见变化、坏资源拒载及旧局下一次操作。DATA-05 已移出 |
| ID · BUD | 改变包体、启动、内存或帧成本 | 对照一致负载，记录制品摘要与逐次样本。桌面和移动浏览器分列超限与未测 |
| IE · SUST | 改变容器、插件、版本、长期运行行为或诊断 | 提交同代装卸、错配拒载、状态交接失败与恢复记录。整机长稳使用 ID 冻结的基线 |
| IG · PILOT | 验证独立作者能否使用公开工具交付项目 | 保留完整盲测分母，隔离隐藏断言，关联同一局的输入与画面。按目标结合 AUD-01 提出放行建议 |

## 核心交接与产品条件

- **可独立推进**　按[原任务](work.md)使用现有模块边界、已有验证入口和合法输入复核。输出可由[统一证据记录](../../docs/templates/EVIDENCE.md)承载，保留环境、最早分歧、失败后状态、恢复后首次操作与成本。没有合适输入时先交源码分析，明确未测范围。
- **后续产品条件**　GAME-01/02、PILOT-01 至 04、真实游戏 BUD、SUST-02 和 FINAL 等在具备独立调用方制品及相应环境后另行判断。沿用[原规程](../../docs/engineering/PRODUCTION_VALIDATION.md)，不指派核心研发制作游戏。桌面及移动浏览器真机冷启和长稳、独立作者盲测、独立发布审批缺证均阻塞产品放行。
- **回退与复核**　公共布局、默认配置、依赖方向或预算若要变化，按 [RFC 规则](../../docs/rfc/README.md)明确受影响消费者和重新生成范围。按 [ADR-0030](../../docs/adr/0030-pre-release-iteration.md) 全量重建本代产物，不要求加载、迁移或退回前版。不得用恢复已退役工程、切换到旧平台或降低判据替代验证。

## 并发约束

C 组按[覆盖表](../coverage.md)行内范围执行，同组串行，互不相交的不同组按依赖并行。C22 独占共享装配，C25 独占构建器，C26 独占终审脚本与本地门禁。与原 IA、IB、IC、ID 等工作存在范围交叉时先串行交接。IA、IB、IC 和 ID 共用 Runtime2D，建议按此顺序交接。C25 与其他组共享模板或构建器时，由 C25 统一写入。先只读核对驱动和快照。共享位置由上游交回变更范围、失败反例和基线后，再交下游。模板、清单与验收表由集成负责人串行合并。硬件、主测机和独立作者按资源名独占。

M5 的 GAME、CHECK、REG 和 AUD 在原任务表引用相应的复核结果。AUD-01 可使用已有输入开展审查，无需等待 PILOT-04。PILOT-04 再引用 AUD-01 的结论，避免循环依赖。每次合入前重跑受影响消费者和文档检查，失败保留同代活动集合及首次差异。缺少设备时保留对应缺口，独立工作可继续。
