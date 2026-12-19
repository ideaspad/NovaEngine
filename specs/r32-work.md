# R32 任务台账

[本轮交接](../reports/r32-status.md) · [25 领域复核](../reports/r32-domains.md) · [分包与依赖](rendering-plan.md) · [验收矩阵](../docs/engineering/RENDERING_ACCEPTANCE.md) · [原派工记录](rendering-work.md)

## R32B 补验

在 R32 的签名包上补测 TD-017 与 TD-018。Nano 同步收到 17 条 UI 动作后，重试三次仍停在原 tick。Web 页面恢复失败后无可用的重试入口。两项均按缺陷处理。由 contracts32、web32 分别修复，desktop32 独立验证恢复交互，nova-8449 重新冻结并负责同批回归。R32 的记录继续保留，R32B 单独计数。N04 及各领域的 L4 审批保持原状态。

## 入口与分工

2026-12-18 启动。基线 `7a737b2cc6a06e6b2f9a20aa33ccbf18d2ce3c23`，初始主工作区干净。已合入 Mac 的 iOS 修复 `0a2a66f` 和后续 UI 几何缓存复用修改。R32 以此提交为起点，后续源码和制品按各自的实际摘要登记。

用户指定先同步文档与台账，再推进 N04 和 25 领域 L4 复核。Windows 集成负责人 `nova-8449` 汇总本机结果和交接，项目负责人在 Mac 验收 N03 与 iOS Safari。此表记录进度和下一次交付条件，任务状态不授予写权。按[协作规程](../docs/engineering/COLLABORATION.md)查询 `python -B scripts/agent_claims.py list --legacy` 并预约准确路径和独占资源。保留原 Review 登记与历史 45 项任务、461 个执行单元。

## WP 与 G 工作包

下表以原编号追踪。旧表的 G16 暂停、WP-14 和 N00–N04 尚未开始均为早期排期。R31 已有工程结果，复核按实际运行版本区分。原批次签字与 R32 验收分别登记。

| 编号 | 已有依据 | R32 复核责任与交付条件 |
|---|---|---|
| WP-00、G00、G01 | 分包和共享接口已有约定，Android 最低版本按 [ADR-0028](../docs/adr/0028-android-vulkan11.md) 更新 | 集成负责人核对目标与验收条件，保留架构和预算边界 |
| WP-01 至 WP-06、G02–G05 | 原台账标为 Done，Gate A 在原批次通过 | 基础库、运行时、设备与资产维护人复核受影响的接口、状态和恢复 |
| WP-07 至 WP-10、G06–G12 | 原专项已有通过记录。G11 后续修正高 DPR 字形与几何容量复用，G12 新增 Metal 目标校验 | 渲染、UI 和工具维护人复验 Shader 消费、恢复、几何容量与多端导出。保留错误输入 |
| WP-11 至 WP-13、G13–G15 | Runtime2D、脚本双档及 Web 宿主已接入。iOS 文本输入和表面恢复后续有变更 | 运行时与平台维护人复验脚本、HUD、光标、输入恢复与首个可见交互帧 |
| G16 | R31 桌面 Chrome 解释器和 Nano AOT 各 11 项通过，各 70,000 帧、3,000 次重开。红米 Chrome 三档启动与恢复通过，31 分钟长测为 R30 Nano AOT | Web 验证人按 [RFC-0012](../docs/rfc/0012-p0-lean-playable-web-core.md) §5 复核同版签名包。桌面、Android Chrome 与 iOS Safari 分列，保留尺寸预算及长稳缺口 |
| WP-14 | R31 工程回归 46/46，性能 14/14，归档重放与输入核对通过。发布门禁当时为 BLOCKED，18 项待复核 | 集成负责人在 G16 后汇总冻结输入、完整工程回归、性能门禁和独立复核，保留失败记录，交回资源 |

## N00–N04 交付顺序

| 编号与前置 | 已具备的开发证据 | R32 责任与未决条件 |
|---|---|---|
| N00 · WP-14 | 已有四端目标、离线图形工具和原生导出入口。R31 干净构建包含 WASM、Android NDK 与 Runtime2D | 平台集成与构建器维护人冻结引擎、同一仓外游戏、工具链和目标清单，核查错误目标拒绝路径，保留 WASM 与 NDK 回归 |
| N01 · N00、G07、G13 | R29 红米 Android 11，GLES3 与 Vulkan 1.1 直装和通用开发包实跑。Vulkan 五次前后台恢复通过 | Android 维护人用同源工程重建两档 APK、AAB 及派生包，逐包核验签名、实际后端、画面、前后台、输入与长稳。按[版本矩阵](../docs/engineering/RENDERING_ACCEPTANCE.md#android-vulkan-版本覆盖)补同包完整 1.3 与缺增强能力设备对照，交 N04 复核。预旋转警告另列。[RFC-0017](../docs/rfc/0017-android-vulkan-capabilities.md) 候选组合待评审 |
| N02 · N00、G07、G13 | R29 Win32/D3D12 独立窗口、游戏与 20 次新进程启动通过，早期设备移除有独立诊断 | Windows 维护人重建同版原生包，核验 DPI、表面替换、设备丢失恢复、Debug Layer、GBV、DRED 和原生内存。未启用的调试层不计通过 |
| N03 · N00、G07、G13 | [iPhone 12 开发包复验](../reports/ios-N03-device.md)通过，基于 `8195e75` 加 Mac 侧修改。AOT 与 QA 两个项目和 N04 同源游戏分列 | 按 [N03 分包](metal-plan.md)和 [A0–A8](../docs/engineering/RENDERING_ACCEPTANCE.md#ios-metal-兼容性)复核。Windows 提供同版输入和主机检查。项目负责人在 Mac 提交工具链锁、IPA 与签发摘要、dSYM、真机交互与首触、系统选词、逐像素、压力恢复、温升和长稳结果 |
| N04 · G16、N01–N03 | 当前主线。四端均有开发运行记录，版本和游戏输入未统一，尚无同版四端结论 | 集成负责人逐端关联源码、游戏、目标、制品与报告摘要，按相同输入复核画面、冷帧、交互、恢复和长稳。缺端、缺项、不同制品及人工复核分别列出 |

## 可追溯证据

Windows 仓外保留以下记录，换机需要连同证据移交。Mac 真机原件由 Mac 保存。

| 版本与范围 | 定位 |
|---|---|
| R29 原生、R31 Web、G16 与 WP-14 | `F:/NovaChecks/r25-8449/` 下的 `README.md`、`index31.json`、`native-verified29.json`、`full31/stages.json`、`full31/desktop/g16_11_conditions_report.json`、`q31/final-review/budget_audit.json` |
| 红米容量对照 | `F:/NovaChecks/r5-androidprep/shellprep/mobilewebFit/comparison.json`。两轮各 63 样本，5 分钟后活动分配由增加 181,516 B 降到增加 4 B，非进程 PSS。该补丁已在 `7a737b2` 提交，旧交接中的“未提交”仅描述当时状态 |
| `7a737b2` 合并后专项 | `F:/NovaChecks/merge-8449-1403/` 下的 `docs-verified.log`、`scripts.log`、`ui.log`、`project.log`、`ios.log`、`metal-all.log`。脚本 91 项、UI 18 项、预热 13 项通过。iOS 导出 11 项与 Metal 9 项通过，各有一项需 Mac/Xcode |

按[完成标准](../docs/engineering/DEFINITION_OF_DONE.md)回传环境、命令、正反例、原始结果和缺口。在[领域复核表](../reports/r32-domains.md)逐项判断 L4，按 [ADR-0019](../docs/adr/0019-production-gates.md) 另判发布。完整批次、单项复测和诊断包不得相互替代。

## 本轮执行登记

| 范围 | 本轮变更 | 回归与交接 |
|---|---|---|
| G11、G16、15 | 动态文本几何复用反例 | UI 三档、桌面和红米 Chrome 分测 |
| N01、05、07 | Android 私有附着结果区分暂时与永久故障，合并尺寸变化，保留重试上限 | 重建模板与原生库，JVM 回放、NDK 编译、双后端真机复测 |
| N04、25 | 校验冻结清单、签名、游戏输入、目标及原生生成文件 | [同源复核命令](../reports/r32-status.md)，Mac 补 Metal 和 Safari |
| WP-14、26 | 无效测量与相互矛盾的发布结论拒绝，逐领域回读 | 保留失败和未测，工程通过不自动升级产品 |

## R32 结果登记

以下登记覆盖本页前述计划。主批标识为 `1976b0abb39c45be842de638d30b5c09`。原始记录、复跑入口、独立读回及文件摘要见[当轮交接](../reports/r32-status.md)。验收器后续修复、实际设备与独立诊断各自留档。

| 工作包 | 本机结果 | 未决条件 |
|---|---|---|
| G16、G11 | 桌面解释器及 Nano 各 11 条件汇总通过，每档 70,000 帧与 3,000 轮重开。红米 Chrome 三档切页和上下文恢复，双档各 31 分钟。两种桌面脚本档与红米双档预热后各增 4 B，末 10 分钟均 0 B | Chrome 未提供内部代次，引用同版 C++ 专项。保留慢启动、解释器体积、长帧及真实输入缺口 |
| WP-14 | 同批 46/46，性能 14/14，两套干净构建各 CTest 30/30，归档 240 文件回读通过。独立复核未见制品漂移 | 原发布记录仍有 18 项阻塞，实测待独立产品复核 |
| N00 | 工具、来源、导出与目标拒载复核通过。Android 双候选锁按实装复算 | 正式锁未批，Windows 最低系统未核定 |
| N01 | GLES3 和 Vulkan 1.1 各直装与通用包实测、各 20 个冷进程、各 31 分钟净战斗及 5 次 HOME 恢复，验证层诊断零错误 | 增强设备、正式交付签名、更多硬件，以及 GLES3 PSS 小幅上行 |
| N02 | D3D12 交付 EXE 与探针各 20 次新进程，窗口、中文、交互及逻辑设备移除后重建通过 | 系统和应用本地 SDK 均未取得调试接口，GBV 与实际故障 DRED 不计通过 |
| N03 | 主机检查 41 项通过，2 项待 Xcode。Mac 交接 ZIP 含同版源码、游戏、三档 Web 和原生对照 | 项目负责人在 Mac 验收 Metal、签发、iPhone 与 Safari，回传回执及证据 |
| N04 | Web Nano、Android 双档与 D3D12 输入验签及归一化内容一致，47 项篡改均拒绝。四张标题卡的文字与其余区域分列 | 缺同版 Metal、端间完整回放与独立审签，四端未闭合 |
| 25 领域 | [逐项证据与剩余风险](../reports/r32-domains.md)已更新。四个旧验收器修复后单独复测 | 25 个 L3，0 个获批 L4。独立作者、硬件覆盖和产品预算条件保持 |

本表承接 [TD-023](../docs/engineering/TECH_DEBT.md) 的四端证据补验。冻结后合入的文档按 [ADR-0030](../docs/adr/0030-pre-release-iteration.md) 执行，同代错配、热替换和失败恢复继续验证，取消前版兼容要求。[二维表现工作包](presentation-work.md)按独立编号和输入派发，未用本轮结果提前关闭。

## `7b0d803 -> b0e0fe6` 批次后续跟进（2026-12-19，保留上方 R32 历史基线）

本节仅追加 `70e1620 -> 7b0d803 -> 892476e -> b0e0fe6`（统一 `HEAD b0e0fe6e81f70320c05b07ffc0b3d0df8f015628`，引擎/壳/工具代码与 `892476e` 完全一致，不覆盖 R32 `7a737b2` 历史记录）在同源外部游戏 `Starfall Survivor`（`131` 文件）上的最新实机进展与缩窄后的外部阻塞；完整交接与回执规范见 [Mac / 真机 / 签名交接规范](../reports/handoff-mac-device-signing.md)。

| 范围 | `892476e` / `b0e0fe6` 最新实机结果（`F:/NovaChecks/swarm-7b0d803/` 与 `review-b0e0fe6`） | 仍开放的外部/平台阻塞 |
| --- | --- | --- |
| **N04 同源冻结** | `batch-892476e` 冻结 `clean_src`（`combined_sha256=ccd7e05a...`）+ `Starfall Survivor`（`1df0f6e2...`），`n04_evidence.py --packages-only` exit `0`：`WebGL2`/`GLES3`/`Vulkan`/`D3D12` 4/4 Ed25519 验签通过、同 `contentSha256=1112f9fd...`、`Metal` 诚实标 `notSupplied`；Tier A `wasm br=356,916 B <= 357,852 B` | 缺同版 `ios/Metal` 导出、正式生产签名密钥/证书与已批工具链锁、第 2 款外部独立游戏与人工审签 |
| **G16 & V12** | 桌面 RTX 3060 Ti + Chrome 159 完成 V12 真足时 `3×(>=30s+>=120s)` D3D12（`1.44M` 样本）与 WebGL2（`971k` 样本）配对实测、70k C++ 长稳 0 泄漏、80/80 独立冷启与 `30.50m` Chrome 159 长稳（`engineGlobalActiveBytes 0.0 B/min`）；移动真机完成 `4be26c9c` Chrome 151（`TD-018` + 20/20 冷启 `P50=1010.74ms`）与 `4875af18` Chrome 158（`TD-018` + 20/20 冷启 + `30.50m` 长稳 `P50=16.6ms`、`+4 B`、`0` GL 错） | 缺物理 iOS Safari（同包 `TD-018`/20× 冷启/30m 长稳）；Dec-17 旧 `%TEMP%` 夹具 4 项硬编码偏差已诚实分列 |
| **N01 Android 双档真机** | **同包双档实机首证**：完全相同的 `892476e` `android/Vulkan` `game.apk`（`741b0efe...`）与 `universal.apk`（`49c7d015...`）在 `4be26c9c`（Adreno 640 / Android 11 / Vulkan `1.1.128`）跑通 `policy=classic`（20/20 同 RGB 冷启 + 5× HOME + `30.52m` 长稳 0 错 0 误重建），在 `4875af18`（Xiaomi 15 Pro / Adreno 830 / Android 17 / Vulkan `1.3.284`）跑通 **`policy=enhanced`**（20/20 冷启 + 与 GLES3 同 RGB `ef5ef0cc...` + 5× HOME + 120 FPS `11.0m` 局部长稳因 USB 断开中断）；实机捕获并闭环 3 项 Android P0 缺陷（`0ed9492`/`607d453`/`892476e`）；`4be26c9c` `f1f2635` GLES3 `30.53m` 长稳证实 R32 Java 堆漂移彻底消除（`javaKB OLS -1.524 KiB/min`） | 缺 ARM Mali / Immortalis 多 GPU 真机、Vulkan 1.2 / 1.3-partial 配对对照、`4875af18` 完整 ≥30m Vulkan 长稳、Vulkan 1.3 验证层实跑、正式发布 Keystore 与真机中文输入法 |
| **N02 Windows D3D12** | RTX 3060 Ti D3D12 Debug Layer + GBV + DRED 零过滤（`suppressed=0`、`0` 错/警/漏），Compute PSO 缓存（`2f5dfd5`）P18/P19 提速 `21.8×–540.2×`；`892476e` 正式游戏 40/40 冷启 + DirectWrite CJK + 窗口最小化/缩放 + `DEVICE_REMOVED` 恢复 + `30.14m` 长稳（DXGI Local VRAM `39.10 MiB` 零增，诚实披露 `19m21s` 连续前景/`~10.3m` 失焦暂停）；补齐原生 MSVC ASan（`91ee057`）与 Domain 03 `0/1/2/4/8` 真多线程验证（`5.061×`/`4.581×` 提速） | 缺正式 Authenticode 签名、已批 Windows `minimumOS` 决策与工具链锁、无失焦中断的连续 30m 前景长稳及真实硬件 TDR |
| **N03 iOS Metal** | Windows 主机契约（`N03-M01`..`M08`：`bc605bb`..`c302808`）全部落地并经独立核验（详见 [metal-plan.md](metal-plan.md)） | **全量 Mac/Xcode 27/iOS 15+ 真机、Apple 分发签名、iPhone/iPad 与 iOS Safari 保持 `Blocked`** |
| **WP-14 & 25 领域** | `final-review-46` 在 `b0e0fe6`（`C:/AA/.temp/NovaEngine/review-b0e0fe6`，`batch_id=9f6b5395...`，`revision=980892d3...`；保留首跑 `review-892476e` `45/46` 捕获 `diagnostics` 头文件计数陈旧记录）完成 **46/46 PASS**（`4/4` 门禁 + `41/41` 套件含 `android` `4be26c9c` 实机 + `wasm-2d` `30/30` CTest，`uncategorized=0`，`post_run_clean=True`）、`--verify-archive` **exit `0`**（`249` 文件）与独立 **`14/14` 性能门禁 PASS**（Tier A `356,916 B <= 357,852 B`，`evict4096_p50_us=278.80 us`，`ci/perf_baseline.json` 未改） | **25 领域维持 `L3`（`0 L4`），`product_release_gate = BLOCKED`**（`--gate-mode release` exit `2`，18 项产品发布阻塞 + 跨端/盲测/独立审批保持） |
