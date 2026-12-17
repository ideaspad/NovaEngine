# 工程欠项与风险

2026-12-17 按[本地工程验证范围](../adr/0023-drop-remote-ci-repro.md)更新。以下区分专项记录、交付缺口与关闭条件。历史修复见[修复记录](../../reports/2d-repair.md)。关闭时补实际日期、同条件复测和复核人。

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

## 历史反例与待复核项

- [工业化审计 REC-01 至 REC-05](AUDIT_20261216.md) 按首次触发的源码和输入留档。并发修订后逐项记录当前摘要、原输入重放、恢复后首次有效操作及独立复核。已修改但未按原条件复测的项保留待复核，历史失败不直接推断为当前缺陷。
- [终审](../../tests/final-review/verify.py) 当前 Release 计划为 41 个验证器、4 项自检、1 档根构建（`wasm-2d`），共 46 项（另 47 个批次外入口全部结构化分类、`uncategorized=0`）。清点、完成工程回归、批准产品分别判读。按[交付规程](../operations/DEPLOYMENT.md)核对同批 `plan.json`、`budget_audit.json` 与发布阻塞原因，禁止用旧批次结果补齐新增项。
- [性能基线](../../ci/perf_baseline.json)与[比较器](../../ci/perf_regression_gate.py)当前按已落地的 2 组 14 项核心 WASM 引擎指标执行（历史 MinGW 指标归档于 `archived_adr0021_native_metrics`）。仍缺同环境连续批次的原始样本与趋势、回归阻断实测，以及按 [ADR-0024](../adr/0024-four-platform-delivery.md) 确立的 Windows、Android、iOS、Web 四平台各自独立性能/内存基线与原生运行壳/导出重建项（历史 [ADR-0021](../adr/0021-drop-native-windows.md) 曾删除 `tests/asan_native/` 及 Win32 运行壳，Windows 原生 Sanitizer 与 iOS 构建/真机链路均待补建；`SUST-01` 当前已通过 [WASM 检测入口](../../tests/sust01_container_san/verify.py) 的 Release/ASan/UBSan/LSan 7 项 LIVE 负例与 788/788 零泄漏校验，`blockers=[]`）。

复核入口为 [任务索引](../TASKS.md) 和 [验证标准](../roadmap.md)。技术风险被证实后保留最小反例、修复责任和同条件复测，不能以改名关闭。
