# 01 自研特效与粒子实施拆解

[工作台账](presentation-work.md)负责负责人、独占范围、前置和状态。[五阶段计划](presentation-plan.md)负责跨功能交接。下文是包内执行次序，字母只表示交付顺序，不增加工作包、独立版本或验收编号。按 [ADR-0030](../docs/adr/0030-pre-release-iteration.md) 直接替换消费方。尚未实现的工具和目标在交付时补真实命令，不用计划名冒充可运行命令。

## 1. 从一份源输入开始

用[四节点工程](../docs/architecture/presentation/effect-asset.md)做纵向样本。源效果 ab00000000000001，种子 424242，120 Hz，挂点 (120t,0)。对照 [Unity 与团结调研](../docs/architecture/presentation/particle-research.md)、[功能矩阵](../docs/architecture/presentation/vfx.md) 和[专项复测](../docs/engineering/VFX_ACCEPTANCE.md)。第一份资产覆盖一条交付链。未覆盖的模块在同一 P 包增加夹具并扩展本代协议，不能把四节点通过写成全部功能完成。

| 包内交付 | 实施、输出与复测 | 交给谁 |
| --- | --- | --- |
| P00.a | 在台账的 contracts 目录登记本代空目录、单节点、四节点、损坏目录和混搭摘要。列出源文件、许可、编译器、宿主、输入时序与目标。给出两次隔离构建的可比范围，签名时间等非确定部分单列 | P01 用规范输入，P02 用布局夹具，P03 单独核材料 |
| P00.b | 预登记容量、重演窗口、测试像素与误差、峰值并发和设备矩阵。验收按 Web 桌面及移动、Android GLES3 与 Vulkan、Windows D3D12、iOS Metal 分行。缺机只标未测 | V00 冻结基础成本，V01/V12 指定对照组 |
| P01.a | 在 presentation/contract 定义资产身份、完整事实键、结构引用、控制表、首错、静态与动态结果。产出字节样本、重复与冲突键、空目录和同号错布局向量 | P04、05、07、08、21 只消费该声明 |
| P02.a | 改[运行时着色器入口](../engine/runtime_2d/renderer_shader_v2.inc)及渲染读端，冻结一个目标容器的用途、顶点输入、阶段访问、资源区间、颜色目标和可选计算段。检查步长、整数位宽及槽冲突 | P06、08、11 和 P18 各自复用拒绝向量 |
| P04.a / P05.a | P04 产出世界、组件与挂点代次测试树。P05 用相同输入验证成功前缀、失败步重试、零增量转交和控制双页。让四步发满 256 条，再令第二步失败 | P12 只依赖值快照，P21 复用首错位置，P23 才接正式 Kernel |

## 2. 先交 CPU 参照与离线工具

| 顺序 | 具体工作 | 退出反例 |
| --- | --- | --- |
| P07.a | 在 engine/asset 校验 NPAC 条目、NBL1 外封、非零 GUID、类型、依赖闭包和租约。PrefabTree 走本代组件映射，NSM1 子图引用 NAT2 像素页。SPN1 专有内容只交已准入的 P03 私桥 | 相同低字不同高字、错误页、悬空依赖和未知必需类型均可定位，释放所有临时租约 |
| P12.a | 修改 [VFX 构建](../engine/vfx/CMakeLists.txt)显式源清单。分离宿主解析与编译、运行时只读验证、CPU 模拟和可选 analytic/compute 构建片段。由后两目录自行列源，不让 P17 与 P19 争写父清单。根注册归 P23 | 独立构建不引用未交付目录，运行时不得链接宿主 JSON 工具。关闭扩展查链接图 |
| P12.b | 在 [VFX 数据层](../engine/vfx/data/vfx_data_loader.hpp)实现[扫描、编译与读回](../docs/architecture/presentation/effect-cook.md)。编译器做原值校验、档位展开、依赖组、运动语义、曲线积分和容量证明。输出 NEF1 正文、依赖及诊断。先用冻结反射向量，后用 P08 真反射 | 非有限值、父节点 99、重复输出、循环、索引溢出、错布局均定位到原字段或字节。读回后同一计划摘要相等 |
| P12.c | 改 [emitter](../engine/vfx/emitter.hpp)、[列存储](../engine/vfx/particle_buffer.hpp)和[系统](../engine/vfx/vfx_system.cpp)。按组建池、预热、速率和距离积分、爆发、稳定回收、死亡快照、有限级联和分通道随机。分离出生、模拟、输出与租约 | 对照 0、1、4 子步，31、32、33、60、62、90、92 局部步。单线程与分片顺序一致，满池新增不消耗出生序号。第 65 条死亡事件和第 65 条脚本命令分别验丢弃与步失败 |
| P12.d | 交计划选择表、只读 CPU 抽取、直接与间接输出视图、排空判据和设备恢复输入。用注入能力测 Auto、CpuOnly、ForceGpu。所有未实证 GPU 变体保持关闭 | 混合组最后一个失败时零部分发布。跨世界复用、晚到取消与重复重绘均无重复发射 |
| P09.a | 等 P04、07、08、12 交回后由 [Baker](../tools/asset_baker/nova_baker/cook.py)按扫描结果解析依赖，再调用同一原生编译器。封装一次，读回一次，最后发布目录。工具缓存纳入输入、闭包、工具和目标摘要 | Python 不另写效果语义。改末纹理后缓存必须失效，损坏载荷不能激活。两次干净构建比对规范正文与目录 |

## 3. 并行准备图形路径

P06 与 P08 均等 P01、P02。P11 消费两者，P17 还要 P12。P18 与 P17 可以并行。按 [P17 技术设计](../docs/architecture/presentation/particle-analytic.md)和 [P18/P19 设计](../docs/architecture/presentation/particle-compute.md)分开取证。

1. **P06.a 能力与双流。** 在 RHI 和后端报告 VS、FS、合计纹理单元、顶点属性、整数解释、步率、缓冲偏移和实际可采样格式。核对 [WebGL2 VAO](../engine/rendering/rhi/backends/webgl2/webgl2_commands.cpp)按段首偏移区分。修正 [GLES3](../engine/platform/gles3/gles3_device.cpp)按布局选实例命令，测 0、1、2 实例和切回普通布局。
2. **P08.a 生成。** 改[反射](../tools/shader_compiler/nova_shader/reflection.py)、内建用途及编译脚本。输出双流布局、曲线纹理、材质参数与实际后端反射。P08 交最小诊断着色器与接收模块源片段的编译入口。P17 的正式解析源放 engine/vfx/analytic，P19 的内核与消费端放 engine/vfx/compute。模块不写公共内建清单。
3. **P11.a 画序。** 先用合成槽测试 [Graphics2D](../engine/rendering/renderer_2d/graphics2d.cpp) 和 [Batcher2D](../engine/rendering/renderer_2d/batcher2d.cpp)。20 B 几何流与 64 B 出生流分别绑定，48 B 普通实例独立。把遮罩或异材质插在两段之间，断批不乱序。验证最后一段预留失败不提交半个角色。
4. **P17.a 解析。** 接出生页、年龄、整数通道、曲线页和有序抽取，先 Quad 再 Mesh。冻结出生页只改时间，核对位置和颜色。跨页复用等待最后读者。用视口 2 完全裁掉、缺曲线槽、错误整数解释验证选路。交回 [画布适配](../engine/runtime_2d/vfx_canvas_output.cpp)及无 Compute 的可重建快照。
5. **P18.a 设备。** 从[命令流](../engine/rendering/rhi/commands/command_stream.hpp)、[资源状态](../engine/rendering/rhi/sync/resource_state.hpp)、[设备](../engine/rendering/rhi/device/device.hpp)到[帧管线](../engine/rendering/core/render_pipeline.cpp)依序接存储访问、通道外调度、直接绘制、单条间接、异步摘要和完成前缀。扩展 tools/shader_compiler 对同一容器的计算用途支持。真实调度 65 项、每组 64，验末元素和两侧哨兵。分别破坏绑定、屏障、间接范围与最后一段提交。
6. **P19.a 驻留更新。** P15、17、18 全部交回后接手画布适配，按更新、扫描、压紧、子事件、补生、尾迹和按视图生成结果的顺序接通。用存活位 1010、容量 4、新增 3 验证出生序列 0、2、4、5。直接和间接分别复核。每子步写排空锁存，延迟两轮确认，重复回执和设备重建不多发通知。

## 4. 项目装配、验证和交接

| 任务 | 消费关系和落点 | 必交证据 |
| --- | --- | --- |
| P03、10、13–16、20 | P03 验证官方 Spine 供应商配对。P10 只写表现属性，P13 交相机和 RT，P14 交精灵槽，P15 提供条带与动态几何 CPU 向量，P16 交骨骼姿态。P20 先接 RmlUi 色片，真实角色另等 P16 | 主相机和预览各一次绘制、一次模拟。关闭窗口、换装和角色回池后无残留。无 Spine 的基础集不得计 V15 |
| P21 | 修改[世界接口](../engine/runtime_2d/script_world_api.hpp)、解释桥、Nano 模块与宿主生成模板。用相同声明重生成全部调用，不保留操作号兼容层 | 两端非法缩放、零键、容量和时序错误的首错位置一致。编码通过与实际播放分列 |
| P22 | 按[质量方案](../docs/architecture/presentation/quality.md)记录请求和实际路径、排除原因、出生上传、常驻、可见、空绘制、填充、GPU 缺测、回收与切档 | 正确性抓取、性能采样和 Shipping 分开。缺 GPU 计时不能填零。记录上限、分布、最大帧与原始失败样本 |
| P23.a | P20、21、22 交回后，在台账范围接 [Builder](../tools/project_builder/nova_builder/pipeline.py)、Web 与 Native 模板、根构建和测试注册。只使用 P17 确认快照。若与 P19 写入同一工作区影响构建，先固定输入再串行重建 | 本代显式空目录、单节点与四节点均能独立导出。无单节点专用加载器。破坏最后一个依赖拒启，修正后可播 |
| P23.b | [逻辑提交](../engine/runtime_2d/runtime_app_sim.cpp) → [装配](../engine/runtime_2d/runtime_app_ui_assets.cpp) → [提取](../engine/runtime_2d/runtime_app_render.cpp)。按[运行协议](../docs/architecture/presentation/particle-runtime.md)拆开事实与表现，删除固定步里的设备依赖 | 已确认请求、画面、回执和指纹全链匹配。池满、低档、无头和呈现失败不改变逻辑结果。未接 Compute 时在历史依赖组强制 GPU 须拒绝 |
| P24 | P16、19、23 均交回后，合并真实角色与增强档。按设备实证开放路径，重新导出共同子集和增强组合。复跑 P20、23 的角色分支 | 分别核对 Auto、强制拒绝、主动降质和恢复。不能用 CPU 路径的正确结果证明 Compute 已运行 |
| P25 | 独立读取冻结输入，在仓外重建并复跑 [V00–V17](../docs/engineering/PRESENTATION_ACCEPTANCE.md)。逐平台列首差、可复现命令、环境、输入与产物摘要、命令捕获、回读和下一次成功操作 | 缺设备或许可保留未测或阻塞。回原包修正后重建所有受影响消费者。保留失败输入与历史证据，不设前代工程启动项 |

**首次派工**　先执行 P00.a 和 P00.b。P01、P02、P03 独立拿到相应输入即可按台账开工。每包使用[协作规程](../docs/engineering/COLLABORATION.md)登记准确文件和设备，按[测试指南](../docs/engineering/TESTING.md)记录实际命令。测试随包交付，不能等到 P25 才补。
