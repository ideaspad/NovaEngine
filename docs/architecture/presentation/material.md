# 02 材质、实例参数与自定义 Shader

[RFC-0016](../../rfc/0016-presentation.md) · [Shader 包契约](../SHADER_PACKAGE.md) · [画序与遮罩](order-mask.md) · [分包表](../../../specs/presentation-work.md) · [验收 V02](../../engineering/PRESENTATION_ACCEPTANCE.md)

目标是让 Sprite、Spine、粒子、动态网格和 RmlUi 共享材质定义。按 Unity 7 Beta 的外部行为验证，Nova 原生实现。本文的统一 Shader 包、示例材质、调用语义和批处理算法均为**拟议设计**，不加载 Unity 材质文件、插件或 ShaderLab。

## 1. 从基线到运行入口

**实现基线 `7a737b2`**。[Runtime2D 装配](../../../engine/runtime_2d/renderer_shader_v2.inc#L57) 限制为 4 个阶段、2 个程序、固定内置管线及用途，检查单一内置包路径和 Direct 方向。[工程校验](../../../tools/project_builder/nova_builder/prewarm_v2.py#L1961) 对 `Runtime2D.quad.vertex` 和 `Runtime2D.mesh.vertex` 要求 VS 资源只有 viewport 块。这两处会拦下带曲线采样、参数纹理或离屏用途的声明，须同时改成按实际用途校验反射。

**切换决定**。按 [ADR-0030](../../adr/0030-pre-release-iteration.md)，每个目标与后端只生产、读取一个新世代的 Shader 包，内置和项目的图形与 Compute 共用一套身份、布局、阶段和用途索引。全量从源重编，重建工程目录、反射、预热清单、缓存和宿主内嵌副本。旧 NVSH v1/v2 在识别包头时拒绝，不保留第二个读端。枚举、属性位置、步长和槽位按本代用途明确声明，后续变更可整代重建。

| 责任 | 交接物与禁止跨越的边界 |
|---|---|
| P02 读端 | 与 P01 对齐目标选择和目录摘要。解析统一索引，按用途区分图形程序与计算内核，复算布局和程序摘要。提供最小图形、图形加计算、代次错误、错向阶段、写读步长不符等夹具 |
| P08 编译 | 以同一生成器重编全部内置与项目 Shader。离线生成目标载荷、反射、绑定映射、管线与用途，按 P02 夹具复验。P09 将字段表与资源依赖写入资产。P18 补齐 [Compute 管线、调度与同步](particle-compute.md)，计算用途也由同一读写链路验证 |
| P11 运行 | 消费已校验的程序、绑定、输入布局和有序绘制项。负责参数编码、页分配、动态槽、断批、上传范围。RHI 只接收通用布局和命令，不能解析项目字段或资产名 |
| P21、P23 集成 | 解释与静态脚本双桥共用参数语义。P23 接项目 Builder、整包注册与宿主选择。分别从源构建基础工程和含计算用途的工程，验证完整启动、旧制品混入拒绝、同代内容替换失败后继续绘制 |

## 2. 贯通示例：100 个角色共用闪白与溶解材质

### 2.1 工程输入

下例是 `nova.project.json` 中拟采用的项目 Pass。输入字段参照基线 [validate_shader_passes_config](../../../tools/project_builder/nova_builder/prewarm_v2.py#L2384) 的对象结构书写。`hero.slang` 是待建测试源，示例只覆盖声明校验。项目编译时文件、入口和反射必须真实存在。此处以 WebGL2 两种输出方向为例，直接目标和离屏目标均用 RGBA8Unorm。

```json
{
  "shaderPasses": [{
    "materialId": "hero.fx",
    "passId": "pma.inline",
    "vertex": ["hero.inline.v", "hero.slang", "vertexMain"],
    "fragment": ["hero.inline.f", "hero.slang", "fragmentMain"],
    "defines": [["HERO_INLINE", "1"]],
    "slotCounts": [1, 2],
    "orientations": ["Direct", "OffscreenFbo"],
    "usage": [["scene", "battle"]],
    "state": {
      "vertexLayout": {
        "buffers": [[0, 48, true], [1, 4, true]],
        "attributes": [[0,0,"Float32x4",0],[1,0,"Float32x2",16],[2,0,"Unorm8x4",24],
                       [3,0,"Uint32",28],[4,0,"Float32x4",32],[5,1,"Uint32",0]]
      },
      "primitive": ["TriangleList","None","CounterClockwise"],
      "depthStencil": ["Undefined",false,"Always",false],
      "colorTargets": [["RGBA8Unorm",15,true,["One","OneMinusSrcAlpha","Add"],["One","OneMinusSrcAlpha","Add"]]],
      "sampleCount": 1
    }
  }]
}
```

项目给出自定义 Slang 顶点和片元函数，工具只允许源根内闭包、已锁工具和批准的反射类型。管线按用途从以下布局取数。前两项可对照[现有绘制类型](../../../engine/rendering/renderer_2d/draw_types.hpp#L198)，三项均由本代编译器产生反射和布局摘要。

| 用途 | 主输入 | 附加属性与边界 |
|---|---|---|
| 动态网格、Spine | 20 B 逐顶点，位置、顶点色、UV | 按需追加逐顶点参数字或暗色 Unorm8x4。同一三角形的三个顶点必须使用同一页索引，必要时按材质边界复制共享顶点 |
| 普通 Quad | 48 B 逐实例，变换、尺寸、颜色、标志、UV | 示例用另一槽逐实例推进 4 B，避免与纹理槽、圆角和混合位重叠。未声明该属性的 Pass 仅绑定主输入 |
| [解析粒子](particle-analytic.md) | 20 B 局部几何逐顶点，64 B 出生记录逐实例 | 首个夹具位置 0–2 与 3–9 分属两槽。Custom1/2 需要逐粒子值时按变体声明额外 Float32x4、参数页或可解析表达式，禁止误用普通 Quad 的位置 5 |

同一顶点属性编号可在不同程序中拥有不同用途。工具逐程序核对活动属性与物理槽、步率、偏移、步长和整数解释。例中将 Quad 的 `[5,1,"Uint32",0]` 套到解析粒子程序，会与 64 B 实例中偏移 32 处的 Float32x4 冲突，必须在建管线前报错。

### 2.2 拟议资产和运行时字段

P09 将材质作为版本化私有载荷交付。例中身份为 `0000000000000042`，材质字段表版本 1，材质标识 `hero.fx`，Pass 为 `pma.inline`。头部保存模式版本、GUID、字段表摘要、依赖表摘要、Pass 引用、各表长度。表内字段按稳定 ID 唯一升序，每项含 ID、类型、频率、编码、目标槽与偏移、默认值、范围。持久引用仅存 GUID，构建时补入内容摘要。布局按字段表校验，禁止转储宿主结构体。所有大小和偏移用检查溢出的整数运算，未用填充清零。

| ID | 语义与默认值 | 写入位置 |
|---|---|---|
| 1 | `flashTint`，直通道 RGBA，默认白 | 固定块 16 B，四个 f32，偏移 0 |
| 2 | `noiseMask`，默认纹理 GUID `0000000000000043` | 固定纹理和采样器。纹理变化重建绑定 |
| 3 | `flash`，0 | 扩展字 bits 0–7 |
| 4 | `dissolve`，0 | bits 8–15 |
| 5 | `opacity`，1 | bits 16–23 |
| 6 | `style`，u32 取 0 或 1，0 使用原色，1 使用灰度 | bits 24–31 |

ID 3–5 接受 [0,1] 有限值，量化为 `floor(x × 255 + 0.5)`，反解除以 255。ID 6 的非法值直接拒绝。整数从 CPU 到 VS 均为 u32，跨阶段用 flat 整数传递，不得经 float 中转。离线布局检查同时拒绝相撞位段、超出声明位宽、错误颜色编码和不同布局共用同一 Pass。

### 2.3 覆盖与查询

[Unity 7 RSUV](https://docs.unity.com/en-us/engine/7000.0/manual/materials-and-shaders/shaders/renderer-shader-user-value/intro) 是逐渲染器的 32 位 Shader 数据。[SetPropertyBlock](https://docs.unity.com/en-us/engine/7000.0/script-reference/unityengine/renderer/setpropertyblock) 提供 Renderer 或材质索引上的覆盖块，二者解决的问题不同。前者限制传输宽度，后者规定覆盖优先级。Nova 不保证任意属性覆盖后还能合批。

1. 资源默认值只读。显式创建材质实例时取得独立默认值副本。按目标句柄、材质索引、字段 ID 和类型暂存设置、清除、整块替换或查询。共享资源不被脚本就地修改。查询区分默认、覆盖和本次已发布的有效值。
2. 先取默认或实例值。存在索引块时**只使用该块**，未指定字段回到底值。否则用 Renderer 块。传入清除动作撤销该层。调用时复制，禁止留存脚本数组。脚本可选直接传原始 32 位字的独立 Pass。原始字与同字的字段写入互斥，冲突拒绝整个候选。
3. 例中 Renderer 块设 `flash=0.5, opacity=0.5`，打包得到 `0x00800080`。索引 0 再覆盖 `dissolve=0.25` 后为 `0x00FF4000`，此时闪白归零、透明度归一。清除索引块恢复 `0x00800080`。清除两块恢复 `0x00FF0000`。同一帧修改另一个对象不影响这些值。
4. 按 [RFC-0016](../../rfc/0016-presentation.md) 的批量命令和发布点执行。越界索引、类型不符、非有限数、资源过期、容量不足或最后一项错误均不发布本次修改。对象池复用清除覆盖与 Tween 写者，旧回调按完整代次拒绝。

## 3. 反射、程序和变体闭包

以 [Shader 包](../SHADER_PACKAGE.md) 的规范序列化、依赖闭包和摘要计算为基础。新包头记录模式世代、构建身份、目标、后端、工具链摘要及各表范围。每条载荷带种类、长度和摘要。检查表计数及字节范围后，再按用途解析程序。阶段键、程序键和管线键均区分图形与计算，避免同名入口误配。

- **图形用途**指向一对 VS、FS 和绘制状态。**计算用途**指向单个 CS、工作组尺寸、共享内存需求、访问权限和状态页布局。两者都引用包内的阶段、布局和物理绑定记录。计算写端与绘制读端共享输出页时须逐字段核对类型、步长、偏移与可见范围，不能只比总字节数。
- **能力选择**。WebGL2 与 GLES3 基础档只生成图形用途，计算用途数为零。具备 Compute 的目标可以同时携带绘制备选与计算链路。必需用途缺失、跨目标引用、未声明存储写或布局不相容，均在发布前拒绝。设备能力不足按[效果依赖组](vfx.md)选择经验证的路径，不能靠切换包格式降级。

以下是示例图形用途的逐层校验。

- **VS**。输入位置 0–5 的类型依次为 f32×4、f32×2、f32×4、u32、f32×4、u32。新增行 `[5,"u32",1]` 对应附加流，位置 3 传实例标志。组 1 绑定 0 复用 32 B 的 viewport 常量，成员 `viewport` 和 `viewportY` 各 16 B。只有离屏 ESSL VS 修正 Y 方向，禁止纹理上传或采样再翻一次。
- **FS**。组 0 动态源图按槽 k 展开为绑定 0 到 k−1 的纹理和 k 到 2k−1 的采样器，逐槽反射成对。组 2 绑定 0、1、2 分别为固定块、遮罩图、遮罩采样器。示例用 uniform 表示只读常量块，记录为 `[2,0,"uniform",16,[["flashTint","f32",4,1,0,16,1,0,0,false]]]`。组 2 绑定 1 与 2 的采样组合只占一个图像单元。本代首档以 [4 个自定义纹理与 256 B 常量上限](../../../engine/rendering/renderer_2d/material_slots2d.hpp) 计入预算，0 号材质槽留给默认材质，扩展页另计设备额度。
- **配对**。逐组和绑定核对类型、块大小、成员偏移与步长。合并后每项可见性取实际使用阶段的并集。ESSL 重新分配组合单元并查询链接后实际活动项。k=2 时两个动态图像单元后接一个固定遮罩单元。跨阶段 varying 不匹配、活动类型变化、固定块反射成 12 B 或同名别名指向两个逻辑点均拒绝。固定块不允许因编译优化被整体移除。
- **目标**。统一包世代，按目标选择载荷。WebGL2 与 GLES3 分别生成 ESSL 300。Android Vulkan 用 SPIR-V 1.3，遵守 [1.1 最低档](../../adr/0028-android-vulkan11.md)。Windows D3D12 用 DXIL，按组映射寄存器空间。iOS Metal 使用设备库和分阶段映射。跨档禁止复用包。每档验证顶点缓冲数、顶点属性数、组数、各阶段纹理与合计额度、整数属性、附件与混合支持。

| 身份 | 键中必须反映的差异 | 例中数量 |
|---|---|---|
| 阶段 variantKey | 包世代、用途类型、阶段、目标及后端、方向、入口、完整请求及布局摘要。请求含源与依赖摘要、宏、工具和有效选项 | Direct 与 OffscreenFbo 两个 VS，FS 固定 Direct，由工具追加 `NOVA_TEXTURE_SLOTS` 生成两个 FS |
| 程序 programKey | 两阶段键、真实载荷和反射摘要、输入、合并材质布局、绑定映射摘要和链接选项 | 两方向 × 两槽档 = 4 |
| 管线 pipelineKey | 程序、顶点布局、图元状态、深度模板、颜色附件及混合、采样数 | PMA 共 4 条。另声明仅改固定混合的 Screen Pass 且共享两阶段请求时，共 8 条，仍只有 4 个程序 |
| 用途 uses | 来源、材质、Pass、场景、预热层级、k 和管线键 | 原例单场景共 4 行，例如 `["project","hero.fx","pma.inline","battle","scene",2,pipelineKey]` 对应两个方向 |
| 设备与绑定 | PSO 按设备代次与完整描述校核。材质按包租约、布局、固定纹理视图及代次、采样器、常量字节核对结构相等 | 100 个仅 ID 3–6 不同的对象共享固定绑定。哈希碰撞时逐字段比较 |

上表只计示例工程增量。只对改变资源或代码的功能生成静态变体，颜色、时间、曲线进度不能取宏值。由项目显式声明动态分支和兼容备选，按 bootstrap、scene、optional 汇总闭包、去重并报告各阶段数、冷启动字节和实际链接次数。没有列入用途的变体不打包。超预算时回报触发组合及引用来源，不能静默删档或运行时临时编译。缺少合法变体、旧表混入或同键异载荷按 Shader 包错误分类拒绝。

## 4. 参数页与有序编批

### 4.1 容量和通道

上述 `pma.inline` 通过逐实例附加属性传 4 B。高精度或多参数另声明 `pma.page`，VS 位置 5 改为无符号页内行号，换独立 shaderId 与反射。FS 组 3 绑定 0、1 为参数纹理和最近邻采样器，每个实例占连续定长记录。示例页宽 2、高 128、RGBA32F，每行 32 B，左侧 texel 装闪白、溶解、透明度、样式，右侧装 Custom1。按整数坐标读 mip 0，禁止过滤、sRGB 转换及跨页取值。需要 Custom2 时改用单独的三列布局。浮点纹理支持须实测，读取不要求其可作为颜色附件。

每页按设备代次、在途帧槽、布局、页号与代次标识。所有视口录制读者结束且设备完成后才复用。参数页不可用时只选已声明且通过容差的附加浮点流或固定常量分批变体。缺失则返回能力不足。离散档位不能静默将高精度效果改为 8 位。WebGL2 不依赖存储缓冲。Native 存储表作为 P18 后续可选布局。

### 4.2 准备算法

P11 在既定透明画序上扫描，页内参数值不参加材质等价判断。先扣原有采样、固定遮罩与参数页占用，再从已发布且能链接的 k=8、4、2、1 中选择最大可行档。无动态槽轴的 Pass 只允许 k=0。下列操作是拟议伪码，所有暂存使用预分配帧槽。

```text
for item in orderedItems:
    validate(item.lease, item.epoch, item.layout, item.clip, item.sampledRanges)
    variant = resolveDeclaredVariant(item, deviceLimits)
    row = reserveRecordIfPaged(item.layout, item.recordBytes)
    key = fixedKey(item, variant, row.pageIdentity)
    if current.hasItems and (key != current.key or noSourceSlot(item) or geometryFull(item)):
        closeBatchAndRecordReason()
    slot = lookupOrInsertSourceWithinK(item.sourceView, item.sampler)
    appendToFramePlan(item, slot, inlineWordOrRowIndex(item, row))
closeNonemptyBatch()
validateAllRangesAndRecordCapacity()
publishPlanOnlyOnSuccess()
```

`fixedKey` 在 [BatchKey](../../../engine/rendering/renderer_2d/draw_types.hpp#L860) 基础上比较逻辑通道、附件、布局、画序隔离段、材质固定绑定、模板与裁剪、参数页和采样约定。动态源图相同视图与采样器复用原槽。同一视图搭配不同采样器时拆批。几何或页已满时先确认单项能放入新空页，否则整帧预检失败。页预留只是候选游标，任何失败回滚页、批和上传表，不修改旧帧。上传的半开字节区间必须覆盖实际读取，RenderCore 同时校验离屏目标读写依赖。

**手算向量**。假设 100 个对象共用一张源图与遮罩，其他状态相同，实例缓冲足够，页高 128，FS 可用 4 个采样单元。扣遮罩和参数页各 1，k 取 2。实例 0、49、99 的参数偏移分别是 0、1568、3168。有效上传为 `100×48 + 100×4 + 100×32 = 8400 B`，不计纹理行对齐及固定常量。页容量 4096 B，最后一行实际读到偏移 3200。inline 版本只需 5200 B。仅对象 49 替换固定遮罩得到区间 [0,49)、[49,50)、[50,100)，恢复后重回一批。页高改为 64 且未替换遮罩，分成 64、36 两批。将最后索引改为 100，即使未越过页容量也因读取未写行而拒绝且零上传。

## 5. 着色顺序与混合参考像素

所有运算在声明的同一颜色编码内执行，输入纹理显式标记直通道或预乘。例中使用无 sRGB 转换的 RGBA8Unorm。用未预乘 RGB `C` 和覆盖率 `a` 描述源。预乘资产要做非线性色变时，在 Alpha 大于零时还原 RGB，零时取零，不能对已预乘值再次乘原 Alpha。RmlUi 顶点已预乘，父透明度只应用一次且同时缩放 RGB 和 Alpha。采样使用子图的边界与扩边信息。

1. **局部采样**。以子图 UV 作滚动、旋转、极坐标和局部噪声偏移，按重复或钳制规则映射回图集安全范围。描边取各邻点 Alpha 最大值减中心 Alpha 的正部，几何边界同步外扩。禁止跨图集子图采样，禁止读取当前正在写入的附件。
2. **颜色**。单色用 `C×light`。双色在归一化的直通道约定下取 `C×light+(1−C)×dark`，适配器负责把官方骨架输入转换到该约定。样式 1 将 RGB 替换成三通道相同的 `dot(rgb,(0.2126,0.7152,0.0722))`，冰冻可再乘冷色。闪白以 `flash` 在处理后颜色与 `flashTint.rgb` 间插值，强度另乘 `flashTint.a`。渐变映射读取颜色表，保留原覆盖率。
3. **透明度**。遮罩值记为 n，溶解阈值记为 d。d=0 全留，d=1 全弃，其余取 `smoothstep(d−w,d+w,n)`，w 为已声明正数。径向填充和边缘渐隐分别产生 [0,1] 的覆盖系数。各系数与纹理 Alpha、顶点透明度、实例 opacity、祖先透明度相乘得到最终 a。按目标混合预设选择输出直通道 `C` 或预乘 `P=C×a`。

D、b 为目标已存 RGB 和 Alpha。按下表生成材质、绘制和管线的混合描述，逐项核对 RGB 和 Alpha 因子。基线 [BlendPresetSpec](../../../engine/rendering/shader/material_binding.cpp#L14) 已有五项，Screen 需要在材质与绘制层增加显式预设，复用 [OneMinusSrcColor](../../../engine/rendering/rhi/binding/pipeline.hpp#L87)。不同层之间按语义映射。结果按目标格式截断。

| 模式 | Shader 输出 | 混合后 RGB | 混合后 Alpha |
|---|---|---|---|
| Opaque | (C,a) | C | a |
| Alpha | (C,a) | C×a + D×(1−a) | a + b×(1−a) |
| Premul | (P,a) | P + D×(1−a) | a + b×(1−a) |
| 直通道 Additive | (C,a) | C×a + D | a+b |
| Spine PMA 加法 | (P,0)，沿用 PremultipliedAlpha | P + D | b |
| Multiply | (P,a) | P×D + D×(1−a) | a + b×(1−a) |
| Screen | (P,a)，RGB 因子 One、OneMinusSrcColor | P + D×(1−P) | a + b×(1−a) |

Spine PMA 加法在所有透明度调制后才将输出 Alpha 置零，保留已乘覆盖率的 RGB。若与 Normal 共用同一程序、混合和绑定，模式位随几何数据传递，才允许连续合批。不能在 Alpha 清零后执行反预乘或透明像素剔除。取单通道 C=0.8、a=0.5、D=0.25、b=0.4，P=0.4。Premul 得 (0.525,0.7)，直通道 Additive 得 (0.65,0.9)，PMA 加法得 (0.65,0.4)，Multiply 得 (0.225,0.7)，Screen 得 (0.55,0.7)。读回按实际纹理量化和 P00 容差核验。父透明度归零时后三种预乘表现均须保持背景。

## 6. 恢复、回退和交付

- **同代热替换**。先验证包世代、目标和后端完全匹配，跨代必须整套重建。候选按 [绑定快照和包租约](../../../engine/rendering/shader/material_binding.hpp) 检查包身份、依赖、固定块字节和设备代次。同 ID 同类型且范围合法的覆盖可迁移，新增字段取默认值，必需字段丢失、属性编码不兼容、资源缺失或预热失败就保留当前已发布组。布局变化必须重新生成整组程序、绑定和参数页。原子切换后前一份快照的读者释放且 GPU 完成再退役。
- **设备恢复**。拒绝旧 epoch 的页号、PSO 和绑定句柄。按资产和已提交覆盖重建。对照恢复前后的同一组图像，复测一次更新、清除、再绘制和销毁。若升级撤回，成组恢复工具、宿主、Player、资产及 Shader 包。
- **V02 复核**。同一声明由 P08 重复构建，P02 独立复算，P11 交付上面逐项批次与有效字节，P23–P25 分后端核对真实场景的初始、替换、恢复三帧，连续批数为 1、3、1。采集对象 0、49、99 的像素、覆盖块、材质实例数和断批原因。注入末项非法字段、反射偏移错位、缺失槽档、参数页越界、热更失败及设备重建，记录首错与下一次有效操作。与 Unity 7 比较可观察材质行为，页布局和批数按 Nova 方案独立验收，不要求 Unity 产生相同批数。
