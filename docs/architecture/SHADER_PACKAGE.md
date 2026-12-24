# Shader 制品与预热清单

[打包 §5](../packaging.md) · [RHI §5、§10](../rhi.md) · [原生格式](../rfc/0014-native-graphics.md) · [G06、G07、G12、G13、G15](../../specs/rendering-plan.md) · [验收 §2.4](../engineering/RENDERING_ACCEPTANCE.md)

**下一代设计。** 按 [ADR-0030](../adr/0030-pre-release-iteration.md)，每个目标档从源生成同一种容器格式，编译器、打包器、读端、运行时、宿主与测试代理同代重编。容器内统一登记构建身份、目标、后端、阶段载荷、反射、管线、用途与预热索引。目标仍各自使用 ESSL、SPIR-V、DXIL 或 Metal 库。纯模拟壳不消费图形制品。

- 图形用途引用配对的顶点与片元阶段。可选 Compute 用途引用计算入口、工作组尺寸、存储访问及布局，和绘制用途核对同一输出布局摘要。共享目录、校验器和加载入口，不另建计算包。WebGL2 与 GLES3 基础档可无计算用途。强制要求的用途未满足时拒绝该计划。
- 导出和装载先核对本代格式、目标及摘要，再校验用途引用和布局。跨代输入直接拒绝，从工程源重新构建，无需双读、格式转换或固定历史编号。设备恢复仍用同代已核验制品重建，不能复用失效句柄。

**现行基线。** 下列各节记录 G/N 的清单 v2 字段与核验样本。可查 [Python 写端](../../tools/project_builder/nova_builder/prewarm_v2.py)、[运行时挂载](../../engine/runtime_2d/renderer_shader_v2.inc)和 [NVSH 版本定义](../../engine/rendering/shader/shader_artifact.hpp)。NVSH v1、v2 对应不同目标，表中版本与清单版本分开。下文的编号、枚举、摘要样本只对该基线有效。上述下一代容器仍待实施。

## 1. 文件与身份

G12 在已有 `build-manifest.json` v1 的 `artifacts` 中登记每个文件的包根相对 `path`、原始 `sizeBytes`、`sha256`、`rootSource` 与已有分类字段，以下文件归 `derived`。宿主从实际平台和已选设备得到唯一二元组。读取 `shaders/<target>/<backendType>/pso_prewarm.json`，及同目录下清单列出的 `*.nvsh`。Android 两档分别读取，禁止扫目录选第一项。路径区分大小写，使用单个正斜线分隔，拒绝绝对路径、空段、点段、反斜线、冒号、百分号和越过包根的链接。每个文件恰有一个外层记录。嵌入的启动副本须与登记的对应字节一致，不能免除登记和校验。

| target | backendType | nvshVersion | NVSH 后端与载荷 |
|---|---|---:|---|
| web | WebGL2 | 1 | WebGL2、GlslEs300 |
| android | GLES3 | 1 | WebGL2、GlslEs300，沿用 v1 的 ESSL 族编码 |
| android | Vulkan | 1 | Vulkan、Spirv13 |
| windows | D3D12 | 1 | D3D12（`4`）、Dxil（`3`，SM 6.0+ 已签校验 DXIL），按 [RFC-0014 §2.1、§6](../rfc/0014-native-graphics.md) |
| ios | Metal | 2 | Metal、设备库，按 [RFC-0014 §6](../rfc/0014-native-graphics.md) |

二元组同时进入阶段键。即使载荷格式相同，跨档替换也须拒载。v1 的布局、枚举、表长、内部校验与阶段查找遵守 [NVSH 头](../../engine/rendering/shader/shader_artifact.hpp)和[序列化器](../../engine/rendering/shader/shader_artifact.cpp)（N00 为 `windows/D3D12` 增补 `ShaderPayloadFormat::Dxil = 3` 与 `DXBC` 头 `0x43425844` / 4 字节对齐校验），整包和条目后端均用表中值（`2`/`3`/`4`），不写 Auto。G06 交付下文的阶段记录和对应二进制，G12 写包前按同一键核对。G07 解析并交给 G13 持有，宿主传已校验的只读字节与租约，禁止在 JS、平台层或 RHI 重配阶段。

**编码。** 下文花括号内为对象的全部字段，方括号内逗号分隔的多项为定长元组，`T[]` 为数组。字段必填，拒绝重名、未知字段、缺字段、隐式转换及未明确允许的空值。整数均为十进制无符号 32 位，布尔只用 JSON true/false。名称与路径为非空 UTF-8 字符串，拒绝控制字符与孤立代理项，不折叠大小写或 Unicode。枚举用所列字面值。所有键和摘要均为由 64 个小写十六进制字符组成的**字符串**，对应 32 字节且不全为零，禁止经浮点或短 ID 中转。

- `C(x)` 沿用 [canonical_json_bytes](../../tools/project_builder/nova_builder/manifest.py) 的紧凑 JSON。对象键按 Unicode 码点升序，数组依本文顺序，整数无前导零。字符串按 JSON 转义双引号和反斜线，U+007F 及以上按小写十六进制 UTF-16 码元逐个写成 `\uXXXX`，斜线不转义。无 BOM、空白或尾换行。清单文件写 `C(root)`，读端拒绝非规范字节。
- `H(x)` 是 `C(x)` 的 SHA-256 十六进制串。文件、源、工具及载荷的 SHA-256 均直接取原始字节。字符串排序按 UTF-8 无符号字节，整数字段按数值，多字段按列依次比较。所有按键排列的表须严格升序。先校验类型、范围和重复，再计算摘要。
- 根对象为 `{schemaVersion,target,backendType,buildId,diskCacheHeader,stages,programs,pipelines,uses,tiers,builtinPipelines,requiredVariants,totalVariants}`。`schemaVersion=2`。`buildId` 逐字匹配外层 C23-01 标识（1 至 63 个 UTF-8 字节），由打包输入、目标与工具锁先行决定，绝不反向包含本清单的文件摘要。
- `diskCacheHeader` 为 `{backendType,buildId,engineCacheVersion,gpuVendorId,deviceId,driverVersion}`。前两项同根，v2 首版缓存格式 `engineCacheVersion=1`，发布包后三项均为 null。仅本地派生缓存写入实机前两项整数 ID 及驱动版本字符串。身份不可得时禁用跨会话复用。读取本地缓存时还须匹配目标二元组和本清单文件摘要。身份不合或缓存损坏仅丢弃派生物。
- 每档清单原始长度上限 4 MiB。`stages`、`programs`、`pipelines` 各自去重后上限 4096 项，按各自主键排序。`totalVariants` 是 `stages` 长度。用途和层级引用不重复计入这些上限。所有计数、区间、分配与累计字节先查溢出，NVSH 自身上限独立适用。

### 1.1 G12 从工程源数据生成请求

G12 使用工程源、材质和使用场景构造明确的编译请求。仅凭 `shaderVariants` 和 `requiredShaderVariants` 中的键、编译标记和摘要无法还原程序。基线导出拒绝非空旧表并以 `shader_schema` 定位字段。缺少源或配对信息时停止导出，禁止按阶段顺序、文件名、列表下标或 `compiled=true` 拼装。

`nova.project.json` 根下新增可选 `shaderPasses` 数组。一行表示一个已明确配对的材质 Pass 及一种固定状态，平台由导出目标提供。使用无自定义材质的项目可省略或留空。配置文件允许排版空白，生成的清单必须使用 §1 的规范编码。每项只含以下必填字段。

| 输入 | 规则与唯一写者 |
|---|---|
| `materialId`、`passId` | 项目内非空、大小写敏感的稳定字符串，二元组唯一。`Runtime2D.` 前缀保留给引擎。不同固定状态使用不同 Pass 标识 |
| `vertex`、`fragment` | 各为 `[shaderId,相对源路径,源入口]`。项目根为输入根，路径按 §1 校验，G06 解析依赖闭包和源摘要。禁止引用构建输出。按字段角色确定阶段 |
| `defines`、`slotCounts` | 公共宏按 §2 规则。槽数为非空升序唯一数组，取 `[0]` 或 1、2、4、8 的非空子集。非零 k 由 G06 给 FS 加入 `NOVA_TEXTURE_SLOTS` 的十进制字符串，项目不得自设该宏。声明的每档都要有匹配反射与真实程序 |
| `orientations`、`usage` | 前者是目标 VS 方向的非空无重复数组，值见 §2。后者为非空 `[tier,sceneId]` 元组数组，见 §5。显式列出脚本动态使用及可选降档需求。静态场景引用由 G12 追加相应 scene 用途，找不到对应声明必须报 `shader_coverage` |
| `state` | 仅含 §4 的 `vertexLayout`、`primitive`、`depthStencil`、`colorTargets`、`sampleCount`。由 G12 原样提交固定状态，由 G07 对照真实反射和附件校验。项目不得自行填写派生键或设备句柄 |

**工程片段示例**　源文件为示例工程相对路径，要求 VS 使用下列 48 B 实例布局，FS 无批次槽轴。只展示顶层新增字段，不依赖仓内游戏样例。

```json
{
  "shaderPasses": [{
    "materialId": "fx.tint",
    "passId": "alpha",
    "vertex": ["tint.v", "shaders/tint.slang", "vertexMain"],
    "fragment": ["tint.f", "shaders/tint.slang", "fragmentMain"],
    "defines": [],
    "slotCounts": [0],
    "orientations": ["Direct", "OffscreenFbo"],
    "usage": [["scene", "battle"]],
    "state": {
      "vertexLayout": {
        "buffers": [[0,48,true]],
        "attributes": [[0,0,"Float32x4",0],[1,0,"Float32x2",16],[2,0,"Unorm8x4",24],[3,0,"Uint32",28],[4,0,"Float32x4",32]]
      },
      "primitive": ["TriangleList","None","CounterClockwise"],
      "depthStencil": ["Undefined",false,"Always",false],
      "colorTargets": [["RGBA8Unorm",15,true,["SrcAlpha","OneMinusSrcAlpha","Add"],["One","OneMinusSrcAlpha","Add"]]],
      "sampleCount": 1
    }
  }]
}
```

**交接向量**　对 web/WebGL2 的上述输入，G12 只展开每行明确声明的方向 × 槽数 × 用途。G06 返回两个方向的 VS、一个共享 Direct FS，G07 按 §4 配成两条程序和两条管线。仅计算这一条项目声明、无其他静态引用时，G12 生成两条 `["project","fx.tint","alpha","battle","scene",0,pipelineKey]`，区别为末项。先按 §5 合并完全相同的用途，再生成索引。同源的两个阶段仍按角色分别编译。删除片元入口必须在导出时拒绝。不能用内置材质补齐缺失的项目用途。

**内置输入归属**　G13 从[现有四个入口](../../engine/runtime_2d/shaders/compile_shaders.py)和[默认管线表](../../engine/rendering/shader/warmup_manifest.hpp)迁入一份内置声明，字段同上，由 G06 读入同一编译链。输入根为 `engine/runtime_2d/shaders/`。QuadAlpha、QuadPremul 成对引用 `quad2d_inst.slang`，MeshAlpha、MeshPremul 成对引用 `mesh2d_vert.slang`。各自取 `vertexMain` 和 `fragmentMain`，材质名沿用表内完整名，passId 为 `main`，source 为 `builtin`，用途为 bootstrap。Quad 使用实例布局，Mesh 使用 20 B 顶点布局，按 [RHI 绑定契约](../rhi.md)校验。按目标注册实际可用的槽数、方向和附件，禁止由四个历史名称推导未编译的变体。其余混合、模糊和最终合成所需组合也由 G13 显式登记。G06 先用同格式独立样本交接，G13 接真实内置声明后复核。G12 不得再维护一份手写的运行时布局或声明。

## 2. 阶段记录

`stages` 每项为 `{variantKey,stage,entryPoint,outputOrientation,bundlePath,nvshVersion,payloadSha256,layoutSha256,reflectionSha256,request,reflection}`。阶段为 `vertex` 或 `fragment`。`entryPoint` 为目标入口，ESSL 固定 `main`。`bundlePath` 为 §1 的包根相对路径。按该包内唯一 `variantKey` 找到阶段，逐项核对后端、阶段、入口、方向、版本、三个摘要及真实载荷。Metal 按所引库原始字节算 `payloadSha256`，其他目标按单条载荷算。v1 使用已编译条目，`shaderId` 从请求取得，`variantHash64` 沿用序列化器内部算法，不能用于跨包查找。

`request` 为 `{shaderId,source,sourceEntry,dependencies,defines,tools,options}`，按冻结输入构造，禁止含本次输出路径或时间戳。

| 字段 | G06 生成规则 |
|---|---|
| shaderId、sourceEntry | 稳定逻辑名、源入口字符串 |
| source、dependencies | 主源为 `[路径,摘要]`。其余传递依赖是同形元组数组，去掉主源，按路径唯一升序。路径相对冻结输入根，遵守 §1 路径约束 |
| defines | `[宏名,值字符串]` 数组，允许值为空字符串。按宏名升序，同名同值合一，异值拒绝。影响编译的槽数宏须在此可见 |
| tools | 参与该阶段生成的 `[工具名,版本字符串,工具文件摘要]` 数组，按工具名唯一升序，含生成器及实际编译、校验、转译工具 |
| options | 按实际执行次序的 `[工具名,参数字符串数组]` 数组，工具名须来自 tools。记录影响输出的有效选项，保留参数顺序，含优化、矩阵主序及目标档。输入、输出文件位置由前述字段和工具链锁解析，不写临时绝对路径 |

`outputOrientation` 取 `Direct` 或 `OffscreenFbo`，表示 VS 所用目标。FS 固定 `Direct`，可跨两种方向复用。ESSL VS 的 `fixupClipspace=true`，仅离屏 VS 的 `flipVertY=true`。其余阶段和目标两标志均为 false。方向修正归属见 [RHI §5](../rhi.md)。

按下列数组的确切次序计算，字符串为字面量，其他符号取当前记录或根字段的值。阶段输入键不含包位置和设备身份。同一阶段键出现不同载荷或反射时终止导出，保留冲突产物。

```text
layoutSha256     = H(reflection.layout)
reflectionSha256 = H(reflection)
variantKey       = H(["stage",2,target,backendType,nvshVersion,stage,entryPoint,outputOrientation,request,layoutSha256])
```

## 3. 反射与映射

NVSH v1 的 [ShaderVariantArtifact](../../engine/rendering/shader/shader_artifact.hpp) 只提供部分映射、计数和摘要。G06 将完整 `reflection` 内联在阶段记录中，G07 复算并与 NVSH 一起核对。不得从绑定名、散列或成员排列猜布局。反射对象为 `{layout,blocks,pairs,metalBindings}`，其中 `layout` 为 `{inputs,resources}`。

| 字段 | 每项的文件表示与校验 |
|---|---|
| inputs | VS 输入 `[location,scalar,components]`，按 location 唯一升序，范围 0–15。scalar 取 f32 或 u32，components 为 1–4。FS 为空数组。阶段之间的 varying 接口在离线配对时由 G06 校验，保留链接日志 |
| resources | `[group,binding,kind,byteSize,members]`，按前两列唯一升序。组号 0–3，绑定号 0–15。kind 为 buffer、texture 或 sampler，对应 UBO、二维浮点采样图像、独立普通采样器。后两类大小为 0 且成员为空数组。二维基线只接收已降为独立槽的描述符，未展开资源数组或未支持的资源种类拒绝 |
| members | UBO 按偏移升序的 `[name,scalar,rows,columns,offset,size,count,arrayStride,matrixStride,rowMajor]`。scalar 为 f32、i32 或 u32，行列各 1–4，向量为单列，count 至少 1。非数组 count 为 1、数组步长 0。非矩阵的矩阵步长为 0，rowMajor 为 false。偏移、大小及步长按字节，含填充的实际范围不得重叠或越过块大小。嵌套结构展开为以点连接的成员名和块内绝对偏移，多维数组在离线端展开至一维。拒绝重名、步长不足、大小不足或不确定长度 |
| blocks | 每个 UBO 的 `[group,binding,name,mayOptimize]`，前两列排序。ESSL 取目标块名，其他目标取反射资源名。mayOptimize 为布尔，仅离线确认允许未激活时为 true |
| pairs | 每个实际采样组合的 `[imageGroup,imageBinding,samplerGroup,samplerBinding,name,mayOptimize]`，前四列唯一升序，双方必须解析到正确资源。ESSL 使用转译后的组合 uniform 名，其他目标 name 取空字符串，mayOptimize 为 false |
| metalBindings | 仅 Metal 为每个资源提供 `[group,binding,element,kind,index]`，按前三列唯一升序，element 为 0，kind 与资源一致，index 遵守 [RFC-0014 §6](../rfc/0014-native-graphics.md)。其他后端为空数组 |

v1 的 `vertexAttributeCount`、`uniformBlockCount`、`samplerSlotCount` 分别等于该阶段的 inputs、blocks、pairs 长度。ESSL 的 NVSH 两张映射表使用上述阶段顺序，块和组合各从 0 连续编号，名称与逻辑点逐项相同。Android Vulkan 与 Windows D3D12 的 NVSH v1 均不写 ESSL 映射表；D3D12 在运行时依据 `materialLayout` 按 canonical 规则确定性映射 `(group, binding)` 至 HLSL 寄存器空间（`b<binding>, space<group>` 为 CBV，`t<binding>, space<group>` 为 SRV，`s<binding>, space<group>` 为 Sampler），`metalBindings` 为空数组。离线端先按阶段去除完全相同的组合，逻辑点相同而定义不同则失败。

**程序合并顺序。** 先 VS 再 FS，阶段位分别为 1、2。相同组和绑定的资源须完整相等，合并可见性用按位或。`materialLayout` 是按逻辑点排序的合并资源数组，每项在 resources 元组尾追加可见性整数。它包含全局及材质参数的布局，不含任一实例值。

1. `mapping` 对象固定为 `{blocks,pairs,metalBindings}`。跨阶段按上述逻辑点合并 blocks、按四个逻辑号合并 pairs，分别重新升序编号。结果为 `[group,binding,point,aliases]` 和 `[imageGroup,imageBinding,samplerGroup,samplerBinding,unit,aliases]`，point、unit 各从 0 连续分配。禁止直接沿用阶段局部编号。每条 aliases 为按阶段位升序的 `[stageBit,name,mayOptimize]` 数组，不丢失任一阶段。Metal 表逐项在元组头加 stageBit，先 VS 后 FS。非 ESSL 后端的逻辑序号仅用于比对，实际绑定依赖原生槽位。
2. ESSL 同类同名必须指向同一逻辑项。不同别名均须查活动表，同名只设一次。只有该名的所有声明都允许优化时才许可缺失。链接后检查真实类型、块大小、成员布局与各阶段及合计上限。预检和执行共用结果。链接重建时重新查询，禁止复用旧活动位置。
3. G12 生成及 G07 读取时独立从反射推导以上结果，要求完整结构及摘要均一致。RHI 接收的版本化中立描述以合并结果为来源，见 [RHI §5.4](../rhi.md)。

## 4. 程序和管线

`programs` 每项为 `{programKey,vs,fs,inputs,materialLayout,mapping,mappingSha256,linkOptions}`。`vs`、`fs` 分别为对应阶段的 variantKey，同属本档。`inputs` 须等于 VS 的反射输入。`linkOptions` 为有序字符串数组，首版仅允许空数组。下式 V、F 分别为两条阶段记录。

```text
mappingSha256 = H(mapping)
programKey    = H(["program",2,target,backendType,vs,fs,V.payloadSha256,F.payloadSha256,
                   V.reflectionSha256,F.reflectionSha256,inputs,materialLayout,mappingSha256,linkOptions])
```

`pipelines` 每项为 `{pipelineKey,programKey,vertexLayout,primitive,depthStencil,colorTargets,sampleCount}`。内联所有状态，不允许未解析的外部引用。枚举严格采用 [pipeline.hpp](../../engine/rendering/rhi/binding/pipeline.hpp) 和 [rhi_types.hpp](../../engine/rendering/rhi/device/rhi_types.hpp) 对应枚举的大小写名称，增加 [RHI §5](../rhi.md) 的 `Unorm8x4`。所有偏移、步长和格式先校验布局，再检查目标后端支持。

| 字段 | 确切表示 |
|---|---|
| vertexLayout | `{buffers,attributes}`。buffers 按槽唯一升序，项为 `[slot,stride,perInstance]`。attributes 按位置唯一升序，项为 `[location,slot,format,offset]`。每项在对应步长内且与 VS 输入一一匹配。Unorm8x4 对应 f32 四分量，仅归一化一次。Uint32 对应 u32 单分量，禁止将 flags 转浮点 |
| primitive | `[topology,cullMode,frontFace]` |
| depthStencil | `[format,depthWriteEnabled,depthCompare,stencilEnabled]`。无深度模板时为 `["Undefined",false,"Always",false]` |
| colorTargets | 按附件索引的 `[format,writeMask,enabled,color,alpha]` 数组。掩码 0–15，低至高为 RGBA。color、alpha 各为 `[srcFactor,dstFactor,operation]`，禁用混合时均写 `["One","Zero","Add"]` |
| sampleCount | 实际采样数，正整数，须匹配全部附件 |

```text
pipelineKey = H(["graphics",2,programKey,vertexLayout,primitive,depthStencil,colorTargets,sampleCount])
```

这些离线键只在相应表内查找。G02 的 128 位设备缓存键另含运行时依赖，按 [RHI §5.3](../rhi.md) 核对完整描述与设备代次，禁止将运行时指针、句柄或设备代次写入离线键。仅混合变化时两条 pipelineKey 共用一个 programKey。

## 5. 用途、层级与发布

G12 按静态引用、动态显式声明、内置与降档需求的并集生成 `uses`。每项为 `[source,materialId,passId,sceneId,tier,k,pipelineKey]`，按所列字段升序。source 取 builtin 或 project。materialId 与 passId 是工程或内置表的稳定字符串，须区分同一材质不同状态的 Pass。sceneId 在 tier 为 scene 时取稳定场景字符串，其余取空字符串。tier 取 bootstrap、scene、optional。k 为批处理槽候选 1、2、4、8，无此轴写 0。实际组合数由反射确定，同一材质、Pass、方向、附件及 k 不得指向两条不同管线。同一物理管线允许被多个用途引用。

1. **离线闭包。** 用途须覆盖工程声明和内置入口，按 `uses → pipelines → programs → stages → NVSH` 逐项解析。正式图形包至少有内置用途。无项目材质时仅 project 行可为空。每条管线、程序及阶段均须可达。项目声明必需组合却缺用途、已列入清单却缺载荷，均拒绝。同阶段重复引用只保留一条阶段记录。
2. **派生索引。** `tiers` 是 `{bootstrap,scene,optional}`，各值均为按 pipelineKey 升序的唯一字符串数组。对同一管线，按 bootstrap 先于 scene 先于 optional 归入首个命中的层。保留 uses 的全部场景关系。`builtinPipelines` 是所有内置用途的唯一 pipelineKey 升序数组。`requiredVariants` 是前两层沿程序取 VS 与 FS 得到的全部唯一 variantKey 升序数组，含各声明的降档候选。读端从 uses 重算所有索引，缺项、多项、乱序均拒绝。
3. **设备选择。** 先核对所有候选的内容完整性。加载首屏或启用具体场景时，按用途、实际方向及附件筛选，按 k 降序尝试同一用途的合法候选。扣除材质额外资源，检查每阶段和合计上限。高档超限不妨碍已声明低档，禁止把 8 槽程序当 4 槽使用。每个必需用途都要有可用的已链接完整管线。合法候选驱动创建失败须报错，不得当作设备超限静默跳过。optional 只用剩余预算，创建失败则不发布该项。
4. **原子交接。** G07 验证全部索引后建立只读候选。G13 持有包租约至所有借用者释放，在帧边界发布已完成的必需集合。首次加载或失去旧设备时阻止交互并允许同会话重试。同代替换失败且原集合仍有效时继续使用原集合。设备换代重新应用第 3 步，成功首绘后才启用输入。

按下表顺序报告首次失败，附目标二元组、buildId、相对路径、字段路径或表索引、可用的键、期望与实值。代码为共享诊断字符串，适用于导出、校验、挂载与设备准备各自执行的检查。

| 代码 | 拒绝点 |
|---|---|
| `shader_artifact` | 外层文件身份、路径、长度、摘要、原始字节上限 |
| `shader_schema` | 清单编码、字段、类型、版本、表上限、排序或重复 |
| `shader_target` | 构建、目标、语言、方向、NVSH 版本与目标不符 |
| `shader_stage` | NVSH 内部区间或校验、入口、阶段键、反射或载荷不符 |
| `shader_program` | 配对、共享资源、映射或程序键错误 |
| `shader_pipeline` | 顶点布局、附件、固定状态或管线键错误 |
| `shader_coverage` | 用途缺失、不可达、层级、计数、必需集合不符 |
| `shader_device` | 无可用能力档、创建或链接失败、活动绑定不符、设备换代 |

## 6. 跨实现对照向量

**一图双采样。** web/WebGL2，VS 没有参与映射的资源。FS 的 `layout.resources` 与 `pairs` 分别为下面两行。两阶段 blocks、metalBindings 均为空。名称的字典序与逻辑点顺序相反。

```text
[[2,0,"texture",0,[]],[2,1,"sampler",0,[]],[2,2,"sampler",0,[]]]
[[2,0,2,1,"zNearest",false],[2,0,2,2,"aLinear",false]]
```

G06 导出上述阶段反射。G07、G12 各自合并得到以下一行 `C(mapping)`，不含末尾换行。

```json
{"blocks":[],"metalBindings":[],"pairs":[[2,0,2,1,0,[[2,"zNearest",false]]],[2,0,2,2,1,[[2,"aLinear",false]]]]}
```

`mappingSha256` 应为 `3ffc3487868a0d16ce8ac70637982751aa7af263aebdef2dbfbe5dccae409fc5`。仅互换两个 unit 并重新计算文件摘要，仍须在程序重算时报 `shader_program`。两阶段均无映射时，`{"blocks":[],"metalBindings":[],"pairs":[]}` 对应 `a16b51a2a4563ccc94897ae8fbd38dc1be4175aecbf75746b0335bcee8771132`。设备端按 [RHI §5.2](../rhi.md) 核对同图最近点与线性采样。

**去重。** 以下字母仅表示完整键，A 小于 B，F 小于 V。内置启动管线 A 与项目场景管线 B 只在混合上不同，共用程序和阶段 V、F。场景 s1 还使用 A，s2 和可选用途也使用 B。预期 `tiers` 为 `{"bootstrap":[A],"optional":[],"scene":[B]}`，`builtinPipelines=[A]`，`requiredVariants=[F,V]`，`totalVariants=2`。先进入 s2 再进入 s1，B 在 s2 启用前就绪，s1 复用 A、B。删除 B 的所有场景用途后 B 应仅在 optional，F、V 仍因 A 必需。

## 7. 零分配 NVSH v1/v2 包检查器与 `PipelineCacheTelemetry`（Wave 11 C08 `c11865f`）

- **NVSH v1/v2 二进制诊断检查器**：在 [shader_inspector.hpp](../../engine/rendering/shader/shader_inspector.hpp) / [shader_inspector.cpp](../../engine/rendering/shader/shader_inspector.cpp) 提供严格零堆分配、不修改输入字节的只读检查入口 `InspectShaderPackageSummary(bytes, options)`，输出可平凡复制的 `ShaderPackageSummary`（含 `ShaderPackageIntegrityStatus` 精确错误码与 `failedIndex`、`formatVersion`、`bundleBackend`、`variantCount`/`metalLibraryCount`、`stageMask`、`payloadFormatMask`、UBO/采样器/Metal/顶点属性计数、`bundleSha256` 与有界 `entryPoints[32]`）；任一魔数、头长、表越界、SHA-256 校验、SPIR-V/DXIL/ESSL/MTLB 载荷头校验失败即失败关闭并清零全部不可信聚合字段。
- **`PipelineCacheTelemetry` 运行期卡顿指标**：在 [pipeline_cache.hpp](../../engine/rendering/core/pipeline_cache.hpp) / [pipeline_cache.cpp](../../engine/rendering/core/pipeline_cache.cpp) 新增零分配 `PipelineCacheTelemetry`（`totalLookups`/`cacheHits`/`prewarmHits`/`prewarmCompiles`/`coldRuntimeCompiles`/`deviceGenerationInvalidations`/`evictions`/`maxSingleCompileUs`/`maxColdRuntimeCompileUs` 及 `HasRuntimeHitch()`、`HitRate()`），配套 `PipelineCache::Prewarm`、`Telemetry()` 与 `ResetTelemetry()`，用于区分预热命中与运行期冷编译卡顿；回归覆盖见 [test_shader_diagnostics.cpp](../../tests/project_shader_recovery/test_shader_diagnostics.cpp)。
