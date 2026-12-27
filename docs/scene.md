# 场景与混合实体架构（Scene & Multi-World Runtime）

> **[ADR-0033](adr/0033-engine-library.md) 后续开发**　[对象与批次](architecture/target/scene.md)定义目标契约。新设计以 World 隔离和模块持有组件数据为主。代码与资源可共用工厂，也可直接提交批次。下文固定步、事件回放、强制脚本对象和旧持久身份按原基线追溯。

> [方案评审稿](./design-review.md) · **所属总纲**：[architecture.md](./architecture.md) · **微内核底座**：[kernel.md](./kernel.md) · **当前交接**：[HANDOFF.md](./HANDOFF.md) · **工程欠项**：[TECH_DEBT.md](./engineering/TECH_DEBT.md)<br>
> **职责边界**：定义实体标识、组件存储、场景层级、Multi-World 隔离、延迟结构变更、双缓冲事件流、确定性固定步长主循环与回放契约。

---

## 1. 架构取舍：为什么选择“混合实体架构”

个人/小团队跨全平台引擎不应盲目照搬“纯 OOP 继承树”或“全套 Archetype/16KiB Chunk + 自动并发 DAG ECS”：

| 对比维度 | 纯 OOP 继承树 | 彻底 Archetype ECS + 并行 DAG | **NovaEngine 混合实体架构（选定）** |
| :--- | :--- | :--- | :--- |
| **实现与调试复杂度** | 低 | 极高（迁移图/Chunk/Query Cache/并发锁） | **中低**（百行级紧凑 `ComponentPool<T>` + 显式 Stage） |
| **Unity 体验 & Godot 反射契合度** | 中（易继承失控） | 低（C++ 模板 Query 难跨多语言 C ABI） | **极高**（Entity + Component + `ScriptComponent` 天然一体） |
| **Web（WASM + WebGL2）兼容** | 中 | 需额外验证迁移、调度与单线程路径 | 支持单线程，包体由 E07 测量 |
| **性能表现** | 关注分散分配和虚调用成本 | 关注批量多组件查询与结构迁移成本 | 以 E02/E04 测量 1K–50K 实体的遍历、迁移与渲染成本 |
| **扩展上限** | 差 | 高 | **高**（可通过插件注册独立世界，单世界和多世界容量分别验证） |

**核心原则**：上层保持 **Unity 风格纯组合组件化** 支持玩法编写与工具协作，下层性能敏感子系统（`RenderWorld`、二维特效）各自采用最适合自己的 **连续数组 / SoA / 对象池**，二者以代际句柄和 `DirtyFlag` 解耦。

---

## 2. Multi-World 隔离与四元职责边界

### 2.1 Multi-World 隔离（严禁全局 `World::Instance()` 单例）
引擎允许同时运行多个隔离的 World，每个 World 分配一个 `WorldKey`（`uint64_t`，低 16 位 `WorldID` 为槽号，高 48 位为从 1 起的世界代次）：

| World 类型 | 职责 | 生命周期 |
| :--- | :--- | :--- |
| **`SceneWorld`（SimulationWorld）** | 游戏权威实体、组件、脚本实例、`DeferredQueue` 与 `EventQueue` | 关卡/运行期独立创建销毁 |
| **`RenderWorld`** | 渲染代理、`Viewport/Canvas`、`DrawItem2D`、48B `Instance2D` | 仅由 `Stage::Extract` 单向更新 |

**跨 World 铁律**：World 间**严禁互相持有组件裸指针**；局部 `EntityHandle` 没有世界信息，两个 World 的首个实体可以逐位相同。仅在已绑定 World 的内部循环使用局部句柄。所有可能越过 World 或重建边界的引用（包括 Probe、C ABI、异步结果、扩展模块的回调）传 `EntityRef { WorldKey world; EntityHandle local; }`，先匹配接收方的完整 WorldKey，再验证 local。世界销毁先作废代次，复用槽号时递增，高位用尽退休。WorldKey 的作用域为同一 EngineApp 会话，跨会话传输另验 session。持久实体引用统一写 `EntityUUID`（128 位，JSON 使用 UUID 字符串）。预制体内的模板 UUID 和场景实例的实体 UUID 分开分配，克隆时重映射内部引用，跨实例引用保留场景实例 UUID。严格档运行期生成的 ID 必须可从权威生成序列复现。

### 2.2 四元职责边界（严格分离，绝不混用）

| 概念 | 职责 | 生命周期与访问 | 典型实例 |
| :--- | :--- | :--- | :--- |
| **`Component`** | 挂载于单个实体的持续状态 | 存在 `ComponentPool<T>` 连续数组 | `Transform2D`、`SpriteComponent`、`ScriptComponent` |
| **`Resource`** | 归属于单个 `SceneWorld` 的共享状态 | `world.GetResource<T>()`，取代全局静态变量 | `FixedTime`、`InputState`、`MainCamera2D`、`PRNG` |
| **`Event`** | 已经发生的不可变事实 | 双缓冲 `EventQueue<T>`，下一 tick `First` 只读消费 | `EntityDestroyedEvent`、`AnimationFiredEvent` |
| **`Command`** | 将有序请求交给有写权限的系统 | 外部命令在 First 接收，扩展命令按注册阶段接收，结构命令走 `DeferredQueue` 批量提交 | `DestroyEntity`、`RemoveComponent`、`SetParent`、`AttachScript` |

---

## 3. 实体句柄、组件池与内置组件完整布局

### 3.1 64-bit 代际句柄（`EntityHandle`）与 `EntityRegistry`

```cpp
namespace nova {

using WorldKey = uint64_t;

// [8-bit TypeTag | 24-bit Generation | 32-bit Index]；0 永久保留为无效句柄
struct EntityHandle {
    uint64_t raw = 0;

    static constexpr uint32_t kMaxIndex      = 0xFFFFFFFFu;
    static constexpr uint32_t kMaxGeneration = 0x00FFFFFFu;

    constexpr bool     IsValid()    const noexcept { return raw != 0; }
    constexpr uint32_t Index()      const noexcept { return static_cast<uint32_t>(raw & 0xFFFFFFFFull); }
    constexpr uint32_t Generation() const noexcept { return static_cast<uint32_t>((raw >> 32) & 0x00FFFFFFull); }
    constexpr uint8_t  TypeTag()    const noexcept { return static_cast<uint8_t>((raw >> 56) & 0xFFull); }

    static constexpr EntityHandle Pack(uint32_t index, uint32_t gen, uint8_t tag = 1) noexcept {
        return EntityHandle{ (uint64_t(tag) << 56) | (uint64_t(gen & kMaxGeneration) << 32) | uint64_t(index) };
    }
    constexpr bool operator==(const EntityHandle&) const noexcept = default;
};

struct EntityRef { WorldKey world; EntityHandle local; };

struct EntityRecord {
    uint32_t generation = 1; // 初始为 1 确保 Pack(0, 1, 1) != 0
    uint32_t flags      = 0; // bit0=Alive, bit1=PendingDestroy, bit2=Retired
    uint32_t dirtyMask  = 0; // DirtyFlag 位掩码
    uint8_t  typeTag    = 1;
};

class EntityRegistry {
public:
    explicit EntityRegistry(uint32_t maxCapacity, WorldKey worldKey);
    Result<EntityHandle> Create(uint8_t typeTag = 1);
    bool                 IsAlive(EntityHandle h) const noexcept;
    Result<void>         MarkPendingDestroy(EntityHandle h);
    Result<void>         CommitDestroyImmediate(EntityHandle h); // 仅允许在提交点调用

    uint32_t AliveCount() const noexcept;
    uint32_t HighWaterMark() const noexcept;
    WorldKey Key() const noexcept;
private:
    // Generation 达到 kMaxGeneration 时将该槽位永久标为 Retired，不再放回 freeList，彻底防 ABA
    Array<EntityRecord> m_records;
    Array<uint32_t>     m_freeList;
    uint32_t m_aliveCount = 0, m_highWater = 0;
    WorldKey m_worldKey = 0;
};

} // namespace nova
```

非零仅代表有值。`IsAlive` 验证索引边界、Alive、代次和类型，禁止外部直接调用 `Pack` 绕过校验。达到代次上限就退休，不截断再发号。持久引用和回放比较不依赖世界槽号的分配顺序。

### 3.1.1 单世界容量与格式边界

`WorldManager::Create()` 保留 256 个实体的默认配额，`Create(capacity)` 在创建前指定 1 至 32768 个实体。规范快照为每个 UUID 的高低半部分分别写入一个 16 位字段索引，因此最后一个可表示的行号是 32767。更高容量需要新的线格式。当前 `kMaxEntities` 表示默认规模，遍历当前世界应从 `Entities().Capacity()` 读取配额。`SceneWorld::Allocator()` 供绑定该世界的系统预分配，调用方必须在分配器失效前释放内存。事件、脚本实例与结构命令仍各自管理配额。

创建时由 Foundation 分配槽位、UUID、组件稀疏索引与两份层级表。分配失败不发布世界，提交预演复用独立层级表。容量固定至世界销毁，不在遍历期间扩容。已有无分配器的独立注册表仍适合 256 槽以内的调用方。扩展世界的组件池即使只预留少量密集行，也必须覆盖全部实体索引。

JSON 恢复沿用目标世界配额，拒绝超额输入并保留旧世界。默认世界仍限制为 256 KiB，扩展世界按每槽 1 KiB 限制输入。此次扩容沿用原 JSON、二进制字段、代际句柄和销毁顺序。按 [ADR-0030](adr/0030-pre-release-iteration.md)，场景契约换代时整体重编使用场景头的目标，从更新后的源工程全量重烘焙场景和 Prefab。拒绝异代数据和快照，保留同代进程内恢复。容量正确性测试不作为 50K 同世界或吞吐保证。

### 3.2 紧凑组件池（`ComponentPool<T>` — Dense 连续数组 + O(1) Swap-Remove）

```cpp
namespace nova {

template <typename T>
class ComponentPool {
public:
    [[nodiscard]] static Result<ComponentPool> Create(
        const EntityRegistry& registry, uint32_t maxEntityCapacity, uint32_t reserveCount = 256) {
        ComponentPool pool(registry, reserveCount);
        if (!pool.m_sparse.TryResize(maxEntityCapacity, kInvalid) ||
            !pool.m_denseEntities.TryReserve(reserveCount) ||
            !pool.m_denseData.TryReserve(reserveCount)) {
            return Error{ErrorCode::OutOfCapacity, "Component pool allocation failed"};
        }
        return Move(pool);
    }

    bool Has(EntityHandle h) const noexcept {
        const uint32_t idx = h.Index();
        return idx < m_sparse.Size() && m_registry.IsAlive(h) &&
               m_sparse[idx] < m_denseEntities.Size() && m_denseEntities[m_sparse[idx]] == h;
    }

    T* Get(EntityHandle h) noexcept {
        return Has(h) ? &m_denseData[m_sparse[h.Index()]] : nullptr;
    }

    template <typename... Args>
    Result<T*> Emplace(EntityHandle h, Args&&... args) {
        if (h.Index() >= m_sparse.Size() || !m_registry.IsAlive(h))
            return Error{ErrorCode::InvalidHandle, "Invalid entity"};
        if (m_sparse[h.Index()] != kInvalid)
            return Error{ErrorCode::AlreadyExists, "Occupied sparse slot"};
        if (m_denseData.Size() >= m_limit)
            return Error{ErrorCode::OutOfCapacity, "Reserve at a structural boundary"};
        static_assert(IsNothrowConstructible<T, Args...> &&
                      IsNothrowMoveAssignable<T>);
        const uint32_t denseIdx = static_cast<uint32_t>(m_denseData.Size());
        m_denseData.EmplaceBack(static_cast<Args&&>(args)...);
        m_denseEntities.PushBack(h);
        m_sparse[h.Index()] = denseIdx; // 最后发布
        return &m_denseData.Back();
    }

    bool RemoveSwapBack(EntityHandle h) noexcept {
        if (!Has(h)) return false;
        const uint32_t denseIdx = m_sparse[h.Index()];
        const uint32_t lastIdx  = static_cast<uint32_t>(m_denseData.Size() - 1);
        if (denseIdx != lastIdx) {
            EntityHandle moved = m_denseEntities[lastIdx];
            m_denseEntities[denseIdx] = moved;
            m_denseData[denseIdx]     = Move(m_denseData[lastIdx]);
            m_sparse[moved.Index()]   = denseIdx;
        }
        m_denseEntities.PopBack();
        m_denseData.PopBack();
        m_sparse[h.Index()] = kInvalid;
        return true;
    }

    // 供模拟、Extract 及 daScript 批量接口顺序扫描（连续内存高缓存命中）
    Span<T>                  DenseData() noexcept           { return m_denseData; }
    Span<const EntityHandle> DenseEntities() const noexcept { return m_denseEntities; }

private:
    ComponentPool(const EntityRegistry& registry, uint32_t limit) : m_registry(registry), m_limit(limit) {}

    static constexpr uint32_t kInvalid = UINT32_MAX;
    const EntityRegistry& m_registry;
    uint32_t m_limit;
    Array<uint32_t>     m_sparse;
    Array<EntityHandle> m_denseEntities;
    Array<T>            m_denseData;
};

} // namespace nova
```

池由 World 私有持有，注册表先构造后析构。示例中的 `reserveCount` 是本批实际容量，默认 256，压测须按峰值预留。销毁顺序为移除全部组件再释放实体槽。非平凡组件须提供不抛异常的移动/析构与预构造路径。任何 `T*`、Span 或脚本借用只在当前遍历期有效，提交和扩容前必须归还。调试版用结构版本检查过期借用。稀疏表按每池 `4 × maxEntityCapacity` 字节预算，50K 容量、20 个池仅稀疏索引就需 4,000,000 字节。

### 3.3 `DirtyFlag` 与核心内置组件（以 `Transform2D` 作为二维空间的唯一权威）

```cpp
enum DirtyFlag : uint32_t {
    DirtyNone      = 0,
    TransformDirty = 1u << 0,
    GeometryDirty  = 1u << 1,
    MaterialDirty  = 1u << 2,
    LayoutDirty    = 1u << 3,
    ClipDirty      = 1u << 4,
    ChildrenDirty  = 1u << 5,
    BoundsDirty    = 1u << 6
};

// 二维空间变换，Extract 时生成 48B Instance2D
struct Transform2D {
    Vec2  localPosition { 0.0f, 0.0f };
    float localRotation = 0.0f; // 弧度
    Vec2  localScale    { 1.0f, 1.0f };
    float zDepth        = 0.0f;
    // 父矩阵 × 本地 TRS。结构提交后刷新，PostUpdate 补算受影响的子树
    Mat3  worldMatrix = Mat3::Identity(); // 含剪切的准确仿射变换
    Vec2  worldPosition { 0.0f, 0.0f };
    // 不缓存不唯一的分解值，正交基可在 Extract 分解为旋转和带符号缩放
};

// 层级关系（仅允许经 SceneWorld::SetParent 修改，强制环检测 + 父销毁级联清理）
struct HierarchyComponent {
    EntityHandle parent{}, firstChild{}, prevSibling{}, nextSibling{};
    uint16_t     depth = 0; // 结构提交后按 depth 升序传播
};

struct MetaComponent       { StringName name; StringName tag; uint32_t layerMask = 1; };
struct Velocity2DComponent { Vec2 linear{0, 0}; float angular = 0.0f; };
struct LifetimeComponent   { float remainingSeconds = 0.0f; };
struct SpriteComponent {
    AssetHandle<Texture>  texture;
    AssetHandle<Material> material;
    Rect                  uvRect { 0, 0, 1, 1 };
    Vec2                  size   { 32, 32 };
    Vec2                  pivot  { 0.5f, 0.5f };
    ColorRGBA8            color  { 255, 255, 255, 255 };
    uint16_t              canvasId = 0;
    int16_t               sortingLayer = 0, zIndex = 0;
    bool                  visible = true;
};
struct UIDocumentComponent { AssetHandle<UIDocument> documentAsset; uint16_t canvasId = 1; bool visible = true; uint64_t runtimeDocId = 0; };
struct ScriptComponent     { SmallVector<ScriptInstanceHandle, 2> instances; };
```

---

## 4. `DeferredQueue`、`EventQueue` 与确定性固定步长主循环

[Bevy 延迟命令](https://docs.rs/bevy_ecs/latest/bevy_ecs/system/struct.EntityCommands.html) 提醒执行时目标可能已被删除。入队时合法的引用仍须在执行时复查世界身份与实体代次。当前源码按 [64 个参与者上限](../engine/runtime_2d/runtime2d_types.hpp) 下两两判重最多 2,016 次。优先判断集合未变时是否重复支付成本，不据此直接更换场景模型。

### 4.1 七个阶段与两个时间域

本节定义执行顺序。每个显示帧先收集一次宿主输入与完成通知，再执行 0 至 `maxSubSteps` 个固定 tick，最后执行一次表现阶段。所有世界共享宿主帧，各自持有输入、事件、时钟与随机流。同一 EngineApp 中参与同步步进的世界共用频率，按稳定创建序推进，暂停世界不参与。

| 顺序 | 频率 | 操作与可见性 |
| --- | --- | --- |
| 帧开始 | 每宿主帧 | 收集宿主输入和完成通知，按[输入 §4](./input.md)处理 UI 捕获与系统菜单。提交已就绪的表现资产。零步帧保留待消费输入，不翻转模拟事件，不改玩法 |
| First | 每 tick | 校验当前步输入与到期外部命令，冻结 ActionFrame，完成新实例 Awake/Start，派发上一 tick 事实，再按序处理本步 UI 与玩法命令。新事实一律写下一批 |
| FixedUpdate | 每 tick | 脚本决策 → 准备命令 → 运动和生命周期命令 → 唯一结构提交点 → 层级刷新 → 已注册的扩展按读写依赖更新 |
| PostUpdate | 每 tick | 补算受影响的子树，准备事件、模拟快照与观察快照。全部回调成功后由所有者交换事件并发布 tick N 指纹与快照。布局壳只消费已提交数据 |
| tick 间隙 | 仅有待提交事务时 | 在 N 的指纹之后、N+1 输入之前提交已准备的热更，记录生效 tick。此时无活动脚本栈、组件借用或旧 DOM 遍历。按[脚本 §6.2](./scripting.md)预检待派发事实与命令，兼容时由 N+1 生效的版本各处理一次 |
| Update | 每显示帧 | 非权威表现、插值与 UI 视觉动画。禁止改权威组件、生成玩法事件或消耗玩法随机流 |
| Extract → Render | 每可见帧 | 只读抽取最终快照并提交，使用剩余时间比例 alpha。Headless 跳过 |
| Last | 每宿主帧 | 统计、回收 FrameArena。GPU 在途、跨 tick 事件、异步结果须拥有各自存储 |

**结构提交。** 按 `sequence` 冻结队列，先用临时层级与容量计数校验整批，再执行已验证的无失败操作。销毁入队成功后才置 PendingDestroy，提交前仍可读。重复销毁幂等，按当时层级子先父后级联，每个实例仅一次销毁回调。后续命令指向已销毁对象则拒绝并记录序号。重设父节点保留局部变换，拒绝跨世界、成环与深度溢出。新建实体提交后参与本步层级刷新，脚本在下一 First 依次 Awake、Start，再消费事件。提交期间新请求进入下个 tick，禁止递归提交。

**错误边界。** 事件载荷为值或代际引用，接收者已失效则跳过并计数。队列溢出、非法层级或预检失败使本次步进失败，停止该世界并报告首个坏 tick，不发布成功指纹。结构批次预检不负责撤销已执行的脚本写入，恢复需从有效快照或重新加载开始。

#### 4.1.1 命令何时生效，事件何时派发

- **外部命令**指定 `(targetTick, sourceOrder, sequence)`。注入输入先按来源和序号去重，UI 点击由输入桥分配序号。相同来源序号不可重复，跨源次序由玩法协议固定。它们在目标 First 消费一次，未到期的命令归输入日志，不塞进上一 tick 的事实队列。
- **当步命令**由拥有写权限的系统在规定阶段读取。例如 N 的脚本请求更换动画，动画系统在 N 消费一次。命令产生的事实只能在 N+1 的 First 通知订阅者，订阅者不得再执行同一命令。结构提交后新提出的修改进入 N+1。
- **模拟事实**在各 World 内按 `(tick, phase, producerOrder, sourceKey, ordinal)` 升序归并。phase 依次为 First、决策、准备命令、运动、结构提交、层级刷新、扩展更新、PostUpdate。producerOrder 来自稳定的模拟系统表，不能取包含可选表现插件的注册序。sourceKey 使用稳定实体或系统标识，ordinal 由该源本阶段实际发生顺序给出。历史阶段编码保留，已退出的自研动画不产生事实，不复用其序号。并行拆分先按确定的输入区间归并再编号，重复键为调度错误。
- **可撤销表现**从完成步的快照派生，跨域投递另带会话和 WorldKey。按事实键加表现通道和子序号去重，纠正前后比较键与负载，移除旧效果、保留相同效果、更新变化效果。调用方的外部副作用只处理已确认且未提交的意图，回放时禁止重复执行。

**事务冲突。** N 结束后先处理替换整个世界的内存快照恢复或切包，同类请求按受理序一次尝试一项。成功即作废绑定旧 WorldKey 的后续事务与输入。仍属当前世界的脚本迁移、语言和布局事务依次重验各自依赖版本，基线改变时拒绝过期候选并重新准备。禁止在半次交换中进入输入路由。扩展若需增删实体或组件，须将请求交给目标步的结构提交点，整批生效。回放时按记录的生效步复核脚本与资产版本。

#### 4.1.2 06 实施决定与 Runtime2D 验收

沿用 [WORLD、POOL、TREE、SNAP](../specs/002-m1/work.md) 的混合实体架构。固定步由世界所有者独占写入，Jobs 读取已冻结的数据并返回带版本的结果，渲染只抽取已提交的世界。以下决定用于落实 [FIX-01 与 SUST-02](../specs/009-industrial/work.md)，不改变公共句柄布局、序列化格式和容量上限。§3 中的结构示例用于说明职责，具体存储以下列源码为准。

| 对象 | 存储和访问决定 | 成本与边界 |
| --- | --- | --- |
| 实体与组件 | [EntityRegistry](../engine/scene/world/entity.cpp) 以分层空闲位图分配槽位，回收递增代次，达到上限封存。[ComponentPool](../engine/scene/components/component_pool.hpp) 以槽号查稀疏表，再对照稠密行的完整句柄。尾行填洞后修复反查，最后一个借用者退出才冲刷延迟编辑 | 记配额为 C、高水位为 H、存活数为 N。固定深度位图、直接查找和单次换尾均为 O(1)，稠密遍历 O(N)。稀疏列按 C 预留，稠密列和编辑缓存按各池配额预留，排队时还要扫描待处理编辑 |
| UUID 与引用 | [SceneWorld](../engine/scene/world/world.cpp) 保存槽号到 128 位 UUID 的正向列，用开放寻址和线性探测反查，删除后回移冲突项。按目标 UUID 串联反向引用，删除时清理入边。使用完整 UUID 比较，禁止依赖桶顺序或数组位置生成身份 | 桶数取至少 8 且不小于 2C 的最小二次幂。平均查找 O(1)，碰撞最坏 O(C)，另计入边遍历。相同 UUID 在同一活动集合中只能出现一次 |
| 层级与变换 | [Hierarchy](../engine/scene/hierarchy/hierarchy.cpp) 用父、首子和双向兄弟句柄组织层级。局部变换或父节点变化时迭代标脏子树，先父后子合成世界矩阵。拒绝环、非有限结果和保持世界变换时不可逆的父矩阵 | 常驻两份 O(C) 层级列。标脏按受影响子树计，干净刷新 O(1)，有脏项时扫描 C 个槽。连续修改祖先须单测重复遍历成本 |
| 观察快照 | `SceneWorld::ReadSnapshot` 扫描高水位，按 UUID 堆排存活行，记录父 UUID、局部矩阵与属性。读者持有不可变共享页，最后一个读者退出再释放。Runtime2D 的 `WorldSnapshotData` 另存玩法和脚本字段，仅供进程内恢复 | 生成一页 O(H + N log N)，每个独立在读版本另占 O(N) 行。换关峰值合计旧世界、候选世界、未释放页和队列，分别记录实际字节。禁止在每个绘制帧为排序重复生成恢复快照 |

**现状与 RFC-0012 演进方向。** `SyncPlanner` 已落地 O(N) 哈希查重与父子层级同步，但原 `SceneWorld` 仅含单个硬编码 `Attributes{score, target}` 池、成员内嵌零生产消费的 `Timeline`（约 12 KB 死内存），且因 `SceneEvent` 嵌入 `jobs::Fact` 造成 `nova_scene -> nova_kernel` 依赖倒挂。按 [RFC-0012](rfc/0012-p0-lean-playable-web-core.md)：① 剥离 `jobs::Fact` 解除 `nova_scene` 对 `nova_kernel` 的依赖并将 `Timeline` 移出 `SceneWorld` 默认成员；② 在 `SceneWorld` 内置 `MetaComponent`、`PrevTransform2DComponent`、`Sprite2DComponent`、`EntityPropsComponent` 轻量稀疏集组件，使 `SceneWorld` 升格为唯一权威数据源；③ 维持上文 §4.1 错误边界（结构预检不负责撤销已执行脚本写入），不构建 60Hz 逐 tick 全引擎撤销日志；④ 修复 `ComponentPool::Change` O(K²)、`Hierarchy::Refresh` 脏根、`SyncPlanner` `CommitGuard` 释放后调 `onDestroy` 及 `WorldManager::Slot` 多票据槽不互覆。

**实施顺序**

1. 在 `ValidateSceneActors`、`BuildCandidateSceneWorld` 和 `UpdateSceneTransforms` 共用一次候选校验。用预留的 UUID 索引生成保留、移除、新增和改挂清单。先验证容量、身份、父引用、环和变换，再按父先子后建立层级。父被删除而子仍存活时先处理子的新归属。普通移动复用已有句柄，只更新确实改变的局部矩阵，不逐步重建世界。
2. 在 `FixedStructuralCommit` 和 `FixedHierarchy` 对齐 [REC-01](architecture/FAILURE_RECOVERY.md) 的发布边界。预留整批槽位和命令空间，先在隔离候选上完成所有可能失败的结构操作及变换刷新。32 条只决定内部分批，禁止在两批之间发布销毁事件或开放抽取。脚本、相机和 HUD 准备成功后才在同一固定步提交。候选失败按逆序释放并保留旧局。若活动世界已部分写入或导回脚本失败，停止该世界，从有效内存快照恢复后方可继续。
3. 在 `ApplyWorldSnapshotTransactional`、`LoadLevelTransactional` 和 [WorldManager](../engine/scene/world/world.cpp) 统一迟到结果判定。Runtime2D 当前递增 `sceneWorldKey`，管理器另用槽号和代次编码。跨界只比较完整键，连同会话、实体代次、请求序号和数据版本在所有者提交点复核。替换成功才作废旧键，溢出时拒绝复用。迟到或重复完成只释放自身资源，禁止写回新局或取消当前请求。

**验收与证据**

- 保留 [TestSceneActorTurnover](../engine/runtime_2d/tests/test_runtime_2d.cpp) 的 100 次单角色轮换、64 个角色同时替换、重复 UUID 拒绝及下一步脚本计数。WASM/Node 的 NullDevice 回归已覆盖这些断言。补测第 73 次起每一步的可见性与实占一槽、历史固定 64 容量档拒绝第 65 个角色、第二批提交失败、父子逆序和深链回环。逐步核对活跃 UUID、世界矩阵、画面与脚本字段。正式工程按 [RFC-0012 §5.1](rfc/0012-p0-lean-playable-web-core.md) 和[运行时容量契约](runtime-2d.md)独立验收同屏至少 200 个真实实体。不能沿用旧样本的 64 限额裁剪，也不能用 200 条重复绘图指令代替实体。
- 沿用[历史 REC-01](engineering/AUDIT_20261216.md) 的改分加重复 UUID 输入，另注入候选分配失败。失败后分数、世界键、指纹与下一次输入结果均应和对照局一致。合法重试后向新世界同槽投递旧回调，旧请求写入零次，新请求只生效一次。保留读者跨销毁，核对最后一次释放后的驻留字节。
- [单世界复测](../engine/scene/evidence.md) 覆盖 257 和 1,024 个实体，[历史 5 万实体压测](../tests/scene_stress/evidence.md) 分布在 196 个世界。按 [SUST-02](../specs/009-industrial/work.md) 与 [ADR-0024](adr/0024-four-platform-delivery.md) 在 Windows、Android、iOS 与 Web（桌面与移动浏览器）分别执行至少 30 分钟循环切关和前后台长稳，记录峰值槽数、提交耗时、内存斜率与首次分歧步，未落地平台诚实标待验。

### 4.2 宿主驱动与精确步进

以下以单个离线世界为例。暂停时控制泵仍可运行，恢复帧重设时间基准，下一帧重新累计 dt。`TRY` 表示失败即退出并清理本次临时内存。启动拒绝非有限或非正固定步长、非正时间上限和零子步上限。按 tick 重置 TickArena，不能依赖显示帧 Last 清理。

```cpp
Result<void> EngineApp::Tick(double dt) {
    if (!isfinite(dt) || dt < 0) return InvalidDelta();
    const double elapsed = Min(dt, m_config.maxFrameDelta);
    const double step = m_config.fixedDeltaSeconds;
    TRY(PumpHostControlsAndPublishVisualAssets());
    if (IsPausedOrJustResumed()) {
        m_accumulator = 0;
        return RunPausedPresentationAndLast(elapsed); // 保持最后画面，仅推进 UI 时钟
    }
    m_droppedBacklogSeconds += dt - elapsed;
    m_accumulator += elapsed;
    for (uint32_t i = 0; i < m_config.maxSubSteps && m_accumulator >= step; ++i) {
        TRY(ExecuteSingleFixedTick(step));
        m_accumulator -= step;
    }
    if (m_accumulator >= step) {
        const double remainder = fmod(m_accumulator, step);
        m_droppedBacklogSeconds += m_accumulator - remainder;
        m_accumulator = remainder;
    }
    return RunPresentationAndLast(elapsed, m_accumulator / step);
}

Result<void> EngineApp::StepFixedTicks(uint32_t count) {
    for (uint32_t i = 0; i < count; ++i)
        TRY(ExecuteSingleFixedTick(m_config.fixedDeltaSeconds));
    return Ok();
}
```

两条路径的 `ExecuteSingleFixedTick` 都严格采用表中 First、FixedUpdate、PostUpdate 与 tick 间隙。精确步进不采集硬件、不修改帧累积器、不受帧子步上限限制。前后台切换清空积压、重设时间基准，并按 [input.md](./input.md) 解除按键。丢弃墙钟时间不会跳号或跳过已定 tick 的事件。测试以步长 10 ms、上限 4、输入 95 ms 为例，应执行 4 步、丢弃 50 ms、保留约 5 ms，alpha 约 0.5。

### 4.3 回放格式与判定

1. **头部**记录格式版本、构建与脚本模式、API/Bundle/场景哈希、输入映射版本、固定频率、PRNG 算法与种子、浮点编译选项。初始配置和玩法数据必须加载完毕再开始 tick 1。逻辑协议、数据或算法版本不符时拒绝直接比较。执行目标和编译器可以不同，将其作为受控实验变量列在报告中。
2. **日志**以 `(targetTick, sourceOrder, sequence)` 保存 [输入记录](./input.md)，另记会改变权威状态的外部结果和实际采用的热更内容哈希及生效 tick。离线按内容哈希取回补丁，缺失即报告不可重放。纹理、帧率、墙钟与显示设备状态不得进入权威路径。
3. **同构建指纹**使用 XXH3-64 对显式小端序列求值。按稳定世界序、实体索引与代次、TypeGUID、stableFieldId 排序，写入带长度的字段、玩法脚本状态（含非 observe 字段）、PRNG 状态、已消费输入形成的按键与缓冲状态、待派发事件、待提交命令及影响下一步的空闲槽顺序。字符串为 UTF-8，浮点按声明宽度写位模式，负零归零，NaN/Inf 直接失败。尚未到达目标 tick 的外部输入属于回放日志，不计入指纹，避免整批预载和逐步输入产生差异。跨域标识在写入规范字节前替换为重放中的稳定世界序及实体局部标识。禁止哈希结构体填充、地址、本地 WorldKey、会话代次、GPU 句柄及容器桶顺序。会影响逻辑的遍历顺序要么稳定排序，要么显式纳入状态。
4. **比对**在每个 tick 结束进行。同平台同构建逐 tick 指纹相同。Native/WASM 或不同脚本后端按字段比较，离散结果与事件序列精确相同，浮点默认绝对误差 ≤ `1e-4`，不同单位可在测试前单独登记。首次分歧输出 tick、实体、字段路径、期望与实际值、前一批输入。浮点容差不能作为跨平台逐位一致的放行条件。

### 4.4 跨平台严格确定性设计

严格回放需要验证相同初始状态和输入在每一步产生完全相同的权威状态。以下是独立的数值方案，浮点回放使用 §4.3。严格档在 World 创建时选择，并随存档和重放记录，运行中不能混切。

- **数值。** 以二维运动为首个验证域。候选单位为每逻辑像素 1024 个整数单位，位置用有符号 32 位，局部范围约为正负 209.7 万像素。实际精度取决于最小移动量与最大场景跨度。相减、乘积、点积和坐标换算逐式推导上界，先扩位再计算。两个 32 位坐标差的平方可能溢出有符号 64 位，必须按场景界限证明安全或使用更宽的确定性运算。越界即报告字段和 tick。
- **积分。** 速度以整数单位/秒存储。每轴计算 `n = 余数 + 速度`、`位移 = floor(n / Hz)`、`新余数 = n − 位移 × Hz`，负数也采用数学向下取整。余数属于快照。例，60 Hz 下速度为 −1 单位/秒，第一步位移 −1、余数 59，60 步总位移 −1、余数 0。测正负对称的整秒结果、换向与跨快照恢复。
- **运算。** 脚本通过同一套绑定使用定点运算和量化输入，禁止从显示浮点值回读权威数据。旋转若影响玩法，角度单位、查表内容、插值与舍入规则均需版本化。渲染抽取时才转换为浮点。扩展模块参与权威计算时单独验证其输出。
- **顺序。** 固定每系统的随机流、事件序、并行结果合并顺序与扩展调用次序。每个 tick 记录实体、脚本、扩展、队列和随机流分项指纹。固定步长与统一 Seed 只是输入条件。
- **判据。** 跨 x64 和 wasm32、解释器与 AOT 分别比较规范字节流。摘要用于定位，首处差异回查完整快照。注入晚到输入后重演，纠正后的每一步都须与已知正确输入的基准轨迹一致。任一整数、事件或状态不同即记严格档失败，保留原输入和最早分歧。

---

## 5. 场景与 Prefab 序列化（含 Prefab Variant、空间查询与批量生成）

- **基于 `ClassDB` 稳定 `TypeGUID` + `Schema version`**：绝不将组件原始内存直接 `memcpy` 落盘；跨实体引用使用持久 `EntityUUID`，资产引用使用 `AssetGUID`，`res://` 路径仅作定位提示，实例化时自动做内部 Entity ID 重映射。
- **JSON 场景与基础 Prefab**：开发期人类可读 JSON 场景与基础 Prefab 实例化，同时完整支持 `.das` Code-First 构建场景。
- **Prefab Variant 与二进制场景**：
  - Prefab Variant 基于 `{ targetEntityUUID, TypeGUID, stableFieldId, overrideValue }` 差量覆盖表实现。同代母 Prefab 修改后重验目标实体、组件和字段类型，失效覆盖项须报错并阻止候选发布。
  - 发布构建由离线资产烘焙器将 JSON 场景编译为紧凑二进制块以加快冷启动与降低包体。
- **确定性零 STL 二维空间查询（Wave 9 `d416033`）**：[spatial_query.hpp](../engine/scene/world/spatial_query.hpp) 与 [world.hpp](../engine/scene/world/world.hpp) 提供零分配玩法空间查询 `SceneWorld::QueryEntitiesInRect`、`SceneWorld::QueryEntitiesInRadius` 与 `SceneWorld::FindNearestEntity`，支持 `SpatialBoundsMode`（`Auto`/`PositionOnly`/`EntityBounds`）与 `SpatialQueryFilter`（`layerMask`、`tagMask`、`requiredTag`、`activeOnly`、`exclude` 及零分配自定义谓词）。结果按规范 `EntityUUID` 升序稳定排序（`EntityHandle::Index()` 打破平局），输出缓冲区不足时返回有界截断摘要 `SpatialQueryResult`（`written`/`totalMatched`/`truncated`），报错时保持调用方输出区间不变。
- **事务性批量预制体生成（Wave 9 `d416033`）**：[prefab.hpp](../engine/scene/prefab/prefab.hpp) 提供 `SpawnPrefabBatch(world, library, items, outReport)`（每项由非拥有描述符 `PrefabBatchSpawnItem` 指定 `prefabId`、`instanceId`、`uuidSalt`、`parentHandle`、`rootTransform` 与 `overrides`）。在修改 `SceneWorld` 前全量预检每项 Prefab 图、覆盖项、跨批及与现有世界的 UUID 唯一性、`EntityRegistry` 剩余槽位与组件池容量；提交或 `Refresh()` 任意阶段失败即原子回滚至精确原槽位、代次、空闲链、高水位与层级状态（零槽泄漏、零代次污染、零 `onDestroy` 误触发），覆盖回归见 [scene_tests.cpp](../engine/scene/tests/scene_tests.cpp)。
