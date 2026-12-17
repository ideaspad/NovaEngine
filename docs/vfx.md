# 统一特效系统规范（VFX Core + Pluggable Output）

> [方案评审稿](./design-review.md) · **所属总纲**：[architecture.md](./architecture.md) · **二维输出**：[renderer-2d.md](./renderer-2d.md)<br>
> 世界画布和界面画布共享 SoA 粒子模拟。发射器通过独立输出适配器生成精灵与拖尾，多个视口复用同一份模拟结果。

---

## 1. 架构来源与三大核心原则

综合吸收三大成熟引擎的特效精华：
- **Godot**：共享粒子模拟内核；
- **Unity VFX Graph**：清晰的 `Spawn -> Initialize -> Update -> Output` 阶段化数据流；
- **Unreal Niagara**：同一个发射器（Emitter）同时驱动多种表现输出（例如一个火焰 Emitter 同时输出精灵、拖尾和动态点光源，而无需重复模拟三套粒子）。

### 三条硬性架构铁律
1. **粒子绝不做成场景 Entity**：单个场景可能同时存在数万粒子且执行高度一致的向量运算，必须采用独立 **SoA（Structure of Arrays）** 连续缓冲存储；场景中仅存在轻量的 `EffectInstanceComponent` 持有特效句柄。
2. **模拟按 Simulation Tick 执行，严禁按 Viewport 次数重复更新**：一个火焰特效同时被主相机、分屏相机和 UI 预览窗看到时，每固定 tick **只模拟一次**，Extract 阶段按不同 Viewport 各自提取输出。
3. **合成范围由二维渲染顺序决定**。Bloom、Blur 和 Distortion 按 Pass 配置作用于局部图层、`WorldCanvas` 或最终画面。需要保持清晰的 HUD 在世界特效之后合成。

---

## 2. 资产模型与动态 SoA `ParticleBuffer` 契约

下例用于说明数据关系。实际资产以 [EmitterDesc 与 CompiledEffectAsset](../engine/vfx/emitter.hpp) 和 [ParticleBufferSoA](../engine/vfx/particle_buffer.hpp) 为准。模拟选择使用 `SimMode`。距离触发、湍流、脚本参数和级联事件均属设计设想，不能据此向工程承诺可配置。

```cpp
namespace nova::vfx {

// 粒子属性位掩码：动态 AttributeLayout 只分配该特效实际用到的属性列，节省内存与带宽
enum ParticleAttrBits : uint32_t {
    Attr_Position  = 1u << 0, // Vec3 (2D 特效 z=zDepth)
    Attr_Velocity  = 1u << 1, // Vec3
    Attr_Color     = 1u << 2, // uint32_t RGBA8
    Attr_Age       = 1u << 3, // float
    Attr_Lifetime  = 1u << 4, // float
    Attr_Size      = 1u << 5, // Vec2
    Attr_Rotation  = 1u << 6, // float
    Attr_SubUV     = 1u << 7, // uint16_t 序列帧索引
    Attr_Custom0   = 1u << 8  // Vec4 用户自定义参数
};

struct SimulationConfig {
    uint32_t maxParticles      = 1024;
    bool     localSpace        = false; // true=跟随宿主实体变换；false=发射后进入世界空间
    bool     preferGpuSim      = false; // CPU 模式固定 false，GPU 模式检查 Compute、存储与绘制能力
};

struct EmitterAsset {
    StringName                name;
    SimulationConfig          simulation;
    uint32_t                  attributeMask = Attr_Position | Attr_Velocity | Attr_Color | Attr_Age | Attr_Lifetime | Attr_Size;
    Array<SpawnModule>  spawnModules;  // 恒定速率 / Burst 爆发 / 距离触发
    Array<InitModule>   initModules;   // 初始形状（点/圆/矩形）、速度、颜色、尺寸、生命周期
    Array<UpdateModule> updateModules; // 重力、阻力、CurlNoise 湍流、颜色/尺寸随年龄曲线
    Array<OutputConfig> outputs;       // 单 Emitter 可挂 1..N 个输出端！
};

struct EffectAsset {
    uint64_t                     assetGuid = 0;
    Array<EmitterAsset>    emitters;
    Array<EffectParameter> parameters; // 暴露给 daScript / ClassDB 动态修改的外部参数（如强度、颜色）
    Array<EffectEvent>     events;     // Emitter 间级联事件（如烟花母粒子死亡触发子粒子 Burst）
};

// 独立 SoA 粒子缓冲（按实际 attributeMask 按需分配连续列，若需 64B 对齐应显式使用对齐分配器）
struct ParticleBufferSoA {
    uint32_t              capacity   = 0;
    uint32_t              aliveCount = 0;
    uint32_t              attrMask   = 0;
    Array<Vec3>     positions;
    Array<Vec3>     velocities;
    Array<uint32_t> colorsRGBA;
    Array<float>    ages;
    Array<float>    lifetimes;
    Array<Vec2>     sizes;
    Array<float>    rotations;
    Array<uint16_t> subUvFrames;
    Array<Vec4>     custom0;
    // 死亡粒子采用 O(1) Swap-Remove：与末尾 aliveCount-1 粒子交换各激活属性列
};

} // namespace nova::vfx
```

---

## 3. 可插拔二维输出端（`IEffectOutput`）

画布适配器在装配时注册，核心不依赖 `Renderer2D`。下例仅说明职责。接入时实现 [IEffectOutput](../engine/vfx/vfx_system.hpp) 的实际签名，CPU 提取只读借用粒子与拖尾，调用结束后不得保留指针。提取与录制均返回 `Result<void>`，调用方须处理失败。

```cpp
class IEffectOutput {
public:
    virtual ~IEffectOutput() = default;
    virtual OutputType Type() const = 0;
    virtual void ExtractCPU(const ParticleBufferSoA& particles, const EffectInstanceState& inst,
                            RenderExtractionContext& ctx) = 0;
    // GPU Compute 模拟路径（零 CPU Readback，直接把粒子 StorageBuffer 喂给实例化/间接绘制）
    virtual void RecordGPU(rhi::BufferHandle gpuParticleBuf, rhi::BufferHandle indirectArgsBuf,
                           RenderContext& ctx) {}
};
```

### 输出端与渲染域

| Output 类型 | 所属渲染域 | 目标画布 / 管线 | 典型用途 |
| :--- | :--- | :--- | :--- |
| **`CanvasQuadOutput`** | `Renderer2D` (`Graphics2D::DrawInstances`) | `WorldCanvas` / `ScreenCanvas` | 2D 技能特效、受击火花、**UI 奖励粒子（与 RmlUi 共享裁剪）** |
| **`CanvasTrailOutput`** | `Renderer2D` (`Graphics2D::DrawMesh`) | `WorldCanvas` / `ScreenCanvas` | 2D 刀光、弹道拖尾 |
| **`LightOutput`**（仅设计，当前不可用） | 光照系统 | 二维光源列表 | 火焰、爆炸附带的动态点光源 |

---

## 4. CPU 与 GPU Compute 模拟路径

评估质量档时分别看池容量、活跃数、实际遍历量、上传字节和像素覆盖。[降低发射比例未必降低总成本](https://docs.godotengine.org/en/stable/classes/class_gpuparticles2d.html)，仅按屏幕可见数量不能判定降级有效。 同时核对[运行时](../engine/runtime_2d/runtime_app.cpp)选中的实际档位，区分候选池初始化失败与设备丢失后的重建。

**当前二维运行时（FX-05）** 仅提供 CPU 模拟。评估以 [EvaluateSimCapability](../engine/vfx/emitter.cpp) 为准。下方 GPU 流程为后续设计。设备报告 Compute 与 StorageBuffer 只能说明硬件特性，不能证明引擎具备执行路径。

| 请求 | 已实现行为 | 调用方处理 |
| --- | --- | --- |
| `CpuOnly` | 固定步 CPU 更新，诊断为 `Ok` | 保持原有行为 |
| `Auto` | 所有设备使用 CPU，诊断为 `FallbackToCpu` | 硬件特性齐全时 `missingFeatures` 为空，通过 `reason` 区分构建缺少实现与设备能力不足 |
| `ForceGpu` | 创建实例前返回 `UnsupportedPlatform`，诊断为 `UnsupportedCapability` | 仅有等价 CPU 行为的资产可显式改选 `Auto` 或 `CpuOnly`。其余保留失败 |

枚举值和结构布局不变。原来依赖模拟 GPU 成功回执的调用方需要处理失败。CPU 实例调用 `RecordGpuOutputs` 返回零条命令。直接调用二维画布适配器的 `RecordGPU` 仍校验缓冲句柄，合法句柄也会明确报告不支持。待模拟、绘制与回读能在同一真实设备联测时再开放 GPU 选择。当前测试范围见 [FX-05](../tests/vfx2d/evidence.md)。

```text
WebGL2 正式路径
  StepFixed → CPU SoA → Extract → DrawInstances / DrawMesh → 二维提交

GPU 路径设计（待实现）：
  Optional compute pass: GPU Particle Simulation (StorageBuffer) ──(零 Readback!)──> Indirect Draw / Instanced Draw
```
- **WebGL2 降级候选**　有等价 CPU 模块的特效可选择 CPU 路径并降低粒子上限。仅 GPU 可用的模块必须提供降级资产或在导出时报告不支持。
- **与 `ShaderDomain` 协同**：自定义溶解、噪声、UV 滚动特效 Shader 归属 `ShaderDomain::Canvas2D` / `ParticleSimulation`，共用 `shaders/common/noise.slang` 算法库。

**调度反例。** 单显示帧含 0、1、4 个固定步时，GPU 路径分别执行对应数量的模拟步，只按视口重复提取。若渲染跳帧，明确积压上限和丢弃计数。粒子仅影响表现，不参与玩法判定或权威 PRNG。按发射器设置容量、级联深度和单步事件上限，溢出丢弃新增粒子并记录。对照双视口与单视口的生成数、存活数和预算，禁止因隐藏视口重复模拟。

**本地重演反例。** 以[模拟事实](./scene.md)派生实例键。重演结束后对照旧集合，新出现的实例补建，消失的实例停止发射并按策略清除或淡出，未变化的实例保持寿命。禁止向 GPU 重复提交整段历史发射请求。双视口下更正一次历史输入并重演，随后重开。检查爆发次数、拖尾起点和所属 World，旧实例不得进入新局。

## 5. 领域 18 交付验收

**现状**　[FX-01 至 FX-05](../tests/vfx2d/evidence.md) 覆盖模块和 NullDevice。[十万粒子压力测试](../tests/vfx_stress/evidence.md)仅计 CPU 更新，Node 单步峰值 118.842 ms 尚未归因。[Runtime2D](../engine/runtime_2d/runtime_app.cpp) 已提取精灵与拖尾，正式入口 `LoadVfxEmitterJson` 当前加载单个发射器，固定选 High、主视口提取。[WIRE-04 复核](HANDOFF.md)覆盖桌面 Web 恢复首帧。正式工程多发射器、移动浏览器降级与长稳仍待验。

### 18 实施决定

沿用 [DATA-06、WIRE-04 与 SUST-02](../specs/009-industrial/work.md)。模拟归 VFX，关卡、项目档位与设备切换由 Runtime2D 协调，视口与画布输出落在 [VFX 画布适配器](../engine/runtime_2d/vfx_canvas_output.cpp)。先按下表冻结现有行为，再按顺序补正式接入。

| 已实现的边界 | 容量、时序及失败行为 |
| --- | --- |
| [数据加载](../engine/vfx/data/vfx_data_loader.cpp) | JSON 上限 256 KiB，单发射器最多 1,000,000 粒子。多发射器资产最多 16 个发射器，每个最多 8 条爆发配置、每条曲线 8 键、4 个输出。先校验原始配置，再套质量档、容量上限并重编译。Runtime2D 先建候选再替换，坏数据或实例池已满时保留旧效果。格式上限不代表设备预算。 |
| [实例池](../engine/vfx/vfx_system.cpp) | Runtime2D 配 16 个实例槽，默认效果上限为 32 粒子、16 拖尾点。槽位可复用，发射器列在创建时分配、销毁时释放。换池先完整构造候选槽表，分配失败保留旧世界、输出注册和步数。成功后重新注册输出并绑定世界。每次成功创建从系统领取非零 32 位代次，同一系统内跨 Shutdown 延续。回绕后仍有重号风险。 |
| [固定步与数据列](../engine/vfx/particle_buffer.cpp) | 每步先老化，死亡时所有启用列同步用末项填洞，原位复查。存活粒子按 `v' = (v + g·dt)/(1 + drag·dt)`、`p' = p + v'·dt` 更新，再按归一化年龄取曲线。速率累计保留小数，合并到期爆发，分配成功才用发射器独立 PCG32 初始化。满列丢弃新增并计入 `droppedSpawns`。最后按时间顺序压紧拖尾，达到距离阈值才续点，满时移除最旧点并记 `evictedPoints`。 |
| 绘制与设备恢复 | 精灵和拖尾暂存区初始预留 128 个实例与 64 个点，可增长。当前提取遍历活跃数据，尚无按视口的粒子粗剔除。上下文恢复时刷新纹理、采样器、管线，提取时覆盖旧设备句柄。存活实例保留 CPU 粒子、拖尾、年龄与随机状态，仅在句柄失效或实例缺失时补建。 |

**成本核算**　设槽数为 S，活跃发射器数为 E，活粒子数为 P，拖尾点数为 T，本步到期爆发轮数为 B，请求生成数为 R。属性、曲线键和输出端数量有固定上限时，当前单步耗时为 O(S + E + P + T + B + R)，满池仍逐次尝试 R 次。每视口 CPU 提取最坏为 O(S + E + P + T)，另计下游排序、提交及像素覆盖。每条 T ≥ 2 的拖尾生成 2T 个顶点和 6(T−1) 个索引。按各启用列实际容量乘元素字节求和，另列拖尾、暂存、上传以及新旧池共存峰值。

**后续实施顺序**

1. **先收紧步进与容量。** 在固定步开始前检查时间、句柄、发射量换算和计数溢出。零步不推进，暂停不积攒发射。Runtime2D 当前忽略 `SetEffectTransform`、`StepFixed` 的返回值，需把失败传给当前阶段，仅成功后增加 `vfxStepCount`。用宽计数按已到期轮数合并爆发，零间隔单独处理。只初始化剩余可用量，余额一次计入丢弃，维持相同种子下的随机序列。不得让极大请求量决定满池循环的耗时。
2. **再接多发射器和事件。** 用 `LoadEffectFromJson`、`SpawnEffect` 整体提交，按实例代次、发射器与输出序号分别解析资源，避免多个输出共用第一份覆盖表。沿用 [G2 夹具](../tests/vfx_stress/stress_support.hpp) 的反例，正式路径待实现。死亡前按槽、发射器和步初粒子序号记录位置与世界，暂存最多 64 条，级联深度最多 2，另受项目单步额度约束。主模拟完成后顺序消费，子实例下步参与模拟。切关或代次失效即丢弃，分别记录深度、队列、单步和实例池超限。事件不得反写玩法。
3. **再做视口剔除与质量分档。** 每步合并粒子外接范围和拖尾半宽，局部空间先应用宿主变换。按目标画布变换到视口，与有效裁剪区求交。完全离屏只跳过该视口提取，部分可见保留原画序和跨边界拖尾段，范围不确定时保守绘制。按资产加载时确定的档位建池。未指定覆盖时 High、Medium、Low、Minimal 容量比例为 1、1/2、1/4、1/8，速率与爆发比例为 1、3/4、1/2、1/4，后两档关闭拖尾。重建失败保留旧档并报告原因。用同输入分列实际档位、遍历量与可见量。
4. **最后验证设备重建。** 丢失时停交旧设备命令，保留 CPU 模拟。依资源键重建完整输出集合，全部有效后在帧边界切换。注入最后一条管线创建失败，维持丢失状态并允许重试。对比丢失前与恢复首帧的粒子、拖尾、视口像素和下一步输入，不以步数相等推断画面恢复。

**验收反例**　[换池回归](../engine/vfx/tests/test_vfx_data_loader.cpp) 在同一世界、同一槽位依次覆盖满池、换池分配失败、继续步进、成功重建、旧句柄销毁和显式关停后重开。基线有 9 条断言失败，修复后 Release WASM 的 `nova_vfx_data_tests` 4 组 641 项均通过，泄漏为零。下列整体验收仍按[交付总表](engineering/PRODUCTION_READINESS.md)执行。

1. 在 Runtime2D 项目中以资产配置移动拖尾与命中爆发。固定输入、种子和采样步，只改发射器颜色重新烘焙，按 [ADR-0024](adr/0024-four-platform-delivery.md) 分别核对 Web（桌面与移动浏览器同一 WebGL2 制品）以及 Windows、Android（GLES3/Vulkan）、iOS 正式交付制品的包内摘要与实际回读像素。坏配置保留旧效果，修正后再次触发成功。
2. 多实例同时耗尽粒子池与拖尾缓冲，核对生成、存活、丢弃与回收数。暂停恢复后世界拖尾连续，切关或重开后无残影且旧句柄失效。步进失败须报告且不累加成功步数。
3. 双视口交叠透明粒子与 UI 裁剪区，核对合批前后画序及边界像素。预先固定各档预算，分列剔除数、批次、上传字节、峰值内存及模拟、提取、绘制和整帧 P95 与最大值，保留超预算帧。
4. 以 0、1、4 步交替运行，叠加零间隔多轮爆发、同一步大量死亡、深度超限和单视口完全离屏。对照未剔除组的存活数、随机状态和下一次入屏像素。按[性能预算](engineering/PERFORMANCE_BUDGET.md)在移动浏览器连续运行至少 30 分钟，循环切关、换档、前后台和设备恢复，保留资源斜率、温升、丢帧和失败样本。
