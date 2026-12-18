# Unity 7 运行时对照与差异判读

[ADR-0029 范围](../../adr/0029-presentation.md) · [RFC-0016 设计](../../rfc/0016-presentation.md) · [P00 输入冻结与 P23–P25 复核](../../../specs/presentation-work.md) · [验收矩阵](../../engineering/PRESENTATION_ACCEPTANCE.md)

本页给出 02、04–12 的独立对照实验设计。每行对应同号 V 用例。Unity 方用公开运行时 API 产生可观察结果，Nova 方通过实际资源、脚本与渲染入口执行。只比较两端可表达的行为。Nova 的有界内存、稳定平局、跨世界拒绝和失败原子性单独验收。本页没有 Player 实测结果。

## 参照物与可重复输入

1. **版本。** 目标为 [Unity 7 Beta](https://unity.com/releases/editor/beta) `7000.0.0b2` Player。官方滚动文档可能先于或晚于该构建，留存版本、revision、包锁摘要、引用页与日期。模板、包源码、Player 输出分开归档。更换 Unity 参照版本时重新冻结来源与输入，重建当次对照。既往样本只供研究，无需并行维护历史构建。
2. **可核查的静态样本。** 2026-12-18 检查仓外工程 `Unity7Urp2D` 的 `ProjectSettings/ProjectVersion.txt`，实际是 `7000.0.0b1 (6a6fc7a3751b)`。其 `Packages/packages-lock.json` 锁定 URP 与 Core 17.7.0、uGUI 7.0.0、2D Animation 18.0.1。六个质量档均在 `QualitySettings.asset` 绑定 `Assets/Settings/UniversalRP.asset`，默认渲染器索引 0 指向 Renderer2D。模板使用 Linear、MSAA 1、Render Scale 1、SRP Batcher 开启。不要只读 `GraphicsSettings.asset` 的全局管线字段判断实际后端。该样本没有本对照驱动，未锁定 Cinemachine、Spine、PrimeTween 或 DOTween。
3. **仓外驱动。** P00 准备授权的最小 Player 工程与一份中立输入表。每条操作给出用例、序号、目标稳定键、输入帧、模拟步、展示时刻、视口、操作、参数及资产摘要。固定采样器、PMA 约定、分辨率、DPR、正交范围和透明排序轴。两端按同表独立生成资源，禁止从 Nova 的输出反推 Unity 期待值。初始先抓取新组件默认属性，再显式写入夹具值，避免将模板默认、操作者配置和 API 默认混用。
4. **回执。** 每次保留输入摘要、两端构建摘要、真实设备与图形 API、管线及包版本、各阶段采样、原图、差异图和第一处差异。运行时实例 ID 只在本次运行内解析回目标键。比较键为用例、操作序、提交步、展示序和视口。任一端缺样、重复或错帧先报错，不跳过错位行继续判成功。Unity 不提供的内部计数明确留空并说明原因。

**V00 本代基线。** Nova 端从同一源码快照、同一输入表和锁定工具链执行两次隔离干净构建。独立生成项目清单、资源及运行计划，比较内容摘要、选档结果和固定步指纹。先定位两次构建的首差，再开展跨引擎比较。Unity 样本不参与 Nova 重建结果判定。

**像素对齐。** 使用四角异色、中心半透明、外沿全透明的校准图，在离屏与主表面分别检查。整数像素行从左下转左上为 `H−1−y`，连续边界坐标为 `H−y`，H 取同一坐标域的实际物理高度。原始读回先按后端和校准结果归一方向，只翻转一次。记录附件格式、线性或 sRGB 编码、混合因子和读回格式，转换至约定比较域再算差异。透明黑、半透覆盖和不透明区分别验 RGB、Alpha，零透明度不做除法反预乘。能用 [AsyncGPUReadback.Request](https://docs.unity.com/en-us/engine/7000.0/script-reference/unityengine/rendering/asyncgpureadback/request) 时将请求与来源帧、目标代次绑定。同步截图只用于功能对照。性能轮关闭截图与逐像素检查，阈值和缺测规则沿用验收矩阵。

## 02 材质与 Shader

- **观察值。** 在 SRP 下用 [Renderer Shader User Value](https://docs.unity.com/en-us/engine/7000.0/manual/materials-and-shaders/shaders/renderer-shader-user-value/intro) 给各 SpriteRenderer 写独立的 32 位无符号值。用同一共享材质解出两个字节表示闪白与溶解，另两字节为校验图案。单独跑 [Renderer.SetPropertyBlock](https://docs.unity.com/en-us/engine/7000.0/script-reference/unityengine/renderer/setpropertyblock) 对照。未覆盖时读材质值，同时有对象块和指定材质索引块时只用索引块，传 null 清对应块。
- **输入与断言。** 100 个按序可见对象，给每个不同值。先验证未覆盖、仅对象块、索引块只改颜色、清索引块四态。检查索引块未写的强度回材质值，清块后再取对象值。另将中间对象换固定遮罩贴图再还原。比首、中、尾及换图邻居像素，记录材质身份与断批原因。[Nova 材质](material.md) 的同页 1→3→1 批按 V02 单验。SRP Batcher 减少状态设置，不以相同绘制调用数判视觉等价。

## 04 组件、层级与激活

- [GameObject.SetActive](https://docs.unity.com/en-us/engine/7000.0/script-reference/unityengine/gameobject/setactive) 改自身开关。父节点未激活时子节点可改变自身开关，层级有效激活未变就不触发启停。用两个同型可重复组件记录各自的启停次数，父关、子关、父开、子开，分别抓 `activeSelf`、`activeInHierarchy` 和启停回调。用 [GetEntity](https://docs.unity.com/en-us/engine/7000.0/script-reference/unityengine/gameobject/getentity) 核对对象与所在 World，避免把 Unity 实体编号存成跨端身份。
- [Transform.SetParent](https://docs.unity.com/en-us/engine/7000.0/script-reference/unityengine/transform/setparent) 默认保世界变换。用不同平移、旋转和正等比缩放的两父节点，分别传 true、false，比较世界或局部基向量及原点。零缩放求逆、剪切无法由 TRS 唯一表示、跨世界重挂、删除后旧引用的结果按 [Nova 组件契约](components.md) 验，禁止用回调遍历顺序推导组件身份。

## 05 Sprite 与图集

- [Sprite.Create](https://docs.unity.com/en-us/engine/7000.0/script-reference/unityengine/sprite/create) 的轴心相对原矩形。[flipX](https://docs.unity.com/en-us/engine/7000.0/script-reference/unityengine/spriterenderer/flipx) 仅翻转画面。将左上切片 `(x,y,w,h)` 映到高 H 的纹理时取 `(x,H−y−h,w,h)`，归一轴心取 `(px,1−py)`。用 V05 的 100×60 原图和可见块，加一个 Y 轴心为 0.25 的非对称样本。比四角、轴心标记、子节点挂点和九宫格边宽。单独改 Transform 负缩放作反例，不能用它替代 flipX。
- [CreateSpriteAtlas](https://docs.unity.com/en-us/engine/7000.0/script-reference/unityengine/u2d/spriteatlasmanager/createspriteatlas) 接收已打包的纹理页。先打包后绑定，交换页和旋转顺序，比采样结果与原图位置。[RenderSpriteInstanced](https://docs.unity.com/en-us/engine/7000.0/script-reference/unityengine/graphics/renderspriteinstanced) 一次画同一精灵，按整批边界排序和剔除。另放一个半透明散项穿过实例组，在组前后各抓一帧。跨图集子图合批、旧页迟到、低档仍保留逻辑尺寸按 [Nova 图集](sprite.md) 单验。

## 06 组内外画序

用 [SortingGroup](https://docs.unity.com/en-us/engine/7000.0/script-reference/unityengine/rendering/sortinggroup) 将两个同源角色各包成一组，身体和武器使用相同的两档局部 Order。按脚底排前后，移动经过相交、等高、前后反转三帧。默认子组参与父组排序，打开 `sortAtRoot` 后与根层竞争，保留父子变换。以不对称半透明色块标记每个部件，用重叠像素与单独逐层显示结果判断顺序，记录层值、Order、相机轴和组根位置。

本机 URP 17.7.0 的 `Runtime/2D/Rendergraph/DrawRenderer2DPass.cs` 第 130–149 行用 CommonTransparent、相机透明排序、剔除及过滤结果构建 RendererList。一个 RendererList 可以包含多次提交。完全平局时不把某次 Unity 排列当稳定规则。[Nova 画序](order-mask.md) 另验乱序返回仍有相同来源序列，Spine 插层按 V15 获取真实附件顺序。

## 07 网格、线和余尾

1. [Mesh.indexFormat](https://docs.unity.com/en-us/engine/7000.0/script-reference/unityengine/mesh/indexformat) 默认 16 位。将同一条带切成两个有公共端点的网格，与支持 32 位索引的单网格比接缝、UV、颜色和绕序。不依赖最大 16 位索引在所有设备可画。另用 [SetVertexBufferData](https://docs.unity.com/en-us/engine/7000.0/script-reference/unityengine/mesh/setvertexbufferdata) 只改中段，核对范围外不变。
2. [LineRenderer.useWorldSpace](https://docs.unity.com/en-us/engine/7000.0/script-reference/unityengine/linerenderer/useworldspace) 打开时点列按世界坐标解释。向父级施加平移，分别抓本地、世界模式的端点、急转拐角和纹理相位。[TrailRenderer.minVertexDistance](https://docs.unity.com/en-us/engine/7000.0/script-reference/unityengine/trailrenderer/minvertexdistance) 用移动距离控制增点。按阈值以下、以上、停发、到期、清空重用推进，比较点数变化、轮廓和最后可见帧。
3. [粒子 TrailModule](https://docs.unity.com/en-us/engine/7000.0/script-reference/unityengine/particlesystem/trailmodule) 的 `dieWithParticles=false` 允许点自然过期。分别测跟随粒子、Ribbon 和独立 Trail。只比较同源采样时刻的连接关系、分带、宽度与到期结果。Nova 的双挂点轨迹、细分数量和预留失败按[动态几何](geometry.md)判。

## 08 遮罩

[SpriteMaskInteraction](https://docs.unity.com/en-us/engine/7000.0/script-reference/unityengine/spritemaskinteraction) 默认 None。把忽略、内部、外部三种接收者并排。两个 [SpriteMask](https://docs.unity.com/en-us/engine/7000.0/script-reference/unityengine/spritemask) 部分重叠，固定 alphaCutoff，取阈值两侧及相等的可表示纹理值。依次启用自定义排序范围、移除一个、移除全部，采集左独占、交集、右独占、两者外和兄弟组像素。记录材质与裁剪状态恢复，避免把阈值量化误差误判成组泄漏。

uGUI 7.0.0 的 `Runtime/UGUI/UI/Core/RectMask2D.cs` 第 88、360–369 行按轴缩放并下发四边柔度。用四边不同宽度做独立参考图，矩形父裁剪和任意形状模板分开验证。RmlUi 命中、跨组件软遮罩、模板位耗尽由 [Nova 遮罩](order-mask.md) 与 V16 判定。

## 09 Prefab、覆盖与异步激活

[Object.Instantiate](https://docs.unity.com/en-us/engine/7000.0/script-reference/unityengine/object/instantiate) 保留原对象激活状态。[InstantiateAsync](https://docs.unity.com/en-us/engine/7000.0/script-reference/unityengine/object/instantiateasync) 最后整合与 Awake 在主线程，允许推迟整合或取消。准备非激活双手模板和只改右手的派生模板，克隆两棵树，给其中一棵左手加实例级覆盖。记录各层最终颜色、内部引用指向、原始资源是否共享、启用后 Awake 与 OnEnable 次数。另跑异步完成、延迟激活、整合前取消三条路径，以操作完成状态比较，禁止比较墙钟延迟或期望取消一定赢得竞态。

[Nova Prefab](components.md) 的本代字段校验、稳定键、依赖循环、对象池重租和晚到请求隔离按 V09 单验。Unity 参照资源只留在仓外，运行时不导入 Unity YAML。

## 10 相机、视口与背景

[WorldToScreenPoint](https://docs.unity.com/en-us/engine/7000.0/script-reference/unityengine/camera/worldtoscreenpoint) 输出左下原点像素位置，[ScreenToWorldPoint](https://docs.unity.com/en-us/engine/7000.0/script-reference/unityengine/camera/screentoworldpoint) 的 z 是距相机的世界单位距离。用相同正交范围，输入非全屏视口中心、四角内侧、边界外和镜后点。分别保存投影深度、目标像素与逆投影点。先统一像素域再换原点，不把投影成功当命中成功。另设 [targetTexture](https://docs.unity.com/en-us/engine/7000.0/script-reference/unityengine/camera/targettexture)，相机渲染整张目标，不能沿用主屏 pixelRect 裁掉离屏输出。

跟随、震动及视差使用相同相机姿态序列和重复纹理，比负坐标跨界时的像素连续性。Cinemachine 需要另锁包版本、参数和更新顺序。未提供该参照时仅比较相机投影，阻尼、重叠切机和视差公式按 [Nova 相机](camera-target.md) 单验。

## 11 时间与事件

[Time.timeScale](https://docs.unity.com/en-us/engine/7000.0/script-reference/unityengine/time/timescale) 设为 1 时按正常速度运行，修改从后续帧生效，设 0 暂停 FixedUpdate。[unscaledDeltaTime](https://docs.unity.com/en-us/engine/7000.0/script-reference/unityengine/time/unscaleddeltatime) 不随缩放变化。固定步长不随测试脚本修改。按序请求 1、0.5、0、1，分别留请求帧与生效帧、每帧固定步数、缩放与未缩放增量和累计时间。暂停段世界表现冻结、UI 继续。用实际归一后的增量序列回放到 Nova，比较同一展示时刻的状态，严禁用两次实时运行的帧号硬配。

Unity 未定义 Nova 的事务撤销。V11 第二步失败、重绘、确认回调重入和三视口只推进一次按 [Nova 时间与事件](time-events.md) 对照无故障轨迹，记录取消项及首次恢复操作。

## 12 质量、取样与可比成本

[QualitySettings.SetQualityLevel](https://docs.unity.com/en-us/engine/7000.0/script-reference/unityengine/qualitysettings/setqualitylevel) 可以显式跳过昂贵重配。对同一负载分别传 false、true，记录切换请求、实际生效档、抗锯齿、纹理及目标变化。质量名称不能代替实际分辨率、可见数、覆盖量与着色工作量。以 V12 两组总量相同的 8192 粒子分离发射器数量成本，再单独改变面积。角色数量相同仍需核对每角色顶点、材质与可见附件，缺同版授权 Spine 时分列纯 Sprite 数据。

本机模板 `ProjectSettings/ProjectSettings.asset` 的 `enableFrameTimingStats` 为 0。对照制品需明确统计开关。参考 Core 17.7.0 的 `Runtime/Debugging/DebugFrameTiming.cs` 第 51–61 行调用 CaptureFrameTimings 和 [GetLatestTimings](https://docs.unity.com/en-us/engine/7000.0/script-reference/unityengine/frametimingmanager/getlatesttimings)，按真实返回数与来源帧去重。无数据、不可识别来源或平台无有效 GPU 时间须标记缺测，不能填 0。提交、等待、呈现与 GPU 时间分别记，不累加重叠阶段。Unity 的质量切换 API 不规定 Nova 的自动控制器，九窗迟滞按[质量分级](quality.md)注入固定序列单验。

## 复核结论的范围

每行独立给出参照版本、输入齐备性、两端结果、首差、对应 Nova 独立约束与复测入口。共享行为通过、Nova 扩展通过、缺参照和已知行为差异分别记录。遇到 Beta 变化，先用公开 API 最小化复现，再决定更新对照、注明行为差异或修复 Nova。未经实测不能从包存在、代码分支存在或技术演示推断四平台一致。
