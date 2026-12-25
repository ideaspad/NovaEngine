# CORE-01～CORE-50 同版工程复核汇总（C26-01 / C26-02）

- **汇总日期**：2026-12-24
- **起始基线**：`bc8b5af`（合并自 `ad91a17`）
- **本轮收口提交**：`51285c8`（Round 1–11 累计 50 份独立复核证据报告 `reports/core/CORE-01.md`～`CORE-50.md`、116 组未占用源码与工具链深度修复/加固、70 组强化回归套件；**18 Done / 32 Blocked**）
- **协作登记负责人**：`7ec40b9c-a2ca-406b-9d93-fde2418fe34c`（严格遵守 [AGENTS.md](../../AGENTS.md) 与 [COLLABORATION.md](../../docs/engineering/COLLABORATION.md)，未冒用 2026-12-21 `high20-*` 持有人解锁、未改写任何历史受占文件）
- **诚实成熟度边界**：25 个核心领域正式评级保持 **25/25 L3（0 L4 / 0 L5）**，**`product_release_gate = BLOCKED`**，复杂文本保持 **`certified = false` / `certifiedShaping = false`**；macOS / Xcode 27 / iOS Metal & Safari、物理 Android NDK/Mali/Immortalis、移动端浏览器实测、第 2 款外部游戏、盲测与商业签名发布均维持未测/阻塞，不外推。

---

## 一、50 项工作包总览

| 指标 | 数量 | 说明 |
| --- | --- | --- |
| 总任务 | 50 | `CORE-01`～`CORE-50` 全覆盖 |
| 已完成（`Done`） | **18** | 全部经独立复核人复跑确认（`CORE-10, 11, 12, 13, 14, 17, 18, 19, 21, 23, 24, 26, 29, 31, 32, 33, 34, 45`；Round 5 修复 `CORE-13` 全部 4 项缺陷转 Done） |
| 正在开发（`Active`） | 0 | 全部 5 轮子代理已收口并进入 Round 6 持续推进 |
| 等待复核（`Review`） | 0 | 全部提交均经独立复核人复跑确认 |
| 未开始（`Planned` / `Ready`） | 0 | 无遗漏项 |
| 阻塞（`Blocked`） | **32** | 全部完成实跑验证并留存仓外最小可复现反例；**唯一共性阻塞源为 2026-12-21 基线 `d7763f4` 遗留的 `high20-*` `Review` 锁（207 条）占用需修源码/测试路径**（Round 5 已先行修复 `CORE-35` DEF-35-02、`CORE-47` G-02/G-04、`CORE-27` 生成器门禁、`CORE-34` G-03 等未占用部分） |

---

## 二、本轮实际修复并合入主线的 16 个核心缺陷（未占用源码写权）

全部严格满足 [ADR-0012](../../docs/adr/0012-stl-boundary.md) 零 STL 约束，经独立复核人重新编译/复跑并通过联合构建（`nova_runtime_gameplay_w10_tests`、`nova_runtime_ui_components_tests`、`nova_wave_integration_tests` 12,940 项、`nova_runtime_2d_purity_probe` 全过 0 泄漏）：

1. **`CORE-11`（`2413196`）`engine/foundation/sequence/array.hpp`**：修复 `RollbackRelocatedElement` 在第 $k$ 次搬移失败时丢弃非 `noexcept` move-only 元素的缺陷（探针从 101 失败 → **978/978 PASS**，MSVC `/W4 /WX` + WASM Rel/ASan/UBSan/LSan 0 泄漏）。
2. **`CORE-12`（`153b072`）`engine/foundation/memory/lease.hpp`**：修复 `LeaseSpace` 构造期第 1/2 次分配失败时半构造泄漏与允许对无效对象继续分配的问题（系统 N-th OOM 探针 64/64 点全覆盖，从 7 失败 → **22,627/22,627 PASS**）。
3. **`CORE-14`（`03c5f5e`）`engine/foundation/memory/lease.hpp`**：修复 2 处 `LeaseSpace` 跨帧与同址重建 ABA 生命周期缺陷（新增 `m_crossEpoch` 与单调非零 32 位 `spaceId`，从 15 失败 → **11,430/11,430 PASS** 三端逐位一致）。
4. **`CORE-09`（`975f4c6`）`engine/platform/core/display_metrics.cpp`**：修复 2 处 `ValidateDisplayMetrics` 缺陷（拒绝越界 `DisplayOrientation` 枚举 + 拒绝浮点精度抵消导致 `SafeViewportWidth()/Height() <= 0`），`tests/harden_pal/verify.py` **8,185 项** 3 档 WASM 0 泄漏通过。
5. **`CORE-21`（`b915f2f`）`engine/scene/hierarchy/hierarchy.cpp`**：修复 `SetParent(..., keepWorld=true)` 有限输入组合溢出污染后续 `Refresh()` 的缺陷（探针 **1,160,447 项** 4 目标逐位一致 0 泄漏）。
6. **`CORE-23`（`a081241`）`engine/scene/prefab/prefab.cpp`**：修复 5 处 Prefab/`SwitchScene` 缺陷（D1 未初始化世界校验、D2 `postUnloadCap` 漏算退休/属性上限、D3 `SwitchScene` 派生 UUID 冲突预检缺失导致误毁旧场景、D4 32 处 OOM 报告遗漏错误码、D5 `EncodeCookedPrefabFields` `UINT32_MAX` 溢出保护；从 39 失败 → **318/318 PASS** 4 目标逐位一致 0 泄漏）。
7. **`CORE-30`（`55a0dc6`）`engine/runtime_2d/presentation/time/{time_types.hpp,clock_domains.hpp,clock_domains.cpp}`**：修复 6 处呈现/UI 时钟域缺陷（P05-D1 `HostBlocked` 恢复含手动暂停边界、P05-D2 暂停误计溢出、P05-D3/D6 `BeginRedrawOnly` 状态污染、P05-D4 非活跃根丢标记、P05-D5 Q16.16 截断 120 FPS 漂移改余数进位精确对齐；经独立复核二次打回修复，**114/114 PASS** 4 目标逐位一致 0 泄漏）。

### 新增与强化自动化回归套件（已合入主线）

- `CORE-07`（`f936c0e`）：`engine/runtime_2d/tests/test_runtime_gameplay_w10.cpp` 新增 `RunCore07TimeControlRegressionTests`。
- `CORE-04`（`fc3d942`）：`engine/runtime_2d/tests/test_wave_integration.cpp` 新增 19 项旧租约/单次发布/退役内存归零断言（12,940 项通过）。
- `CORE-19`（`158904d`）：新增 `tests/abi_compat/check_public_headers.py` 与 `test_check_public_headers.py`（214/214 单头独编 + 9/9 负例 STL 检出）。
- `CORE-26`（`66982a3`）：`tests/stress_hot_reload/` 新增 Phase 0b CORE-26 坏表/版本错配/中断恢复矩阵（4,308 项 0 泄漏）。
- `CORE-27`（`6c56e99`）：`tests/wire07_generated_bindings/` 新增 `audit_script_bindings.py`、`test_binding_audit.py` 与 `AuditGeneratedTableAgainstClassDb`（306 项 + 错布局/截断/漏项负例拦截）。
- `CORE-39`（`69a394a`）：`tests/presentation/integration/test_tween_painter_w10.cpp` 补全光栅覆盖、128/129 容量边界与 `GeometryCache2D` 断言。
- `CORE-47`（`f46cd03`）：`engine/runtime_2d/tests/test_runtime_ui_components.cpp` 新增 Section 8 万项虚拟列表滚动、嵌套滚动与指标回归。

---

## 三、33 项 `Blocked` 核心缺陷索引与解锁后修复清单

> **解除条件**：由 2026-12-21 `high20-*` 原持有人（`high20-lead`、`high20-scene`、`high20-assets`、`high20-memory`、`high20-rhi`、`high20-renderer`、`high20-audio`）释放或交接历史 `Review` 锁后，即可按下方精准文件与最小反例顺序逐项修复并复跑回归。此前已在 `wave13/*` 独立复核暂存的 8 个分支（含 `wave13/rt-telemetry-feel` `e420c34` 直接覆盖 `CORE-07`/`CORE-09` 关键提交点）也可同步评审合入。

| 分组 | 编号 | 已复现核心问题摘要 | 证据与复核 | 阻塞锁持有人 |
| --- | --- | --- | --- | --- |
| P0 优先 | CORE-01 | `action_map.py` 死区 `0.12->0.32` 产物不变（`same True`）、局部常量未接线、`dash_strike` 64 位 `comboId` 在 32 位桥截断丢弃 | [CORE-01](CORE-01.md) (`rev-core-p0`) | `high20-lead` |
| P0 优先 | CORE-02 | 同步 `A↓A↑B↓` 误触发 Chord、`Edge` 丢时间戳、`consumeOnTrigger` 忽略 Chord/低优先级、`EvaluateFrame` 忽略 `EdgeKind::Cancel` | [CORE-02](CORE-02.md) (`rev-core-p0`) | `high20-lead` |
| P0 优先 | CORE-03 | 构建器接受 `2048² RGBA8` 但运行时封装 `16,777,224 B > 16,777,216 B` 拒绝；`ConfigureRuntime2DAssetBudget` 仅改外层镜像；默认 4 MiB uploadRing 预拦截；失败残留 16 MiB scratch | [CORE-03](CORE-03.md) (`rev-core-p0`) | `high20-assets`, `high20-lead` |
| P0 优先 | CORE-04 | 运行时热换/租约通过，但 12 个 Wave 10 资源管理函数无公开头文件声明，独立消费者编译失败（24 处 C2039/C3861） | [CORE-04](CORE-04.md) (`rev-r2-core`) | `high20-lead`, `high20-assets` |
| P0 优先 | CORE-05 | 解释器与 NanoAOT 双端 `world_find_nearest_entity` 截断 128→64 位 UUID，`(1,0)` 与未命中混淆、`(1,7)` 与 `(2,7)` 误改错误实体 | [CORE-05](CORE-05.md) (`rev-core-p0`) | `high20-lead` |
| P0 优先 | CORE-06 | 实测 `SceneWorld` vs daScript/NanoAOT 存在 6 处分歧（未激活实体、`layerMask=0`、偏心/旋转/剪切精灵、513 上限、溢出不对称） | [CORE-06](CORE-06.md) (`rev-r2-core`) | `high20-lead` |
| P0 优先 | CORE-07 | `PostUpdate` 回滚未撤销 `KernelTimeScaleController` 的 `timeScale=0.5`/`hitstop=100ms` 泄漏（已暂存修复 `wave13/rt-telemetry-feel` `e420c34`） | [CORE-07](CORE-07.md) (`rev-core-p0`) | `high20-lead`, `high20-scene` |
| P0 优先 | CORE-08 | Spine 4.2 组合换装/混合表/跨步目标/骨骼挂点与事件→VFX 均为测试助手，未接入 `Runtime2DApp::AdvanceFrame` 与双脚本正式入口 | [CORE-08](CORE-08.md) (`rev-core-p0`) | `high20-lead` |
| P0 优先 | CORE-09 | PAL 已修 2 缺陷并通过，Windows `windows_display_haptics` 适配器已加固（`e1d0bcd`），但脚本 `TriggerHapticsPulse` 落空与宿主调用点仍被 `high20-lead` 占 | [CORE-09](CORE-09.md) (`rev-r5-c`) | `high20-lead` |
| 基础设施 | CORE-15 | 核心 JobSystem 取消/排空通过；`tests/job_stress` 存在 2 处测试套缺陷（`verify.py` 误报 `<windows.h>` 与 `LNK1120` 缺 `nova_extension`） | [CORE-15](CORE-15.md) (`rev-core-infra`) | `high20-lead` |
| 基础设施 | CORE-16 | 核心多线程确定性归并通过；无栅栏多错批首错按线程数分歧（F1）且 `check04_job_gameplay` 仍残留历史 ADR-0021 禁 MSVC（F2） | [CORE-16](CORE-16.md) (`rev-r2-core`) | `high20-lead` |
| 基础设施 | CORE-20 | 引擎稳态 0 分配通过（2,830 项）；`bud02_memory_attribution/verify.py` 白名单缺本机 Chrome `159.0.8154.113` | [CORE-20](CORE-20.md) (`rev-r3-sim`) | `high20-assets` |
| 场景运行时 | CORE-22 | 动态空间查询对等 323k 项通过并给出统一网格分界结论；复现 `DEFECT-CORE22-01`（脏子节点溢出污染 `outHandles[0]`）+ 上游 `CORE-06` | [CORE-22](CORE-22.md) (`rev-r3-sim`) | `high20-lead` |
| 场景运行时 | CORE-25 | 5/6 固定步事务段通过（35/35 + 86/90）；Time/Haptics 段复现 `CORE-07`/`CORE-09` | [CORE-25](CORE-25.md) (`rev-r3-sim`) | `high20-lead`, `high20-scene` |
| 场景运行时 | CORE-27 | WIRE-07 + 新审计门禁通过；定位 23 项脚本绑定覆盖/截断/误差缺陷（P0=8, P1=11, P2=4） | [CORE-27](CORE-27.md) (`rev-r2-scene`) | `high20-memory`, `high20-lead` |
| 场景运行时 | CORE-28 | 差分框架与单步注错捕获（Step 6）通过；现网复现 U1–U4（`entity_custom` 与 `CORE-06` 分歧） | [CORE-28](CORE-28.md) (`rev-r3-sim`) | `high20-lead` |
| 场景运行时 | CORE-30 | `presentation/time/` 已修 6 缺陷并通过；`kernel.cpp:1090` K-D1（30 FPS 中帧停顿静默丢 1 步）与 `runtime_app_render.cpp:1335` K-D5 受锁阻塞 | [CORE-30](CORE-30.md) (`rev-r3-sim`) | `high20-scene`, `high20-lead` |
| 图形表现 | CORE-35 | 目录纹理事务通过；复现 `renderer_2d.cpp` 3 项 P1 缺陷（失败重试双递增版本、未绘制旧租约被提前销毁、同步 `WaitIdle`） | [CORE-35](CORE-35.md) (`rev-r3-render`) | `high20-lead`, `high20-rhi` |
| 图形表现 | CORE-36 | Camera2D/Targets/Null Runtime2DApp 全面通过；WASM WebGL2 链被 `runtime_project_textures.cpp:949` `-Wunused-but-set-variable` 阻断 | [CORE-36](CORE-36.md) (`rev-r3-render`) | `high20-lead` |
| 图形表现 | CORE-37 | 官方 Spine 4.2 多视图与事件去重通过；复现 3 项内部缺陷（皮肤变更未废止异步姿态、旧 `advanceSeq` 覆盖新态、>64 事件静默截断） | [CORE-37](CORE-37.md) (`rev-r2-gfxui`) | `high20-lead` |
| 图形表现 | CORE-38 | 7 套 VFX 测试全过；复现同批重复事件双触发（D1）与规则缺少 `expectedPlayGeneration` 触发同 ID 新实例（D2） | [CORE-38](CORE-38.md) (`rev-r2-gfxui`) | `high20-lead` |
| 图形表现 | CORE-39 | 几何/裁剪/128-129 容量/零泄漏通过；稳态叠加层每帧 270 次分配（未接 `GeometryCache2D`）且无公开头 | [CORE-39](CORE-39.md) (`rev-core-gfx`) | `high20-lead` |
| 图形表现 | CORE-40 | Null/CPU 组合帧 582 项 + 48 轮零增长通过；真 GPU 像素读回未测且回归文件受锁 | [CORE-40](CORE-40.md) (`rev-r3-render`) | `high20-lead` |
| UI 与文字 | CORE-41 | 字形/中英/回退/COLR 彩色 Emoji 通过；`glyph_atlas.cpp:1243-1275` 紧预算彩色页失败未回滚 `colorMemoryBytesAllocated` 阻断重试 | [CORE-41](CORE-41.md) (`rev-r2-gfxui`) | `high20-lead` |
| UI 与文字 | CORE-42 | Unicode/ZWJ/UTF-8 23k+77k+3.5k 项通过；`UiSystem` 未消费 `loc::LayoutParagraph` 且 `complex_text.cpp` 存在 G-02/G-03 分歧 | [CORE-42](CORE-42.md) (`rev-r3-ui`) | `high20-lead` |
| UI 与文字 | CORE-43 | DirectWrite OpenType 阿拉伯文整形与 UAX #9 通过；`rmlui_bridge.cpp:584` 误判阿拉伯-印度数字为强 RTL、`rmlui_font_bridge.cpp:1244` 回退错序 | [CORE-43](CORE-43.md) (`rev-r3-ui`) | `high20-lead` |
| UI 与文字 | CORE-44 | Win32 IMM32/Web/Android JNI/窗口栈通过；直调 `UiSystem` 合成事件存在 D-01..D-04（点击切焦残留 `composing`、合成删键劈开 ZWJ） | [CORE-44](CORE-44.md) (`rev-r3-ui`) | `high20-audio`, `high20-lead` |
| UI 与文字 | CORE-46 | 窗口栈 21/21 5,410 项通过；缺手柄 UI 导航切换（GAP-46-01）且键盘 Enter 绕过确认框武装延迟且不自动关闭（GAP-46-02） | [CORE-46](CORE-46.md) (`rev-r3-ui`) | `high20-lead` |
| UI 与文字 | CORE-47 | 万项 0 分配滚动 4,494 项通过；`FeedWheel` 未路由至 UI（G-01）且隐藏元素保留焦点（G-03） | [CORE-47](CORE-47.md) (`rev-r3-ui`) | `high20-audio`, `high20-lead` |
| UI 与文字 | CORE-48 | 窗口栈 21/21 + 718 项通过；`<nova-view>` 命中/点击绕过 Modal 屏障（G-01 `runtime_app_render.cpp:3541-3635`） | [CORE-48](CORE-48.md) (`rev-r3-ui`) | `high20-lead` |
| UI 与文字 | CORE-49 | DATA-03 Chrome WebGL2 103/103 + 344 项通过；复现 4 项 P1 UI 热换缺陷（主题失败泄漏重试、坏字体未拒、UI 纹理未原地热换/释放、缺原子协调器） | [CORE-49](CORE-49.md) (`rev-r4-final`) | `high20-lead`, `high20-audio` |
| UI 与文字 | CORE-50 | Spine 4.2 + UI + VFX 1,043 项与同设备 25 轮零斜率通过；复现 P2 `DEFECT-CORE50-01`（`RenderPipeline::m_committedVersions` 随 `RebindDevice` 增长 +128 B/次，关停释放）及上游受锁项 | [CORE-50](CORE-50.md) (`rev-r4-final`) | `high20-lead` |

---

## 四、已通过独立复核但待解历史锁合入的本地暂存分支（`wave13/*`）

以下 8 个分支已在启动 `CORE-01..50` 前完成双审独立验证，因遵守 `AGENTS.md` 不越权写入 `high20-*` 历史锁而保留于本地分支：

- `wave13/rt-telemetry-feel`（`e420c34`）：C23/C24 实时 `FrameTiming`/`RenderBatchShader` 遥测 + `CommitStagedWave12FeelOps`（直接解决 `CORE-07` 与 `CORE-09` 的脚本提交点与回滚问题）
- `wave13/wstack-scene-policy`（`ddcbcab`）：C16 跨场景窗口策略与系统中断恢复（`WSTACK-22..24`，24/24 6,027 项通过）
- `wave13/rendergraph-diag`（`cb4b327`）：C09 RenderGraph 执行诊断、多视口安全区裁剪与设备代次重置恢复（`C09-05..07`）
- `wave13/rhi-leak-attrib`（`6f4ff7e`）：C07 RHI 分类资源泄漏账本与延迟队列背压诊断（`GPU-09..12`，6,257 项）
- `wave13/android-haptics`（`a7eaab6`）：Android 宿主 `DisplayMetricsTransaction` 与自动静音震动契约（Windows 主机 267 项）
- `wave13/ios-haptics`（`74ca2a5`）：iOS/Metal 宿主 `DisplayMetricsTransaction`/ProMotion 与自动静音震动契约（Windows 主机 239 项，`MAC-HANDOFF-REQUIRED`）
- `wave13/qa-shader-gate`（`a7ebf57`）：QA CLI `03_shader_audit` NVSH 校验门禁与仓外 E2E 串联（44/44 + 7/7）
- `wave13/docs-w12-sync`（`29eb68e`）：Wave 12 同步文档

---

## 五、Round 6 未占用核心模块深度加固收口（`9de196b..f05f033`，16/16 独立复核全过）

全部 16 组均经 3 名独立复核人（`rev-r6-a` 6/6、`rev-r6-b` 5/5、`rev-r6-c` 5/5）在仓外独立重编并复跑通过，严格遵守 ADR-0012 零 STL、无 ABI 破坏、0 冲突合入主线（`+10,743 / -1,307` 行，69 文件）：

1. **RHI 与 RenderCore（Group A，6/6 PASS）**：
   - `44c6fb3`（`r6-rhi-sync`）：`barrier_compiler.cpp`、`tracker.cpp`、`test_sync.cpp`（RHI 56/6807 双端逐位一致）。
   - `388bf0e`（`r6-rhi-cmd`）：`command_encoder.{hpp,cpp}`、`command_stream.cpp`、`upload_ring.{hpp,cpp}`（精确有限值/溢出/重叠自拷贝/OOM 回滚）。
   - `61f7896`（`r6-rhi-compute`）：`compute_reflection.{hpp,cpp}`、`compute_protocol.{hpp,cpp}`、`compute_dispatch.{hpp,cpp}`（P18 10/416 + RHI 52/6405）。
   - `a96d776`（`r6-rhi-null`）：`null_device.cpp`、`release_owner.{hpp,cpp}`、`rhi_types.cpp`、`format.cpp`（TTAS 并发锁 + `harden_rhi_null` 3/3 2166 项 0 泄漏 + Shipping 0 泄漏）。
   - `2ec314b`（`r6-rhi-webgl2`）：`webgl2_commands.cpp`、`webgl2_internal.hpp`、`webgl2_test_main.cpp`（真机 Headless Chrome ANGLE WebGL2 22/943 含 GL-19..22 与 `WEBGL_lose_context` + Shipping 0 泄漏）。
   - `e8e0e29`（`r6-render-canvas`）：`canvas.{hpp,cpp}`、`render_target.cpp`（跨代次保护、失败句柄保留、OOM 回滚、i64 裁剪防溢出）。
2. **输入、场景快照、呈现精灵、PNG/Probe 与反射（Group B，5/5 PASS）**：
   - `7651de7`（`r6-input-raw`）：`key_codes.cpp`、`raw_events.cpp`（`harden_input` 138,788 项 3 档 WASM 逐位一致）。
   - `1f77c4d`（`r6-scene-snap`）：`snapshot/{binary.cpp,json.cpp,snapshot.hpp}`（截断/NaN/循环/UTF-8 校验，43/43 + 20 万层深度防栈溢出）。
   - `e3ec0f2`（`r6-pres-sprites`）：`quality_controller.cpp`、`quality_quota.cpp`、`sprite_extractor.hpp`、`sprite_map_format.cpp`（P14 1,322 + P22 9,541/9,535 + R2D 12,940）。
   - `24950c6`（`r6-png-probe`）：`png_decoder_2d.{hpp,cpp}`、`ai_probe/{compiler.cpp,png.cpp}`（PNG 炸弹/块序/尾部字节/NUL 修复，`harden_ai_probe` 1,933 + 76,478 模糊探针 0 泄漏 + Shipping 0 泄漏）。
   - `3ead3d4`（`r6-refl-val`）：`reflection/{call/call.cpp,value/variant.{hpp,cpp},tests/{test_call,test_value}.cpp}`（双端逐位一致 26/1,217 + 12/768）。
3. **daScript、基础哈希/目录、着色器与烘焙器、壳层（Group C，5/5 PASS）**：
   - `48f86e2`（`r6-das-mod`）：`dascript_{diagnostics,runtime_lease,language}.{hpp,cpp}`、`reload/dascript_reload.hpp`（单调生命周期代次、有界上下文池、`reload_dascript` 全过 + Shipping 0 泄漏）。
   - `646914f`（`r6-hash-cat`）：`flat_hash_map.hpp`、`test_hash.cpp`、`presentation_catalog.cpp`（`foundation` 60/7,741 + `harden_containers` 5,225 + `asset` 96,382）。
   - `2adc823`（`r6-shader-comp`）：`tools/shader_compiler` NVSH v1/v2、Container v3 与缓存安全校验（45/45 + G06 21 负例 + `test_dx_workflow` 38/38）。
   - `cc34271`（`r6-asset-baker`）：`tools/asset_baker` 路径/符号链接/图集/Prefab DAG 炸弹与原子发布回滚（35/35 + `COOK-01..06` + `asset_stress` 全过）。
   - `f05f033`（`r6-shells-hl`）：`shells/headless/runner.{hpp,cpp}`、`shells/android/game/startup_diagnostics.{hpp,cpp}`、`android_vulkan_surface.{hpp,cpp}`（18 组 + 189 项主机契约，诚实标注仅 Windows 主机契约非真机 Android 运行）。

---

## 六、Round 7 未占用核心引擎与工具链深度加固收口（`cfddd81..3219a9f`，16/16 独立复核全过）

全部 16 组均经 3 名独立复核人（`rev-r7-a` 5/5、`rev-r7-b` 6/6、`rev-r7-c` 5/5）在仓外独立重编、复跑及对抗性探针验证通过（复核中途拦下并修复 `r7-spine-ext-hdrs` 与 `r7-builder-dx` 共 4 处缺陷），零冲突合入主线（115 个文件，`+19,241 / -1,930` 行）：

1. **Foundation、RHI 绑定/设备与 Presentation 调度（Group A，5/5 PASS）**：
   - `7a73752`（`r7-found-math-text`）：`mat4`/`rect2`/`transform2d`/`vec2` 非规格化数、退化矩形、`+Inf ApproxEquals` 与空指针保护（`harden_math` 3,886、`harden_strings` 40,141）。
   - `7060e30`（`r7-found-seq-mem`）：`allocator`/`linear_arena`/`ownership`/`paged_pool`/`slab_allocator` 与 `error`/`optional`/`queue`/`small_vector`/`snapshot`/`span` OOM 回滚、对齐与重入加固（`harden_containers` 5,225、`sust01` 3 档 ASan/LSan/UBSan）。
   - `a1feb80`（`r7-found-acct-trim`）：`memory_accounting` 无撕裂并发拷贝、`domain_bound_allocator` 对齐与跨域释放记账、`host_memory_trim` 异常枚举保护、`hash.hpp` `RotateLeft64` 移位 UB 修复（3 路联合 `nova_foundation_tests` MSVC 64/8,901 + WASM ASan/UBSan 64/9,921 全部通过）。
   - `05a5eb9`（`r7-rhi-binding-dev`）：`binding.cpp`、`device_factory`/`frame_preflight`/`handles`/`surface` 与 `vulkan_requirements`（RHI 双端 56/6,807 + RenderCore 15/809 逐位一致；主机端 `test_vulkan_requirements` 8/8 双端一致）。
   - `367d05c`（`r7-pres-sched-queue`）：`confirmation_queue`/`marker_crossing`/`presentation_scheduler`/`contract/*` 溢出、乒乓跨圈、未确认读拦截与代次重置（P01 3,657、P05 1,080、P07 105,585、P12 1,461、P22 9,541/9,535、R2D 12,940）。
2. **诊断、UI 呈现桥接、脚本核心、Spine 头、平台壳层与压力套件（Group B，6/6 PASS）**：
   - `8dec081`（`r7-diag-profile`）：`diag_profile.{hpp,cpp}` 宏短路与 Shipping 脱敏、`memory_pressure.hpp` 迟滞判定（严守 `engine/diagnostics/` 恰好 7 个公共头与 Shipping 0 符号泄漏，`sust04` 4 档 316/313、`diagnostics` 1,060/1,058/817）。
   - `74e98e4`（`r7-bridges-ui-elem`）：`ui_presentation_math.hpp`、`presentation_rmlui_element.{h,cpp}` 与场景反射描述符边界校验（`nova_runtime_ui_components_tests`、`nova_runtime_2d_tests`、`nova_wave_integration_tests` 12,940、`nova_p20_tests` 10/10）。
   - `2300eb7`（`r7-script-core`）：`scripting.{hpp,cpp}` 活跃上下文引用计数与首错锁存、`reload_types.{hpp,cpp}` 修复拷贝/移动悬空 `error.message`（`test_vm` 1,482、`stress_hot_reload` 4,308、`reload_dascript` 全过）。
   - `83d2b19`（`r7-spine-ext-hdrs`）：`spn1_format.hpp`/`spine_config.hpp`/`spine_vendor_42_admission.hpp` 跨 32/64 位统一上限、`>64` 事件溢出显式报告契约与负例编禁（P03/P16/contracts + 双端 2 万次模糊探针）。
   - `f9f2688`（`r7-android-web-shells`）：`android_gles3_surface`/`android_jni`/`android_shell` 代次会话表与 EGL 丢失保护、`web_bridge.js`/`web_shell.hpp`/`native_package.hpp` 输入与清单校验（诚实标注：仅 Windows 主机与 Node 契约复验，无物理 Android 真机或移动端 Safari 实跑）。
   - `ba7ab75`（`r7-stress-suites`）：4 套核心回归大幅扩容（`entity_handle_compat` 17→337 + 1,368→1,507、`sust01` 1,062→1,905、`vfx2d` 2,054→3,158、`vfx_stress` 2,600→29,806，全部 0 泄漏 0 失败）。
3. **工具链与差分验证（Group C，5/5 PASS）**：
   - `871aa83`（`r7-builder-dx`）：`path_safety`（NTFS Junction/保留名/大小写冲突）、`scaffold`/`plugin_scaffold` 原子回滚、`templates_engine` 注入防护、`sdk_pack` 确定性归档与严格 JSON 校验、`crypto`/`dev_watch`/`doctor`（94/94）。
   - `304ffb8`（`r7-builder-prewarm`）：`prewarm`/`prewarm_v2`/`prewarm_metal`/`profiles`/`shader_inspect` 确定性、strict JSON 与 C++ 读取器上限对齐（联合 `project_builder` 146/146，仅 1 项 macOS Metal 诚实跳过）。
   - `0943628`（`r7-shader-backends`）：`toolchain`/`dxil`/`metal`/`request`/`catalog`/`fragments`/`reflection`/`cross`/`package_v2` 全面对齐 C++ 读取器限制与安全防护（88 测 72 过 16 缺外置 SDK 跳过、G06 21 负例全拦）。
   - `295f7eb`（`r7-baker-mat`）：`material`/`registry`/`sprite_map`/`demo` 与 C++ `ParseNsm1` 逐项对齐（35/35 + 12/12 + `COOK-01..06`）。
   - `3219a9f`（`r7-shader-c41-aot`）：`shader_stress`、`c41_swap`、`dascript_aot` 逐帧状态摘要差分（58/58 + 真机 Chrome WebGL2 80 tick 0 像素差 + 双端摘要一致）。

### Round 7 新暴露但受历史 `high20-lead` 锁阻塞的引擎内部缺陷（已建档待解锁修复）

1. `engine/diagnostics/memory_pressure.cpp:290-326, 369-372, 402-405`（锁：`C26-1221-strict-gnu`）：`cpuLiveBeforeBytes == softThresholdBytes` 触发 `Soft` 但 `initialTarget=0`、`RegisterCallback/ClearCallbacks` 缺 `m_inReclaim` 重入保护、汇总字段无溢出保护。
2. `engine/diagnostics/telemetry.cpp:228, 1055-1113`（锁：`C23-1220-diagnostics`）：`CpuProfiler::BeginScope` 未判空直接 `memchr`；`TelemetryCollector` 多写者 seqlock 并发产生偶数代次及 64 次重试后无保护回读。
3. `engine/vfx/vfx_cpu_runtime.cpp:189-192`（锁：`C18-1220-vfx`）：`VfxRateDistanceSim::SampleAnchorAt` 在末尾瞬移关键帧提前返回漏设 `outTeleported = curve[last].teleport`（已在 `tests/vfx2d/test_vfx2d.cpp` 以 `NOVA_VFX2D_EXPECT_DEFECT_RATE_DIST_TERMINAL_TELEPORT` 留档）。
4. `engine/vfx/vfx_system.cpp:1351-1370`（锁：`C18-1220-vfx`）：`VfxSystem::StopEffect(h, true)` 未清空 `slot->overrides.pendingBurstCount`，重启后误放旧突发粒子（已以 `NOVA_VFX2D_EXPECT_DEFECT_STOP_PENDING_BURST` 留档）。

---

## 七、Round 8 未占用模块深度加固与主线联合验证收口（`4a04ae4..c1ebefc`，15/15 + 主线联合验证全过）

### 7.1 合并后主线 `4a04ae4` 整仓联合构建与回归（`r8-main-verify`，4/4 组全过，0 失败 0 泄漏）
- **G1 MSVC x64 Release（6/6 目标联合构建）**：`nova_runtime_2d_tests`（35 套件全过、3 项 `requires=dascript` 诚实跳过）、`nova_runtime_ui_components_tests`（0 泄漏）、`nova_runtime_gameplay_w10_tests`（W10+W12+CORE-07 0 泄漏）、`nova_wave_integration_tests`（12,940 项 0 泄漏）、`nova_runtime_2d_purity_probe`（exit 0）、`nova_foundation_tests`（64 组 / 8,901 项）。
- **G2 RHI 双端对等**：`engine/rendering/rhi/verify.py` PASS（MSVC+WASM 逐位一致：RHI 56 组 6,807 项 + RenderCore 15 组 809 项，40+7 单头独编与纯度探针通过）。
- **G3 Reflection 双端对等**：`engine/reflection/verify.py` PASS（MSVC+WASM 逐位一致：Reflection 26 组 1,217 项 + Extension 12 组 768 项，C99 clang+emcc 6/6，生成器 18/18）。
- **G4 全仓工具链与脚本**：`tools/project_builder`（290 过 / 6 宿主跳过）、`tools/shader_compiler`（72 过 / 16 缺外置 SDK 跳过）、`tools/asset_baker/test_baker.py`（35/35）、`scripts`（122/122）、`check_docs.py`（211 文档 0 错误）、`test_check_public_headers.py`（6/6）。

### 7.2 Round 8 15 组独立复核通过合入主线（77 文件，`+16,697 / -1,540` 行）
- **A 组（`rev-r8-a` 5/5 PASS）**：`b566b51`（`presentation_catalog.hpp` 移动源清零 + `purity_probe`）、`dcdfab6`（PAL `haptics`/`display_metrics` 回调重入与物理尺寸一致性）、`95b3161`（Reflection `ClassDB` 冻结/别名/OOM 回滚 28/1,645）、`e60bc74`（Presentation `component_slots` ABA/僵尸回收/OOM 回滚）、`20f572e`（C99 `mock_c99_lang` 与 C21 协商测试矩阵，复核中修复 64 位对齐 UB）。
- **B 组（`rev-r8-b` 5/5 PASS）**：`817ebfa`（Windows DX12 壳层接线与 `win32_*` 5/5）、`10625ca`（daScript `standalone_cpp.py` 与 E02/VM 测试）、`e30fece`（Presentation `sprite_geometry`/`sprite_types`/`quality_types`/`target_types` 与 `shipping_probe` 0 Dev 符号）、`f55ebfb`（RHI/RenderCore 公共头契约与纯度探针）、`594937e`（Headless `main.cpp`、`ai_probe/detail.hpp`、Shader CLI）。
- **C 组（`rev-r8-c` 5/5 PASS）**：`a2f21db`（`nova_qa.py`/`work_plan.py`/`test_project_builder.py` 302 项）、`f23edc0`（治理脚本 `board`/`domain_readiness`/`nova_vendor_lock`，联合 `scripts` 150/150）、`8702558`（`harden_{math,strings,containers,handles}` 合计扩容 +394,974 项）、`b1e8973`（`harden_{input,kernel,reflection,rhi_null}` 合计扩容 +680 项）、`c1ebefc`（`soak_2d_lifecycle`/`stress_multiworld`/`stress_unicode_i18n`/`ui_window_stack` 合计扩容 +11,114 项）。

### 7.3 Round 8 暴露的新缺陷（未占用项立即排入 Round 9 修复）
- **未占用可直接修复**：`engine/foundation/sequence/array.hpp`（3 处缺陷：`:225-228` 未对齐 `Reserve`、`:294-301` 重入 `Clear` 双析构、`:229` 不可移动平凡拷贝 `memcpy`）；`engine/rendering/rhi/commands/command_stream.cpp` vs `webgl2_test_main.cpp`（Round 6 `CaseGl21` 零裁切/负视口 3/943 分歧）；`engine/asset/texture_hydrator.hpp`（`Rebuild`/`ReleaseDevice` 提前销毁外部视图或旧租约仍活跃的纹理）；`engine/scene/presentation/instance_pool.cpp`（`:394,:489,:313,:419,:437,:455` 与缺 `Reset/Shutdown`）。
- **已查明受锁或待查状态**：`engine/runtime_2d/presentation/sprites/sprite_geometry.cpp`、`engine/extension/nova_extension.c`、`tools/qa_cli/qa_core/{runner,session}.py`、`tests/presentation/P04/verify.py:114`（将在 Round 9 逐文件核查写权后修复全部未占用项）。

---

## 八、Round 9 真实缺陷清零修复与深度套件强化收口（`09fdfb5..2f04ac9`，16/16 独立复核全过）

全部 16 组均经 3 名独立复核人（`rev-r9-a` 6/6、`rev-r9-b` 5/5、`rev-r9-c` 5/5）在仓外独立重编与对抗复跑通过（复核中途拦下并修复 `r9-fix-array` `Reset()` 重入 UAF 与 `r9-sust03-compat` 4 槽饱和覆写），零冲突合入主线（63 文件，`+14,433 / -760` 行）：

1. **Round 8 暴露缺陷全量修复（Group A，6/6 PASS）**：
   - `b232eaf`（`r9-fix-array`）：修复 `engine/foundation/sequence/array.hpp` 4 处缺陷（`Reserve` 对齐检查、`Clear`/`Reset` 重入双析构/UAF、`TrySwapRemove` 顺序、不可移动平凡拷贝 `memcpy`），正式启用 `test_harden_containers.cpp` 全部 4 项断言（`nova_foundation_tests` 64/8,921、`harden_containers` 5,447、`sust01` 1,905 全过 0 泄漏）。
   - `6a02d6e`（`r9-fix-rhi-gl21`）：对齐 `CommandEncoder` / `ValidateStructuralPayload` / `ProcessWebGL2CommandRecord` 三端视口与裁切契约，修复 `GL-21` 3/943 失败（`rhi/verify.py` 56/6,807 + 15/809 逐位一致，真机 Headless Chrome ANGLE RTX 3060 Ti `webgl2/verify.py` **22/22 组 / 982/982 项 0 失败** + Shipping 0 符号泄漏）。
   - `cdf09ab`（`r9-fix-tex-hydr`）：修复 `engine/asset/texture_hydrator.hpp` 健康设备 `Rebuild`/`ReleaseDevice` 提前销毁外部 `TextureView` 或旧 CPU `ReadLease` 活跃纹理的缺陷（`asset/verify.py` 96,382、`asset_stress` 154,812、`P07` 105,585、`nova_catalog_texture_transaction_tests`、`nova_offscreen_retire_tests` 全部 0 泄漏）。
   - `22aee79`（`r9-fix-inst-pool`）：修复 `engine/scene/presentation/instance_pool.{hpp,cpp}` `tailGeneration` 回绕、非有限 `deltaTime`、零世界/零代次，并补齐 0 泄漏 `Reset()`/`Shutdown()`。
   - `53a7edc`（`r9-r2d-purity-docs`）：强化 `arena_simulation.hpp`、`purity_probe.cpp` 与 `scripts/check_docs.py`（CRLF 续行与注释绕过 `#include` / `<bits/stdc++.h>` 拦截，`scripts` 单元测试 158/158 全过）。
   - `9435dbf`（`r9-fix-p04-pres`）：修复 `tests/presentation/P04/verify.py:114` 过期计数断言并强化 P04/P05/P07（P04 7/7 399 项 + 43/43、P05 9/9 1,318 项 MSVC+WASM UBSan、P07 105,635 项）。
2. **ABI、打包、WASM OOM、内存域与运行时套件（Group B，5/5 PASS）**：
   - `621a94d`（`r9-ext-abi-hdrs`）：加固 C99 `nova_extension_api.h`/`nova_extension_reload.h` 与 `abi_compat`（编译期检查 137→285，377 项双端全过）。
   - `5a26d60`（`r9-pkg-hdrs-export`）：加固 C25 全部 5 份公共头（+100 条 `static_assert`）与 `tests/export`（`test_delivery_modes` 6→12、3 档 WASM 0 泄漏）。
   - `89bce1c`（`r9-stress-wasm-oom`）：强化 `oom_allocator` 与 3 阶段 OOM 恢复扫描（1,180→2,730 项，注错 113→358，恢复 6→20，0 泄漏）。
   - `8e7355a`（`r9-memory-domains`）：按 ADR-0030 权威 fail-closed 契约对齐 `MEM-04` 并扩容至 3,474 项（+510，Release/ASan/UBSan/LSan/Threads/Shipping 全过）。
   - `24881da`（`r9-scene-data01`）：`scene_stress`、`data01_cook_runtime`（763→1,301）、`shader_runtime`（9,837→10,151）三档 WASM 0 泄漏通过。
3. **呈现、UI、兼容迁移、打包与诊断探针（Group C，5/5 PASS）**：
   - `0a05d47`（`r9-pres-p18-p22`）：修复 `P18/verify.py` ADR-0012 `<type_traits>` 白名单与 `CheckedAddU64` 歧义（`P18` 13/569、`P12` 6/1,461、`P22` 9,541/9,535 全过）。
   - `3a8d075`（`r9-ui-data03`）：`tests/ui` 18/18 0 泄漏 + 真机 Chrome `data03_ui_autobind` 103/103 0 GL 错误 0 泄漏。
   - `7c28593`（`r9-sust03-compat`）：严格 ISO C99 加固 5 份插件夹具（55/55 + `emcc`/`clang`/`MSVC` 5/5 0 警告）。
   - `00bdc1f`（`r9-bundle-wasm2d`）：加固 `bundle_host`/`bundle_package`（真机 Chrome `bundle/verify.py` 49/49 268 项 0 泄漏；`tests/wasm_budget_2d/*` 因 `HudFactory.cmake` 受 `C26-1220-static-hud` 锁保护而诚实保持原样）。
   - `2f04ac9`（`r9-diag-asan-native`）：`diagnostics/verify.py` 7 公共头 0 Shipping 符号、`reload/verify.py` 39/39、`asan_native` 14/14 + MSVC Release/Debug 9/9（主机缺 MSVC ASan 库诚实标注 `asan=BLOCKED`）。

### Round 9 新暴露引擎缺陷
- `engine/rendering/rhi/device/device_base.cpp:3408`（`DeviceBase::RecordCommittedTextureWrite`，及相关 `:139/:246/:3486`）：`DeviceBase::Submit` 提交 `CopyBufferToTexture` 后若 `writtenRegions.Reserve` OOM 被静默吞掉，`Submit` 返回成功但 `IsTextureSubresourceWritten` 仍为 `false`（已在 `tests/stress_wasm_oom/scenarios_subsystems.cpp` 以 `NOVA_R9_ENABLE_UNOWNED_RHI_WRITTEN_REGION_OOM_CHECKS=0` 建档）。

---

## 九、Round 10 剩余核心头、真机 GPU 套件、P01–P20 与 Post-R9 主线联合验证收口（`3711012..810a90d`，15/15 + 24/24 全过）

### 9.1 Post-R9 主线 `3711012` 整仓联合构建与真机 GPU 验证（`r10-main-verify`，4 大组 / 24 套件全过，0 失败 0 泄漏）
- **MSVC x64 Release（8 目标 + 5/5 Win32 CTest）**：`nova_runtime_2d_tests`、`nova_runtime_ui_components_tests`、`nova_runtime_gameplay_w10_tests`、`nova_wave_integration_tests`（12,940）、`nova_runtime_telemetry_tests`（96）、`nova_runtime_2d_purity_probe`、`nova_foundation_tests`（64/8,919）、`nova_headless_tests`（18 组）、Win32 `win32_*` 5/5 全过。
- **双端与真机 Chrome ANGLE RTX 3060 Ti WebGL 2.0**：`rhi/verify.py`（56/6,807 + 15/809 双端逐位一致）、**真机 `webgl2/verify.py` 22/22 `GL-01..22`（982 项 0 失败 + `WEBGL_lose_context` 像素一致 + Shipping 0 符号）**、`reflection/verify.py`（28/1,645 + 12/1,005 + C99 6/6）、`asset/verify.py`（96,382）、`scene/verify.py`（43/43）。
- **核心强化套件与全套工具链**：`harden_containers`（5,447）、`memory_domains`（3,474）、`P04`（7/7 + 43/43）、`P18`（13/569）、`sust03_compat_migration`（55/55）、`project_builder`（302，6 跳过）、`shader_compiler`（88，16 缺 SDK 跳过）、`asset_baker`（35/35）、`scripts`（158/158）、`check_docs.py`（211 文档）。

### 9.2 Round 10 15 组独立复核通过合入主线（64 文件，`+22,344 / -1,471` 行）
- **A 组（`rev-r10-a` 5/5 PASS）**：`ad6719d`（Foundation `color`/`integer_math`/`pcg32`/`capacity` + `test_migration` 68/9,136）、`7bee2d4`（Input/PAL/GLES3 公共头，复核中修复 IEEE-754 倒数溢出与 `GLsizei` 边界）、`8d08cfc`（`runtime/verify_fuzz04` + `verify.py` 3 档 0 泄漏）、`5aca89b`（`e2e_asset_bake` 27,867x3 + `e2e_script_ui` 494）、`b8ee0ce`（真机 Chrome `wire03_rendergraph_2d` 0 像素差 + `wire07_generated_bindings` 376 项）。
- **B 组（`rev-r10-b` 5/5 PASS）**：`9e6273f`（真机 Chrome `render2d_gpu` 0 像素差 + `probe08_gpu`，复核中对齐 14 键 `PROBE_NEGATIVES` 契约）、`4217871`（真机 Chrome `check01_batcher_gpu` + `check03` 1,254 + `check04` WASM+MSVC 6 模式逐位一致）、`1fa286a`（`rhi_gles3` 206 + `android` 276/1,018 仅主机契约）、`02d09e9`（`final-review` 指标与 NDK 工具严格 JSON/路径/防虚报）、`a583cc2`（`authoring` QA 重载桥/纯度探针/双分配器真实泄漏统计 34/34）。
- **C 组（`rev-r10-c` 5/5 PASS）**：`9726a25`（P01 3,782 / P02 239 / P03 63 0 符号）、`50ba3f7`（P06 370 / 修复 P11 编译断裂 801 / P15 475）、`6949980`（P16 277 / P17 11 套件）、`46621de`（修复 `P19/CMakeLists.txt` 缺 `vfx_cpu_runtime.cpp` 导致的 `LNK2019` 15+7 套件全过 / P20 Spine 4.2 318 项）、`810a90d`（`presentation/integration` 7+7 / P08 101 / P09 11）。

### 9.3 Round 10 新暴露缺陷（排入 Round 11 核查修复未占用项）
- `engine/foundation/tests/test_accounting.cpp:14,16` vs `cmake/check_foundation_links.py`：`<windows.h>`/`<pthread.h>` 触发 `nova_verify_foundation_links` 失败。
- `tests/presentation/P17/verify.py`：`vfx_canvas_output.cpp` 编译漏挂 `engine/vfx/vfx_cpu_runtime.cpp`。
- `tests/final-review/verify.py`：`tests/ai_probe/verify.py` 未分类导致 `test_outside_batch_classification_zero_uncategorized` 失败。
- `engine/platform/gles3/gles3_device.cpp`（`WriteTexturePixels` 32 位溢出、`ReadTextureRGBA8TopLeft` mip-0 边界、`u32->EGLint` 缺上界）；`engine/extension/spine/private/spine_vendor_42_bridge.cpp:378,:441`（`>64` 事件静默丢弃与未校验 JSON 空指针崩溃）；`tests/authoring/{qa_reload_bridge.cpp,CMakeLists.txt}`（无效分配器放行与 MSVC 链接标志泄漏）。

---

## 十、Round 11 剩余缺陷清零与全仓未占用套件闭环收口（`ea0e632..51285c8`，16/16 独立复核全过）

全部 16 组均经 3 名独立复核人（`rev-r11-a` 6/6、`rev-r11-b` 5/5、`rev-r11-c` 5/5）在仓外独立重编与三路合并复跑通过（复核中途拦下并修复 `industrial_budget/common.py` `Fraction` 三路集成冲突与 `tests/blind` 尾部空行），零冲突合入主线（76 文件，`+15,730 / -1,525` 行）：

- **A 组（`rev-r11-a` 6/6 PASS）**：
  - `a256a58`（`r11-fix-found-links`）：修复 `test_accounting.cpp` 系统头触发 `nova_verify_foundation_links` 失败（MSVC+WASM 双端 36/36 单头与链接器全过，`nova_foundation_tests` 68/9,136 & 10,156）。
  - `6573497`（`r11-fix-p17-pres`）：修复 `tests/presentation/P17/verify.py` 漏挂 `vfx_cpu_runtime.cpp`（P17 11 套件 + `vfxChannelRngLinkProbe=PASS`、P10 38 项、`contracts` 通过）。
  - `314ed41`（`r11-fix-auth-rhi`）：修复 `tests/authoring/CMakeLists.txt` MSVC 链接标志 `LNK4044` 泄漏（0 警告），加固 `conformance_common.hpp` 与 `run_d3d12_hardening.py`（**RTX 3060 Ti 真机 D3D12 硬件实跑通过 `status=passed_hardware_d3d12`**）。
  - `496ad3c`（`r11-vma-render-hdrs`）：加固 `vma.cpp` 与剩余 6 份 RHI/RenderCore 公共头（`rhi/verify.py` 双端逐位一致 + 真机 Chrome `webgl2/verify.py` 22/22 全过）。
  - `4f5b609` & `8e6be71`：`final-review` 42/42 全过、`check02_asset_evict` 679,500x3 全过、联合 `scripts/test_*.py` **176/176 全过**。
- **B 组（`rev-r11-b` 5/5 PASS）**：
  - `32b1f39` + `a294db6` + `4bac0bb`：`tests/industrial_budget` 全套 25 个文件三路加固，独立三路合并验证 **121/121 OK**（未放宽任何原始预算阈值）。
  - `f5386d6` & `e52352a`：`reload_dascript`（`ergonomics=536`, `shipping=80`, `leaked_obj=0 leaked_map=0`）与 `stress_hot_reload`（50 轮 daScript 0.6.6 热重载 4,855 项 0 泄漏 + 12/12）。
- **C 组（`rev-r11-c` 5/5 PASS）**：
  - `b4b3422`（`r11-ai-probe-diag` + `R11-FIX-PROFILES-STRIP`）：修复 Round 7 `304ffb8` 在 `profiles.py` 引入的 `stripPolicy` 优先级回归，使 `harden_export/verify.py` 全三阶段 **1,095/1,095 恢复通过** + `test_target_profiles.py` 11/11 + `ai_probe` 96+23（0 Shipping 符号）+ `harden_diag` 2,357/2,312（严守 7 公共头与 0 Shipping 符号）。
  - `9ee89f0`、`0ed5db6`、`4a8784c`、`51285c8`：`web_host`/`device`（25/25 + 真机 Chrome `device/verify.py` 14/14 诚实标注 `performance=blocked`）、`blind` 纯度/模式/Shipping 夹具（仅引擎夹具加固，无盲测外推）、以及 `vulkan_android` 2 路主机契约合并验证（342+653 项，严格标注仅 Windows 主机离线契约，无真机 Android 运行声称）。

---

## 十一、Round 12 跨后端真机像素一致、CMake 工具链隔离、剩余引擎头与 Post-R11 主线联合验证收口（`fc59941..3f98134`，15/15 + 4/4 全过）

### 11.1 Post-R11 主线 `fc59941` 整仓联合构建与双真机 GPU 验证（`r12-main-verify`，4 大组全过，0 失败 0 泄漏）
- **MSVC VS 17 2022 x64 Release（RmlUi `rmlui-58c75153`，0 `LNK4044`）**：`nova_verify_foundation_links`（36/36 单头、46 C++、321 includes、0 违规）、`nova_foundation_tests`（68/9,136）、`nova_runtime_2d_tests`（35 套件）、`nova_runtime_ui_components_tests`、`nova_runtime_gameplay_w10_tests`、`nova_wave_integration_tests`（12,940）、`nova_runtime_telemetry_tests`（96）、`nova_runtime_2d_purity_probe`、`nova_headless_tests`（18 组）、Win32 `win32_*` 5/5、`tests/authoring`（0 `LNK4044`，`nova_qa_runner` + `nova_qa_purity_probe` 0 泄漏）。
- **真机双 GPU（RTX 3060 Ti D3D12 + Chrome ANGLE WebGL 2.0）与核心模块**：真机 D3D12 `run_d3d12_hardening.py`（`passed_hardware_d3d12`，Debug+GBV+DRED 0 错 0 警 0 泄漏，epoch 1→2→3 设备丢失恢复，perf p50 1.01x）、真机 Chrome ANGLE `webgl2/verify.py`（22/22 `GL-01..18` / 982 项 0 失败 + `WEBGL_lose_context` 恢复 + Shipping 0 符号）、`rhi`（56/6,807 + 15/809 双端一致）、`reflection`（28/1,645 + 12/1,005 + 18/18）、`asset`（96,382）、`scene`（43/43）。
- **Post-R11 专项回归与工具链**：`harden_export`（3 阶段 1,095/1,095 同指纹 `83c53b0bb6c9d309`）、`harden_diag`（4 配置 2,357/2,312 0 泄漏）、`P17`（11 套件）、`P19`（MSVC 15+7 & Slang 7 SPIR-V + 7 DXIL）、`industrial_budget`（121/121）、`reload_dascript`（881 项）、`stress_hot_reload`（50 轮 4,855 项 0 泄漏）、`project_builder`（302，6 跳过）、`shader_compiler`（88，16 跳过）、`asset_baker`（35/35）、`scripts`（176/176）、`check_docs.py`（211 文档）。

### 11.2 Round 12 15 组独立复核通过合入主线（65 文件，`+15,852 / -2,724` 行）
- **A 组（`rev-r12-a` 5/5 PASS）**：
  - `2097d64`（`r12-gpu-pixel-parity`）：修复 `parity_scenes.hpp` `RunSceneV06` 聚合初始化基线编译断裂（缺失 `childYSortRange`）与部分初始化/提前返回 GPU 句柄泄漏；**RTX 3060 Ti 真机 D3D12 vs 真机 Chrome ANGLE WebGL 2.0 像素一致性 12/12 场景全过**（冻结 P00 容差未放宽，0 错误 0 警告 0 泄漏，含 3 项负例精准拦截与 2 项设备重建零差恢复）。
  - `668abfc`（`r12-cmake-platform`）：加固 `NovaPlatform.cmake` / `NovaDasNano.cmake` 跨工具链标志隔离、退役平台与后端拒绝、协议摘要校验，回归测试 `3 -> 12` 全过 + `ci/test_nova_das_nano.py` + 实跑 MSVC/Emscripten 配置通过。
  - `abb1dc2`（`r12-last-engine-hdrs`）：加固最后 6 份未改引擎公共头（`callback.hpp`、`fixed_array.hpp`、`ui_presentation_rmlui_host.hpp`、`ui.hpp`、`debug_draw.hpp`、`diagnostics.hpp`，零 STL/RmlUi 泄漏，严守 7 诊断头与 0 Shipping 符号）。
  - `6680c58` & `9fb2caf`：补强 `asset_stress`（165,470 + 23,367，含 Round 9 纹理水合器 34 步 OOM 回滚）、`memory_domains`（4,272 + 成本探针 0 堆分配）、`vfx2d` 画布适配器与纯度探针、`harden_input_adapter`（114 -> 1,569 项 0 泄漏 3 档一致）。
- **B 组（`rev-r12-b` 5/5 PASS）**：`b13cc74`（修复 `sust04_bench.cpp` `CrashMarkerRecord` 校验和未重算缺陷与 `sust04_crash_proc` 子串误命中，加固 `plugin_rec06_ok_c99.c` 严格 ISO C99，55/55 全过）、`493f754`（`wire07` 严格 JSON/NTFS 联接防护/零 STL 句柄代次表，376 项 + 10/10）、`00391cc`（`abi_compat` 214/214 公共头零泄漏 + 严格 C99 布局冻结 + ASan/UBSan 377 项）、`98a7dee`（Android 主机套件 35/36 1 项诚实缺 `JAVA_HOME` 跳过 + `render2d_gpu/test_indexed.py` 纯 stdlib 13/13）、`9b32710`（`bundle` 真机 Chrome 49/49 + `bud02` 溢出/负值防护 8/8，诚实标注主机缺 Pillow 与 Chrome 版本白名单边界）。
- **C 组（`rev-r12-c` 5/5 PASS）**：`48f7ff7`（真机 Chrome `dascript_aot` 80 步双帧 0 像素差 + `data03_ui_autobind` 115/115 0 GL 错误 0 泄漏）、`a30d234`（`entity_handle_compat` 半零 `WorldKey` 拒绝 2,162 项 + `shader_runtime` NVSH v2/MTLB 10,221 项x3）、`7fb6b21`（`c41_swap` 3 份 Node/Chrome 驱动安全边界加固 + 29/29）、`d0fbe88`（`diagnostics/bench_overhead` Shipping 0 符号 + `data01` 1,301x3 + `scene_stress` 1,000 步x3）、`3f98134`（`stress_wasm_oom` 2,730x2 + `stress_multiworld` 46,077x3 + `soak_2d_lifecycle` 478,609x3 + 10/10）。

### 11.3 Round 12 新暴露的未占用引擎缺陷（排入 Round 13 直接修复）
- `engine/ui/presentation_rmlui_element.cpp:269-275, 353-394`（未占用）：`NovaViewElement::OnRender()` 在 `RenderSlotInPlace()` 返回后未重新校验 `g_activeScope.bridge != nullptr`（重入注销可触发空指针解引用）；`UnregisterNovaViewRmlUiElementScope()` 直接清零 `g_scopeDepth` 缺少作用域代次令牌导致活跃 `ScopedRmlUiPresentationRenderFrame` 错弹；`bindings.Size() > kMaxDocuments` 静默截断且空 `bridge` 压栈会遮蔽外层作用域。
- `engine/diagnostics/debug_draw.cpp:252, 326, 395`（未占用）：`PushRect2D` / `DebugDraw2D::Rect` / `DebugDraw2D::Grid` 仅校验 `rect.IsFinite()` 未校验 `rect.End().IsFinite()`（`FLT_MAX + FLT_MAX` 溢出）；`Push*2D` 未拒绝越界 `DebugDrawSpace` 枚举值。

---

## 十二、Round 13 缺陷清零、全部剩余未占用引擎头/CI/验证器闭环与 Post-R12 双真机联合验证（`f07d8d2..a75e753`，15/15 + 32/32 全过）

### 12.1 Post-R12 主线 `f07d8d2` 整仓联合构建与双真机 GPU + 像素一致验证（`r13-main-verify`，4 大组 32 项全过，0 失败 0 泄漏）
- **MSVC VS 17 2022 x64 Release（11/11 PASS，0 `LNK4044`）**：`nova_verify_foundation_links`（36/36 单头）、`nova_foundation_tests`（68/9,136）、`nova_runtime_2d_tests`、`nova_runtime_ui_components_tests`、`nova_runtime_gameplay_w10_tests`、`nova_wave_integration_tests`（12,940）、`nova_runtime_telemetry_tests`、`nova_runtime_2d_purity_probe`、`nova_headless_tests`（18 组）、Win32 `win32_*` 5/5、`tests/authoring`（0 `LNK4044`，0 泄漏）。
- **真机双 GPU（RTX 3060 Ti D3D12 + Chrome ANGLE WebGL 2.0）与跨后端像素一致（3/3 PASS）**：`run_d3d12_hardening.py`（`passed_hardware_d3d12`，Debug+GBV+DRED 0 错 0 警 0 泄漏，epochs 1→3 恢复）、`webgl2/verify.py`（22/22 `GL-01..18` / 982 项 0 失败 + `WEBGL_lose_context` 恢复 + 0 Shipping 符号）、**`gpu_pixel_parity/run_pixel_parity.py` 12/12 场景全过**（7 正常/边界 PASS + 3 负例拦截 + 2 重建零差恢复）。
- **Post-R12 专项套件与工具链（18/18 PASS）**：`cmake/test_nova_platform.py`（12/12）、`ci/test_nova_das_nano.py`、`abi_compat`（377x3）、`wire07`（376）、`sust04`（4 档）、`sust03`（55/55）、真机 Chrome `dascript_aot`（80 步 0 像素差）/`data03_ui_autobind`/`bundle`（49/49）、`asset_stress`（165,470x3）、`memory_domains`（4,272）、`vfx2d`、`harden_input`（139,158x3）、`diagnostics`（7 公共头 0 Shipping 符号）、`stress_wasm_oom`（2,730x2）、`scripts/test_*.py`（176/176）、`check_docs.py`（211 文档）。

### 12.2 Round 13 15 组独立复核通过合入主线（66 文件，`+11,700 / -1,415` 行）
- **A 组（`rev-r13-a` 5/5 PASS）**：
  - `3aba9a4`（`r13-fix-rmlui-elem`）：修复 `engine/ui/presentation_rmlui_element.cpp` 重入注销空指针解引用、单调作用域代次令牌与 `bindings.Size() > kMaxDocuments` / 空桥静默遮蔽问题（MSVC 套件 + 真机 Chrome `data03` + 117+41 项重入对抗探针全过，保持 `sizeof == sizeof(bool)` 零 ABI 变化）。
  - `24ccd00`（`r13-fix-debug-draw`）：修复 `engine/diagnostics/debug_draw.cpp` `PushRect2D`/`Rect`/`Grid` 缺失 `rect.End().IsFinite()`、`FLT_MAX` 网格步进停滞与越界 `DebugDrawSpace` 枚举校验（`diagnostics`/`harden_diag`/`sust04` + 101+50 项 ASan/UBSan 探针全过，保持 7 公共头与 0 Shipping 符号）。
  - `741c674`、`8165564`、`75438b4`：完成全部最后未改核心头文件与实现加固——Foundation 文本/UTF-8（Table 3-7 截断前缀/代理项/编码溢出/自别名回滚，36/36 + 68/9,136 + 16,783 探针）、Asset 聚合头/`hydration.cpp` 契约单元/`verify.py`（96,382 + 165,470x3）、Scene 剩余 3 公共头与 `legacy_hud_locale.hpp`（16/16 单头 + 43/43 + 12,940）。
- **B 组（`rev-r13-b` 5/5 PASS）**：`4c8fa03`（`presentation/time/*.hpp` 4 公共头）、`225caa1`（`presentation` contract/quality/sprites/targets 5 公共头）、`58a1fe0`（Reflection/RHI binding/Scripting 5 公共头）、`6bd5d18`（8 份引擎 `test_harness`/`test_main` 溢出饱和/非空验证/真机 Chrome WebGL2 22/22）、`d5dd7b5`（`ci/*.py` 6 份 CI 门禁与单测 `45 -> 60` 全过，复核拦下并彻底修复词法祖先 NTFS 联接绕过漏洞）。
- **C 组（`rev-r13-c` 5/5 PASS）**：`5df85d5`（`webgl2`/`input`/`dascript` 3 份模块 `verify.py`，真机 Chrome 22/22）、`ef20a19`（`asset_baker`/`shader_compiler` 2 份工具 `verify.py`，诚实保留缺 `glslangValidator.exe` 退出码 2 边界）、`4fba5c6`（`harden_containers`/`harden_math`/`sust01_container_san` 7 份探针与验证器，ASan/UBSan/LSan 实爆全过）、`c25ff96`（`harden_ai_probe`/`harden_ui_layout`/`stress_unicode_i18n` 5 份文件，强制守住 `certified=false`/`certifiedShaping=false` 诚实不变量）、`a75e753`（6 份核心套件 `verify.py` 严格 JSON/NTFS 联接/子进程超时/7 诊断头 0 Shipping 符号加固全过）。

### 12.3 Round 13 新暴露的未占用引擎缺陷（排入 Round 14 直接修复）
- `engine/runtime_2d/presentation/time/marker_crossing.cpp`（未占用）：`EvaluateMarkerCrossings` 未校验 `req.loopMode`（`>= 3` 越界枚举导致 Pass 1 与 Pass 2 分支分歧）。
- `engine/runtime_2d/presentation/time/confirmation_queue.cpp`（未占用）：`ZeroDeltaTransferBatch::ComputeTrajectoryDigest()` 直接按公有可变 `stepCount`/`recordCount` 索引未按 `kMaxSteps`/`kMaxRecords` 截断（越界读风险）。
- `engine/runtime_2d/presentation/time/presentation_scheduler.cpp`（未占用）：`DeviceAdvanceLedger::RecordPresentFailed` 未校验 `key.IsValid()`，且未在 `gs->isolated` 或旧 `activeDeviceEpoch` 下阻断状态写污染。

---

## 十三、Round 14 表现时间缺陷清零、R13 三项主线回归修复与全仓剩余 31 份 `verify.py` 闭环（`33aaac9..bd143a9`，7/7 独立复核全过）

### 13.1 Post-R13 主线 `33aaac9` 联验暴露的 3 项回归（均已当轮清零）
- `r14-main-verify` 在 `33aaac9` 上通过了 29/32 项（含 MSVC 10/11、真机 RTX 3060 Ti D3D12 + Chrome ANGLE WebGL2 22/22 + 12/12 像素一致、CI 60/60、`cmake` 12/12），并精准拦下 3 项 Round 13 交叉回归，已由 `e9f6fb1`（`r14-fix-r13-regressions`）当轮全部修复并经独立复核通过：
  1. `engine/foundation/tests/test_harness.hpp` 移除超出 ADR-0012 支持集的 `<limits.h>`（改用 `<stdint.h>` `INT32_MAX`/`INT32_MIN`），`nova_verify_foundation_links` 恢复 **36/36 PASS**。
  2. `engine/foundation/text/string_view.hpp` 移除裸 `<assert.h>`/`assert(...)`（消除 Debug WASM 意外导入 `env.__assert_fail`），`tests/diagnostics/verify.py` 恢复 **3 档全过 / 0 意外导入 / 7 公共头 / 0 Shipping 符号**。
  3. `tests/sust01_container_san/verify.py` 增加 `_format_emconfig_raw_path()` 校验并恢复 `CACHE = r'...'` 格式，`scripts/test_*.py` 恢复 **176/176 PASS**（连带 `webgl2/verify.py` 尾部检查全部恢复绿色）。

### 13.2 Round 14 7 组独立复核通过合入主线（38 文件，`+7,943 / -711` 行）
- **A 组（`rev-r14-a` 4/4 PASS）**：
  - `b54e6c0`（`r14-fix-pres-time`）：清零 Round 13 新发现的全部 3 项 `presentation/time/*.cpp` 缺陷（`marker_crossing.cpp` `IsValidLoopMode` 前置拦截、`confirmation_queue.cpp` `ComputeTrajectoryDigest()` 边界截断、`presentation_scheduler.cpp` `RecordPresentFailed` `key.IsValid()` + `isolated`/`activeDeviceEpoch` 防护；P05 MSVC+WASM 1,318、MSVC Runtime2D/W10/Wave 12,940、P04、P18 及 109 项 ASan/UBSan 对抗探针全过）。
  - `e9f6fb1`（`r14-fix-r13-regressions`）：当轮修复上述 3 项 Round 13 回归（`nova_verify_foundation_links` 36/36、`nova_foundation_tests` 68/9,136、`diagnostics` 0 意外导入、`sust01` ASan/UBSan/LSan LIVE、`scripts` **176/176**）。
  - `6517978`（`r14-verify-gpu-web`）与 `e125816`（`r14-verify-pres-p`）：加固剩余 8 份 GPU/Chrome WebGL2 与 9 份 `presentation/P*` `verify.py`（全词法祖先 NTFS 联接防护、严格 JSON 拒 NaN/重复键、`shell=False`+正超时、`PYTHONDONTWRITEBYTECODE=1`、Chrome 进程树 `finally` 清理；真机 Chrome `bundle`/`dascript_aot`/`data03`/`wire03` 与全部 9 份 P02..td022 实跑全过）。
- **B 组（`rev-r14-b` 3/3 PASS）**：
  - `401491f`（`r14-verify-sys-a`）与 `e2d5143`（`r14-verify-sys-b`）：加固最后 14 份核心/系统 `verify.py`（复核拦下并修复 `tests/final-device/verify.py` Chrome `Popen` 未置于 `finally:` 的进程泄漏缺陷；严守 `blind`/`device`/`asan_native`/`rhi_gles3`/`vulkan_android`/`final-device` 诚实边界与主机构建声明）。
  - `bd143a9`（`r14-docs-tasks-sync`）：同步 `docs/TASKS.md` 与 Rounds 1–13 实测台账（保留全部原有编号与 L3 25/25、`product_release_gate = BLOCKED` 诚实评级）。

### 13.3 Post-R14 最终主线全绿收口联验（`r15-final-verify` on `3b47727`，4 大组 28/28 全部 PASS，0 失败 0 泄漏）
- **MSVC VS 17 2022 x64 Release（11/11 PASS）**：`nova_verify_foundation_links`（36/36 单头、46 C++、330 includes、0 违规）、`nova_foundation_tests`（68/9,136）、`nova_runtime_2d_tests`、`nova_runtime_ui_components_tests`、`nova_runtime_gameplay_w10_tests`、`nova_wave_integration_tests`（12,940）、`nova_runtime_telemetry_tests`（96）、`nova_runtime_2d_purity_probe`、`nova_headless_tests`（18/18）、Win32 `win32_*` 5/5、`tests/authoring`（0 `LNK4044`）。
- **真机双 GPU（RTX 3060 Ti）与跨后端像素一致（3/3 PASS）**：真机 D3D12 `run_d3d12_hardening.py`（`passed_hardware_d3d12` 0 错 0 警 0 泄漏）、真机 Chrome ANGLE `webgl2/verify.py`（22/22 / 982 项 + `WEBGL_lose_context` + Shipping 0 符号 + 尾部 `scripts` 176/176 全过）、真机 `gpu_pixel_parity/run_pixel_parity.py`（**12/12 场景全过**，0 错 0 泄漏）。
- **回归清零与核心套件（10/10 PASS）**：`diagnostics`（7 公共头、0 意外 WASM 导入、0 Shipping DebugDraw 符号）、`sust01_container_san`（ASan/UBSan/LSan 实爆 3/3）、`P04`/`P18`/`P19`/`P20`、真机 Chrome `bundle`（268/268）/`dascript_aot`（80 步 0 像素差）/`data03_ui_autobind`/`device`（14/14，`performance=blocked` 诚实标注）。
- **CI、CMake、脚本与文档门禁（4/4 PASS）**：`ci`（60/60）、`cmake/test_nova_platform.py`（12/12）、`scripts`（176/176）、`board.py` & `check_docs.py`（211 文档，0 错误），仓库 0 `__pycache__`、工作区洁净。

---

## 十四、Round 15 真机 VFX/P18 硬件 E2E、P22/P24/TD025、ISO C99 ABI 插件与 Android 主机套件加固（`5c4528b..8899f7b`，7/7 独立复核全过）

全部 7 组均经 2 名独立复核人（`rev-r15-a` 4/4、`rev-r15-b` 3/3）逐项重跑真机 GPU / 严格 C99 / 对抗探针通过后零冲突合入主线（31 文件，`+10,815 / -2,462` 行）：

- **A 组（`rev-r15-a` 4/4 PASS）**：
  - `37c9c62`（`r15-vfx-gpu-e2e`）：修复 `vfx_d3d12_e2e.cpp` GPU 写入缓冲区 64B 局部写入静默失败与 `vfx_webgl2_e2e.cpp` `AdvanceToStep(45)` 步序倒退缺陷，消除全部部分初始化 GPU 句柄泄漏；**RTX 3060 Ti 真机 D3D12（9/1,822 项，Gen1/Gen2 `errors=0 warnings=0 liveLeaks=0`）+ 真机 Chrome ANGLE WebGL 2.0（0 GL 错误 0 泄漏，Gen2 恢复哈希一致）全过**。
  - `f1bde8f`（`r15-p18-d3d12-hw`）：加固 `P18/test_p18_d3d12_hw.cpp` & `verify_d3d12_hw.py`；**RTX 3060 Ti 真机 D3D12 硬件实跑通过（8/229 项，`ID3D12Debug1`+GBV+DRED，11 DXIL，Direct vs ExecuteIndirect 像素一致，0 错 0 警 0 泄漏）**。
  - `aaf7425`（`r15-pres-p22-p24`）：加固 `P05`（1->27）、`P07`（2->20）、`P14`（1->31）、`P22`（Dev 9,541->9,914 / Ship 9,535->9,909）、`P24`（40/40 + C++ 146/143）。
  - `07b00ab`（`r15-td025-spine-e2e`）：加固 `td025_auto_mount`（417 项）、`td025_host_wiring`（Win32 `ctest 5/5` + 181 项）、`spine_ui_disabled`（3,705->4,394 项，0 Spine 符号）。
- **B 组（`rev-r15-b` 3/3 PASS）**：
  - `c1d401c`（`r15-abi-c99-plugins`）：修复 `plugin_v10_heap.c` 3 处 `-Wmissing-prototypes` 严格 ISO C99 告警（`emcc`/`clang`/MSVC 3/3 全过），`abi_compat/verify.py` 扩展至 **680 项（+303）**、`sust03` 56/56 全过。
  - `d16f073`（`r15-android-jni-apk`）：加固 `mock_jni/jni.h`、Android JNI 文本桥/布局/启动诊断 C++ 套件（211/125/152 项）与 `test_build_apk.py`（4->12/12，复核补齐词法祖先 NTFS 联接与严格 JSON 防护及 ~560 KB 栈迁出，Android 全部单测 82 项全过，严格标注仅主机离线契约）。
  - `8899f7b`（`r15-mem-bundle-vfx`）：加固 `memory_domains`（23/4,272）、真机 Chrome `bundle`（49/49 & 268 项 0 泄漏）、`vfx_stress`（29,806）、`runtime/verify_fuzz04.py` 与 `blind/sealed/assertions.py`（保持盲测诚实边界）。

### Round 15 新暴露范围外缺陷（建档备查）
- `tests/presentation/P18/CMakeLists.txt`：自 `c14f88b` 起缺少 `shells/windows_dx12` 依赖的 `engine/platform/core`（`nova_platform_core`）。
- `tests/presentation/P24/CMakeLists.txt`：自 `ff9006f` 起漏挂 `vfx_cpu_runtime.cpp`/`vfx_plan.cpp`/`nef1_reader.cpp`；`tests/presentation/P24/verify.py` 无 `-B` 运行时在设 `dont_write_bytecode` 前即导入包。
- `tests/android/verify.py:53`：STL 正则误伤 ADR-0012 允许的 `std::atomic`/`std::thread`；`shells/android/game/android_font.cpp:241-251,270-280` 连续 JNI 调用中 OOM 缺中间 `ExceptionCheck()` 且调用栈约 105 KB。

---

## 十五、Round 16 Wave 13 RenderGraph 正式整合、P18/P24 CMake 修复、全部 17 份消毒探针与 8 组 M0 参考探针闭环（`3983a3d..41e847b`，13/13 + 30/30 全过）

### 15.1 Post-R15 主线 `3983a3d` 整仓与双真机/VFX/P18 联合验证（`r16-main-verify`，30/30 全部 PASS，0 失败 0 泄漏）
- **MSVC VS 17 2022 x64 Release（11/11）**：`nova_verify_foundation_links`（36/36）、`nova_foundation_tests`（68/9,136）、`nova_runtime_2d_tests`、`ui_components`、`gameplay_w10`、`wave_integration`（12,940）、`telemetry`（96）、`purity_probe`、`headless`（18 组）、Win32 `win32_*` 5/5、`tests/authoring`（0 `LNK4044`）。
- **真机双 GPU（RTX 3060 Ti D3D12 + Chrome ANGLE WebGL 2.0）与硬件 E2E（5/5）**：`run_d3d12_hardening.py`、`P18/verify_d3d12_hw.py`（8/229）、`vfx_e2e_gpu/run_vfx_gpu_e2e.py`（D3D12 9/1,822 + WebGL2 0 错 0 泄漏）、`webgl2/verify.py`（22/22 / 982）、`gpu_pixel_parity/run_pixel_parity.py`（12/12）。
- **Post-R15 套件与门禁（14/14）**：`abi_compat`（680）、`sust03`（56/56）、`tests/android`（82）、`memory_domains`（4,272）、真机 Chrome `bundle`（49/49 & 268）、`vfx_stress`（29,806）、`verify_fuzz04`、`P22`（9,914/9,909）、`P24`（40/40）、`td025_auto_mount`（417）、`ci`（60/60）、`cmake`（12/12）、`scripts`（176/176）、`check_docs`（211 文档）。
- **同期暴露锁内缺陷**：`engine/runtime_2d/runtime_app.cpp:45-49` 在 `-DNOVA_RUNTIME2D_HAS_UI=0 -Werror`（`td025 --with-wasm`）下触发 `-Wunused-const-variable`/`-Wunused-function`（位于历史锁内，已建档）。

### 15.2 Round 16 13 组独立复核通过合入主线（73 文件，`+16,084 / -3,164` 行）
- **A 组（`rev-r16-a` 5/5 PASS）**：
  - `db7c44d`（`r16-w13-rendergraph`）：完成首个 100% 无锁 Wave 13 分支 **`wave13/rendergraph-diag`**（`cb4b327`）正式整合至 `main`（RenderGraph 执行诊断、安全区视口裁剪与设备代次重置恢复），完整保留 Rounds 5–13 加固；`rhi/verify.py` 双端一致（`render_core` 17/947，新增 `C09-06`/`C09-07` +138 项）、真机 Chrome `webgl2` 22/22、真机 D3D12 vs WebGL2 像素一致 12/12、MSVC `runtime_2d`/`wave_integration`（12,940）全过。
  - `d2c98f2`（`r16-fix-p18-p24-cmake`）：修复 `P18/CMakeLists.txt` 缺 `nova_platform_core` 与 `P24/CMakeLists.txt` 漏挂 VFX 源文件，两套独立 CMake 直接配置构建与真机 D3D12 `verify_d3d12_hw.py`（8/229）、P24 `SPINE=ON/OFF`（146/143）全过。
  - `cdae420` & `7c22204`：加固全仓全部 17 份 `sanitizer_probe.cpp`（`NOVA_PROBE_NOINLINE` + `volatile` 防 `-O2` 消除、宏互斥 `#error`，全部 17/17 ASan+UBSan+LSan `-O2` 实爆通过）。
  - `45118ea`：加固 `tests/vulkan_android/run_device_4be26c9c.py` 与 `probes/new-game/verify.py`（含复核拦截修复的混合斜杠 UNC 回环拦截、NTFS 联接祖先拦截、严格 JSON 与真机诚实守门）。
- **B 组（`rev-r16-b` 5/5 PASS）**：`73e95ff`（`probes/foundation` 4/4 MSVC+WASM+C99+ASan/UBSan）、`d963a77`（`probes/common` 20/20 + 4,185 项）、`95c422a`（`probes/cost` 14/14，零放宽预算）、`8c9ebf0`（`probes/shader` 23/23）、`f5cd895`（`probes/ui` PIMPL 零 RmlUi 头泄漏、187/187 WASM 实编 + 14/14）。
- **C 组（`rev-r16-c` 3/3 PASS）**：`832bc70`（`probes/script` 18/18 + MSVC/ASan/UBSan）、`1d10549`（`probes/restore` 14/14 + 199/199 信封对抗探针）、`41e847b`（`probes/combined` 纯 stdlib Win32 RSS/Node Brotli + 4 `.cpp` Emscripten 实编通过）。

### 15.3 Round 16 暴露的未占用回归（立即排入 Round 17 当轮清零）
- `engine/foundation/text/utf8.hpp` vs `tests/harden_strings`：Round 13 `741c674` 修改 `ValidateUtf8` 截断前缀错误码后，`tests/harden_strings` 出现 13/40,197 处 `ValidateUtf8` 断言不匹配。
- `tests/presentation/P18/verify_d3d12_hw.py:validate_output_dir`：未拒绝混合斜杠 UNC 前缀（`\/127.0.0.1\...`、`/\\127.0.0.1\...`）。

### 15.4 Round 17 回归清零与全绿复验（`61dad44`，`rev-r17` 独立复核 PASS）
- `61dad44`（`r17-fix-utf8-unc`）：零测试削弱，在 `engine/foundation/text/utf8.hpp` 恢复既有 `DecodeUtf8` 错误码优先级契约（保留全部 Table 3-7 合法性、`constexpr`、`EncodeUtf8` 边界校验与 ABI 静态断言），并在 `tests/presentation/P18/verify_d3d12_hw.py` 拦截全部混合斜杠 UNC 与设备路径前缀。
- 独立复核全量通过：`tests/harden_strings/verify.py`（3 档 **40,197/40,197**，0 失败 0 泄漏，哈希 `c1d25e5695b5130a`）、`nova_verify_foundation_links`（36/36）、`nova_foundation_tests`（68/9,136）、`stress_unicode_i18n`（24,311/24,311）、真机 RTX 3060 Ti D3D12 `P18/verify_d3d12_hw.py`（8/229 + 18/18 负例拦截）、含 Wave 13 RenderGraph 的 `engine/rendering/rhi/verify.py` 双端一致（`render_core` 17/947 + `RHI` 56/6,807）、`ci` 60/60、`scripts` 176/176、`check_docs.py` 211 文档。

---

## 十六、Round 18（Wave A）解锁后首轮 20 Agent CORE & Wave 13 总攻（`6275853..35cf5e1`，16/16 独立复核全过，18 → 28 Done）

历史 225 条本地锁释放后，首轮 16 组零重叠开发与 3 名独立复核人全部一次通过（107 文件，`+21,524 / -1,377` 行，零冲突合入）：
- **新增 10 项 CORE 正式转 `Done`（总计 28/50 = 56%）**：`CORE-02`（`913e7c6`）、`CORE-05`（`42fc2c3`）、`CORE-07`（`be0f9b9`+`7be5d56`）、`CORE-15` & `CORE-16`（`3d7fb02`）、`CORE-37`（`cc5522d`）、`CORE-38`（`bb49c4e`）、`CORE-41`（`8fdbc67`）、`CORE-44`（`f1e37c0`）、`CORE-48`（`c421795`）。
- **全部剩余 6 个 Wave 13 代码分支合入主线（7/7 代码分支全部落地）**：`wave13/rt-telemetry-feel`（`7be5d56`）、`wave13/rhi-leak-attrib`（`9bf19a9`）、`wave13/android-haptics` + `wave13/ios-haptics` + `wave13/qa-shader-gate`（`6377fcf`）、`wave13/wstack-scene-policy`（`c421795`）。
- **历轮锁内引擎缺陷集中清零**：`runtime_project_textures.cpp:949`（`c1567e7`）、`runtime_app.cpp:45-57`（`7be5d56`）、`device_base.cpp:3408` OOM（`9bf19a9`）、`spine_vendor_42_bridge.cpp:378,:441`（`cc5522d`）、`gles3_device.cpp` & `qa_reload_bridge.cpp`（`6377fcf`）。
- **Wave B 待收口剩余 22 项（其中 9 项核心已在 Wave A 落地）**：`CORE-01`/`03`/`04`/`06`/`08`/`09`/`20`/`22`/`25`/`27`/`28`/`30`/`35`/`36`/`39`/`40`/`42`/`43`/`46`/`47`/`49`/`50`。

---

## 十七、Round 19（Wave B）20 Agent 总攻与 Post-R18 双 GPU 验证（`09c7af2..6d271d1`，15/15 独立复核全过，28 → 49 Done）

- **Post-R18 主线联合复验（`r19-main-verify` @ `09c7af2`）**：**34/35 PASS**（MSVC 11/11、真机 RTX 3060 Ti D3D12 + Chrome 159.0.8154.113 ANGLE WebGL2 5/5、`td025_auto_mount --with-wasm` 解阻通过、CI 60/60、CMake 12/12、Builder 308/308、`qa_cli` 44/44、`scripts` 176/176、`check_docs` 211 份全过）。唯一 1 项阻塞为 `tests/e2e_asset_bake/verify.py` Stage 4 `[348/348]` `templates/web/runtime2d_main.cpp.tmpl:809` 缺 `SetLastErrorView` 前向声明，已在同轮 `4ffbc2d` 修复并通过 8/8 真实模板 Emscripten 编译与 9 阶段 Web Shipping NanoAOT 编译链接及 Node WASM 冒烟。
- **Wave B 15/15 独立复核全过（零合并冲突、零 `git diff --check` 警告）**：
  - **A 组（`rev-r19-a` 6/6 PASS）**：`4ffbc2d`（`CORE-01` 输入贯通+`SetLastError*` 前向声明）、`3246a75`（`CORE-06` 6 处空间对等+`CORE-22` 零分配空间索引与溢出防线）、`ee53211`（`CORE-08` 20 项双桥 Spine 正式入口+`CORE-28` U1–U4 双 VM 差分 222/222）、`878492b`（`CORE-09` 震动/显示闭环+Spine 事件→VFX 观察者+`FeedGamepad*`+`ForwardExtendedInputConfig`）、`de516fd`（`CORE-03` 4 MiB 环分带上传 2048²+`CORE-35` `DEF-35-01/02/03`）、`b9350ac`（`CORE-04` `runtime_asset_api.hpp` 215/215 公共头+`nova_asset` PUBLIC）。
  - **B 组（`rev-r19-b` 5/5 PASS）**：`e32bde1`（`CORE-20` `bud02` Chrome 159+stdlib PNG+诊断 7 头加固）、`5667d3d`（`CORE-25` 6/6 段跨模块固定步事务）、`255fee8`（`CORE-27` Reflection/Schema/`export_schema.py`/WIRE-07 布局门禁 `LAYOUT_MISMATCH=0`）、`07f1d68`（`CORE-30` K-D5+`CORE-36` LIVE WebGL2+`CORE-39` `Painter2D` 零稳态分配与 `GeometryCache2D`）、`5cc5a89`（`CORE-40`+`CORE-50` `DEFECT-CORE50-01` `+0 B` 重绑与真机双 GPU）。
  - **C 组（`rev-r19-c` 4/4 PASS）**：`00d60e5`（`CORE-42`/`CORE-43` UAX #29/#14/#9 接入 UI/Win32/WebCanvas，严守 `certified=false`/`certifiedShaping=false`）、`56dcd2c`（`CORE-46`/`CORE-47` 手柄 UI 导航与 `FeedWheel` 嵌套滚动）、`cfe4eb2`（`CORE-49` 活动主题原地 `ReplaceTheme` 联合热换）、`6d271d1`（全部 5 项遗留小缺陷清零：`android/verify.py`、`android_font.cpp` 64 KB 栈+`ExceptionCheck()`、`final-review`、`P24`、`qa_core`）。
- **核心研发最新总盘（`6d271d1`）**：**49 / 50 Done（98%） · 1 Blocked（仅 `CORE-27` 剩余 17 项跨模块脚本桥/生成器：`P0=4, P1=7, P2=6`，立即进入 Round 20 Wave C 冲击 50/50 并开展合并后全量同版跨提交+双 GPU 总验） · 0 Planned**。全部 **9/9 P0（`CORE-01..09`）已正式闭环**。正式模块成熟度诚实维持 25/25 L3（0 L4/L5）、`product_release_gate = BLOCKED`。

---

## 十八、Round 20–21（Wave C–D）终极冲刺：`CORE-27` 全闭环实现 **50 / 50 Done（100%）** 与合并后全量跨提交复验（`6854401..d7eb419`）

- **Post-R19 合并主线 5 路并行验证（`6854401`，66 项中 64/66 PASS，仅 2 处跨提交项已于当轮清零）**：
  - `r20-v-msvc-spine`：**26/26 PASS**（MSVC VS 17 2022 x64 Release + RmlUi + 官方 Spine 4.2 + Shipping 探针 + Win32 `ctest` 5/5 + `font_runs` 5/5 + `authoring` 34/34，0 失败 0 泄漏）。
  - `r20-v-gpu-d3d12`：**5/5 PASS**（真机 RTX 3060 Ti D3D12 `rhi_d3d12` + `P18` 8/229 + LIVE Slang/Spine `integration` 7/7 + `P13` + `camera/2d`，0 错误 0 警告 0 泄漏）。
  - `r20-v-e2e-wasm`：**15/15 PASS**，重点验证 **`tests/e2e_asset_bake/verify.py` 彻底解阻全绿**（`PASS E2E_ASSET_BAKE checks=165203 (py=164, cpp=55013x3) leaks=0`，Stage 4 `[348/348]` `web_smoke=passed_node_wasm`）+ 全部 14 个核心 WASM/ASan/UBSan 套件全过。
  - `r20-v-ci-tools`：**11/12 PASS**（215/215 公共头、`reflection` 30/1715+12/1005、`android` 84+22、`final-review` 98、`P24` 40 无 `-B` 零 `__pycache__`、`qa_cli` 44、`project_builder` 308、`ci` 60、`cmake` 12、`scripts` 176、`check_docs` 211；唯一 FAIL 为预期 `test_binding_audit.py` 旧 `86/197` 断言，已于 `d7eb419` 对齐并扩至 12/12 OK）。
  - `r20-v-gpu-webgl2`：**7/8 PASS**（真机 Chrome 159 ANGLE WebGL2 `webgl2` 22/22、`gpu_pixel_parity` 12/12、`vfx_e2e_gpu` 5/5、`bud02`、`dascript_aot`、`td030` 4 腿、`font_runs/browser` 全过；捕获 1 处跨提交回归 `tests/data03_ui_autobind/data03_schema_tool.cpp` 漏设 `isTriviallyRelocatable = true`，已于当轮 `306b65d` 修复并真机 Chrome WebGL2 复验通过）。
- **Round 20–21 代码与审计闭合（6/6 独立复核全过：`rev-r20-code` 5/5 + `rev-r21-audit` 1/1）**：
  - `0f861e0`（`r20-core27-pres-ops`）：在 `runtime_presentation_commands.cpp` 落地事务化零 STL `PresEffectBurst` 与 `PresTimeSubscribe` 执行器及全量 E2E 回归（清零 `CORE27-E01` P0）。
  - `006bbb4`（`r20-core27-script-bridge`）：升级 `input_consume_buffered`/`input_has_combo_match` 64 位无损、`world_fixed_dt` `f64` 无损、导出全量 29 项 `SCRIPT_ERR_*`（常量 61/61）、补齐全部 `M01`–`M04` 及 `pres_receipt_exists`/`pres_receipt_handle_kind`/`generation`（双桥 282/282 1:1 对等，清零全部动态脚本桥 P0/P1）。
  - `5f925c7`（`r20-core27-generator`）：在 `tools/binding_generator/generate.py` 产出 `NovaErrorCode`（29 项 `NOVA_ERR_*`）、128 位 `NovaEntityUuid`/`EntityUuid` 与 `NovaOptional*`/`Optional<T>` 静态布局断言，4 编译器 + `21/21` 单测 + `reflection` + `WIRE-07` 全过（清零 `CORE27-G01` P1）。
  - `478c039`（`r20-cross-wire-gamepad`）：将 `Runtime2DApp::FeedGamepadButton`/`FeedGamepadStick` 端到端直连 `UiWindowStack::ProcessGamepadNavigation`/`SetInputModality`，含防粘滞与模态隔离 E2E 回归及 Win32 `ctest` 5/5 全过。
  - `306b65d`（`r20-fix-data03-layout`）：修复 `data03_schema_tool.cpp` `isTriviallyRelocatable = true`，真机 Chrome WebGL2 `data03_ui_autobind` 全绿通过。
  - `d7eb419`（`r21-core27-audit-sync`）：将 `audit_script_bindings.py` 全部 90 方法与 `O01`/`W05` 升级为双桥动态实测核验（零削弱，负例自测 22 组全中），实仓审计 **`90` 方法（`ok=81, defect=0, missing=0, cppHandle=6, plumbing=3`）、`282/282` 双桥、`61/61` 常量、`P0=0 / P1=0 / P2=4（仅历史兼容包装）`、`LAYOUT_MISMATCH=0 / MISSING_API=0 / BRIDGE_PARITY_DRIFT=0 / GENERATOR_GAP=0`**，`test_binding_audit` 12/12 OK，`WIRE-07` 376 项 + ASan/UBSan 全过 -> **`CORE-27` 正式转 `Done`**。
- **核心研发终盘（`d7eb419`）**：**`CORE-01`–`CORE-50` 全部 `50 / 50 Done（100%） · 0 Blocked · 0 Planned`**。诚实成熟度边界严格不变：25 领域正式评级保持 **25/25 L3（0 L4 / 0 L5）**、**`product_release_gate = BLOCKED`**、复杂文字 `certified = false` / `certifiedShaping = false`、无物理手柄/iOS Metal/非 Adreno 真机及商业发布验证维持外部条件未测状态。
