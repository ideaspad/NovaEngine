# 自研动画系统历史方案（已移出）

> [ADR-0020](adr/0020-core-scope.md) 已将领域 17 移出当前开发和验收。下文只用于追溯既有设计和依赖。涉及玩法标记、通用时钟与 VFX 的迁移见 [RFC-0009](rfc/0009-core-scope.md)。

> [方案评审稿](./design-review.md) · **所属总纲**：[architecture.md](./architecture.md) · **反射驱动**：[scripting.md](./scripting.md) · **二维渲染**：[renderer-2d.md](./renderer-2d.md)<br>
> 设计目标为 UI、精灵与二维骨骼共用 Clip、Curve、Graph 和 Pose。不可变资源可跨 World 共享，实例独占播放状态和姿势缓冲。渲染器只读取提交后的姿势与网格。现状与验收见 §5.3。

---

## 1. 统一动画架构与时钟域边界

```text
                       AnimationSystem / TweenScheduler
         (统一时钟域管理、混合仲裁、AnimationEvent 写入 EventQueue)
        ┌─────────────────────┼──────────────────────┐
        ▼                     ▼                      ▼
  1. Tween / Property    2. 2D 帧动画           3. 2D 骨骼网格
  (通用曲线/缓动/属性轨)  (Sprite Sheet UV)     (ISkeletal2DBackend)
        │                     │                      │
        ▼                     ▼                      ▼
  PropertyMixer -> ClassDB  SpriteComponent     Graphics2D::DrawMesh
  & RmlUi 批量模型适配      (48B Instance2D)     (20B IndexedMesh)
```

### 三个独立时钟域（严禁混用）
- **`ClockDomain::FixedGameplay`**：驱动影响攻击判定、Root Motion 与玩法事件的动画，随 `Stage::FixedUpdate` 推进并纳入回放/回滚考察；
- **`ClockDomain::VisualScaled`**：驱动受游戏暂停/慢动作影响的纯视觉动画与表现 Tween，随 `Stage::Update` 推进，**严禁回写权威组件或消耗玩法随机流**；
- **`ClockDomain::UnscaledUI`**：驱动暂停菜单与 HUD 动效，不受游戏时间缩放影响。

> Sequencer / Timeline 复用同一采样与属性仲裁接口接入，不在本模块重建独立时间轴系统。

---

## 2. 通用底座：Clip、Curve、`PropertyMixer` 与 C++20 接口草案

### 2.1 模块组织与核心资产约束
```text
engine/animation/
├── clip/       # Curve<T>, AnimationClip, PropertyBinding, EventTrack, Compression
├── runtime/    # AnimationSystem, AnimatorInstance, TweenScheduler, PropertyMixer
├── graph/      # StateMachine, BlendSpace1D/2D, Layer, GraphCompiler
├── skeleton/   # Skeleton2D, Pose(SoA), IK, Skinning
└── adapters/   # Property, Sprite, Mesh2D, RmlUi
```

- **`AnimationClip`**：携带 `AssetGUID`、版本、时长、循环模式、Track 表、Marker 表与压缩块；时间采用整数采样单位或定点 tick 表示，**禁止 NaN 与无效时长（非正/非有限时长拒载）**；
- **`PropertyBinding`**：相对实例根路径、稳定 `TypeGUID`、`stableFieldId`、子通道与预期类型；在实例化与热重载时预解析并缓存带 generation 的句柄，**禁止采样阶段逐帧按字符串查字段**；`ClassDB` 字段须显式允许动画写入，AOT 保留对应 setter；
- **`Curve<T>`**：排序关键帧、`Step / Linear / Hermite / CubicBezier` 插值与外推；平面转角默认按最短弧插值，连续旋转轨保留圈数；颜色在线性空间插值；
- **`PropertyMixer` 多层仲裁**：同一属性存在多路写入时按 **`基础值 -> Override Layer（按优先级与权重）-> Additive Layer -> 显式修饰`** 统一仲裁；同优先级按稳定实例 ID 决胜，无有效权重时按配置恢复基础值或 `HoldLast`。对 `RmlUi` 仅在 UI 主线程经模型适配器批量提交布局属性，避免每条属性轨单独触发一次 reflow。

### 2.2 C++20 接口草案（`engine/animation/`）

```cpp
namespace nova::anim {

enum class ClockDomain : uint8_t { FixedGameplay, VisualScaled, UnscaledUI };
enum class WrapMode    : uint8_t { Once, Loop, PingPong, ClampForever };
enum class InterpMode  : uint8_t { Step, Linear, CubicBezier, Hermite };
enum class EaseType    : uint8_t {
    Linear, QuadIn, QuadOut, QuadInOut, CubicInOut, ExpoOut, BackOut, ElasticOut, BounceOut
};
enum class SeekPolicy  : uint8_t { Silent, FireMarkers }; // 默认 Silent，防止预览拖动 触发玩法副作用

struct AnimatorHandle { uint32_t index = UINT32_MAX, generation = 0; WorldKey world = 0; };
struct TweenHandle    { WorldKey world = 0; uint32_t index = UINT32_MAX, generation = 0; };

struct AnimationEventKey {
    int64_t    sample = 0; // Clip 指定整数采样率
    StringName eventName;
    Variant    payload;
    bool       preSimulate = true; // 在本步玩法处理前提交命令，或在处理后报告结果
};

struct AnimationFiredEvent {
    EntityHandle entity;
    StringName   clipName;
    StringName   eventName;
    Variant      payload;
    uint64_t     tick      = 0;
    uint32_t     trackId   = 0;
    uint32_t     markerId  = 0;
    int64_t      loopIndex = 0;
    uint32_t     ordinal   = 0; // 本步本阶段内的实际穿越序
    bool         reverse   = false;
    bool         preSimulate = true;
};

struct PlayOptions { ClockDomain clock = ClockDomain::FixedGameplay; float speed = 1.0f; WrapMode wrap = WrapMode::Loop; float fadeSeconds = 0.0f; };

struct TweenDesc {
    EntityRef    target;
    TypeGUID     componentGuid = 0;
    uint64_t     stableFieldId = 0;
    ClockDomain  clock         = ClockDomain::VisualScaled;
    Variant      fromValue, toValue;
    float        durationSeconds = 0.3f, delaySeconds = 0.0f;
    EaseType     ease = EaseType::QuadOut;
    WrapMode     wrap = WrapMode::Once;
    CallableRef  onComplete{}; // 稳定句柄 + MethodID，对象/脚本代次失效时自动取消并丢弃回调
};

class AnimationSystem {
public:
    Result<AnimatorHandle> Attach(EntityRef owner, AssetHandle<AnimationGraph> graph);
    Result<void>           Play(AnimatorHandle h, StringName clip, const PlayOptions& opts);
    Result<void>           SetParam(AnimatorHandle h, StringName param, const Variant& val);
    Result<void>           Seek(AnimatorHandle h, float timeSec, SeekPolicy policy = SeekPolicy::Silent);
    Result<PoseView>       GetPose(AnimatorHandle h) const; // 仅当前读取阶段有效，禁止脚本长期保存指针
    void                   EvaluateFixed(SceneWorld& world, float fixedDt);
    void                   EvaluateVisual(SceneWorld& world, float visualDt, float unscaledDt);
};

class TweenScheduler {
public:
    Result<TweenHandle> To(const TweenDesc& desc); // 支持 Sequence / Parallel / Delay / Repeat / Yoyo 组合
    void                Cancel(TweenHandle h, bool jumpToEnd = false);
};

} // namespace nova::anim
```

实例池、定时器和回调随 World 销毁。AnimatorHandle、TweenHandle 使用完整 64 位 WorldKey，并校验各自槽位代次。AnimationFiredEvent 中的局部 entity 仅在所属 World 的队列中有效。实体销毁自动注销绑定与 Tween；非法绑定、类型不匹配、缺失 Clip 或跨 World 操作返回明确 `ErrorCode`。

### 2.3 Tween 池的兼容与迁移（TASK-005-05，ANIM-02）

> **ADR-0020 退场说明**：自研动画模块（`engine/animation/`、`tests/animation/`、`tests/anim_blend/`）已于 2026-12-16 依 [ADR-0020](adr/0020-core-scope.md) 与 [退场任务规划](../specs/retired-0020.md) 彻底移出当前工程，原领域 17 留空位，下文保留为历史设计与接口归档，玩法事件已统一迁至固定步事件（`fixedStepEvents`）。

原接口（已按 ADR-0020 移除，归档见 [退场规划](../specs/retired-0020.md)）以 `TweenDesc` 的 `Binding` 与两个 `Vec2` 表示插值目标。上节的反射字段、完成回调和组合式 API 仍为历史设计草案。

保留默认构造及已有 `To / Update / Read / Cancel` 调用。默认 64 个内联槽无需堆内存。大负载在场景准备期调用 `Reserve(allocator, 10000)`，检查返回结果并用 `Capacity()` 确认实际容量。调用方提供的 Foundation 分配器须活到池释放或下一次成功扩容。调度器独占槽位，禁止按值复制，使用者须重新编译。句柄仍为 World、槽索引和代次，调用方须将其交回原调度器。

扩容只增不减，保留现存句柄、时钟起点、样本与空闲链。容量非法、字节数溢出或分配失败时原池可继续使用。创建、采样、取消均不隐式扩容。占满后返回 `OutOfCapacity`，调用方可取消、待结束或在安全点扩容后重试。单次完成的样本可读至取消或复用。复用递增代次，耗尽代次的槽永久退役。每个 World 单独管理调度器。

正常创建优先复用空闲槽，然后在预留容量内追加。两种操作均为常数时间。池满时再扫描一次以回收两次更新之间失效的目标。采样成本与历史最高占用槽数成正比。扩容期间需要同时容纳新旧两份槽位存储。

---

## 3. 2D 动画（序列帧 + 2D 骨骼网格）

### 3.1 Sprite Sheet 序列帧动画
```cpp
struct SpriteFrame {
    uint32_t atlasRegionId   = 0; // 引用稳定图集区域而非为每帧建独立纹理
    Rect     uvRect;
    float    durationSeconds = 0.1f;
    Vec2     pivotOffset     { 0.0f, 0.0f };
    bool     trimmed         = false;
};

struct SpriteAnimatorComponent {
    AssetHandle<SpriteAnimSet> animSet;
    StringName                 currentClip;
    ClockDomain                clock = ClockDomain::FixedGameplay;
    float                      timeSeconds = 0.0f, speed = 1.0f;
    uint32_t                   currentFrameIndex = 0;
    bool                       playing = true;
};
```
- **固定轨与视觉轨严格隔离**：涉及命中区域（hitRegion 轨道）与关键帧事件的帧动画在 `Stage::FixedUpdate` 推进（视觉丢帧绝不丢玩法事件）；纯表现帧动画在 `Stage::Update` 仅写 Extract 可读的视觉覆盖值，禁止回写权威状态。

### 3.2 2D 骨骼动画（`ISkeletal2DBackend`）
- **统一输出**：支持骨局部变换、slot 顺序、attachment、skin、加权网格变形（deform track）、2D IK 与裁剪多边形；每帧计算顶点与索引写入环形缓冲，统一以 **`Graphics2D::DrawMesh`**（20B `Vertex2D` 通道）提交，按材质/混合模式/裁剪状态分批（天然支持在 `RmlUi` 界面中播放立绘动画）；
- **鲁棒性与许可红线**：骨权重必须限数量并归一化，零权重回退绑定姿势；CPU 蒙皮为全平台基线，GPU 蒙皮按 RHI 能力可选；Spine / DragonBones 全部隔离在独立 `ISkeletal2DBackend` 插件中且锁定导出版本，**注意 Spine 通用引擎 SDK 涉及独立商业授权审查，绝不可默认随通用引擎无限制分发**，引擎内置轻量 2D 骨骼运行时确保无商业插件时仍可用。

---

## 4. 二维骨骼、状态机、混合树、IK 与压缩管线

### 4.1 二维骨骼、SoA `Pose` 与离线压缩管线

- 导入时按父骨先于子骨的顺序排列骨骼，拒绝循环拓扑、越界索引和非法权重。每个实例用 SoA 双缓冲保存局部平移、平面转角与缩放，按拓扑顺序更新全局仿射变换。蒙皮在网格局部空间应用逆绑定变换，避免重复乘根变换。
- 根据关键帧预计算或逐帧更新变形网格的二维包围矩形，防止视口裁剪遗漏肢体。骨数超过目标能力上限时明确报错。
- **压缩 Cooker 质量门禁**：误差阈值删关键帧、平移/缩放分段量化、转角分段量化、按块解码；离散事件轨独立存储不量化；Cooker 报告每骨最大误差、末端误差与 Root Motion 漂移，超阈值则拒绝压缩或保留原始轨。

### 4.2 状态机、BlendSpace、分层混合、IK 与 Root Motion
1. **StateMachine**：支持 `Entry / Exit / AnyState`、条件、一次性消费 `Trigger`、`ExitTime`、过渡中断策略、同步组（步态相位对齐）；**单 tick 过渡次数硬设上限防无限循环跳转**，同优先级按稳定 ID 决胜；
2. **BlendSpace1D / 2D**：1D 按排序阈值插值（拒重复坐标）；2D 离线三角化、运行时重心权重、外部点投影至边界（退化三角拒绝或明确降级 1D）；
3. **Layer（`Base / Override / Additive`）** 按骨或属性设置掩码和权重。叠加层相对参考姿势计算增量，平面转角按约定的绕行方向累加。
4. **二维 IK（`TwoBone / CCD / FABRIK`）** 指定目标空间、弯曲方向、关节角度限制、误差阈值与迭代上限。目标不可达时求最近可达姿势。影响玩法的求解随固定步推进并验证回放。
5. **Root Motion** 跨循环采样平移和转角增量，混合后交给角色控制器处理。视觉轨道剥离已经应用的根位移，瞬移和重生时重置累计量。

---

## 5. 调度、事件窗口、热重载与验收标准

### 5.1 固定/表现双阶段调度与精确事件窗口
- **执行顺序** 在 `FixedUpdate` 采样参数快照与 Graph/Clip。主线程在玩法更新前提交根位移和前置 marker，在更新后提交最终姿势与结果事件。`Update` 仅基于插值变换运行表现层 Graph、Tween 和 IK。`Extract` 提交精灵和二维网格。
- **精确事件窗口**：正向采样取 **`(previous, current]`**，反向取 **`[current, previous)`**；跨循环分段求值，起点事件每圈一次，PingPong 折返点只计一次；大步长跨多圈设上限并记录溢出错误（严禁静默丢攻击事件）；按[场景 §4.1.1](./scene.md)写入事实队列。sourceKey 取实体和动画实例的稳定标识。先按实际穿越的先后分配 ordinal，同一时刻再按 trackId、markerId 排序，loopIndex 和播放方向随载荷记录。VFX 使用同一事实键去重。
- **严格档**。固定步进按整数采样与有理数速率累积余数。PlayOptions 的浮点秒数在导出期量化，运行期 Seek 必须指定整数采样点。回放保留余数、方向、循环号和最后穿越位置。视觉轨道单独检查画面，不参与固定事件的哈希。
- **反例**。时长 10 个采样单位，marker 位于 1 和 9，从 8 正播至下一圈的 2，应依次得到 9、1。直接按 markerId 或取模时间排序会反转。倒放同一路径应得 1、9。第 N 步的前置 marker 可改变本步得分窗口，N+1 收到通知时禁止再次切换窗口。
- **回滚与并发**：多核 Worker 只消费快照，输出 Pose 与命令缓冲由 World 主线程提交（不在 Worker 调 `daScript` / 反射 setter / RHI）；回滚须保存播放时间、状态、参数、过渡、Root 累计量与确定性 marker 游标，视觉副作用不重复执行；
- **`daScript` 绑定与热重载**：提供类型化封装（`anim.play / set_param / tween_to / on_animation_event`），AOT 保留白名单；热重载在安全点重绑，固定轨需核对时钟、轨道、活动状态和 marker 游标的迁移规则，不兼容就拒绝整次替换并保留旧图。只有明示可重置的表现轨允许重新起播，并报告重置原因。

### 5.2 性能目标与正确性验证（待实测基线）
- **参考验收负载**：桌面 100 个 60 骨角色 @60Hz，动画 CPU p95 ≤ 2 ms（不含 GPU 上传）；低端/小游戏另设 20 角色与仅含序列帧的裁剪档；观测活跃 Animator 数、Pose 字节、marker 溢出、网格上传字节与 binding miss；
- **测试矩阵**：单测曲线端点/反向/平面转角跨界/退化 2D 三角/Additive/跨两圈事件/Root Delta/非法骨拓扑 + Golden Pose 误差；集成 二维动作帧与粒子触发、跑跳混合与根位移、UI Tween 销毁与暂停、30/60/120Hz 渲染下相同固定 tick 事件序列；压测 10K Tween、切后台恢复、热重载、ASan/UBSan 与恶意资产 Fuzz；

### 5.3 领域 17 交付验收

**现状（已按 ADR-0020 退场）**　原 `ANIM-01` 至 `04`、`MARK-01` 至 `03` 及三时钟/动画混合源码与测试已依 [ADR-0020](adr/0020-core-scope.md) 与 [任务退场留档](../specs/retired-0020.md) 彻底清理；[通用运行时](../engine/runtime_2d/runtime_app.cpp)采用固定步事件与 VFX。下列历史待验条目仅供未来若重新引入动画系统时追溯，不构成当前 Web-First 验收条件。

**待验收**　按[工业级验收计划](engineering/PRODUCTION_READINESS.md)保留各端制品摘要、输入、逐步事件和对应帧。

1. 从同一工程烘焙片段、状态机、图集和二维骨架。只改资源重导出，核对 Vulkan 与 WebGL2 回读帧中的图块、骨骼末端和蒙皮轮廓。打乱同优先级写入顺序，按 §2.1 验证覆盖与叠加结果一致。
2. 按 TEST-005-05 在三档刷新率下正反跨圈并重演 12 步，逐步核对命中窗口、标记顺序和确认次数。候选骨架父子关系成环或固定轨不兼容时须报错，旧动画连续播放，下一次合法切换成功且事件不重发。
3. 按 §5.2 分档记录采样窗口、CPU p95 和上传量。桌面百角色逐帧执行混合、姿势更新和蒙皮，核对可见角色数。低端设备与小游戏另测。

*参考文档*：[Godot AnimationTree](https://docs.godotengine.org/en/stable/tutorials/animation/animation_tree.html) · [Spine Runtimes License](https://en.esotericsoftware.com/spine-runtimes-license)
