# 二维表现实施台账

按 [ADR-0030](../docs/adr/0030-pre-release-iteration.md) 统一重建本代消费者，不设前代工程通过项。[粒子实施拆解](vfx-plan.md) · [专项复测](../docs/engineering/VFX_ACCEPTANCE.md)。

[执行计划](presentation-plan.md) · [RFC-0016](../docs/rfc/0016-presentation.md) · [验收矩阵](../docs/engineering/PRESENTATION_ACCEPTANCE.md) · [协作规程](../docs/engineering/COLLABORATION.md)

## 交接 · 2026-12-18

- 文档集成 `pres-lead-1218`，基准 `7a737b2cc6a06e6b2f9a20aa33ccbf18d2ce3c23`，开始时工作区无差异。PRES-DOC 交付 ADR、RFC、专题契约、计划和验收设计。代码未开工，未增加依赖，未跑 Player 或设备。文档复核、源码任务和产品放行分别判定，产品保持 BLOCKED。
- [渲染台账](rendering-work.md)中 G16 停写、WP-14 与 N00–N04 的登记和当前树有时间差。本基线已经包含 [DX12](../engine/rendering/rhi/backends/d3d12/d3d12_device.cpp)、[Metal](../engine/rendering/rhi/backends/metal/metal_device.mm) 和 [Vulkan 初始化](../engine/rendering/rhi/backends/vulkan/vulkan_init.inc)。[iOS 记录](../reports/ios-N03-device.md)限定于其开发包。先核同版证据和写权，禁止根据 Planned 重做已有实现或根据文件存在将验收改为通过。
- 首个可派任务为 P00。登记时复核 HEAD、现有差异及两本台账。旧交接、变更记录和发布总表由 rendering-integrator 保留，待交回后由集成负责人同步本节链接，禁止重复认领。

## 深化交接

第二轮在同一未提交文档基线上补全 [Unity 7 与团结 Infinity 粒子研究](../docs/architecture/presentation/particle-research.md)、[四节点示例](../docs/architecture/presentation/effect-asset.md)、[完整跨层轨迹](../docs/architecture/presentation/frame-walkthrough.md)和专题实现细节。文档交付不改变下表代码状态。编号后的小写字母表示同一包内的交接次序，沿用原包号与独占登记，详见[执行方案](presentation-plan.md)。

## 派工与写入范围

这是独立手工表。P 为工作包，V 为验收行，领域按[原表](../docs/architecture/EXTENSIONS.md)。前置和验收列省略其前缀。按前置派工，编号不表示先后，例如 P12 交付后才完成 P09。前置列表示基础包的硬依赖，Spine 可选集成与 P09 的跨包复核按下文和[实施计划](presentation-plan.md)另查。波次只用于阅读，同波无需互等，D2 在 D 后。除 P00、P25 外，每包可另写 `tests/presentation/P编号/`（例如 `tests/presentation/P05/`）。目录和星号只描述上界，实际写者在认领时展开到具体文件。共用文件和设备按[计划](presentation-plan.md)交接。表中目标路径允许尚未创建。

| 包 | 波次 | 前置 P | 领域 / 角色 | 专题 | 工作与写入上界 | 最小交付 | 验收 V | 状态 | 负责人 / 基线 / 证据 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| P00 | A | – | 22 架构与验证 | – | **评审输入**　docs/rfc/0016-presentation.md、docs/engineering/PRESENTATION_ACCEPTANCE.md、tests/presentation/contracts/ | 冻结版本、依赖许可、容差、对照数据及故障注入点。本代显式空目录先跑基础回归 | 00 | Planned | — |
| P01 | B | 00 | 22 运行时 | 04,11 | **公共协议**　engine/runtime_2d/presentation/contract/ | 冻结票据、目录、命令摘要、快照、效果操作表与错误。提交/失败/再试夹具交下游 | 04,11 | Planned | — |
| P02 | B | 00 | 08 渲染 | 02,13 | **管线读端**　engine/rendering/shader/、engine/runtime_2d/renderer_shader_v2.inc | 统一基础、扩展和可选计算用途的目标容器，验证布局、拒坏包 | 02,13 | Planned | — |
| P03 | B | 00 | 21 依赖 | 15 | **Spine 私桥准入**　engine/extension/spine/、THIRD_PARTY_NOTICES.md | 确认许可、版本和构建锁，先验两实例序列隔离、禁用构建与符号表 | 15 | Planned | — |
| P04 | C | 01 | 06 场景 | 04,09 | **层级及池**　engine/scene/ | 组件槽、变换、对象激活、Prefab 树与差量、池代次，产出引用重映射 | 04,09 | Planned | — |
| P05 | C | 01 | 22 时间 | 11,03 | **表现时间与事件**　engine/runtime_2d/presentation/time/ | 四域接线、推进序号、确认队列、恢复去重和重入边界 | 11 | Planned | — |
| P06 | C | 01,02 | 09 图形 | 02,06,08,13 | **RHI 与图依赖**　engine/rendering/rhi/、engine/rendering/core/、engine/platform/gles3/ | 附件、上传、模板、离屏、读回与完成契约，分后端串行交接，共享图预检 | 08,13 | Planned | — |
| P07 | C | 01,02 | 12 资产 | 05,09,01 | **资源读端**　engine/asset/ | 资产目录、类型映射、PrefabTree、NSM1 与 NAT2、依赖和租约，SPN1 由 P03 私桥核验 | 05,09 | Planned | — |
| P08 | C | 01,02 | 08 图形 | 02 | **Shader 工具**　tools/shader_compiler/、engine/runtime_2d/shaders/ | 新 shaderId、反射、变体、目标配对、生成统一目标容器与错配测试 | 02 | Planned | — |
| P09 | D2 | 04,07,08,12 | 12 构建 | 01,02,05,09 | **资产写端**　tools/asset_baker/ | 稳定引用与页映射、嵌套变体烘焙、效果正文、资源与材质依赖摘要、确定性二次构建 | 01,05,09 | Planned | — |
| P10 | D | 04,05 | 22 表现 | 03 | **原生 Tween**　engine/presentation/tween/ | 稠密池、属性占用、序列、缓动、回调，交付成熟库对照与稳态采样 | 03 | Planned | — |
| P11 | D | 02,06,08 | 10 渲染 | 02,06,08 | **画序与材质**　engine/rendering/renderer_2d/ | 合成槽与多段预留、扩展流、参数页、分组排序、裁剪和断批追踪，锁定有序输入接口 | 02,06,08 | Planned | — |
| P12 | D | 04,05,07 | 18 特效 | 01 | **效果编译与 CPU**　engine/vfx/ | 有界多发射器、子节点、曲线积分、CPU 参照及计划选择。未通路径维持关闭 | 01 | Planned | — |
| P13 | D2 | 04,05,06,11 | 11 相机 | 10,13 | **相机与目标**　engine/camera/、engine/runtime_2d/presentation/targets/ | 视口矩阵、跟随和背景，目标池、跨帧版本、读回取消、重建 | 10,13 | Planned | — |
| P14 | E | 09,11,13 | 10 精灵 | 05,06 | **精灵抽取**　engine/runtime_2d/presentation/sprites/ | 整图兼容、逻辑子图、九宫、平铺、批量接口，组内连续段交 Renderer2D | 05,06 | Planned | — |
| P15 | E | 11,12,13 | 10 几何 | 07,14 | **网格与绘图**　engine/rendering/renderer_2d/geometry/ | 共享带状网格、采样与回收，路径细分、填充与原子容量检查 | 07,14 | Planned | — |
| P16 | E | 03,04,05,11 | 21 角色 | 15,06 | **角色与挂点**　engine/bridges/spine_2d/ | 轨道、换装、姿态、插层、裁剪、双色与工作副本隔离 | 15,06 | Planned | — |
| P17 | E | 08,11,12 | 18 特效 | 01,02 | **解析式粒子**　engine/vfx/analytic/、engine/runtime_2d/vfx_canvas_output.* | 初值增量上传、曲线采样、实例/网格输出与 CPU 误差对照，保留强制拒绝 | 01,02 | Planned | — |
| P18 | E | 06,08,11,12 | 07 图形 | 01,12 | **Compute 基建**　engine/rendering/rhi/、engine/rendering/core/、engine/rendering/shader/、tools/shader_compiler/ | 读端后写端，调度、存储反射、屏障和直接实例、异步完成摘要。各设备分别回读验证 | 01,12 | Planned | — |
| P19 | F | 15,17,18 | 18 特效 | 01,07 | **状态式粒子**　engine/vfx/compute/、engine/runtime_2d/vfx_canvas_output.* | 稳定压紧、级联、可见列表、条带、排空锁存、绘制与恢复，依赖组锁路，未支持平台拒绝强制项 | 01,07 | Planned | — |
| P20 | F | 10,13,14,15,17 | 15 界面 | 16,08,13 | **RmlUi 表现桥**　engine/ui/、engine/bridges/ui_presentation/ | 文档挂载、原位绘制、离屏采样、透明度和命中。启用角色须接 P16，关闭与复用无污染 | 16,08,13 | Planned | — |
| P21 | F | 01,05,09,12 | 20 脚本 | 01–16 | **脚本双桥**　engine/runtime_2d/script_world_api.hpp、engine/runtime_2d/script_host_2d.hpp、engine/runtime_2d/script_bridge_das.cpp、templates/web/runtime2d_nano_aot_*、tools/binding_generator/、cmake/NovaDasNano.cmake | 读快照、批量命令、回执及热更代次。静态与解释错误语义一致，重建统一操作表 | 04,09,11 | Planned | — |
| P22 | F | 10,11,12,13,17 | 23 诊断 | 12 | **质量与计数**　engine/diagnostics/、engine/runtime_2d/presentation/quality/ | 切档迟滞、保底规则、覆盖面积、断批、GPU 缺测与回放记录 | 12 | Planned | — |
| P23 | G | 20,21,22 | 22 集成 | 01–16 | **正式项目消费**　engine/runtime_2d/runtime_app*、engine/runtime_2d/renderer_2d.*、engine/runtime_2d/CMakeLists.txt、engine/runtime_2d/presentation/assembly/、tools/project_builder/、templates/、shells/、CMakeLists.txt、cmake/NovaTests.cmake、tests/presentation/integration/ | 先接共同子集，单一清单校验、双桥重导出、真实消费、停用恢复。Compute 暂不开放 | 17 | Planned | — |
| P24 | H | 16,19,23 | 25 增强档 | 01,12 | **选路与重新导出**　engine/runtime_2d/、tools/project_builder/、templates/、shells/ | 接通实测通过的 Compute 计划和显式降级资源，强制拒载，重导基础与增强档 | 01,12,17 | Planned | — |
| P25 | I | 24 | 26 独立验证 | 01–16 | **同版复核**　只读冻结快照，输出限仓外制品 | 复跑四平台与全链路，差异与复测归档。复核人不改实现和验证器，不填放行 | 00,01,02,03,04,05,06,07,08,09,10,11,12,13,14,15,16,17 | Planned | — |

## 按功能启用的附加前置

P07 和 P09 的目录基础读写只用 P01 夹具。P09 实际效果正文由 P12 编译器或同版离线入口生成，P23 统一用 P07/P12 读回。P03 提供 Spine 私桥后才可开放带 SPN1 的真实资源生成和读取。P20、P23 的基础交付可先用色片和矩阵，角色启用分支须补 P16 → P20 → P23 的实际联验。交回时分别列基础与启用状态，未测 V15 不得写完整角色通过。P24 汇总时检查 P16、P19、P23 以及角色分支重跑均完成，P25 保留全量验证。

## 交回格式

每包在末列登记唯一 owner、领取 HEAD、实际差异清单、依赖产物摘要和仓外证据位置。超出单元格的复测清单按包号附在本表下方。状态依协作规程。模块包只证明对应 V 行中的本层断言，完整 V 行须在 P23–P25 用真实消费者重跑。解除写权不自动改为 Done。失败或阻塞写明首错、未受影响路径、恢复输入与责任人。
