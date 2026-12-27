# 统一二维渲染系统规范（Graphics2D & Renderer2D）

[二维表现提案](rfc/0016-presentation.md)沿用 Graphics2D 与 Batcher2D。专题覆盖[材质](architecture/presentation/material.md)、[精灵与图集](architecture/presentation/sprite.md)、[画序与遮罩](architecture/presentation/order-mask.md)、[网格、拖尾与动态绘图](architecture/presentation/geometry.md)、[多相机与离屏目标](architecture/presentation/camera-target.md)。新增布局和目标能力按[实施顺序](../specs/presentation-plan.md)单独验证。

> [架构选型](./design-review.md) · **所属总纲**：[architecture.md](./architecture.md) · **底层 RHI**：[rhi.md](./rhi.md) · **UI 消费者**：[ui.md](./ui.md) · **特效消费者**：[vfx.md](./vfx.md)<br>
> UI、精灵、文本和粒子共用 Nova 的 `Graphics2D` 与 `Batcher2D`。按 [ADR-0024](adr/0024-four-platform-delivery.md) 面向 Windows、Android、iOS、Web 四平台正式交付与开发验证，Web 的桌面和移动浏览器分测。
>
> [ADR-0025](adr/0025-architecture-consistency.md) 已采纳架构一致性原则。本文落实 [RFC-0013](rfc/0013-rendering-architecture.md) 的完整实施规格，沿用 PRD-005、A07、C09-01、C10-01、WIRE-03、BATCH-04 和 BUD-03。A07 的正式决策状态见 [ADR-0007](adr/0007-render-graph.md)。[渲染实施计划](../specs/rendering-plan.md) 规定工作包与交接，[验收矩阵](engineering/RENDERING_ACCEPTANCE.md) 规定取证要求。下文单列当前代码行为和已定设计，完成设计不代表实现或验收通过。

---

## 1. 保留模式与绘制命令相结合的二维渲染管线

场景和 UI 各自持有内容。抽取阶段把已提交快照转换为本帧绘制列表，按需复用已有几何。持久对象、可选绘制缓存和帧内数据的边界如下。

```text
SceneWorld / UI / VFX (各自的已提交快照)
       │ (只读抽取，按来源核验版本)
       ▼
Graphics2D (可复用静态几何与 RmlUi CompiledGeometry)
       │ (Stage::Extract: 视锥裁剪、Transform2D 同步、组织 Canvas 队列)
       ▼
Frame DrawList2D → Batcher2D (视口和 Pass → Canvas 与绘制组 → 组内排序 → 相邻合批)
       │
       ▼
RenderCore / RenderGraph (按序声明、编译与校验读写，安排上传和提交)
       │
       ▼
RHI CommandEncoder (48B Instance2D 实例化通道 + 20B IndexedMesh 网格通道)
```

**二维数据归属（RFC-0013）。** 保留 [Graphics2D](../engine/rendering/renderer_2d/graphics2d.hpp) 的图元入口和 [Batcher2D](../engine/rendering/renderer_2d/batcher2d.hpp) 的稳定编批。仅将 [PixiJS](https://pixijs.com/8.x/guides/concepts/performance-tips) 用作画序、相邻合批、纹理槽复用和缓存失效的算法对照。场景层级留在 Scene，布局树留在 UI，绘制调度归 RenderCore。禁止新增镜像对象树、独立渲染循环或第二套通道调度器。

| 可选复用项 | 复用前提 | 失效或关闭后的行为 |
| --- | --- | --- |
| 几何与绘制数据 | 匹配几何、布局和材质版本。若仅变换改变且几何仍能表达，更新变换即可 | 重新抽取当前数据。纹理槽和帧内偏移每帧由批处理器确定 |
| 离屏纹理 | 静态内容、目标尺寸、DPR、采样约定和设备代次仍匹配，驻留未超预算 | 重绘目标或按原画序直接绘制，优先保证合成与裁剪等价 |
| 图的单计划缓存 | 仅保留上次成功编译的结构，按 §4 核对完整描述 | 失配时完整重编，成功后替换。关闭缓存后画序、批次、像素和拒载行为保持一致 |

---

## 2. `Graphics2D` 双通道接口与数据布局

`Graphics2D` 仅接收二维几何图元、材质、纹理与状态栈。本文 C++ 片段示意目标布局和职责，当前接口和字段以 [draw_types.hpp](../engine/rendering/renderer_2d/draw_types.hpp) 与 [graphics2d.hpp](../engine/rendering/renderer_2d/graphics2d.hpp) 为准。

```cpp
namespace nova::render {

// 通道 A：48 字节紧凑 GPU 实例（50K Sprite / Tile / SDF 矩形 / 2D 粒子）
// Shader 输入契约：location 0=vec4(x,y,sx,sy), location 1=vec2(rot,z), location 2=vec4(UNORM8x4 color),
//                location 3=uint(packedFlags, 严格整数属性!), location 4=vec4(u0,v0,u1,v1)
struct alignas(16) Instance2D {
    float    x, y, sx, sy;       // 16B: 世界位置与缩放/尺寸
    float    rotation, zDepth;   //  8B: 弧度旋转与深度
    uint32_t colorRGBA;          //  4B: UNORM8x4 硬件归一化，零 Shader 解包指令
    uint32_t packedFlags;        //  4B: [0..3: texSlot | 4..7: shapeType(0=Sprite,1=SDFRect,2=Glyph) | 8..15: blendFlags | 16..31: cornerRadius8_8]
    float    u0, v0, u1, v1;     // 16B: 纹理图集 UV 区间
};
static_assert(sizeof(Instance2D) == 48);

// 通道 B：20 字节通用索引 2D 顶点（RmlUi CompiledGeometry / 九宫格 / 多边形 / 2D 拖尾）
struct Vertex2D {
    float    x, y;               //  8B
    uint32_t colorRGBA;          //  4B (UNORM8x4)
    float    u, v;               //  8B
};
static_assert(sizeof(Vertex2D) == 20);

struct Mesh2DData {
    rhi::BufferHandle  vertexBuffer;
    rhi::BufferHandle  indexBuffer;
    uint32_t           indexCount  = 0;
    uint32_t           indexOffset = 0;
    rhi::TextureHandle texture;
    MaterialHandle     material;  // RenderCore 材质标识，RHI 不识别业务材质
    Mat3               transform; // 提取后的仿射值
};

class Graphics2D {
public:
    // 通道 A（自动进入 48B Instance2D 合批）
    void DrawImage(rhi::TextureHandle tex, Rect uv, Rect dst, float rotation, float zDepth, uint32_t rgba);
    void DrawRect(Rect dst, uint32_t rgba, float cornerRadius = 0.0f, float zDepth = 0.0f);
    // 单次调用同纹理，返回前复制有效数据。槽号由排序后的批处理器写入上传副本。
    void DrawInstances(rhi::TextureHandle tex, Span<const Instance2D> instances);

    // 通道 B（通用索引网格，保留 RmlUi CompiledGeometry 缓存与任意几何表达力）
    void DrawMesh(const Mesh2DData& mesh, int16_t sortingLayer = 0, int16_t zIndex = 0);
    void DrawNinePatch(const NinePatchData& data);

    // 统一状态栈（Sprite、UI、2D 粒子共享同一套裁剪与局部变换）
    void PushTransform(const Mat3& t);
    void PopTransform();
    void PushClipRect(RectInt scissorRect);
    void PopClipRect();
};

} // namespace nova::render
```

**几何边界。** 实例位置约定为变换后的矩形中心，pivot 在提取时一次折算。父级非均匀缩放叠加旋转可能产生剪切，此时单角度和两轴缩放无法表达，改把四角经世界矩阵变换后走 Vertex2D。当前两个颜色布局仍声明 `Uint8x4`。[RFC-0012](rfc/0012-p0-lean-playable-web-core.md) 目标为按内存 R、G、B、A 字节经 `Unorm8x4` 硬件归一化。同代重编时同步修改两种布局、Shader 输入和后端映射，验证 0、半强度和 255 只归一化一次。packedFlags 走整数属性，禁止依赖 C++ 位域。实例输入位置为 0–4，单位四边形使用顶点序号生成或另占位置，不能覆盖实例属性。

**整数精度反例（RFC-0013）。** [PackInstanceFlags](../engine/rendering/renderer_2d/draw_types.hpp) 以高 16 位存 8.8 定点圆角值、低 4 位存槽号，当前[实例 Shader](../engine/runtime_2d/shaders/quad2d_inst.slang) 以 `uint` 接收标志。若在圆角 1、SDFRect、混合标志 0 时将其转为 float，槽 0 和 1 对应 16,777,232 与 16,777,233，单精度不能精确区分。用 48 B 步长的基线样本联验反射、离线生成代码、顶点输入及后端整数属性映射。给两槽绑定不同纯色，验证缩放、设备重建后均采到正确颜色。该例为表示精度推导，实际像素待测。

**多模块同源调用示例**：
- `SpriteComponent::Extract(Graphics2D& g)` -> `g.DrawImage(...)`
- `NovaRmlRenderInterface::RenderGeometry(...)` -> `g.PushClipRect(...)` + `g.DrawMesh(...)`
- `CanvasQuadOutput::Extract(ParticleBufferSoA&, Graphics2D& g)` -> `g.DrawInstances(...)`

**程序化几何与九宫格网格构建（Wave 9 C10，`22aeb9c`）**：
- 在 [painter_2d.hpp](../engine/rendering/renderer_2d/geometry/painter_2d.hpp) 扩展 `Painter2D` 高阶程序化图形入口，统一输出至 20 B `Vertex2D` 索引网格通道并遵守全包预检与零部分提交契约：抗锯齿圆角矩形填充与描边（`FillRoundedRectAA` / `StrokeRoundedRectAA`，1 px 羽化裙边、角半径自动钳位且非法值失败关闭）、统一饼图/环形扇区与径向冷却进度扫描（`FillAnnularSector` / `FillRadialCooldown`）、二次/三次贝塞尔曲线描边（`StrokeQuadraticBezier` / `StrokeCubicBezier`，支持自适应 de Casteljau 与定步细分）、带相位偏移与拐角连接保持的虚线折线（`DashPattern2D` / `StrokeDashedPolyline`）以及命令流直录九宫格（`DrawNineSlice`）。
- 在 [dynamic_mesh.hpp](../engine/rendering/renderer_2d/geometry/dynamic_mesh.hpp) 新增精确九宫格网格构建器 `BuildNineSliceMesh`（`NineSliceMargins`、`NineSliceDesc`、`kNineSliceVertexCount = 16`、`kNineSliceIndexCount = 54`，目标尺寸小于边距之和时按比例安全缩放，同时支持独立调用与 `DynamicMesh2D::BuildNineSliceMesh` 原子填充），完整回归见 [test_painter2d_shapes.cpp](../engine/rendering/renderer_2d/geometry/tests/test_painter2d_shapes.cpp)。
- **Runtime2D 程序化叠加与组合补间接线（Wave 10，`f4604f8`）**：在 [runtime_app_render.cpp](../engine/runtime_2d/runtime_app_render.cpp) 与 [runtime_presentation_commands.cpp](../engine/runtime_2d/runtime_presentation_commands.cpp) 接通世界/屏幕空间 `Painter2D` 程序化叠加队列（上限 `kMaxProceduralOverlays = 128`，入队前经干跑预检失败关闭：`EnqueueRuntimeRoundedRectAA`、`EnqueueRuntimeStrokeRoundedRectAA`、`EnqueueRuntimeAnnularSector`、`EnqueueRuntimeRadialCooldown`、`EnqueueRuntimeCubicBezier`、`EnqueueRuntimeDashedPolyline`、`EnqueueRuntimeNineSlice`、`ClearRuntimeProceduralOverlays`、`QueryRuntimeProceduralOverlayStats`）及 Wave 9 组合补间序列/并行组（含三次贝塞尔与 `Yoyo`：`SubmitRuntimeTweenSequence`、`SubmitRuntimeTweenGroup`、`SetRuntimeTweenPlaybackRate`、`ReverseRuntimeTween`、`SeekRuntimeTween`），集成回归见 [test_tween_painter_w10.cpp](../tests/presentation/integration/test_tween_painter_w10.cpp)。

---

## 3. 用 `Viewport` 和 `Canvas` 合成二维画面

游戏世界和屏幕 HUD 共用二维渲染器。`Canvas` 管理坐标变换和图层，`Viewport` 选择渲染目标并合成多张画布。

```cpp
struct Canvas {
    uint16_t                id             = 0;
    int32_t                 canvasOrder    = 0;   // 如 WorldCanvas=0, ScreenCanvas=100
    Mat4                    viewProjection;       // WorldCanvas 绑定 Camera2D；ScreenCanvas 绑定屏幕正交矩阵
    uint32_t                visibilityMask = 0xFFFFFFFFu;
    Array<DrawItem2D> items;                // 每帧存放于 FrameArena
};

struct Viewport {
    uint16_t                id = 0;
    RectInt                 rect;                 // 视口像素区域
    rhi::TextureViewHandle  colorTarget;
    rhi::TextureViewHandle  depthTarget;          // 二维深度测试按需启用
    Array<uint16_t>   canvasIds;            // 按 canvasOrder 升序绘制
};
```

### 二维场景与画布合成

| 场景需求 | 标准实现方式 |
| :--- | :--- |
| **2D 场景 + 固定 HUD** | 同一 `MainViewport` 下 `WorldCanvas`(随 `Camera2D`) + `ScreenCanvas`(`RmlUi`)，共用 `Renderer2D` |
| **角色头顶血条** | 跟随角色的血条挂在 `WorldCanvas`。固定像素尺寸时，用相机投影到 `ScreenCanvas` |
| **ScrollView 内嵌 2D 粒子** | `RmlUi` 与 `CanvasQuadOutput` 同向 `ScreenCanvas` 提交，共享同一 `ClipStateID` 与排序队列 |
| **UI 窗口内嵌角色预览** | 用独立视口把精灵动画绘制到离屏纹理，供 `RmlUi` 采样 |
| **画中画与高清 UI** | 画中画使用独立的低分辨率视口。合成后按屏幕分辨率绘制 UI |

### 相机决定输出目标（RFC-0013）

以 Unity `7000.0.0b1` 内置 `com.unity.render-pipelines.universal` 17.7.0 为二维调度参考。对照包内 `Runtime/FrameData/UniversalCameraData.cs` 与 `UniversalResourceData.cs` 区分相机参数和当前可写目标，对照 `Runtime/2D/Rendergraph/Renderer2DRendergraph.cs` 的 `CreateResources`、`OnRecordRenderGraph` 和 `OnAfterRendering` 核对中间目标、绘制阶段与最终拷贝条件。Unity 参考行为限此预览版本。采用 Nova 的绘制列表和独立 C++ 实现，运行时无 Unity 依赖。

1. [Camera2D](camera.md) 按已发布尺寸和安全区生成视口及相机快照。Renderer2D 为每个视口冻结帧号、投影、可见范围、实际像素矩形、目标描述、清屏规则、画布顺序、后处理与截帧需求。稳定画序使用同一次视觉采样。世界用相机变换，HUD 用屏幕投影，动态世界分辨率不改变 UI 与输入坐标。
2. 从最终输出和中间采样需求决定是否导入可直接写入的显示目标。需要应用颜色转换、缩放、采样或保留中间结果时，选择适合的离屏目标。检查目标方向、层、样本数和深度模板兼容性，坐标修正仅按 [RHI 约定](rhi.md) 执行一次。相机 UBO 按帧槽与视口隔离，多视口不能在提交前覆盖前一份常量。
3. Renderer2D 按需求向同一个图登记逻辑通道，图执行器选择物理通道。最终拷贝由一处负责。Web 由图选择直出或受管目标的最终拷贝，[宿主](../templates/web/runtime2d_host.js.tmpl#L1563)不得重复拷贝。

### 三种帧路径（RFC-0013）

以单相机、无强制切段为最小输入。每条路径留存逻辑输入、物理通道、附件动作、资源范围、切分原因、提交令牌和最终像素。它们是验收目标。

| 路径 | 图与执行 | 必须覆盖的变化 |
| --- | --- | --- |
| A 普通世界与 HUD | 目标同尺寸且支持直接写入时，导入 BackBuffer。清屏、世界、透明粒子、HUD 按序写入连续版本。兼容时共用一个物理通道，首次 Clear、最后 Store，直接呈现，不额外申请全屏颜色纹理 | 空帧清屏仍然可见。禁用直出后使用离屏目标和一次最终拷贝，两条路径画序、方向和像素一致 |
| B 弹窗背景模糊 | 世界写 SceneColor，横向模糊采样它并写 BlurX，纵向模糊采样 BlurX 并写 BlurY。UI 采样 SceneColor 与 BlurY，叠加弹窗后写 BackBuffer。四个目标之间的采样依赖阻断合并 | BlurX 末用在纵向模糊，SceneColor 需保留到合成。撤去弹窗后剔除无消费者和副作用的两次模糊，重新判断是否可走 A。按首末使用核算并存字节，另计池驻留与在途目标 |
| C 截图、缩放与恢复 | 完整截图在 UI 合成后的 FinalColor 取图。回读与呈现均保留为图输出。只截世界时回读位于 UI 之前并切开物理通道。按需回读携带帧号、尺寸版本和设备代次，完成后交付 | 零尺寸暂停取图。恢复非零尺寸时更换相关目标并拒收旧尺寸结果。设备丢失后还须换代、拒收旧回调并重录。Web 默认帧缓冲不假设跨呈现保留内容，常规帧不逐帧回读 |

---

## 4. 严格保序排序与双通道批处理

本项目按[运行时八次交接](architecture/RUNTIME_INTEGRATION.md)划分责任。Renderer2D 决定视口输出、逻辑通道、画序与资源需求，10 的 Graphics2D 和 Batcher2D 负责有序元素与批次。09 RenderCore 按固定顺序编译物理通道与提交段，07 RHI 校验实际绑定、屏障和设备状态。

`RenderPipeline` 按 `PreWorld2D`、`World2DOpaque`、`World2DTransparent`、`PostProcess`、`ScreenCanvasUI`、`Overlay`、`PresentBlit` 的顺序调度。同槽按注册顺序执行。[当前槽表](../engine/rendering/core/render_pipeline.hpp#L78)使用 0、2、3、4、5、6、7 及 `World2D`、`ScreenUI` 别名。按 [ADR-0030](adr/0030-pre-release-iteration.md)，下一代可直接调整槽号、空位与别名，所有注册者、录制者和验证器同代重编，按语义核对画序。仅需要最终拷贝时登记 `PresentBlit`。

### G08、G09 与 G13 的逐帧交接（目标）

每次尝试按下表交接。用帧尝试、视口、槽号和稳定注册序定位一条逻辑通道。同槽的两个通道必须可区分。同一应用帧可有多个目标和提交，按帧、目标、提交序号、设备代次查找批次。旧夹具也不能仅按 tick 匹配。下列字段描述模块间必须保留的信息，由同代生产端和消费端共同核验。

| 写入方与时点 | 消费方取得的内容 | 不满足时的处理 |
| --- | --- | --- |
| G13 在抽取后登记逻辑通道 | 按冻结的视口顺序逐视口应用七槽顺序。为每个通道交付目标、清屏范围、附件操作、采样与副作用，以及带组边界的有序绘制列表。G09 只在该列表内执行指定的组内规则 | 前一视口依赖后一视口尚未写入的结果时拒绝，不能由 G08 自动换序。跨视口共用资源在同一帧追踪 |
| G09 逐通道编批并准备上传 | G13 取得只读批次区间、各批绑定需求和裁剪状态、实际访问范围、带源数据的候选上传和仅绑定绘制的录制回调。区间以首项和数量表示。重复 Compile 不得改写之前交出的范围 | 下一通道覆盖上一通道的槽表、引用已失效或偏移越界时取消本次尝试，不可回退到上一帧列表 |
| G13 在 `DescribeUses` 中组合声明 | 逐通道将附件、外部输入、批次资源及读写范围交 G08。上传按所属提交段、段内顺序和首次使用关联。G08 只消费通用资源声明和录制回调，无需解释材质、实例或 UI | 仅提供整个帧槽容量、仅给纹理数量或缺少读写来源均不足以完成校验 |
| G08 编译并录制所有保留通道 | 固化逻辑通道到物理通道和段的映射。图发出物理 Begin / End，按逻辑顺序调用回调，保存每个回调对应的命令区间。每个通道首绘显式设置所需状态，不能依赖上一通道遗留绑定 | 回调嵌套开关通道、上传、提交，或实际访问超出本通道声明，均拒绝整帧。独立测试与图共用绘制录制逻辑 |
| G08 交 RHI，G13 消费结果 | 全部段封口并通过反查后，按 [RHI §7.3](rhi.md) 用当前设备代次、各段命令流与有序候选上传做整帧预检。持有预留期间逐段上传、提交，完成或取消后交回成功前缀、令牌、失效范围与首错 | 未通过预检时计划内写入和提交均为零。部分执行按下文恢复，G13 仅为完整有效的输出请求一次呈现 |

**临时目标的绑定时点。** 以路径 B 为例，编批时用本帧图资源、内容版本和所需视图范围标识 SceneColor 与 BlurY，固定二者的绑定位置。不同图内目标不能因尚无设备句柄而合占一槽。G08 剔除后为保留目标取得资源，G13 在录制前把本帧实参交给 G09 的绑定准备入口。按实际句柄、范围及代次复核声明、槽表和别名，不能改变已冻结的逻辑顺序或沿用上帧绑定。图内目标按资源身份预计算容量，同一目标的不同内容版本只计一张，解析后核对实际底图数。未解析的必需目标禁止用白图替代。

**合并后的反查。** 物理附件操作由 G08 对照编译结果核验，逻辑附件读写依然逐通道核对内容版本。绘制命令按所属回调反查实际使用的管线、绑定、子资源与字节范围。即使世界和 HUD 在同一物理通道中都采样纹理 A，若仅世界声明 A，必须定位 HUD 的首个未声明读取并拒绝，不能用合并后的声明并集放行。关闭合并后应得到同一逻辑首错。空清屏没有 Draw 回调，仍保留其附件声明和映射。

### 09 实施决定

**现行契约与实现。** WIRE-03 采用视口内的通道级资源图。七槽确定稳定执行顺序，允许空槽和同槽多个逻辑通道。绘制项、批次留在通道内。以 [RenderPipeline](../engine/rendering/core/render_pipeline.cpp) 的 `ExecuteSegmentedFrame` 为正式路径，批处理器提供上传计划与录制回调。每帧冻结启用通道和视口，每通道收集一次 `DescribeUses`，在首次计划内上传和提交前录制、反查、封口所有段。现有 `Render` 还保留立即提交跟踪状态的兼容分支，不能以该分支代替正式路径。

当前 [Runtime2D](../engine/runtime_2d/renderer_2d.cpp) 注册 `ClearTargetPass` 与 `Batch2DPass`。空批只清屏，常规有绘制帧含两个逻辑通道、两个物理渲染通道和一个提交段。强制分成两个提交段用于正例与故障注入。当前 `CompileFrame` 在计划缓存未命中时才调用 `BuildDependencyGraph`，命中仍校验资源并编译屏障。[RFC-0012](rfc/0012-p0-lean-playable-web-core.md) 要求精简生产路径的依赖图计算、合并同目标的清屏与绘制、移除假写并统一管线缓存。[核心用例](../engine/rendering/core/tests/test_core_main.cpp)、[WIRE-03](../tests/wire03_rendergraph_2d/wire03_scene.hpp) 和 [Runtime2D Test 21](../engine/runtime_2d/tests/test_runtime_2d.cpp) 仍消费边数、生命周期、缓存或冲突信息。精简时保留这些诊断与回归。

#### 图编译契约（RFC-0013）

参考 Unity `7000.0.0b1` 内置 `com.unity.render-pipelines.core` 17.7.0。下表源码相对于该包的 `Runtime/RenderGraph/`。Nova 以已有单图形队列和确定的二维画序实现相应职责。跨队列调度、通用瞬态别名与逐图元建图均不在本次范围。

| 阶段及参考源码 | Nova 的输入、产物与约束 |
| --- | --- |
| 录制声明 · `RenderGraphPass.cs`、`Compiler/ResourcesData.cs` | 冻结视口与稳定注册序。读写声明包括资源来源、子资源或字节范围、访问阶段、布局、Load/Store 及外部可观察效果。一次写入产生新的逻辑内容版本，读取引用对应版本。局部写只改变覆盖部分。设备代次和槽代次另行校验 |
| 编译计划 · `Compiler/NativePassCompiler.cs` 的 `Compile` | 在逻辑顺序上核验生产者、消费者和读写冲突。对相交范围保留写后读、读后写、写后写约束，互不相交的范围独立处理。仅在可以证明无消费者且无外部效果时裁掉死输出。导出、呈现、截帧、外部写入及显式副作用均保留。无法证明时保留原通道 |
| 数据存放 · `Compiler/CompilerContextData.cs`、`RenderGraphObjectPool.cs` | 分开存储可复用的编译索引与本帧的相机、批次、实际句柄、上传区间。帧槽复用前清空可选字段、计数和借用指针，保留容量。复用结构不能延长世界或 UI 数据的借用期 |
| 合并与执行 · `Compiler/PassesData.cs` 的 `TryMerge`、`NativePassCompiler.ExecuteGraph` | 记录逻辑通道到物理通道、物理通道到提交段的映射和无法合并的首要原因。按物理区间备齐资源并延至末次使用后退休。逻辑绘制顺序及诊断归属保持可追溯 |
| 首末使用与资源池 · `RenderGraphResourceRegistry.cs`、`RenderGraphResourcePool.cs` | 图内临时目标按完整描述匹配，记录首次与末次使用、并存峰值和池驻留。导入目标归原所有者管理。逻辑末次访问、可供 CPU 覆写和物理释放分别判定。后两项须核对同代 GPU 完成令牌和读者，不能用闲置帧数推定完成 |
| 编译复用 · `RenderGraph.Compiler.cs`、`RenderGraphCompilationCache.cs` | 沿用可关闭的单计划缓存。键覆盖通道顺序、资源角色与别名关系、访问范围与版本、格式、尺寸、样本数、载入存储、输出方向、副作用、后端能力及分段策略。散列命中后核对完整结构。命中仍解析当前句柄、数据与偏移，并按真实初态生成屏障。设备重建清理旧代引用，尺寸变化、同尺寸换图、独立输入改为同一子资源、条件字段由有变空均要复测 |

**内容版本和失效。** 同一底层资源的不同视图先映射到实际子资源或字节区间，再依逻辑顺序建立版本。图内新建或池中取回的目标初始均无有效内容。外部导入只继承拥有者确认的当前设备代次、资源代次和有效范围。读取绑定到该范围最近的可见写入，混合、局部覆盖或 Load 依赖受影响的旧版本。Discard、内容失效或失败写入使相应范围不可读，直至后续确认写入。别名关系变化必须重编，同描述异句柄且别名关系不变可复用计划，但须重新核验句柄、初态、当前绑定和屏障。尺寸或设备代次变化作废相关计划、视图、绑定及旧回读。

**校验和剔除顺序。** 对所有启用通道先按逻辑顺序校验声明、范围、别名、反馈、容量与内容来源，再从呈现、外部写入、导出、回读和显式副作用反向标记。追溯读取实际依赖的版本，包含 Load、混合及局部更新需要保留的内容。仅为排序记录的读后写、写后写关系不使死输出变成必需输入。只为保留通道分配图内临时目标、执行录制回调和反查实绑。被剔除分支独占的候选上传不得写设备，共用上传按保留消费者重算首用。计划命中同样校验，不能绕过本帧失败。

**最小反例。** 两个无副作用通道顺序完整覆盖同一临时颜色目标，第三个通道采样最终版本并呈现。第二次写明确完整清屏时，第一通道剔除。改成 Load 后混合时，两个生产者均保留。改成第二通道同时采样自己正在写的同一子资源，即使删除第三通道仍须拒绝。若改为读取第一通道结果并写另一目标，第三通道采样新目标，则三者合法，两个采样边界均切开物理通道，无需因此增加 Submit。

**附件动作。** 普通写默认保留所需旧内容。按物理通道计算附件动作，完整覆盖且无需旧内容时才可忽略初值。后续采样、导出、截图或呈现依赖的内容必须 Store，仅无后续消费者的临时附件允许丢弃。图描述用途和位置，由 RHI 维护唯一的执行状态，禁止另建一份已提交状态。

**冲突与范围。** 在[状态跟踪器](../engine/rendering/rhi/sync/tracker.cpp) 统一校验读前已初始化、同通道附件与采样反馈、重叠读写及丢弃后读取。Load 要求旧内容有效，完整 Clear 建立有效内容，Discard 使相应范围失效。实际绑定的视图、Mip、Layer、Aspect 和缓冲偏移须与声明一致。以 [BarrierCompiler](../engine/rendering/rhi/sync/barrier_compiler.cpp) 生成候选转换，屏障必须对应准确的执行位置。依赖与画序矛盾时报告首个通道和范围并拒绝整帧。可按需展开完整依赖边与生命周期用于诊断，关闭展开仍须拒绝相同故障。

**候选上传。** 当前 `seedTexture` 与 `seedBuffer` 在真实写入前补登记有效内容，部分绘制读取按整块缓冲声明。迁移时先由 `Batcher2D::Prepare` 生成 `Uploads()`，把有来源的预定写入按提交段和上传序号登记在首次读取前。每次写入登记目标句柄和半开区间 `[offset, offset + size)`，拒绝加法溢出、越界和无数据的占位写。只合并同一时点、同一资源的连续或相交有效范围，不能跨越未写空洞。按实际顶点、实例、索引和常量的偏移、跨度声明读取。设备已完成的外部写入单独提供初态。只有待上传的计划而无真实数据时不得放行。新建 4 KiB 缓冲，计划写入开头 48 B，首读 48 B 可通过预检，首读 96 B 须在任何写入前失败。不能等到预检后的 `WriteBuffer` 才告知图首帧会写入哪些字节。

**合并判定。** 对剔除后仍连续的光栅通道按画序从左到右扫描。只在同一视口和提交段内合并，要求附件集合、目标子资源、尺寸、样本数、方向及深度模板约定兼容。后继通道只能继续使用前一通道的有效附件内容，且顺序可由同一物理通道内的绘制表达。首个完整清屏折入首次 Clear，保留末次 Store 需求。后续独立清屏、中间采样或复制、截图、显式观察点、无法在通道内表达的屏障与强制切段均结束当前物理通道。若同一逻辑通道对重叠子资源同时采样和写入，直接拒绝，禁止靠切段掩盖反馈环。多个视口共享目标时，局部清屏不得覆盖其他视口。不能证明兼容时分开执行并记录首个阻断原因。WebGL2 在合并区间保持同一 FBO 绑定。分别统计逻辑通道、物理通道、FBO 切换及 Submit 次数，移动 GPU 带宽收益须实测。

**提交与恢复。** 预检、反查或录制失败时撤回候选，计划内设备写入与提交均为零。真实上传中途失败时，只登记设备已确认写入的区间。未触及的范围撤回候选并保留原状态，部分执行且内容不确定的范围作废。分段提交成功后才发布相应末态和令牌。后段失败保留已成功前缀及其令牌，隔离疑似部分执行的目标，不呈现残帧。修复后重绘完整画面，不重放玩法事件。设备丢失时整代失效，按 WIRE-04 重建后重录。

**工作包交接。** 依照[渲染实施计划](../specs/rendering-plan.md)，WP-03 交付 RHI 写入、失效和屏障位置契约。G08 在核心测试和 WIRE-03 用通用回调复现上述反例，G09 在 CHECK-01 和双几何夹具核对冻结区间、槽表与仅绑定绘制的入口。G13 在 Runtime2D Test 21 接入两者，交替录制世界 A、HUD B，在第二次编批后再录制第一通道，核对两段命令区间仍分别绑定 A、B。同一执行器开关合并和计划缓存，交叉检查四种组合的画序、像素与拒绝位置。记录编译耗时、命中率、驻留字节和失效原因。公共结构变化同步重编消费者。全程只使用单计划缓存。

### 10 实施决定

**BUD-03 统一正式入口、绑定和上传。** 维持两类几何及现有批处理器。稳定排序多用一份索引工作区，换取确定画序并减少整条命令搬运。禁止按纹理重排透明图元。

1. **单次抽取。** [Runtime2DAppImpl](../engine/runtime_2d/runtime_app.cpp) 已拆出 `StageExtractImpl` 与 `StageRenderImpl`，公开的 `Runtime2DApp::RenderFrame` 也经由 `ExtractAndRender` 串联两者。按固定源序合并已提交世界的实体、变换、可见性与画布来源，核对世界、步号、请求和资源版本。冻结投影、视口、裁剪与 UI 布局版本。丢弃迟到结果，抽取失败不提交旧帧，借用到期后不保留世界指针。
2. **先编批再绑定。** [Batcher2D::Compile](../engine/rendering/renderer_2d/batcher2d.cpp) 稳定归并索引，只合并相邻兼容项。每个逻辑通道固化批次、裁剪、槽表和分段偏移，避免下一次 Compile 覆盖待录数据。`Prepare` 和 `Record` 不向设备写入或提交。按 RFC-0013，从当前自行开始和结束通道的 `Record` 中提取仅绑定和绘制的内部函数，独立测试也调用同一绘制逻辑。正式图执行器统一发出物理 Begin/End，任何批次回调不得抢先提交。
3. **按帧槽复用。** 沿用 [BatchFrames2D](../engine/rendering/renderer_2d/batch_frames2d.cpp) 三帧槽和有界绑定组缓存。预热后清长度保留容量，先预留再建立借用。按设备代次、布局、按槽排列的视图及资源代次、采样器和缓冲范围完整比较。每槽独立记录已上传版本，即使本帧元素未变，轮换到旧槽仍要补写其缺失数据。
4. **检查在途区间。** 轮转下标只选候选槽，`Poll` 后以 `IsComplete` 确认可写。提交前按对齐和实际分段核算实例、顶点、两种索引及常量空间。尾部不足按图元边界切段，总量不足按 [RHI 上传预算](rhi.md) 处理，仍不足则明确失败并在释放后重试。正常呈现已关闭 `allowStallReclaim` 和末次等待，保持 `FinishInto` 和编码器复用。不得覆盖在途段、漏画或降低可见量。
5. **外部资源失效。** 当前 [Renderer2D](../engine/runtime_2d/renderer_2d.cpp) 仍在帧末调用 `ReleaseExternalTextureViews()`。按 RFC-0012 改为有界跨帧复用时，换包、UI 关窗、字形页替换、切语言、尺寸重建或设备重绑均须通知失效。先撤销借用和绑定，再按末次令牌退休视图，由原所有者处理底层资源。用 70,000 帧压测核对槽代次、缓存上限、命中、创建、淘汰与额外驻留。代次位数本身不能推断整个设备的失效时间。
6. **空帧与批次交接。** 逐帧编批，复用容量和已验证的静态几何，不持久化 HUD 批次结构。有绘制时按逻辑通道交付只读批次区间、管线和材质绑定快照、纹理槽表、裁剪模板状态、几何及上传字节范围、断批原因。通道间一律封批，物理合并不改变此边界。借用数据保持到本次录制和上传消费完成，禁止跨帧保存临时指针。可显示但无图元时提交空列表，跳过无用上传和 Draw，保留输出清屏、必要的最终拷贝和呈现。零尺寸表面暂停取图，既不提交也不推进呈现编号。

```cpp
enum class Draw2DKind : uint8_t { InstancedQuad48B, IndexedMesh20B };

struct BatchKey {
    rhi::RenderPipelineHandle pipeline;
    uint32_t                  materialBindingId = 0;
    uint32_t                  textureBindingId  = 0; // 网格用单纹理，实例批次封口时填槽表 ID
    rhi::SamplerHandle        sampler;
    uint8_t                   blendMode         = 0;
    uint32_t                  clipStateId       = 0; // 帧内不可变裁剪状态，0 为无裁剪
    Draw2DKind                vertexLayout      = Draw2DKind::InstancedQuad48B;
    bool operator==(const BatchKey&) const noexcept = default;
};

struct DrawItem2D {
    BatchKey batchKey;
    int32_t  canvasOrder  = 0;
    int16_t  sortingLayer = 0;
    int16_t  zIndex       = 0;
    uint32_t groupOrder   = 0; // 同 Canvas、层和 zIndex 下的有序组
    uint64_t stableOrder  = 0; // 组内唯一绘制序
    rhi::TextureHandle sourceTexture{}; // 实例的源纹理，不参与排序
    float    zDepth       = 0.0f;
    uint32_t payloadIndex = 0;
    bool     isOpaque     = false;
};
```

### BATCH-04 绑定提交与同代重编

`BatchSubmitConfig` 已携带逐批绑定表。调用方须在图完成本次消费前保持数据有效。空布局管线无需提供。结构大小、槽号或上传格式改变时，全体消费者和测试代理同代重编，并复验绘制顺序、布局与绑定。

使用纹理的调用方按 `Batches()` 顺序提供每批管线需要的全部绑定组及纹理组索引。纹理组内按绑定号升序排列纹理视图，使用的前几个槽逐个匹配本批源纹理，剩余活跃槽也提供有效占位视图。采样器必须与本批一致。提交前检查整表，缺组、布局不符、槽序错误、资源失效均须报错。每次绘制前显式设置本批绑定组。同一批可复用已创建的组，资源归调用方所有，沿用 RHI 的提交完成和延迟释放约束。

在 NullDevice 复核双纹理合批、跨批换组、错误输入和恢复。四平台各目标图形后端的真实像素、裁剪、着色器布局和帧成本需在各自设备另验。

### 组内排序和相邻合批

**禁止按正在比较的两个对象选择排序规则。** 设同层按顺序提交近处透明 A、不透明 B、远处透明 C。若混合比较时用提交序，只有两者都透明时按深度，便得到 A < B、B < C、C < A。比较关系不具传递性，稳定排序也无从修复。

先按视口、[Pass 槽](../engine/rendering/core/render_pipeline.hpp)和 Canvas 分区。Canvas 按 (canvasOrder, 稳定创建序) 升序。世界画布的外层键固定为 (sortingLayer, zIndex, groupOrder)，按有符号层级升序。每个组在提取前声明一种规则。默认普通组允许混排，独立的透明深度组保持远到近。组内序号按稳定绘制顺序产生，多线程先按固定源序合并。[场景抽取与直接批次](architecture/target/scene.md#一次推进多处绘制)共用该序列，交错 A、B、C 时不得按数据来源重排。组边界、蒙版写入与恢复、离屏合成均先封批。相同状态不能穿越这些边界。

| 组与槽位 | 组内顺序与约束 | 验证 |
| --- | --- | --- |
| 普通画序，World2DTransparent | 不透明与透明都按 stableOrder 升序，默认不读写深度 | 上例顺序始终 A、B、C。纹理和混合模式只影响断批 |
| 透明深度组，World2DTransparent | 参与遮挡的透明精灵按相同相机投影的 zDepth 降序，再按 stableOrder 升序。读深度不写，拒绝非有限值和超出 [0,1] 的未裁剪深度 | 单独把 A、C 置入该组，顺序 C、A。同深度回到 A、C。普通 zIndex 不充当深度 |
| 显式深度不透明组，World2DOpaque | 只有绘制契约允许提前、写深度且无画序依赖的图元可进入。近到远、相等按 stableOrder | 半透明、依赖画序或缺少深度附件时拒绝该配置，不能仅按 isOpaque 提升 |
| UI，ScreenCanvasUI | 仅按 UI 的 PaintOrder，忽略世界层与深度。嵌入粒子占据宿主指定的连续画序区间 | 按滚动、裁剪、复合层顺序检查像素，禁止跨 UI 指令重排 |
| 局部 Y-Sort | 限标记子树内按脚底 Y、stableOrder 升序，整组按外层键占一个位置 | 相邻树和其他画布顺序不受影响 |

**确定性量化 Y-Sort 键与 `BatchBreakStats` 断批遥测（Wave 10 C10，`fb3227b`）**：
- 在 [sorting_group2d.hpp](../engine/rendering/renderer_2d/sorting_group2d.hpp) / [sorting_group2d.cpp](../engine/rendering/renderer_2d/sorting_group2d.cpp) 新增 `SortingMode2D::QuantizedYSort`、`YSortRange2D`（`ValidateYSortRange2D`、`kDefaultYSortQuantizationBits = 24`）、单调整型量化函数 `ComputeQuantizedSortKey` / `ComputeYSortKey` 以及总序复合键 `ComposedSortKey2D`（`PackSortingGroupPrimaryKey`、`ComposeSortingGroupKey`、`ComposeYSortKey`、`ComposeSortingGroupYSortKey`、`ComposeSortingLeafYSortKey`，按 `sortingLayer` / `orderInLayer` / 量化键高位打包并以完整 `SourceOrderKey2D` 确定性消解等 Y 平局，对 NaN/Inf 及 `minY >= maxY` 失败关闭）。
- 在 [batcher2d.hpp](../engine/rendering/renderer_2d/batcher2d.hpp) / [batcher2d.cpp](../engine/rendering/renderer_2d/batcher2d.cpp) 新增零每帧堆分配的 `BatchBreakStats`（`totalBatches`、`breaksByPipeline`、`breaksByTexture`、`breaksByBlend`、`breaksByScissorClip`、`breaksByMaterialParams`、`breaksByCapacity`、`breaksByOther`、`mergedDrawCalls` 与 `TotalBreaks()`）、纯投影函数 `SummarizeBatchBreakStats` 及只读访问器 `Batcher2D::BreakStats()`，回归覆盖见 [test_renderer2d.cpp](../engine/rendering/renderer_2d/tests/test_renderer2d.cpp)。

**三种身份分别比较。** 以下为 G07、G09 和 G13 的目标契约。上方 `BatchKey` 示意字段不能单独决定合批。

| 用途 | 比较范围 | 最小反例 |
| --- | --- | --- |
| 固定材质绑定 `materialBindingId` | 同一布局下比较固定材质通道的视图、采样器、完整代次及常量字节。普通实例由槽表选择的源图单独处理。固定材质通道不得挪入动态槽 | K=2 时仅换实例源图 A/B/A 共一批。若第二项还改变固定材质遮罩图或常量，三项分别成批 |
| 动态槽与封口后的 `textureBindingId` | 普通实例按完整源纹理及实际视图身份分槽。现有 `sourceTexture` 走约定默认视图。改变采样器先封批。封口后按槽序解析全部活跃视图和占位绑定，缓存命中仍比完整绑定表 | 同一底图不同采样范围不可误用原槽。散列相同但槽表为 A/B 和 B/A 时不得共用错误绑定 |
| 逻辑通道采样声明计数 | G13 汇集所有批次、固定材质通道及占位采样资源，按完整底层 `TextureHandle` 去重。不同视图或采样器不增加底图数，各自的访问范围和阶段仍须保留 | 同一底图的两个 mip 分别读取，容量计一张，缺报其中一个 mip 仍须拒绝。物理合并不合并两个逻辑通道的额度 |

**区分三种容量。** [Batcher2D 的单批逻辑槽上限](../engine/rendering/renderer_2d/draw_types.hpp) 为 8，[Runtime2D](../engine/runtime_2d/renderer_2d.cpp) 现最多选 4，内置实例 Shader 也静态绑定四槽。每个受限逻辑通道最多声明 64 张不同采样纹理。第 65 张返回 `OutOfCapacity`，计划内写入、提交和呈现均为零，不得靠拆批或重分段绕过。设备的活跃 BindGroup 数量单独核算，按 RFC-0012 需支持第 65 个合法组。

**保留 Test 21 E2 的输入和判定。** [现有实例路径](../engine/runtime_2d/renderer_2d.cpp#L348) 在含实例的逻辑通道中始终为默认白图计一次，即便末批正好装满。白图本身再次出现不重复计数，也不凭预留名额虚构上传或绘制。仅含网格时按实际声明计数。[原容量夹具](../engine/runtime_2d/tests/test_runtime_2d.cpp#L4437) 只创建额外纹理。G13 移除假写时，先在受测帧前真实初始化这些纹理，再核对白图加 63 张通过、白图加 64 张拒绝。另测白图加一张仅创建且未写入的纹理，必须因读取无来源失败，补齐写入后可重试。

**槽数先选变体。** 变体集合为 K∈{1,2,4,8}。按 [RHI §4.3](./rhi.md) 对每个候选的全部活跃纹理与采样器组合检查阶段上限、合计上限、材质额外通道和链接结果。选已发布且满足能力的最大 K。若只余 6 个槽且有 4、8 两档，选 4。仅有 8 档就报告缺少合法变体，运行时只写 6 个槽不能改变已声明的活跃资源数。记录每档失败原因和实际 K。

**算法对照（RFC-0013）。** 对照 PixiJS 8.10.2 [Batcher](https://github.com/pixijs/pixijs/blob/v8.10.2/src/rendering/batcher/shared/Batcher.ts#L394-L624) 与 [StencilMaskPipe](https://github.com/pixijs/pixijs/blob/v8.10.2/src/rendering/mask/stencil/StencilMaskPipe.ts#L48-L131) 核对槽号和模板断批。相同状态下 K=2 的实例 A/B/A 应为一批，槽号 0/1/0。20 B 网格无槽号，纹理 A/B/A 应为三批，切换索引宽度或布局也断批。禁止借颜色通道隐藏槽号。写入或恢复蒙版、进出滤镜和外部网格均为批次边界，即便共用一个物理通道也不能跨越。

**合批步骤。** 按最终顺序扫描。比较目标、管线、材质绑定快照、采样器、混合、裁剪、模板、视口和顶点格式。普通实例批次的采样器改变即断批，自定义材质内同图多采样器交给 Program 的资源映射。网格还要比较纹理和几何绑定。实例按纹理首次出现顺序建槽，忽略尚未生成的 textureBindingId。已出现的绑定复用原槽。新纹理超出 K 时封批重建，禁止回头合并。未用的活跃槽绑定有效且类型匹配的占位资源。封口时固化不可变槽表，按位覆盖上传副本 packedFlags 的低 4 位，保留高 28 位。迭代期间不写回缓存。裁剪状态按内容去重，比较完整状态并验证容量，不能截断或回绕复用。

WebGL2 生成固定槽的采样分支，实例槽号以 flat 整数传递。需要 mip 的变体在分支前求 UV 梯度，在各静态采样器分支内显式传入梯度。用交错槽位、急剧缩小与倾斜 UV 校验层级和接缝。无 mip 档单测，不代替 mip 测试。

- **反例**。K=2 时 A/B/A/C 形成 [A,B,A] 和 [C] 两批。在第二项后切换裁剪，即使纹理相同也要断批。相同排序键的稳定序按创建或绘制顺序产生，不能使用 Swap-Remove 后的稠密数组下标。另测连续 50K 个同层透明实例、剪切父子和反色半透明交叠。

---

### 4.1 满载验证

1. 用独立的预期画序检验排序器，三图元反例打乱存储顺序共 6 次，保持 stableOrder 不变。另测等深、不同画布同序号、65,537 个不同裁剪状态与重复槽号。排序通过后，逐项与合批两条路径对照有效图元、顺序摘要、裁剪栈及像素，覆盖负缩放、剪切、深度和半透明交叠区域。
2. 保持完全可见、同图集和同状态，直接测 1K、10K、20K、50K。另设频繁切换 K+1 张纹理、裁剪和材质的压力组。第一组验证合批上限，第二组统计不可合并原因。
3. 每个非空逻辑通道单列首批，通道内每次断批只计一个首要原因，保留完整的状态差异。沿用[现有比较顺序](../engine/rendering/renderer_2d/batcher2d.cpp#L582)并补齐显式边界。依次检查视口与画布、组与蒙版或滤镜边界、管线、固定材质、采样器、混合、裁剪与模板、顶点布局、外部网格、网格纹理及索引格式、网格容量。实例若需要新上传段，不在旧段试插纹理槽。其余实例检查槽容量。最后计上传切段。例中管线和裁剪同时改变，主因记管线，差异同时保留两项。核对总 Draw 与各类断批、首批、上传分段和独立网格数量。帧时间须包含 Extract、排序、填充、上传与提交。

**硬件复验**　保留三种结果。命令测试验证批次、画序和裁剪。按合批结果手工编码的后端夹具验证索引指令与像素。正式路径须覆盖 `Prepare`、`Uploads()`、逐批绑定和索引录制，由图统一控制提交。孤立的 `SubmitToDevice` 调用只计接口验证。使用两张可区分的纹理交错提交网格和实例，覆盖透明叠加、裁剪边界、非等比视口及设备重建后的第一帧。按 [ADR-0024](adr/0024-four-platform-delivery.md) 分别留存 WebGL2 及 Windows/Android/iOS 原生图形后端的绑定、索引范围及参考像素差异（尚待重建/落地的原生后端单列缺证）。缺绑定、把索引展开成顶点或复用旧设备结果都不能通过正式路径验收。见[现有夹具范围](../tests/render2d_gpu/evidence.md)。

### 4.2 20K 与 50K 的 CPU 搬运成本

以现有索引排序为基线，按实际复制量评估连续分段填充，避免全量移动 DrawItem。先固定每帧全部可见且位置变化，再单列静态缓存命中。每条路径都保留 §4.1 的排序和像素判据。索引路径的内存估算如下。

| 只估算实例与索引，不含源命令、UI 与分配器 | 20K | 50K |
| --- | ---: | ---: |
| 48 B 实例的一份输出 | 960,000 B | 2,400,000 B |
| 两份 32 位索引，供稳定排序交换 | 160,000 B | 400,000 B |
| 若实例另经一次完整暂存，以上三块同时存活 | 2,080,000 B | 5,200,000 B |

目标是先排索引并规划分段，再在每段按序填入实例和纹理槽。比较一次写入与额外暂存的访存、耗时和峰值。另记源命令、完整键、直方图、对齐、JS 复制、驱动上传和 [GPU 在途区](./rhi.md) 的真实开销。只排索引可能增加随机访存。若耗时反升，检查缓存命中和提取顺序。不可把预估少分配的字节直接算作驻留收益。

## 5. 二维光照、后处理与分块缓存
- **二维光照。** 可选光照通道向 `lightMap` 写入点光、聚光和阴影遮挡结果。合成通道读取它与 `sceneColor`，写入独立颜色目标。各通道通过 `DescribeUses` 声明资源读写。
- **屏幕后处理。** 在 `PostProcess` 槽对世界画布执行 Bloom、模糊、扭曲和调色等可选效果。后续 `ScreenCanvasUI` 保持 HUD 原始清晰度。
- **静态背景缓存**：不变的背景几何可在资源版本内复用，切换纹理或视口时校验旧代引用。

## 6. 领域 09、10 的正式游戏验收

### 现有证据

[RenderPipeline](../engine/rendering/core/render_pipeline.cpp) 已按槽调度、核对资源声明并记录屏障。[PASS-01 至 05](../engine/rendering/core/tests/test_core_main.cpp) 使用 NullDevice。[WIRE-03](../tests/wire03_rendergraph_2d/evidence.md) 用专用适配器验证三通道和漏声明拒载，[CHECK-01](../tests/check01_batcher_gpu/evidence.md) 验证合批回读与旧代拒绝。[Runtime2D](../engine/runtime_2d/renderer_2d.cpp) 已通过 `ExecuteSegmentedFrame` 接入清屏与批绘制。[Test 21](../engine/runtime_2d/tests/test_runtime_2d.cpp) 包含漏声明、反馈环、双段提交、第二段失败和恢复。三种目标帧路径尚需按四平台分别验证。按[领域表](engineering/PRODUCTION_READINESS.md)记录，修复 #723 使原 BUD-03 两组的编码器与批处理器稳态堆分配从每帧 8 / 654 次降至 0 / 0 次。该专项已按 [ADR-0022](adr/0022-showcase-regression.md) 退役，完整帧仍须测量抽取、构图、绑定及驱动成本。

### 接入与复测目标

按 [ADR-0024](adr/0024-four-platform-delivery.md) 与 [ADR-0022](adr/0022-showcase-regression.md)，核心测试先用最小合成输入核对契约。正式验收使用调用方提供的外部工程，分别在 Windows、Android、iOS 与 Web（桌面和移动浏览器分测同一制品）四平台独立留证，保留历史问题号，不恢复仓内演示工程。

1. **09 RenderGraph**　让世界画布写离屏目标，经写后读屏障合成到另一目标，再叠加中文 HUD 并呈现。按帧号关联声明、依赖、屏障、提交令牌与回读像素。分别禁用首次清屏后加载、同附件反馈、漏报末通道读取、错报缓冲区间、销毁缓存命中的纹理、制造 Store 与丢弃标记冲突。每项须定位通道，设备写入和提交均为零，已提交状态不变。修正后在同一管线重试，与正常帧像素一致。另注入第二段 Submit 失败，核对仅首段令牌有效、残帧未呈现、下次完整绘制可见。
2. **REC-04 分辨率恢复**　保留历史反例。NullDevice 从 640×360 调至 8192×360 被拒，改回 640×360 报成功却无画面，改到 641×360 才恢复。复测要求应用、渲染目标、相机与 UI 一并提交尺寸及 DPR。失败后旧尺寸下一帧仍可绘制和命中，原尺寸重试与随后改宽均验证实际输出。硬件另测各自上限外一档。
3. **10 正式合批**　按 §4.1 对照逐项绘制与合批的画序摘要、裁剪和像素。固定可见量，交错改变纹理、混合、裁剪和图集版本，再让三槽同时在途。核对旧绑定未命中、无隐式全设备等待、容量耗尽未覆盖在途段、释放后重试无重复绘制。按[性能预算](engineering/PERFORMANCE_BUDGET.md)分列预热、稳态、满载的分配次数、峰值、CPU 分段、断批原因、上传字节与离屏显存。四档逐轮留存实际呈现间隔 P50/P95/P99 及超时比例，缺呈现时间戳时标待验，不能以回调间隔、提交或回读耗时代填。
