# NovaEngine 总体架构总纲（Architecture）

按 [ADR-0030](adr/0030-pre-release-iteration.md)，首次正式发布前允许破坏式迭代。变更契约时同步更改生产端、消费者和测试，从源重建整套交付物。无需读取、迁移或回退前代制品。同代热换、失败恢复、平台分档及其验收继续执行。

**研发入口**　[库式引擎基线](adr/0033-engine-library.md)与 [LIB 交接](../specs/010-library/plan.md) 保留原有范围。游戏团队与 Agent 的新工作从 [SPEC-011](../specs/011-refactor/plan.md) 进入。下文为目标架构。[现有能力对照](../specs/011-refactor/research.md)和[正式交付状态](engineering/PRODUCTION_READINESS.md)分别记录当前实现与平台验收。

NovaEngine 是用于长期开发、跨平台交付商业二维游戏的 C++ 引擎库。游戏选择能力、决定何时更新、持有业务数据。引擎处理资源、对象、输入与绘制等共性工作。外部 Agent 与开发者使用同一份工程、公开 API 和证据。没有统一编辑器也能完成编写、运行、定位、改动和验证。

**资源与开发工具**　[ADR-0036](adr/0036-data-assets.md) 确定普通数据资产修改后免构建预览，[ADR-0037](adr/0037-structured-assets.md) 规定严格 JSON、有序树和稳定定位。按 [ADR-0035](adr/0035-agent-native.md) 让人和外部 Agent 通过同一套声明、来源查询和独立结果验证完成[局部修改](architecture/agent-native.md)。

## 1. 引擎定位与六项设计原则

按 [ADR-0020](adr/0020-core-scope.md) 与 [ADR-0024](adr/0024-four-platform-delivery.md)（取代 [ADR-0021](adr/0021-drop-native-windows.md)），现阶段集中开发离线二维核心，**Windows、Android、iOS、Web（WASM + WebGL2）均为正式游戏交付与开发验证目标**（Web 制品在桌面与移动浏览器分测，Windows 同时承担宿主机离线工具链运行）。小游戏平台、鸿蒙与领域 17 自研动画不纳入当前范围。开发者可以从命令行创建项目、检查、运行、调试、验证和导出。游戏首次启动、游玩和重开不依赖外部服务。ADR-0024 记录决策时的实现快照。当时的制品与实测见 [R32 历史交接](../reports/r32-status.md)。新架构先按 [LBPORT](architecture/target/language.md) 试验托管执行，再按 [LBSHIP](architecture/target/platforms.md) 逐端交付正式宿主。

25 个保留领域、四方工程职责、10 个排除系统及平台边界见[范围与扩展边界](architecture/EXTENSIONS.md)。当前构建和验收不要求排除系统，也不为其预装空实现。

### 设计约束

1. **装配与运行分离。** 项目选择模块。装配阶段解析依赖、注册类型和准备实例，帧内直接调用确定的入口。
2. **显式所有权。** 游戏可使用多个 World、直接批量调用，或混合使用。模块通过可失效的句柄、批次和只读视图交换结果。
3. **复用二维绘制。** UI、精灵、文本与粒子共用 Graphics2D。界面命中与渲染使用同一份视口和布局快照。
4. **保持图形接口独立。** RenderCore 提供资源声明、视口和绘制阶段。二维变换、剔除、排序和合批由 Renderer2D 管理。
5. **语言可替换。** C++ 独立运行。C# 首接 CoreCLR，语言适配层负责托管边界，具体逻辑更新交给语言和游戏。
6. **让开发结果可查证。** 同一声明生成 SDK 与可查询说明。真实实例的操作有回执，画面能追到候选对象和来源。缺失证据保留为未知。

---

## 2. 架构决策与原候选编号（A01–A10）

**已定的工程边界。** [ADR-0013](adr/0013-godot-foundation.md) 指定以 Godot Core 为基础库迁移来源。[ADR-0012](adr/0012-stl-boundary.md) 要求自有代码使用引擎容器和字符串，允许必要的语言辅助与线程原语，第三方内部可使用 STL。两项决定与下表候选分别记录。

| ID | 架构决策 | 归属文档 |
| :--- | :--- | :--- |
| **A01** | C++20 核心同时编译为 Native 与 Emscripten WASM，纯本地零云端依赖 | [platform.md](./platform.md) |
| **A02** | [ADR-0033](adr/0033-engine-library.md) 取代原语言候选。C# 先接 CoreCLR，原生程序可不带语言运行时 | [语言接入](architecture/target/language.md) |
| **A03** | 精简 Runtime Core，资源、输入、渲染服务按需组合，构建期决定可用模块 | [装配](architecture/target/modules.md) |
| **A04** | C# 场景与原生 World 可各自选用。每份状态有唯一维护者，批次可直接提交 | [场景](architecture/target/scene.md) |
| **A05** | 公开类型显式声明，绑定与批量接口共用语义。业务对象模型由游戏决定 | [公开元数据](architecture/target/metadata.md) |
| **A06** | UI 与 2D 共用 Graphics2D。保留 RmlUi 适配基线，按[表现契约](../specs/011-refactor/contracts/presentation.md)比较替代方案 | [renderer-2d.md](./renderer-2d.md) · [ui.md](./ui.md) |
| **A07** | 参照 Unity SRP / URP 独立实现有序图和相机调度。Nova 保序合批，图执行器控制物理通道，VFX 模拟与输出分离 | [绘制阶段](./renderer-2d.md) · [集成交接](architecture/RUNTIME_INTEGRATION.md) · [特效](./vfx.md) |
| **A08** | 保留 Nova RHI，参照 Filament 整理驱动和材质链路。Slang 统一离线编译，RenderCore 管完整管线，设备管后端对象和退役 | [RHI](./rhi.md) · [离线包](packaging.md) · [原生适配](rfc/0014-native-graphics.md) |
| **A09** | 工程与 API 查询、开发会话操作和画面溯源。外部 Agent 使用同一套工具 | [开发会话](architecture/target/devtools.md) |
| **A10** | [LIB](../specs/010-library/spec.md) 和 [REF](../specs/011-refactor/spec.md) 分别验收，沿用 E10–E14。P0 与原 E 系列保留历史对照，安全和性能继续复核 | [roadmap.md](./roadmap.md) |

---

### 2.1 目标环境与能力边界

- **产品验收**按 [ADR-0024](adr/0024-four-platform-delivery.md) 覆盖 **Windows、Android、iOS、Web（WASM + WebGL2）** 四个正式交付与开发验证目标（其中 Web 使用同一份制品在桌面与移动真机浏览器分别验证；Windows、Android、iOS 按各自运行壳与正式导出制品分别验证）。对齐测试场景后核对公开行为与各端实际输出，任一平台的结果均不得替代其他平台的触控、字体、图形后端与实际呈现验收；平台契约见 [platform.md](platform.md)，同版复核按[验收矩阵](engineering/RENDERING_ACCEPTANCE.md)执行。
- **语言和平台**共用公开行为用例，C++ 和 C# 分列。各目标验证真实执行、输入、资源、首帧与生命周期。四端分别验证同一宿主只更换业务模块，完整重启后生效。按[冷启动契约](../specs/011-refactor/contracts/updates.md)分列技术可行性和渠道条件。旧实验保留条件与结果，见[验证矩阵](roadmap.md)。
- **失败与恢复分别验收**。热更失败能保持原状态、坏包拒载能保留旧内容、设备丢失能重建都是正确性要求。恢复成功只能证明恢复机制有效，不能把原操作记作成功。不同硬件档采用不同算法时记录精度、功能和输出差异。

## 3. 引擎、游戏与工具链

图中的箭头表示调用或交付方向。编译依赖另见 §5。Host 可由项目提供，默认壳采用同一公开契约。

```mermaid
flowchart TB
  A["开发者与外部 Agent"] --> P["开放工程 · 游戏代码与源资源"]
  A --> T["CLI / 独立专业工具"]
  T --> P
  P -->|"编译代码与发行内容"| B["Builder · 编译、校验与按需优化"]
  P -->|"普通资产直接重载"| FQ["开发宿主 · 读取文件"]
  FQ --> Q["共用数据定义、校验、解析、实例化"]
  D -->|"包中内容"| Q
  Q --> G
  B --> D["目标代码与 SDK / 目录与内容包"]
  D --> H["平台 Host / 嵌入宿主"]
  H -->|"帧机会与生命周期"| R["Runtime Core"]
  H -->|"调用应用入口"| G["Game Application · 游戏状态与更新顺序"]
  G --> CS["可选 C# 场景框架"]
  CS --> L["C++ API / C# SDK 与适配器"]
  G -->|"直接调用"| L
  L --> R
  L --> W["可选 World · Entity · Component"]
  L -->|"直接与批量"| M["专业模块 · 2D / UI / 表现"]
  W -->|"通过适配层"| M
  R -->|"管理已选服务"| S["Resources / Input / Rendering"]
  M --> S
  S --> F["Foundation / 平台接口 / 设备"]
  T -.->|"仅开发包"| V["DevSession · 操作、观察、追溯"]
  V -.-> R
```

一次帧机会通常经过 `Host → BeginFrame → 完成回调 → Game.Frame → EndFrame`。以更换预览武器为例，应用可以让战斗保持静止，更新预览 World，另用批量接口绘制弹幕。两处绘制共享本帧的资源版本。开发者能追到武器图片和放置它的实例。退出、失败和暂停的确切路径见下表。

| 开发时的问题 | 详细设计 | 首个可判定结果 |
| --- | --- | --- |
| 谁开帧，失败后谁收尾 | [Runtime 与应用](architecture/target/runtime.md) | 原生无头程序能启动、开帧、清理、退出 |
| 如何少带依赖或扩展原生能力 | [模块组合](architecture/target/modules.md) | 无窗口工具与独立扩展可分开构建 |
| 哪些数据归游戏，哪些归场景 | [World 和直接提交](architecture/target/scene.md) | 双世界、一份预览、多次绘制，不发生隐式推进 |
| 哪些信息要公开 | [类型与 SDK](architecture/target/metadata.md) | 字段约束在代码、资源与工具中一致 |
| C# 如何调用，如何替换 | [语言适配](architecture/target/language.md) | 原生与托管批量操作可分别验证 |
| 资源怎样生成、改名和复制 | [源身份与烘焙](architecture/target/assets.md) | 冷构建后引用仍指向同一身份 |
| 怎样加载、切版和回收 | [运行期资源](architecture/target/delivery.md) | 新版本失败时旧版本仍可实际绘制 |
| 工程如何导出与增量验证 | [Project Builder](architecture/target/project.md) | 区分代码、目录、部署与实际使用 |
| Agent 怎样确认和定位 | [开发会话](architecture/target/devtools.md) | 输入、截帧和来源查询指向同一实例 |
| 哪些结果能证明可交付 | [平台矩阵](architecture/target/platforms.md) | Native 和 Web 分列制品、实机与成本 |

**场景与业务更新**　[ADR-0034](adr/0034-csharp-game-api.md) 确定引擎交付可选的 C# 场景框架，首期只更新已知契约内的业务实现。默认行为与销毁时序见 [RFC-0021](rfc/0021-csharp-game-api.md)，接口拼写随 SDK 验证。

| 设计问题 | 由谁负责 | 不可破坏的行为 |
| --- | --- | --- |
| 什么决定对象是否存活 | 选用 C# 框架时由托管场景持有身份、组件、Transform 和卸载归属。原生消费者可直接使用原生 World | 漏画一帧不销毁业务对象。只提交画批时不强制生成 Entity |
| 何处描述对象 | 资产保存定义及放置覆盖，Scene 实例管理装入归属，Prefab 复用创建逻辑 | 换父不改变归属。两次放置保留独立的组件与内部引用 |
| 如何让人和工具共用同一数据 | 显式声明派生 Schema、可查目录与绑定。字段显示名、可读序列化名和稳定号分别处理 | 身份不依赖下标。只改右侧实例时不得写入模板 |
| 谁判断一次交互是否成功 | 引擎记录命中、来源与可见贡献，游戏提供独立业务结果 | 画面不能证明已经领奖。发行物剔除开发通道 |

## 4. 子系统职责与技术契约

各模块通过公开接口和值快照协作。跨模块共享的数据与时序见 §4.1，具体编译依赖见 §5。

| 子系统 | 主要职责与边界 |
| --- | --- |
| [微内核与基础库](./kernel.md) | 装配依赖、生命周期、作用域和帧边界。[基础类型](foundation.md)、[内存归属](memory.md)与[并行调度](job-system.md)分开定义。 |
| [平台抽象层 PAL](./platform.md) | 窗口表面、帧驱动、输入、VFS 与字形注入。宿主头文件仅在适配层可见。 |
| [场景与实体](./scene.md) | 多世界、代际句柄、组件池、层级和 Prefab。结构变更在规定提交点生效。 |
| [脚本与反射](./scripting.md) | 显式公开声明、类型化绑定、批量调用与程序接入。逻辑更新由语言层和项目执行。 |
| [图形 RHI](./rhi.md) | 命令流、资源生存期、上传与同步。Tier 0–3 描述硬件能力，统一离线 Shader 接口。 |
| [绘制阶段](./renderer-2d.md) | 有序 Pass 逐项声明资源读写，由 RHI 统一生成屏障。 |
| [二维渲染](./renderer-2d.md) | Graphics2D 使用 48 B 实例和 20 B 网格顶点，按绘制组保序合批。 |
| [界面系统](./ui.md) | 引擎定义布局、输入和可观察结果，保留 RmlUi 作为首个对照适配器。 |
| [特效系统](./vfx.md) | SoA 粒子模拟与绘制输出解耦。多视口共享同一份模拟结果。 |
| [输入动作系统](./input.md) | 原始输入按上下文映射为动作与轴，按应用路由交给 UI 或游戏。 |
| [相机与屏幕适配](./camera.md) | 视口、缩放、安全区与坐标变换。命中、投影和绘制共享同一相机样本。 |
| [诊断与剖析](./diagnostics.md) | 统计、内存归因、DebugDraw 与脱敏日志。缺测、零值和估计值分列。 |
| [多语言本地化](./localization.md) | 不可变语言快照、格式化、字体回退、资源变体与 UI 原子切换。 |
| [资产管线](./asset.md) | 离线烘焙、资源标识、异步水合、首次持锁预留预算、侵入式 LRU 回收与游戏包挂载。过期结果不得覆盖当前版本。 |
| [导出与打包发布](./packaging.md) | Profile 依赖、目标派生物、签名清单与发布事务。工具代码不进入游戏运行时。 |
| [AI Probe](./ai-probe.md) | [真实开发会话](architecture/target/devtools.md)提供应用帧单步、查询、输入、截帧及来源追踪。控制端严禁进入 Shipping。 |
| [测试与持续集成](./engineering/TESTING.md) | 工业级 15 项自动化验证与持续集成体系（单元/集成/跨端/内存/图形/基准/压测/长稳/故障注入/兼容/构建/门禁/性能回归/报告/真机验证），拥有回归发现与质量判定权。 |

### 4.1 跨子系统共享不变量与预留边界

**表现扩展**　按 [ADR-0029](adr/0029-presentation.md) 保留领域 17 空位。仅从已提交状态驱动 [Spine、补间、粒子与界面](rfc/0016-presentation.md)。每实例绑定一个时间来源，多个视口和离屏目标只复用结果。表现回调不推进玩法，不代办游戏状态恢复。

[ADR-0025](adr/0025-architecture-consistency.md) 要求每项对外决策有唯一归属。引入第三方或替换模块前，按[评审表](third-party.md)标出对象身份、生命周期、资源管理、调度及退出路径。第三方内部缓存可保留，外部消费者只使用所属模块的契约。

下列约束由相应规格定义细节。

| 维度 | 全引擎统一约束 |
| :--- | :--- |
| **代际句柄与隔离** | World 内部可用局部句柄。越界必须核验 Runtime 身份与代次、World 槽与代次以及对象代次，跨会话另验 session。异步票据还要核对请求序号与数据版本 |
| **稳定 ID 命名空间** | 资产用 `AssetGuid`，节点和子资源以所属资产及 `LocalId` 定位，字段用 `(TypeGUID, stableFieldId)`。`ActionId`、`LocKey` 各有命名空间。名称及源文案不可作持久主键 |
| **时间归属** | Host 提供时间样本和帧机会，游戏决定业务推进次数、各 World 和表现增量。UI 可独立更新。帧号仅供定位，恢复时重设计时基线 |
| **不可变资源与围栏** | Cooked 资产载荷不可变并附带 Schema 版本与内容哈希；旧资源须等所有相关 GPU 围栏完成、快照读者释放后才回收 |
| **输入和完成结果** | 成功开帧冻结输入与完成截点。应用选择路由和后续模拟消费。取消与完成只结算一次，迟到回调不得写入新实例 |
| **诚实错误与缺失语义** | 统一返回结构化错误码与上下文；`Unsupported / Unavailable` 必须与数值 `0` 显式区分，不静默吞错或无声截断 |
| **线程归属与有界队列** | 仅 World/子系统 Owner 线程可写入权威状态，Worker 仅消费只读快照并通过有界队列回传命令；单线程宿主（如单线程 Web 档）保留等价逻辑阶段与预算分片降级 |
| **失败边界** | 成功开帧必收尾一次。引擎保证技术候选隔离、句柄与提交有效，报告已生效范围。游戏自管逻辑恢复、确定性和回放 |
| **零信任外部输入** | 资产、内容包和译文逐项限制长度、深度、压缩比与权限并做 Fuzz。进程内原生插件拥有宿主权限，只装载审核过的产物。未审查输入在独立受限测试进程运行，凭据及个人信息不得入日志 |

> **跨模块核对**　[公共契约](../specs/010-library/contracts/README.md) 约束启动、版本、提交与诊断，[数据模型](../specs/010-library/data-model.md) 区分源身份、运行句柄和观察记录。画面和 UI 保持单一推进来源，多次绘制复用结果。重新显示不触发游戏行为。

### 4.2 25 个保留领域与 10 个排除系统

七个分组沿用原编号，17 号留空。小游戏宿主与鸿蒙不纳入当前交付范围，Windows、Android、iOS、Web 四平台按 [ADR-0024](adr/0024-four-platform-delivery.md) 纳入正式交付与开发验证，不改变领域计数。详见[范围与扩展边界](architecture/EXTENSIONS.md)。

| 领域分组 | 保留模块与工程领域（合计 25 项） | 权威入口 | 核心职责边界 |
| --- | --- | --- | --- |
| **核心与平台（6）** | 1 Foundation · 2 Memory Management · 3 Job System · 4 Kernel · 5 PAL · 6 Scene & Multi-World | [foundation.md](./foundation.md) · [memory.md](./memory.md) · [job-system.md](./job-system.md) · [kernel.md](./kernel.md) · [platform.md](./platform.md) · [scene.md](./scene.md) | 基础设施只解释值、分配、时钟、任务和世界身份。PAL 报告宿主事实，游戏决定何时推进，不读取业务控件或规则。 |
| **图形与二维渲染（5）** | 7 RHI · 8 Shader Pipeline · 9 RenderCore & RenderGraph · 10 Renderer2D / Graphics2D · 11 Camera2D & Screen Adaptation | [rhi.md](./rhi.md) · [renderer-2d.md](./renderer-2d.md) · [camera.md](./camera.md) | 图形模块持有设备对象、视口和绘制顺序，只消费已提交快照。不得通过呈现结果改变权威状态。 |
| **内容与本地化（3）** | 12 Asset Pipeline & Baker · 13 Localization & i18n · 14 Input Action System | [asset.md](./asset.md) · [localization.md](./localization.md) · [input.md](./input.md) | 资产与语言服务管理不可变版本和租约。输入服务路由动作，业务含义由调用方解释。 |
| **界面系统（2）** | 15 UI Core & RmlUi Bridge · 16 UI Window Stack & Interaction | [ui.md](./ui.md) | UI 管理布局、命中、模态和捕获。控件名称、内容及业务绑定归调用方。 |
| **二维特效（1）** | 18 2D VFX System | [vfx.md](./vfx.md) | 特效按已提交事件维护实例和表现资源，重绘或恢复不得重新触发玩法。 |
| **公开类型与应用接入（4）** | 19 公开类型与生成 · 20 语言适配和更新基础 · 21 C# SDK 与原生边界 · 22 Runtime 与 Host | [类型](architecture/target/metadata.md) · [语言](architecture/target/language.md) · [帧](architecture/target/runtime.md) | 类型声明限制公开面，适配器持有语言实现。Host 协调帧，游戏拥有业务规则。旧领域号只用于追溯。 |
| **工具链与工程质量（4）** | 23 Diagnostics & Profiling · 24 AI Probe & Local QA CLI · 25 Packaging & Project Builder · 26 Testing & CI | [diagnostics.md](./diagnostics.md) · [ai-probe.md](./ai-probe.md) · [packaging.md](./packaging.md) · [TESTING.md](./engineering/TESTING.md) | 诊断基础接口可以随运行库使用。开发观察、打包器、测试和 CI 不得反向进入纯模拟依赖。 |

**10 个明确排除的系统**（不构建、不预装空实现、不计入当前验收）：`1 音频`、`2 二维物理`、`3 Tilemap 地图`、`4 编辑器`、`5 二维导航`、`6 网络`、`7 游戏 AI`、`8 3D 相关系统`（以上按 [ADR-0015](adr/0015-offline-2d.md) 排除）、 `9 Save System 存档系统`（按 [ADR-0016](adr/0016-drop-save.md) 移出）及 `10 自研动画系统`（按 [ADR-0020](adr/0020-core-scope.md) 移出）。

### 4.3 Diagnostics / AI Probe / Testing & CI / Packaging 四方职责边界

四方保持清晰单向协作与独立边界，禁止互相越界或替代验收（完整矩阵见[扩展边界 §2](architecture/EXTENSIONS.md)与[部署规程](operations/DEPLOYMENT.md)）：

| 模块 | 核心职责 | 链接 / 发行边界 | 严格不负责 |
| --- | --- | --- | --- |
| **Diagnostics**（[diagnostics.md](./diagnostics.md)） | **采集与分析运行数据**（CPU/GPU Trace、分域内存、指标、DebugDraw、脱敏日志） | 基础 API 仅依赖 Foundation；Shipping 编译期剔除 DebugDraw 与重型 Trace | 不驱动玩法步进、不做测试 Pass/Fail 裁决、不打包导出 |
| **AI Probe**（[开发会话](architecture/target/devtools.md)） | 在真实实例中查询、输入、应用帧单步、截帧与追溯。编译检查走工具链 | 仅开发或测试目标可用，发行物剔除控制端和来源映射 | 不解释业务胜负，不替代测试判定或构建发布 |
| **Testing & CI**（[TESTING.md](./engineering/TESTING.md)） | **自动验证、判定结果、发现回归、保障质量**（15 项工业级测试与 PR/Nightly/Release 门禁） | 位于 `tests/`、`ci/`、`scripts/`；**永不链接进游戏运行时** | 不编入正式游戏，不替代线上诊断，不绕过 Packaging 拼凑非同源产物 |
| **Packaging**（[packaging.md](./packaging.md)） | **构建、烘焙、打包与导出**（Profile 裁剪、Web 模板与编译、签名、`build-manifest.json`） | 导出器保留在离线工具侧；Runtime 仅含最小包装载接口 | 不替代 Testing & CI 做出发布质量裁决，不把 AI Probe 带入发行物 |

---

## 5. 严格单向编译依赖与工程目录总览

[二维表现装配](rfc/0016-presentation.md)由运行壳选择。Scene 交付已提交状态，私桥将 Spine 和 RmlUi 结果转为引擎绘制数据，Renderer2D 不反向查询场景或供应商对象。离屏目标与主视口共用图依赖、完成通知和设备代次。

### 5.1 编译依赖建议

[组合根](architecture/target/modules.md)位于项目或默认宿主，依赖应用入口、Runtime 接口和项目选定的模块。Runtime Core 只认识生命周期接口、基础值与服务契约。具体服务与跨模块桥在外层注入。开发会话通过开发适配器观察授权视图，构建工具从声明生成目标代码，二者都不构成核心链接依赖。

[二维渲染实施规格](rfc/0013-rendering-architecture.md)沿用下表的单向边界。场景适配层抽取已提交快照，Renderer2D 确定相机输出和逻辑画序，Graphics2D 与 Batcher2D 消费有序元素，RenderCore 编译物理通道，RHI 管理提交和设备完成。着色器工具只交付离线数据，后端不解析资产包。具体交接见[运行时集成契约](architecture/RUNTIME_INTEGRATION.md)。

采用“消费者 → 允许依赖的接口”。下表列直接依赖，所有运行库可使用 Foundation。基础库迁入后只服务于 Nova 的值、存储和算法契约，不链接 Godot 对象系统。[第三方 SDK 与桥接](third-party.md)的私有编译参数不向消费者传播。先将小型值类型与实现分开，避免为一个句柄链接整个子系统。

| 消费者 | 允许依赖 | 关键约束 |
| --- | --- | --- |
| Foundation、PAL 接口、Kernel | Foundation 无上层依赖，PAL 接口和 Kernel 仅需 Foundation | Kernel 通过回调调度，控制事件不要求反射库 |
| 共享值类型、Reflection | 句柄、数学值及稳定 ID 放共享头，Reflection 依赖这些值 | Scene 与反射分别使用共享头，注册胶水单独编译 |
| Scene、Asset 核心 | 共享值类型，Asset 按需使用 Kernel 和 PAL 接口。按 [RFC-0012](rfc/0012-p0-lean-playable-web-core.md) 解除 Scene 对 Kernel 的直接依赖 | Scene 不引入脚本、UI 或渲染实现。玩法组件的定义可随插件注册，资产管理不链接 GPU 后端 |
| 语言适配器与生成的 SDK | 已选择模块的公开接口、传输类型和应用入口 | C# 运行时私有依赖封装在适配器中，核心、Scene 和专业模块均能脱离 VM 构建 |
| RHI 接口及后端 | RHI 接口只需基础值和 PAL 表面类型，各后端私有依赖对应 SDK | D3D12、Vulkan、Metal 等原生 API 不出后端。RHI 不认识 Scene、Material 或绘制顺序 |
| RenderCore、Renderer2D | RenderCore 用 RHI 接口和 Kernel，Renderer2D 使用 RenderCore | Scene 抽取、GPU 资产上传和 VFX 输出由桥接模块组合，Renderer2D 不反向依赖 UI |
| 输入、相机、诊断 | 输入用 PAL 事件与共享值，相机用 Scene 和视口值，诊断基础接口仅依赖 Foundation | UI 命中由壳装配的路由调用，输入不反向依赖 RmlUi。DebugDraw 收集与绘制分离 |
| 本地化 | 本地化依赖资产接口，按用途选取字段与不可变语言快照 | 业务绑定在 World 侧，纯模拟不引入表现库 |
| UI、Probe、运行壳 | UI 布局桥依赖反射、字体和输入接口，绘制桥使用 Graphics2D。Probe 按能力注入视图 | 由运行壳选择后端，纯模拟壳不链接 GPU 或 RmlUi；Shipping 发行物不链接 Probe |
| Packaging 工具、Testing & CI | 消费公开接口、诊断快照、Probe 控制通道与带摘要的构建制品 | 离线导出器、测试驱动与 CI 脚本永不进入游戏运行时库；质量裁决统一归 Testing & CI |

建议以三个最小链接目标检查边界，并核对公共头、直接依赖和最终符号，避免传递链接掩盖越层引用。

1. 离线工具只链接所需基础库，文件处理不得引入世界、显示服务和脚本实现。
2. 原生无头应用不链接窗口、渲染、UI、语言运行时或 Probe。核对帧配对、输入、取消和资源寿命。空设备只能证明抽取和编码可调用。
3. 替换图形后端时复用场景与脚本目标。更换项目内容时若还要改通用调度、宿主按钮列表或资源身份规则，按[职责边界](architecture/GAME_BOUNDARY.md)追查泄漏到核心的业务约定。

### 5.2 拟议工程目录结构

此图表示职责归属，实际基线与拟新增路径见[开发分工](../specs/coverage.md)。跨模块装配不要求同名物理目录。

```text
GameEngine/
├── CMakeLists.txt
├── CMakePresets.json
├── cmake/
├── third_party/                    # 按目标选择，私有依赖不外泄至 SDK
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
│   │   └── coreclr/                # 首个语言适配器，具体目录待实施确认
│   ├── rendering/
│   │   ├── rhi/                    # 见 rhi.md (public/, core/, backends/)
│   │   ├── shader/                 # 见 rhi.md (离线反射与管线缓存)
│   │   ├── core/                   # RenderWorld, Viewport, Canvas, RenderTarget, IRenderPass, RenderPipeline
│   │   └── renderer_2d/            # 见 renderer-2d.md
│   ├── library/                    # 目标独立库入口，首包拟新增 public/、src/
│   ├── runtime_2d/                 # 旧装配迁移入口，目标按能力拆出 Host 与 Runtime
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
├── shells/                         # windows_dx12/、android/、ios/、web/、headless/
├── tools/                          # 宿主机离线工具：shader_compiler/, binding_generator/, asset_baker/, project_builder/, qa_cli/
├── tests/                          # 引擎与工具测试、回归检查及其输入
└── docs/                           # 架构、模块契约、ADR/RFC、测试与部署规范
```
