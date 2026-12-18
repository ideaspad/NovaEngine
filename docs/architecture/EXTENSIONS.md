# 离线二维核心范围与扩展边界（25 保留领域 / 10 排除系统）

[ADR-0029](../adr/0029-presentation.md) 保留 25 个领域。官方 [Spine](presentation/spine.md) 是可选扩展，挂点由运行壳装配。[属性补间](presentation/tween.md)与[自研特效](presentation/vfx.md)只改变表现，均不恢复领域 17。[RmlUi](presentation/rmlui.md) 继续归领域 15、16。跨层写者见[实施台账](../../specs/presentation-work.md)。

25 个领域的编号与[成熟度表](../engineering/PRODUCTION_READINESS.md)对应。下文列出职责范围，实际正式路径及缺口以[消费者表](RUNTIME_INTEGRATION.md)和[验收证据](../engineering/AUDIT_20261216.md)为准。领域 22 的装配和生命周期见 [Runtime2D](../runtime-2d.md)。

依据 [ADR-0015](../adr/0015-offline-2d.md)、[ADR-0016](../adr/0016-drop-save.md)、[ADR-0020](../adr/0020-core-scope.md) 与 [ADR-0024](../adr/0024-four-platform-delivery.md)（取代 [ADR-0021](../adr/0021-drop-native-windows.md)），NovaEngine 现行工业级建设范围锁定为 **25 个保留模块与工程领域**（正式纳入 **Testing & CI** 体系）以及 **10 个明确排除的系统**。本文统一定义现行范围边界、**Diagnostics / AI Probe / Testing & CI / Packaging** 四方独立职责、排除系统的未来接入约束及重新启用验收条件。

> **范围原则**：本文对排除系统仅保留未来接入约束，不批准为排除系统新增模块、依赖、公开 API、持久化格式、占位目标、空实现或运行时成本。既往实验只证明各自记录中的条件，不作为重新启用依据。

---

## 平台范围

按 [ADR-0024](../adr/0024-four-platform-delivery.md)（取代 [ADR-0021](../adr/0021-drop-native-windows.md)），**Windows、Android、iOS、Web（WASM + WebGL2）均为正式游戏交付与开发验证目标**：

- **Web（WASM + WebGL2）**：桌面与移动浏览器使用同一制品，真机分别验证触控、软键盘、屏幕旋转、安全区、前后台切换、上下文恢复与帧间隔；Emscripten WASM `30/30` CTest + WASM ASan/UBSan/LSan 承担 Web 端核心单测与消毒回归。
- **Windows（Native）**：正式桌面游戏交付与开发验证目标（同时承担宿主机离线工具链运行）。因历史 [ADR-0021](../adr/0021-drop-native-windows.md) Wave 1–5 已删除原 `shells/windows_vulkan/`、`engine/ui/win32_glyph.cpp`、Win32 Surface、`templates/windows/` 与 MinGW CTest/ASan 路径，后续按 [ADR-0024](../adr/0024-four-platform-delivery.md)、[ADR-0026](../adr/0026-native-graphics.md) 与 [RFC-0014](../rfc/0014-native-graphics.md) 落地 Direct3D 12（DX12）图形后端（`engine/rendering/rhi/backends/d3d12/`）、`shells/windows_dx12/`、系统字形桥、原生测试门禁与正式导出。
- **Android（Native）**：正式移动游戏交付与开发验证目标（[platform.md](../platform.md)，`shells/android/`、GLES3 / Android Vulkan、物理真机验证）。在现有原生壳基础上，需补齐正式 APK/AAB 可编译导出、字体、签名与真机长稳验收，不替代移动浏览器 WebGL2 验收。
- **iOS（Native）**：正式移动游戏交付与开发验证目标。当前仓库仅具 `tools/project_builder` 模板骨架，后续需新建 `shells/ios/`、冻结 Metal/MoltenVK 图形后端与 CoreText 字形桥，并补齐 macOS/Xcode 交叉构建、真机验证与正式 IPA 导出。
- **纯核心仓库与不纳入当前范围的平台**：按 [ADR-0022](../adr/0022-showcase-regression.md) 保持纯核心引擎仓库定位，不在仓内维护内置 `examples/` 与 Showcase 专项；按 [ADR-0020](../adr/0020-core-scope.md) 微信/抖音小游戏平台保持退出状态；鸿蒙（HarmonyOS NEXT / `ohos`）不纳入当前支持范围（见已撤销的 [ADR-0027](../adr/0027-five-platform-delivery.md)）。将来如接入其他平台，须复用核心并通过 PAL、运行壳与 Packaging 独立适配验证。

平台目标独立于领域编号。原领域 17 自研动画系统移出，保留空位，后续编号不变，18 号二维特效继续维护。

## 1. 现行 25 个保留模块与工程领域（In-Scope）

按“核心与平台 / 图形与二维渲染 / 内容与本地化 / 界面系统 / 二维特效 / 脚本与集成运行时 / 工具链与工程质量”七个分组，现行离线二维引擎正式建设与维护以下 **25 个模块及工程领域**：

| 编号 | 领域分组 | 保留模块 / 工程领域 | 代码与资产位置 | 权威文档与入口 | 核心职责摘要 |
| ---: | --- | --- | --- | --- | --- |
| 1 | 核心与平台 | **Foundation（基础库与容器）** | `engine/foundation/` | [foundation.md](../foundation.md) | 迁自 Godot Core 的零 STL 容器、字符串、数学、哈希、代际句柄与结果类型 |
| 2 | 核心与平台 | **Memory Management（内存与分域计量）** | `engine/foundation/memory/`、`engine/foundation/accounting/` | [memory.md](../memory.md) | `AllocatorContext`、显式所有权、OOM 恢复与按域实时/峰值 `MemoryAccounting` |
| 3 | 核心与平台 | **Job System（并行任务调度）** | `engine/kernel/jobs/` | [job-system.md](../job-system.md) | 分波任务图、`Batch::ParallelFor`、工作线程排空与单线程宿主的等价分片回退 |
| 4 | 核心与平台 | **Kernel（微内核与主循环）** | `engine/kernel/core/` | [kernel.md](../kernel.md) | `ModuleGraph`、`EffectScope`、`ServiceRegistry`、生命周期装配与固定步调度 |
| 5 | 核心与平台 | **PAL（平台抽象层）** | `engine/platform/` | [platform.md](../platform.md) | 窗口表面、帧驱动、原始输入、VFS、时钟与宿主字形注入（原生头隔离在适配层） |
| 6 | 核心与平台 | **Scene & Multi-World（场景与多世界）** | `engine/scene/` | [scene.md](../scene.md) | 多世界隔离、`WorldKey`、组件池、层级变换、Prefab、确定性时间线与结构提交点 |
| 7 | 图形与二维渲染 | **RHI（图形硬件抽象与后端）** | `engine/rendering/rhi/` | [rhi.md](../rhi.md) | WebGPU 风格三层 RHI、Tier 0–3 能力档、`Null` / `Vulkan 1.1 及以上` / `WebGL2` / `GLES3` 后端 |
| 8 | 图形与二维渲染 | **Shader Pipeline（着色器离线编译与管线）** | `engine/rendering/shader/`、`tools/shader_compiler/` | [rhi.md](../rhi.md) | 两段式离线编译（首选 Slang，GLSL 450 对照）、SPIR-V 校验、反射与运行时管线缓存 |
| 9 | 图形与二维渲染 | **RenderCore & RenderGraph（渲染调度核心）** | `engine/rendering/core/` | [renderer-2d.md](../renderer-2d.md) | `RenderWorld`、`Viewport`、`Canvas`、`RenderTarget`、有序 Pass 资源读写声明与屏障生成 |
| 10 | 图形与二维渲染 | **Renderer2D / Graphics2D（二维渲染合批）** | `engine/rendering/renderer_2d/` | [renderer-2d.md](../renderer-2d.md) | 48 B 实例与 20 B 网格、保序合批、9-Slice、混合模式、Scissor 裁剪与外部 PNG 上传 |
| 11 | 图形与二维渲染 | **Camera2D & Screen Adaptation（相机与适配）** | `engine/camera/2d/` | [camera.md](../camera.md) | 二维正交相机、多分辨率缩放策略、安全区与绘制/UI 共享坐标投影样本 |
| 12 | 内容与本地化 | **Asset Pipeline & Baker（资产管线与烘焙）** | `engine/asset/`、`tools/asset_baker/` | [asset.md](../asset.md) | 离线资源烘焙、`AssetGUID`、内容包挂载、异步水合、首次持锁预算预留与侵入式 LRU 回收 |
| 13 | 内容与本地化 | **Localization & i18n（多语言与本地化）** | `engine/localization/` | [localization.md](../localization.md) | 不可变语言快照、参数格式化、字体回退、CJK/BiDi 校验与 UI 原子切换 |
| 14 | 内容与本地化 | **Input Action System（输入动作系统）** | `engine/input/` | [input.md](../input.md) | 输入上下文映射、动作/轴解析、UI 命中与固定步消费分离、确定性输入轨迹回放 |
| 15 | 界面系统 | **UI Core & RmlUi Bridge（界面核心桥）** | `engine/ui/` | [ui.md](../ui.md) | 纯 C++ `RmlUi 6.1`（无 FreeType）布局接入、字体桥、数据绑定与 `Graphics2D` 绘制桥 |
| 16 | 界面系统 | **UI Window Stack & Interaction（窗口栈与交互）** | `engine/ui/window_stack/` | [ui.md](../ui.md) | 分层页面/弹窗栈、输入焦点路由、中文点击命中、SafeArea 适配与状态机切换 |
| 18 | 二维特效 | **2D VFX System（二维粒子与特效）** | `engine/vfx/` | [vfx.md](../vfx.md) | SoA 粒子与拖尾模拟、视口无关输出、预算降级档位与零 STL 数据驱动发射器加载 |
| 19 | 脚本与集成运行时 | **Reflection & ClassDB（反射与绑定生成）** | `engine/reflection/`、`tools/binding_generator/` | [scripting.md](../scripting.md) | `Variant`、`ClassDB`、稳定字段 Schema、批量调用桥与自动化绑定代码生成 |
| 20 | 脚本与集成运行时 | **Scripting & Hot Reload（脚本宿主与热更）** | `engine/scripting/` | [scripting.md](../scripting.md) | 语言无关宿主抽象、候选拷贝事务性步进（异常零污染回滚）与状态保留热重载 |
| 21 | 脚本与集成运行时 | **daScript Runtime & C ABI Extension（脚本实现与扩展 ABI）** | `engine/modules/dascript/`、`engine/extension/`、`engine/bridges/` | [scripting.md](../scripting.md) | 内置 `daScript`（解释器 / Standalone Nano AOT / `.nvprog`）私有桥及类 GDExtension 纯 C ABI |
| 22 | 脚本与集成运行时 | **Runtime2D & Platform Shells（二维运行时与宿主壳）** | `engine/runtime_2d/`、`shells/` | [architecture.md](../architecture.md) | 离线二维一体化装配运行时（含零 STL 外部 PNG 解码）、Windows/Android/iOS/Web 四平台运行壳与无头验证壳 |
| 23 | 工具链与工程质量 | **Diagnostics & Profiling（诊断与性能剖析）** | `engine/diagnostics/` | [diagnostics.md](../diagnostics.md) | 运行期指标采集、分域内存归因、CPU/GPU 剖析、DebugDraw 与脱敏结构化日志 |
| 24 | 工具链与工程质量 | **AI Probe & Local QA CLI（本地探测与 QA 控制）** | `engine/ai_probe/`、`tools/qa_cli/` | [ai-probe.md](../ai-probe.md) | 本地 6 项确定性控制原语（编译检查、步进、查询、输入、真实 GPU 截帧、热更）与 `nova_qa` CLI |
| 25 | 工具链与工程质量 | **Packaging & Project Builder（打包与工程导出）** | `engine/packaging/`、`tools/project_builder/`、`templates/` | [packaging.md](../packaging.md) | `FeatureProfile` 裁剪、Web 模板生成与 WASM 编译、Ed25519 签名与 `build-manifest.json` 制品清单 |
| 26 | 工具链与工程质量 | **Testing & CI（测试与持续集成体系）** | `tests/`、`ci/`、`scripts/` | [TESTING.md](../engineering/TESTING.md) | 工业级 15 项自动验证与持续集成能力：单元/集成/跨端/内存/图形/性能/压测/长稳/故障注入/兼容/构建/门禁/性能回归/报告/真机验证 |

---

## 2. Diagnostics / AI Probe / Testing & CI / Packaging 四方职责边界矩阵

按 [ADR-0023](../adr/0023-drop-remote-ci-repro.md)，领域 25 负责[本地原子导出与发布中断恢复](../../scripts/test_publish_recovery.py)。领域 26 负责[本地隔离构建、CTest 发现和性能回归](../../ci/README.md)，并用[同版终审](../../tests/final-review/verify.py)归集工程证据。桌面及物理移动浏览器验证、独立作者盲测与独立发布审批仍是产品放行条件。

| 维度 | Diagnostics（`engine/diagnostics/`） | AI Probe（`engine/ai_probe/`、`tools/qa_cli/`） | Testing & CI（`tests/`、`ci/`、`scripts/`） | Packaging（`engine/packaging/`、`tools/project_builder/`） |
| --- | --- | --- | --- | --- |
| **一句话职责** | **采集与分析运行数据** | **观测、查询与控制运行引擎** | **自动验证、判定结果、发现回归、保障质量** | **构建、烘焙、打包与导出制品** |
| **核心能力** | Counter/Gauge/Histogram 指标、CPU/GPU Trace、分域内存归因、DebugDraw、脱敏结构化日志与崩溃上下文 | 6 原语：`CompileCheck`、`StepHeadless`、语义/DOM 查询、确定性输入注入、真实 GPU 截帧、`HotReload` | 编排 15 项测试与门禁（单元/集成/跨端/Sanitizer/图形/基准/压测/长稳/故障注入/兼容/干净构建/报告/真机），输出 Pass/Fail/Blocked 裁决 | 依赖解析、`FeatureProfile` 裁剪、资产与 Shader 汇合、Web 导出与编译、Ed25519 签名与 `build-manifest.json` 签发 |
| **链接与发行边界** | 基础 API 仅依赖 `Foundation`；Shipping 编译期宏剔除 DebugDraw 与重型 Trace，仅留低成本基础计数与脱敏日志 | 仅限 Debug/Development 壳与本地工具接入；**严禁编入 Shipping 发行产物** | 本地测试与回归基础设施，**永不链接进游戏运行时库** | 导出器保留在离线工具侧不入 Runtime；运行时仅按需链接最小包加载/校验接口 |
| **主要产物** | 不可变诊断快照（`Unavailable` 与 `0` 显式区分）、结构化日志、火焰图/帧耗采样 | 编译诊断 JSON、场景/DOM 语义快照、关联 tick 与设备代次的真实 GPU 回读帧 | JUnit XML、`clean_build_report.json`、`budget_audit.json`、`inventory.json`、像素差异报告与各套件 `evidence.md` | Web 模板、WASM 与宿主脚本、内容 Bundle、链接图/SBOM、`build-manifest.json` |
| **严禁越界事项** | 不驱动游戏步进，不做测试 Pass/Fail 裁决，不导出或打包制品 | 不是测试框架或 CI 门禁（不替代自动化回归判定），不替代 Diagnostics 底层剖析，不进入发行包 | 不编入正式游戏代码，不替游戏实现生产监控，不绕过 Packaging 私造非同源制品冒充交付 | 不替代 Testing & CI 做出质量或发布放行裁决（内置 `--smoke` 仅作产物基本存活检查），不把 AI Probe 带入发行物 |

```mermaid
flowchart LR
    PKG["Packaging<br/>构建 / 烘焙 / 打包 / 签名清单"] -->|"带 BuildId 与 SHA-256 的同一制品"| TCI["Testing & CI<br/>自动验证 / 回归发现 / Pass-Fail 门禁"]
    TCI -->|"调用 6 原语操控与查询（开发/测试档）"| PROBE["AI Probe<br/>观测 / 查询 / 确定性控制 / GPU 截帧"]
    TCI -->|"消费快照、分域内存与告警数据"| DIAG["Diagnostics<br/>指标采集 / 剖析 / 结构化日志"]
    PROBE -->|"语义快照 / DOM / 回读帧"| TCI
    DIAG -->|"不可变运行期诊断数据"| TCI
    TCI -->|"门禁结论 / 预算审计 / 回归报告"| GATE["发布晋级与缺陷修复闭环"]
```

---

## 3. 10 个明确排除的系统与未来接入约束（Out-of-Scope）

遵循[总纲 §4.1、§5](../architecture.md)。以下 **10 个系统**在现阶段离线二维引擎中被明确排除，不纳入当前构建、排期与发布验收；未来如需重新引入，须按单向依赖由运行壳在装配阶段显式选择扩展，跨模块组合由独立适配层持有双方依赖。核心不包含扩展头、不查询扩展全局对象，也不为未选模块预留每实体存储、常驻线程或空阶段回调。

| 编号 | 排除系统 | 决策依据 | 未来可复用的接口和提交位置 | 不得改变的边界 |
| ---: | --- | --- | --- | --- |
| 1 | **音频（Audio）** | [ADR-0015](../adr/0015-offline-2d.md) | 按事件身份消费已发布事实，通过资产接口借用载荷，设备由宿主注入 | 设备回调不访问可变世界；重试和回放不重复触发外部效果 |
| 2 | **二维物理（2D Physics）** | [ADR-0015](../adr/0015-offline-2d.md) | 消费 Scene 的固定步快照，按预先声明的顺序提交命令和事实 | 后端对象不进入实体或脚本 ABI；关闭模块后基础场景仍能独立步进 |
| 3 | **Tilemap 地图（地图与流式内容）** | [ADR-0015](../adr/0015-offline-2d.md) | 从 Asset 取得带版本的内容批次，在 Scene 结构提交点切换 | 资源到达时刻和相机视距不能决定权威状态；撤销批次后旧回调失效 |
| 4 | **编辑器（Visual Editor）** | [ADR-0015](../adr/0015-offline-2d.md) | 独立工具进程或工具壳消费反射、序列化、离线构建和受限观察接口 | 预览与运行会话各自拥有独立世界；发行物不带工具库、写入入口或开发协议 |
| 5 | **二维导航（2D Navigation）** | [ADR-0015](../adr/0015-offline-2d.md) | 读取版本化二维空间快照，在固定步安全点回传寻路与避障命令 | 查询结果必须核对请求序号与快照版本；基础场景无需链接寻路或导航网格实现 |
| 6 | **网络（Networking & Multiplayer）** | [ADR-0015](../adr/0015-offline-2d.md) | 在输入和快照边界适配外部数据，按版本、权限和时序预检后入队 | 会话身份单独映射；外部标识不能直接解引用本地句柄；离线启动不依赖连接或时钟校准 |
| 7 | **游戏 AI（Gameplay AI）** | [ADR-0015](../adr/0015-offline-2d.md) | 通过脚本接口或独立决策适配层读取只读世界快照，在固定步提交意图命令 | 严格区别于开发期本地 `AI Probe`；行为树/GOAP/效用 AI 运行库不侵入核心 Scene 与脚本 ABI |
| 8 | **3D 相关系统（3D Rendering & Spatial）** | [ADR-0015](../adr/0015-offline-2d.md) | 新消费者独立依赖 RenderCore 的资源和绘制阶段声明，通过视口或已发布纹理交换结果 | 3D 变换、剔除、光照和排序留在扩展内；不得扩大二维 48 B 实例 / 20 B 顶点布局或提升基础设备要求 |
| 9 | **Save System 存档系统（存档与持久化）** | [ADR-0016](../adr/0016-drop-save.md) | 消费 `EntityUUID`、`AssetGUID`、`ClassDB` 持久化白名单与宿主存储适配接口，在固定步安全点捕获不可变快照 | 现阶段已彻底移出；未来独立接入时不得将运行时句柄或存储实现渗入 `Scene`/`Scripting`/渲染核心，关闭模块后二维核心与纯模拟须完全独立可运行 |
| 10 | **自研动画系统（原领域 17）** | [ADR-0020](../adr/0020-core-scope.md) | 未来如需独立接入，由扩展读取已提交状态并使用表现时钟 | 固定步、UI、精灵、VFX 和运行壳不要求动画资源、轨道、状态机或标记。保留通用时钟与插值 |

---

## 4. 生命周期和失败语义

1. **声明与装配。** 先列出提供方、消费者、最低版本、所需能力、预算及可选回退。必需能力缺失时在发布内容前拒绝加载，保留旧局。可选能力缺失时明确报告降级结果。
2. **隔离身份。** 按[数据模型](DATA_MODEL.md)区分持久标识、会话、WorldKey、实体代次和设备代次。异步工作还需校验请求序号与内容版本。换包、世界销毁或设备重建后，过时结果只能释放自己持有的资源。
3. **调度与提交。** 在装配时声明读写集和依赖关系，禁止以排序值绕过结构提交屏障。工作线程只读快照，使用有界队列回传。由世界所有者在约定阶段提交。按总纲的事件元组合并，外部效果另外校验是否已执行。
4. **资源与卸载。** 创建方登记所有权、订阅和清理动作。卸载先停止接收请求，撤销入口并排空回调，等待读者退出与设备围栏完成，再按依赖逆序释放。初始化中断也要清理已完成的步骤。尚有借用时不得卸载代码。
5. **内容兼容。** 需要额外字段时定义独立版本、可选性与迁移策略。缺少必需扩展时，旧读者须在写入前拒绝，不能用默认值覆盖无法理解的数据。卸载前保留原内容与可运行基线。

---

## 5. 重新启用前的验收

对同一核心版本保留三组证据。首次接入前记录受保护源码、直接依赖、链接图、包体、驻留和固定输入回放。启用后以独立消费者验证正常路径、坏版本、队列满、初始化中断、晚到回调和再次加载。移除后清理构建目录，重新生成离线二维与无头产物，核对以下条件。

- 编译无需该扩展的头文件、生成器或 SDK，产物无相关库、导出符号、资源、注册项与后台工作。
- 基础项目可从本地源重新构建，启动、固定步回放、重开与内容切换均通过。比较首次分歧、额外副作用和残留资源。
- 记录与接入前的体积、耗时、驻留和布局差异。涉及新增共享接口或预算的变更须先说明版本迁移、受影响消费者及撤回条件，并按项目决策流程确认。

以上是将来恢复范围时的检查项。当前只需保证离线二维核心与 25 个保留模块不依赖上述 10 个排除系统。
