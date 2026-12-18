# NovaEngine 总体架构总纲（Architecture）

按 [ADR-0030](adr/0030-pre-release-iteration.md)，首次正式发布前允许破坏式迭代。变更契约时同步更改生产端、消费者和测试，从源重建整套交付物。无需读取、迁移或回退前代制品。同代热换、失败恢复、平台分档及其验收继续执行。

**当前设计目标**　调用方替换规则、内容、控件或语言时，复用同一引擎、宿主和构建工具。没有游戏内容时，仍能独立核对基础库、世界、作业、资源、渲染与接口契约。各领域沿用 §4.2 的分组，实施先后见[里程碑计划](../specs/implementation.md)。

## 离线二维运行时验收

[Runtime2D](runtime-2d.md)按[正式消费者表](architecture/RUNTIME_INTEGRATION.md)装配。依据 [RFC-0008](rfc/0008-production.md) 采用[调用方提供驱动](architecture/GAME_BOUNDARY.md)、[按操作提交与恢复](architecture/FAILURE_RECOVERY.md)和[调度、证据、发布分离](engineering/PRODUCTION_READINESS.md)的工程规则。

> **文档角色**　总纲定义全局设计原则、候选决策、模块边界与编译依赖。各子系统的接口、算法和失败语义见 §4。

> **2026-12-16 实施基线**　从 §4.2 定位领域，按各模块的“实施决定”和[分工范围](../specs/coverage.md)执行 [TASK-009-08 至 11](../specs/009-industrial/plan.md)。原候选接口与目录保留用于解释取舍，不随本轮扩展功能。既有公共 ABI、预算和发布权限不变。

---

## 1. 引擎定位与六项设计原则

按 [ADR-0020](adr/0020-core-scope.md) 与 [ADR-0024](adr/0024-four-platform-delivery.md)（取代 [ADR-0021](adr/0021-drop-native-windows.md)），现阶段集中开发离线二维核心，**Windows、Android、iOS、Web（WASM + WebGL2）均为正式游戏交付与开发验证目标**（Web 制品在桌面与移动浏览器分测，Windows 同时承担宿主机离线工具链运行）。小游戏平台、鸿蒙与领域 17 自研动画不纳入当前范围。开发者可以从命令行创建项目、检查、运行、调试、验证和导出。游戏首次启动、游玩和重开不依赖外部服务。各项能力及各平台当前实现缺口以实测和 [ADR-0024](adr/0024-four-platform-delivery.md) 为准。

25 个保留领域、四方工程职责、10 个排除系统及平台边界见[范围与扩展边界](architecture/EXTENSIONS.md)。当前构建和验收不要求排除系统，也不为其预装空实现。

### 候选约束

1. **分离低频装配与帧循环。** 内核在装配时解析依赖、收集反射元数据并登记清理操作。帧循环直接调用已经确定的入口。
2. **隔离世界和数据所有权。** 玩法以组件操作实体。各子系统维护自己的数据，通过代际句柄、批次和不可变快照交换结果。
3. **复用二维绘制。** UI、精灵、文本与粒子共用 Graphics2D。界面命中与渲染使用同一份视口和布局快照。
4. **保持图形接口独立。** RenderCore 提供资源声明、视口和绘制阶段。二维变换、剔除、排序和合批由 Renderer2D 管理。
5. **隔离脚本语言。** 绑定层提供批量操作，语言适配器私有持有虚拟机。候选程序通过验证后才能替换活动逻辑。
6. **验证可观察行为。** 扩展点由独立消费者检验。组合结论绑定同一构建、环境和输入。若约束互相冲突，记录最小反例和影响，修订后按原场景复测。

---

## 2. 十项候选架构决策（A01–A10）

**已定的工程边界。** [ADR-0013](adr/0013-godot-foundation.md) 指定以 Godot Core 为基础库迁移来源。[ADR-0012](adr/0012-stl-boundary.md) 要求自有代码使用引擎容器和字符串，允许必要的语言辅助与线程原语，第三方内部可使用 STL。两项决定与下表候选分别记录。

| ID | 架构决策 | 归属文档 |
| :--- | :--- | :--- |
| **A01** | C++20 核心同时编译为 Native 与 Emscripten WASM，纯本地零云端依赖 | [platform.md](./platform.md) |
| **A02** | 借鉴 Godot 的多语言脚本架构 + 类 GDExtension 纯 C ABI，内置 `daScript` | [scripting.md](./scripting.md) |
| **A03** | 双平面模块化微内核（`Foundation/Kernel` 分离、`ModuleGraph`、`EffectScope`、`ServiceRegistry`） | [kernel.md](./kernel.md) |
| **A04** | 混合实体架构 + Multi-World 隔离（Unity 组件化上层 + 数据导向子系统） | [scene.md](./scene.md) |
| **A05** | Unity 风格脚本模型 + 批量接口 + 四元边界（`Component/Resource/Event/Command`） | [scene.md](./scene.md) · [scripting.md](./scripting.md) |
| **A06** | 统一 `Graphics2D`（UI 与 2D 同源）+ `Viewport/Canvas` + 纯 C++ `RmlUi`（去 FreeType） | [renderer-2d.md](./renderer-2d.md) · [ui.md](./ui.md) |
| **A07** | 参照 Unity SRP / URP 独立实现有序图和相机调度。Nova 保序合批，图执行器控制物理通道，VFX 模拟与输出分离 | [绘制阶段](./renderer-2d.md) · [集成交接](architecture/RUNTIME_INTEGRATION.md) · [特效](./vfx.md) |
| **A08** | 保留 Nova RHI，参照 Filament 整理驱动和材质链路。Slang 统一离线编译，RenderCore 管完整管线，设备管后端对象和退役 | [RHI](./rhi.md) · [离线包](packaging.md) · [原生适配](rfc/0014-native-graphics.md) |
| **A09** | Code-First + Local `AI Probe`（6 原语含 `compileCheck` 与 `RmlUi` DOM 自省） | [ai-probe.md](./ai-probe.md) |
| **A10** | 架构验证（P0-1 至 P0-4 探针 + E01–E05、E07–E09 实验矩阵 + 公平对照组 + ASan/Fuzz） | [roadmap.md](./roadmap.md) |

---

### 2.1 目标环境与能力边界

- **产品验收**按 [ADR-0024](adr/0024-four-platform-delivery.md) 覆盖 **Windows、Android、iOS、Web（WASM + WebGL2）** 四个正式交付与开发验证目标（其中 Web 使用同一份制品在桌面与移动真机浏览器分别验证；Windows、Android、iOS 按各自运行壳与正式导出制品分别验证）。对齐规则与输入后核对权威轨迹，任一平台的结果均不得替代其他平台的触控、字体、图形后端与实际呈现验收；当前各平台实现与工具链缺口见 [ADR-0024](adr/0024-four-platform-delivery.md) 与 [platform.md](platform.md)。
- **能力组合**。Web 动态档须在可执行依赖不变时加载新玩法，并在同一构建上验证中文交互、包体、驻留和启动时间。静态档单列。跨语言、可移除扩展、图形后端与本地 Probe 的判据见[实验矩阵](./roadmap.md)。
- **失败与恢复分别验收**。热更失败能保持原状态、坏包拒载能保留旧内容、设备丢失能重建都是正确性要求。恢复成功只能证明恢复机制有效，不能把原操作记作成功。不同硬件档采用不同算法时记录精度、功能和输出差异。

## 3. 全引擎双平面总览图

图中的箭头表示运行时驱动和数据交换。编译依赖另见 §5，双向交互通过宿主注入的接口或值快照完成。

```mermaid
flowchart TD
    APP["离线运行壳或无头壳"]
    PAL["平台适配"]
    subgraph ControlPlane["控制平面"]
        KERNEL["内核与生命周期"]
        REFL["反射与绑定"]
        ASSET["本地资产与内容包"]
        PROBE["开发档本地 Probe"]
    end
    subgraph ExecutionPlane["执行平面"]
        INPUT["动作与输入队列"]
        SCENE["世界与固定步"]
        SCRIPT["玩法脚本"]
        VFX["二维粒子与特效"]
        UI["界面与布局"]
        R2D["二维绘制"]
        RG["渲染调度"]
        RHI["图形设备"]
    end
    APP --> KERNEL
    PAL --> INPUT
    PAL --> UI
    KERNEL --> SCENE
    KERNEL --> SCRIPT
    REFL --> SCRIPT
    REFL --> UI
    ASSET --> SCENE
    ASSET --> R2D
    PROBE <--> SCENE
    UI --> INPUT
    INPUT --> SCENE
    SCRIPT <--> SCENE
    SCENE --> VFX
    SCENE --> R2D
    VFX --> R2D
    UI --> R2D
    R2D --> RG
    RG --> RHI
```

---

## 4. 子系统职责与技术契约

各模块通过公开接口和值快照协作。跨模块共享的数据与时序见 §4.1，具体编译依赖见 §5。

| 子系统 | 主要职责与边界 |
| --- | --- |
| [微内核与基础库](./kernel.md) | 装配依赖、生命周期、作用域和固定步调度。[基础类型](foundation.md)、[内存归属](memory.md)与[并行调度](job-system.md)分开定义。 |
| [平台抽象层 PAL](./platform.md) | 窗口表面、帧驱动、输入、VFS 与字形注入。宿主头文件仅在适配层可见。 |
| [场景与实体](./scene.md) | 多世界、代际句柄、组件池、层级、回放及 Prefab。结构变更在规定提交点生效。 |
| [脚本与反射](./scripting.md) | ClassDB、类型化绑定、C ABI 与程序加载。逻辑版本和实例状态分离。 |
| [图形 RHI](./rhi.md) | 命令流、资源生存期、上传与同步。Tier 0–3 描述硬件能力，统一离线 Shader 接口。 |
| [绘制阶段](./renderer-2d.md) | 有序 Pass 逐项声明资源读写，由 RHI 统一生成屏障。 |
| [二维渲染](./renderer-2d.md) | Graphics2D 使用 48 B 实例和 20 B 网格顶点，按绘制组保序合批。 |
| [界面系统](./ui.md) | RmlUi 通过绘制、字形、数据与事件接口接入引擎，复用 Graphics2D。 |
| [特效系统](./vfx.md) | SoA 粒子模拟与绘制输出解耦。多视口共享同一份模拟结果。 |
| [输入动作系统](./input.md) | 原始输入按上下文映射为动作与轴，分离界面响应和固定步消费。 |
| [相机与屏幕适配](./camera.md) | 视口、缩放、安全区与坐标变换。命中、投影和绘制共享同一相机样本。 |
| [诊断与剖析](./diagnostics.md) | 统计、内存归因、DebugDraw 与脱敏日志。缺测、零值和估计值分列。 |
| [多语言本地化](./localization.md) | 不可变语言快照、格式化、字体回退、资源变体与 UI 原子切换。 |
| [资产管线](./asset.md) | 离线烘焙、资源标识、异步水合、首次持锁预留预算、侵入式 LRU 回收与游戏包挂载。过期结果不得覆盖当前版本。 |
| [导出与打包发布](./packaging.md) | Profile 依赖、目标派生物、签名清单与发布事务。工具代码不进入游戏运行时。 |
| [AI Probe](./ai-probe.md) | 本地编译检查、步进、检查场景、输入、真实 GPU 截帧与热更六个原语按宿主能力开放（严禁入 Shipping）。 |
| [测试与持续集成](./engineering/TESTING.md) | 工业级 15 项自动化验证与持续集成体系（单元/集成/跨端/内存/图形/基准/压测/长稳/故障注入/兼容/构建/门禁/性能回归/报告/真机验证），拥有回归发现与质量判定权。 |

### 4.1 跨子系统共享不变量与预留边界

**表现扩展**　按 [ADR-0029](adr/0029-presentation.md) 保留领域 17 空位。仅从已提交状态驱动 [Spine、补间、粒子与界面](rfc/0016-presentation.md)。每实例绑定一个时间来源，多个视口和离屏目标只复用结果。表现回调不推进玩法，不改变固定步恢复边界。

[ADR-0025](adr/0025-architecture-consistency.md) 要求每项对外决策有唯一归属。引入第三方或替换模块前，按[评审表](third-party.md)标出对象身份、生命周期、资源管理、调度及退出路径。第三方内部缓存可保留，外部消费者只使用所属模块的契约。

下列约束由相应规格定义细节。

| 维度 | 全引擎统一约束 |
| :--- | :--- |
| **代际句柄与隔离** | World 内部可用局部句柄。越界必须携带完整 64 位 `WorldKey` 和局部代次，跨会话另验 session。异步票据还要核对请求序号与数据版本 |
| **稳定 ID 命名空间** | 资产用 `AssetGUID`，场景与跨会话引用用 `EntityUUID`，字段用 `(TypeGUID, stableFieldId)`。`ActionId`、`LocKey` 各有命名空间。名称及源文案不可作持久主键 |
| **四时钟域分离** | 严格区分 `Monotonic Wall Time`（仅用于耗时和采样）、`Simulation Fixed Tick`（权威玩法）、`Visual Frame Time`（插值/相机/粒子）与 `UI Unscaled Time`（暂停菜单/HUD） |
| **不可变资源与围栏** | Cooked 资产载荷不可变并附带 Schema 版本与内容哈希；旧资源须等所有相关 GPU 围栏完成、快照读者释放后才回收 |
| **结构化事件元组** | World 内按 [Scene §4.1](./scene.md) 的 `(tick, phase, producerOrder, sourceKey, ordinal)` 合并。跨界另验 WorldKey。模拟、可撤销表现和确认后外部副作用分别处理 |
| **诚实错误与缺失语义** | 统一返回结构化错误码与上下文；`Unsupported / Unavailable` 必须与数值 `0` 显式区分，不静默吞错或无声截断 |
| **线程归属与有界队列** | 仅 World/子系统 Owner 线程可写入权威状态，Worker 仅消费只读快照并通过有界队列回传命令；单线程宿主（如单线程 Web 档）保留等价逻辑阶段与预算分片降级 |
| **确定性** | 一般跨端回放逐字段比较，严格档逐步对照规范字节。墙钟、资源到达次序、显示帧与本机 WorldKey 不参与权威判定。使用同一输入轨迹定位首次分歧 |
| **零信任外部输入** | 资产、内容包和译文逐项限制长度、深度、压缩比与权限并做 Fuzz。进程内原生插件拥有宿主权限，只装载审核过的产物。未审查输入在独立受限测试进程运行，凭据及个人信息不得入日志 |

> **相邻能力的边界**　保留四时钟域与 VFX。自研动画系统移出后，固定步、UI、相机和粒子不得依赖动画标记或动画采样器。无障碍与录屏可使用相机减震、输入回放、诊断采样与伪本地化接口。这些接口本身不构成完整的编排、无障碍或录屏系统。

### 4.2 25 个保留领域与 10 个排除系统

七个分组沿用原编号，17 号留空。小游戏宿主与鸿蒙不纳入当前交付范围，Windows、Android、iOS、Web 四平台按 [ADR-0024](adr/0024-four-platform-delivery.md) 纳入正式交付与开发验证，不改变领域计数。详见[范围与扩展边界](architecture/EXTENSIONS.md)。

| 领域分组 | 保留模块与工程领域（合计 25 项） | 权威入口 | 核心职责边界 |
| --- | --- | --- | --- |
| **核心与平台（6）** | 1 Foundation · 2 Memory Management · 3 Job System · 4 Kernel · 5 PAL · 6 Scene & Multi-World | [foundation.md](./foundation.md) · [memory.md](./memory.md) · [job-system.md](./job-system.md) · [kernel.md](./kernel.md) · [platform.md](./platform.md) · [scene.md](./scene.md) | 基础设施只解释值、分配、时钟、任务和世界身份。PAL 报告宿主事实，内核决定何时推进，不读取业务控件或规则。 |
| **图形与二维渲染（5）** | 7 RHI · 8 Shader Pipeline · 9 RenderCore & RenderGraph · 10 Renderer2D / Graphics2D · 11 Camera2D & Screen Adaptation | [rhi.md](./rhi.md) · [renderer-2d.md](./renderer-2d.md) · [camera.md](./camera.md) | 图形模块持有设备对象、视口和绘制顺序，只消费已提交快照。不得通过呈现结果改变权威状态。 |
| **内容与本地化（3）** | 12 Asset Pipeline & Baker · 13 Localization & i18n · 14 Input Action System | [asset.md](./asset.md) · [localization.md](./localization.md) · [input.md](./input.md) | 资产与语言服务管理不可变版本和租约。输入服务路由动作，业务含义由调用方解释。 |
| **界面系统（2）** | 15 UI Core & RmlUi Bridge · 16 UI Window Stack & Interaction | [ui.md](./ui.md) | UI 管理布局、命中、模态和捕获。控件名称、内容及业务绑定归调用方。 |
| **二维特效（1）** | 18 2D VFX System | [vfx.md](./vfx.md) | 特效按已提交事件维护实例和表现资源，重绘或恢复不得重新触发玩法。 |
| **脚本与集成运行时（4）** | 19 Reflection & ClassDB · 20 Scripting & Hot Reload · 21 daScript Runtime & C ABI Extension · 22 Runtime2D & Platform Shells | [scripting.md](./scripting.md) · [platform.md](./platform.md) | 反射提供稳定声明。脚本与 Runtime2D 选择和执行调用方驱动，管理阶段交接和退出，不推断角色、计分或关卡。 |
| **工具链与工程质量（4）** | 23 Diagnostics & Profiling · 24 AI Probe & Local QA CLI · 25 Packaging & Project Builder · 26 Testing & CI | [diagnostics.md](./diagnostics.md) · [ai-probe.md](./ai-probe.md) · [packaging.md](./packaging.md) · [TESTING.md](./engineering/TESTING.md) | 诊断基础接口可以随运行库使用。开发观察、打包器、测试和 CI 不得反向进入纯模拟依赖。 |

**10 个明确排除的系统**（不构建、不预装空实现、不计入当前验收）：`1 音频`、`2 二维物理`、`3 Tilemap 地图`、`4 编辑器`、`5 二维导航`、`6 网络`、`7 游戏 AI`、`8 3D 相关系统`（以上按 [ADR-0015](adr/0015-offline-2d.md) 排除）、 `9 Save System 存档系统`（按 [ADR-0016](adr/0016-drop-save.md) 移出）及 `10 自研动画系统`（按 [ADR-0020](adr/0020-core-scope.md) 移出）。

### 4.3 Diagnostics / AI Probe / Testing & CI / Packaging 四方职责边界

四方保持清晰单向协作与独立边界，禁止互相越界或替代验收（完整矩阵见[扩展边界 §2](architecture/EXTENSIONS.md)与[部署规程](operations/DEPLOYMENT.md)）：

| 模块 | 核心职责 | 链接 / 发行边界 | 严格不负责 |
| --- | --- | --- | --- |
| **Diagnostics**（[diagnostics.md](./diagnostics.md)） | **采集与分析运行数据**（CPU/GPU Trace、分域内存、指标、DebugDraw、脱敏日志） | 基础 API 仅依赖 Foundation；Shipping 编译期剔除 DebugDraw 与重型 Trace | 不驱动玩法步进、不做测试 Pass/Fail 裁决、不打包导出 |
| **AI Probe**（[ai-probe.md](./ai-probe.md)） | **观测、查询与控制运行引擎**（6 原语：编译检查、步进、查询、输入、真实 GPU 截帧、热更） | 仅开发/测试壳与 `tools/qa_cli` 可见；**严禁进入 Shipping 发行包** | 不是测试判定框架或 CI 门禁，不替代底层剖析，不负责导出打包 |
| **Testing & CI**（[TESTING.md](./engineering/TESTING.md)） | **自动验证、判定结果、发现回归、保障质量**（15 项工业级测试与 PR/Nightly/Release 门禁） | 位于 `tests/`、`ci/`、`scripts/`；**永不链接进游戏运行时** | 不编入正式游戏，不替代线上诊断，不绕过 Packaging 拼凑非同源产物 |
| **Packaging**（[packaging.md](./packaging.md)） | **构建、烘焙、打包与导出**（Profile 裁剪、Web 模板与编译、签名、`build-manifest.json`） | 导出器保留在离线工具侧；Runtime 仅含最小包装载接口 | 不替代 Testing & CI 做出发布质量裁决，不把 AI Probe 带入发行物 |

---

## 5. 严格单向编译依赖与工程目录总览

[二维表现装配](rfc/0016-presentation.md)由运行壳选择。Scene 交付已提交状态，私桥将 Spine 和 RmlUi 结果转为引擎绘制数据，Renderer2D 不反向查询场景或供应商对象。离屏目标与主视口共用图依赖、完成通知和设备代次。

### 5.1 编译依赖建议

[二维渲染实施规格](rfc/0013-rendering-architecture.md)沿用下表的单向边界。Runtime2D 抽取已提交快照，Renderer2D 确定相机输出和逻辑画序，Graphics2D 与 Batcher2D 消费有序元素，RenderCore 编译物理通道，RHI 管理提交和设备完成。着色器工具只交付离线数据，后端不解析资产包。具体交接见[运行时集成契约](architecture/RUNTIME_INTEGRATION.md)。

采用“消费者 → 允许依赖的接口”。下表列直接依赖，所有运行库可使用 Foundation。基础库迁入后只服务于 Nova 的值、存储和算法契约，不链接 Godot 对象系统。[第三方 SDK 与桥接](third-party.md)的私有编译参数不向消费者传播。先将小型值类型与实现分开，避免为一个句柄链接整个子系统。

| 消费者 | 允许依赖 | 关键约束 |
| --- | --- | --- |
| Foundation、PAL 接口、Kernel | Foundation 无上层依赖，PAL 接口和 Kernel 仅需 Foundation | Kernel 通过回调调度，控制事件不要求反射库 |
| 共享值类型、Reflection | 句柄、数学值及稳定 ID 放共享头，Reflection 依赖这些值 | Scene 与反射分别使用共享头，注册胶水单独编译 |
| Scene、Asset 核心 | 共享值类型，Asset 按需使用 Kernel 和 PAL 接口。按 [RFC-0012](rfc/0012-p0-lean-playable-web-core.md) 解除 Scene 对 Kernel 的直接依赖 | Scene 不引入脚本、UI 或渲染实现。玩法组件的定义可随插件注册，资产管理不链接 GPU 后端 |
| Scripting | Scene、所需的反射及资产接口 | 语言实现的第三方头只在各自适配层使用 |
| RHI 接口及后端 | RHI 接口只需基础值和 PAL 表面类型，各后端私有依赖对应 SDK | D3D12、Vulkan、Metal 等原生 API 不出后端。RHI 不认识 Scene、Material 或绘制顺序 |
| RenderCore、Renderer2D | RenderCore 用 RHI 接口和 Kernel，Renderer2D 使用 RenderCore | Scene 抽取、GPU 资产上传和 VFX 输出由桥接模块组合，Renderer2D 不反向依赖 UI |
| 输入、相机、诊断 | 输入用 PAL 事件与共享值，相机用 Scene 和视口值，诊断基础接口仅依赖 Foundation | UI 命中由壳装配的路由调用，输入不反向依赖 RmlUi。DebugDraw 收集与绘制分离 |
| 本地化 | 本地化依赖资产接口，按用途选取字段与不可变语言快照 | 业务绑定在 World 侧，纯模拟不引入表现库 |
| UI、Probe、运行壳 | UI 布局桥依赖反射、字体和输入接口，绘制桥使用 Graphics2D。Probe 按能力注入视图 | 由运行壳选择后端，纯模拟壳不链接 GPU 或 RmlUi；Shipping 发行物不链接 Probe |
| Packaging 工具、Testing & CI | 消费公开接口、诊断快照、Probe 控制通道与带摘要的构建制品 | 离线导出器、测试驱动与 CI 脚本永不进入游戏运行时库；质量裁决统一归 Testing & CI |

建议以三个最小链接目标检查边界，并核对公共头、直接依赖和最终符号，避免传递链接掩盖越层引用。

1. 离线工具只链接所需基础库，文件处理不得引入世界、显示服务和脚本实现。
2. 纯模拟壳不链接窗口、渲染、UI 或 Probe。固定输入下核对权威字段与事件顺序。空设备只能说明抽取和编码可调用。
3. 替换图形后端时复用场景与脚本目标。更换项目内容时若还要改通用调度、宿主按钮列表或资源身份规则，按[职责边界](architecture/GAME_BOUNDARY.md)追查泄漏到核心的业务约定。

### 5.2 拟议工程目录结构

```text
GameEngine/
├── CMakeLists.txt
├── CMakePresets.json
├── cmake/
├── third_party/                    # daScript, RmlUi(无FreeType), D3D12MA(Windows), VMA(Android Vulkan), stb
├── engine/
│   ├── foundation/                 # 见 foundation.md 和 memory.md
│   ├── kernel/                     # 见 kernel.md 和 job-system.md
│   ├── platform/                   # 见 platform.md
│   ├── reflection/                 # 见 scripting.md
│   ├── scene/                      # 见 scene.md
│   ├── scripting/                  # 见 scripting.md
│   ├── extension/                  # 见 scripting.md
│   ├── bridges/                    # 跨模块轻量适配桥
│   ├── modules/
│   │   └── dascript/               # 见 scripting.md
│   ├── rendering/
│   │   ├── rhi/                    # 见 rhi.md (public/, core/, backends/)
│   │   ├── shader/                 # 见 rhi.md (离线反射与管线缓存)
│   │   ├── core/                   # RenderWorld, Viewport, Canvas, RenderTarget, IRenderPass, RenderPipeline
│   │   └── renderer_2d/            # 见 renderer-2d.md
│   ├── runtime_2d/                 # 离线二维一体化装配运行时（含外部 PNG 解码与测试）
│   ├── ui/                         # 见 ui.md (含 window_stack/)
│   ├── vfx/                        # 见 vfx.md
│   ├── input/                      # 见 input.md
│   ├── camera/                     # 见 camera.md
│   ├── diagnostics/                # 见 diagnostics.md
│   ├── localization/               # 见 localization.md
│   ├── asset/                      # 见 asset.md
│   ├── packaging/                  # 见 packaging.md (仅工具侧离线导出，不链接进游戏 Runtime)
│   └── ai_probe/                   # 见 ai-probe.md (仅开发/测试档，严禁入 Shipping)
├── ci/                             # 本地隔离构建、CTest 发现核验与性能回归门禁
├── scripts/                        # 文档/STL/看板与门禁自检脚本
├── templates/                      # 跨平台游戏导出模板（Web、Windows、Android、iOS）
├── shells/                         # Windows(windows_dx12/)、Android、iOS、Web 平台运行壳与无头壳（重建/新增进度见 ADR-0024、ADR-0026）
├── tools/                          # 宿主机离线工具：shader_compiler/, binding_generator/, asset_baker/, project_builder/, qa_cli/
├── tests/                          # 引擎与工具测试、回归检查及其输入
└── docs/                           # 架构、模块契约、ADR/RFC、测试与部署规范
```
