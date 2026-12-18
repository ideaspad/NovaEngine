# RFC-0013 二维渲染架构整改与兼容迁移

状态：定稿（文档实施基线，2026-12-17）

本稿一次给出图形各层的选择、数据边界、失败语义、迁移及验收。由 Codex 按项目负责人要求编制。[G01 六项接口契约](../../specs/rendering-plan.md)已写定。文档使用“当前”标识源码事实，其余要求描述整改目标。批准记录分别见 [A07](../adr/0007-render-graph.md)、[A08](../adr/0008-rhi.md)，本稿不代替批准、源码实施或实测记录。

[工作包与依赖](../../specs/rendering-plan.md) · [验收矩阵](../engineering/RENDERING_ACCEPTANCE.md) · [PRD-005](../product/PRD.md) · [FR-003-01 至 03、TEST-003-01 至 03](../../specs/003-m2/spec.md) · [C07–C10、C22](../../specs/009-industrial/work.md)

**已定范围**　[ADR-0025](../adr/0025-architecture-consistency.md) 规定架构一致性。[RFC-0012](0012-p0-lean-playable-web-core.md) 继续约束 P0 的 WP-00 至 WP-14。本稿将支柱 3 的清理目标落实为 §08 的行为规则。扩展内部 C++ 描述要求全体重编，外部 C 兼容契约、验收分母、发布授权和预算保持原值。

**要解决的问题**　同一帧的资源声明、真实上传和设备完成发生在不同时间。目前多个入口分别计算状态或缓存身份。若直接套入第三方场景、图或材质运行时，调用方还要维护另一套销毁与恢复顺序。整改目标是让一条从已提交快照到实际呈现的链路承担这些职责，任一步失败都能定位并恢复。

## 01　选型与范围

**架构一致性优先。** Unity 7 是帧图与二维调度的主要参考，Filament 是图形驱动与材质体系的主要参考。Graphics2D 和 Batcher2D 由 Nova 自主实现。PixiJS 仅作合批算法对照。

### 引入第三方项目前先明确归属

评审时先说明拟解决的问题，再对照引擎现有边界，回答四个问题。

| 检查项 | 需要说明的责任 |
|---|---|
| 对象身份 | 谁持有权威数据，是否需要在两套对象树之间持续同步？ |
| 生命周期 | 谁创建、更新和销毁对象，设备丢失或切换场景后由谁重建？ |
| 资源管理 | 谁拥有资源、谁只借用，谁决定何时可以覆写和回收？ |
| 调度 | 谁决定画序、通道与提交时点，是否会有两套执行队列各自重排？ |

如果第三方项目能通过现有接口承担一项完整职责，或能明确替代旧模块，可以考虑直接引入。若需要长期并存两套管理机制，先比较同步、失效、恢复和升级成本。优先在现有模块内吸收算法。确需保留额外机制时，评审稿要说明收益、责任边界和退出方案。

按 [ADR-0024](../adr/0024-four-platform-delivery.md)，Windows、Android、iOS、Web 同为正式游戏交付与开发验证目标。Web 桌面和移动共用制品，分别采证。Android 按 [ADR-0028](../adr/0028-android-vulkan11.md) 分 GLES3 和 Vulkan 1.1 及以上。[原生设计](0014-native-graphics.md)选用 Windows x64 / Win32 / Direct3D 12，iOS arm64 推荐 Metal，MoltenVK 仅作备选。正式决定见 [ADR-0026](../adr/0026-native-graphics.md)。Null 只检查契约。

表中路线按职责选择一个主要参考。Godot 基础库迁移已有决定，Unity 和 Filament 仅提供设计参照。外部工具和库的引入按[第三方边界](../third-party.md)登记版本、许可、更新和退出路径。

| 领域 | 技术来源 | 交付方式与保留项 |
|---|---|---|
| Foundation | Godot Core | 延续 [ADR-0013](../adr/0013-godot-foundation.md) 已有路线。自有代码用 Nova 容器和分配器，第三方类型限制在私有桥接层 |
| RHI | [Filament v1.82.0 Backend](https://github.com/google/filament/blob/v1.82.0/filament/backend/include/private/backend/DriverAPI.inc#L496-L566) | 保留 IDevice、64 位句柄、录制器、真实后端和提交令牌。按驱动声明、命令、资源退役重整内部职责 |
| RenderGraph | Unity 7 SRP Core 17.7.0（`Core/Runtime/RenderGraph/Compiler/NativePassCompiler.cs#L170`） | 独立 C++ 实现有序图编译器，保留现有槽编号、回退规则与故障诊断 |
| 二维渲染管线 | URP 17.7.0 Renderer2D（`URP/Runtime/2D/Rendergraph/Renderer2DRendergraph.cs#L973`） | 按相机需求选择目标、组装通道和呈现。由 Nova 的二维列表代替 Unity RendererList |
| Graphics2D 与 Batcher2D | Nova 自有实现 | 按 Renderer2D 确定的顺序处理单个逻辑 Pass 内的绘制，保留 48 B 实例与 20 B 网格。PixiJS 仅作算法对照 |
| Shader 与 Material | [Filament 材质包到 Program](https://github.com/google/filament/blob/v1.82.0/filament/src/MaterialParser.h#L89-L100) | 自有离线包和运行时。继续直接使用 Slang、SPIR-V Tools、SPIRV-Cross，Vulkan 继续直接使用 VMA |

### 整体引入与自主实现的代价

| 方案 | 能省掉的工作 | 仍需承担的边界与本次选择 |
|---|---|---|
| 完整 Filament | 驱动、材质编译、场景渲染与帧图 | 要同时迁移现有 Renderer2D、材质输入及图执行器。仅接 [backend 静态库](https://github.com/google/filament/blob/v1.82.0/filament/backend/CMakeLists.txt#L405-L455) 也会依赖 math、utils，DriverApi 在 private 目录，且 [FrameGraph 编入主体](https://github.com/google/filament/blob/v1.82.0/filament/CMakeLists.txt#L159-L169)。选择参考重写 |
| 直接接入 [bgfx](https://bkaradzic.github.io/bgfx/internals.html) | 跨后端驱动和资源操作 | View 的 Sequential 可以保序，但需重新划分排序、上传、预检、提交与完成事件，还要适配 [shaderc 输入](https://bkaradzic.github.io/bgfx/tools.html)。若未来决定把后端维护整体交给上游，优先复议此路线 |
| 直接接入 [Sokol GFX](https://github.com/floooh/sokol/blob/master/sokol_gfx.h#L5857-L5881) | 简洁的图形接口与后端 | sg_commit 返回 void。Nova 仍需独立定义同代 GPU 完成值、分段失败和恢复语义，同时选择保留 Slang 或迁移至 [sokol-shdc](https://github.com/floooh/sokol-tools/blob/master/docs/sokol-shdc.md)。本轮不增加第二层图形封装 |
| 独立 C++ 实现 | 保留正式 Runtime2D 消费者、已有命令校验与原生对象管理 | 代价是继续维护图形驱动、浏览器兼容和 GPU 调试。以已存在的接口为迁移单位，避免整套平行实现 |

目前没有同功能体积、首帧或帧时对比。选型依据是源码可追溯性、运行目标、跨层责任和迁移面。Unity 使用本机 **7000.0.0b1** 预览版，结论限于该版本。本文描述行为与数据契约，由 Nova 独立实现，不复制 Unity、PixiJS 或 Filament 源文件。

## 02　统一架构与数据归属

一帧先收集表现快照、确定相机输出和各绘制组，再编译通道与批次，最后由设备线程提交。图和批次各自只决定一件事。图决定资源何时可读写以及通道能否共用一个目标。批次决定哪些相邻元素能放在同一次绘制中。

```text
已提交快照  ──►  相机与 Canvas  ──►  Graphics2D 有序元素
                                       │
                          组内批次、材质引用、几何上传范围
                                       ▼
相机输出需求  ──►  Renderer2D  ──►  逻辑 Pass 与资源访问声明
                                       ▼
                           RenderGraph 编译与帧内解析
                                       ▼
材质包 ──► 程序与管线 ──►  物理通道、屏障、批次、提交段
                                       ▼
                               RHI 预检与设备提交
                                       ▼
                         WebGL2 / GLES3 / Vulkan / Metal（目标） / Null
```

| 产物 | 唯一写入方 | 持有内容与寿命 |
|---|---|---|
| 可见元素快照 | Runtime2D 抽取层 | 相机、画布、稳定序号、变换和资源借用。消费结束前由读者保持有效，不能反向修改玩法 |
| 批次计划 | Batcher2D | 有序元素区间、断批原因、槽映射和字节需求。默认按帧生成，复用内存容量，当前帧绑定实际缓冲偏移 |
| 逻辑图 | Renderer2D 与 Pass 构建器 | 本帧资源版本、读写范围、目标、外部副作用。图句柄不得存入业务组件 |
| 编译计划 | RenderCore | 有效通道、合并区间、资源首末使用、附件动作及同步需求。可复用结构，禁止保存上一帧的借用和完成值 |
| 材质与管线 | ShaderLibrary 持有模块，RenderCore 持有材质及完整 PSO | 设备后端管理真实 Program。缓存只索引已经有所有者的资源，所有记录校验代次 |
| GPU 资源 | RHI 设备线程 | 管理原生对象和完成值。上传器拥有资产纹理及其默认视图，图只导入，临时目标由图资源池管理 |
| 呈现 | Runtime2D 发起，平台宿主提供当前表面 | 本帧有效输出才呈现。恢复或尺寸改变后重新取得有效目标，失效表面不进入新帧 |

**关键的五种身份。** 资产版本描述数据来源，图资源版本表示本帧第几次写，设备句柄识别 GPU 对象，提交令牌标明 GPU 完成进度，材质绑定身份描述不可变参数组合。这五者分开处理。图资源结束使用时可以提示回收，真正覆写和销毁仍须满足设备完成条件。

## 03　RenderGraph 与二维管线

### 固定画序和编译器如何共存

Unity 的录制入口（`URP/Runtime/UniversalRenderPipelineRenderGraph.cs#L8`） 先让 Renderer 记录这一帧，再编译执行。URP 2D（`URP/Runtime/2D/Rendergraph/Renderer2DRendergraph.cs#L973`） 依次组织资源、主绘制前、主绘制、主绘制后几个阶段。DrawRenderer2DPass（`URP/Runtime/2D/Rendergraph/DrawRenderer2DPass.cs#L119`） 声明列表、纹理、颜色和深度附件，执行回调消费列表。

Nova 沿用 [七个有效 PassSlot](../../engine/rendering/core/render_pipeline.hpp#L75)。编号 0、2、3、4、5、6、7 分别对应 PreWorld2D、World2DOpaque、World2DTransparent、PostProcess、ScreenCanvasUI、Overlay、PresentBlit。保留退役的 1 号空位。槽定义相对顺序，一个槽内有零到多个逻辑 Pass，按稳定注册顺序执行。未用的槽无需空转，PresentBlit 仅在需要最终拷贝时出现。

### 编译器的最小完备流程

| 阶段 | Nova 的处理规则 | 上游依据 |
|---|---|---|
| 1　录制与校验 | 标记外部资源、临时资源、附件、采样和字节范围。写入产生新内容版本，普通写默认保留旧内容，完整覆盖必须明确证明 | Builders.UseResource（`Core/Runtime/RenderGraph/RenderGraphBuilders.cs#L288`） |
| 2　确定有效工作 | 从最终呈现、外部写、截图、显式副作用倒查生产者。无消费者且无副作用的支路可裁掉。剔除后保持相对画序 | 两阶段剔除（`Core/Runtime/RenderGraph/Compiler/NativePassCompiler.cs#L507`） |
| 3　合并物理通道 | 只合并连续的兼容光栅通道。检查目标、子资源、尺寸、采样数、深度模板和读写关系。中间采样、回读、复制、强制分段或无法表达的屏障均阻断 | CanMerge 和原因（`Core/Runtime/RenderGraph/Compiler/PassesData.cs#L854`） |
| 4　资源与同步 | 按合并后的实际区间计算首用、末用。图给出用途和位置，RHI 按实际初态计算读写冲突与布局过渡。只有一个执行状态源 | 使用范围（`Core/Runtime/RenderGraph/Compiler/NativePassCompiler.cs#L1188`） |
| 5　附件动作 | 需要旧内容才 Load，明确清屏则 Clear，完整覆盖才允许忽略原内容。后续读取、截图、导出和呈现必须 Store，无消费者的临时附件才允许丢弃 | Load / Store（`Core/Runtime/RenderGraph/Compiler/NativePassCompiler.cs#L1765`） |
| 6　冻结计划与执行 | 先完成全帧声明反查、命令录制和提交前检查，再按段上传与提交。缓存记录合并或切断原因。设备仅接收已经解析的命令 | 编译与执行（`Core/Runtime/RenderGraph/RenderGraph.Compiler.cs#L11`） |

第一版支持固定顺序、资源版本、按输出剔除、同目标合并、首末使用和计划缓存。只有一条顺序队列。跨队列调度、通用显存别名、可编程拆分策略、自动拓扑重排、XR 和原生子通道优化延后。WebGL2 通过保持同一 FBO 绑定和正确的附件动作执行。[Filament GL 的 nextSubpass](https://github.com/google/filament/blob/v1.82.0/filament/backend/src/opengl/OpenGLDriver.cpp#L3770) 也没有提供真正的原生子通道操作。

### 物理通道的开启与结束

[现有 Batcher2D.Record](../../engine/rendering/renderer_2d/batcher2d.cpp#L1030) 自己开始和结束渲染通道。[当前 Renderer2D](../../engine/runtime_2d/renderer_2d.cpp#L2597) 的常规有绘制帧已经是一段提交。要获得合并能力，先把批内绘制录制提取为只绑定和 Draw 的内部函数，原调用保留一层兼容包装。图执行器统一发出物理 Begin / End，把清屏折入首批 LoadOp。空帧仍有可见清屏。收益首先体现为 FBO 切换与附件操作变化，不能预先算成少一次提交。

### 结构缓存与每帧工作

Unity 7 缓存（`Core/Runtime/RenderGraph/RenderGraphCompilationCache.cs#L31`） 预留 20 项，按最近使用情况复用。命中路径（`Core/Runtime/RenderGraph/RenderGraph.Compiler.cs#L18`） 仍创建本次绘制列表。Nova 先复用现有单计划缓存，只有相机或拓扑交替导致频繁替换时再做有预算的多项缓存。记录编译耗时、命中率、常驻字节和失效原因。

- **结构键**包含通道序列、资源角色与别名关系、读写方式、子资源范围、格式、尺寸、采样数、目标方向、副作用、能力与合并策略。命中后比较规范化描述，避免散列碰撞。两个逻辑输入由独立纹理变成同一个底层子资源时必须重验。
- **帧内解析**重新取得视图、批次、动态数据和缓冲偏移，校验设备代、初始有效范围、外部依赖及同步。只换同描述纹理允许复用结构，不能复用旧绑定。
- **编译与执行分离**。计划里保存使用区间和参数槽，不保存上帧的临时地址、屏障初态、命令缓冲或 GPU 完成值。设备重建时清空设备相关缓存，重新解析新代。

## 04　三种帧路径与编译结果

下列是设计示例，均假设单相机、尺寸一致、没有额外强制切段。箭头表示有序依赖。实际引擎可因插件、裁剪或设备能力选择更保守的路径。Unity 2D 中间颜色决策（`URP/Runtime/2D/Rendergraph/Renderer2DRendergraph.cs#L268`）和最终呈现（`URP/Runtime/2D/Rendergraph/Renderer2DRendergraph.cs#L1310`）是上游入口。

### A　普通世界与 HUD

- 输入为清屏、世界精灵、透明粒子和屏幕 UI。相机与画布同尺寸，无采样输出、缩放、截图或颜色转换需求。
- 导入当前 BackBuffer。逻辑版本依次表示清屏、世界覆盖和 UI 覆盖。约束允许时合为一个物理通道，首用 Clear，末次 Store。保留透明画序，直接呈现，不申请额外全屏颜色纹理。
- 即便本帧没有可见对象，清屏仍是外部输出。默认目标不可直接使用时退回离屏后拷贝，由同一执行器选择路径，禁止宿主和图重复呈现。

### B　弹窗背景模糊

- 世界写 SceneColor。横向模糊读取 SceneColor 并写 BlurX。纵向模糊读取 BlurX 并写 BlurY。屏幕 UI 合成 SceneColor、BlurY 和弹窗内容到 BackBuffer。
- 四段目标各不相同。每条采样依赖都禁止跨越对应边界合并。SceneColor 需保持到最后合成，BlurX 在纵向处理后结束逻辑使用。去掉弹窗后，两个无消费者且无副作用的模糊通道都可剔除，目标选择也应重新判断。
- 只在画面需要时申请离屏纹理。1920 × 1080、RGBA8、单采样、无 mip 条件下，一张全尺寸图为 7.91 MiB，两张宽高各减半的图合计 3.96 MiB。三者全部同时保留约 11.87 MiB，不含深度、驱动填充、交换链及其他帧。它是容量估算，不能当成本机实测。

### C　截图、缩放与恢复

- 完整截图应在 UI 合成后取得。示例将世界和界面绘入 FinalColor，之后分别送到回读请求和最终呈现。两者均为根节点，裁剪图时不能删除任一消费者。若只截世界，回读必须放在 UI 之前，此时它就是逻辑通道之间的物理边界。
- 表面变为零尺寸时暂停取图。非零尺寸恢复后只重建尺寸相关目标，失效旧计划和旧尺寸读回。上下文丢失另走设备换代，旧代异步读回禁止送往新画面。
- 回读与上传分开。按需回读可在支持时使用 PACK 缓冲并等待完成信号。普通呈现路径应无逐帧像素回读。WebGL 默认帧缓冲内容不得跨呈现假设保留。

## 05　Graphics2D 与 Batcher2D

### Nova 自有合批模块的边界

Renderer2D 根据相机与画布确定绘制范围和顺序，Graphics2D 把现有快照转换为 DrawList2D，Batcher2D 只合并同一通道内相邻且兼容的元素，输出批次、几何、资源用途和上传区间。RenderGraph 控制物理通道，RHI 控制提交与回收。

保留 Scene / ECS 和 RmlUi 现有对象归属。不额外建立 DisplayObject 树、RenderGroup 调度器、持久 InstructionSet 或独立纹理系统。可重复使用的缓冲容量与跨帧缓存绘制结果分开管理。

### PixiJS 仅作算法对照

[PixiJS RenderGroupSystem](https://github.com/pixijs/pixijs/blob/v8.10.2/src/scene/container/RenderGroupSystem.ts#L157-L193) 区分指令结构变化与元素更新，[Batcher](https://github.com/pixijs/pixijs/blob/v8.10.2/src/rendering/batcher/shared/Batcher.ts#L394-L624) 维护当前批次的纹理槽和顺序，[StencilMaskPipe](https://github.com/pixijs/pixijs/blob/v8.10.2/src/rendering/mask/stencil/StencilMaskPipe.ts#L48-L131) 在模板写入与恢复处封批。只对照这些算法的输入与输出，沿用 Nova 现有绘制列表。对照 [SpritePipe](https://github.com/pixijs/pixijs/blob/v8.10.2/src/scene/sprite/SpritePipe.ts#L26-L50) 和 [MeshPipe](https://github.com/pixijs/pixijs/blob/v8.10.2/src/scene/mesh/shared/MeshPipe.ts#L133-L153) 时，重点检查精灵与网格交替时的画序和断批条件。

[Godot 4.5 GLES3 Canvas](https://github.com/godotengine/godot/blob/4.5-stable/drivers/gles3/rasterizer_canvas_gles3.cpp#L847-L859) 的矩形实例化与 Nova 几何布局接近，但该路径中切换纹理会断批。本机 Cocos 3.8.8 Batcher2d（`native/cocos/2d/renderer/Batcher2d.cpp#L302`） 与节点遍历、网格和模板阶段紧密关联。Nova 已有快照与多纹理批次，继续使用原有数据布局和资源身份。

### 批次编译规则

1. 将快照分到视口、PassSlot、Canvas、绘制组。保持组内原画序。透明内容不能按纹理全局重排。仅明确允许的独立不透明组可以采用其他排序策略。
2. 批次的固定条件包括目标、布局、管线、材质绑定快照、有效混合、裁剪、模板状态、采样器规则和几何类型。遇到任何不可兼容变化，先结束旧批。蒙版写入、恢复、滤镜进出和外部网格都是显式边界。
3. 实例路径在同一批维护按首次出现排列的纹理槽。相同资源复用原槽。容量用尽先封批再打开下一批。第一版保持采样器变更断批，普通精灵可按相同采样规则共享槽表。自定义材质内部的一图多采样器由 Program 的资源映射处理。
4. [现有 20 B 网格](../../engine/rendering/renderer_2d/draw_types.hpp#L115) 没有纹理索引。保留按纹理、索引宽度和布局切批，[RmlUi 文字和界面](../../engine/ui/rmlui_bridge.cpp#L1182) 继续使用索引网格。未来若确需多纹理网格，另立格式和 Shader 变体，禁止占用原颜色通道隐藏槽号。
5. 编译完成得到批次、资源访问和上传区间。RenderGraph 按实际资源反查声明，设备提交前确认所有区间和帧槽可用。跨帧仅缓存 CPU 结构，不跨帧持有栈地址、瞬时上传指针或命令令牌。

| 输入例子 | 假设 | 预期 |
|---|---|---|
| 实例 A、B、A | 状态一致，K=2 | 1 批，槽号 0、1、0，画序不变 |
| 实例 A、B、C、A | K=2 | 2 批，AB 和 CA。K=4 则可 1 批 |
| 网格 A、B、A | 20 B 顶点，三次不同的连续纹理选择 | 3 批，禁止把两个 A 跨过 B 合并 |
| A、写蒙版、A、恢复、A | 同一张纹理 | 3 个内容区间，另计蒙版操作。合并物理通道不改变模板先后 |
| 同一 Pass 使用 65 张不同纹理 | 当前正式契约 | 预检失败且零提交，不以拆批绕过 Test 21 的上限 |

**三个独立限制。** [逻辑批次上限](../../engine/rendering/renderer_2d/draw_types.hpp#L19) 为 8，[Runtime2D 现有实现](../../engine/runtime_2d/renderer_2d.cpp#L1506) 最多选择 4，且 [内置 Shader](../../engine/runtime_2d/shaders/quad2d_inst.slang#L78) 实际静态展开四槽。依[计数规格](../renderer-2d.md)，受限逻辑通道按底层纹理身份去重，计入保留白图与实绑材质纹理。白图加 63 张不同外部纹理通过，加 64 张在预检拒绝。容量样本须先初始化额外纹理，未初始化读取另测。单 Pass 的 64 张不同纹理契约与设备活跃 BindGroup 容量分别核算。第 65 个合法活跃组应可创建，第 65 张不同纹理依现约仍须拒绝。

### 可选优化与成本

首版按帧构建批次并复用容量。稳定 HUD 与静态对话框的跨帧复用延后。只有性能分析确认批次构建是瓶颈，且现有 RmlUi 几何复用不能解决时，再考虑在 Batcher2D 内部增加有界缓存。

若启用缓存，只改颜色或不影响顺序与裁剪的位移时可以更新对应数据。几何数量、画序、布局、模板、材质和纹理代次改变时，重新编译受影响区间并检查相邻批次边界。缓存可以整体关闭，关闭后画序和像素语义应保持一致。

[现有 48 B 实例](../../engine/rendering/renderer_2d/draw_types.hpp#L81) 每帧 20K 个需 960,000 B，50K 个需 2,400,000 B。三份 50K 数据合计 7,200,000 B，未含对齐、索引、常量和其他缓冲。帧槽轮转后仍须确认 GPU 侧对应版本。按帧槽保存已上传版本，未同步的槽补写必要数据，不能仅凭当前元素没有变化就跳过上传。

### 整数顶点属性的精度边界

[PackInstanceFlags](../../engine/rendering/renderer_2d/draw_types.hpp#L142) 把圆角放在高 16 位，纹理槽放在低 4 位。[Web 版顶点入口](../../engine/runtime_2d/shaders/quad2d_inst.slang#L35) 使用 float 接收再转 uint。当圆角为 1、形状为 SDFRect、混合标志为 0，槽号从 0 改到 1 时，编码从 16,777,232 变到 16,777,233。单精度不能精确区分这两个连续整数。该例是数据表示风险推导，未断言某个现有画面已出错。

保持 48 B ABI，将 flags 声明为整数输入，WebGL2 按活跃属性选择 [vertexAttribIPointer](https://developer.mozilla.org/en-US/docs/Web/API/WebGL2RenderingContext/vertexAttribIPointer)，[后端已有整数分支](../../engine/rendering/rhi/backends/webgl2/webgl2_commands.cpp#L732)。颜色另按 RGBA8 的归一化约定处理，禁止对 flags 做归一化。把顶点格式、反射和 GLSL 输入类型纳入同一版本。

## 06　Shader、Material 与管线

### 以 Filament 的程序描述为主线

[Filament 的 matc](https://github.com/google/filament/blob/v1.82.0/tools/matc/src/matc/MaterialCompiler.cpp#L108-L119) 输出包，[MaterialBuilder](https://github.com/google/filament/blob/v1.82.0/libs/filamat/src/MaterialBuilder.cpp#L556-L587) 配置目标和变体，运行时 [MaterialParser](https://github.com/google/filament/blob/v1.82.0/filament/src/MaterialParser.cpp#L306) 提供与 [Program](https://github.com/google/filament/blob/v1.82.0/filament/backend/include/backend/Program.h#L45-L70) 一致的描述符信息，最后由 [OpenGLProgram](https://github.com/google/filament/blob/v1.82.0/filament/backend/src/opengl/OpenGLProgram.cpp#L156-L264) 建立逻辑描述符到 GL 绑定点的映射。这条链完整覆盖离线数据怎样进入驱动。

本机 URP Sprite PassDescriptor（`URP/Editor/2D/ShaderGraph/Targets/UniversalSpriteLitSubTarget.cs#L116`）、Shader Graph 生成器（`ShaderGraph/Editor/Generation/Processors/Generator.cs#L707`） 与 SRP 裁剪回调（`Core/Editor/ShaderStripping/ShaderPreprocessor.cs#L107`） 能说明构建期行为，无法仅凭这些 C# 文件追溯原生编译和 GPU Program 管理。因此 Shader 主体跟随 Filament，保留 Nova 的编译工具。二维 Shader Pass 决定某次绘制的着色程序与固定状态，RenderGraph Pass 决定资源读写与画序。一个图通道可以绘制多种材质。

### 合并现有两条生产路径

当前 [内置 Shader 脚本](../../engine/runtime_2d/shaders/compile_shaders.py#L104) 和 [项目变体编译器](../../tools/shader_compiler/nova_shader/compiler.py#L127) 分别生产数据。两者统一使用同一个构建请求、反射模型和缓存身份。允许 bootstrap 仍嵌入最小产物，项目内容则按包加载，两个入口都消费同一个规范描述。

```text
内置 / 项目 Slang + 入口 + 宏 + 依赖摘要
            ↓
Slang → SPIR-V → 校验与反射
            ├── Vulkan   SPIR-V + 独立描述符
            ├── WebGL2   SPIRV-Cross → ESSL 300 + 组合采样器
            ├── GLES3    独立目标档的 ESSL 与能力校验
            └── Metal    离线 MSL → 目标库与入口索引
            ↓
NVSH 阶段载荷 + 程序组合与预热清单
            ↓
ShaderLibrary → 材质模板 → 绑定快照 → 图形管线 → 批次
```

| 层次 | 持久或运行时身份 | 哪些变化需要新对象 |
|---|---|---|
| Shader 模块 | 源和全部依赖摘要、编译器版本、宏、入口、阶段、目标、方向、布局 | 源码、选项、输入布局或目标变动 |
| Program | 同代 VS/FS 产物、链接选项、实际输入位置、资源映射和目标变体 | 纯固定混合变化可以复用 GL Program。只要有宏或绑定改变就重新判断 |
| PSO | Program、顶点布局、拓扑、光栅与深度模板、混合、附件格式、采样数等 | Alpha 与 Premul 按完整状态区分，Vulkan 保留完整管线创建 |
| 材质模板 | 允许的 Pass、参数布局、可用变体、默认状态 | 模板热更新先创建完整候选，设备就绪后发布 |
| 材质绑定快照 | 纹理视图、采样器、材质常量和完整代次 | 同值快照共享 materialBindingId。逐对象位置、颜色保留在实例或顶点，避免对象数决定批次数 |

将 [RenderCore 管线缓存](../../engine/rendering/core/pipeline_cache.cpp#L42)、[RHI 缓存](../../engine/rendering/rhi/binding/pipeline_cache.cpp#L38) 和 [设备键计算](../../engine/rendering/rhi/binding/pipeline.cpp#L308) 收敛为一种描述规范化逻辑、一个完整 PSO 查询入口。后端 Program 是可共享的设备对象，其生命周期由逻辑管线引用和 GPU 完成共同决定。128 位键用于加速定位，命中后比较完整描述，拒绝跨代对象。

### 文件与 ABI 迁移

- [NVSH v1](../../engine/rendering/shader/shader_artifact.hpp#L71) 已包含 per-stage UBO、组合采样器、布局摘要、目标方向等信息。Web、Android、Windows 继续使用该版本。iOS Metal 的目标库与入口索引采用[单独的 NVSH v2](0014-native-graphics.md)，禁止借用旧目标枚举。元数据借用包内存，长期持有者必须复制规范记录或持有包租约。
- 正式导出将 [pso_prewarm.json](../../tools/project_builder/nova_builder/pipeline.py#L1928) 升至 v2，加入显式的 VS/FS 配对、布局与映射摘要、目标方向、固定状态引用和加载层级。生成器、版本校验器、C++ 解析器和 Web 加载桥同批升级。旧 v1 保留模块回归，正式项目由源工程重导，未知版本拒载。
- 从 [FindMountedVariant](../../engine/rendering/shader/shader_runtime.hpp#L120) 定位阶段记录，与[预热清单中绑定同一载荷摘要的完整反射](../architecture/SHADER_PACKAGE.md)联合校验，再解析为中立的绑定描述。NVSH v1 单独不能还原全部成员偏移、步长与整数输入，禁止从名称和数量猜测。在 [RenderPipelineDesc](../../engine/rendering/rhi/binding/pipeline.hpp#L126) 尾部增加有版本的可选描述引用，创建设备对象时复制必要内容。此项改变 C++ 结构布局，要求全体消费者重编。RHI 不读取 NVSH，不接收材质实例类型。
- 当前 [Runtime2D](../../engine/runtime_2d/renderer_2d.cpp#L1065) 通过构建分支选择载荷，而 [GLES3](../../engine/platform/gles3/gles3_device.cpp#L550) 归入 WebGL2 能力族。根据设备声明的语言与表面目标选取载荷，区分 WebGL ESSL、原生 GLES 和 Vulkan。Android 不能仅凭原生编译条件就接收 SPIR-V。

### 制品与接口的兼容分界

| 边界 | 采用的表示 | 在何处拒绝 |
|---|---|---|
| 内部 C++ 管线描述 | `RenderPipelineDesc` 尾部增加可选的版本化中立描述引用。版本 1 包含结构长度、阶段可见性、逻辑绑定、图像与采样器组合、常量区间和映射摘要。创建调用返回前复制后续所需数据，缓存比较内容 | 有映射需求却缺描述、版本未知、长度不足、重复或越界绑定均在创建前拒绝。所有目标、代理和调用者同版重编，不能将旧结构交给新实现 |
| 设备与区域上传 | 保留 `IDevice` 虚表。通过已有缓冲到纹理拷贝描述目标子区，验证行距、像素大小、边界和对齐，WebGL2 路径使用 UNPACK 缓冲 | 预检拒绝越界或溢出。执行失败保留脏区，不向 CPU 同步回读再上传 |
| 阶段载荷与预热 | SPIR-V 与 ESSL 使用 NVSH v1，Metal 使用 NVSH v2。正式预热清单统一使用 v2，字段、排序及摘要规则见[包格式](../architecture/SHADER_PACKAGE.md)，打包责任见[导出 §5](../packaging.md)。旧清单仅供旧版回归 | 新宿主遇 v1 要求由源工程重导。版本、摘要、目标、方向或配对不匹配时拒绝挂载，保留先前有效库 |
| 对外 ABI | 不改变静态扩展 C ABI 与资源句柄宽度。命令缓冲不跨版本、进程或设备代次传输 | 不兼容的工具、包、运行时与模板整组拒绝，不复用持久化指针或驱动句柄 |

### 一张纹理、两个采样器

[离线映射](../../tools/shader_compiler/nova_shader/compiler.py#L166) 按图像与采样器组合编号。[现有 WebGL2 预检](../../engine/rendering/rhi/backends/webgl2/webgl2_commands.cpp#L1187)与[执行路径](../../engine/rendering/rhi/backends/webgl2/webgl2_commands.cpp#L1562) 都以两个列表的数量和位置配对。保留现有 [离线正例](../../tools/shader_compiler/verify.py#L74)，用下列资源映射作为跨层契约。

| 逻辑输入 | Vulkan | WebGL2 |
|---|---|---|
| Image(2,0) + Nearest(2,1) | 使用独立图像和采样器描述符 | 单元 0 绑定图像和 Nearest |
| Image(2,0) + Linear(2,2) | 复用同一图像，选另一采样器 | 单元 1 绑定同一图像和 Linear |

以 [SPIRV-Cross 的组合采样器](https://github.com/KhronosGroup/SPIRV-Cross#separate-image-samplers-hlslvulkan-for-backends-which-do-not-support-it) 为来源。程序级合并必须处理阶段共享 UBO、组合重复、名称与优化后活跃项、阶段和设备合计上限。预检与实际绑定读取同一张解析表。固定 uniform 和 UBO 绑定点在 Program 就绪时设置，Draw 只切实际资源和范围。仅删数量检查会留下错误配对。

### 变体与预热控制

按静态资产、动态脚本显式请求、内置组合和设备降档路径求保留并集。不能从单次运行轨迹推断全部可达组合。Unity Light2D 预分析（`URP/Editor/2D/Light2DPrefilteringAnalysis.cs#L193`） 也涉及运行时内容对槽位范围的影响。K 候选为 1、2、4、8，先扣除材质额外单元和真实采样器组合，再选已发布、已链接的合法档。仅有 8 槽程序时，不能把运行时绑定数量改为 4 来假装降级。

[当前预热逻辑](../../engine/rendering/shader/shader_runtime.cpp#L476) 取得模块，[内置索引命中](../../engine/runtime_2d/renderer_2d.cpp#L2467) 无法证明用户项目的完整 PSO 已用于首绘。分开记录模块、GL 链接或 Vulkan 管线创建、完整 PSO、实际首次绘制。bootstrap 随首屏，scene 随关卡启用，optional 用剩余预算。缺失与迟到分别统计。扩展存在时可用 [KHR_parallel_shader_compile](https://developer.mozilla.org/en-US/docs/Web/API/KHR_parallel_shader_compile) 查询完成状态，完成后仍检查链接成功。无扩展时在加载期分批处理，不承诺异步带来总耗时下降。

[现有四条内置管线](../../engine/runtime_2d/renderer_2d.cpp#L1157) 只有 Quad 和 Mesh 两对 VS/FS。若每对的目标、链接选项和映射一致，可设置“四个 PSO、两个 Program”为设计目标。五种混合模式扩展时，只有会改变代码的部分才产生额外 Shader 变体。Opaque、Alpha、Premul、Additive、Multiply 的 RGB、Alpha、颜色空间和预乘规则由统一材质表定义，特别要保留 RmlUi 预乘 RGBA8 路径。

## 07　RHI、后端与提交协议

### 一个公共命令契约

参考 [Filament CommandStream](https://github.com/google/filament/blob/v1.82.0/filament/backend/include/private/backend/CommandStream.h#L187-L218) 对同步查询、异步命令和带返回值创建的分类。Nova 维持 [IDevice](../../engine/rendering/rhi/device/device.hpp) 和现有字节流，对各操作统一声明负载大小、合法作用域、资源访问与执行函数。录制者独占编码器，设备线程拥有提交、缓存发布与退役。Web 单线程仍按录制、预检、执行分阶段。

[RecordBarriers](../../engine/rendering/rhi/commands/command_encoder.cpp#L1122) 当前追加独立表。新增引用屏障表区间的流内操作，记录准确的执行位置。审核表范围与目标身份后再执行。屏障不能在当前物理通道内表示时拆开通道。对最后一条错误命令，前面也不得向设备产生实际写入。合并重复解析时保留全流预检和失败定位。

| 关注点 | WebGL2 正式路径 | Android 原生路径 |
|---|---|---|
| 渲染目标 | 直接使用默认帧缓冲或受管 FBO，明确表面尺寸和方向 | GLES3 按自身表面能力处理，Vulkan 使用 Dynamic Rendering |
| 资源转换 | 依赖有序命令并拒绝非法反馈，必要时切换目标或显式复制 | Vulkan 在正确位置执行 Synchronization2，布局和可见性由 RHI 生成 |
| 编译与绑定 | 已链接 Program、固定映射、纹理和 UBO 状态缓存 | GLES3 使用对应 ESSL。Vulkan 使用 SPIR-V、独立描述符与完整管线 |
| 完成 | [glFenceSync 和跨帧 Poll](../../engine/rendering/rhi/backends/webgl2/webgl2_commands.cpp#L835)，超时让回事件循环，禁止同一任务内忙等 | [vkQueueSubmit2 和时间线轮询](../../engine/rendering/rhi/backends/vulkan/vulkan_device.cpp#L1853)，另管呈现与交换链有效性 |
| 特性缺失 | 明确选择已发布降档路径，必要能力缺失则报告上下文 | Null 只核验契约，原生运行结果与 Web 分开记录 |

Windows 按 [ADR-0026](../adr/0026-native-graphics.md) 映射到 Direct3D 12（DX12）命令编码、根签名、DXGI 交换链与围栏完成，使用离线生成的 DXIL 目标（NVSH v1）；iOS 映射到 Metal 命令编码、附件动作与完成回调，使用离线生成的目标库（NVSH v2）。两端按[原生设计](0014-native-graphics.md)单独记录格式、方向和能力。未注册目标禁止借用其他平台制品或静默回落到 Null。

### 屏障记录与预检

G02 在创建设备时提供配套的非虚预检入口，G08 和 G13 按 [RHI §7.3](../rhi.md) 在首笔实际写入前覆盖全帧所有段。`IDevice::Submit` 仍按段执行，不能用逐段提交时的检查代替整帧检查。G03 和 G04 同步 Null、WebGL2、Vulkan 及 Android GLES3 的命令解释器，按 [G02–G04 写集](../../specs/rendering-plan.md)同版切换。

沿用 [CommandRecordHeader](../../engine/rendering/rhi/commands/command_stream.hpp) 的 8 字节头和现有对齐规则。保留全部既有操作码，末尾追加屏障区间操作。载荷依次是两个无符号 32 位值 `first`、`count`，单位为表项。禁止零长度记录，空输入不发指令。屏障表与命令缓冲一并封存，录制失败同时撤回本条记录和表的新增项。

预检逐条检查标志、载荷长度、对齐、截断和操作码。先验证 `first ≤ 表长`，再验证 `count ≤ 表长 − first`。每条记录在其流内位置验证子资源、代次与前态，按追加顺序覆盖屏障表一次，拒绝重复消费或遗漏。禁止执行端再统一重放整张表。不能在物理通道内表达的转换由编译器提前切段。错误报告包含帧、段、逻辑通道、命令偏移和首个不合法资源。该协议只用于同一构建与设备代次内的已封存缓冲。

### 生命周期与失败

1. **准备。** CPU 输入须按实际使用期限持有。[Filament BufferDescriptor](https://github.com/google/filament/blob/v1.82.0/filament/backend/include/backend/BufferDescriptor.h#L34-L79) 区分上传源数据的释放。Nova 的录制数据要么拷贝，要么持有直到设备消费结束的所有权。不借用临时栈。
2. **声明候选写入。** [当前实际上传晚于图预检](../../engine/runtime_2d/renderer_2d.cpp#L2635)。图在编译前接收有序上传计划，读也精确到字节。新 4 KiB 缓冲只计划写前 48 B，随后读前 48 B 可预检，读前 96 B 必须拒绝。图中候选内容不得直接发布为设备当前有效范围。
3. **执行和提交。** 全帧预检后才向设备写入。每段提交成功发布本段令牌和末态，失败时保留成功前缀，撤回未执行候选。对驱动可能已经改写的范围标记无效，重新上传或清屏后才能再次读取。后段失败禁止展示半成品。需要可撤销呈现的多段帧使用离屏候选目标，完成后才复制至显示表面。直接输出只适用于能够满足失败可见性约束的路径。
4. **退役。** 逻辑句柄失效后，尚在 GPU 使用中的对象移入独立退役记录，持有不可被复用的后端对象身份及最后完成值。可增长槽表允许复用逻辑槽，禁止用新对象覆盖旧退役目标。共享 Sampler 和 Program 计数归零且 GPU 完成后才可真正释放。
5. **丢失与恢复。** 暂停相关输入与绘制，失效旧代句柄、帧槽、回读与缓存。保留已提交模拟和 CPU 资产。按设备、模块、管线、纹理视图与绑定、UI 和 VFX 的顺序重建。失败保留重试，完整首绘后放行输入。Web 无法承诺已经写入默认帧缓冲的结果可撤回。有此要求时必须使用受管输出路径。

### 数据传输与状态

- **CPU 字形页。** 稳定纹理局部更新，记录行距、像素对齐与脏区，失败保留脏标记。沿用 [RFC-0012](0012-p0-lean-playable-web-core.md) 先移除同步回读，本版使用既有区域拷贝路径，不增加虚接口。
- **GPU Buffer 到纹理。** WebGL2 用 PIXEL_UNPACK_BUFFER 与字节偏移，CPU 指针路径确保解绑 PBO，考虑行宽和起点。遵循 [WebGL2 规范](https://registry.khronos.org/webgl/specs/latest/2.0/)。上传不得通过读取 GPU 数据到 WASM 再写回。与异步截图的 PACK 路径分开。
- **缓存与失效。** VAO 由活跃属性、类型、步长、divisor、缓冲代次及偏移共同决定，动态偏移优先有界复用。UBO 缓存包含区间，纹理与采样器按单元核验。宿主 blit、上传、回读触及的状态须恢复或失效，设备换代全清。保留强制重绑诊断路径，减少热路径阻塞查询，见 [WebGL 最佳实践](https://developer.mozilla.org/en-US/docs/Web/API/WebGL_API/WebGL_best_practices)。
- **坐标与方向。** 按 [RHI §4.4](../rhi.md) 统一左上角、深度和正面约定。直接表面与 FBO 的目标方向进入变体身份。当前内置 flipV 与 [项目转译](../../tools/shader_compiler/nova_shader/cross.py#L119) 必须按入口核对，避免翻转两次。迁移时先保持现有输出，待非对称图案经过离屏再采样一致后移除重复修正。

## 08　现行方案冲突与实施顺序

### 先处理的三处冲突

| 原有方向 | 源码事实与最小反例 | 实施规则 |
|---|---|---|
| 移除没有消费者的完整依赖图 | [现有实现](../../engine/rendering/core/render_pipeline.cpp#L1309) 只在未命中时构图，[Test 21](../../engine/runtime_2d/tests/test_runtime_2d.cpp#L4304) 依赖同一附件同时采样时的拒绝逻辑 | 拆出必要冲突校验。新增的版本依赖必须实际服务剔除、合并或资源寿命，完整诊断边按需生成。保留原回归 |
| 设备自动更新状态后直接去掉 seedBuffer | 真实 WriteBuffer 在编译后的回调内执行。提前读取新资源会失效，整段声明又会放大范围 | 上传计划作为可验证的候选生产者。真实范围成功后发布，移除仅为通过校验的整块假写 |
| 同目标清屏与批绘制合并，宿主改为直接输出 | 当前 [宿主仍执行 blit](../../templates/web/runtime2d_host.js.tmpl#L1367)，截图、后处理与可撤销输出可能需要中间结果 | 逻辑 Pass 独立，编译器有条件合并。表面归属切换与宿主回退路径在同一批交付，禁止两个呈现者 |

### 迁移、切换与撤回

1. [实施分包 §2](../../specs/rendering-plan.md)给定跨层输入、负例、版本和唯一写者。建立实现基线时核对现有读写端及设备代理，按同一组契约迁移。既有 RFC-0012 回归、失败样本与 Gate A 仍适用。
2. 从设备、资产和离线程序开始，先读现格式并保留旧入口。验证新读端后再启用生产端，旧包要么按明确的旧规则读取，要么给出重导诊断。封包前核对版本、长度、区间、计数乘法、摘要、重复绑定和设备能力。拒载不能污染已挂载库。扩展 C ABI 和业务存档不在本次改动范围。
3. 图与批处理先覆盖普通帧，再接离屏和截图。禁合并、强制重绑和禁缓存用于同输入对照，均复用同一份有序列表和执行器。每次只切一处权威，旧入口委托新实现，禁止双端同时提交。接入恢复与宿主后核对首个可见输入、呈现次数、旧代拒绝和失败前缀。
4. 以工具、引擎、宿主、包和清单的同版组合作切换单位。记录前一可用制品及兼容范围。出错先停止新帧、排空或按丢失流程弃置旧代，再整组恢复。不可撤回的设备写仅允许重建，不能假定回滚 CPU 表就恢复了 GPU。覆盖所有消费者与负例后方可删旧生成链、宿主补丁和兼容包装。

### 选型依据与范围

维持现状可以减少本轮迁移，仍须解决首写声明、图与批处理争用通道、离线组合和执行端配对不一致。完整替换驱动可减少后端维护，前提是同一组调用方、错误、恢复与在途生命周期都可迁移，且旧实现能退出。推荐路线把成本放在 Nova 维护图编译器、各后端和包版本。对三条路线统一检查非法输入拒绝、重建、画序、首帧、稳态、包体、在途峰值、升级兼容和撤回。没有同输入实测时不宣布性能胜出。

本版采用单队列、固定画序、一个图结构计划缓存、逐帧保序编批。禁用跨帧 HUD 结构缓存，不实施多项图缓存、自动重排和原生子通道优化。测试负责人按[验收矩阵](../engineering/RENDERING_ACCEPTANCE.md)保管固定输入、环境、阈值、原始失败与对照。平台缺证保持未验证，历史成绩不移植。

## 09　实施结论与出处

**所有权按最终使用者划分。** 图执行器唯一控制物理通道。批处理器只生成有序绘制与精确使用区间。离线程序描述驱动运行时布局、绑定和预热。候选写入只能用于预检，成功提交后才能发布实际状态，GPU 完成后才能复用在途资源。实现交接按[分包表](../../specs/rendering-plan.md)，故障边界按[验收矩阵](../engineering/RENDERING_ACCEPTANCE.md)。

### 固定阅读入口

Unity 的定位基于 Editor **7000.0.0b1**（修订 `6a6fc7a3751b`）下的 BuiltInPackages。Core、URP、ShaderGraph 分别对应 `com.unity.render-pipelines.core`、`com.unity.render-pipelines.universal`、`com.unity.shadergraph`，均为 17.7.0。内置包旁的 `.sha1` 文件记录的 Core 摘要为 `8dce7d8e00c8e7eff41afec4715b81630dc8a21f`，URP 为 `aad83be4b94b15b821d8affc7a51b1eb778a9e32`。下列定位相对包或示例项目根目录。复核以同版本源码为准。

- **Unity 本机版本**　项目版本（`ProjectSettings/ProjectVersion.txt`）、锁文件（`Packages/packages-lock.json#L182`）、Core（`Core/package.json#L4`）、URP（`URP/package.json#L4`）、Shader Graph（`ShaderGraph/package.json#L4`）。均以本机 beta 包为准。重点对读 原生通道测试（`Core/Tests/Editor/NativePassCompilerRenderGraphTests.cs`）、图 Hash 测试（`Core/Tests/Editor/RenderGraph.ComputeGraphHash.cs`） 和 图调试（`Core/Runtime/RenderGraph/Debug/RenderGraph.DebugData.cs`）。
- **Filament**　[v1.82.0 版本](https://github.com/google/filament/releases/tag/v1.82.0)、[OpenGL 绑定](https://github.com/google/filament/blob/v1.82.0/filament/backend/src/opengl/OpenGLProgram.cpp#L156-L264)、[WebGL 围栏处理](https://github.com/google/filament/blob/v1.82.0/filament/backend/src/opengl/OpenGLDriver.cpp#L4169-L4209)、[Vulkan 程序创建](https://github.com/google/filament/blob/v1.82.0/filament/backend/src/vulkan/VulkanDriver.cpp#L987-L1027)。
- **PixiJS 算法对照**　[批次组织](https://github.com/pixijs/pixijs/blob/v8.10.2/src/rendering/batcher/shared/Batcher.ts#L434-L624)、[默认几何打包](https://github.com/pixijs/pixijs/blob/v8.10.2/src/rendering/batcher/shared/DefaultBatcher.ts#L74-L210)、[上传入口](https://github.com/pixijs/pixijs/blob/v8.10.2/src/rendering/batcher/shared/BatcherPipe.ts#L123-L137)。取 v8.10.2 的明确行为，不假设其 TypeScript 运行开销和 C++ 一致。
- **项目现状**　[架构](../architecture.md)、[RHI](../rhi.md)、[Renderer2D](../renderer-2d.md)、[RFC-0012](0012-p0-lean-playable-web-core.md)、[STL 边界](../adr/0012-stl-boundary.md)。

资料口径为 2026-12-17 的源码与包静态对读。文件行号仅作定位，工作区没有可核实的 Git 修订。本文不声称新的构建、实机或性能结果。
