# 工程欠项与风险

2026-12-18 补充[正式游戏运行链复核](#正式游戏运行链复核)。从[派工顺序](WORK.md#正式游戏运行链派工)领取原工作包，按[复测用例](TESTING.md#正式游戏运行链复测)交证。沿用[本地工程验证范围](../adr/0023-drop-remote-ci-repro.md)。历史修复见[修复记录](../../reports/2d-repair.md)。关闭时补实际日期、同条件复测和复核人。

| 编号 | 类型与影响 | 责任角色 | 关闭条件 |
| --- | --- | --- | --- |
| TD-001 | [脚本与界面](../../tests/e2e_script_ui/evidence.md)已有集成，依赖预检沿用本机归档 | 构建 | REG-01 在本地隔离副本中从冻结源码构建，交付依赖摘要、工具版本及独立复核记录 |
| TD-002 | [Shader 回读](../../probes/shader/evidence.md)与 [CHECK-01 正式合批](../../tests/check01_batcher_gpu/evidence.md)已分别留证，后者记录 Vulkan 和 WebGL2 重建前后零像素差 | 图形 | 复核专项原始数据，在交付程序重验逐批绑定、设备失效及下一帧恢复，分列实际帧成本 |
| TD-003 | [桌面样本](../../probes/cost/evidence.md)有逐次冷启超限，移动浏览器待测 | 平台 | 按[范围迁移规划](../../specs/retired-0020.md)对同一 Web 包分设备留存冷启、驻留、交互及长稳原值 |
| TD-004 | [封存 C41](../../tests/c41_swap/evidence.md) 已在 Chrome 验证零前端换包 | 脚本 | 独立作者复现新规则、拒载和回滚，再按设备复验同壳启动和峰值，保留原失败样本 |
| TD-005 | [无头、渲染及纯基础配置](../../reports/2d-repair.md)已有本地验证 | 架构 | REG-01 复查公共头双向包含、首槽和旧代、直接依赖及最终链接，单列 [RFC-0005](../rfc/0005-entity-handle-unification.md) 的决策状态 |
| TD-006 | 待决定，发布能力与 SDK 兼容年限 | 产品与发布 | 逐渠道依据、版本协商、真实外部消费者和明确适用范围 |
| TD-008 | [CHECK-04](../../tests/check04_job_gameplay/evidence.md)有独立玩法模拟与排空证据。正式玩法是否消费工作线程的真实结果仍待验 | 基础设施 | 在实际交付游戏中对照 0、1、多个工作线程，核对逐步摘要、帧耗、取消和排空，失败后可继续且无迟到写入 |
| TD-009 | 待验证，第三方私有桥和运行库成本 | 脚本、UI 与构建 | 独立消费者、真实绑定、异常恢复和组合成本有同构建证据 |
| TD-010 | M5 自带游戏和专用验证器已退役。同一签名制品、两款独立游戏及独立作者验收仍待补齐 | 构建与玩法 | 按 [M4](../../specs/005-m4/work.md) 的 PKG-05、EXPORT-10 核对 Web 入口。由 GAME-01、GAME-02 验证从空目录制作、同一制品内脚本、中文交互、VFX、GPU 画面与失败恢复 |
| TD-011 | 先复制后检查预算为历史反例。[CHECK-02](../../tests/check02_asset_evict/evidence.md)记录满载瞬时超调降至 0 B、4,096 项一次扫描。[CHECK-03](../../tests/check03_bundle_peak/evidence.md)覆盖 NullDevice 双包驻留与逐点 OOM | 资产与内存 | 保留原始超调与同条件复测，在同一冻结批次复核并发取消、持锁时间、旧租约和真实设备资源回收、回滚及重试 |
| TD-012 | [PROBE-08](../../tests/probe08_gpu/evidence.md)已有 GPU 截帧专项。[软件截图](../../tests/authoring/evidence.md)与预设回合未覆盖独立作者盲测 | 工具与验证 | 复核同一会话实际 GPU 帧与 DOM 关联、Shipping 排除 Probe，BLIND-03 保留真实独立回合、失败、超时和人工介入分母 |
| TD-013 | 历史桌面 WebGL2 对照仅记录帧回调间隔，目标设备实际呈现仍待核验 | 性能与验证 | BENCH-04、DEVICE-03、REG-02 分列实际呈现、逐帧 CPU、掉帧和长稳。缺少呈现时间戳时保留未测 |

## 正式游戏运行链复核

基线 `7a737b2`，对应 PRD-003、005、006、007。以下均开放，优先级只用于安排本轮开发。**源码差异**表示能直接核对的调用或容量差异，**待复现**表示需要在正式入口验证的后果，**待测**表示没有足够数据判断收益或退化。复核时先比对当前版本，保留首次失败或排除该风险的证据。沿用[架构一致性](../adr/0025-architecture-consistency.md)和[失败恢复](../adr/0018-failure-recovery.md)的唯一责任边界。

| 欠项 | 基线事实与风险 | 关闭所需的正式结果 |
| --- | --- | --- |
| TD-014 · P1 整帧预检 | [Renderer2D](../../engine/runtime_2d/renderer_2d.cpp#L3509) 未传计划上传和预检句柄，[执行器](../../engine/rendering/core/render_pipeline.cpp#L3348) 仅在句柄有效时做整帧设备预检。后段拒绝前已有写入的风险待复现 | 正式多段帧预先可知的坏尾零写零提交。执行中故障保留成功前缀，热路径不重复上传 |
| TD-015 · P1 内容有效范围 | [SeedTextureInTracker 和 SeedBufferInTracker](../../engine/runtime_2d/renderer_2d.cpp#L988) 会登记完整初始化。[外部资源入口](../../engine/runtime_2d/renderer_2d.cpp#L3498) 缺实际写入范围证明，需验证能否拦截未初始化读取 | 外部导入、局部更新和重建均只承认真实有效范围。计划写入只服务本帧推演，失败不污染已提交状态 |
| TD-016 · P1 窗口事务 | [逐项执行窗口操作](../../engine/runtime_2d/runtime_app_sim.cpp#L1968) 后可能在同一步失败。[回滚](../../engine/runtime_2d/runtime_app_sim.cpp#L2966) 恢复动作队列，窗口等已发布副作用待复现 | 失败步无可见更改或外发回调，恢复后同一输入仅生效一次 |
| TD-017 · P1 脚本输入 | [运行时](../../engine/runtime_2d/runtime_app_internal.hpp#L59) 每步 32 条，[Nano 宿主](../../templates/web/runtime2d_nano_aot_host.cpp.tmpl#L298) 与[脚本数组](../../templates/web/runtime2d_nano_aot_module.das#L387) 只有 16 条。容量差异已确认，连续失败待复现 | 解释档与静态档使用相同的入站动作上限、字段和顺序，余项有序，失败后可重试 |
| TD-018 · P1 Web 恢复 | [宿主](../../templates/web/runtime2d_host.js.tmpl#L3060) 支持同代显式重试，[模拟测试](../../tests/web_host/check.cjs#L468) 已覆盖。正式浏览器首次重建失败后如何触发恢复待验 | 从交付页面可达重试，保留已提交步，完整首帧后第一次操作成功。可由宿主或用户触发 |
| TD-019 · P1 项目材质 | [Web 构建器](../../tools/project_builder/nova_builder/pipeline.py#L2394) 明确拒绝非空项目 shaderPasses。[读端](../../engine/runtime_2d/renderer_shader_v2.inc#L61) 校验内置组合，[精灵路径](../../engine/runtime_2d/runtime_app_render.cpp#L229) 按混合选管线 | 接续 TD-002，实际导出项目着色器，同混合不同材质的绑定与像素可区分，重建后首绘正确 |
| TD-020 · P2 物理通道 | [正式绘制](../../engine/runtime_2d/renderer_2d.cpp#L505) 使用自管通道的 Record，[RecordDraws](../../engine/rendering/renderer_2d/batcher2d.cpp#L1182) 可供图内绘制。实际通道数待测 | 路径 A 在可合并时单通道，B/C 保留必要边界，逐帧核对像素、通道和提交 |
| TD-021 · P2 Vulkan 等待 | [WriteBuffer](../../engine/rendering/rhi/backends/vulkan/vulkan_device.cpp#L682) 调用对最近提交的等待。是否阻塞及损失待测 | 无关的空闲目标不依赖全局上一提交完成，在途范围仍安全。交 Android 真机等待和帧时数据 |
| TD-022 · P2 UI 内存 | [Geometry 槽位复用](../../engine/ui/rmlui_render_bridge.cpp#L784) 已有有界查找。动态尺寸下容量和帧尾成本待测 | 对照同一交互，交容量曲线、查找成本、P99、长稳和关窗重开结果 |
| TD-023 · 跨端复核 | G16、N00–N04 的旧登记有时间边界。[iOS 开发包](../../reports/ios-N03-device.md) 已有 iPhone 12 记录，基线为 `8195e75` 加本地修改。当前同版覆盖待补 | 接续 TD-003、010、013。按[原平台矩阵](RENDERING_ACCEPTANCE.md)逐端留证，未测项保留阻塞，集成负责人核实后同步交接与原台账 |

## 历史反例与待复核项

以下平台进度和统计均为 2026-12-17 的记录。原生宿主、iOS 构建与真机链路已有后续实现，见表现台账交接（`specs/presentation-work.md`）和 TD-023。复核时按本代制品补差，保留历史失败与原始分母。

- [工业化审计 REC-01 至 REC-05](AUDIT_20261216.md) 按首次触发的源码和输入留档。并发修订后逐项记录当前摘要、原输入重放、恢复后首次有效操作及独立复核。已修改但未按原条件复测的项保留待复核，历史失败不直接推断为当前缺陷。
- [终审](../../tests/final-review/verify.py) 当前 Release 计划为 41 个验证器、4 项自检、1 档根构建（`wasm-2d`），共 46 项（另 47 个批次外入口全部结构化分类、`uncategorized=0`）。清点、完成工程回归、批准产品分别判读。按[交付规程](../operations/DEPLOYMENT.md)核对同批 `plan.json`、`budget_audit.json` 与发布阻塞原因，禁止用旧批次结果补齐新增项。
- [性能基线](../../ci/perf_baseline.json)与[比较器](../../ci/perf_regression_gate.py)当前按已落地的 2 组 14 项核心 WASM 引擎指标执行（历史 MinGW 指标归档于 `archived_adr0021_native_metrics`）。仍缺同环境连续批次的原始样本与趋势、回归阻断实测，以及按 [ADR-0024](../adr/0024-four-platform-delivery.md) 确立的 Windows、Android、iOS、Web 四平台各自独立性能/内存基线与原生运行壳/导出重建项（历史 [ADR-0021](../adr/0021-drop-native-windows.md) 曾删除 `tests/asan_native/` 及 Win32 运行壳，Windows 原生 Sanitizer 与 iOS 构建/真机链路均待补建；`SUST-01` 当前已通过 [WASM 检测入口](../../tests/sust01_container_san/verify.py) 的 Release/ASan/UBSan/LSan 7 项 LIVE 负例与 788/788 零泄漏校验，`blockers=[]`）。

复核入口为 [任务索引](../TASKS.md) 和 [验证标准](../roadmap.md)。技术风险被证实后保留最小反例、修复责任和同条件复测，不能以改名关闭。
