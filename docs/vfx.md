# 统一特效系统规范

**SPEC-011 重构范围**　本文保留既有粒子能力、P 系列实施记录与发布优化路径。新工程直接读取声明发射器及其依赖的 JSON 数据，普通参数预览无需预先烘焙。新入口和 TEST-011-09 见[表现契约](../specs/011-refactor/contracts/presentation.md)，现有烘焙和装载证据不覆盖开发直读。

[ADR-0029](adr/0029-presentation.md) 确定自研方向。[ADR-0030](adr/0030-pre-release-iteration.md) 允许一次替换输入、绑定、烘焙格式、执行接口和测试工程。§1–4 是 [RFC-0016](rfc/0016-presentation.md) 的目标设计，§5 区分当前源码和历史实测。由 [P00–P25](../specs/presentation-work.md) 管理工作状态，[粒子实施拆解](../specs/vfx-plan.md)给出改动位置和依赖。

## 1. 模拟、输出与时间

以[对标调研](architecture/presentation/particle-research.md)和[功能矩阵](architecture/presentation/vfx.md)界定范围。公共入口为 Effect。一个实例含多个发射器，可同时生成短命火星、烟和拖尾。实例持有参数快照、播放代次和空间引用。模拟组持有时钟、发射游标和状态，输出只读模拟结果。每个显示子步每组最多推进一次，多相机、离屏和 UI 重用结果。RmlUi、Spine 只交付锚点或表现触发，不修改模拟列。

[时间与事件](architecture/presentation/time-events.md)划分玩法固定步、世界显示时间与独立 UI 时间。固定步提交有界意图，按来源去重。命中与奖励由玩法产生。粒子死亡、资源就绪、GPU 完成和剔除结果只能影响表现。详见[脚本桥](architecture/presentation/script-bridge.md)和[运行与完成协议](architecture/presentation/particle-runtime.md)。

## 2. 资产、计划与数据

所有工程统一使用[效果源格式](architecture/presentation/effect-asset.md)，单节点显式写一个发射器。离线完成规范化、模块依赖排序、曲线与渐变烘焙、路径验证、布局与峰值计算，按[二进制契约](architecture/presentation/effect-cook.md)生成独立目标计划。交付包按非零资产身份访问。陌生格式、签名错配和缺必选模块在创建前拒绝。禁用功能的工程显式生成空目录，移除无引用实现。

按组编译所读写的属性列。CPU、解析出生记录、Compute 驻留列各有物理布局。共享的是时间、出生序号、随机维度、参数与输出含义。计入同时存在的候选、在途副本、上传、排序、子发射、拖尾历史和只读资源。预算与拒绝策略见[质量方案](architecture/presentation/quality.md)。

## 3. 输出与绘制

以实例代次、组、发射器、输出和视图定位数据。Quad、拉伸、Mesh、Trail、Ribbon 各自声明流、材质、混合、纹理、遮罩和排序，按[画序与遮罩](architecture/presentation/order-mask.md)合并连续兼容项。剔除只省该视口输出，不能结束仍有尾迹或延迟子发射器的效果。透传的渲染句柄随设备代次更新。RenderTexture 依赖和读写冲突走[相机与目标](architecture/presentation/camera-target.md)，RmlUi 使用同一张已完成纹理。

## 4. 模拟路径与验证

| 路径 | 优先采用条件 | 必验反例 |
| --- | --- | --- |
| [解析 GPU](architecture/presentation/particle-analytic.md) | 独立粒子可由出生记录与绝对年龄直接求值，顶点输入和采样预算充足 | 用持续依赖上一步速度的模块阻止误选。高龄仍在裁剪外的记录不能泄漏槽位 |
| [Compute](architecture/presentation/particle-compute.md) | 需要驻留状态或有界事件，目标确有通过验证的调度、屏障、容量和绘制实现 | 计算已接受、绘制失败，禁止重复推进。延迟完成不能串入复用槽 |
| CPU SoA | 显式指定 CPU 或 Auto 在设备上选择本代等价计划 | 满池、零间隔和乱序任务。对照出生身份与画序，禁止靠删除模块达标 |

以组为单位选择，所有必需组一起激活。ForceGpu 禁止偷偷使用 CPU 模拟，Auto 的选择和主动降质分开记录。[专项验收](engineering/VFX_ACCEPTANCE.md)和[总矩阵](engineering/PRESENTATION_ACCEPTANCE.md)分别覆盖功能反例及正式工程。

## 5. 领域 18 交付验收

**交付入口**　[加载接口](../engine/runtime_2d/runtime_app_ui_assets.cpp)提供两种兼容 JSON 装载方式。`LoadVfxEmitterJson` 选 High 档，`LoadVfxEffectJson` 接受多发射器和明确的质量参数。[项目导出](packaging.md)中的 `vfxJson` 限于 schema 1 的单发射器。正式目录使用 schema 2 的 Effect 和 NEF1 烘焙计划，按实际目标能力选取执行路径。两种输入的边界、迁移和失败语义见 [RFC-0019](rfc/0019-runtime-transactions.md)。

**实测范围**　[FX-01 至 FX-05](../tests/vfx2d/evidence.md)覆盖模块和 NullDevice。[十万粒子压力测试](../tests/vfx_stress/evidence.md)仅计 CPU 更新，Node 单步峰值 118.842 ms 尚未归因。[多相机用例](../tests/presentation/runtime_vfx/test_live_vfx.cpp)核对同一逻辑步的 GPU 图像、CPU 四边形及拖尾复用，包含发布失败后的重试。[项目纹理用例](../tests/presentation/integration/test_vfx_texture_d3d12.cpp)核对换图、设备重建和画面。Wave 1（`67e1e34..affad42`）、Wave 2（`febca69`）、Wave 3（`3ea3bbe`、`400ea0d`）、Wave 4（`8838fc6`、`038dac3`）与 Wave 5（`ff9006f`、`230b557`）在 C18 增补多组混合 GPU Compute 计划、着色器对等与 `ComputeParticleRuntime` 128 B/96 B 事务性动态覆盖/拉伸/Flipbook/两级级联接线、解析 GPU 扩展、CPU / Analytic / Compute 三路径统一的 Flipbook/速度拉伸/动态覆盖对齐、Schema-2 预设（含 `nova_build.py vfx-init`）/NEF1 `inspect`/Flipbook 与 Stretch 校验、每实例动态覆盖/执行遥测以及 Runtime2D 多节点/NEF1 计划事务接线与单元测试（见下表）；分端设备、复杂计划真机实绘、性能和长稳仍按下列条件分别核验。

### 18 实施决定

沿用 [DATA-06、WIRE-04 与 SUST-02](../specs/009-industrial/work.md)。模拟归 VFX，关卡、项目档位与设备切换由 Runtime2D 协调，视口与画布输出落在 [VFX 画布适配器](../engine/runtime_2d/vfx_canvas_output.cpp)。下表记录执行边界，验收依据为 §1–4 和各目标的实际表现。

| 已实现的边界 | 容量、时序及失败行为 |
| --- | --- |
| [数据加载、Schema-2 预设与 NEF1 检查器](../engine/vfx/data/vfx_data_loader.cpp) | JSON 上限 256 KiB，单发射器最多 1,000,000 粒子。多发射器资产最多 16 个发射器，每个最多 8 条爆发配置、每条曲线 8 键、4 个输出。先校验原始配置，再套质量档、容量上限并重编译。Wave 1 在 [vfx_data_loader.hpp](../engine/vfx/data/vfx_data_loader.hpp)、[nef1_compiler.hpp](../engine/vfx/data/nef1_compiler.hpp) 与 [nef1_cook_cli.cpp](../engine/vfx/data/nef1_cook_cli.cpp) 增补 Schema-2 结构化作者诊断（`VfxLoadDiagnostic` / `VfxLoadDiagReason`）、NEF1 烘焙往返校验与 `nova_vfx_cook_cli preflight`（及 `compile --preflight-out`）预算预检（`Nef1PreflightReport`）；Wave 3（`400ea0d`）在 [nef1_compiler.cpp](../engine/vfx/data/nef1_compiler.cpp)、[nef1_cook_cli.cpp](../engine/vfx/data/nef1_cook_cli.cpp) 与 [vfx_data_loader.cpp](../engine/vfx/data/vfx_data_loader.cpp) 增补 `init-preset <burst_sparks\|smoke_plume\|hit_flash\|weapon_trail>` 4 项 Schema-2 作者预设、`inspect <file.nef1> [--json]` 烘焙包检查器及 `flipbook`/`stretch` 严格解析校验，统一由 [test_vfx_data_loader.cpp](../engine/vfx/tests/test_vfx_data_loader.cpp) 回归。Runtime2D 先建候选再替换，坏数据或实例池已满时保留旧效果。格式上限不代表设备预算。 |
| [解析 GPU 路径](../engine/vfx/analytic/analytic_runtime.hpp) | Wave 1 扩展多发射器批处理推进与绘制切片（`AnalyticBatchAdvanceSummary` / `AnalyticBatchEmitterDrawItem`）、拉伸/序列帧对齐及严格状态模块拒载，由 [test_vfx_analytic_expanded.cpp](../engine/vfx/analytic/tests/test_vfx_analytic_expanded.cpp) 回归。 |
| [Compute 混合多组计划、着色器对等与运行时覆盖](../engine/vfx/compute/compute_runtime.hpp) | Wave 1 落地多组混合 GPU Compute 选路与降质规划（[compute_plan.hpp](../engine/vfx/compute/compute_plan.hpp)，`ComputeExecutionPath`、`ComputeDrawMode`、`ComputeRecoveryPolicy`）、[跨后端能力与路径对照矩阵](../engine/vfx/compute/compute_backend_matrix.hpp)（`ComputeBackendParityMatrix`，含 WebGL2 排除、Vulkan Classic 直绘与 ForceGpu 失败关闭校验）以及 [陈旧槽复用与排空防护](../engine/vfx/compute/compute_drain.hpp)（`GroupDrainLatch`、`AsyncSummaryTicket`、`SlotReuseSafetyReport`）；Wave 3（`3ea3bbe`）在 [compute_kernels.hpp](../engine/vfx/compute/compute_kernels.hpp) / [compute_kernels.cpp](../engine/vfx/compute/compute_kernels.cpp) 与 [particle_compute_kernels.slang](../engine/vfx/compute/shaders/particle_compute_kernels.slang) / [particle_compute_draw.slang](../engine/vfx/compute/shaders/particle_compute_draw.slang) 落地 128 B `ComputeSimUniformsGpu` 与 96 B `ComputeDrawUniformsGpu`（前段位兼容历史布局），补齐每实例动态覆盖（`ComputeDynamicOverrides`）、速度拉伸公告板（`ComputeStretchBillboardConfig` / `EvaluateComputeStretchBillboard`）、Flipbook UV 步进（`ComputeFlipbookConfig` / `EvaluateComputeFlipbook`）及有界两级死亡级联调度（`BuildTwoLevelCascadeDispatchPlan`），由 [test_vfx_compute_plan.cpp](../engine/vfx/tests/test_vfx_compute_plan.cpp) 回归；Wave 4（`8838fc6`）在 [compute_runtime.hpp](../engine/vfx/compute/compute_runtime.hpp) / [compute_runtime.cpp](../engine/vfx/compute/compute_runtime.cpp) 将上述 128 B/96 B 统一缓冲快照（`EmitterUniformSnapshots`、`GroupUniformSnapshots`、`PackGroupDrawUniformsForViewport`）、事务性每实例动态覆盖/速度拉伸/Flipbook 配置（`SetInstanceDynamicOverrides`、`SetInstanceStretchBillboard`、`SetInstanceFlipbook`、`CommitInstanceConfig`、`RollbackInstanceConfig`）与有界两级死亡级联上限（`SetCascadeDispatchLimits`、`LastRoundCascadeDispatchPlan`）接通至 `ComputeParticleRuntime`，由 [test_vfx_compute_overrides.cpp](../tests/presentation/runtime_vfx/test_vfx_compute_overrides.cpp) 回归；iOS Metal 侧同步提供 [metal_compute_contract.hpp](../engine/rendering/rhi/backends/metal/metal_compute_contract.hpp) 主机契约（不替代 Mac/iOS 真机实测）。 |
| [实例池、动态覆盖与更新](../engine/vfx/vfx_system.cpp) | Runtime2D 配置 16 个实例槽。换池候选失败保留活动状态，代次耗尽拒绝复用。现行发射器独立 PCG32，死亡用末项填洞，更新采用先速度后位置的积分。只初始化剩余容量可接纳的数量，超额汇总为 droppedSpawns。已暂存和消费死亡事件，有队列和深度限制。Wave 2（`febca69`）在 [vfx_system.hpp](../engine/vfx/vfx_system.hpp) / `vfx_system.cpp` 与 [vfx_cpu_runtime.hpp](../engine/vfx/vfx_cpu_runtime.hpp) / `vfx_cpu_runtime.cpp` 接通每实例动态参数覆盖（`VfxInstanceOverrides`、`SetEffectOverrides`、`GetEffectOverrides`、`TriggerEffectBurst`、`StageEffectOverrides`、`StageEffectBurst`）及执行遥测，与 Runtime2D 固定步事务对齐。 |
| [固定步](../engine/runtime_2d/runtime_app_sim.cpp) | 现行 StageEffectTransform、PrepareFixedStep 可让步失败，已有提交与撤销路径。目标将显示模拟移出权威提交，保留确定性命令检查和失败步撤销。 |
| [兼容画布与三路径统一对齐](../engine/runtime_2d/vfx_canvas_output.cpp) | [运行时](../engine/runtime_2d/runtime_app_render.cpp)对各离屏相机独立投影和粗剔除，只提交启用实时表现的世界输出。屏幕输出保留在主视口。兼容发射器的 Quad 和 Trail 经 CPU 提取，Auto 使用可执行的 CPU 计划，无法执行的 ForceGpu 在装载前拒绝。Wave 5（`ff9006f`）在 [vfx_canvas_output.hpp](../engine/runtime_2d/vfx_canvas_output.hpp) / `vfx_canvas_output.cpp` 落地跨 CPU / Analytic / Compute 按位一致的 Flipbook UV 求值与参数映射（`VfxFlipbookParams`、`EvaluateVfxFlipbook`、`ApplyVfxFlipbookUv`、`ToAnalyticConfig`、`ToComputeConfig`）、速度拉伸映射（`VfxStretchedBillboardParams::ToAnalyticConfig`/`ToComputeConfig`）及 `VfxRuntimeOverrideTable::StageFlipbook`/`StageStretch` 事务支持。 |
| [目录与多节点特效](../engine/runtime_2d/presentation/vfx/live_vfx_playback.hpp) | 按世界、实例、播放代次、设备代次和逻辑步核对已经准备好的设备图像，其他相机只读复用。Wave 1 新增 [live_vfx_multi_node.hpp](../engine/runtime_2d/presentation/vfx/live_vfx_multi_node.hpp)（`LiveVfxMultiNodeInstance`、`LiveVfxSocketTransform`、事务性参数覆盖与 `RollbackOverrides`、多相机裁剪及 `LiveVfxCameraDrawStats` 执行遥测），Wave 2（`febca69`）在 [runtime_vfx_transaction.cpp](../engine/runtime_2d/runtime_vfx_transaction.cpp) 接通 Runtime2D NEF1 计划事务与每实例动态覆盖/遥测回读，Wave 5（`ff9006f`）在 [live_vfx_multi_node.hpp](../engine/runtime_2d/presentation/vfx/live_vfx_multi_node.hpp) 落地每实例/每节点统一覆盖事务与三路径统一缓冲快照（`LiveVfxUnifiedOverrideConfig`、`LiveVfxNodeUniformSnapshot`、`ApplyUnifiedOverrides`、`BuildNodeUniformSnapshot`，无效参数全量回滚），统一由 [test_runtime_vfx_bridge.cpp](../tests/presentation/runtime_vfx/test_runtime_vfx_bridge.cpp) 回归。CPU 和 GPU 各自记录实际模拟步和资源交还，不能以枚举值、空录制、后端编译或桌面结果证明其他设备已执行。 |
| [工具预检与预设生成](../engine/vfx/CMakeLists.txt) | [Web](../templates/web/runtime2d_main.cpp.tmpl)和[原生导出](../tools/project_builder/nova_builder/native_runtime.py)使用同版主机工具检查单发射器实际字节。Wave 2（`e64e338`）在 [nova_build.py](../tools/project_builder/nova_build.py) 新增 `vfx-preflight`（支持 Schema-1/Schema-2 验证、预算估算与无编译工具时的确定性纯 Python 回退），并接入 [nova_qa.py](../tools/qa_cli/nova_qa.py) 可选预检阶段；Wave 4（`038dac3`）与 Wave 5（`230b557`）在 [nova_build.py](../tools/project_builder/nova_build.py) 与 [plugin_scaffold.py](../tools/project_builder/nova_builder/plugin_scaffold.py) 新增仓外 `vfx-init <out_file> --preset <burst_sparks\|smoke_plume\|hit_flash\|weapon_trail>` 预设生成 CLI（遵守 ADR-0022 仓内拒载，缺 `nova_vfx_cook_cli` 时回退确定性纯 Python 生成器），并由 [test_e2e_scaffold_game.py](../tools/project_builder/test_e2e_scaffold_game.py) 验证 `vfx-init` → `vfx-preflight` → `check` → `export` 全链路；Wave 6 进一步在 [dev_watch.py](../tools/project_builder/nova_builder/dev_watch.py) 接入受影响 `vfx/*.effect.json` 定向增量预检与结构化发射器/预算/环路诊断（`vfxPreflight`，[test_dx_workflow.py](../tools/project_builder/test_dx_workflow.py)）。启用内置画布时，显式采样器限定为 `nearest` 或 `linear`，Quad 的管线可用 `quad`，Trail 可用 `mesh` 或 `trail`。纹理键解析到内置图或项目图集中唯一的原始 PNG 路径，同号换图不重启发射器。显式排序组保持原值，默认组按画序规则分配。 |

**成本核算**　当前更新按槽、发射器、活粒子、拖尾点、实际遍历的爆发配置与事件数计费，初始化项为 min(请求数, 可用数)。满池不能按请求粒子数估算循环。每视口另计可见数据、排序、提交和覆盖像素。简单条带 T ≥ 2 时有 2T 个顶点与 6(T−1) 个索引，断带按连续段求和。新增 GPU 路径需单列驻留、访存、提交和画面成本。

**验收反例**　[换池回归](../engine/vfx/tests/test_vfx_data_loader.cpp) 在同一世界、同一槽位依次覆盖满池、换池分配失败、继续步进、成功重建、旧句柄销毁和显式关停后重开。基线有 9 条断言失败，修复后 Release WASM 的 `nova_vfx_data_tests` 4 组 641 项均通过，泄漏为零。下列整体验收仍按[交付总表](engineering/PRODUCTION_READINESS.md)执行。

1. 在 Runtime2D 项目中以资产配置移动拖尾与命中爆发。固定输入、种子和采样步，只改发射器颜色重新烘焙，按 [ADR-0024](adr/0024-four-platform-delivery.md) 分别核对 Web（桌面与移动浏览器同一 WebGL2 制品）以及 Windows、Android（GLES3/Vulkan）、iOS 正式交付制品的包内摘要与实际回读像素。坏配置保留旧效果，修正后再次触发成功。
2. 多实例同时耗尽粒子池与拖尾缓冲，核对生成、存活、丢弃与回收数。暂停恢复后世界拖尾连续，切关或重开后无残影且旧句柄失效。步进失败须报告且不累加成功步数。
3. 双视口交叠透明粒子与 UI 裁剪区，核对合批前后画序及边界像素。预先固定各档预算，分列剔除数、批次、上传字节、峰值内存及模拟、提取、绘制和整帧 P95 与最大值，保留超预算帧。
4. 以 0、1、4 步交替运行，叠加零间隔多轮爆发、同一步大量死亡、深度超限和单视口完全离屏。对照未剔除组的存活数、随机状态和下一次入屏像素。按[性能预算](engineering/PERFORMANCE_BUDGET.md)在移动浏览器连续运行至少 30 分钟，循环切关、换档、前后台和设备恢复，保留资源斜率、温升、丢帧和失败样本。

## 目录特效图像的归还

运行时从宿主借用 `LiveVfxImage` 的纹理视图。消费者按世界、实例、播放代次与设备代次读取，不能自行销毁或重复归还底层纹理。重置时先失效外部视图，再通过对应宿主的释放入口归还。已转交的资源由设备等待最后一次使用及相关绑定结束后回收。被拒绝且尚未转交的资源仍由原所有者保留。调用方提前销毁借用句柄会破坏后续换代。

主视口准备一次，插入骨架的 GPU 图像与其他视口及 UI 镜像共享该步结果。零步重绘不能重复模拟。CPU 回退、Null 设备的引用和失败重试、真机设备执行分别留证。测试顺序参见 [Spine 插层](architecture/presentation/spine.md)及 [RHI 实现](../engine/rendering/rhi/device/device_base.cpp)。
