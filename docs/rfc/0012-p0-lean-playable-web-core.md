# RFC-0012 离线 2D Web 核心精简加固与端到端闭环实施方案

状态：Accepted（2026-12-17 经外部架构复审修订定稿 · Phase A / Phase B 待实施）

> **图形实施索引（2026-12-17）**　[分包表](../../specs/rendering-plan.md)沿用本稿 WP 和 Gate A。[RFC-0013 §08](0013-rendering-architecture.md) 将支柱 3 细化为保留冲突校验、按计划区间验证首写、按附件条件合并物理通道。G01 六项契约已交付。下文 P0 与可选支线只定义本轮 Web 工程顺序，原生路线见 [RFC-0014](0014-native-graphics.md)，四平台正式交付范围以 [ADR-0024](../adr/0024-four-platform-delivery.md) 为准。

> 依据文档：[CONSTITUTION.md](../CONSTITUTION.md) · [architecture.md](../architecture.md) · [TESTING.md](../engineering/TESTING.md) · [coverage.md](../../specs/coverage.md) · [perf_baseline.json](../../ci/perf_baseline.json) · [ADR-0012](../adr/0012-stl-boundary.md) · [ADR-0015](../adr/0015-offline-2d.md) · [ADR-0016](../adr/0016-drop-save.md) · [ADR-0018](../adr/0018-failure-recovery.md) · [ADR-0020](../adr/0020-core-scope.md) · [ADR-0022](../adr/0022-showcase-regression.md) · [ADR-0023](../adr/0023-drop-remote-ci-repro.md) · [ADR-0024](../adr/0024-four-platform-delivery.md)（取代 [ADR-0021](../adr/0021-drop-native-windows.md)）

---

## 1. 背景、目标与范围边界

- **提案与日期**：2026-12-17，综合五路核心源码对标审计（Foundation/Memory、Asset、Kernel/Jobs、RenderGraph/RHI/Renderer2D、Scene/Runtime2D，对标 Godot 4 / Unity / Unreal RDG / Bevy 公开实现）、UI/Input/Web 宿主/构建器可用性审查，以及随后针对 `RFC-0012` 初稿的独立架构复审意见修订定稿。
- **相关需求与决策**：PRD-001 至 PRD-007、ADR-0012、ADR-0015 至 ADR-0023、SPEC-009。原编号 `RFC-0011` 已由已撤销提案占用，本方案启用唯一编号 **`RFC-0012`**。
- **唯一核心目标**：在不扩大现行 ADR 核心范围、不推翻总体技术路线、**不削弱已有正确性保证与失败用例**的前提下，分两阶段完成离线 2D Web 核心引擎（`WASM + WebGL2`）的精简加固与可用闭环：
  1. **Phase A（底层止血 + 安全瘦身 + 解除依赖倒挂）**：消除并发/内存 UB、GPU 纹理双头销毁、延迟退役槽位复用隐患与编译依赖倒挂，在不删除有效失败回归的前提下完成实测瘦身。
  2. **Phase B（渲染/UI/Runtime2D/脚本/Web 宿主端到端闭环）**：外部开发者**零引擎 C++ 改动**，仅用 `daScript` 脚本 + RML/RCSS 界面 + 普通图片/字体/VFX/多语言资产，经 `nova_build.py` 导出并在桌面/移动浏览器流畅运行一款完整的无声 2D 网页游戏（验收工程严格放仓外，遵守 [ADR-0022](../adr/0022-showcase-regression.md)）。

### 绝对红线与非目标

1. **严守 ADR-0012 零 STL**：所有自有 C++（引擎库、测试、生成代码、私有桥接、Foundation）禁用 STL 容器与流，保留类型特征、移动语义与原子/线程原语。
2. **严守总纲 §5 单向编译依赖（实修既有倒挂）**：解除 `nova_asset -> nova_scene + nova_rhi` 与 `nova_scene -> nova_kernel` 的既有倒挂；严守 `Foundation` 无上层依赖、`Scene` 不依赖脚本/UI/渲染、`Renderer2D` 不依赖 UI/玩法、`AI Probe`/`Testing`/`Packaging` 永不入 Shipping。
3. **严守 ADR-0018 对外提交原子性与不删减失败用例红线**：去重瘦身不得以取消固定步对外原子发布或删除既有有效失败回归（如 `test_hash.cpp:743-760`、`test_asset.cpp:406-480`、`test_runtime_2d.cpp` Test 21）为代价。
4. **实施阶段性能门禁策略（诚实留档、不改阈值、不阻塞实现）**：
   - `ci/perf_baseline.json` 与 `ci/perf_regression_gate.py` 原样保留，不修改阈值、不删减负例。当前真实 `+10%` 历史基线红线为 Tier A WASM `<= 357,852 B`（基线 `325,320 B`，历史实测 `354,907 B`，推算余量 `2,945 B`）、Tier A 首屏 `<= 385,869 B`（历史实测 `380,790 B`）、Tier B WASM `<= 914,832 B`（历史实测 `863,065 B`），硬上限 `1,200,000 B`。
   - 当前仍处于功能实现与结构整改阶段，尚未进入专门性能优化阶段：Gate A 与 Wave 3/4 照常运行 `wasm_budget_2d`、`check02_asset_evict` 与 `perf_regression_gate.py` 并如实留档实测字节与归因；**若触发 `+10%` 历史基线超限，保留原始失败结果与记录，暂不阻断功能实现波次**，待专门性能优化阶段统一归因收口或按 [CONSTITUTION.md](../CONSTITUTION.md) 走正式评审。
5. **明确非目标（本 RFC-0012 阶段边界）**：按 ADR-0015/0016/0020/0022/0023，不实现音频（含 WebAudio）、2D 物理、Tilemap、编辑器、存档（Save）、自研动画、网络/导航/AI/3D、小游戏与远端 CI Runner，**不在仓内新建完整游戏工程**。按 [ADR-0024](../adr/0024-four-platform-delivery.md)，**Windows、Android、iOS、Web（WASM + WebGL2）均为正式游戏交付与开发验证目标**（当前不支持鸿蒙）；本 RFC-0012 先聚焦离线 2D 核心引擎与 Web 端到端闭环（不破坏跨平台核心抽象），Windows 运行壳/导出重建、Android 正式 APK/AAB 导出（含可选支线 `WP-P1-AND`）与 iOS 运行壳/图形后端/导出另开专项计划推进，不以本阶段边界否定四平台正式交付定位。

---

## 2. 六大架构整改支柱（精简去重 + 正确性止血 + 可用闭环）

### 支柱 1：Foundation 正确性止血与安全瘦身 + Kernel 四时钟域与轻量 Jobs
- **Foundation（对标 Godot 4 `core/templates`）**：
  - **优先正确性止血**：修复 `Shared`/`Unique`/`Optional`/`Result` 先 `Reset()` 再读来源导致的自嵌套赋值 UAF（`ownership.hpp:195-209` 等）、`FlatHashMap::InsertInternal`（`flat_hash_map.hpp:541-547`）表内右值引用在扩容失败时破坏旧表的问题、`SnapshotPublisher` ARM64 StoreLoad 重排 UAF（`seq_cst` 补齐或移出生产）、`StringName::View()` 悬垂表解引用、`HeapAllocator` 释放前清零 `magic`、`std::launder`、`MemoryAccounting::Guard` 标准原子退避锁、`Vec2::TryNormalize`/`Rect2::Intersects` NaN/Inf Bug。
  - **安全瘦身（保留已有失败恢复与用例）**：将 `Result<T>` 改为 `union` 消除无用 `memset(0)`；去掉 `FlatHashMap` 槽内冗余存储 `distance`；收缩 `Unique<T>`/`Array<T>`/`SharedCount` 体积；补齐 `Array` 平凡类型 `memcpy` 快路径与 Debug 运行期边界断言；将 `DomainBoundAllocator` 退为测试专用并在 `foundation.hpp` 补录 `tracked_memory_session.hpp`。**保留 `ArrayRelocator` 及 `test_hash.cpp:743-760` 混合类型搬迁失败回滚回归**，待 Phase A 产出真实 WASM 链接图后再决定是否另开 ADR 收敛搬迁契约。
  - **按真实消费最小补齐**：`ColorRGBA8`、`Mat4::Ortho2D`、`begin()/end()`、`String::Reserve()`、`String`/`StringName` 哈希键。
- **Kernel & Jobs（对标 Unity Job System）**：
  - 落实四时钟域 `FrameTimeView{double fixedDt, float visualDt, float uiUnscaledDt, float interpolationAlpha}`，`EngineApp` 暴露 `InterpolationAlpha()` 与 `CurrentFrameTime()`，暂停期保持 `uiUnscaledDt > 0`；
  - 扩容 `EffectScope`（64）与阶段/事件表（256）；修 `m_state` 原子竞争、`m_maxFrameTicks==0`、`ServiceRegistry` 改走宿主注入分配器；修复 `kernel.cpp:592-595` 与 `onCommit` 的步号/失败边界，确保 `onCommit` 真正无分配、不可失败；
  - 剥离 `JobSystem` 单全局锁内冗余原子，修 `CancellationRequested()` 锁争抢与漏报失败、`Wait()` 保留原始 `error.position`、`Close()` 补 `drained.notify_all()`；新增零排序轻量 `jobs::ParallelForRange`，Web 单线程主路径停止为 64 个角色跑 `Fact` 堆排后丢弃。

### 支柱 2：SceneWorld 升格唯一真值源（保留 ADR-0018 对外提交原子性，去除 6 份全量拷贝）
- **解除 `nova_scene -> nova_kernel` 依赖倒挂**：从 `SceneEvent` 剥离 `jobs::Fact` 依赖；将零生产调用的 `Timeline` 从 `SceneWorld` 成员解耦（消除每世界约 12 KB 死内存），保持 `prefab`/`snapshot` 为独立可选单元。
- **内置轻量 2D 组件池**：在 `SceneWorld` 增加 `MetaComponent`、`PrevTransform2DComponent`、`Sprite2DComponent`、`EntityPropsComponent` 稀疏集组件；修 `ComponentPool::Change` `O(K^2)`、`Hierarchy::Refresh` 脏根与深度重算、`SyncPlanner` 释放 `CommitGuard` 后再调 `onDestroy`、`WorldManager::Slot` 独立多票据槽（不再被每帧可见性覆写）。
- **固定步轻量原子提交（严格遵循 ADR-0018，不拷 6 份快照、不建 `SceneCommandJournal`）**：
  - 明确区分三件事：**去掉每步 6 份 `WorldSnapshotData` 全量拷贝**、**不引入复杂的 `SceneCommandJournal` 逐字段撤销日志**、**必须保留固定步对外发布的原子性**；
  - 常规固定步采用“结构预检 + 容量预留 + 暂存外部事件与派生输出 + 全部回调成功后无分配不可失败地统一发布”，将可失败操作（如当前 `onCommit` 里的 `vfxSystem.StepFixed`）移出不可失败提交边界；不可恢复的内部故障进入 fail-stop 并严禁对外发布半成品状态、不触发泄露的销毁通知或重复输入消费；切关/快照恢复/热更/切语言/Resize 等粗粒度切换继续走隔离候选 + 原子替换。

### 支柱 3：RHI 生命周期闭合、RenderCore 去仪式与 2D 能力补齐
- **RHI & WebGL2**：
  - **可增长 O(1) 资源表与延迟退役隔离（严防槽位复用 UAF）**：`ResourceTable` 改为有预算的可增长自由链表；由于 `DeviceBase::BeginDestroy`（`device_base.cpp:993-1025`）在 `inFlight` 时会先入 `m_deferred` 并立即释放逻辑槽，O(1) 后端索引**禁止直接用可复用逻辑槽下标覆盖在途旧对象**——必须将退役后端对象拆出移入独立延迟退役记录（按单调 `backendId` 销毁）或待 GPU 围栏完成后再回收逻辑槽，并在访问时严格校验设备代次与槽代次；
  - 对齐 `DeviceBase::m_bindGroups`（64）与 `BatchFrames2D`（128）容量上限并验证第 65 个活跃绑定组；**保留单 Pass 64 纹理上限拒载契约与 Runtime2D Test 21 失败零提交回归**；`CreateSampler` 补引用计数；补 `VertexFormat::Unorm8x4`；`ValidateRenderPipelineState` 传入真实设备档位；
  - `CommandEncoder::RecordBarriers` 编入命令流精确位置；`FinishInto` 改 `memcpy`；`ResourceStateTracker` 补 `Unregister*` 与 `Reset()`；合并 `Submit` 重复流解析；
  - WebGL2 跳过 `WriteBuffer` 无用 CPU `UploadRing` 拷贝；消除 `BufferTextureCopy`/`CopyBufferToTexture` 中的 `glGetBufferSubData` 同步 GPU 回读与多余 CPU 翻转（改走 PBO / 区域 `glTexSubImage2D`）；沿用既有缓冲到纹理拷贝命令，保留 `IDevice` 虚表；链接期设 `glUniformBlockBinding` + 缓存 VAO/UBO/Texture；正式支持默认帧缓冲 `0` 呈现、Stencil、Linear 采样与 Mipmap；统一 [rhi.md](../rhi.md) §4.4 离屏 FBO 翻转单源口径。
- **RenderCore & Renderer2D & Shader & VFX**：
  - 正式认领 `engine/rendering/core/**`：保留冲突和内容版本校验，完整诊断边按需生成。合并 3 份重复 `PipelineCache`，按计划写入区间预检，仅在实际提交成功后更新对应内容。由图执行器按附件与采样边界决定 `ClearTargetPass` 与 `Batch2DPass` 能否合并，保留空帧清屏和禁合并对照；
  - 补齐 GPU 帧级相机 UBO + 亚帧插值、Opaque/Alpha/Premul/Additive/Multiply 5 种真实混合管线、Linear/Nearest 采样、SDF 圆角矩形、自定义 2D 片元材质槽位、多纹理视图缓存（按设备代次、完整资源身份与视图描述复用，按显式映射配对纹理与采样器）；接通 `SelectTextureSlotVariant` 与按批次数伸缩命令区；移出 `CanvasComposer` 血条代码；修 VFX 混合模式与 Shader 工具链路径硬编码。

### 支柱 4：Asset 解除倒挂、保留版本高水位、单主 GPU 纹理所有权与多资产烘焙
- 剥离零生产消费的 `BundleRuntime`/`Mount`，打破 `nova_asset -> nova_scene + nova_rhi` 依赖倒挂。
- **`AssetManager` 保留版本高水位 `slot.expected`（严禁失败回退）**：保留 [test_asset.cpp:406-480](../../engine/asset/tests/test_asset.cpp#L406-L480) 的 `v1 发布 → v3 在途 → v4 失败 → 迟到 v3 必须 StaleLease 拒收` 契约，明确区分“已发布可读旧版（`published`）”与“新请求最低允许高水位（`expected`）”；将 `Valid()` 升级为可插拔校验器（放行 `.das`/`.rml`/`NAT1`/`NPF1`/JSON）；解耦 `ReadLease` 载荷引用计数防旧版钉死新版；移除 `Slot::readers[16]` 固定 128B 膨胀与死字段 `touched`/`m_clock`；修自旋锁。
- **明确 `Texture + TextureView` 单一所有者**：演进为共享多纹理 `TextureHydrator`（统一全局每帧上传与 GPU 显存预算，统一管理 `Texture + TextureView` 延迟退役，彻底修复 `Hydration::Drop()` 静默吞错与单图 3 份 CPU RGBA8 拷贝）。
- `CookedBundle` 压缩 CSR 边表，`AtlasView` 解除 64 图块硬限并改二分查找，运行时保留全部 `Tile` UV 与 `Premultiplied()`；`nova_baker` 支持多页图集、边缘外扩、字体/UI 打包并移出生产 `--fail-last`；`localization` 解除 128 条上限并补齐 `de/fr/es/ja/ko/pt` CLDR 复数与小数/`=N` 规则。

### 支柱 5：UI 预乘 RGBA8 脏矩形局部更新、WindowStack 交互与全链路 Input
- **UI 核心（聚焦 `rmlui_bridge.cpp:2337-2394` 回调纹理，不推倒重做 `GlyphAtlas`）**：
  - 保留现有预乘 RGBA8 UI 着色器与稳定页纹理，仅将新增字形脏矩形转换并原地局部上传（`512×512` 整页 `1 MiB` 降为单字形按尺寸/DPR 约 `2–64 KiB`），零纹理销毁重建、零 GPU 回读、零常规 `WaitIdle()`，并保留完整 CPU 副本供设备丢失重建；
  - 缓存 `FaceMetrics` 与单 `TextDecoder` 消灭逐字 `EM_JS`；RmlUi 单一 DPR 缩放、动态 `m_scratchPixels`、处理 `\n`/`\r`/`U+200B`；Web `LoadFontFace` 接 `FontFace` API、`LoadTexture` 接资产注册表；模型文本改堆托管 `String`；全套键鼠滚轮输入转入 RmlUi；修 `SetElementText` 注入、`CaptureDomSnapshot` 256 槽耗尽、全 DOM 点击遍历与无条件标脏；拆解 `rmlui_bridge.cpp`，将 `DesktopGlyphRasterizer` 收入测试宏。
- **UI WindowStack**：取消双 `UiContextHandle` 分裂（可选 HUD 由游戏推入 Layer 0），挂载通用动态 `UiDataModel` 与 `UiActionEvent(windowId, actionName, sourceId, arg)`；支持 `SetLocale()` 自动重本地化活动栈；修 `PopTo`、`CompletePushWindow`、`SetWindowElementVisible` 破坏 `flex` 与 `blockedByModal`。
- **Input**：完整 W3C 物理键码与修饰位、去 `KeyP` 劫持；新增 `EventKind::Wheel`、悬停指针、鼠标多键并发、`_nova_r2d_feed_touch` 真多指与统一 `m_touchDevice`（根治 `pointercancel` 卡死）；失焦清空物理位根治 Alt-Tab 吞首键；`ActionFrame::m_edges` 改分配器托管去 100 KB 栈溢出风险；加载真实项目 `ActionMap`；修 `engine/input/verify.py:98`。

### 支柱 6：Runtime2D 拆解、统一脚本世界桥与 Web 宿主/构建器同步迁移
- **Runtime2D**：拆 `runtime_app.cpp`（7,893 行）为 5 个内部 TU；整改 `ReleaseExternalTextureViews()` 逐帧销毁重建问题（每帧重建破坏 BindGroup 缓存且约 18.2 分钟永久封存 1 个槽位；改为跨帧缓存并补齐 UI 关窗/换字体/切语言时的显式失效通知与 GPU 围栏安全退役）；修帧槽覆写；**接通 `ActorState2D::rotation` 投影与渲染**；合并重复可见性 Pass；统一 3 套切关/恢复路径；移除 `DefaultSandboxSimulation`、写死底图/7 字段 HUD/3 语言；全部 `*ForTest` 收入 `#if !NOVA_SHIPPING`。
- **统一脚本世界桥 `IScriptWorldContext`**：唯一 C++ 真值头 `script_world_api.hpp` 驱动 `daScript` 解释档与 `NanoAOT` 静态档，提供精简 5 组核心原语，统一 daScript 运行时生命周期计数，解除 Web `actorCount=0` 锁定；**分别验证解释档源码热更回滚与 NanoAOT 档源码热更拒载/整包替换**。
- **Web 正式宿主 + 构建器同步迁移**：rAF 零 `glGetError()` / 零 JSON / 零 DOM 写、删 JS FBO 猴子补丁、全屏自适应 `ResizeObserver` + 真实 DPR + SafeArea、接线真实 `fetch` + SHA-256 `IAsyncVFS` Producer（依托 `WP-11` 提供完成入口）、修复上下文恢复先重绘再放行输入；**`WP-10` 与 `WP-13` 同步迁移 [web_runtime.py:334-355](../../tools/project_builder/nova_builder/web_runtime.py#L334-L355) 的 `smoke_runtime2d_game`（不再依赖待删的 `nova_r2d_probe_wasm_ready`）**；`pipeline.py` 调 `nova_baker` 输出多资产 `CookedBundle`、删除伪造 ELF/WASM 生成器（fail-closed）；`StructuredLogger` 接 Web 开发控制台 Sink 并修竞态；`AI Probe` 去演示硬编码字段。

---

## 3. 公共 API / ABI 变更与兼容迁移

| 变更契约 | 变更性质 | 迁移与兼容策略 |
| --- | --- | --- |
| **固定步轻量提交边界** | 保持 ADR-0018 对外提交原子性，去 6 份快照拷贝 | 固定步预检/预留/暂存事件并在 `PostUpdate` 全成功后无分配不可失败提交；移除 `onCommit` 内可失败操作；不可恢复故障进 fail-stop 不发布半成品 |
| **`IDevice` 局部上传、Default FBO 0、`Unorm8x4` 与流内屏障** | 屏障流内编码，保留 `IDevice` 虚表 | 通过无回读 `BufferTextureCopy` 局部更新字形。`RenderPipelineDesc` 按 [RFC-0013](0013-rendering-architecture.md) 追加可选版本化描述，`DeviceBase`、后端、全部消费者和测试代理同版重编。`VulkanDevice` 适配流内屏障与 `Unorm8x4` |
| **`EngineApp` 四时钟域** | 只读增补 `InterpolationAlpha()` / `CurrentFrameTime()` | 保留旧 `Callback<void(float)>` 阶段签名兼容旧测试 |
| **`SceneWorld` 真值源与破除依赖倒挂** | 存储迁移（v3 快照）+ CMake 拓扑修正 | 保留小世界按需快照导出接口供测试校验；拆分 `Mount` 解除 `nova_asset -> nova_scene/nova_rhi`，剥离 `SceneEvent` 对 `jobs::Fact` 的耦合解除 `nova_scene -> nova_kernel` |
| **`IScriptWorldContext` 升级与去写死 HUD** | 破坏性契约升级 | G13（WP-11）独占新增 `engine/runtime_2d/script_world_api.hpp` 并交付冻结接口。G14（WP-12）只读该头，迁移解释档、NanoAOT 模板与测试夹具，独占 `tests/fixtures/p0_hud/`，不删减既有回归用例 |
| **Web 宿主剥离 `nova_r2d_probe_wasm_ready`** | 导出符号清理 | `WP-10` 与 `WP-13` 同批迁移 `web_runtime.py:334` Node 冒烟测试与构建清单，禁止单边删符号导致构建阶段拒载 |

---

## 4. 两阶段 · 5 波次 · 15 个工作包与真实接口依赖

> **并行与交接铁律**：同波次内写入路径严格互斥，可并行推进模块内部实现、失败反例与隔离单测；**跨包公共接口、跨域资源所有权和消费者迁移必须按下方接口依赖顺序交接**，每包完工均由独立只读复核子代理签收。

### 波次与跨包接口依赖图

图中箭头表示交给下游所需的接口、样本与模块验证。父包内可先交冻结输入，并行准备独占路径上的实现和反例。组合验收在相关消费者全部合入后进行，未复核前保留待验项。具体写权、依赖和交接人按[分包表](../../specs/rendering-plan.md)登记。原任务看板和文档检查器不统计 G/N 子项，不能据其结果判定 G/N 可认领或已验收。

- G03 与 G04 同批切换命令流。G03 仅对 `engine/platform/gles3/gles3_device.cpp` 做所需协议适配，完成同版验证并交还后再由 N01 接手。
- G12 先向 G13 交付包格式、正反例与读写验证。G13 先向 G14 交脚本接口。两项均可交接后续实现，不等待 G15 的宿主结果。G15 切换时，G12 仍独占 `tools/project_builder/nova_builder/web_runtime.py`，负责同步迁移 Node 冒烟、清单与导出测试。G15 负责宿主与模板。两侧同版合入、联测和撤回，禁止单边删除旧符号。
- G16 在 G15 后执行 Web 与工程回归。N00 可提前只读准备，待该轮回归结束、G12 和 G15 明确交还共享路径后再登记写入。N00 至 N03 变更后的组合证据按[验收矩阵](../engineering/RENDERING_ACCEPTANCE.md)重新核对，N04 汇总同版结果。

```mermaid
flowchart LR
    W0["Wave 0: WP-00 RFC-0012 契约冻结"]

    subgraph PA["Phase A / Wave 1（隔离实现并行，接口按箭头对齐）"]
        P01["WP-01 Foundation"]
        P02["WP-02 Kernel/Jobs"]
        P03["WP-03 RHI/WebGL2"]
        P04["WP-04 Scene"]
        P05["WP-05 Input"]
        P06["WP-06 Asset/Loc/Baker"]
        P01 -.接口契约.-> P04
        P03 -.纹理退役契约.-> P06
    end

    GA["Gate A: 干净构建 + 性能实测留档"]

    subgraph PB2["Phase B / Wave 2（4 路并行，UI 声明按箭头对齐）"]
        P07["WP-07 RenderCore/R2D/Shader/VFX"]
        P08["WP-08 UI 核心+局部字形"]
        P09["WP-09 WindowStack"]
        P10["WP-10 Builder/Diag/Probe"]
        P08 -.接口声明.-> P09
    end

    subgraph PB3["Phase B / Wave 3（2 棒串行集成）"]
        P11["WP-11 Runtime2D 拆解+止血"]
        P12["WP-12 daScript/NanoAOT"]
    end

    subgraph PB4["Phase B / Wave 4（2 棒串行收口）"]
        P13["WP-13 Web 宿主+AsyncVFS+冒烟迁移"]
        P14["WP-14 仓外纯脚本 2D 验收+全仓终审"]
    end

    W0 --> P01 & P02 & P03 & P04 & P05 & P06
    P01 & P02 & P03 & P04 & P05 & P06 --> GA
    GA --> P07 & P08 & P09 & P10
    P03 --> P07 & P08
    P06 & P07 & P08 & P09 & P10 --> P11
    P11 --> P12
    P10 & P11 & P12 --> P13
    P13 --> P14
```

### 全量 15 包写集与验收入口

| 包号 | 阶段/波次 | 名称 | 独占写入范围（严禁越界） | 核心交付 | 必过验证入口 |
| --- | :---: | --- | --- | --- | --- |
| **`WP-00`** | W0 | RFC-0012 契约冻结与文档对齐 | `docs/rfc/0012-p0-lean-playable-web-core.md`、`docs/rfc/README.md`、`docs/{foundation,memory,asset,kernel,job-system,rhi,renderer-2d,scene,runtime-2d}.md`、`docs/architecture/FAILURE_RECOVERY.md`、`specs/coverage.md`、`docs/TASKS.md`、`docs/HANDOFF.md` | 落地修订版 RFC、同步模块契约与交接 | `python -B scripts/check_docs.py`；`python -B -m unittest discover -s scripts -p "test_*.py"` |
| **`WP-01`** | A / W1 | Foundation 正确性止血与安全瘦身 | `engine/foundation/**`、`tests/harden_{math,containers,strings}/`、`tests/sust01_container_san/`、`tests/memory_domains/` | 修自嵌套赋值 UAF、自引用右值 rehash、`SnapshotPublisher` 序、`StringName` 悬垂、`HeapAllocator` 清 `magic`、`std::launder`、`MemoryAccounting::Guard`、`Vec2`/`Rect2` NaN/Inf；`Result<T>` 改 `union`、去 `FlatHashMap` `distance`、缩 `Unique`/`Array`/`SharedCount`、`foundation.hpp` 换入 `tracked_memory_session.hpp`；补 Debug 断言、平凡 `memcpy`、`ColorRGBA8`、`Mat4::Ortho2D`、`begin/end`、`String::Reserve` 与字符串哈希键（**保留 `ArrayRelocator` 与 `test_hash.cpp:743-760` 混合回滚回归**） | WASM CTest `foundation` + `tests/harden_{math,containers,strings}/verify.py` + `tests/sust01_container_san/verify.py` + `tests/memory_domains/verify.py` |
| **`WP-02`** | A / W1 | Kernel 四时钟域与轻量 Jobs | `engine/kernel/**`、`tests/harden_kernel/`、`tests/job_stress/` | 新增 `FrameTimeView`/`InterpolationAlpha()`（暂停期 `uiUnscaledDt > 0`）；扩容 `EffectScope`(64) 与阶段/事件表(256)；修 `m_state` 原子竞争、`m_maxFrameTicks==0`、`ServiceRegistry` 注入分配器、对齐 `onCommit` 不可失败步号边界；去 `JobSystem` 锁内冗余原子、修 `CancellationRequested()`/`Wait()`/`Close()`；新增 `jobs::ParallelForRange` | WASM CTest `kernel`/`jobs` + `tests/harden_kernel/verify.py` + `tests/job_stress/verify.py` |
| **`WP-03`** | A / W1 | RHI 生命周期安全 O(1) 表、流内屏障与 WebGL2 止血 | `engine/rendering/rhi/**`、`engine/platform/gles3/gles3_device.cpp`（仅 G03 协议适配）、`tests/rhi/`、`tests/harden_rhi_null/` | 有预算可增长 `ResourceTable` + **隔离延迟退役旧对象的 O(1) 后端索引**（防 `BeginDestroy` 槽复用误删新对象）；对齐 `m_bindGroups` 与 `BatchFrames2D`（验证第 65 个活跃组），保留单 Pass 64 张底层纹理上限，第 65 张拒载；`CreateSampler` 引用计数；补 `VertexFormat::Unorm8x4`；`ValidateRenderPipelineState` 传真实档位；`RecordBarriers` 流内位置 + `FinishInto` `memcpy`；`ResourceStateTracker` 补 `Unregister*`/`Reset`；WebGL2 跳 `WriteBuffer` CPU 环拷贝、消除 `BufferTextureCopy`/`CopyBufferToTexture` 的 `glGetBufferSubData` 回读（走 PBO / 区域 `glTexSubImage2D`，不扩 `IDevice` 虚表）、支持 FBO 0/Stencil/Linear/Mipmap、缓存 VAO/UBO/Texture；合并 `Submit` 重复流解析；`*ForTest` 进 `!NOVA_SHIPPING` | `tests/harden_rhi_null/verify.py` + `tests/rhi/verify.py` + `engine/rendering/rhi/backends/webgl2/verify.py`（补槽复用延迟销毁隔离、第 65 绑定组、流内多 Pass 屏障、Stencil/SubRegion/Unorm8x4 回读） |
| **`WP-04`** | A / W1 | Scene 轻量 2D 组件池与破倒挂 | `engine/scene/**`、`tests/scene_stress/`、`tests/entity_handle_compat/`、`tests/stress_multiworld/` | 解除 `nova_scene -> nova_kernel` 依赖；解耦 `Timeline` 成员（省约 12 KB/世界）；新增 `MetaComponent`/`PrevTransform2DComponent`/`Sprite2DComponent`/`EntityPropsComponent`；修 `ComponentPool::Change` `O(K^2)`、`Hierarchy::Refresh` 脏根、`SyncPlanner` 回调时机、`WorldManager` 多票据槽 | WASM CTest `scene` + `tests/scene_stress/verify.py` + `tests/entity_handle_compat/verify.py` + `tests/stress_multiworld/verify.py` |
| **`WP-05`** | A / W1 | Input 全键鼠与真多指 | `engine/input/**`、`tests/harden_input/` | 完整 W3C 键码与修饰位；新增 `EventKind::Wheel`、悬停指针、多键并发、多指统一设备路由；修 `OnHostSuspend` 失焦清物理位；`ActionFrame::m_edges` 改分配器托管；允许跨上下文键位复用；修 `engine/input/verify.py:98` | `engine/input/verify.py` + `tests/harden_input/verify.py` |
| **`WP-06`** | A / W1 | Asset 破倒挂/单主所有权、Loc 与 Baker | `engine/asset/**`、`engine/localization/**`、`tools/asset_baker/**`、`tests/loc_bidi/`、`tests/data01_cook_runtime/`、`tests/asset_stress/`、`tests/check02_asset_evict/`、`tests/e2e_asset_bake/` | 剥离 `BundleRuntime`/`Mount` 破 `nova_asset -> nova_scene/nova_rhi` 倒挂；`AssetManager` **保留 `slot.expected` 高水位**（保 `test_asset.cpp:406-480`）、升级可插拔校验器、独立 `ReadLease` 计数、瘦身 `readers[16]` 与死字段、修自旋锁；演进共享多纹理 `TextureHydrator` 统一 `Texture + TextureView` 所有权与全局预算（消除 `Hydration::Drop()` 吞错）；`CookedBundle` CSR 边表与 `AtlasView` 去 64 上限改二分；`nova_baker` 多图集/外扩/字体/UI 去 `--fail-last`；`localization` 去 128 上限补 CLDR 复数 | `tests/loc_bidi/verify.py` + `tests/data01_cook_runtime/verify.py` + `tests/asset_stress/verify.py` + `tests/check02_asset_evict/verify.py` + `tests/e2e_asset_bake/verify.py` + `asset_baker` 单测 |
| — | **Gate A** | Phase A 实测门禁（集成负责人） | 只读验证（仓外临时目录） | 跑干净隔离构建 + `wasm_budget_2d` + `check02` + `perf_regression_gate.py`，按 §5.2 核对构建、功能与完整测量，保留实测 WASM 字节与链接图 | `ci/verify_clean_build.py` + `ci/perf_regression_gate.py --require-all-suites`（仅 §1 指定的历史相对超限可留档后继续实施） |
| **`WP-07`** | B / W2 | RenderCore + Renderer2D + Shader + VFX | `engine/rendering/core/**`、`engine/rendering/renderer_2d/**`、`engine/rendering/shader/**`、`tools/shader_compiler/**`、`engine/vfx/**`、`tests/wire03_rendergraph_2d/`、`tests/render2d_gpu/`、`tests/check01_batcher_gpu/`、`tests/vfx2d/`、`tests/vfx_stress/`、`tests/shader_runtime/`、`tests/wire05_shader_prewarm/` | 保留必要冲突校验、按需生成诊断边、统一 `PipelineCache`、安全时直出 FBO 0、按计划写区间预检与成功前缀更新状态、条件合并清屏和绘制；GPU 相机 UBO + 亚帧插值、5 混合管线、Linear/Nearest、SDF 圆角、自定义 2D 材质槽、多纹理 LRU 视图缓存；去 `CanvasComposer` 血条；修 VFX 混合曲线与 Shader 工具链路径 | `tools/shader_compiler/verify.py` + `tests/wire03_rendergraph_2d/verify.py` + `tests/render2d_gpu/verify.py` + `tests/check01_batcher_gpu/verify.py` + `tests/vfx2d/verify.py` + `tests/vfx_stress/verify.py` + `tests/shader_runtime/verify.py` + `tests/wire05_shader_prewarm/verify.py` |
| **`WP-08`** | B / W2 | UI 核心拆解与 RGBA8 脏矩形局部字形 | `engine/ui/{rmlui_bridge.cpp,ui_system.hpp,ui_dom.hpp,ui.hpp,glyph_atlas.*,web_canvas_glyph.cpp,CMakeLists.txt}`、`tests/ui/`、`tests/data03_ui_autobind/`、`tests/harden_ui_layout/` | 聚焦 `rmlui_bridge.cpp:2337-2394`：保留预乘 RGBA8 着色器与稳定页纹理，仅转换并原地局部上传新增字形脏矩形（`512×512` 整页 `1 MiB` → 单字形约 `2–64 KiB`）、零 GPU 回读、零常规 `WaitIdle()`、留 CPU 副本供设备恢复；缓存 `FaceMetrics`/`TextDecoder`；单 DPR 缩放、动态 `m_scratchPixels`、处理 `\n`/`\r`/`U+200B`；Web `FontFace` API 与资产 `LoadTexture`；模型文本改堆 `String`；全套键鼠滚轮入 RmlUi；修注入/256 槽耗尽/全 DOM 遍历/无条件标脏；拆解 `rmlui_bridge.cpp` 与测试宏守卫 `DesktopGlyphRasterizer` | `tests/ui/verify.py` + `tests/data03_ui_autobind/verify.py` + `tests/harden_ui_layout/verify.py` |
| **`WP-09`** | B / W2 | UI WindowStack 交互与统一 HUD | `engine/ui/window_stack/**`、`engine/ui/internal/**`、`tests/ui_window_stack/`（不碰 `engine/ui/CMakeLists.txt`） | 挂载通用动态 `UiDataModel` 与 `UiActionEvent`；Layer 0 HUD 基底 + Overlay/Modal/Exclusive 完整语义；`SetLocale()` 自动重本地化；修 `SetWindowElementText` 注入、`display:flex` 破坏、`PopTo`/`CompletePushWindow`/`blockedByModal` 与空载内存 | `tests/ui_window_stack/verify.py`（WASM Release/ASan/UBSan 三档） |
| **`WP-10`** | B / W2 | Builder 去伪造、冒烟契约预备与诊断 | `tools/project_builder/**`（含 G15 切换时由 G12 维护的 `nova_builder/web_runtime.py`）、`engine/packaging/**`、`engine/diagnostics/**`、`engine/ai_probe/**`、`tests/export/`、`tests/harden_export/`、`tests/diagnostics/`、`tests/harden_diag/`、`tests/harden_ai_probe/`、`scripts/test_publish_recovery.py` | `pipeline.py` 调 `nova_baker` 输出多资产 `CookedBundle`；删除 `_make_fake_elf` / 畸形桩 `.wasm`（fail-closed）；**准备 `web_runtime.py:334` Node 冒烟测试脱离 `nova_r2d_probe_wasm_ready` 的迁移开关并与 `WP-11`/`WP-13` 对齐清单契约**；`StructuredLogger` 接 Web 开发期控制台 Sink 并修 `RecordAt` 竞态与自旋锁；去除 `AI Probe` 演示写死字段 | `tools/project_builder` 单测 + `tests/export/verify.py` + `tests/harden_export/verify.py` + `scripts/test_publish_recovery.py` + `tests/diagnostics/verify.py` + `tests/harden_diag/verify.py` + `tests/harden_ai_probe/verify.py` |
| **`WP-11`** | B / W3（棒 1） | Runtime2D 拆解、视图失效与轻量原子提交 | `engine/runtime_2d/{runtime_app.*,runtime2d_types.hpp,renderer_2d.*,input_system_2d.*,vfx_canvas_output.*,ui/,tests/,CMakeLists.txt,verify.py}`、`engine/runtime_2d/shaders/`、`engine/runtime_2d/script_world_api.hpp`、`engine/camera/**`、`tests/harden_camera2d/`、`tests/check04_job_gameplay/` | 拆 `runtime_app.cpp` 为 5 TU；整改 `ReleaseExternalTextureViews()` 为跨帧缓存 + UI 关窗/换字体/切语言显式失效与 GPU 围栏安全退役（补 70,000 帧代次压测，保留 Test 21）；修帧槽覆写；**接通 `ActorState2D::rotation`**；切 `SceneWorld` 真值源，去掉 6 份全量拷贝同时**保留 ADR-0018 对外原子发布（将 `vfxSystem.StepFixed` 等可失败操作移出 `onCommit`）**；统一 3 套切关/恢复；暴露 `AsyncVFS` 正式生产者完成接口供 `WP-13` 接线；接 `TextureHydrator` 留 `AtlasView` UV/Premul；合并重复可见性 Pass 并去 64 角色 `Fact` 堆排；接四时钟域与单一 `UiWindowStack`；移 `DefaultSandboxSimulation` 与写死底图/HUD/3 语言；`*ForTest` 进 `!NOVA_SHIPPING`；`RebindDevice` 清空 `ResourceStateTracker` | `engine/runtime_2d/verify.py` + `tests/harden_camera2d/verify.py` + `tests/check04_job_gameplay/verify.py` + `tests/wasm_budget_2d/verify.py`（留档） |
| **`WP-12`** | B / W3（棒 2） | daScript 与 NanoAOT 统一世界桥 | `engine/runtime_2d/{script_bridge_das.cpp,script_host_2d.hpp}`、`tests/fixtures/p0_hud/`、`engine/modules/dascript/**`、`engine/scripting/**`、`templates/web/runtime2d_nano_aot_*`、`tests/dascript_aot/`、`tests/reload_dascript/`、`tests/e2e_script_ui/` | 只读 G13 交付的 `script_world_api.hpp`，同步落地解释档与 NanoAOT 5 组核心原语；统一 daScript 运行时生命周期计数；解除 Web `actorCount=0` 与写死计分结构；**分测解释档源码热更回滚与 NanoAOT 档源码热更拒载/整包替换** | `tests/dascript_aot/verify.py` + `tests/reload_dascript/verify.py` + `tests/e2e_script_ui/verify.py` + `tests/wasm_budget_2d/verify.py`（留档） |
| **`WP-13`** | B / W4（棒 1） | Web 正式宿主净化、AsyncVFS 与冒烟同步切换 | `templates/web/{runtime2d_host.js.tmpl,runtime2d_main.cpp.tmpl,runtime2d_index.html.tmpl,runtime2d_CMakeLists.txt.tmpl,headers.json.tmpl,template.json}`、`engine/platform/core/**`、`tests/harden_pal/`、`tests/web_host/` | rAF 零 `glGetError()`/JSON/DOM 写；删 JS FBO 补丁（安全时直出 FBO 0，需要离屏或失败隔离时走受管目标）；Shipping `preserveDrawingBuffer:false`、按需 `gReadbackRgba`、与 `WP-10` 同步迁移冒烟入口后剥离 `nova_r2d_probe_wasm_ready` 与 `NullDevice`；全屏自适应 `ResizeObserver` + DPR + SafeArea；全键码、去 `KeyP`、导出 `_nova_r2d_feed_touch` 真多指与修 `keyup`/cancel；对接 `WP-11` 接线 `fetch` + SHA-256 `IAsyncVFS` Producer；上下文恢复先重绘再放行输入 | `tests/harden_pal/verify.py` + `python -B tests/web_host/verify.py --compiled --chrome "$env:NOVA_CHROME" --output "$out/web_host"` + `tests/export/verify.py` |
| **`WP-14`** | B / W4（棒 2） | 仓外纯脚本 2D 验收与全仓工程回归收口 | 仓外独立验收项目目录（**严禁入引擎仓，守 ADR-0022**）；仓内仅更新 `tests/wasm_budget_2d/`、`tests/soak_2d_lifecycle/`、`tests/final-review/`、`ci/`、`docs/engineering/PRODUCTION_READINESS.md`、`docs/HANDOFF.md`、`CHANGELOG.md` | 在仓外独立目录用零引擎 C++ 改动构建纯脚本 2D 俯视角生存验收游戏并完成 11 条 Chrome WebGL2 实测留证；执行全仓干净隔离构建、**真实套件工程回归（非仅 `--inventory-only`）**与性能实测留档；更新交付表与交接 | 见 §5 全量命令 |

> 可选 P1 支线（不阻塞 Web P0）：`WP-P1-AND`（写集 `engine/platform/gles3/`、`engine/platform/vulkan_android/`、`shells/android/`、`tests/rhi_gles3/`、`tests/android/`）与 N01 统一登记。待 G03 交还协议适配文件后再修复 Android GLES3 `DrawIndexed`、`glFenceSync`/`Poll()` 与开发壳接线。

---

## 5. 仓外验收标尺与全仓工程回归命令

### 5.1 仓外纯脚本 2D 垂直切片 11 条硬条件（仓外独立工程，真实 Chrome WebGL2）
1. **严格仓外与零引擎 C++ 改动（ADR-0022）**：验收工程、美术/字体与游戏专属验收脚本均置于仓外目录，由 `.das` + `.rml`/`.rcss` + `.png`/`.woff2`/`.csv`/`.json` 经 `nova_build.py` 标准导出，分别验证 `interpreter` 与 `nano-aot`。
2. **突破历史硬上限**：同屏 `>= 200` 实体（含旋转、父子挂件）、`>= 4` 张独立纹理/非均分图集、`>= 150` 本地化条目，零 `OutOfCapacity`（同时仓内保留 Test 21 单 Pass 白图加 63 张已初始化纹理通过、白图加 64 张零提交回归）。
3. **2D 视觉与旋转像素校验**：`ActorState2D::rotation` 旋转像素、Linear vs Nearest、Additive/Multiply 与 Alpha 像素可分、GPU 相机与亚帧插值、SDF 圆角矩形。
4. **零卡顿动态字形**：新增 50+ 汉字时 `rmlui_bridge` 整页重建 `= 0`、零常规 `WaitIdle()`、`dpr = 2.0` 下 `64px` 标题清晰无豆腐块。
5. **四层 UI 统一交互**：`Exclusive` 标题页隐藏 HUD → 开始进局 → `Overlay` 不截断 HUD 点击且不漏 `pointerDown` → `Modal` 暂停菜单动画正常运行、实时切中/英重排、继续/重开生效；关窗/换字体/切语言后旧外部纹理视图正确失效。
6. **全链路输入与恢复**：全键盘 + 悬停瞄准 + 左右键并发 + 滚轮缩放 + 双指触控；`blur` 无 `keyup` 切回首按 100% 响应；`pointercancel` 不卡死。
7. **自适应画布与上下文恢复**：动态改窗口尺寸与 DPR 命中准确；`webglcontextlost -> restored` 干净重绘后再放行输入，无黑屏与旧代资源残留。
8. **真实异步加载与脚本双档语义**：切关经 `IAsyncVFS` 异步加载新包，404/坏哈希失败保留原关；解释档验证脚本源码热更/字段迁移/失败回滚，NanoAOT 档验证源码热更拒载/旧逻辑续跑/整包替换。
9. **长稳代次与资源安全**：连续运行 `>= 70,000` 帧外部纹理视图（覆盖单槽 `65,535` 代次阈值），稳态不反复重建视图、主动耗尽槽代次后旧句柄零误命中、零 `ResourceStateTracker` 泄漏、100 轮重开内存零单调增长。
10. **Shipping 洁净度**：Shipping rAF 中 `glGetError()` 调用次数为 0、每帧 JSON `== 0`；Shipping WASM 符号表零 `ai_probe`/`DebugDraw`/`*ForTest`/`DesktopGlyphRasterizer`/`NullDevice`。
11. **确定性分层与性能实测留档**：跨后端确定性按 [scene.md §4.3](../scene.md#L347) 分层核对（保留既有逐位一致专项，不盲目对普通跨后端浮点强求逐位一致）；`perf_regression_gate` 如实留档全部 14 项实测结果。

### 5.2 Gate A 与 G16 工程验证

在 GameEngine 根目录执行以下 PowerShell。Gate A、W3 复测、G16 各用新运行号。先运行公共步骤，然后分别选独立实测或终审批次。按[工具链说明](../../ci/README.md)与[测试指南](../engineering/TESTING.md)准备 Python 3.11+、Brotli、Emscripten、Ninja、Node、Chrome 和隔离缓存。核实 `NOVA_TOOLCHAIN_ROOT`、`NOVA_CHROME` 与[体积套件](../../tests/wasm_budget_2d/verify.py)实际读取的仓外 daScript、RmlUi 修订、工具和缓存。缺依赖先记录阻塞。执行时冻结源码与依赖，独占 GPU、浏览器和性能环境。

#### 公共步骤

```powershell
$ErrorActionPreference = 'Stop'
$out = Join-Path $env:TEMP ("nova-p0-gate-" + [guid]::NewGuid())
if (-not $env:NOVA_CHROME) { $env:NOVA_CHROME = 'C:/Program Files/Google/Chrome/Application/chrome.exe' }
if (-not (Test-Path -LiteralPath $env:NOVA_CHROME -PathType Leaf)) { throw 'Chrome unavailable' }
python -B scripts/check_docs.py
if ($LASTEXITCODE) { throw 'Documentation check failed' }
python -B -m unittest discover -s scripts -p "test_*.py"
if ($LASTEXITCODE) { throw 'Script tests failed' }
python -B ci/verify_clean_build.py --output "$out/base" --jobs 8
if ($LASTEXITCODE) { throw 'Clean build failed' }
$base = Get-Content -Raw -Encoding UTF8 "$out/base/clean_build_report.json" | ConvertFrom-Json
if (-not $base.source_tree.post_run_clean -or -not $base.source_tree.combined_sha256) { throw 'Unverified source' }
```

同时核对两次构建（如适用）的 `post_run_drift` 为空、JUnit 与发现清单一致。独立实测的修订取冻结副本的 `combined_sha256`。终审使用自身的 `inputs.json` 和 `plan.json`，按原始文件清单核对源码，单列路径重定位。两种摘要算法不同，不直接比较其摘要串。

#### Gate A 与 W3 独立实测

从基础档的干净副本执行，按[比较器](../../ci/perf_regression_gate.py)要求使用准确的套件目录名。每项完成立即计算原始报告摘要。只允许同次实测组成 `performance_inputs.json`。

```powershell
$run = Join-Path $out 'measure'
$hashes = @{}
foreach ($suite in 'wasm_budget_2d','check02_asset_evict') {
    python -B "$out/base/src/tests/$suite/verify.py" --output "$run/$suite"
    if ($LASTEXITCODE) { throw "Measurement failed for $suite" }
    $hashes[$suite] = (Get-FileHash -Algorithm SHA256 -LiteralPath "$run/$suite/summary.json").Hash.ToLowerInvariant()
}
@{revision=$base.source_tree.combined_sha256; batch_id=(Split-Path $out -Leaf); sha256=$hashes} |
    ConvertTo-Json -Depth 4 | Set-Content -Encoding UTF8 -LiteralPath "$run/performance_inputs.json"
python -B "$out/base/src/ci/perf_regression_gate.py" --baseline "$out/base/src/ci/perf_baseline.json" `
    --wasm-budget "$run/wasm_budget_2d/summary.json" --check02 "$run/check02_asset_evict/summary.json" `
    --require-all-suites --report-json "$out/perf.json" --report-md "$out/perf.md"
$perfExit = $LASTEXITCODE
"perf=$perfExit" | Set-Content -Encoding UTF8 "$out/exit-codes.txt"
```

#### G16 最终工程回归

同一次公共步骤之后追加 Chrome 集成、清单、Release 工程实跑、独立归档回读和性能复核。终审两组 `run/summary.json` 必须对应同一份 `plan.json`，各自 `audit.json` 的 `batch_id`、`revision` 和 `summary_sha256` 须匹配。保留失败退出码，逐项检查可读证据。禁止移入其他批次的报告补缺。

```powershell
python -B ci/verify_clean_build.py --with-runtime2d-integration --output "$out/integration" --jobs 8
if ($LASTEXITCODE) { throw 'Chrome integration failed' }
$integration = Get-Content -Raw -Encoding UTF8 "$out/integration/clean_build_report.json" | ConvertFrom-Json
if (-not $integration.source_tree.post_run_clean -or
    $integration.source_tree.combined_sha256 -ne $base.source_tree.combined_sha256) { throw 'Source drift' }
$batch = Join-Path $out 'final-review'
python -B tests/final-review/verify.py --tier release --gate-mode engineering --inventory-only --output "$out/inventory"
if ($LASTEXITCODE) { throw 'Inventory failed' }
python -B tests/final-review/verify.py --tier release --gate-mode engineering --output "$batch"
$engineeringExit = $LASTEXITCODE
python -B tests/final-review/verify.py --verify-archive "$batch"
$archiveExit = $LASTEXITCODE
python -B ci/perf_regression_gate.py --baseline ci/perf_baseline.json `
    --wasm-budget "$batch/wasm_budget_2d/run/summary.json" --check02 "$batch/check02_asset_evict/run/summary.json" `
    --require-all-suites --report-json "$out/perf.json" --report-md "$out/perf.md"
$perfExit = $LASTEXITCODE
"engineering=$engineeringExit","archive=$archiveExit","perf=$perfExit" |
    Set-Content -Encoding UTF8 "$out/exit-codes.txt"
if ($engineeringExit -or $archiveExit) { throw 'Engineering or archive verification failed' }
```

**判读。** 两种流程都核对 `exit-codes.txt`、`perf.json` 的 `sources`、两组共 14 项原值、失败原因和基线摘要。退出 0 且 `ok=true`、14/14 才是性能通过。退出 1 逐项归因，仅 §1 的历史相对回归超限可以保留失败后继续功能实施。缺失、非有限值、硬上限、泄漏等不得套用这一例外。参数错误、异常或无有效报告均不可判通过。Gate A 还要求 W1 全部父包功能及构建通过。G16 必须核对工程与回读均退出 0、实际执行完整、无混版和未归类项，另交 §5.3 的实机记录。清单和归档检查均不构成产品批准。

### 5.3 G16 仓外双档导出与实跑

在同一版源码上使用公共步骤的 `$out`。将 `$project` 指向 §5.1 已冻结的仓外工程根目录，含 `nova.project.json`，显式设置 `simulationMode=script-driven` 和 `entryScript`。仓外工程、运行轨迹、采集工具与输入摘要由 WP-14 提供。使用仓外受控验收签名文件，私钥不进入源码、制品与证据目录。以下命令只覆盖构建、冒烟与清单校验。

```powershell
$project = Read-Host 'External project directory'
$signingKey = Read-Host 'External acceptance signing key file'
if (-not (Test-Path -LiteralPath $signingKey -PathType Leaf)) { throw 'Missing acceptance key' }
if (-not (Test-Path -LiteralPath "$project/nova.project.json" -PathType Leaf)) { throw 'Missing project' }
foreach ($mode in 'interpreter','nano-aot') {
    $featureProfile = if ($mode -eq 'interpreter') { 'release-2d-web-source' } else { 'release-2d-web-static' }
    $package = Join-Path $out "web-$mode"
    python -B tools/project_builder/nova_build.py export --project "$project" --target web `
        --profile $featureProfile --runtime-mode runtime-2d --web-script-profile $mode --signing-key "$signingKey" --compile-native --out "$package"
    if ($LASTEXITCODE) { throw "Export failed for $mode" }
    python -B tools/project_builder/nova_build.py validate --manifest "$package/build-manifest.json"
    if ($LASTEXITCODE) { throw "Manifest failed for $mode" }
    Get-FileHash -Algorithm SHA256 -LiteralPath "$package/build-manifest.json" |
        Select-Object Algorithm,Hash,Path | ConvertTo-Json | Set-Content -Encoding UTF8 "$out/$mode-manifest.json"
}
```

按[打包规格](../packaging.md)核对每档的真实脚本后端、着色器、最终清单签名验证结果及包外摘要。按包内响应头要求用本地宿主加载该档原始制品，在真实 Chrome WebGL2 回放冻结轨迹。两档分别逐条记录 §5.1 第 1 至 11 条的输入、期望、实得、日志与画面路径。共用的第 11 条性能报告引用同批运行号。核对首个真实交互、失败恢复与下一次操作。每档桌面、Android Chrome、iOS Safari 共用该档包摘要，移动端分列[验收矩阵 §3](../engineering/RENDERING_ACCEPTANCE.md)的设备证据。两档之间只对齐来源、种子与操作，单列产物身份。仓内 `tests/web_host/verify.py` 只接收通用探针，仓外游戏的浏览器操作和断言由 WP-14 在仓外实施。缺工程、工具或设备按缺口登记。

---

## 6. 结论、受影响文档与后续动作

- **结论**：采纳两阶段（Phase A → Gate A → Phase B）、15 包严格互斥写集与跨包接口交接约束；保留 ADR-0018 固定步对外原子发布、`AssetManager::slot.expected` 高水位、Foundation 既有混合搬迁失败回归、Test 21 单 Pass 64 纹理上限与 ADR-0022 仓外纯脚本验收边界；仅 §1 指定的历史相对超限可留档后继续实施，原门禁结果和阈值保持不变。
- **受影响文档**：[FAILURE_RECOVERY.md](../architecture/FAILURE_RECOVERY.md)、[foundation.md](../foundation.md)、[memory.md](../memory.md)、[asset.md](../asset.md)、[kernel.md](../kernel.md)、[job-system.md](../job-system.md)、[rhi.md](../rhi.md)、[renderer-2d.md](../renderer-2d.md)、[scene.md](../scene.md)、[runtime-2d.md](../runtime-2d.md)、[coverage.md](../../specs/coverage.md)、[TASKS.md](../TASKS.md)、[HANDOFF.md](../HANDOFF.md)。
- **历史任务与统计兼容**：原有 M0–M5（35 包）与 SPEC-009（10 包、461 执行子项）分母与状态表保持不变，供 `scripts/work_plan.py` 与 `scripts/board.py` 追溯。
