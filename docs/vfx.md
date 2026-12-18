# 统一特效系统规范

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

**现状**　[FX-01 至 FX-05](../tests/vfx2d/evidence.md) 覆盖模块和 NullDevice。[十万粒子压力测试](../tests/vfx_stress/evidence.md)仅计 CPU 更新，Node 单步峰值 118.842 ms 尚未归因。[Runtime2D](../engine/runtime_2d/runtime_app.cpp) 已提取精灵与拖尾，[单发射器入口](../engine/runtime_2d/runtime_app_ui_assets.cpp) `LoadVfxEmitterJson` 固定选 High。同文件的 `LoadVfxEffectJson` 已接受多发射器与质量参数，Web 和原生导出仍调用单发射器入口。[WIRE-04 复核](HANDOFF.md)覆盖桌面 Web 恢复首帧。正式工程多发射器、移动浏览器降级与长稳仍待验。

### 18 实施决定

沿用 [DATA-06、WIRE-04 与 SUST-02](../specs/009-industrial/work.md)。模拟归 VFX，关卡、项目档位与设备切换由 Runtime2D 协调，视口与画布输出落在 [VFX 画布适配器](../engine/runtime_2d/vfx_canvas_output.cpp)。下表记录实施起点，改造后按 §1–4 重新验收。

| 已实现的边界 | 容量、时序及失败行为 |
| --- | --- |
| [数据加载](../engine/vfx/data/vfx_data_loader.cpp) | JSON 上限 256 KiB，单发射器最多 1,000,000 粒子。多发射器资产最多 16 个发射器，每个最多 8 条爆发配置、每条曲线 8 键、4 个输出。先校验原始配置，再套质量档、容量上限并重编译。Runtime2D 先建候选再替换，坏数据或实例池已满时保留旧效果。格式上限不代表设备预算。 |
| [实例池与更新](../engine/vfx/vfx_system.cpp) | Runtime2D 配置 16 个实例槽。换池候选失败保留活动状态，代次耗尽拒绝复用。现行发射器独立 PCG32，死亡用末项填洞，更新采用先速度后位置的积分。只初始化剩余容量可接纳的数量，超额汇总为 droppedSpawns。已暂存和消费死亡事件，有队列和深度限制。 |
| [固定步](../engine/runtime_2d/runtime_app_sim.cpp) | 现行 StageEffectTransform、PrepareFixedStep 可让步失败，已有提交与撤销路径。目标将显示模拟移出权威提交，保留确定性命令检查和失败步撤销。 |
| [提取](../engine/runtime_2d/vfx_canvas_output.cpp) | [Runtime2D](../engine/runtime_2d/runtime_app_render.cpp) 已启用视口粗剔除。Quad、Trail 具备 CPU 输出。现行 Auto 实际使用 CPU，ForceGpu 返回不支持，不能用枚举或空录制成功作为 GPU 证据。 |
| 导出 | [Web 模板](../templates/web/runtime2d_main.cpp.tmpl)和[原生生成器](../tools/project_builder/nova_builder/native_runtime.py)仍接单节点入口。随生产端一起切换唯一目录和编译计划，删除隐式默认与分叉入口。 |

**成本核算**　当前更新按槽、发射器、活粒子、拖尾点、实际遍历的爆发配置与事件数计费，初始化项为 min(请求数, 可用数)。满池不能按请求粒子数估算循环。每视口另计可见数据、排序、提交和覆盖像素。简单条带 T ≥ 2 时有 2T 个顶点与 6(T−1) 个索引，断带按连续段求和。新增 GPU 路径需单列驻留、访存、提交和画面成本。

**验收反例**　[换池回归](../engine/vfx/tests/test_vfx_data_loader.cpp) 在同一世界、同一槽位依次覆盖满池、换池分配失败、继续步进、成功重建、旧句柄销毁和显式关停后重开。基线有 9 条断言失败，修复后 Release WASM 的 `nova_vfx_data_tests` 4 组 641 项均通过，泄漏为零。下列整体验收仍按[交付总表](engineering/PRODUCTION_READINESS.md)执行。

1. 在 Runtime2D 项目中以资产配置移动拖尾与命中爆发。固定输入、种子和采样步，只改发射器颜色重新烘焙，按 [ADR-0024](adr/0024-four-platform-delivery.md) 分别核对 Web（桌面与移动浏览器同一 WebGL2 制品）以及 Windows、Android（GLES3/Vulkan）、iOS 正式交付制品的包内摘要与实际回读像素。坏配置保留旧效果，修正后再次触发成功。
2. 多实例同时耗尽粒子池与拖尾缓冲，核对生成、存活、丢弃与回收数。暂停恢复后世界拖尾连续，切关或重开后无残影且旧句柄失效。步进失败须报告且不累加成功步数。
3. 双视口交叠透明粒子与 UI 裁剪区，核对合批前后画序及边界像素。预先固定各档预算，分列剔除数、批次、上传字节、峰值内存及模拟、提取、绘制和整帧 P95 与最大值，保留超预算帧。
4. 以 0、1、4 步交替运行，叠加零间隔多轮爆发、同一步大量死亡、深度超限和单视口完全离屏。对照未剔除组的存活数、随机状态和下一次入屏像素。按[性能预算](engineering/PERFORMANCE_BUDGET.md)在移动浏览器连续运行至少 30 分钟，循环切关、换档、前后台和设备恢复，保留资源斜率、温升、丢帧和失败样本。
