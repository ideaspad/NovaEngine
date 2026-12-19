# 二维渲染架构整改分包与交接

**2026-12-17 一次定稿。** G00 文档和 G01 六项接口契约均已交付。下表把同一版架构按代码归属分包，W0–W4 只标识既有父包的依赖顺序。所有模块均使用本版规格，无需重新组织 G01 或另写方案。当时 G02–G16、N00–N04 均未开始代码实施。实际写权由台账登记，本表不授予代码写权，也不代替验证记录。

**R32（2026-12-18）**　基线 `7a737b2` 已包含 G02–G16 与 N00–N03 的实施成果。G16、WP-14 的既有回归和三端原生开发包各有适用版本。N04 仍需按最终源码、同一资源、种子与轨迹复核。Windows 本机负责可执行的 Windows、Android 和 Web 验证，用户在 Mac 验收 iOS 原生与 Safari。进展见[当前状态](../reports/r32-status.md)、[R32 任务台账](r32-work.md)和 [25 领域复核](../reports/r32-domains.md)。

[渲染设计](../docs/rfc/0013-rendering-architecture.md) · [原生后端设计](../docs/rfc/0014-native-graphics.md) · [任务索引](../docs/TASKS.md) · [父包与原始写集](../docs/rfc/0012-p0-lean-playable-web-core.md) · [验收矩阵](../docs/engineering/RENDERING_ACCEPTANCE.md) · [交付总表](../docs/engineering/PRODUCTION_READINESS.md) · [协作规程](../docs/engineering/COLLABORATION.md)

**预发布迭代。** 按 [ADR-0030](../docs/adr/0030-pre-release-iteration.md)，以下 G/N 编号与平台载荷记录保留为该轮基线。下一代按[二维表现方案](presentation-plan.md)使用[同一容器格式](../docs/architecture/SHADER_PACKAGE.md)，每个目标从源重建图形与可选 Compute 用途。格式、槽号、操作码与 ABI 可直接修改。读写端、调用方、模板及测试代理同代重编，拒绝混装。无需双读、格式迁移或旧包正向回归。设备能力分档、同代替换失败与设备恢复仍按实际平台复验。

## 接单速查

**先在 [R32 台账](r32-work.md)和[原派工台账](rendering-work.md)按编号核对输入与锁。** 本文 §2–4 规定接口与写入上限。台账登记实际写者、文件与状态。[验收矩阵 §1.2](../docs/engineering/RENDERING_ACCEPTANCE.md)逐行规定失败条件。父包命令、Gate A 和最终回归按 [RFC-0012 §4–5](../docs/rfc/0012-p0-lean-playable-web-core.md)执行。已归档的 C 组只读。开发者不必从历史 Evidence 或聊天记录推断设计。

| 领取项 | 开工前直接定位 | 必须交接的边界 |
|---|---|---|
| G02–G04 | [RHI §2.4、§5.5、§7.3](../docs/rhi.md)、[流内屏障](../docs/rfc/0013-rendering-architecture.md) | 设备入口、命令及屏障表、各解释端、同段反例 |
| G05、G11 | [资产](../docs/asset.md)、[UI](../docs/ui.md)、[集成契约](../docs/architecture/RUNTIME_INTEGRATION.md) | 资产与字形所有者、失效事件、借用和回收。禁止将设备依赖接入资产核心 |
| G06、G07、G12 | [Shader 包格式与对照输入](../docs/architecture/SHADER_PACKAGE.md)、[导出 §5](../docs/packaging.md)、[兼容表](../docs/engineering/COMPATIBILITY.md) | 一个工具产物，由读取端和实际宿主共同消费。字段和散列以包规格为准 |
| G08–G10 | [图与编批](../docs/renderer-2d.md)、[特效](../docs/vfx.md)、[集成契约](../docs/architecture/RUNTIME_INTEGRATION.md) | 整帧预检、物理通道、顺序、资源范围、失败前缀与对照帧 |
| G13–G15 | [运行时](../docs/runtime-2d.md)、[集成契约](../docs/architecture/RUNTIME_INTEGRATION.md)、[平台](../docs/platform.md) | 脚本真值头、同代快照、异步票据、唯一呈现者及首绘放行 |
| G16、N00–N04 | [原生档与工具链](../docs/rfc/0014-native-graphics.md)、[验收 §3–5](../docs/engineering/RENDERING_ACCEPTANCE.md) | 制品、签发、实际设备、恢复、错配拒绝和同版复核 |

## 1. 计划边界与基线

本表是现有工作包内的派工明细。G 编号用于跨模块交接，对应行只有一个主责。N 编号标识四平台原生补齐工作，须按 [ADR-0024](../docs/adr/0024-four-platform-delivery.md) 另登记原生实施范围。均不加入历史 TASK 或 work.md 统计。沿用 25 个领域、原 45 个工作包和 461 个执行子项。RFC-0012 的 15 个 WP 仍按原顺序验收。此处只细分图形相关部分，各父包剩余工作、全部失败回归和正式命令继续有效。

| 需求与原验收 | 主责与复用证据 | 现有能力和本轮需要补的证据 |
|---|---|---|
| [PRD-005](../docs/product/PRD.md) · [FR-003-01 / TEST-003-01](003-m2/spec.md) · [TASK-003-01](003-m2/tasks.md) | 07 / C07-01、09 / C09-01，WIRE-04、WIRE-03 | 复用设备、七槽 RenderPipeline、回调及拒绝路径。补槽复用隔离、末条命令拒绝、计划写入和部分成功的精确区间 |
| FR-003-02 / TEST-003-02 · TASK-003-02 | 08 / C08-01、07 / C07-01，WIRE-05、WIRE-04 | 复用 NVSH、ShaderLibrary 和既有预热索引。补非空项目材质、组合采样器、程序到首绘、跨后端方向及设备重建 |
| FR-003-03 / TEST-003-03 · TASK-003-03 | 10 / C10-01、09 / C09-01，CHECK-01、BUD-03 | 复用 BatchFrames2D、双几何布局和真实画序。补物理通道合并与禁合并对照、透明跨批、空帧和离屏消费 |
| [SPEC-009](009-industrial/work.md) · C22-01 至 C22-05 | 22 Runtime2D，协作 Asset、UI、相机、VFX、构建器、PAL | 从已提交快照到真实宿主，复测输入、失效、切关、重建与第一次有效呈现。专用适配器通过不能替代正式导出 |

**G00 历史文档登记**　以 2026-12-17 当时工作区、ADR-0024 和 RFC-0012 复审稿为基线。Git 根不可用，无可声明的提交号。集成负责人独占 RFC、总纲、分包、索引和交接。分工为 filament 维护原则、ADR 和第三方，local_graph 维护 Renderer2D，local_shader 维护 RHI，web_rhi 维护 Runtime2D 与集成，shader 编写验收矩阵。仅本轮文档，无源码或设备写权。核验记录见[交接](../docs/HANDOFF.md)。

## 2. G01 六项接口契约（文档已交付）

每行定义一项交接。运行时的八次调用交接见[集成规格](../docs/architecture/RUNTIME_INTEGRATION.md)，六项契约的正反例及阻断条件见[验收矩阵 §1](../docs/engineering/RENDERING_ACCEPTANCE.md)。下列目标适用于同一版制品。

| 提供者 → 消费者 | 必须传递的数据 | 边界与复验方式 |
|---|---|---|
| Runtime2D → Renderer2D → Batcher2D | 已发布 tick、相机、Canvas、稳定画序、资源借用、材质绑定身份、目标与副作用 | 拒绝第二棵对象树或重排透明元素。同代 DrawList 按槽语义和注册序只提交一次 |
| Batcher2D → 图执行器 | 批次区间、布局、纹理集合、上传范围、封批原因。图拥有物理 Begin / End | 不允许批内隐式开关通道。测试复用同一 Draw 录制函数，空帧仍保留清屏 |
| RenderCore → RHI | 子资源版本、首末用、候选写区间、屏障位置、附件动作、成功前缀 | 写 48 B 读 96 B 应拒绝。既有字节流新增操作先锁大小、对齐与未知操作拒绝，再同批更新所有解释端 |
| 资产 / UI → Runtime2D → 设备 | 来源版本、设备代次、所有者、借用期限、末次提交令牌、显式失效事件 | 关窗和热更不得销毁在途资源。资产上传器持有资产默认视图，UI 持有自建字形页，图池持有临时目标，索引不取得销毁权 |
| 离线编译器 → ShaderLibrary → RenderCore → 后端 | 目标档、阶段配对、反射与映射、整数输入、方向、固定状态、完整描述比较 | 一图双采样器保留两条组合。G/N 基线的 Web、Android、Windows（DX12 / DXIL）用 NVSH v1，iOS Metal 目标用 NVSH v2。各端预热清单 v2。管线描述与消费者、后端及代理同代重编 |
| 构建器 → Runtime2D → 宿主 | 清单版本与摘要、表面代次、渲染尺寸、显示方向、呈现授权、首帧可交互条件 | 中途失败不得双呈现或展示不完整输出。新旧宿主与制品禁止混装，未知版本明确拒载 |

### 接口改动与唯一写者

| 接口及实施选择 | 实施包与联验责任 | 失败时保持的状态 |
|---|---|---|
| 快照只读，绑定世界、步号、表面代次与资产租约 | G13 持有抽取与呈现，G09 消费有序列表，G10、G11 接入。G14 不向脚本公开帧图句柄 | 抽取失败不呈现，不重复执行已提交的固定步 |
| 固定画序，剔除无消费者分支，首个兼容绘制吸收 Clear，单计划缓存 | G08 独占图与物理通道，G09 交只录 Draw 的入口。独立测试复用同一录制逻辑 | 采样、回读、模板或表面变化先切断合并。禁止合并时结果一致 |
| 同版流追加屏障表区间。上传仅声明计划写入的精确范围 | G03 负责流格式，G02 负责实际状态与退役，G04 负责 WebGL2。G05 交资产，G11 用既有拷贝命令更新脏区 | 预检失败零设备写。中段失败只发布成功前缀，被驱动部分改写的范围标无效 |
| 设备对象和资源租约分开退役 | G05 独占资产和默认视图，G11 持有字形页，G08 持有临时池，G13 仅维护借用和失效，G02 按末次完成值回收 | 迟到回调不能覆盖新代，失效借用不再进入新帧 |
| 程序映射按图像与采样器配对。RenderCore 统一完整 PSO，设备持后端 Program | G02 写 `RenderPipelineDesc` 及规范键，G06 写离线反射，G07 写解析、材质与 PSO。G13 独占原 WP-11 枚举外的内置 Shader 接入目录 `engine/runtime_2d/shaders/`，G06 只读 | 配对、布局或输入类型不符则拒绝创建。持有旧接口的二进制不得混装 |
| 同版清单、运行时、模板与平台表面 | G12 独占导出与校验，G13 负责装载，G15、N01–N03 分别负责宿主。用当代工程源重导，按目标核对制品 | 缺清单、目标不符或二次呈现阻断交付。同代替换失败保留仍有效的活动集合，设备恢复后第一帧成功才允许交互 |

共享目录的唯一写者仅说明实施分工。自有 C++ 继续遵守 [Godot 基础库与 STL 边界](../docs/adr/0012-stl-boundary.md)。

## 3. 派工表

下图将父包余项折叠在子项汇合点。箭头表示可消费的交付物，前置接口已交即可联调，不要求等待依赖该消费者的最终验收。并行分支可提前准备输入，汇合处须等相关父包完成。原生分支仅示意共同前置与复核点，平台专属决定见 §4。

```mermaid
flowchart TD
    D["G00 文档基线"] --> F["G01 六项接口契约已定稿"]
    F --> R["G02 资源与退役"] --> C["G03 命令与提交"] --> W["G04 WebGL2"]
    F --> A["G05 资产与租约"]
    F --> B["WP-01、02、04、05"]
    W & A & B --> GA{"Gate A"}
    GA --> S["G06 离线编译"] --> M["G07 程序与材质"]
    GA --> G["G08 图执行器"]
    G & M --> Q["G09 二维合批"] --> V["G10 特效"]
    M --> E["G12 构建器"]
    GA --> U["G11 字形与 WP-09 窗口"]
    V & E & U --> I["G13 Runtime2D 集成"]
    I --> L["G14 脚本桥"] --> H["G15 Web 宿主"] --> T["G16 Web 与工程回归"]
    T --> N["N00 共享写权移交后接入原生构建"]
    N & I --> P["N01 Android、N02 Windows、N03 iOS 分端验收"]
    P & T --> Z["N04 同版复核与缺口登记"]
```

G00、G01 交付文档，表中角色标识职责范围，实际负责人见台账。写集以仓库根为基准，简写 R 指 `engine/rendering/`，T 指 `tests/`。路径简写只供阅读，登记时展开到真实文件或独占目录。超出原 WP 枚举的增补范围在本文及 RFC-0012 同步列明。公共头、同一测试文件和构建入口每次只交给一位写者。统一执行 §2。每行的退出条件与[矩阵 §2](../docs/engineering/RENDERING_ACCEPTANCE.md)及父包原验收累加。

### 生产者和设备（父包 W0、W1）

| 子项 / 父包 / 主责 | 前置与独占范围 | 交付与退出条件 |
|---|---|---|
| G01 / WP-00 / 集成 | G00。§2、RFC-0013、RFC-0014、模块规格与验收矩阵 | **文档已完成**。提供方、消费者、版本边界、失败行为、额外写集与回退规则均已登记，代码实现与实测结果独立记录 |
| G02 / WP-03 / RHI 资源 | G01 §2。`R/rhi/device/`、`R/rhi/resources/`、`R/rhi/sync/`、`R/rhi/binding/`，`T/harden_rhi_null/` | 资源槽与退役身份隔离，采样器共享计数、状态注销、设备重建与规范键。旧令牌到达只销毁旧对象。第 65 个活跃组合法 |
| G03 / WP-03 / 命令与提交 | G02 设备接口。`R/rhi/commands/`、`R/rhi/backends/null/`、`R/rhi/backends/vulkan/`、`engine/platform/gles3/gles3_device.cpp`（仅协议适配）、`R/rhi/tests/`、`T/rhi/` | 流内屏障、全流预检、错误偏移与成功前缀。G02 交设备接入后整合。坏末条零写入，第二段失败只发布第一段。验证 Vulkan 布局与代次 |
| G04 / WP-03 / WebGL2 | G02、G03 接口。`R/rhi/backends/webgl2/` | PBO 与区域写、整数属性、FBO 0、模板、采样、绑定与状态失效。上传不反读，跨事件循环轮询，强制重绑像素一致。新映射由 G01 固定输入驱动 |
| G05 / WP-06 / 资产 | G01 所有权。`engine/asset/`、`tools/asset_baker/`、`T/check02_asset_evict/` | 交资产及图集版本、租约、默认视图与预算。保留版本高水位。迟到版本和分配失败不换入。GPU 桥接由 G13 接，资产层不新增对 RHI 的依赖 |

WP-01 交容器与分配失败语义，WP-02 交时钟、暂停和插值，WP-04 交 SceneWorld 已发布组件，WP-05 交输入与失焦。这四包保留原范围。G02 和 G03 可并行准备，G03 不写设备目录。G03 同步所有存量解释器，WebGL2 由 G04 执行改动。G03 在 N01 之前释放 GLES3 单文件。WP-03 负责人串行合入 `rhi.hpp`、CMake 和测试代理。需要调整包外代理时先登记写集。

**Gate A 的联验边界**　G02 提供描述，G04 用显式内置布局样本验证映射。各目标同代重编，逐后端核对命令流、映射与拒绝行为。G13 接通全部调用点，G02、G04 原写者配合复验，禁止在后端按内置名称推测绑定。

**Gate A**　WP-01 至 WP-06 全部按原包交付后，集成负责人执行 [RFC-0012 §4–5](../docs/rfc/0012-p0-lean-playable-web-core.md) 的干净隔离构建、功能回归、WASM 体积、资产驱逐与全套性能留档。保留首败、链接图和全部实测值。实现期既有性能超线处理只适用于原定范围。功能、构建失败或证据缺失不能写成通过。

### 图、材质和二维消费者（父包 W2）

| 子项 / 父包 / 主责 | 前置与独占范围 | 交付与退出条件 |
|---|---|---|
| G06 / WP-07 / 离线 Shader | Gate A、G01。`tools/shader_compiler/` | 内置和项目使用统一构建请求、反射和变体清单。交 VS/FS、方向、布局、目标及一图双采样器样本。重复构建可追溯，冲突帧前拒绝。内置调用点留给 G13 |
| G07 / WP-07 / 程序与材质 | G06、G02、G04。`R/shader/`、`R/core/pipeline_cache.*`、`T/shader_runtime/`、`T/wire05_shader_prewarm/` | 组合阶段、绑定快照、完整 PSO 单入口与加载层级。比较同程序不同混合、同散列不同布局、失效租约与空清单。分列模块、链接、完整管线与首绘 |
| G08 / WP-07 / RenderCore | Gate A、G03。`R/core/render_pipeline.*`、`R/core/render_target.*`、`R/core/tests/`、`T/wire03_rendergraph_2d/` | 固定顺序编译、剔除、首末用、候选写、合并和命中重验。画序稳定，空帧保清屏，同目标采样必须切断或拒绝。保留禁合并对照 |
| G09 / WP-07 / Graphics2D 与 Batcher2D | Gate A，采用 G01 布局，G07、G08 后联调。`R/renderer_2d/`、`T/check01_batcher_gpu/`、`T/render2d_gpu/` | 交有序元素、48 B 与 20 B 布局、纹理槽、断批原因及只录 Draw 的入口。A/B/A 保序，区分批次槽数与整 Pass 64 纹理。第 65 张拒绝并零提交。高位 flags 与槽号同时保真 |
| G10 / WP-07 / VFX | Gate A，G09 后整合。`engine/vfx/`、`T/vfx2d/`、`T/vfx_stress/` | 固定步只发布一次，粒子进入同一画序，校验混合曲线和裁剪。设备恢复不重复发射，失败不污染快照 |
| G11 / WP-08 / UI | Gate A、G04、G05。沿用 WP-08 的字形、桥接与 UI 测试范围 | 预乘 RGBA8 稳定页、脏矩形、裁剪与网格交接。新增字形不全页回读。WP-09 单独交窗口顺序与关窗、切语言失效，不能由 G11 接管 WindowStack |
| G12 / WP-10 / 导出 | Gate A、G05，G06、G07 后锁包。`tools/project_builder/`、`engine/packaging/`、`T/export/`、`T/harden_export/` | 交非空项目、包摘要与清单读写契约。版本、目标、偏移或摘要错误时拒载。先准备新入口，直到 G15 才与宿主一起切换。无真实编译器应明确失败 |

G06、G08、G11 可独立开始。G09 用冻结夹具准备，G12 可提前完成校验逻辑。WP-07 负责人唯一合入 `core.hpp`、模块构建表、公共导出与集成测试。G07 消费 G02 的规范键，任何 RHI 改动退回 WP-03 追加登记并复过 Gate A 受影响项。禁止 WP-07 直接接管驱动。G06 不写 `engine/runtime_2d/shaders/`，该目录的迁移已在 §2 明确归入 G13。

### 正式调用方和验收（父包 W3、W4）

| 子项 / 父包 / 主责 | 前置与独占范围 | 交付与退出条件 |
|---|---|---|
| G13 / WP-11 / Runtime2D | WP-06 至 WP-10 包内交付，含 G06–G12 和 WP-09。严格按 WP-11 枚举，含 `engine/runtime_2d/shaders/` 和 `engine/runtime_2d/script_world_api.hpp`。排除 WP-12 的脚本实现和头 | 按[集成契约](../docs/architecture/RUNTIME_INTEGRATION.md)接入相机插值、目标、图、材质和视图。交普通帧、模糊、截图与恢复三条路径。保留 Test 21、70,000 帧视图代次与帧槽背压。已提交 tick 不因呈现重试而重跑 |
| G14 / WP-12 / 脚本桥 | G13 交付只读真值头后按 WP-12 独占解释桥、NanoAOT 模板及 `T/fixtures/p0_hud/` | 同一外部工程两档驱动同一快照。解释档热更回滚，静态档拒绝源码热更。脚本不得持有图句柄或驱动设备队列 |
| G15 / WP-13 / Web 宿主 | G12、G13、G14。WP-13 列明的 `templates/web/`、`engine/platform/core/`、`T/web_host/` 和 PAL 测试 | 直出只在安全条件成立时启用，必要时走受管目标。DPR、尺寸、上下文重建和 AsyncVFS 到达同代。WP-10 作者同步切换冒烟入口，禁止两边同时 blit。失败重建后可重试，完整首绘后放行输入 |
| G16 / WP-14 / 独立验证 | G15。仓外工程与原包允许的终审、预算、长稳和交接范围 | 执行 RFC-0012 §5 的两档、11 条正式 Chrome 验收及完整工程回归。按矩阵另收桌面与移动证据。保留失败输入、修复后同版重跑和独立复核。记录未验证平台，不把 Web 工程结果外推至整引擎 |

**避免跨包互等**　G13 先交 `script_world_api.hpp` 的接口和样本。G14 只读该头，同步重编解释与静态消费者并组合回归。G12 先交同代候选包和检查工具，保留 `tools/project_builder/nova_builder/web_runtime.py` 写权。G15 只写模板和 PAL，与 G12 原写者同批切换导出及冒烟。G16 实测正式组合。不得为了提前关闭上游任务，以单元样本代替下游验收。

**集成交接顺序**　G01 → W1 的设备和资产 → Gate A → G06 与 G08 等并行 → G07 → G09、G10 与 G12 汇合 → G13 → G14 → G15 → G16。具体依赖以上表和父包为准。独立维护者可并行准备测试输入，设备、公共头和同一测试入口按次序独占。不以并发人数为进度指标。

## 4. 原生平台补齐计划

Web 由 G15、G16 负责。其余三端（Android、Windows、iOS）与 Web 同属正式目标（[ADR-0024](../docs/adr/0024-four-platform-delivery.md)）。下表保留各项依赖和交付要求，写权以当前登记为准。原 RFC-0012 中 Android 支线的可选性只适用于该轮 Web 收口。原生交付仍须独立完成。[RFC-0014](../docs/rfc/0014-native-graphics.md)列出原生后端、工具链、打包与撤回。正式决策记录见 [ADR-0026](../docs/adr/0026-native-graphics.md)，Android Vulkan 1.1 基线与 1.3 路径按 [ADR-0028](../docs/adr/0028-android-vulkan11.md) 分验。

| 编号 / 主责 | 前置、拟写范围与交付顺序 | 独立验收与失败处置 |
|---|---|---|
| N00 / 平台集成 | G16 本轮归档并经 WP-14 交还共享写权。平台维护人与构建器负责人登记 `CMakeLists.txt`、`ci/check_ctest.py`、`tools/project_builder/`、目标清单及共享 PAL 变更。与 G12、G15、G16 串行交接 | 先保留已有 WASM 与 NDK 基线，再加显式目标档与不支持诊断。给各端分配工具链、GPU、独立制品目录与复核人。单端失败只撤回该适配及对应导出配置 |
| N01 / Android | N00、G07、G13。复用 WP-P1-AND 交集。`engine/platform/gles3/`、`engine/platform/vulkan_android/`、`shells/android/`、`templates/android/`。复核目标档、窗口、字体、资源和正式打包 | 同源工程分别导出各档签名 APK 和 AAB，核验 AAB 生成的可安装包，分别验证 GLES3 与 Android Vulkan 的材质、回读方向、窗口销毁、前后台、输入与长稳。保留机型和驱动。开发壳结果不能代替正式包 |
| N02 / Windows | 采用 x64 Win32 / MSVC / Direct3D 12（DX12 / DXIL，[ADR-0026](../docs/adr/0026-native-graphics.md)）设计，实施依赖 N00、G07、G13。落地 `engine/rendering/rhi/backends/d3d12/`、DXGI Flip Model 表面、DirectWrite/GDI 平台字形、`shells/windows_dx12/`、`templates/windows/`、`tests/rhi_d3d12/` 与 `tests/asan_native/` | 可独立运行的原生游戏包（`release-2d-windows-static`，仅链接 `rhi_d3d12`，不依赖 Vulkan SDK/VMA），覆盖窗口缩放、最小化、DPI/表面替换、D3D12 Debug Layer/GBV/DRED 校验与设备丢失恢复。重用图与命令协议，不从历史清理档恢复旧 Vulkan 壳 |
| N03 / iOS | 采用 arm64 / Xcode / Apple Clang / Metal 设计，实施依赖 N00、G07、G13。复核已接入的离线目标、后端、 `shells/ios/`、CoreText、静态注册、`templates/ios/` 和 Xcode 导出 | macOS/Xcode 产出已签名 IPA 并安装，iOS 真机验证纹理方向、安全区、旋转、内存压力、恢复与长稳。缺少签发或设备时保留缺口，Safari 结果单列 |
| N04 / 交付复核 | G16、N01–N03。只汇总四端同源内容、目标制品、证据与剩余风险 | 逐端复核包摘要、环境、同输入画面、冷帧、长稳、错误恢复与实际可交互帧。缺任一目标则保留该端缺口，按 [ADR-0019](../docs/adr/0019-production-gates.md) 单独作发布判断 |

### N00 的共享路径和原生独占范围

N00 复核从现有目标注册和平台构建入口开始。更改前按台账逐次领用下表路径。原写者指职责归属，实际人员需明确登记。原生子项只依赖已验证的公共接口，不等待 N04 最终验收。

| 写者 | 唯一范围与交付 |
|---|---|
| N00 集成 | 根 `CMakeLists.txt`、`cmake/` 中目标注册、`ci/check_ctest.py`、共享 PAL 与 RHI 构建入口按文件登记。平台私有接口先交类型及工厂，禁止无关目标探测平台 SDK |
| WP-03 原写者 | G02 负责设备和共享类型（含 `BackendType::D3D12 = 4` 等公共枚举与接口），G03 负责 Android 专用 `engine/rendering/rhi/backends/vulkan/` 初始化及构建限制。N01 仅提交 Android Vulkan 表面与实例扩展需求，N02 独占 `engine/rendering/rhi/backends/d3d12/`。重跑受影响的 Gate A 项与对应平台对照 |
| G07 → G06 → G12 原写者 | G/N 基线先交 DXIL（NVSH v1，`BackendType::D3D12 = 4`、`ShaderPayloadFormat::Dxil = 3`）与 Metal NVSH v2 读端及拒载向量，再接 `tools/shader_compiler/`（Slang/DXC+`dxil.dll` 与 Metal）生产，最后切 `tools/project_builder/` 的目标注册（`windows/D3D12` `release-2d-windows-static`、Android 双后端、iOS Metal）、分档与校验。平台 Agent 不写这些目录 |
| N01 | 按本节平台行接管 GLES3、Android Vulkan 平台桥、Android 壳和模板，专项测试用 `tests/android/`、`tests/rhi_gles3/`、`tests/vulkan_android/` |
| N02 | `engine/rendering/rhi/backends/d3d12/`、`shells/windows_dx12/`、`templates/windows/`、`engine/ui/win32_glyph.cpp`、`tests/rhi_d3d12/` 及 `tests/asan_native/`。Win32/DXGI 表面桥与 DX12 后端均由 N02 独占，不依赖 Vulkan SDK/VMA |
| N03 | `engine/rendering/rhi/backends/metal/`、`shells/ios/`、`templates/ios/`。CoreText 和 Objective-C++ 平台桥在 iOS 壳内。通用解析、工具及目标清单交还上游 |
| N04 | 只读制品与仓外报告。若原生接入改变了 G16 归档的源码、工具锁或输入，先按最终基线复测 Web 和受影响目标，再合并证据 |

## 5. 合并、风险和回退

1. **认领**　按[派工台账](rendering-work.md)回填原父包、子项、负责人、复核人、源文件摘要与本地差异、读写路径、独占设备、输入版本、阻塞点及释放时间。无 Git 时记录文件摘要和来源。共享文件只有上一位明确交接后才开放。历史 Done 项仅引用。
2. **对照**　按[验收矩阵](../docs/engineering/RENDERING_ACCEPTANCE.md)保存逐项绘制与合批、合并开关、强制重绑、冷启动与热缓存的同输入证据。结构缓存仅在耗时归因成立后另评，关闭仍须保持画面和顺序。缺性能数据时不宣称获益。
3. **切换**　先锁输入和读端，再合生产端，再切正式宿主。归档对应源输入和完整构建参数。出现错误像素、失效代次被接受、半帧可见、重复提交或恢复失效时立即停切。命令或布局不兼容由 WP-03 协调全量重编。包版本错误由 WP-10 协调从源重建工具、清单、运行时与宿主，无同代有效组合时拒绝启动。设备代次不可回滚，按 [ADR-0018](../docs/adr/0018-failure-recovery.md) 重建。
4. **退场**　同批更新消费者与代理，移除重复的 PSO 查询、假写、过期入口和宿主补丁。保留故障样本与诊断，对照本代契约复验同一风险。遗漏调用点须补齐重编，禁止增加第二套常驻调度器。
5. **结案**　报告按 [证据模板](../docs/templates/EVIDENCE.md)交付输入摘要、命令、环境、期望与实得、原始失败、复跑、设备和复核人。集成负责人更新[交付总表](../docs/engineering/PRODUCTION_READINESS.md)、交接和变更记录。子项完成、领域成熟度、工程门禁与产品发布分别判定。当前 `product_release_gate = BLOCKED`。
