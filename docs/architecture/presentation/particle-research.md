# 01 自研粒子前置调研与功能决策

[RFC-0016](../../rfc/0016-presentation.md) · [可编译效果的设计样例](effect-asset.md) · [运行时算法](vfx.md) · [状态式 GPU 细案](particle-compute.md) · [V01、V12](../../engineering/PRESENTATION_ACCEPTANCE.md)

## 1. 先把三个问题拆开

一个有 8,192 个活粒子的技能，CPU 是否逐个算运动，CPU 是否逐个重写绘制数据，GPU 是否一次画很多粒子，是三件可以分别测的事。再问一个二维问题，火花能否在角色身体之后、手掌之前出现。仅以 Draw Call 少判断技术路线，会漏掉模拟、上传和画序。

本轮选择**一份项目效果描述，离线生成多个可执行计划，按发射器之间的数据依赖选路**。普通二维效果优先用 GPU 顶点阶段求值。历史相关的效果在增强平台用 Compute，保留等价 CPU 实现。下列厂商机制均来自公开资料。Nova 取舍和算例是评审输入，不能当作已测性能。

| 证据范围 | 可复核事实 | 本轮不据此推定的内容 |
| --- | --- | --- |
| [Unity 7000.0 Beta](https://unity.com/releases/editor/beta) 与 [7000.0 粒子手册](https://docs.unity.com/en-us/engine/7000.0/manual/visual-effects/particle-systems) | 以 7000.0.0b2 为目标 Player，内置系统和 Visual Effect Graph 分开对照 | b1 本地包不能给 b2 签验收。内置引擎的私有内存表、执行顺序与线程数无公开保证 |
| [Visual Effect Graph 17.7.0](https://docs.unity3d.com/Packages/com.unity.visualeffectgraph@17.7/manual/Contexts.html) | 按包文档核对上下文、GPU 事件、批量和设备要求 | 工程中启用 URP 不等于已安装、启用或验证该包 |
| [团结引擎 1.11.3 公告](https://unity.cn/editor1-11-3/release-note) 与 [Infinity 1.5.0 包手册](https://docs.unity.cn/cn/Packages-cn/cn.tuanjie.infinity@1.5/manual/) | 引擎公告涉及 Infinity 的 GLSL 体积和烘焙风场修复。具体机制以下述包文档为准 | 引擎版本、手册版本和项目最终解析出的包版本分开锁定。未取得同版 Player 原始样本 |

## 2. Unity 7 内置粒子系统

参照[组件模块清单](https://docs.unity.com/en-us/engine/7000.0/manual/visual-effects/particle-systems/particle-system-modules)、[ParticleSystem API](https://docs.unity.com/en-us/engine/7000.0/script-reference/unityengine/particlesystem)、[作业接口](https://docs.unity.com/en-us/engine/7000.0/manual/visual-effects/particle-systems/particle-system-job-system-integration)与[渲染器实例化开关](https://docs.unity.com/en-us/engine/7000.0/script-reference/unityengine/particlesystemrenderer/enablegpuinstancing)。

1. **面向使用者的组织方式。** 一个系统有统一的播放时段、粒子容量与模拟空间。发射以每秒、距离和爆发描述生成意图。出生形状与初速度、持续运动、外观变化、子发射和渲染按模块配置。对游戏项目，常见修改是改发射倍率、颜色或轨迹宽度。Nova 保留这种使用方式，模块由离线工具降低为定长字段、曲线索引与操作序列，运行时无需每粒子每步解释对象树。
2. **控制粒度。** 内置组件能播放、停止、清除、指定数量发射、快进以及读写粒子。Unity 7 的脚本作业可按整个系统、单索引、连续区间访问，主线程的 GetParticles 和 SetParticles 是另一种数据路径。Nova 暴露实例和发射器参数，CPU 调试档允许复制快照。若把同步读全粒子做成通用脚本契约，GPU 路径会被迫回读。因此生产脚本只取最近已提交的统计和已确认表现事件。
3. **模拟与绘制分界。** 打开粒子渲染器实例化还取决于支持的网格和 Shader 通道。它证明一次能提交多个实例，无法证明每粒子位置由 GPU 更新。对照时分别记录脚本/CPU 模拟、绘制准备、上传、绘制命令和 GPU 执行。不能把启用 Jobs 推导为所有模块固定单线程或固定多线程。
4. **选用的行为。** 停发继续消耗存量，清除立即撤销，按距离发射跨帧保留余量，有上限的 Burst 与连续发射共享容量。不同引擎的随机输入先比较范围和分布，固定参数用数值轨迹对照。Nova 三条路径共享自己的种子、出生序和采样边界。

## 3. Unity 7 Visual Effect Graph

[官方功能说明](https://docs.unity.com/en-us/engine/7000.0/manual/visual-effects/vfxgraph)把大规模粒子的 GPU 模拟作为使用场景。下列环节提取的是执行能力，不建设图编辑器。

| 可观察机制 | 对 Nova 设计的影响 |
| --- | --- |
| [上下文连接](https://docs.unity3d.com/Packages/com.unity.visualeffectgraph@17.7/manual/Contexts.html)将生成、初始化、更新与多个输出分开 | 生成请求是小量输入。初始化写初值，更新写状态，输出只读。颜色图元与拖尾共享一次更新，静态初值可跳过历史页 |
| [初始化](https://docs.unity3d.com/Packages/com.unity.visualeffectgraph@17.7/manual/Context-Initialize.html)区分粒子与条带并配置容量 | 首先由输出反推必需属性，单独为条带保留点历史。相同纹理不代表相同布局，导出计算最大活跃量、页数和临时区 |
| [属性按需存储](https://docs.unity3d.com/Packages/com.unity.visualeffectgraph@17.7/manual/Attributes.html)按后续读取决定保存哪些数据，输出阶段的局部结果不延续到下一步 | 从消费者逆向追踪属性，只在跨粒子、跨步或跨通道有读取时保留状态。只供材质使用的透明度可在顶点阶段现算 |
| [更新上下文](https://docs.unity3d.com/Packages/com.unity.visualeffectgraph@17.7/manual/Context-Update.html)有显式处理块、隐式位置/年龄处理、可变或固定时间和剔除条件 | 每列只有一个积分写者。Nova 由时钟先决定步数，零步不发射，重绘不加龄。到期比较使用自己的离散约定，禁止将 Velocity 与 Position 两个操作重复积分 |
| [GPU Event](https://docs.unity3d.com/Packages/com.unity.visualeffectgraph@17.7/manual/Context-GPUEvent.html)允许初始化或更新触发后继系统，并限制输入连接 | 将继承速度、死亡位置等依赖边合组，写有界设备队列。Nova 定义普通出生和级联的固定合并次序，不依赖线程到达顺序 |
| [同资产实例化](https://docs.unity3d.com/Packages/com.unity.visualeffectgraph@17.7/manual/Instancing.html)让多个效果实例共享批缓冲，新批会分配整批空间 | Nova 分离模拟页与画序段。共享模块布局和常量，可同时更新的实例合调度。记录空槽、扩容峰值及低占用开销，不因共用资产就越过遮罩合绘 |
| [VisualEffect 控制](https://docs.unity.com/en-us/engine/7000.0/script-reference/unityengine/vfx/visualeffect)提供属性、事件、重置和实例化控制 | 对照相同属性重复设置、重播与事件注入。Nova 参数按稳定字段 ID 比较，值和绑定版本均相同才跳过上传。命令事件即使负载相同也需按事件键独立处理 |
| [17.7 设备要求](https://docs.unity3d.com/Packages/com.unity.visualeffectgraph@17.7/manual/System-Requirements.html)要求 Compute 与存储缓冲，不支持 OpenGL ES | 这一条无法覆盖 Nova 的 GLES3 基础档和 WebGL2。P17 单独证明解析式 GPU 在不依赖 Compute 的情况下可用。P18 须验证存储写、顶点读和真实调度，不能只读版本号 |

**为何不把所有粒子都编译成 Compute。** 对一个按固定初速匀速运动的光点，存下出生位置、速度、时刻和色带即可求任意帧。让它每步参与存活扫描、状态页交换和读写屏障会消耗额外带宽。相反，若光点受每步改变的力场影响，当前位置取决于此前所有输入。只靠当前时间和初值重算需要重播整个历史。两种效果的分界是能否有界求值，和粒子数量无直接对应。

## 4. 团结引擎 Infinity

### 4.1 从 CPU 任务到绘制命令

据 [Infinity 1.5 渲染概览](https://docs.unity.cn/cn/Packages-cn/cn.tuanjie.infinity@1.5/manual/infinityInfo.html)、[FAQ](https://docs.unity.cn/cn/Packages-cn/cn.tuanjie.infinity@1.5/manual/InfinityFAQ.html) 和[使用限制](https://docs.unity.cn/cn/Packages-cn/cn.tuanjie.infinity@1.5/manual/InfinityUsage.html)整理。此处的 BRG 是 BatchRendererGroup。它负责组织批量绘制，粒子模拟仍可在 CPU 上完成。

| 环节 | Infinity 公开方案 | Nova 复用的思路及改变 |
| --- | --- | --- |
| 数据 | 固定页内按属性分列，发射器间可共享数据，减少逐粒子身份维护 | 沿用现有 [ParticleBuffer](../../../engine/vfx/particle_buffer.cpp) 的列。仅效果实例暴露句柄，内部用发射器和出生序追踪轨迹，不为每粒子创建实体 |
| 准备 | 先按绘制范围和网格、材质等组成批，统计页和偏移 | 批量更新与透明合批分两次决定。相同布局可共用计算任务，最终绘制必须先服从角色、Slot、UI 和掩码顺序 |
| 模拟 | CPU 并行任务计算属性，按可写区间填充 GPU 消费的数据。网格和共享参数可驻留 | CPU 路径按页切作业，经预分配范围写入。Web 单线程沿用同一顺序。解析式路径只上传新增初值和必要索引，Compute 在设备内生成状态 |
| 上传 | FAQ 区分 OpenGL 的纹理数据路径和其他 API 的存储缓冲路径，Shader 变体需要与绑定匹配 | WebGL2/GLES3 首测实例流和只读曲线纹理，检查顶点采样、精度、槽位、寻址和变体。不能把使用纹理等同于支持任意写入 |
| 剔除和出图 | 公开方案按系统做剔除，通过可见索引组织实例，不同网格可能拆开生成命令 | 先剔除系统的保守包围盒，未知范围保留。每个相机单独出可见表。只有测得细粒度剔除节约超过其代价时再细分 |
| 约束 | 1.5 手册限定 URP，对多个半透明系统的前后顺序不作保证 | Nova 必须通过 [V06、V08](order-mask.md)，不能将多系统合批收益建立在透明项任意重排上 |

### 4.2 配置共享、预烘焙和版本风险

- [InfinityAsset](https://docs.unity.cn/cn/Packages-cn/cn.tuanjie.infinity@1.5/manual/InfinityAssetUsage.html)允许多个系统使用同一配置。Nova 按资产与内容摘要共享本代编译结果，实例只存差量。同版热替换先校验依赖，新实例使用新计划，存量实例按原计划排空。格式变化后从源数据重编整组计划，拒载代际不匹配的产物。
- [Infinity 烘焙](https://docs.unity.cn/cn/Packages-cn/cn.tuanjie.infinity@1.5/manual/InfinityBakeTool.html)可预先保存固定效果的粒子运动，受随机种子和空间影响。适合重复装饰。Nova 本期先烘焙曲线、积分表、网格采样表、包围界和变体。完整轨迹缓存列为备选，未单设第四条运行时路径。角色运动、换装、动态力场或停发会改变轨迹，不能将世界位置直接烘死。
- [1.11.0 更新](https://unity.cn/editor1-11-0/release-note)和 [1.11.3 更新](https://unity.cn/editor1-11-3/release-note)提供两个工程反例。导出时需要记录压缩前后资源量、变体数、目标 GLSL 字节和首帧分配。若同一外力既在采样表又在运行时应用，结果会翻倍。每个运动模块只允许一个生效阶段，编译报告列出其归属。

### 4.3 容易误判成兼容的行为

[Infinity 与内置系统差异表](https://docs.unity.cn/cn/Packages-cn/cn.tuanjie.infinity@1.5/manual/InfinityDiff.html)记录了下列差异。涉及内置系统的比较是团结手册描述，不能反推 Unity 7 某个 Beta 构建的实测值。P00 记录本次参照构建的输入和实测轨迹，缺样时单列。历史样本只供研究。

| 反例输入 | 厂商差异 | Nova 统一行为及测试 |
| --- | --- | --- |
| 活槽 2 个且均满，一粒到期，同步请求 2 个新粒子 | Infinity 描述先尝试生成再清理死亡，Burst 对上限还有单独差异 | 先回收再分配，受理 1，拒绝 1，结束时仍为 2。只为受理项递增出生序。连续和 Burst 分别计拒绝数 |
| 相同种子，分别生成随机半径和颜色 | 两套随机实现不同，同种子不保证同序列 | 不用跨引擎同种子判逐粒子一致。对比范围、分布、出现时间。Nova 内部逐项核对随机通道与稳定出生序 |
| 年龄从 0.25 跨过 0.5 的阶跃点，尺寸和自定义通道都从 0 变 1 | 两端模块采样阶段有差异 | 外观统一用步后年龄，恰好到键或跨过键时两者都为 1 |
| Ribbon 两条带，按 A1、B1、A2、B2、A3 出生，A2 提前死亡 | 重新按存活项排序分带和按出生时固定分带会得到不同的连接 | 分带键终身不变。默认断开 A2 左右，B1 到 B2 保持相连。可配置冻结末点到期，见[条带规则](geometry.md) |
| 一次快进越过两层子发射器 | 多级子系统的模拟范围可能不同 | 在上限内按步重放同一队列，超预算拒绝定位并保留原状态，禁止快进时漏掉孙级 |
| 两个角色分别有加法光环和透明烟雾，中间夹手掌和遮罩 | 同材质跨系统合批不保证图层结果 | 只合并连续兼容段。断批报告列出前后来源与原因，截图验证手掌和遮罩边沿 |

## 5. 功能逐项决策

来源为 [Unity 7 模块表](https://docs.unity.com/en-us/engine/7000.0/manual/visual-effects/particle-systems/particle-system-modules) 和 [Infinity 1.5 模块表](https://docs.unity.cn/cn/Packages-cn/cn.tuanjie.infinity@1.5/manual/InfinityParticleSystemModules.html)。下表按开发任务归类，描述 Nova 目标。每行的编号是主要实现包，引用底层接口时仍服从[完整依赖表](../../../specs/presentation-work.md)。对照目录有同名项不能推定所有属性或性能一致。

| 功能项 | Nova 目标与实现边界 | 验证输入 / 包 |
| --- | --- | --- |
| Main | 时长、循环、预热、延迟、倍率、最大存活量、固定种子和停止行为。按实例绑定时钟 | 暂停和重启不补债，P05、12 |
| Emission | 时间速率积分、距离余数、Burst 重复与手动发射。跨多个阈值逐项插值出生点 | 低帧和传送，P12 |
| Shape | 点、线、矩形、圆环、扇形、静态 Mesh 面积权重。二维输出不依赖三维体积采样 | 空网格与非均匀三角形，P12 |
| 初始继承 | 局部、世界、自定义参考系，出生时继承速度或跟随指定参考。按发射器速度修改寿命可作为出生映射扩展，需先冻结字段 | 急停与挂点丢失，P12 |
| Velocity / Force | 速度偏移、角速度、恒加速度、重力。可积分曲线烘焙累计表 | 直线、抛物线、速度曲线拐点，P12、17 |
| Limit / Noise / 外力 | 阻力、限速、依赖位置的噪声和动态力场归状态更新。只影响纹理的扰动交材质 | 持续加速再限速，P12、19 |
| Color、Size、Rotation | 出生值与年龄/速度映射、渐变、双端随机。旋转速率积分与直接角度覆盖分开 | 零速度、寿命端点、阶跃，P12、17 |
| Sub Emitters | 出生、自然死亡和显式触发，继承指定属性。级联须有界，显式撤销默认不制造死亡事件 | 满槽复用父位置，P12、19 |
| Texture Sheet | 保留粒子内部 SubUV，图集边界、翻转与精度独立验证。帧间混合需要单列变体和采样成本 | 末格不采邻图，P11、17 |
| Trails / Ribbon | 距离采样、断点、按父分带、宽色曲线、余尾。历史页和网格独立预算 | 瞬移、父死亡和重用，P15、19 |
| Custom Data | 按材质反射保留 Custom1/2 所需列和分量。缺布局在构建期拒绝 | 两种布局不得误合批，P08、11 |
| Renderer | Quad、沿速度拉伸的二维朝向、共享网格和条带。支持组、层、局部次序、遮罩和预乘 | 角色前后交替，P11、15、17 |
| 实例控制 | Play、Pause、Resume、StopEmission、Cancel、参数差量、查询、重播和有界定位 | 失效回执与回调重入，P21、23 |
| 效果复用 | 多发射器、Prefab、资源共享、换装、对象池、UI 直接嵌入或经离屏合成 | 两实例一份配置，P09、16、20 |
| 运行质量 | 按档编译允许变体、关键输出、可选装饰和预算。低档不能删除玩法提示 | 高低档状态与恢复，P22、24 |
| Collision、Triggers、Lights | 明确不引入物理碰撞、物理触发或二维光照。游戏可把已有的命中事实发送给效果 | 越界模块报错，不生成空实现 |
| 编辑工作流 | 声明文件、命令行校验、构建报告。图编辑器、资产转换插件、独立序列帧、后处理均排除 | 仅靠仓外项目构建，P23 |

## 6. 把调研结果编译为 Nova 的执行计划

### 6.1 逆向确定每个节点的状态

按更新、出生、输出和跨步读写分开建集合。一个属性没有被当前材质读取，也可能被死亡事件或子发射器读取。不能只用 Shader 反射删列。以烟雾为例，去掉贴图着色中的速度映射后，死亡火星仍继承速度，所以速度必须保留。若光环只在外观阶段读 Alpha，则无需将每帧 Alpha 写回存储页。

~~~text
按输出需求建立读取根：几何、材质、画序、边界、事件、轨迹、恢复
从每个根逆向查找产生该值的操作，重复至没有新增的必需值
    常量且实例不覆盖 → 共享只读区
    只取决于出生参数 → 初值区
    可由初值和当前时刻有界求得 → 解析表达式或采样表
    需要上一子步或跨节点读取 → 状态列与显式依赖边
    仅当前阶段读取 → 暂存值，不写回状态页
检查每个必需值的生产者、并发写、空间与时间单位
将逐粒子数据依赖和未分区的动态配额合组
每组可行集 = 各节点算法 ∩ 输出能力 ∩ 恢复能力 ∩ 已编译用途 ∩ 当前设备
先验证全部必需组，再按请求策略为每组选路，整体发布
~~~

输入来自[效果资产](effect-asset.md)。P12 给出逻辑计划。P17/P19 分别证明实际求值和状态更新。编译报告对每个被排除的候选保留**首个不满足条件的节点、属性、读取者和所需能力**。如 30 节点读取父死亡时速度，20→30 均不能只靠本帧顶点输出。拒绝信息定位到这条边，避免只显示“显卡不支持”。

### 6.2 为何暂不选其他 WebGL2 方案

| 候选 | 能做到的事 | 进入主路径的条件 |
| --- | --- | --- |
| 顶点初值求值 | 本期选用。适合无历史的运动和外观。只写初值和必要的版本差异 | 验证稀疏活槽的拆段、整数属性、曲线采样和精度。多相机重复顶点求值要纳入成本 |
| [Transform Feedback](https://developer.mozilla.org/en-US/docs/Web/API/WebGL2RenderingContext/beginTransformFeedback) | 可捕获顶点阶段产生的属性写入缓冲，适合固定槽的一进一出更新 | 动态子代、稳定压紧及跨粒子分配仍需额外机制。只有固定容量状态负载经验证优于 CPU，且 RHI 能表达反馈绑定和交换，才单独评审 |
| 纹理双缓冲 | 片元读取旧状态纹理并绘到另一张。浮点附件能力需核对 [EXT_color_buffer_float](https://developer.mozilla.org/en-US/docs/Web/API/EXT_color_buffer_float) 等具体条件 | 读曲线纹理与渲染到浮点纹理要求不同。先量空槽着色、读写带宽、精度、附件切换及恢复。不能靠该方法默认获得任意散写能力 |
| 全轨迹预烘焙 | 规则固定的装饰可重用预计算值 | 假设 1024 粒、120 个样本、每样本 16 B，单效果未压缩约 1.875 MiB，另计索引。需要独立核包体、加载与空间变化，动态效果保持实时 |

以上备选不纳入当前三条已规划路径，不新增编辑器或独立 Flipbook。若 WebGL2 上要求一种依赖历史的效果强制 GPU，现阶段返回不可用。可以另配一个保留关键提示的无历史版本并显式批准其视觉差异。不能在运行时移除历史属性后仍声称等价。

## 7. 用负载决定是否值得采用

以 8,192 个可见 Quad、60 帧每秒、每帧平均替换 128 个为**假设输入**。当前 [CPU 提取](../../../engine/runtime_2d/vfx_canvas_output.cpp#L685)按每个 Instance2D 计绘制数据量。若每实例 48 B，则单视口全量流为 393,216 B/帧，约 22.5 MiB/s。按[解析式出生布局](vfx.md)的 64 B 候选记录计算，则出生流为 8,192 B/帧，约 0.469 MiB/s。若还需逐帧传 32 位可见索引，另加 32,768 B/帧，合计约 2.344 MiB/s。这里排除了常量、对齐、脏区拆分、驱动复制、排序与多视口开销，64 B 仍是候选值。不能把字节比直接当成帧率提升。

若每帧全量更换 8,192 个记录，同样假设下仅出生流就达 524,288 B，解析式的上传优势消失。若每粒子边长翻倍，未裁剪覆盖估计增至四倍，换模拟后端也不会自动减少混合成本。因此首版 Auto 对合格路径保持确定性优先级，不加入按粒子数动态切后端的经验阈值。若拟修改优先级，先按同机同质结果评审。

| 实验 | 只改变一项 | 收集的证据和决策 |
| --- | --- | --- |
| A 模拟 | 相同出生表、相同输出，CPU 对解析式，再以有历史的独立负载对照 CPU 与 Compute | 求值、作业等待、GPU 调度时间、上传区间、首差步。GPU 模拟要有指令与结果证据 |
| B 批量 | 64×128 和 8×1024 保持总量，再插入交错角色与遮罩 | 分离发射器调度、可见表、断批、批次数和像素。不能为合批改变透明顺序 |
| C 覆盖 | 出生表和尺寸外其他参数不变，对比边长 8 与 16，关闭和打开离屏预览 | 估算覆盖、实际 GPU 时长、视口数、提交次数。不得把覆盖估计写成硬件片元计数 |
| D 恢复 | 在第 32 步注入失败，分别使录制前失败、提交结果不明、设备重建 | 记录完成序号与恢复策略，验证父事件无重复、旧页不早退、重播不改玩法 |
| E 退化 | 禁用顶点纹理能力、去掉 Compute 变体、耗尽队列或模拟不可重建 | 核对 Auto 组级回退、ForceGpu 失败、首错及恢复后的第一帧，不能暗换图形 API |

实际实施依次阅读[四节点资产与 92 步轨迹](effect-asset.md)、[发射、积分、状态和解析式执行](vfx.md)、[状态式页与 GPU 命令](particle-compute.md)、[双角色与 UI 帧流程](frame-walkthrough.md)。V01 先比离散事件，再比数值和图像。V12 锁定画质后测性能。所有对照都要标明输入子集，未安装、设备不支持和实测失败分别登记。
