# 25 领域交付总表

[工作包与负责人](../TASKS.md) · [实施安排](../../specs/implementation.md) · [完成标准](DEFINITION_OF_DONE.md) · [正式消费者](../architecture/RUNTIME_INTEGRATION.md) · [验收任务明细](../../specs/009-industrial/work.md)

[模块技术决定](../architecture.md) · [当前实施 C 组](../../specs/009-industrial/work.md) · [分派次序](../../specs/implementation.md)。每个领域先核对对应 C 组，再复核下表原验收主项。技术方案定案、实施完成、产品证据分别判定。

**这里统一回答每个领域做到了哪一步、还差什么、证据在哪里。** 每个领域只占一行。实现、正式接入、异常恢复、性能和证据回读均属于同一次交付。表中 25 项仍无一达到生产就绪，尚未批准发布。

1. 找到领域，按末列的功能组链接查看原实现和回归任务。通过[功能覆盖表](../../specs/coverage.md)查所属工作包、技术章节和写入范围。
2. 结合“验收主项”和“下一步”确定本次工作。按主项编号查[共用验收任务](../../specs/009-industrial/work.md)的正反例，跨领域任务只登记一次。关联编号供追溯，正式前置关系以任务原表及[ADR-0020 范围调整](../../specs/retired-0020.md)、[ADR-0021 历史归档](../../specs/retired-0021.md)与现行 [ADR-0024 四平台正式目标](../adr/0024-four-platform-delivery.md)为准。
3. 在原任务行认领、回报并链接[同一份证据](../templates/EVIDENCE.md)。独立复核后更新本表对应行的等级、接入、生产判定和下一步。其他文档只引用结论。

**例子 · 09 RenderGraph**　[WIRE-03 专项](../../tests/wire03_rendergraph_2d/evidence.md)使用专用适配器，后续 C22-04 已接入正式二维帧。当前等级见下表 09 行。按[渲染分包](../../specs/rendering-plan.md)与[验收矩阵](RENDERING_ACCEPTANCE.md)追加正式制品的缓存命中、漏报资源、拒绝重试、跨平台恢复和长稳证据。复核后只更新原领域记录。

## 分级与复核

按领域、目标宿主和制品判定。下表按累积条件升级，只取有证据支持的连续等级。跨端承诺按必要目标中证据最弱的一端裁定。初判用于安排补验，由独立复核人签字后才能作为准入依据。没有验证记录时标为待验，不把缺证推断成没有实现。

| 等级 | 含义 | 本级所需新增证据 |
| --- | --- | --- |
| L0 | 未实现 | 明确只有设计或待实现清单，列出最小反例 |
| L1 | 原型验证 | 能复跑的最小实现、工具版本、正常样本和已知限制 |
| L2 | 模块可用 | 模块契约、合法和边界输入、失败返回、生命周期与隔离回归 |
| L3 | 正式集成 | 交付入口、实际消费者、同一制品的可观察输出及故障恢复后的下一次操作。工具领域核对正式构建或诊断结果 |
| L4 | 生产就绪 | 必要宿主全覆盖，完成同制品预算、内存、长稳、兼容、异常恢复、本地隔离干净构建和独立复核。无未解除的阻塞 |
| L5 | 生产验证 | 有已发布游戏、版本升级、真实运行与回退记录，能关联问题和修复版本 |

每次晋级按[十五项检查](DEFINITION_OF_DONE.md)归档。功能完整性、集成、正确性、恢复、性能、内存、线程、跨平台、维护与交付分别记录通过、失败、未测、阻塞或有复核依据的 N/A。每一项附领域、目标、修订、依赖锁、制品哈希、场景和输入、预期与实测、原始记录、作者、复核人、日期。模块接口、目标设备、预算或依赖改变时重开受影响行，保留原判据和证据。用例失败后降至仍有证据的等级，不以平均分抵消阻塞。

## 2026-12-21 的复验范围

本机实现复核涉及 Windows、现有 Adreno 设备、桌面与移动浏览器。[新增判据](TESTING.md#会话重建纹理转交与表现帧复测)要求同版重编与实际消费者复测。工程和模板输入、打包文件、运行中的制品、画面与退出记录分开核对。Apple 和其他 GPU、第二款独立游戏、作者盲测、签名及批准仍按正式验收材料判定。

## 2026-12-20 的证据边界

[本批复核](../../reports/maturity-audit.md)按 25 个领域给出已接入路径、实测、反例和剩余验证。它是下表的补充，保留各行的正式级别和既有证据。独立复核按 15 项检查逐行执行，专项支持的范围以制品、宿主和硬件为限。C24 独立试用仍阻塞，P23/P24 继续验证，P25 未通过。不能以本地命令通过代替产品授权。

历史条目记载过两款 Web 工程。本批按已知目录核对未取得 `star_dodger` 和 `potion_workshop` 可重建的完整输入。已有 Starfall 的多种脚本、Spine、VFX 和各端导出均有共同来源。按 [GAME-01 与 GAME-02](PRODUCTION_VALIDATION.md)分别核实作者独立性、不同玩法及同代制品。本批不沿用原有关于第二款工程的验收推断。

## 25 个领域的初判

2026-12-17 依据 [ADR-0024](../adr/0024-four-platform-delivery.md)（取代 [ADR-0021](../adr/0021-drop-native-windows.md)，鸿蒙不纳入当前支持范围）与 [ADR-0026](../adr/0026-native-graphics.md)（`Accepted`），正式游戏交付与开发验证目标确立为 **Windows（Native Win32 / Direct3D 12）、Android（GLES3 + Vulkan）、iOS（Metal）、Web（WASM + WebGL2）四平台**；领域编号仍保留 25 个现行领域（01–16、18–26，17 号自研动画已按 [ADR-0020](../adr/0020-core-scope.md) 移出并空置）。历史 2026-12-16 执行的 ADR-0021 Wave 1–5 清理记录（当时曾删除旧 `shells/windows_vulkan/`、`engine/ui/win32_glyph.cpp`、Win32 Vulkan Surface、`tests/asan_native/` 及 MinGW CTest 腿）供历史追溯。此后 N02 已有 Windows D3D12 后端、宿主、导出与实测，N01 已有 Android 两后端导出与真机记录，N03 已有 iOS 运行壳和 Metal 可移植契约验证。Apple 端仍需目标工具链和真机。各端独立验收。

**2026-12-19 及更早批次的历史验收记录**
- **2026-12-19 统一主线 `HEAD b0e0fe6`（`b0e0fe6e81f70320c05b07ffc0b3d0df8f015628`，承接 `70e1620 -> 7b0d803 -> 892476e -> b0e0fe6` 共 33 个提交；引擎/壳/工具代码与 `892476e` 完全一致，`b0e0fe6` 仅修正 `tests/diagnostics/verify.py` 7 头文件断言）多端工程与可得真机交付批次**：
  - 合入 Wave 2 正式运行链装配（TD-019/020/025/030）、N03-M01..M08 Windows 主机契约（仅主机契约，不代 Mac 实机）、RFC-0017 Android Vulkan 三档选路与换链退役、N02 D3D12 恢复/原生 MSVC ASan/Compute PSO 缓存（`2f5dfd5`，RTX 3060 Ti 提速 `21.8×–540.2×`）、Clang 19 `offsetof` 修复（`e5fdef3`）及 3 项真机 Android P0 闭环修复（`0ed9492`/`607d453`/`892476e` + `f1f2635`）。
  - 同源外部游戏 `Starfall Survivor`（`batch-892476e`）完成三个平台的四个后端包验证，Android 分为两包，未含 iOS Metal。通过 `n04_evidence.py --packages-only`（`WebGL2`/`GLES3`/`Vulkan`/`D3D12` 4/4 Ed25519 验签通过、`contentSha256=1112f9fd...`、`Metal` 标 `notSupplied`；Tier A `wasm br=356,916 B <= 357,852 B`，`ci/perf_baseline.json` 未改）；完成 RTX 3060 Ti V12 真足时 `3×(>=30s+>=120s)` D3D12 & Chrome 159 WebGL2 配对实测、Desktop Chrome 159 `30.50m` 长稳、Windows D3D12 40/40 冷启 + `DEVICE_REMOVED` GBV/DRED 零错 + `30.14m` 长稳（DXGI Local VRAM 零增，诚实披露 `19m21s` 连续前景/`~10.3m` 失焦暂停）与 Domain 03 原生 MSVC `0/1/2/4/8` 真多线程验证（`5.061×`/`4.581×` 提速）；完成**双 Android 真机同包对照**（同一 `892476e` `android/Vulkan` `game.apk`/`universal.apk` 在 `4be26c9c` Adreno 640 Vulkan `1.1.128` 实跑 `policy=classic` + `30.52m` 长稳 0 错，在 `4875af18` Xiaomi 15 Pro Adreno 830 Android 17 Vulkan `1.3.284` 实跑 **`policy=enhanced`** + 20/20 冷启 + 与 GLES3 逐像素一致 + 120 FPS `11.0m` 局部长稳因 USB 断开中断；`4be26c9c` GLES3 `30.53m` 长稳消除 R32 Java 堆漂移；双机 Chrome 151/158 `TD-018` + `4875af18` Chrome 158 `30.50m` 长稳）；**`C:/AA/.temp/NovaEngine/review-b0e0fe6` 终审归档 46/46 PASS**（`batch_id=9f6b5395...`，`30/30` WASM CTest，`android` `4be26c9c` 实机通过，`uncategorized=0`，`post_run_clean=True`，`--verify-archive` exit `0` 验毕 `249` 文件，独立 `14/14` 性能门禁 PASS `evict4096_p50_us=278.80 us`，保留首跑 `review-892476e` `45/46` 记录）。
  - **严格维持分级与发布门禁**：现行 25 领域继续保持 **`L3 25 项（0 个 L4/L5）`**，`24 AI-Probe` 维持 **`阻塞`**，**`product_release_gate = BLOCKED`**（严禁由本地工程通过或部分真机结果自行晋级 L4 或批准发布；剩余外部阻塞为 Mac/Xcode 27/iOS Metal & Safari、ARM Mali/Immortalis 非 Adreno 多 GPU 与 Vulkan 1.2/1.3-partial、正式发布签名与已批工具链锁、第 2 款独立外部游戏及人工 `BLIND-03`/`PILOT-01..04`，详见 [handoff-mac-device-signing.md](../../reports/handoff-mac-device-signing.md)）。
- **2026-12-17 纯核心引擎工业化加固（`TASK-009-08`～`11` / `C01-01`～`C26-02` 30/30 子项）已完成同版工程矩阵复核（`verifier` `#888`）**：同版 46 项发布工程矩阵 **46/46 PASS**（`41/41` 清单 `uncategorized=0`、`30/30` 根默认 64 KiB 栈 WASM CTest、176/176 Python 单测、518 份自有 C++/H 0 STL 违规），并同步闭环外部独立审计（`audit-core-1217-471f`）全部 7 项发现（`P0-01/02`、`P1-01..05`）。该批次因 2026-12-15 的 5 份仓外历史 M0/M1 归档缺失，终审进程返回 1。现行终审将这些历史核验结果逐项标为 `historical_only`，保留原始失败记录。当前批次仍须完整回读。
- 按 [ADR-0019](../adr/0019-production-gates.md) 和 [ADR-0023](../adr/0023-drop-remote-ci-repro.md) 分开判定本地工程回归和产品放行。桌面与物理移动浏览器冷启、长稳预算、独立作者盲测与独立发布审批仍缺证。
- 仓库按 [ADR-0022](../adr/0022-showcase-regression.md) 确立为**纯核心引擎仓库**，已移出仓内 `examples/` 与 Showcase 专项。下方汇总本轮已独立复核通过的核心引擎缺陷修复（`#704` Kernel 固定步 3 项、`#708` Web 宿主 `clearBufferfv`/REC-13/VFX 3 项、`#723` Vulkan `uploadedRows` 分块上传与 `CommandEncoder`/`Batcher2D` 稳态堆分配 `8/654 -> 0/0`），同时保留待复核条件，旧工程结果不计入本批放行。
- **2026-12-17 Beta 候选稳定化、Item 2（25 领域 `L2 → L3` 正式集成复评）与 Item 4 仓外双独立游戏/物理真机实测**：
  - 依据 [ADR-0023](../adr/0023-drop-remote-ci-repro.md) 已彻底移出 Git 基线强制、无缓存异机重建与远端 GitLab CI Runner；`review-core-1217-0705` 全部实测回归与源码风险（P0-01 性能门禁 `14/14 PASS`、P1-01 目录重合零写入、§5.1–§5.5 跨模块事务、§3.3 `array.hpp` 混合类型回滚）已修复并独立复核；
  - 仓外两款完全不同的独立 2D 游戏（`star_dodger` 与 `potion_workshop`，均 ~525 KB WASM Brotli，零改引擎源码）完成桌面 Chrome 158 WebGL2（80 次冷启、6/6 缩放 `drawingBuffer` 对齐、3 分钟连续运行）与物理真机 `Redmi K20 Pro`（`4be26c9c`，Adreno 640 WebGL2 12/12 会话 0 停帧 + 74 次背压平滑恢复，以及 Android Native GLES3 开发壳实机 PASS）实测；
  - 逐项核对 15 项完成标准与同版正式消费者证据后，原 12 个 `L2` 领域（`01/07/08/09/10/11/13/15/19/23/24/26`）均已进入正式 Runtime2D / 导出 / 本地门禁消费链并具故障恢复实证，客观晋级至 **`L3 正式集成`**。当前 25 个现行领域为 **`L3 25 项（0 个 L0/L1/L2，0 个 L4/L5）`**，正式接入 **`25 项`**，生产验收 **`待验 24 项、阻塞 1 项`**（`24 AI-Probe` 仍缺独立作者盲测），**`product_release_gate=BLOCKED`**（仍缺 Google Chrome Android 物理设备、30 分钟物理真机长稳、独立作者盲测与独立发布审批）。

正式工程需另行提供。按[生产验证规程](PRODUCTION_VALIDATION.md)核对同一修订下的脚本、UI、上下文恢复和设备预算。缺失输入保留为未验。

复核时将上表标准应用到[正式二维渲染](../../engine/runtime_2d/renderer_2d.cpp)、[Runtime2D 装配与恢复](../../engine/runtime_2d/runtime_app.cpp)和[脚本桥](../../engine/runtime_2d/script_bridge_das.cpp)。表中证据列的专项报告只证明对应测试路径。复验应从导出游戏触发同一能力，不能由测试夹具另写的适配器代为完成。

下表前 25 行为现行领域。等级、接入及原批次记录供追溯，依赖已退役输入的结论均待复核，不能当作当前覆盖。表末编号 17 的自研动画仅作历史记录，不计入现行统计。

| 领域号 | 领域 | 等级 | 接入 | 生产 | 验收主项 | 下一步与通过条件 | 实现、回归与证据 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 01 | Foundation | L3 | 正式接入 | 待验 | SUST-01 | [C01-01](../../specs/009-industrial/work.md) · 已在 Runtime2D 与两款仓外独立导出游戏中正式消费，WASM ASan/UBSan/LSan 7/7 LIVE、混合类型回滚已修复并补测；待 30 分钟物理真机长稳后评 L4 | [MIG ARR HASH TEXT MATH](../../specs/002-m1/work.md) · [WASM 检测入口](../../tests/sust01_container_san/verify.py) · [ADR-0021](../adr/0021-drop-native-windows.md) |
| 02 | Memory | L3 | 正式接入 | 待验 | BUD-02 | [C02-01](../../specs/009-industrial/work.md) · 移动浏览器空壳基线与整局驻留峰值，分列进程、WASM 堆和 GPU 可得数据（BUD-02 已独立复核，待父包结项） | [MEM STAT](../../specs/002-m1/work.md) · [CHECK-03](../../specs/006-m5/work.md) · [SUST-02](../../specs/009-industrial/work.md) · [证据](../../tests/bud02_memory_attribution/evidence.md) |
| 03 | Jobs | L3 | 正式接入 | 待验 | WIRE-02 | [C03-01](../../specs/009-industrial/work.md) · 30 分钟真机长稳与热降频下调度尾延迟(SUST-02) | [JOB](../../specs/002-m1/work.md) · [CHECK-04](../../specs/006-m5/work.md) · [证据](../../tests/check04_job_gameplay/evidence.md) |
| 04 | Kernel | L3 | 正式接入 | 待验 | FIX-03 | [C04-01](../../specs/009-industrial/work.md) · 复核固定步时间边界、失败步回滚与 30 分钟移动真机长稳（SUST-02） | [KERN TICK](../../specs/002-m1/work.md) · [FIX-05](../../specs/009-industrial/work.md) · [验证入口](../../engine/runtime_2d/verify.py) |
| 05 | PAL | L3 | 正式接入 | 待验 | FIX-06 | [C05-01](../../specs/009-industrial/work.md) · Android Native 真机(4be26c9c)壳已复核；按 [ADR-0024](../adr/0024-four-platform-delivery.md) 复核本版 Windows 运行壳、Android 导出和设备恢复，补齐移动浏览器前后台切换和 iOS 真机记录 | [PAL HEAD](../../specs/002-m1/work.md) · [WEB](../../specs/004-m3/work.md) · [Android真机](../../tests/android/evidence.md) |
| 06 | Scene | L3 | 正式接入 | 待验 | FIX-01 | [C06-01](../../specs/009-industrial/work.md) · 30 分钟连续切关长稳与真机内存斜率(SUST-02) | [WORLD POOL TREE SNAP](../../specs/002-m1/work.md) · [验证入口](../../engine/runtime_2d/verify.py) |
| 07 | RHI | L3 | 正式接入 | 待验 | WIRE-04 | [C07-01](../../specs/009-industrial/work.md) · 已接入 Runtime2D 与双仓外游戏 WebGL2（含设备重建 `diffRecover=0`、实时 `drawingBuffer` 与 Redmi K20 Pro Adreno 640 12/12 通过）；待 Google Chrome Android 与 30 分钟真机长稳评 L4 | [DEV GPU GL CONF](../../specs/003-m2/work.md) · [FIX-04](../../specs/009-industrial/work.md) |
| 08 | Shader | L3 | 正式接入 | 待验 | WIRE-05 | [C08-01](../../specs/009-industrial/work.md) · C22-04 已接入 `ShaderLibrary` + 4 内置管线与 `WarmupPipelineIndex`（`pipeHits=104`）；待多设备冷帧与 30 分钟长稳评 L4 | [SL BIND](../../specs/003-m2/work.md) · [BUD-01](../../specs/009-industrial/work.md) · [证据](../../tests/wire05_shader_prewarm/evidence.md) |
| 09 | RenderGraph | L3 | 正式接入 | 待验 | WIRE-03 | [C09-01](../../specs/009-industrial/work.md) · C22-04 已接入 7 槽 `RenderPipeline` 正式二维帧（漏声明/64 纹理上限/部分上传失效均已实测）；待真机复杂场景长稳评 L4 | [PASS CMD SYNC](../../specs/003-m2/work.md) · [证据](../../tests/wire03_rendergraph_2d/evidence.md) |
| 10 | Renderer2D | L3 | 正式接入 | 待验 | BUD-03 | [C10-01](../../specs/009-industrial/work.md) · C22-04 已接入 `BatchFrames2D`（`normalWaitIdle=0`、桌面与 Redmi K20 Pro 74 次背压零停帧恢复）；待 30 分钟真机尾帧长稳评 L4 | [DRAW CAN BATCH](../../specs/003-m2/work.md) · [CHECK-01](../../specs/006-m5/work.md) |
| 11 | Camera2D | L3 | 正式接入 | 待验 | WIRE-06 | [C11-01](../../specs/009-industrial/work.md) · C22-03 与 §5.4 已接入安全区、层级世界坐标剔除（`hierarchyPixels=PASS`）及 Redmi K20 Pro 旋转实测；待多分辨率真机评 L4 | [CAM](../../specs/003-m2/work.md) · [FIX-04](../../specs/009-industrial/work.md) |
| 12 | Asset | L3 | 正式接入 | 待验 | DATA-01 | [C12-01](../../specs/009-industrial/work.md) · Web 包实际加载烘焙资产，复核缓存回滚、过期请求与 30 分钟反复换包（SUST-02） | [ASSET HYD BUNDLE](../../specs/004-m3/work.md) · [COOK](../../specs/005-m4/work.md) · [DATA-01](../../tests/data01_cook_runtime/evidence.md) |
| 13 | Localization | L3 | 正式接入 | 待验 | DATA-02 | [C13-01](../../specs/009-industrial/work.md) · C22-03 与 §5.5 已接入 HUD+窗口栈双消费者事务、缺必需键拒载，双游戏桌面与真机中英热切换实测通过；待复杂多语种长稳评 L4 | [LANG LOC](../../specs/005-m4/work.md) · [FONT](../../specs/004-m3/work.md) |
| 14 | Input | L3 | 正式接入 | 待验 | FIX-05 | [C14-01](../../specs/009-industrial/work.md) · 复核 Web 设备丢失期点击隔离，补齐移动浏览器触屏软键盘与输入至提交追踪 | [INPUT ROUTE](../../specs/004-m3/work.md) · [PILOT-02](../../specs/009-industrial/work.md) |
| 15 | UI | L3 | 正式接入 | 待验 | DATA-03 | [C15-01](../../specs/009-industrial/work.md) · C22-03 与 P1-02 已接入正式 `LoadBoundDocument`、0-scratch 直出与固定步点击回滚，双游戏桌面与真机中文 HUD 实测通过；待 30 分钟长稳评 L4 | [UI GEOM MODEL HUD](../../specs/004-m3/work.md) · [DATA-03](../../tests/data03_ui_autobind/evidence.md) |
| 16 | WindowStack | L3 | 正式接入 | 待验 | DATA-04 | [C16-01](../../specs/009-industrial/work.md) · 核对弹窗防穿透、关闭首击、移动浏览器返回行为与绝对定位裁剪 | [UI ROUTE HUD](../../specs/004-m3/work.md) · [FIX-05](../../specs/009-industrial/work.md) · [窗口栈](../../tests/ui_window_stack/evidence.md) |
| 18 | VFX | L3 | 正式接入 | 待验 | DATA-06 | [C18-01](../../specs/009-industrial/work.md) · 核对实例池容量、代次及重建失败保旧，复核恢复首帧粒子完整度，补齐 30 分钟真机粒子池压测与低端机降级（SUST-02） | [FX](../../specs/005-m4/work.md) |
| 19 | Reflection | L3 | 正式接入 | 待验 | WIRE-07 | [C19-01](../../specs/009-industrial/work.md) · P1-04 与 §5.3 已在 Web 解释档与 Nano AOT 静态档正式绑定冻结 `FieldSchema`，`wire07` ASan/UBSan 全绿；待跨版本演进实测评 L4 | [REF VAL CALL GEN](../../specs/002-m1/work.md) · [证据](../../tests/wire07_generated_bindings/evidence.md) |
| 20 | Scripting | L3 | 正式接入 | 待验 | FIX-02 | [C20-01](../../specs/009-industrial/work.md) · 核对重置、切换和失败步回滚，分别验证两脚本档。产品冷启另归 BUD-01 | [VM](../../specs/002-m1/work.md) · [RELOAD HOT](../../specs/005-m4/work.md) |
| 21 | daScript及C-ABI | L3 | 正式接入 | 待验 | SUST-03 | [C21-01](../../specs/009-industrial/work.md) · WASM 静态插件版本协商与跨版本拒载恢复，按 [ADR-0024](../adr/0024-four-platform-delivery.md) 补齐 Windows/Android/iOS 原生正式平台对照 | [DVM ABI](../../specs/002-m1/work.md) · [证据](../../tests/sust03_compat_migration/evidence.md) |
| 22 | Runtime2D | L3 | 正式接入 | 待验 | WIRE-01 | [C22-01 至 05](../../specs/009-industrial/work.md) · 先核对驱动选择、缺失拒载和阶段交接。外部作者 Web 工程、恢复与真机成本另待复核 | [WEB](../../specs/004-m3/work.md) · [GAME-01/02](../../specs/006-m5/work.md) |
| 23 | Diagnostics | L3 | 正式接入 | 待验 | SUST-04 | [C23-01](../../specs/009-industrial/work.md) · C22-03/05、P1-05 与 §5.5 已接入 `buildId`/`sessionId`、Shipping 0 调试符号、多标签与 bfcache 归因保护；待真机崩溃长稳评 L4 | [DIAG](../../specs/005-m4/work.md) · [证据](../../tests/sust04_crash_diag/evidence.md) |
| 24 | AI-Probe | L3 | 正式接入 | 阻塞 | PILOT-03 | [C24-01](../../specs/009-industrial/work.md) · C22-05 已正式接入 Development Runtime2D 且 Shipping 0 符号；仍缺真实独立作者盲测分母（BLIND-03/PILOT-03），保持阻塞 | [PROBE BLIND](../../specs/005-m4/work.md) · [证据](../../tests/probe08_gpu/evidence.md) |
| 25 | Packaging | L3 | 正式接入 | 待验 | C25-01 | 复核本地原子导出、目录重叠拒绝、两次更名间中断恢复、同制品运行和整包回退（双仓外游戏实测通过） | [PKG EXPORT-10 REL](../../specs/005-m4/work.md) · [C25-01](../../specs/009-industrial/work.md) · [发布恢复测试](../../scripts/test_publish_recovery.py) |
| 26 | Testing与CI | L3 | 正式接入 | 待验 | C26-02 | [C26-01 至 02](../../specs/009-industrial/work.md) · 历史批次覆盖本地隔离构建、WASM CTest 30/30、Runtime2D 28 套件、14/14 性能门禁、46 项终审与 `--verify-archive` 归档回读；待真机持续长稳评 L4 | [FUZZ](../../specs/002-m1/work.md) · [QA](../../specs/005-m4/work.md) · [REG AUD](../../specs/006-m5/work.md) · [终审证据](../../tests/final-review/evidence.md) |
| 17 | Animation（历史封存） | L2 | 部分接入 | 待验 | DATA-05 | 已按 ADR-0020 彻底移出源码、构建图与模板；原动画标记已迁至固定步事件 | [退场归档](../../specs/retired-0020.md) |

## 历史专项的七项修复及复测条件

| # | 严重度 | 关联领域 / 验收项 | 缺陷现象与源码定位 | 修复与独立复核状态 |
| --- | :---: | --- | --- | --- |
| 1 | P0 | 07 RHI / 22 Runtime2D (`WIRE-04`, `BUD-01`) | WebGL2 后端用 `glClearBufferfv` 清屏导致 `runtime2d_host.js.tmpl` 跳过 `blitFramebuffer` 首帧全黑 | **已修复并独立复核 PASS（`#708` `vpool-4`）**：`__novaFboTracker` 覆盖全量 10 个清屏/绘制入口含 `clearBufferfv`，纯 GPU blit 0 `readPixels`，33/33 帧 `canvas==target` 0 差。原专项已按 ADR-0022 退役，后续需以外部制品核验移动真机与冷启。 |
| 2 | P0 | 07 RHI / 14 Input (`WIRE-04`) | Web 设备丢失期（`lost=true`）点击未被宿主/Runtime2D 隔离，恢复后误结算加分 | **已修复并独立复核 PASS（`#708` `vpool-4`）**：JS/WASM/C++ 三层阻断 `DeviceLost` 输入，`lost-click` 场景 0 误计分。待用外部制品核对移动浏览器恢复首击。 |
| 3 | P1 | 18 VFX / 22 Runtime2D (`WIRE-04`) | `runtime_app.cpp` `RebindDevice` 重建发射器销毁旧粒子，恢复首帧粒子 `18 → 0` | **已修复并独立复核 PASS（`#708` `vpool-4`）**：`VfxCanvasExtractionContext` + `RefreshLoadedVfxOutputHandles()` 在重建时保留活跃句柄，验证 `next.vfxStepCount == before + 2` 且 0 差。 |
| 4 | P1 | 15 UI / 07 RHI (`T02`) | 默认 `1024×1024` UI 字形图集与 Vulkan `4 MiB` 上传环分块逻辑冲突，首帧触发 `render: uninitialized sample` | **已修复并独立复核 PASS（`#723` `vpool-2`，且 W1 `#741` 确认在 Android Vulkan 核心中完整保留）**：`vulkan_device.cpp` `uploadedRows`/`nextUploadedRows` 事务跟踪全宽连续覆盖，未上传/局部上传仍严格拒载。原 T02 专项已按 ADR-0022 退役，待 Android 真机 Vulkan 实测复核。 |
| 5 | P1 | 15 UI / 16 WindowStack (`T02`) | `engine/ui/win32_glyph.cpp` 字体别名大小写敏感；另 RmlUi 6.1 绝对定位 `overflow:hidden` 外层右侧穿透 | `win32_glyph.cpp` 修复（`#723`）后已按 [ADR-0021](../adr/0021-drop-native-windows.md) W1（`#741`）随 Win32 适配器整体删除。RmlUi 6.1 绝对定位裁剪边界仍需在后续版本跟踪复核。 |
| 6 | P1 | 04 Kernel (`T09`, `FIX-03`) | `engine/kernel/core/kernel.cpp` 固定步 3 项时间边界缺陷（300 ms 抖动少 1 步、直接 `Tick(3600)` 误补 4 步、失败步预扣累加器） | **已修复并独立复核 PASS（`#704` `vpool-2`）**：`kTicksPerSecond = 1.44e14` 整数定点量化、成功提交后扣减与错误回退、`m_wasPaused`+`m_lifecycleRevision` 恢复守卫；三端输出 0 字节差 + `harden_kernel` `8,712` checks 0 失败。待 30 分钟真机长稳复核。 |
| 7 | P1 | 10 Renderer2D / 02 Memory (`BUD-03`) | 50K 断批 B 组相对 A 组每帧多 `+646` 次 `HeapAllocator` 堆分配（`command_encoder.cpp` 线性扩容）及提交/真机呈现缺口 | **核心堆分配已修复并独立复核 PASS（`#723` `vpool-2`）**：`CommandEncoder` 几何扩容+`FinishInto` 复用与 `Batcher2D` 持久成员使稳态每帧堆分配由 **`8 / 654` 归零至 `0 / 0`**（0 泄漏）。原 50K 专项已按 ADR-0022 退役，真机实际呈现与尾帧仍待外部制品实测。 |

## 现有模块的设计与加固标准

以下是既有契约的复核要求。全部 25 个领域采用同一套判断，按上表原任务号复核。先从游戏或工具的正式入口追到真正使用结果的代码，再核对资源归属、失效边界、失败返回、恢复后的下一次操作和稳定帧成本。容量上限可以显式拒绝，不能悄悄截断。一次失败不能破坏上一次已提交状态。对并发或异步结果，同时核对所有者、代次和请求。对不可恢复的错误，必须有明确错误与可定位现场。

下列对照用于检查工程设计。外部引擎的功能范围、语言、线程配置、图形后端和成本阈值不直接移植。专项通过只记录对应的路径。每次提交在同一个用例里保留正常输入、原始失败输入与恢复对照。以下均为验收要求，不代表已经达标。

| 领域 | 与成熟引擎对照的行为 | 在 Nova 现有入口检查的反例与恢复 |
| --- | --- | --- |
| 01 Foundation | [资源所有权](https://docs.godotengine.org/en/stable/tutorials/scripting/resources.html) | 移动构造中途中止，原值、地址、代次与析构次数不变，能再次扩容 |
| 02 Memory | [容器与分配生命周期](https://docs.unity3d.com/es/current/Manual/JobSystemNativeContainer.html) | 分配失败不发布半成品，核对分域在用量和峰值。空闲堆容量不能计为第三方驻留 |
| 03 Jobs | [任务依赖](https://docs.unity3d.com/6000.0/Documentation/Manual/job-system-job-dependencies.html) | 旧批次不能排空占用同一地址的新作业，串行与工作线程分别验证顺序及取消 |
| 04 Kernel | [固定步与渲染时间](https://docs.godotengine.org/en/stable/tutorials/physics/interpolation/physics_interpolation_introduction.html) | 前台 5 秒停顿只裁剪一次，执行、余数和丢弃之和可核对，后台恢复首帧不追赶 |
| 05 PAL | [宿主约束](https://docs.godotengine.org/en/stable/tutorials/export/exporting_for_web.html) | 重叠的失焦、隐藏、挂起原因全部解除后才恢复，重复事件不重复派发 |
| 06 Scene | [场景树生命周期](https://docs.godotengine.org/en/stable/tutorials/scripting/scene_tree.html) | 同关轮换实体超过槽位容量，旧实体释放。重复 UUID 拒绝后原场景与脚本字段一致 |
| 07 RHI | [设备资源句柄](https://docs.godotengine.org/en/stable/classes/class_renderingdevice.html) | 设备丢失后首轮重建失败能再次尝试，过期引用、命令表分配失败均在写流之前拒绝 |
| 08 Shader | [管线编译成本](https://docs.godotengine.org/en/stable/tutorials/performance/pipeline_compilations.html) | 核对正式制品的实际变体、布局及首次编译耗时。禁止将空清单或专项预热计为正式游戏预热 |
| 09 RenderGraph | [通道读写声明](https://docs.unity3d.com/ja/Packages/com.unity.render-pipelines.core%4010.7/api/UnityEngine.Experimental.Rendering.RenderGraphModule.RenderGraphBuilder.html) | 缓存命中时仍校验资源，销毁外部纹理或声明冲突时不提交命令，修正后原管线可用 |
| 10 Renderer2D | [渲染服务开销](https://docs.godotengine.org/en/stable/tutorials/performance/using_servers.html) | 同输入核对画序、断批、绘制量、像素和稳态分配。CPU 提交与实际显示分别计时 |
| 11 Camera2D | [分辨率适配](https://docs.godotengine.org/en/stable/tutorials/rendering/multiple_resolutions.html) | 有限输入运算溢出不能污染已发布映射。旋转后视觉、裁剪和触点使用同一代变换 |
| 12 Asset | [资源复用](https://docs.godotengine.org/en/stable/tutorials/scripting/resources.html) | 跨读者热替换后拒绝旧上传票据，新候选失败保留上次画面，迟到回调无副作用 |
| 13 Localization | [语言切换](https://docs.godotengine.org/en/stable/tutorials/i18n/internationalizing_games.html) | 最后一个文案拒绝后语言、字段、布局、命中与旧局一致，正确输入可重新提交 |
| 14 Input | [输入路由](https://docs.godotengine.org/en/stable/tutorials/inputs/inputevent.html) | 主指针按下仅进入待确认状态。取消、拖出、失焦、多指、设备丢失不消费动作，恢复首击仅一次 |
| 15 UI | [事件消费](https://docs.godotengine.org/en/stable/tutorials/inputs/inputevent.html) | 绑定失败不发布半套 HUD 缓存，布局更新失败须回滚，恢复失败可诊断 |
| 16 WindowStack | [界面事件传播](https://docs.godotengine.org/en/stable/tutorials/inputs/inputevent.html) | 模态窗拦截底层动作，按下和释放需命中同一目标，次键取消不能关闭弹窗 |
| 18 VFX | [粒子发射器生命周期](https://docs.godotengine.org/en/stable/classes/class_gpuparticles2d.html) | 重建池失败保留旧实例，成功后旧句柄不得控制新实例，验证销毁与重试 |
| 19 Reflection | [接口描述与绑定](https://docs.godotengine.org/en/stable/engine_details/engine_api/gdextension/what_is_gdextension.html) | 稳定字段 ID、布局和容量一致，满表允许更新已有键，新增键拒绝时不得静默丢失 |
| 20 Scripting | [脚本与资源归属](https://docs.godotengine.org/en/stable/tutorials/scripting/resources.html) | 同一步的字段、分数、关卡与时钟整体提交。拒绝后热重载可恢复，静态档单独测试 |
| 21 daScript 及 C ABI | [原生扩展边界](https://docs.godotengine.org/en/stable/engine_details/engine_api/gdextension/what_is_gdextension.html) | 候选注册失败不替换活动实现，卸载后拒绝旧令牌，冻结版本组合分开核对 |
| 22 Runtime2D | [正式导出入口](https://docs.godotengine.org/en/stable/tutorials/editor/command_line_tutorial.html) | 同一游戏制品串联输入、规则、快照、UI 和画面。只在专用宿主生效的行为单列 |
| 23 Diagnostics | [发布构建诊断](https://docs.unity3d.com/6000.0/Documentation/Manual/webgl-debugging.html) | 普通日志的配额不能吞掉首条致命错误，抑制数有交代，现场可关联会话和制品 |
| 24 AI Probe | [设备与回读边界](https://docs.godotengine.org/en/stable/classes/class_renderingdevice.html) | 设备重建后允许帧号重新起算，同代拒绝重号，关联申请时刻的输入、布局和步号 |
| 25 Packaging | [资源包与版本更新](https://docs.godotengine.org/en/stable/tutorials/export/exporting_pcks.html) | 切换中断时保全唯一旧包，下次有效导出先恢复，日志不可覆盖成品、暂存或备份 |
| 26 Testing 与 CI | [引擎自动化测试](https://docs.godotengine.org/en/latest/engine_details/architecture/unit_testing.html) | 区分清单、实际回归及产品审批。已退场平台只留历史证据；当前设备、制品或复核缺证继续阻塞发布 |

## 使用判定

当前评估统计只取 25 个现行领域，**L3 共 25 项（0 个 L0/L1/L2，0 个 L4/L5）**，正式接入 25 项（专项验证 0 项、部分接入 0 项），**待验 24 项、阻塞 1 项**（`24 AI-Probe` 仍缺独立作者盲测，保持阻塞）。本表只统计现行 25 个领域。工作包进度按各自的任务数统计。

原[自动看板](WORK.md)仍按 M0–M5 和 IA–IE、IG 输出两组任务计数，仅供查排期、依赖、负责人和原始记录。跨组共用的证据只评一次，两组百分比不相加、不取平均。任务 Done 只说明该任务的约定成果已交回。领域升级须有正式证据和独立复核，产品批准另由授权负责人针对具体制品作出。

产品放行须逐目标检查必要领域达到 L4、[同制品预算](PERFORMANCE_BUDGET.md)、[版本兼容](COMPATIBILITY.md)、[本地隔离构建与终审回读](TESTING.md)、[独立作者和真机](PRODUCTION_VALIDATION.md)及 [AUD-01](../../specs/006-m5/work.md)。工程门禁退出成功不授予产品放行。当前没有授权发布。

