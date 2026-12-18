# RFC-0016 二维游戏表现与运行时集成

状态：In Review

2026-12-18 · 集成负责人 `pres-lead-1218` · [已定选型 ADR-0029](../adr/0029-presentation.md) · [执行计划](../../specs/presentation-plan.md) · [任务台账](../../specs/presentation-work.md) · [验收矩阵](../engineering/PRESENTATION_ACCEPTANCE.md)

本提案把既有渲染、资源和脚本接口接到一个真实调用方。闭环目标是让两名可换装角色交叉移动，武器从手部挂点发射带拖尾的技能，使用离屏纹理在受裁剪的 RmlUi 窗口中展示，暂停、换装、关窗、设备恢复后能再次播放。角色规则与内容由仓外工程提供。本文及专题是待实施设计，未授予源码写权。各模块负责人在 P00 冻结输入、公开契约和反例前评审，产品放行仍为 BLOCKED。

## 先按使用场景读

- **特效为什么这样自研**　[Unity 7 内置粒子、VFX Graph、团结 Infinity 研究与功能决策](../architecture/presentation/particle-research.md) → [可复算的复合效果资产](../architecture/presentation/effect-asset.md) → [模拟与解析式 GPU](../architecture/presentation/vfx.md) → [Compute 页、扫描与屏障](../architecture/presentation/particle-compute.md)。GPU 实例化、初值求值和设备内状态更新分开验收。
- **一帧如何协同**　[双角色、武器、烟雾与离屏预览](../architecture/presentation/frame-walkthrough.md)从现有提交位置走到局部第 32 步和第 92 步，包含画序、命中、混合数值、故障与恢复。
- **项目怎样调用**　[跨资源目录](../architecture/presentation/asset-catalog.md)定义依赖与版本，[表现脚本双桥](../architecture/presentation/script-bridge.md)给出操作、回执与调用示例，[离屏后端](../architecture/presentation/target-backends.md)追踪附件、读回和退役。
- **哪些语义要复现**　[Unity 7 逐项运行对照](../architecture/presentation/unity-reference.md)覆盖 02、04–12，03 见[两库行为对照](../architecture/presentation/tween.md)。以下各专题的格式、位宽、API 拼写和试算值均为候选，按 P00–P02 冻结，未生效的内容不得回填为现行 API。

## 1. 决定与范围

前两位编号严格取自本轮「还需要重点讨论的 12 个问题」，区别于先前的 F 编号。13、14 是本次新增，15、16 是已有选型的接入契约。下表是技术入口，右列表示最小可观察结果。完整功能和失败条件随各专题交付。

| 编号 | 技术契约 | 对照与交付结果 |
| --- | --- | --- |
| 01 | [自研 Effect 与粒子](../architecture/presentation/vfx.md) | 统一资产、发射计划、曲线与实例，按依赖组选择 GPU 解析、Compute 或 CPU，保留严格模式 |
| 02 | [材质与 Shader](../architecture/presentation/material.md) | 共享材质、实例参数、覆盖块、Shader 变体与自定义着色，明确断批原因 |
| 03 | [属性补间](../architecture/presentation/tween.md) | 以 PrimeTween 的容量和执行模型、DOTween 的组合与生命周期语义为候选参照，实测后冻结 |
| 04 | [组件体系](../architecture/presentation/components.md) | 多组件、层级激活、查找、世界变换和批量读写 |
| 05 | [Sprite 与 Atlas](../architecture/presentation/sprite.md) | 统一子图身份、图集晚绑定和批量绘制，重排不改脚本 |
| 06 | [排序与组合](../architecture/presentation/order-mask.md) | 嵌套分组、轴向排序、稳定平局、Slot 插层与透明次序 |
| 07 | [Mesh、Trail、Ribbon、Line](../architecture/presentation/geometry.md) | 不同采样与寿命共享动态几何，允许脱离与余尾 |
| 08 | [遮罩与裁剪](../architecture/presentation/order-mask.md) | Sprite Mask、矩形、模板和软遮罩，约束嵌套及降级 |
| 09 | [Prefab 与表现资源](../architecture/presentation/components.md) | 嵌套、变体覆盖、异步、引用重映射、池化复用 |
| 10 | [相机与背景](../architecture/presentation/camera-target.md) | 多相机、跟随、阻尼、震动、投影换算与视差循环 |
| 11 | [时间与事件](../architecture/presentation/time-events.md) | 固定步、表现、UI 与实例时间，暂停、追帧、回放、回调重入 |
| 12 | [质量分级与诊断](../architecture/presentation/quality.md) | 区分硬件、已编译路径、运行状态与质量等级，按目标复测 |
| 13 | [RenderTexture 与离屏合成](../architecture/presentation/camera-target.md) | 相机输出可采样，角色组整体渐隐，跨帧依赖与异步读回 |
| 14 | [动态二维绘图](../architecture/presentation/geometry.md) | 线、路径、圆弧、扇形、环、多边形、渐变等运行时绘制 |
| 15 | [官方 Spine 与挂点](../architecture/presentation/spine.md) | 世界与 UI 共用同次姿态，骨骼定位和 Slot 插层分开 |
| 16 | [RmlUi 接入](../architecture/presentation/rmlui.md) | 同一布局树接纳动态表现与离屏结果，销毁后旧请求失效 |

**范围外**　独立 Flipbook、Light 2D 与阴影、Tilemap、二维物理与碰撞、导航、后处理、编辑器与 Unity 转换插件、自研骨骼动画。已有 SubUV、图集和离线构建按原契约保留。离屏合成不增加全屏特效链。Text2D、飘字业务和血条系统未获追加，沿用现有文字能力。保持 [ADR-0022](../adr/0022-showcase-regression.md) 对内置工程的退出决定。

## 2. 行为对照如何落到 Nova

02、04–12 以 [Unity 7 Beta](https://unity.com/releases/editor/beta) 指定功能的运行结果为准。基线记录为 7000.0.0b2 公告和 7000.0.0b1 本机包源码，前者不能由后者代测。在同一安装版 Player 留存序列、像素和边界样本后才可声明该版对齐。锁版本、包摘要、图形 API 和输入。对比单为每项记录参考输入、结果、Nova 结果、允许差异及原因。没有公开保证的顺序采用稳定规则。不同平台不支持的功能测试拒绝或声明的等价路径。不得推断 Unity 私有实现、承诺 API 二进制或资源文件互读。

- **对象和数据**。参考 [GameObject.GetEntity](https://docs.unity.com/en-us/engine/7000.0/script-reference/unityengine/gameobject/getentity) 与 [批量精灵](https://docs.unity.com/en-us/engine/7000.0/script-reference/unityengine/graphics/renderspriteinstanced)。保留组件式控制和无独立场景实体的批量提交。Unity 一次实例绘制按整组剔除排序，Nova 先按空间、画序与裁剪切段。批大小按设备和现有缓冲预算决定。
- **绘制和生命周期**。参照 [SortingGroup](https://docs.unity.com/en-us/engine/7000.0/script-reference/unityengine/rendering/sortinggroup)、[RSUV](https://docs.unity.com/en-us/engine/7000.0/manual/materials-and-shaders/shaders/renderer-shader-user-value/intro) 与 [UI 断批诊断](https://docs.unity.com/en-us/engine/7000.0/manual/uitoolkits/uielements/uie-test-ui/profile-ui/profiler-details-module-reference)。Nova 的所有输出都服从同一套画序和租约。在同一帧禁用再启用、切图、换材质、移除遮罩后复查真实像素。
- **技术选择**。全 CPU 可作算法对照，无法实现 GPU 优先。仅 Compute 无法覆盖 WebGL2、GLES3.0。选用分组编译计划，代价是多端数值和恢复验证。Infinity 仅参考数据组织，不能继承跨透明系统无序的限制。03 复现经冻结的语义，避免引入托管运行时。15 保留第三方私桥，16 复用原 RmlUi，均不另建独立绘制后端。

## 3. 数据从哪里来，何时可见

| 阶段 | 生产者 → 消费者 | 发布单元与失败边界 |
| --- | --- | --- |
| Cook | 项目、Asset Baker、Shader 工具 → Project Builder | 资源依赖闭包、部件稳定 ID、目标能力和可执行变体共同校验。错配时拒绝激活，修正后从源重建 |
| 装配 | Builder → Asset、Scene、Runtime2D | 解析有界目录，按依赖顺序取得租约，绑定组件、挂点、布局及脚本字段。候选全部可用再切换 |
| 固定步 | 脚本、Scene → 提交后的表现请求 | 预留确定性事实容量。FixedUpdate 仅提交候选结构，PostUpdate 全部成功才对外发布。失败按 [ADR-0018](../adr/0018-failure-recovery.md) 恢复或隔离 |
| 表现更新 | 时钟、Tween、Spine、挂点、VFX → 只读帧数据 | 依序取已提交状态、表现属性、骨骼姿态、挂点矩阵、发射和轨迹样本。UI 使用未缩放时间。每实例每次只推进一次，采样结果可多视口消费 |
| 视口抽取 | Camera、Scene、RmlUi → Renderer2D | 确定目标、画布、组、局部顺序与裁剪，按视口单独裁减。渲染回调不修改对象。离屏先写后读，禁止同子资源反馈 |
| 帧提交 | Graphics2D、Batcher2D → RenderCore、RHI | 按连续兼容项编批。显式声明上传、计算、读写、复制及附件依赖，整帧预检后提交。失败不重放已确认逻辑事件 |
| 完成 | 设备和快照读者 → 资源池 | 回调带会话及代次。读者退出、相应围栏和必要呈现完成后再复用。设备重建后旧视图必失效 |

按[总纲 §5](../architecture.md)由运行壳或专用桥连接模块。Scene 不加载 Spine 或 GPU，Renderer2D 不反查实体、UI 或脚本，RHI 不解析特效资源。Headless 消费同一逻辑事实但不执行表现。Worker 只读冻结输入，输出按稳定键合并。无工作线程时同一分段任务在归属线程运行。

## 4. 同代脚本、资源与工程重建

**身份**　资产用非零 64 位 AssetGUID，持久化为 16 位小写十六进制。实体引用用 EntityUUID，组件额外带稳定局部键。瞬时句柄携带完整 WorldKey、局部槽及代次，越会话校验 session。异步请求再带请求号、程序版本、源资产版本和目标租约，绘制资源另验设备代次。释放先撤销可见句柄，再延迟归还存储。不得以名称、指针或池下标单独识别实例。

**资源**　[项目生成器](../../tools/project_builder/nova_builder/pipeline.py)和[Baker](../../tools/asset_baker/nova_baker/registry.py)统一重建目录，脚本跨 JS 边界传十六进制串或高低字。目录类型显式映射到[运行时类型](../../engine/asset/asset_manager.hpp)。拒绝退役动画字段、零资产键、错配布局或依赖。单个发射器也使用一个节点的 Effect。

**脚本**　[世界接口](../../engine/runtime_2d/script_world_api.hpp)由同一操作表重建。固定步只验证逻辑引用、静态声明与值域和容量，成功发布事实后在表现轮申请实例与回执。查询只看已提交快照，回调内操作写下一轮。暂停时独立 UI 走表现队列。同代脚本热换核验稳定 ID 与类型，静态档不引入解释回退。

### 脚本到运行壳的交接

P01 固定消息和值类型，P21 为解释和 Nano 生成相同语义，P23 装配具体服务并跑真实工程。下表是待评审的操作集合。类型、错误与容量先写双端对照夹具，再冻结函数名、编号和二进制布局。

| 操作族 | 写请求的最小输入 | 提交后读取与反例 |
| --- | --- | --- |
| 创建与装配 | 世界、源资产键、父引用、组件局部键、初始变换、覆盖列表、作用域 | 用请求号查询待处理、成功句柄或失败原因。批内新对象用局部引用，禁止将候选槽泄露到后续帧。父节点回收时拒绝迟到装配 |
| 角色与技能 | 实例、轨道或发射组、动作键、挂点、坐标空间、时钟来源、播放选项 | 返回播放代次、可访问挂点和只读姿态。按同一快照解析武器位置与插层。重播前的完成通知不能终止当前实例 |
| 属性与绘制 | 目标、字段稳定 ID、值类型、材质索引、覆盖或清除动作，绘图另附有界点列和样式 | 查询已提交属性、资源版本、数量及不足容量。指针与脚本临时数组不跨调用保存，末项失败拒绝整批 |
| 相机、离屏与 UI | 相机引用、逻辑目标、尺寸、用途、文档槽、绑定版本 | 取最近有效矩阵和显示令牌。回读异步完成，缩放、关闭、设备丢失或销毁后旧票据失效。脚本不持有 GPU 句柄 |
| 停发与回收 | 实例或作用域、动作、播放代次、保留余尾选项 | 停发后可查剩余实例，取消立即使句柄失效。旧句柄重复释放只返回失效结果，不能释放复用者 |

以一次技能为例。脚本在步 T 暂存右手特效，失败步不产生票据对应的有效实例。步成功后以当帧已发布姿态定位发射点，主视口与预览复用一份实例数据。关窗解除 UI 订阅与目标租约，世界技能继续。随后释放角色，按配置让已脱离的余尾自然到期。重开同名预览必须取得新绑定，旧回读不能送达新文档。全程对照请求号、事件键、生成序号与资源退役，作为 V17 的正向轨迹。

### 目录、接口与素材版本闭包

P01 冻结目录与消息的逻辑字段，P02 冻结目标用途和着色器反射，P07 校验外层与正文之间的版本关系。P09 按资产依赖构建，P23 将工具结果、程序集、材质变体和项目清单放在同一版本集合。切换之前先验证当前目标可执行的每一个必需组，任何一个布局缺失都保留旧目录。私有载荷的局部编号永远不能替代全局资源键。

**迭代规则**　按 [ADR-0030](../adr/0030-pre-release-iteration.md) 同步替换目录、命令、解释桥、Nano、Player、宿主、[Shader 容器](../architecture/SHADER_PACKAGE.md)及调用方，重新生成全部产物。关闭功能也要显式空目录。每个目标只认本代契约，身份错配在激活前拒绝。运行中候选失败保留活动集合，首次启动无可用集合则拒启。详见[运行协议](../architecture/presentation/particle-runtime.md)与[粒子拆解](../../specs/vfx-plan.md)。

## 5. 评审与退出

当前基线、任务依赖和未交回路径见[台账](../../specs/presentation-work.md)。每个专题均需提供正常、拒绝、恢复与下一操作记录。首轮审查明确官方 Spine 版本与分发条件、Tween 对照版本、统一容器的计算用途、离屏格式支持和分档预算。未证实的路径不参与 Auto。保留 CPU 路径、RmlUi 与无扩展核心的独立验收。遇到差异先锁住最小输入并对照[验收矩阵](../engineering/PRESENTATION_ACCEPTANCE.md)，有意改变行为或预算需另行记录决定。只有项目负责人已确认的方向进入 ADR，本文未完成实现评审。
